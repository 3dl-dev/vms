// SPDX-License-Identifier: GPL-2.0
/*
 * vms_lock.c - Lock Manager (Phase 3d)
 *
 * Full VMS lock manager with:
 *   - 6-mode compatibility (NL/CR/CW/PR/PW/EX)
 *   - Wait-for graph deadlock detection
 *   - Lock value blocks (16 bytes per resource)
 *   - Blocking ASTs (notification when your lock blocks others)
 *   - Hierarchical resource trees (parent/child locks)
 *   - Lock conversion
 *
 * Compatibility matrix (1=compatible, 0=incompatible):
 *
 *        NL  CR  CW  PR  PW  EX
 *   NL [  1   1   1   1   1   1 ]
 *   CR [  1   1   1   1   1   0 ]
 *   CW [  1   1   1   0   0   0 ]
 *   PR [  1   1   0   1   0   0 ]
 *   PW [  1   1   0   0   0   0 ]
 *   EX [  1   0   0   0   0   0 ]
 */

/*
 * SUBSTRATE-AGNOSTIC EXECUTIVE CORE (rd vms-84a, Phase G -- the 44 KB payoff and
 * the LAST executive facility promoted onto the shared core). This file lives in
 * src/kernel-core/ and names NO <linux/…> symbol: every host primitive it needs
 * goes through the kernel-backend shim. It is the ONLY facility that uses a
 * red-black tree (the lock-ID database) and a non-RCU intrusive hash (the
 * resource database), so it is where the exec_rbtree seam lands and where
 * exec_hash grows its non-RCU table vocabulary (design record
 * docs/design-netbsd-executive-core.md §3, §8 row G). The Linux vms.ko provides
 * the backend (exec_kbackend_linux.h / exec_list_linux.h / exec_hash_linux.h /
 * exec_rbtree_linux.h); the NetBSD `vms' module will provide its own when locks
 * join its SRCS (rd vms-ff7, the P4-A lock-backend proof).
 */
#include "vms_internal.h"     /* struct vms_lock_entry/resource/proc, the SS$/LCK$
                               * args/status codes, the C-string + fixed-width
                               * vocabulary, and vms_local_csid (extern) */
#include "exec_kbackend.h"    /* exec_lock/trylock/cv/copy/alloc */
#include "exec_list.h"        /* exec_list_* (granted/waiting/proc lists) */
#include "exec_hash.h"        /* exec_hash_* (the resource database)          */
#include "exec_rbtree.h"      /* exec_rbtree_* / exec_rb_* (lock-ID database) */
#include "vms_rms_lockname.h"   /* the RMS file-access lock's name + identity (rd vms-326) */
#include "vms_f11b_ser.h"      /* the XQP per-file serialization lock (rd vms-d63) */
#include "vms_dlm_epid.h"      /* the census-pinned EPID form + allocator policy (rd vms-97c9) */
#include "vms_dlm_proxy.h"    /* the PROXY-LKB requester seam (FC-P4.4) */
#include "vms_dlm_master.h"   /* the MASTER-side door + the delivery proc      */
#include "vms_dlm_adopt.h"    /* the REMASTER ADOPTION seam (rd vms-14fd)      */
#include "vms_dlm_quorum.h"   /* the QUORUM GATE on the grant decision (FC-P8.1) */
#include "vms_dlm_hash.h"     /* the VMS resource-name hash, for a resource no
                               * frame has named yet (rd vms-b5b0). Pure
                               * arithmetic over fields this file already holds;
                               * it knows no wire offsets. */

/*
 * Deadlock re-scan interval for a lock blocked in-kernel (sync $ENQW).
 * A cycle is normally caught at enqueue time by the request that closes it;
 * this bounded timer is the safety net that catches a cycle enqueue-time
 * detection missed (check_deadlock uses trylock and may skip a branch),
 * i.e. a deadlock that only becomes observable AFTER the request queued.
 * Analogous to VMS SYSGEN DEADLOCK_WAIT, but far shorter for a local manager.
 */
#define VMS_DEADLOCK_WAIT_MS 500


/* Lock mode compatibility matrix */
static const uint8_t compat[6][6] = {
    /*          NL  CR  CW  PR  PW  EX */
    /* NL */ {  1,  1,  1,  1,  1,  1 },
    /* CR */ {  1,  1,  1,  1,  1,  0 },
    /* CW */ {  1,  1,  1,  0,  0,  0 },
    /* PR */ {  1,  1,  0,  1,  0,  0 },
    /* PW */ {  1,  1,  0,  0,  0,  0 },
    /* EX */ {  1,  0,  0,  0,  0,  0 },
};

/*
 * Global lock state. The former static initializers (RB_ROOT / DEFINE_SPINLOCK /
 * DEFINE_HASHTABLE) become the portable form: EXEC_DEFINE_HASHTABLE lays down the
 * bucket array (statically empty, like DEFINE_HASHTABLE), and the tree root and
 * the two locks are runtime-initialized in vms_lock_init() before any use --
 * exactly as eflag's file-scope lock and exec_list anchors do. On Linux this is
 * behaviour-identical to the static init (vms_lock_init runs at module load,
 * before any ioctl).
 */
exec_rbtree_root_t vms_lock_id_tree;
exec_lock_t vms_lock_id_lock;
uint32_t vms_next_lock_id = 1;

EXEC_DEFINE_HASHTABLE(vms_res_hash, VMS_RES_HASH_BITS);
exec_lock_t vms_res_hash_lock;

/*
 * How many resource blocks are in vms_res_hash right now, under
 * vms_res_hash_lock. Read by the hash learner's bound (rd vms-4e9) and by
 * nothing else: a real $ENQ never consults it.
 */
static uint32_t vms_res_blocks;

/*
 * THE CSID THIS NODE USED TO HAVE, and why it is kept (rd vms-151; the whole
 * case is at dlm_master_is_us()). `vms_local_csid` is the substrate's insmod
 * placeholder until the connection manager hands over the cluster's real
 * assignment, and the resources this node mastered in between are stamped with
 * the placeholder. 0 = "this node has never had a different identity", which is
 * the state of every node that never joins a cluster; it is core state, not a
 * substrate one, so it lives here and not beside vms_local_csid in the rind.
 */
static uint32_t vms_prev_local_csid;

/* ================================================================
 * The PROXY LKB: the requester-side image of a lock mastered elsewhere
 * (FC-P4.4; design SS3.4 + hard call 7; Davis p. 6-52's *process copy*)
 * ================================================================
 *
 * When THIS node issues a $ENQ for a resource whose tree is mastered on ANOTHER
 * node, the request is not something the local lock manager may grant -- the
 * master grants it. But the requester still needs a REAL, executive-resident
 * lock block, so that its completion is genuine executive state and not a
 * per-process userspace fake (INV-6), and so that $GETLKI, $DEQ, convert,
 * blocking-AST delivery and the lock value block all have ONE object to operate
 * on. That object is a proxy LKB: an ordinary struct vms_lock_entry with
 * proxy == 1, carrying master_csid and (once the master answers) master_lkid.
 *
 * It REPLACES the vms_dlm_origin side list, which duplicated LKB fields on a
 * second keyspace: a proxy LKB's own lock id IS the handle this node puts on
 * the wire as req_lkid, so the lock-ID database is the (req_csid, req_lkid)
 * index -- no second table, and a duplicate reply can only ever find the ONE
 * lock it names (the idempotency D-DLM-5 asks for).
 *
 * WHY IT IS ON A THIRD RESOURCE QUEUE. A proxy hangs off res->proxies, never
 * off res->granted or res->waiting. try_grant_waiters() walks only the latter
 * two, so the executive is structurally incapable of GRANTING a lock the
 * cluster masters elsewhere. Only a message from the master
 * (vms_lock_dlm_xnode_grant_recv) moves a proxy's granted mode. This is the
 * same guarantee the origin list gave by living outside the queues, kept by
 * construction rather than by a flag test inside every scan.
 *
 * *** BUT A PROXY THE CLUSTER HAS GRANTED IS STILL A LOCK THIS NODE HOLDS, AND
 * THE COMPATIBILITY CHECK COUNTS IT (rd vms-5cd). ***
 *
 * The premise this split rested on -- "a tree is mastered on exactly one node,
 * so a node never runs local granting on a tree it proxies" -- IS FALSE, and
 * the falsification was measured on real hardware twice in four minutes
 * (2026-10-22, pod lab85f, tests/lab/captures/vms-5cd-doublegrant-20261022):
 *
 *   a local process held RA7V's root at CR through a proxy LKB (master VAX1);
 *   VAX1 then handed the TREE to this node, so vms_lock_dlm_adopt_open set
 *   res->master_csid to this node AT ONCE -- as it must, the records that
 *   follow are master-side locks -- while the proxy stayed a proxy (the
 *   rd vms-3ac conversion runs at adopt_END, which this hand-over never
 *   reached); and VAX2's $ENQ for EX, now routed here, found res->granted
 *   EMPTY and was GRANTED. Two incompatible modes on one resource, the second
 *   of them a frame this node put on the wire.
 *
 * So the rule is split in two, and only one half was ever load-bearing:
 *   GRANTING a proxy is still unrepresentable (it is not on res->waiting);
 *   a proxy with a real GRANTED mode is a HOLDER for compatibility purposes,
 *   wherever the resource is mastered. Counting it can only ever QUEUE a
 *   request -- the honest outcome -- and never fabricate a grant.
 *
 * WHERE IT DIVERGES FROM VMS. VMS keeps process-copy LKBs on the RSB's own
 * granted/waiting queues and tells the three kinds apart by a field (p. 6-52);
 * its granting algorithm therefore sees a process copy as a holder by
 * construction. OVMX splits the queue instead, because in OVMX those queues
 * ARE the local granting algorithm's input -- and lock_compatible() walks
 * res->proxies as well, which is what restores the behaviour VMS gets from the
 * single queue.
 */

/*
 * The requester ops (vms_dlm_proxy.h): how the engine reaches the wire. NULL
 * until the cluster's DLM arm registers them at start, and NULL again at stop,
 * so an OVMX node with no cluster is purely local and REFUSES a remote-mastered
 * resource honestly (SS$_UNSUPPORTED) instead of serving it from thin air.
 * Written only through vms_lock_dlm_set_requester_ops under this lock.
 */
static struct vms_dlm_requester_ops vms_dlm_req_ops;

/*
 * A FAILOVER REBUILD IS COLLECTING RECORDS (rd vms-1b68). Set when a departure
 * preserved a waiting proxy of ours or an inbound record installed a queued
 * lock; cleared by vms_lock_dlm_rebuild_settle, which then decides every
 * waiter once. Written under a resource lock, read under one; a racy read can
 * only defer a grant to the settle or let one through early -- never invent
 * one.
 */
static int vms_dlm_rebuild_hold;
static exec_lock_t vms_dlm_req_ops_lock;

/*
 * THE QUORUM GATE (FC-P8.1, rd vms-b6d; the whole contract is in
 * vms_dlm_quorum.h). NULL until the connection manager's DLM arm installs it at
 * cluster start, and NULL again at stop -- so a node with no cluster can never
 * stall a lock for want of a quorum it was never part of. The engine keeps NO
 * quorum state of its own: this is a pointer to the connection manager's own
 * predicate, asked afresh at every grant decision (INV-6).
 */
static struct vms_quorum_ops vms_quorum_gate_ops;
static exec_lock_t vms_quorum_gate_lock;

/* ================================================================
 * REMASTER ADOPTION state (rd vms-14fd) -- the functions are further down,
 * beside the master-side serve they extend; the state lives here with the
 * engine's other globals, and vms_lock_init/vms_lock_cleanup own its lifetime.
 * ================================================================ */
/*
 * One OPEN adoption. The transaction exists so a tree is adopted WHOLE or not
 * at all: `gen` stamps every LKB it installs, which is what lets
 * vms_lock_dlm_adopt_abort release exactly those and nothing else.
 *
 * `prev_master_csid` is what the root resource block said before this node
 * claimed it, read at open time -- an abort puts it back rather than leaving
 * this node asserting mastery of a tree it no longer holds.
 */
struct dlm_adoption {
    exec_list_node_t          link;
    struct vms_lock_resource *root;             /* holds one reference */
    uint32_t                  gen;              /* never 0 */
    uint32_t                  old_master_csid;
    uint32_t                  prev_master_csid;
    uint32_t                  n_locks;
    uint8_t                   aborting;
};

/*
 * THE OPEN ADOPTIONS. A list and not an array: a real shutdown remaster moves
 * hundreds of trees and they interleave on the wire (278 trees in lab run
 * ci6-evac-16), so a fixed bound would be a limit the protocol does not have.
 *
 * LOCK ORDER: vms_dlm_adopt_lock_g -> vms_res_hash_lock / vms_lock_id_lock ->
 * res->lock. Nothing outside the entry points below takes the adoption lock,
 * and none of them takes it while holding a resource lock, so the order cannot
 * invert. NOTHING THAT MAY SLEEP RUNS UNDER IT -- exec_lock is a spinlock on
 * Linux, so every allocation (the adoption record, the LKB, a resource block)
 * happens before it is taken, exactly as resource_find_or_create_key does with
 * the resource hash lock.
 */
static exec_list_head_t vms_dlm_adoptions;
static exec_lock_t      vms_dlm_adopt_lock_g;
static uint32_t         vms_dlm_adopt_next_gen;
static uint32_t         vms_dlm_adoptions_opened_n;
static uint32_t         vms_dlm_adoptions_completed_n;
static uint32_t         vms_dlm_adoptions_refused_n;
/* Completions the WIRE ARM really reported (rd vms-ed5). `unreported` is
 * `completed` minus this, so it is DERIVED and cannot drift from either. */
static uint32_t         vms_dlm_adopt_reports_n;
/* THIS NODE's OWN locks that an adoption converted out of proxy state
 * (rd vms-3ac, the completeness fix). Guarded by vms_dlm_adopt_lock_g. */
static uint32_t         vms_dlm_adopt_promotions_n;
/* op-0x1a value blocks that really landed on a resource (rd vms-26e). Guarded
 * by vms_dlm_adopt_lock_g. */
static uint32_t         vms_dlm_adopt_valblks_n;
/* THE HOLDER'S HALF (rd vms-33a): this node's proxies a remaster re-homed onto
 * the new master's handle, and the op-0x1a blocks that landed on a resource
 * while this node was a holder. Guarded by vms_dlm_adopt_lock_g. */
static uint32_t         vms_dlm_handover_rehomed_n;
static uint32_t         vms_dlm_handover_valblks_n;
static uint32_t         vms_dlm_rebuild_installed_n;   /* rd vms-874f */
/*
 * How many PROXY POSTS were refused because THIS node masters the resource
 * (rd vms-3ac -- the INVLOCKID bugcheck a real V7.3 node took on a release
 * addressed at a node that no longer mastered it). Guarded by
 * vms_dlm_req_ops_lock, which dlm_proxy_post already takes through
 * dlm_req_ops_get() and which no caller of it holds.
 */
static uint32_t         vms_dlm_proxy_self_mastered_n;
/*
 * GRANT DECISIONS WITHHELD BECAUSE A PROXY LKB OF OURS HOLDS THE RESOURCE
 * (rd vms-5cd). Incremented by lock_compatible() under res->lock -- the same
 * discipline as `deadlock_budget_hits`; read by a diagnostic, acted on by
 * nothing. A nonzero reading on a clustered node is this node correctly
 * refusing to grant away a resource its own process holds through the cluster
 * -- the grant that was measured going out twice (2026-10-22).
 */
static uint32_t         vms_dlm_proxy_compat_blocks_n;
/*
 * QUEUES THIS NODE ADVANCED FOR ANOTHER SYSTEM (rd vms-28bd): the flips this
 * executive REPORTED to the wire arm, the ones it could not report because no
 * arm was bound, and the cross-node waiters a single release advanced beyond
 * the snapshot's bound. Three facts about the same event, published rather
 * than left silent -- the silence is what wedged a real VAX twice.
 */
static uint32_t         vms_dlm_grant_flips_reported_n;
static uint32_t         vms_dlm_grant_flips_unreported_n;
static uint32_t         vms_dlm_grant_flips_overflow_n;


/* ================================================================
 * Cluster membership does NOT live here (FC-P3.9)
 * ================================================================
 *
 * rd vms-551 put a module-global `vms_cluster_members[]` block in this file
 * that a USERSPACE daemon populated through VMS_IOCTL_CLUSTER_MEMBER_SET/
 * _CLEAR while SHOW CLUSTER read it back -- an executive-shaped mirror of a
 * userspace fact. The operator's 2026-09-02 reset retired that daemon, and
 * FC-P3.9 deleted the block with it: membership is the CONNECTION MANAGER's
 * CLUB and CSB table (src/kernel-core/vms_cnxman.c), and
 * VMS_IOCTL_CLUSTER_MEMBER_GET now projects THAT
 * (vms_ioctl_cluster_member_get, src/kernel-core/vms_devtab.c). There is no
 * setter any more, on any path, because there is nothing outside the
 * executive entitled to assert who the cluster is.
 */

int vms_lock_init(void)
{
    exec_lock_init(&vms_lock_id_lock);
    exec_lock_init(&vms_res_hash_lock);
    exec_lock_init(&vms_dlm_req_ops_lock);
    exec_lock_init(&vms_quorum_gate_lock);
    exec_lock_init(&vms_dlm_adopt_lock_g);
    exec_rbtree_init(&vms_lock_id_tree);
    exec_hash_init(vms_res_hash);
    /* The REMASTER ADOPTIONS (rd vms-14fd). A fresh engine has none open and
     * has adopted nothing: the counters are "since this executive started",
     * so they start here and not at their first use. */
    exec_list_head_init(&vms_dlm_adoptions);
    vms_dlm_adopt_next_gen = 0u;
    vms_dlm_adoptions_opened_n = 0u;
    vms_dlm_adoptions_completed_n = 0u;
    vms_dlm_adoptions_refused_n = 0u;
    vms_dlm_adopt_reports_n = 0u;
    vms_dlm_adopt_promotions_n = 0u;
    vms_dlm_adopt_valblks_n = 0u;
    vms_dlm_handover_rehomed_n = 0u;
    vms_dlm_handover_valblks_n = 0u;
    vms_dlm_rebuild_installed_n = 0u;
    /* ...and the posts refused because this node masters the resource
     * (rd vms-3ac): also "since this executive started". */
    vms_dlm_proxy_self_mastered_n = 0u;
    /* ...and the grants withheld because a proxy of ours holds the resource
     * (rd vms-5cd). */
    vms_dlm_proxy_compat_blocks_n = 0u;
    /* ...and the queues this node advanced for another system (rd vms-28bd). */
    vms_dlm_grant_flips_reported_n = 0u;
    vms_dlm_grant_flips_unreported_n = 0u;
    vms_dlm_grant_flips_overflow_n = 0u;
    vms_prev_local_csid = 0u;   /* a fresh engine has had no other identity */
    return 0;
}

/*
 * vms_lock_dlm_set_requester_ops - install (or remove, with NULL) the ops the
 * engine posts proxy requests through (vms_dlm_proxy.h). Called by the DLM's
 * wire arm at cluster start/stop, never by a test that wants to pretend a
 * cluster is there: with no ops the engine is honestly local-only.
 */
void vms_lock_dlm_set_requester_ops(const struct vms_dlm_requester_ops *ops)
{
    exec_lock(&vms_dlm_req_ops_lock);
    if (ops)
        vms_dlm_req_ops = *ops;
    else
        memset(&vms_dlm_req_ops, 0, sizeof(vms_dlm_req_ops));
    exec_unlock(&vms_dlm_req_ops_lock);
}

/* A snapshot of the installed ops, taken under the ops lock so a concurrent
 * cluster stop cannot tear the function pointer out from under a poster. */
static struct vms_dlm_requester_ops dlm_req_ops_get(void)
{
    struct vms_dlm_requester_ops o;

    exec_lock(&vms_dlm_req_ops_lock);
    o = vms_dlm_req_ops;
    exec_unlock(&vms_dlm_req_ops_lock);
    return o;
}

/* ================================================================
 * THE QUORUM HANG (FC-P8.1, rd vms-b6d) -- contract in vms_dlm_quorum.h
 * ================================================================ */

void vms_lock_set_quorum_ops(const struct vms_quorum_ops *ops)
{
    exec_lock(&vms_quorum_gate_lock);
    if (ops)
        vms_quorum_gate_ops = *ops;
    else
        memset(&vms_quorum_gate_ops, 0, sizeof(vms_quorum_gate_ops));
    exec_unlock(&vms_quorum_gate_lock);
}

/*
 * IS THIS NODE IN A QUORUM HANG RIGHT NOW? The one place the engine asks, and
 * it asks the CONNECTION MANAGER -- it holds no quorum state of its own to
 * consult (INV-6). No gate installed (no cluster) is "no", never a guess.
 *
 * The ops snapshot is taken under the gate lock so a concurrent cluster stop
 * cannot tear the pointer out from under the call; the callee then reads the
 * live CLUB (vms_dlm_quorum.h SS CONCURRENCY explains why it does so without the
 * fork mutex).
 */
static int quorum_hang_active(void)
{
    struct vms_quorum_ops o;

    exec_lock(&vms_quorum_gate_lock);
    o = vms_quorum_gate_ops;
    exec_unlock(&vms_quorum_gate_lock);

    if (o.hang == NULL)
        return 0;
    return o.hang(o.ctx) != 0;
}

/*
 * dlm_proxy_fill_post - build one outbound request FROM THE LOCK BLOCK.
 *
 * This is the INV-6 chokepoint for the requester side. Every field is read out
 * of the LKB and its RSB here, at post time. Nothing is copied from an inbound
 * frame, nothing comes from a template, and there is no parameter by which a
 * caller could supply a value the executive does not hold. Caller holds
 * res->lock.
 */
/* The seam states the value-block length itself so vms_dlm_proxy.h needs no
 * substrate struct twin (FC-P4.6). This is the TU that sees both spellings, so
 * this is where a drift becomes a build failure instead of a wire bug. */
_Static_assert(VMS_DLM_VALBLK_LEN == LCK_VALBLK_SIZE,
               "vms_dlm_proxy.h VMS_DLM_VALBLK_LEN must equal LCK_VALBLK_SIZE");

/*
 * THE RESOURCE'S NAME, COUNTED, out of the block and into a post (rd vms-326).
 * `strscpy` stopped at the first NUL and a VMS resource name may contain one
 * (RMS's file-access lock carries three), so this is a counted copy plus the
 * count -- the two halves of one fact, never one without the other.
 */
static void dlm_post_set_resnam(struct vms_dlm_proxy_post *p,
                                const struct vms_lock_resource *res)
{
    uint32_t n = res->name_len;

    if (n > sizeof(p->resnam))
        n = (uint32_t)sizeof(p->resnam);
    memset(p->resnam, 0, sizeof(p->resnam));
    memcpy(p->resnam, res->name, n);
    p->resnam_len = (uint8_t)n;
}

static void dlm_proxy_fill_post(const struct vms_lock_entry *lock,
                                const struct vms_lock_resource *res,
                                uint32_t op, uint32_t dst_csid,
                                struct vms_dlm_proxy_post *p)
{
    memset(p, 0, sizeof(*p));
    p->op          = op;
    p->dst_csid    = dst_csid;
    p->req_csid    = vms_local_csid;      /* this node, from the executive */
    p->req_lkid    = lock->lkid;          /* the proxy's own handle */
    p->master_csid = lock->master_csid;   /* 0 until the cluster told us */
    p->master_lkid = lock->master_lkid;   /* 0 until the master named it */
    /*
     * ...and WHOSE request this is (rd vms-c55; the FORM is rd vms-97c9).
     * body[20:24] carries the requesting process's cluster-visible EPID
     * until a master has named a handle: the census-pinned composition of
     * this node's LIVE CSID slot (vms_local_csid -- synced from the CLUB,
     * never frozen; the slot changes wholesale across a transition, and a
     * frozen one would put another node's process id on the wire) and the
     * process's own local half, minted at registration by the kernel-core
     * allocator. Read here, off the LKB's own PCB, while the LKB still
     * exists -- the same chokepoint every other field comes through. No
     * process behind the lock, a half outside the observed range, or a slot
     * the census never grounded all leave it 0 -- the codec's refusal value
     * -- and the codec refuses the frame: an inexpressible identity is
     * refused, never aliased onto a neighbour's.
     */
    p->req_pid     = (lock->proc != NULL)
        ? vms_epid_compose(vms_local_csid & 0xffffu, lock->proc->epid_local)
        : 0u;
    /*
     * ...and WHICH PARENT it hangs under (rd vms-b67a). Both halves off this
     * LKB: `parent_id` is our own handle for the parent and
     * `parent_master_lkid` the handle that parent's MASTER gave it, recorded
     * here by vms_enq_core_ex from the parent LKB it held a reference on. A
     * ROOT request leaves both 0, which is what a root MEANS on the wire; the
     * codec refuses a half-filled pair rather than send one.
     */
    p->parent_own_lkid    = lock->parent_id;
    p->parent_master_lkid = lock->parent_master_lkid;
    p->lkmode      = lock->requested_mode;
    p->flags       = lock->flags;
    dlm_post_set_resnam(p, res);
    memcpy(p->valblk, lock->valblk, LCK_VALBLK_SIZE);
    /*
     * The resource's DIRECTORY HASH, off the resource block (FC-P4.6,
     * rd vms-b5b0). Either the value some system in this cluster put on the
     * wire for this exact identity (vms_lock_dlm_learn_dir_hash) or the one
     * this executive computed for it with the proven function (dir_resolve) --
     * a read either way, never a derivation here, and `hash_known` 0 means this
     * node holds neither and no lookup may be addressed at all.
     */
    p->dir_hash       = res->dir_hash;
    p->dir_hash_known = res->hash_known ? 1u : 0u;
    /*
     * ...and the identity that hash is OF, which the same frame must carry at
     * body[44:46] and body[46]. Read off the block, like everything else here:
     * a frame whose hash is of one resource identity and whose identity span
     * says another would make the directory node scan for a resource nobody
     * has.
     */
    p->res_group      = res->res_group;
    p->res_acmode     = res->res_mode;
    /*
     * Which of the two things this transmission IS. `dst_csid` is the master
     * when the cluster has named one (the RSB or the LKB carries it) and the
     * directory node otherwise -- and the wire arm must not have to guess,
     * because a directory node that is also the master (p. 6-31 outcome 1)
     * makes the two CSIDs equal.
     */
    p->to_directory = (lock->master_csid == 0u && res->master_csid == 0u) ? 1u : 0u;
    /*
     * Does this transmission WRITE the value block to the master (op-0x06)?
     * The lock-manager rule, WIRE-CONFIRMED (vms-727): the value block is
     * flushed on a CONVERT that DEMOTES a lock held at a write mode (PW/EX)
     * with LCK$M_VALBLK set. Target mode need not be NL -- a real VAX EX->CR
     * demote emitted op-0x06 -- so the test is "requested < granted", not
     * "requested == NL". An up-convert or a read-mode holder writes nothing
     * (a real VAX ignored a write attempted from a CR holder).
     *
     * AND A RELEASE OF A WRITE-MODE HOLDER (rd vms-d63): a real XQP's $DEQ of
     * its PW F11B$s lock carries the lock's value block, marked written, and
     * the master stores it (tools/cluster/f11b_ser_valblk_census.py: 1,472 of
     * 1,496 marked writes stored, 12 of 323 unmarked). $DEQ writes the block
     * of a lock held at PW or EX, as a conversion down from those modes does;
     * a lock still WAITING holds no mode it could write from.
     */
    /* rd vms-d63: the LKB's flags, in the LCK$M_ encoding a real request
     * carries at body[28:30] (lckdef.h values; the executive's own LCK_M_
     * bits are a different, internal numbering). Only the flags this LKB
     * really holds -- nothing is added for the wire. */
    p->req_flags = (uint16_t)(((lock->flags & LCK_M_VALBLK)  ? 0x0001u : 0u) |
                              ((lock->flags & LCK_M_NOQUEUE) ? 0x0004u : 0u) |
                              ((lock->flags & LCK_M_SYNCSTS) ? 0x0008u : 0u) |
                              ((lock->flags & LCK_M_SYSTEM)  ? 0x0010u : 0u));
    p->write_valblk = ((op == VMS_DLM_POST_CONVERT &&
                        (lock->flags & LCK_M_VALBLK) &&
                        lock->granted_mode >= LCK_K_PWMODE &&
                        lock->requested_mode < lock->granted_mode) ||
                       (op == VMS_DLM_POST_DEQ &&
                        (lock->flags & LCK_M_VALBLK) &&
                        !lock->waiting &&
                        lock->granted_mode >= LCK_K_PWMODE)) ? 1u : 0u;
    /*
     * ...and whether THIS NODE masters the resource (rd vms-3ac). Read off the
     * RSB here, like everything else, because this is the one place that holds
     * both the LKB and its resource block. dlm_proxy_post() REFUSES a post
     * carrying it: see vms_dlm_proxy.h, and the real VAX that bugchecked
     * INVLOCKID on a release addressed at a node that no longer mastered the
     * resource.
     */
    p->self_mastered = (res->master_csid != 0u &&
                        res->master_csid == vms_local_csid) ? 1u : 0u;
}

uint32_t vms_lock_dlm_proxy_self_mastered(void)
{
    uint32_t n;

    exec_lock(&vms_dlm_req_ops_lock);
    n = vms_dlm_proxy_self_mastered_n;
    exec_unlock(&vms_dlm_req_ops_lock);
    return n;
}

/* Count the refusal, and SAY the first one: a node silently not telling a peer
 * about a lock is the kind of thing that must be visible on a console. */
static void dlm_proxy_self_mastered_refuse(const struct vms_dlm_proxy_post *p)
{
    uint32_t first;

    exec_lock(&vms_dlm_req_ops_lock);
    first = (vms_dlm_proxy_self_mastered_n++ == 0u);
    exec_unlock(&vms_dlm_req_ops_lock);

    if (first)
        exec_console_printf(
            "%%DLM, not telling system %u about lock %u on '%s': THIS node "
            "masters that resource\n",
            (unsigned)p->dst_csid, (unsigned)p->req_lkid, p->resnam);
}

/*
 * dlm_proxy_post - hand one request to the cluster's DLM arm.
 *
 * Refuses to post without a lock id (VMS_DLM_LKID_UNSET, the codec's rule
 * enforced at the engine too: a placeholder lock id bugchecked a real VAX with
 * INVLOCKID). Refuses honestly when no ops are installed -- a node with no
 * cluster does not get to pretend it asked one. `post` is contractually
 * non-blocking and must not re-enter the lock manager.
 *
 * AND REFUSES A POST ABOUT A RESOURCE THIS NODE MASTERS (rd vms-3ac). The
 * addressee cannot hold a master copy of a lock whose master is here, so the
 * frame can only name a handle that node cannot resolve -- which is the second
 * INVLOCKID bugcheck this function exists to prevent, and this one was
 * measured on a real V7.3 node (tests/lab/captures/vms-3ac-invlockid-20261021).
 * The release/convert still completes LOCALLY, which is what a lock on a
 * resource this node masters means; nothing is lost by not sending it.
 */
static uint32_t dlm_proxy_post(const struct vms_dlm_proxy_post *p)
{
    struct vms_dlm_requester_ops ops = dlm_req_ops_get();

    if (p->req_lkid == 0 || p->dst_csid == 0)
        return SS__BADPARAM;
    if (p->self_mastered) {
        dlm_proxy_self_mastered_refuse(p);
        /*
         * THE STATUS DEPENDS ON WHAT WAS NOT SENT, and getting this wrong
         * trades a crashed peer for a hung caller. A RELEASE had nothing left
         * to tell anyone -- the local teardown is the release of a lock on a
         * resource this node masters -- so it succeeded. A REQUEST (ENQ) or a
         * CONVERT was NOT MADE, and reporting success for it would leave the
         * requester waiting for a grant nobody will ever send, so it fails
         * honestly and the caller sees it.
         */
        return (p->op == VMS_DLM_POST_DEQ) ? SS__NORMAL : SS__UNSUPPORTED;
    }
    if (ops.post == NULL)
        return SS__UNSUPPORTED;
    return ops.post(ops.ctx, p);
}

/*
 * lock_entry_free / resource_free - tear down and free one lock entry / resource.
 *
 * A lock entry owns a condition variable (wait_wq, init'd by exec_cv_init in the
 * $ENQ path) and a resource owns a mutex (res->lock, init'd by exec_lock_init in
 * resource_find_or_create). These MUST be paired with exec_cv_destroy /
 * exec_lock_destroy before the object is freed. On Linux exec_cv_destroy /
 * exec_lock_destroy are no-ops (a wait_queue/spinlock owns no external resource),
 * so routing every free through these helpers is behaviour-identical to the bare
 * exec_free(); on NetBSD they resolve to cv_destroy/mutex_destroy, without which
 * the kcondvar/kmutex leaks kernel resources on every free path. Same destroy-
 * then-free pattern as eflag's vms_common_ef_free (vms_eflag.c). Every free path
 * below (creation-failure rollback, DEQ via lock_put, proc/image rundown, module
 * cleanup) MUST go through these.
 */
static void lock_entry_free(struct vms_lock_entry *lock)
{
    exec_cv_destroy(&lock->wait_wq);
    exec_free(lock);
}

static void resource_free(struct vms_lock_resource *res)
{
    exec_lock_destroy(&res->lock);
    exec_free(res);
}

void vms_lock_cleanup(void)
{
    struct vms_lock_resource *res;
    struct vms_lock_entry *lock, *ltmp;
    exec_hash_node_t *tmp;
    int bkt;

    /* Free all resources and their lock entries */
    exec_lock(&vms_res_hash_lock);
    exec_hash_for_each_safe(vms_res_hash, bkt, tmp, res, hash_node) {
        /* Free lock entries on granted list */
        exec_list_for_each_entry_safe(lock, ltmp, &res->granted, res_granted) {
            exec_list_del(&lock->res_granted);
            lock_entry_free(lock);
        }
        /* Free lock entries on waiting list */
        exec_list_for_each_entry_safe(lock, ltmp, &res->waiting, res_waiting) {
            exec_list_del(&lock->res_waiting);
            lock_entry_free(lock);
        }
        /* Free the PROXY LKBs for resources this node does not master
         * (FC-P4.4) -- the third queue, same discipline as the other two. */
        exec_list_for_each_entry_safe(lock, ltmp, &res->proxies, res_proxy) {
            exec_list_del(&lock->res_proxy);
            lock_entry_free(lock);
        }
        exec_hash_del(&res->hash_node);
        resource_free(res);
    }
    vms_res_blocks = 0;
    exec_unlock(&vms_res_hash_lock);

    /*
     * ANY REMASTER ADOPTION STILL OPEN (rd vms-14fd). The locks it installed
     * were freed with every other lock above; what is left is the transaction
     * record and the reference it holds on the root resource -- and that
     * resource block is already gone, so the record is simply freed. An
     * executive shutting down tells nobody it adopted anything: there is no
     * 0x14, and there is no cluster left to send one to.
     */
    {
        struct dlm_adoption *a, *atmp;

        exec_lock(&vms_dlm_adopt_lock_g);
        exec_list_for_each_entry_safe(a, atmp, &vms_dlm_adoptions, link) {
            exec_list_del(&a->link);
            exec_free(a);
        }
        exec_unlock(&vms_dlm_adopt_lock_g);
    }

    /* Tear down the runtime-initialized locks (a no-op on Linux; a real
     * mutex_destroy on NetBSD -- paired with the exec_lock_init in
     * vms_lock_init). */
    exec_lock_destroy(&vms_dlm_adopt_lock_g);
    exec_lock_destroy(&vms_dlm_req_ops_lock);
    exec_lock_destroy(&vms_quorum_gate_lock);
    exec_lock_destroy(&vms_res_hash_lock);
    exec_lock_destroy(&vms_lock_id_lock);
}

/* ================================================================
 * Lock ID management (red-black tree)
 * ================================================================ */

static struct vms_lock_entry *lock_find_by_id(uint32_t lkid)
{
    exec_rbtree_node_t *node;

    exec_lock(&vms_lock_id_lock);
    node = exec_rbtree_first(&vms_lock_id_tree);
    while (node) {
        struct vms_lock_entry *entry = exec_rb_entry(node, struct vms_lock_entry, rb_node);
        if (lkid < entry->lkid)
            node = exec_rb_left(node);
        else if (lkid > entry->lkid)
            node = exec_rb_right(node);
        else {
            entry->refcount++;
            exec_unlock(&vms_lock_id_lock);
            return entry;
        }
    }
    exec_unlock(&vms_lock_id_lock);
    return NULL;
}

static void lock_put(struct vms_lock_entry *entry)
{
    exec_lock(&vms_lock_id_lock);
    entry->refcount--;
    if (entry->refcount <= 0) {
        /* Entry was removed from tree and last reference dropped */
        exec_unlock(&vms_lock_id_lock);
        lock_entry_free(entry);
        return;
    }
    exec_unlock(&vms_lock_id_lock);
}

/*
 * THE LOCK ID'S FORM IS THE WIRE'S, MEASURED (rd vms-ci.6 minted-form audit).
 * A lock id leaves this node in every cross-node request (the requester's own
 * handle) and every grant (the master's), and a real VAX keeps it and hands
 * it back. Every lock id a real VAX V7.3 put on the wire in the lab corpus
 * (8,713 requester handles in ops 0x01/0x07, 13,750 holder handles in 0x12)
 * has the same shape: a sequence byte 0x01..0x7f in bits 31:24, ZERO in bits
 * 23:16, and an index in bits 15:0 (at most 0x09f5 observed). OVMX minted a
 * bare counter (0x00000345), whose top byte is 0 -- a form no real node
 * sends, and the shape of value whose sibling (a port buffer name with a zero
 * high word) halted a real VAX2 with a VAXPORT bugcheck (rd vms-239).
 *
 * So: index 1..LKID_INDEX_MAX, cycling; the sequence byte 1..0x7f advances
 * each time the index wraps; a candidate already in the tree is skipped, so
 * an id is never handed out twice while it lives. Caller holds
 * vms_lock_id_lock.
 */
#define LKID_SEQ_SHIFT   24u
#define LKID_SEQ_MAX     0x7fu
#define LKID_INDEX_MAX   0x0fffu
static uint32_t vms_lkid_seq = 1u;

static int lock_id_taken_locked(uint32_t lkid)
{
    exec_rbtree_node_t *n = *exec_rbtree_root_link(&vms_lock_id_tree);

    while (n) {
        struct vms_lock_entry *e = exec_rb_entry(n, struct vms_lock_entry, rb_node);

        if (lkid < e->lkid)
            n = *exec_rb_left_link(n);
        else if (lkid > e->lkid)
            n = *exec_rb_right_link(n);
        else
            return 1;
    }
    return 0;
}

static uint32_t lock_id_mint_locked(void)
{
    uint32_t tries, lkid;

    for (tries = 0; tries < LKID_SEQ_MAX * LKID_INDEX_MAX; tries++) {
        if (vms_next_lock_id == 0u || vms_next_lock_id > LKID_INDEX_MAX) {
            vms_next_lock_id = 1u;
            vms_lkid_seq = (vms_lkid_seq >= LKID_SEQ_MAX) ? 1u
                                                         : vms_lkid_seq + 1u;
        }
        lkid = (vms_lkid_seq << LKID_SEQ_SHIFT) | vms_next_lock_id;
        vms_next_lock_id++;
        if (!lock_id_taken_locked(lkid))
            return lkid;
    }
    return 0u;   /* every id in the space is live: refused by the caller */
}

static void lock_insert_id(struct vms_lock_entry *entry)
{
    exec_rbtree_node_t **p, *parent = NULL;

    exec_lock(&vms_lock_id_lock);
    entry->lkid = lock_id_mint_locked();

    p = exec_rbtree_root_link(&vms_lock_id_tree);
    while (*p) {
        struct vms_lock_entry *e = exec_rb_entry(*p, struct vms_lock_entry, rb_node);
        parent = *p;
        if (entry->lkid < e->lkid)
            p = exec_rb_left_link(*p);
        else
            p = exec_rb_right_link(*p);
    }
    exec_rb_link_node(&entry->rb_node, parent, p);
    exec_rb_insert_color(&entry->rb_node, &vms_lock_id_tree);
    exec_unlock(&vms_lock_id_lock);
}

/*
 * lock_insert_id_at - insert a lock at a lock id the CLUSTER named, not one this
 * node minted (FC-P4.4).
 *
 * Used on exactly one path: a message from a master naming a req_lkid for which
 * this node holds no proxy LKB (vms_lock_dlm_xnode_grant_recv's reconstruct
 * case). req_lkid is by definition a lock id of THIS node, so it belongs in the
 * same lock-ID database as every other lock -- there is no second keyspace.
 *
 * Returns 0 on success, or -1 if that id is already taken (the caller then
 * refuses the message rather than minting a second lock under one handle).
 * A later local $ENQ can never collide with it: the minter skips live ids.
 */
static int lock_insert_id_at(struct vms_lock_entry *entry, uint32_t lkid)
{
    exec_rbtree_node_t **p, *parent = NULL;

    if (lkid == 0)
        return -1;

    exec_lock(&vms_lock_id_lock);
    p = exec_rbtree_root_link(&vms_lock_id_tree);
    while (*p) {
        struct vms_lock_entry *e = exec_rb_entry(*p, struct vms_lock_entry, rb_node);
        parent = *p;
        if (lkid < e->lkid)
            p = exec_rb_left_link(*p);
        else if (lkid > e->lkid)
            p = exec_rb_right_link(*p);
        else {
            exec_unlock(&vms_lock_id_lock);
            return -1;      /* already taken -- never two locks on one handle */
        }
    }
    entry->lkid = lkid;
    /* No counter to advance: lock_id_mint_locked() skips any id the tree
     * already holds, this one included. */
    exec_rb_link_node(&entry->rb_node, parent, p);
    exec_rb_insert_color(&entry->rb_node, &vms_lock_id_tree);
    exec_unlock(&vms_lock_id_lock);
    return 0;
}

static void lock_remove_id(struct vms_lock_entry *entry)
{
    exec_lock(&vms_lock_id_lock);
    exec_rb_erase(&entry->rb_node, &vms_lock_id_tree);
    exec_unlock(&vms_lock_id_lock);
}

/*
 * lock_unlink_from_res - take a lock off whichever of the resource's three
 * queues it is on. Caller holds res->lock. A proxy LKB is on res->proxies and
 * nowhere else (FC-P4.4), so its `waiting` flag says "pending at the master",
 * not "on the local waiting queue" -- test proxy FIRST.
 */
static void lock_unlink_from_res(struct vms_lock_entry *lock)
{
    if (lock->proxy)
        exec_list_del(&lock->res_proxy);
    else if (lock->waiting)
        exec_list_del(&lock->res_waiting);
    else
        exec_list_del(&lock->res_granted);
}

/* ================================================================
 * Resource management (hash table by name)
 * ================================================================ */

/*
 * resource_hash_key - the LOCAL BUCKET KEY for the resource database.
 *
 * This is a private index into this node's own hash table and NOTHING ELSE. It
 * is never sent, never compared against another node's value, and never used
 * to choose a directory node -- VMS's directory hash is a different quantity
 * that OVMX takes off the wire and never computes (vms_dlm_ldwv.h, Davis
 * p. 6-50). The seam's shared exec_jhash() was deleted with FC-P4.3 precisely
 * so there is no general-purpose "the hash function" left in the executive for
 * a future directory path to reach for by accident; what remains is these six
 * lines, inside the one function that names the bucket array.
 *
 * FNV-1a over the name's significant bytes: public-domain, unrelated to
 * anything VMS does, and its VALUE is unobservable outside this file (a lookup
 * confirms the name with res_name_eq), which is what makes it safe to be OVMX's
 * own choice.
 */
/*
 * OVER THE NAME'S COUNTED BYTES, NOT UP TO A NUL (rd vms-326). A VMS resource
 * name may contain NULs (RMS's file-access lock carries three), so hashing to
 * the first one would put every name of one file id on every volume in the
 * same bucket AND make them compare equal -- see resource_find_key().
 */
static uint32_t resource_hash_key(const char *name, uint32_t name_len)
{
    uint32_t h = 2166136261u;   /* FNV-1a offset basis */
    size_t i, n = name_len;

    if (n > 32u)
        n = 32u;
    for (i = 0; i < n; i++) {
        h ^= (uint32_t)(unsigned char)name[i];
        h *= 16777619u;         /* FNV-1a prime */
    }
    return h;
}

/*
 * ================================================================
 * THE RESOURCE IDENTITY (rd vms-b5b0)
 *
 * A VMS resource name does not identify a resource by itself. Two $ENQs name
 * the SAME resource only when they agree on four things (system services
 * reference, $ENQ; IDSM lock management):
 *
 *   the NAME;
 *   the PARENT resource -- a sublock's name is interpreted in the tree under
 *     its parent, so one name under two parents is two resources (observed
 *     LOCK.SUB.UNDER.OTHER on VAX V7.3 and Alpha V8.4, rd vms-a3d);
 *   the ACCESS MODE the lock was taken at;
 *   the UIC GROUP of the enqueuing process -- unless LCK$M_SYSTEM was given,
 *     which makes the name system-wide and its group 0.
 *
 * The last two used to be absent from this engine, which conflated two
 * resource domains that VMS keeps apart and -- the reason it had to be fixed
 * here -- left a resource block unable to say what its own identity ON THE
 * WIRE is. The directory hash is a function of exactly (group, mode, length,
 * name) (vms_dlm_hash.h), so routing a name this node touched first requires
 * the block to carry them, and carrying them per-REQUEST instead would mean
 * routing the second domain's lock by the first domain's hash: a lookup at the
 * wrong directory node, which is the grant storm.
 *
 * So every lookup states a full identity. `struct res_key` is that statement,
 * and the one name-only finder left (resource_find_by_name_any) is marked for
 * what it is: a diagnostic read that cannot name a domain.
 * ================================================================
 */
/*
 * ...AND THE NAME IS A COUNTED BYTE STRING (rd vms-326), which is the fifth
 * thing on that list and was missing. `name_len` is 1..31; a key whose length
 * is 0 is not a name at all and the callers refuse it before they get here.
 */
struct res_key {
    const char *name;
    uint32_t    name_len;               /* the name's counted length, 1..31 */
    struct vms_lock_resource *parent;   /* NULL for a root resource */
    uint16_t    group;                  /* 0 for a LCK$M_SYSTEM name */
    uint8_t     mode;                   /* PSL_C_* access mode */
};

/*
 * A COUNTED COMPARISON, and the reason is a measured defect, not tidiness.
 * `strncmp` stops at the first NUL in EITHER name, so the 26-byte RMS names
 *
 *   'RMS$' 1c 01 01 00 00 00 02 'SYSDSK1     ' 00 00 00
 *   'RMS$' 1c 01 01 00 00 00 02 'VAX1DATA    ' 00 00 00
 *
 * -- the same file id on two different volumes -- compared EQUAL, so one
 * resource block served both files and a lock on either blocked the other
 * (rd vms-acf3, rd vms-326). Length first, then memcmp over exactly that many
 * bytes.
 */
static int res_name_eq(const struct vms_lock_resource *res,
                       const struct res_key *k)
{
    if ((uint32_t)res->name_len != k->name_len)
        return 0;              /* a different LENGTH is a different name */
    return memcmp(res->name, k->name, k->name_len) == 0;
}

/* THE ONE LENGTH THIS ENGINE WILL HOLD (rd vms-326): a VMS resource name is
 * 1..31 bytes ($ENQ answers SS$_IVBUFLEN outside that), and 31 is also what
 * leaves the byte after the name NUL in a 32-byte block. Every caller checks
 * it at its own boundary; this is the structural floor under all of them, so a
 * block with a nonsense length cannot come into existence. */
#define VMS_RES_NAME_MAX 31u

static int res_name_len_ok(uint32_t name_len)
{
    return name_len != 0u && name_len <= VMS_RES_NAME_MAX;
}

/*
 * Is this block's name exactly these `len` bytes? (rd vms-326.) The same
 * counted test res_name_eq makes, for the paths that find a lock by HANDLE and
 * then check the name an answer carried -- `strncmp` would have accepted a
 * truncation of it. `len` 0 means the caller handed a NUL-terminated name.
 */
static int res_name_is(const struct vms_lock_resource *res, const char *name,
                       uint32_t len)
{
    if (name == NULL)
        return 0;
    if (len == 0u)
        len = (uint32_t)strnlen(name, VMS_RES_NAME_MAX + 1u);
    return (uint32_t)res->name_len == len &&
           memcmp(res->name, name, len) == 0;
}

static struct vms_lock_resource *resource_find_key(const struct res_key *k)
{
    struct vms_lock_resource *res;
    uint32_t key = resource_hash_key(k->name, k->name_len);

    exec_hash_for_each_possible(vms_res_hash, res, hash_node, key) {
        if (res->parent == k->parent && res->res_group == k->group &&
            res->res_mode == k->mode && res_name_eq(res, k))
            return res;
    }
    return NULL;
}

/*
 * THE FIRST BLOCK OF THIS NAME IN ANY DOMAIN -- a DIAGNOSTIC read only.
 *
 * The $DLM readback ioctls take a resource NAME from a caller that has no way
 * to state a group or an access mode, so they can only ever report on "the
 * block of that name", and when two domains hold one name they report the
 * first. That is honest for a readback (it reports a real block's real state)
 * and it is NOT acceptable for a routing or mastering decision: those take a
 * `res_key`. Nothing in this file may use this function to decide where a
 * frame goes.
 *
 * AND IT CAN ONLY ANSWER FOR A NAME A C STRING CAN SPELL (rd vms-326). The
 * caller hands a NUL-terminated name, so a resource whose name contains a NUL
 * -- an RMS file-access lock -- is not findable this way at all, and reporting
 * the block whose first NUL-terminated run matched would be reporting a
 * DIFFERENT resource. It is measured here as the counted name the caller could
 * have meant, and nothing else matches.
 */
static struct vms_lock_resource *resource_find_by_name_any(const char *name)
{
    struct vms_lock_resource *res;
    uint32_t len = (uint32_t)strnlen(name, 32);
    uint32_t key = resource_hash_key(name, len);

    exec_hash_for_each_possible(vms_res_hash, res, hash_node, key) {
        if (res->parent == NULL && (uint32_t)res->name_len == len &&
            memcmp(res->name, name, len) == 0)
            return res;
    }
    return NULL;
}

/*
 * HOW LONG THE NAME ON AN INBOUND CROSS-NODE REQUEST IS (rd vms-326). The wire
 * arm states the count it read at body[47]; 0 means a caller stated only the
 * NUL-terminated spelling, and an empty one means the request names no
 * resource at all -- which several paths below refuse.
 */
static uint32_t xnode_name_len(const struct vms_dlm_xnode_args *req)
{
    if (req->resnam_len != 0u)
        return (uint32_t)req->resnam_len;
    return (uint32_t)strnlen(req->resnam, sizeof(req->resnam));
}

/*
 * THE ROOT-RESOURCE KEY A CROSS-NODE REQUEST NAMES (rd vms-b5b0). The name and
 * the identity both come off the frame the wire arm parsed; a cross-node
 * request never names a parent (only a tree's ROOT is looked up, and a
 * sub-resource's request is addressed to the tree's master by its root).
 */
static struct res_key xnode_res_key(const struct vms_dlm_xnode_args *req)
{
    struct res_key k;

    k.name = req->resnam;
    k.name_len = xnode_name_len(req);
    k.parent = NULL;
    k.group = req->res_group;
    k.mode = req->res_mode;
    return k;
}

static struct vms_lock_resource *resource_find_or_create_key(const struct res_key *k)
{
    struct vms_lock_resource *res, *new_res;
    uint32_t key;

    if (!res_name_len_ok(k->name_len))
        return NULL;

    exec_lock(&vms_res_hash_lock);
    res = resource_find_key(k);
    if (res) {
        res->refcount++;
        exec_unlock(&vms_res_hash_lock);
        return res;
    }
    exec_unlock(&vms_res_hash_lock);

    /* Allocate outside spinlock so we can use a may-sleep allocation */
    new_res = exec_zalloc(sizeof(struct vms_lock_resource));
    if (!new_res)
        return NULL;

    /* Re-check under lock â another thread may have created it */
    exec_lock(&vms_res_hash_lock);
    res = resource_find_key(k);
    if (res) {
        res->refcount++;
        exec_unlock(&vms_res_hash_lock);
        /* Bare exec_free (NOT resource_free): new_res->lock is not init'd until
         * below, so there is no exec_lock_destroy to pair on this race path. */
        exec_free(new_res);
        return res;
    }

    /* The COUNTED name (rd vms-326), not a strscpy: the name may contain NULs
     * and strscpy would stop at the first one. The tail is left zero (the
     * block came from exec_zalloc), so the byte after the name is NUL and a
     * diagnostic printf of an ASCII name is still safe. */
    memcpy(new_res->name, k->name, k->name_len);
    new_res->name_len = (uint8_t)k->name_len;
    /* The identity the caller stated, which is the identity this block will
     * answer for on the wire for as long as it exists (rd vms-b5b0). */
    new_res->res_group = k->group;
    new_res->res_mode = k->mode;
    exec_list_head_init(&new_res->granted);
    exec_list_head_init(&new_res->waiting);
    exec_list_head_init(&new_res->proxies);   /* FC-P4.4 */
    memset(new_res->valblk, 0, LCK_VALBLK_SIZE);
    exec_lock_init(&new_res->lock);
    new_res->refcount = 1;
    /* A sub-resource keeps its parent resource alive for as long as it exists:
     * it holds one reference on it, given back when it is freed. */
    new_res->parent = k->parent;
    if (k->parent)
        k->parent->refcount++;

    key = resource_hash_key(k->name, k->name_len);
    exec_hash_add(vms_res_hash, &new_res->hash_node, key);
    vms_res_blocks++;
    exec_unlock(&vms_res_hash_lock);

    return new_res;
}

/*
 * THE MASTER'S DIRECTORY-ENTRY REMOVAL (rd vms-e09), read as the block is freed.
 *
 * A resource this node masters has an entry at its directory node naming this
 * node. When the block goes, VMS's master tells that node (a named cat-0x02
 * op-0x04, never answered: 8106 real removals, tests/lab/captures/
 * vms-e09-dir-remove-20261013/). Without it the entry outlives the resource,
 * the directory sends the next requester here with an 0xf8, and this node holds
 * nothing to serve it with (lab DC1b: OVMXB asked OVMXA five times, unanswered).
 *
 * Filled only when every fact is held: this node is the master, the block knows
 * its directory hash, the cluster's vector resolves that hash, and the node it
 * names is ANOTHER member. A resource this node is the directory for keeps its
 * entry in this node's own table; that is not a wire matter. Caller holds
 * vms_res_hash_lock (dir_resolve's documented context). Returns 1 when `p` is a
 * post to make once the lock is dropped.
 */
static uint32_t vms_dlm_dir_removes_posted;    /* handed to the DLM arm  */
static uint32_t vms_dlm_dir_removes_unposted;  /* the arm refused / absent */

uint32_t vms_lock_dlm_dir_removes_posted(void)
{
    uint32_t n;

    exec_lock(&vms_res_hash_lock);
    n = vms_dlm_dir_removes_posted;
    exec_unlock(&vms_res_hash_lock);
    return n;
}

uint32_t vms_lock_dlm_dir_removes_unposted(void)
{
    uint32_t n;

    exec_lock(&vms_res_hash_lock);
    n = vms_dlm_dir_removes_unposted;
    exec_unlock(&vms_res_hash_lock);
    return n;
}

static int dlm_dir_remove_fill(const struct vms_lock_resource *res,
                               struct vms_dlm_proxy_post *p)
{
    struct vms_dlm_requester_ops ops = dlm_req_ops_get();
    uint32_t dir = 0;

    if (res->master_csid == 0 || res->master_csid != vms_local_csid)
        return 0;
    /* `name_len` 0 is "this block has no name", which `name[0] == NUL` used
     * to stand for and cannot any more: a counted name may BEGIN with a NUL
     * (rd vms-326). */
    if (!res->hash_known || res->name_len == 0u || res->parent != NULL)
        return 0;   /* only a ROOT resource has a directory entry */
    if (ops.post == NULL || ops.dir_resolve == NULL)
        return 0;   /* no cluster: no directory node to tell */
    if (ops.dir_resolve(ops.ctx, res->dir_hash, &dir) != SS__NORMAL)
        return 0;
    if (dir == 0 || dir == vms_local_csid)
        return 0;
    /*
     * rd vms-c55: ONLY A DIRECTORY THAT HOLDS AN ENTRY IS TOLD TO DROP IT.
     * A resource mastered before the cluster committed a vector (or whose
     * directory was reached by no lookup) was registered nowhere. Telling the
     * directory to forget it is a removal VMS never sends -- the real V7.3
     * answers cat-0x02 op-0x19 (zero times VAX-to-VAX in the corpus) and
     * bugchecks LOCKMGRERR: 4 of 4 captured crashes carry exactly one such
     * removal, 0 of ~190 clean removals do.
     */
    if (res->dir_told_csid == 0u || res->dir_told_csid != dir)
        return 0;

    memset(p, 0, sizeof(*p));
    p->op         = VMS_DLM_POST_DIR_REMOVE;
    p->dst_csid   = dir;
    p->req_csid   = vms_local_csid;
    p->master_csid = vms_local_csid;
    dlm_post_set_resnam(p, res);
    p->dir_hash       = res->dir_hash;
    p->dir_hash_known = 1u;
    p->res_group      = res->res_group;
    p->res_acmode     = res->res_mode;
    p->to_directory   = 1u;
    return 1;
}

/*
 * rd vms-3ea: THE DIRECTORY-NODE TWIN OF THE REMOVAL ABOVE. When an idle root
 * resource was mastered HERE, any claim of it in this node's own table
 * (dir_claim_self, at first use) must go -- nothing goes on the wire for it --
 * because, left behind, it answers the
 * next system's lookup "this node masters it", and the engine masters a
 * resource nobody here holds. Same facts as dlm_dir_remove_fill, read off the
 * block before it is freed. Caller holds vms_res_hash_lock; the op takes only
 * its own leaf lock.
 */
static void dlm_dir_release_self(const struct vms_lock_resource *res)
{
    struct vms_dlm_requester_ops ops = dlm_req_ops_get();
    struct vms_dlm_dir_ask q;

    if (res->master_csid == 0 || res->master_csid != vms_local_csid)
        return;
    if (res->name_len == 0u || res->parent != NULL)
        return;                 /* only a ROOT resource is ever claimed */
    if (ops.dir_release_self == NULL)
        return;
    /*
     * NOT gated on re-resolving the directory. The claim was made under the
     * value the name routed by THEN; a peer's frame may since have replaced it
     * (dir_hash_store's "the function was wrong" path), and the new value can
     * direct elsewhere -- which left the claim behind, measured. The table
     * removes only an entry naming THIS node, so asking unconditionally can
     * take nothing away from anybody else.
     */
    memset(&q, 0, sizeof(q));
    q.name = res->name;
    q.name_len = res->name_len;
    q.group = res->res_group;
    q.mode = res->res_mode;
    q.hash = res->hash_known ? res->dir_hash : 0u;
    (void)ops.dir_release_self(ops.ctx, &q);
}

static void resource_release(struct vms_lock_resource *res)
{
    int i, has_valblk = 0, dir_remove = 0;
    struct vms_lock_resource *parent = NULL;
    struct vms_dlm_proxy_post rm;

    exec_lock(&vms_res_hash_lock);
    res->refcount--;
    /* A resource with a PROXY LKB on it is still in use by this node even
     * though it holds no local grant (FC-P4.4): the proxy is the requester-side
     * image of a lock the cluster holds for us, and freeing the RSB under it
     * would orphan the master's handle. */
    if (res->refcount <= 0 && exec_list_empty(&res->granted) &&
        exec_list_empty(&res->waiting) && exec_list_empty(&res->proxies)) {
        /* Preserve resource if it has a non-zero value block */
        for (i = 0; i < LCK_VALBLK_SIZE; i++) {
            if (res->valblk[i]) { has_valblk = 1; break; }
        }
        /*
         * ...and preserve it if the CLUSTER has told us this resource's
         * directory hash (FC-P4.3). A LEARNED value cannot be re-derived -- it
         * is a fact some system put on the wire (Davis p. 6-50) -- so
         * discarding the block that holds it would guarantee an
         * SS$_UNSUPPORTED the next time this node touches the resource, on
         * exactly the shared resources the cluster talks about most. This is
         * the resource database keeping what the cluster told it, which is
         * what VMS's own Resource Hash Table does (p. 6-49).
         *
         * A COMPUTED VALUE IS NOT A PRESERVATION REASON (rd vms-b5b0). It can
         * always be recomputed from the identity the next $ENQ states, so a
         * block holding one is reclaimed like any other idle block -- which
         * matters: every resource this node is the first to touch gets a
         * computed value, and preserving all of them would make the resource
         * database grow without bound for a process that locks many distinct
         * names.
         */
        /*
         * rd vms-3ea: NOBODY HOLDS IT, SO NOBODY MASTERS IT (Davis p. 6-31:
         * the master's RSB goes with the last lock, and with it the directory
         * entry). That is true whether or not this block is kept below for
         * its value block or a learned hash -- what is kept is DATA about the
         * name, never a claim about who masters it. So the directory is told
         * (or this node's own entry dropped) and the mastery forgotten here,
         * for every idle block; the next $ENQ resolves the master afresh.
         * Measured: a block kept with its master made node A, which held
         * nothing, grant node B's next request for its volume label.
         */
        if (res->master_csid != 0) {
            dir_remove = dlm_dir_remove_fill(res, &rm);
            dlm_dir_release_self(res);
            res->master_csid = 0;
            res->dir_told_csid = 0;
            res->dir_valid = 0;
        }
        if (!has_valblk && !(res->hash_known && !res->hash_computed)) {
            parent = res->parent;
            exec_hash_del(&res->hash_node);
            vms_res_blocks--;
            resource_free(res);
        }
    }
    exec_unlock(&vms_res_hash_lock);

    /* rd vms-e09: the removal leaves after the lock is dropped (`post` must not
     * be called where it could contend with the lock manager). A refusal is
     * counted: the entry then outlives the resource, as it did before. */
    if (dir_remove) {
        struct vms_dlm_requester_ops ops = dlm_req_ops_get();

        int ok = ops.post != NULL && ops.post(ops.ctx, &rm) == SS__NORMAL;

        exec_lock(&vms_res_hash_lock);
        if (ok)
            vms_dlm_dir_removes_posted++;
        else
            vms_dlm_dir_removes_unposted++;
        exec_unlock(&vms_res_hash_lock);
    }

    /* A freed sub-resource gives back the reference it held on its parent. */
    if (parent)
        resource_release(parent);
}

/* ================================================================
 * DLM resource directory + mastering -- the DIRECTORY RESOLVER (FC-P4.3)
 *
 * On OpenVMS the lock database is distributed: every resource tree is MASTERED
 * on one node, and to find the master a node routes a lookup to the tree's
 * DIRECTORY NODE, which holds the name->master mapping. The three outcomes are
 * the published ones (Davis p. 6-31; docs/research-dlm-directory-algorithm.md):
 *
 *   (1) the directory node is also the master -> it resolves the request;
 *   (2) it knows the master -> it answers with the master's CSID;
 *   (3) it knows no master -> it tells the requester to become the master.
 *       And if THIS node is the directory, absence of the root in its own
 *       database means nobody masters it and it assumes mastery (p. 6-31).
 *
 * WHICH NODE IS THE DIRECTORY is `ldwv[key mod n]`, key = the high 16 bits of
 * the resource's 32-bit wire hash (rd vms-4fb) -- the Lock Directory
 * Weight Vector the connection manager rebuilds at every state transition
 * (vms_dlm_ldwv.h), indexed by the resource name's 16-bit hash. The engine
 * reaches the vector through the injected `dir_resolve` op (vms_dlm_proxy.h),
 * so the lock manager holds no copy of the cluster's membership and there is
 * no second place for it to drift.
 *
 * WHERE THE VALUE COMES FROM, AND WHAT IS STILL REFUSED (rd vms-b5b0).
 *
 * The predecessor of this code was `exec_jhash(name) % n` over a static insmod
 * vector -- an OVMX hash standing in for VMS's, which is a DIFFERENT function.
 * Pointing it at a real cluster caused a reformation (commit 90b3bbbd), and the
 * same class of error with a placeholder hash of 0 produced the campaign's
 * 35-per-second grant storm: a lookup carrying the wrong hash makes the
 * directory node scan the wrong chain, miss the name, and take outcome (3) --
 * silently installing the SENDER as master of a resource somebody else already
 * masters (memory cluster-promotion-gap; research note SS3).
 *
 * So the value is EITHER one the cluster itself put on the wire for this exact
 * resource identity (p. 6-50: every directory lookup carries the sender's own
 * value, and the directory node uses the received one), written by
 * vms_lock_dlm_learn_dir_hash() from a parsed cat-0x02 frame, OR the one
 * vms_dlm_name_hash_proven() computes for the identity -- VMS's own function,
 * determined BLACK-BOX from the values real VMS nodes broadcast in the clear
 * and proven on names held out of the determination (Baron's ruling on rd
 * vms-dc2; src/kernel-core/vms_dlm_hash.h carries the provenance and the
 * coverage). It is never an OVMX hash standing in for VMS's, and never a
 * placeholder.
 *
 * AND FOR AN IDENTITY OUTSIDE THE PROVEN COVERAGE IT IS NEITHER: the enqueue
 * returns SS$_UNSUPPORTED and no frame is built. That costs this node locking
 * on resources at a supervisor-mode access mode, in a UIC group with bit 14 or
 * 15 set, or with a 23- or 29-byte name -- and costs it nothing else.
 * ================================================================ */

/*
 * This node's CSID (vms_local_csid). 0 is reserved for "unmastered"
 * (struct vms_lock_resource.master_csid), so the default is a non-zero OVMX
 * local placeholder. The VARIABLE and its insmod module parameter live in the
 * per-substrate rind (src/kernel/vms_module.c, src/kernel-netbsd/vms_netbsd.c)
 * -- module parameters are a host-module-lifecycle concern, not portable
 * executive logic (design record SS4). This core facility reads it through the
 * extern declaration in vms_internal.h. It is NOT a claim of a VMS-authentic
 * CSID value or layout (CLAUDE.md Rule 8) -- real CSIDs are assigned by the
 * connection manager at join, and re-pointing this at the CLUB's LEARNED local
 * CSID is FC-P4.8's glue.
 */

/*
 * How many learned directory hashes disagreed with a value already held for
 * the same resource name. See vms_lock_dlm_learn_dir_hash(): the first value
 * stands and the disagreement is counted, because a rising count falsifies
 * either the body[128:132] offset (rd vms-4fb) or the "one hash per
 * name, cluster-wide" property the whole scheme rests on. Written under
 * vms_res_hash_lock.
 */
static uint32_t vms_dlm_dir_hash_conflicts;

uint32_t vms_lock_dlm_dir_hash_conflicts(void)
{
    uint32_t n;

    exec_lock(&vms_res_hash_lock);
    n = vms_dlm_dir_hash_conflicts;
    exec_unlock(&vms_res_hash_lock);
    return n;
}

/*
 * THE LEARNER'S BOUND (rd vms-4e9). A learned hash is kept in a resource block,
 * and a block that holds one survives resource_release() -- so every distinct
 * root name a VMS member puts on the wire to this node used to leave a block
 * behind for good. A real V7.3 node puts ~1000 distinct root names on the wire
 * in minutes (the vms-4fb L1 capture: 939, most of them F11B$a allocation
 * names that never repeat), so a long-lived mixed cluster grew this table
 * without bound.
 *
 * The bound is on the LEARNER only: a hash for a name this node already holds
 * a block for is always recorded, and a new block is created for a learned
 * hash only while the table holds fewer than VMS_DLM_LEARN_RES_CAP blocks. A
 * real $ENQ is never refused by it. Past the bound the hash is simply not kept
 * -- the honest cost is the one the resolver already states for any unlearned
 * name -- and the refusal is counted. The value is an OVMX design choice, not
 * a VMS parameter (Rule 8): it is sized well above the L1 capture's whole
 * vocabulary.
 */
#define VMS_DLM_LEARN_RES_CAP 4096u

static uint32_t vms_dlm_dir_hash_learn_full;

uint32_t vms_lock_dlm_dir_hash_learn_full(void)
{
    uint32_t n;

    exec_lock(&vms_res_hash_lock);
    n = vms_dlm_dir_hash_learn_full;
    exec_unlock(&vms_res_hash_lock);
    return n;
}

/* May the learner keep a hash for this resource? Yes if a block for it already
 * exists, or if the table is under the bound. Otherwise counted, and no. */
static int dir_hash_learn_room(const struct res_key *k)
{
    int room;

    exec_lock(&vms_res_hash_lock);
    room = resource_find_key(k) != NULL ||
           vms_res_blocks < VMS_DLM_LEARN_RES_CAP;
    if (!room)
        vms_dlm_dir_hash_learn_full++;
    exec_unlock(&vms_res_hash_lock);
    return room;
}

/*
 * HOW MANY TIMES THE WIRE DISAGREED WITH A VALUE THIS NODE HAD COMPUTED
 * (rd vms-b5b0) -- the live falsification detector for the resource-name hash.
 *
 * The function in vms_dlm_hash.c is a determination from captured values, and
 * the two proof legs (1216 corpus rows, 55 pre-registered driven triples, 0
 * mismatches) are evidence, not a theorem. If some VMS component hashes an
 * identity differently from every one observed, the first frame that names the
 * same identity will carry a DIFFERENT value than the one this node computed --
 * and this counter is where that shows up, in production, on the first
 * occurrence. A rising count means the coverage masks in vms_dlm_hash.h are
 * claiming too much; nothing silently papers over it.
 *
 * The WIRE VALUE WINS in that case: it is the cluster's own fact about its own
 * resource, and this node's computed value is at best a prediction of it.
 * Written under res->lock, read under vms_res_hash_lock.
 */
static uint32_t vms_dlm_dir_hash_computed_wrong;

uint32_t vms_lock_dlm_dir_hash_computed_wrong(void)
{
    uint32_t n;

    exec_lock(&vms_res_hash_lock);
    n = vms_dlm_dir_hash_computed_wrong;
    exec_unlock(&vms_res_hash_lock);
    return n;
}

/*
 * dir_hash_store - record one directory hash on a resource. Caller holds
 * res->lock.
 *
 * `computed` says where the value came from: 0 for a value a system in this
 * cluster put ON THE WIRE for this exact identity, 1 for one this node computed
 * with vms_dlm_name_hash_proven(). Both are values this executive holds, and
 * both may ride a frame (rd vms-b5b0) -- but they are not the same FACT, so the
 * provenance is kept:
 *
 *   - a LEARNED value replaces a COMPUTED one, and the replacement is counted
 *     (above) if they differ: the wire is authoritative about its own cluster;
 *   - a COMPUTED value never replaces a LEARNED one;
 *   - a resource block is preserved past its last lock only for a LEARNED value
 *     (resource_release), because a computed one can always be recomputed.
 *
 * Returns SS$_NORMAL when the value is now held, SS$_BADPARAM when a DIFFERENT
 * value was already LEARNED for this identity (the caller counts it).
 */
static uint32_t dir_hash_store(struct vms_lock_resource *res, uint32_t dir_hash,
                               int computed)
{
    if (res->hash_known) {
        if (res->dir_hash == dir_hash) {
            /*
             * The wire AGREES with the value already held. Nothing changes --
             * in particular a COMPUTED value stays computed (rd vms-3ea). It
             * is still re-derivable from the identity, so it is still no
             * reason to keep an idle block (resource_release): flipping it to
             * "learned" here made every resource a peer had echoed back to us
             * immortal, and the immortal block kept its MASTER, so a later
             * $ENQ went to a master that held nothing -- a resource no system
             * holds has no master (Davis p. 6-31) -- and node B's MOUNT read
             * node A's long-gone volume as still mounted.
             */
            return SS__NORMAL;
        }
        if (computed)
            return SS__BADPARAM;          /* a learned value stands */
        if (res->hash_computed) {
            /* THE FUNCTION WAS WRONG ABOUT THIS IDENTITY, and the wire just
             * said so. Take the wire's value and count it. */
            vms_dlm_dir_hash_computed_wrong++;
            res->dir_hash = dir_hash;
            res->hash_computed = 0;
            res->dir_valid = 0;
            return SS__NORMAL;
        }
        /* The HELD value stands -- routing must not churn on a disagreement.
         * SS$_BADPARAM says "that is not the value this executive holds for
         * that name"; the caller's own counter is what makes it evidence. */
        return SS__BADPARAM;
    }
    res->dir_hash = dir_hash;
    res->hash_known = 1;
    res->hash_computed = computed ? 1u : 0u;
    /* A hash learned against the OLD vector says nothing about the new one;
     * the generation check in dir_resolve() re-runs the lookup anyway, but
     * clearing here keeps "cached" and "learned" from ever being confused. */
    res->dir_valid = 0;
    return SS__NORMAL;
}

/*
 * THE ROOT KEY A BY-NAME ENTRY POINT NAMES (rd vms-326).
 *
 * Every one of these entry points is reached from the DLM arm with a name that
 * came off a cat-0x02 frame, where it is COUNTED (body[47]) and may contain
 * NULs. `resnam_len` is that count; 0 is the legacy spelling for "the
 * NUL-terminated string", which is all an ASCII caller (and every host test)
 * ever states. Nothing here creates a resource.
 */
static struct res_key res_key_counted(const char *resnam, uint32_t resnam_len,
                                      uint16_t group, uint8_t mode)
{
    struct res_key k;

    k.name = resnam;
    k.name_len = resnam_len != 0u
                     ? resnam_len
                     : (uint32_t)strnlen(resnam, VMS_RES_NAME_MAX + 1u);
    k.parent = NULL;
    k.group = group;
    k.mode = mode;
    return k;
}

int vms_lock_dlm_name_in_use(const char *resnam, uint32_t resnam_len,
                             uint16_t group, uint8_t mode)
{
    struct res_key k;
    struct vms_lock_resource *res;
    int busy = 0;

    if (resnam == NULL)
        return 1;
    k = res_key_counted(resnam, resnam_len, group, mode);
    if (!res_name_len_ok(k.name_len))
        return 1;
    exec_lock(&vms_res_hash_lock);
    res = resource_find_key(&k);
    /* The same reads resource_release() makes under the same lock to decide
     * whether a resource is still in use. */
    if (res != NULL && (!exec_list_empty(&res->granted) ||
                        !exec_list_empty(&res->waiting) ||
                        !exec_list_empty(&res->proxies)))
        busy = 1;
    exec_unlock(&vms_res_hash_lock);
    return busy;
}

/* Defined with the router below (the rd vms-151 relabelling lives there). */
static int dlm_master_is_us(struct vms_lock_resource *res);
/* Defined with the directory router below: the value to route this resource
 * by -- held, or determined once and then held. Caller holds res->lock. */
static uint32_t dir_hash_for_routing(struct vms_lock_resource *res);

/*
 * vms_lock_dlm_name_mastered_here - does THIS node master the resource of this
 * name, right now? (rd vms-db2a.)
 *
 * The directory role asks before it answers a real VMS system's lookup: when
 * this node is the tree's master the faithful answer is not "you master it" and
 * not a redirect naming ourselves -- it is to RESOLVE the request as the master
 * (Davis p. 6-31 outcome (a), p. 6-51). This is the one read that decides it,
 * and it is a read of res->master_csid, the engine's own mastering record.
 *
 * `dlm_master_is_us` rather than a bare comparison, for the reason that function
 * documents (rd vms-151): a resource mastered before the cluster assigned this
 * node its CSID carries the previous identity, and it is still this node's.
 */
int vms_lock_dlm_name_mastered_here(const char *resnam, uint32_t resnam_len,
                                    uint16_t group, uint8_t mode)
{
    struct res_key k;
    struct vms_lock_resource *res;
    int mine = 0;

    if (resnam == NULL)
        return 0;
    k = res_key_counted(resnam, resnam_len, group, mode);
    if (!res_name_len_ok(k.name_len))
        return 0;
    exec_lock(&vms_res_hash_lock);
    res = resource_find_key(&k);
    if (res != NULL) {
        exec_lock(&res->lock);
        mine = (res->master_csid != 0 && dlm_master_is_us(res)) ? 1 : 0;
        exec_unlock(&res->lock);
    }
    exec_unlock(&vms_res_hash_lock);
    return mine;
}

/*
 * vms_lock_dlm_dir_hash_of - the directory hash value this executive holds for
 * a resource identity, if it holds one (rd vms-ed5; contract vms_dlm_proxy.h).
 *
 * The op-0x14 that announces an adopted tree carries the tree's hash at
 * body[128:132] in 68 of 68 real frames, and this is where it comes from: the
 * RSB's own `dir_hash`, which is EITHER the value some system in this cluster
 * put on the wire and vms_lock_dlm_learn_dir_hash() recorded, OR -- for a root
 * name inside the proven coverage -- the value dir_hash_for_routing() has
 * already determined and stored for routing. The same read the directory
 * resolution makes, and no new determination: a name outside the coverage, or
 * a resource this node does not hold, returns 0 and the frame carries zeros.
 *
 * Returns 1 and writes *out only when a real value exists. Creates nothing.
 */
int vms_lock_dlm_dir_hash_of(const char *resnam, uint32_t resnam_len,
                             uint16_t group, uint8_t mode, uint32_t *out)
{
    struct res_key k;
    struct vms_lock_resource *res;
    int have = 0;

    if (resnam == NULL || out == NULL)
        return 0;
    k = res_key_counted(resnam, resnam_len, group, mode);
    if (!res_name_len_ok(k.name_len))
        return 0;
    *out = 0u;
    exec_lock(&vms_res_hash_lock);
    res = resource_find_key(&k);
    if (res != NULL) {
        exec_lock(&res->lock);
        if (dir_hash_for_routing(res) == SS__NORMAL && res->hash_known) {
            *out = res->dir_hash;
            have = 1;
        }
        exec_unlock(&res->lock);
    }
    exec_unlock(&vms_res_hash_lock);
    return have;
}

uint32_t vms_lock_dlm_learn_dir_hash(const char *resnam, uint32_t resnam_len,
                                     uint16_t group, uint8_t mode,
                                     uint32_t dir_hash)
{
    struct res_key k;
    struct vms_lock_resource *res;
    uint32_t st;

    if (resnam == NULL)
        return SS__BADPARAM;
    k = res_key_counted(resnam, resnam_len, group, mode);
    /*
     * A LEARNED VALUE MUST BE FILED UNDER THE NAME THE $ENQ WILL ASK FOR
     * (rd vms-326). The name is counted here for the same reason the $ENQ path
     * counts it: filing an RMS file-access lock's hash under the 7-byte prefix
     * its first NUL ends would put the value on a resource block no lock ever
     * names, and leave the real one unroutable.
     */
    if (!res_name_len_ok(k.name_len))
        return SS__BADPARAM;
    if (!dir_hash_learn_room(&k))
        return SS__INSFMEM;

    res = resource_find_or_create_key(&k);
    if (res == NULL)
        return SS__INSFMEM;

    exec_lock(&res->lock);
    st = dir_hash_store(res, dir_hash, 0 /* learned off the wire */);
    exec_unlock(&res->lock);

    if (st != SS__NORMAL) {
        exec_lock(&vms_res_hash_lock);
        vms_dlm_dir_hash_conflicts++;
        exec_unlock(&vms_res_hash_lock);
    }

    /* Drop the reference resource_find_or_create took. A resource carrying a
     * learned hash survives the release (resource_release's preservation rule):
     * throwing the value away here would guarantee a refusal the next time this
     * node touches the name. */
    resource_release(res);
    return st;
}

/*
 * ==========================================================================
 * dir_resolve - which node is the DIRECTORY for this resource's root name.
 *
 * THE Rule-8 BOUNDARY, in one function, and rd vms-b5b0 moved it exactly once:
 *
 *   value     = the hash some system in this cluster put ON THE WIRE for this
 *               exact resource identity, if this node holds one; ELSE the value
 *               vms_dlm_name_hash_proven() computes over the identity as it
 *               rides the wire (group word, access mode, name length, name).
 *               The function is a BLACK-BOX DETERMINATION from values real VMS
 *               nodes broadcast in the clear, permitted by Baron's ruling on rd
 *               vms-dc2 and PROVEN on names held out of the determination
 *               (vms_dlm_hash.h; 55 of 55 pre-registered triples on a real V7.3
 *               wire, 0 mismatches, predictions committed first). For an
 *               identity OUTSIDE that proven coverage it is REFUSED -- never
 *               extrapolated -- because a wrong value makes the directory node
 *               scan the wrong chain, miss the name, and install the SENDER as
 *               master of a resource somebody else already masters: the
 *               35-per-second grant storm (memory cluster-promotion-gap).
 *   directory = ldwv[(value >> 16) mod n], through the injected `dir_resolve`
 *               op -- the connection manager's own Lock Directory Weight Vector
 *               (Davis p. 6-31/6-32; vms_dlm_ldwv.h). 0 means THIS node.
 *
 * WHAT RETIRED WITH IT (rd vms-3e3 conditions, rd vms-025/db2a interim):
 *
 *   THE ALL-OVMX GATE on routing (`dir_groundable`) is GONE. It existed because
 *   the only hash this node could produce for a novel name was OVMX's OWN
 *   (an FNV-1a spelling, condition 3's clean-room bridge), which must never
 *   reach a real VAX. There is now ONE function cluster-wide -- VMS's -- so a
 *   name maps to the same directory node whichever implementation is asking,
 *   which is the property p. 6-32 actually requires. Keeping a second hash for
 *   all-OVMX clusters would have made the mastering of every name CHANGE the
 *   moment a VAX joined (vms-3e3 condition 2 is "deterministic and identical
 *   across all OVMX nodes" -- one function satisfies it strictly better than
 *   two), so `dir_ground` and vms_dlm_ovmx_dir_hash() are deleted rather than
 *   kept behind a gate.
 *
 *   THE SOLE-DIRECTORY CONFINEMENT is gone from the routing decision too: the
 *   vector answers for every configuration now that the value exists for every
 *   covered identity.
 *
 * The rows:
 *   no resolver installed  -> *out_csid = 0 (this node), SS$_NORMAL. A node
 *                             with no cluster stack is alone: it is trivially
 *                             the directory and the master for everything, and
 *                             single-node locking is untouched.
 *   a SUB-resource         -> *out_csid = 0 (this node), SS$_NORMAL. Only a
 *                             tree's ROOT is ever looked up (p. 6-31/6-32), and
 *                             a resource block has a parent here ONLY when the
 *                             parent lock is a real LOCAL lock: a $ENQ under a
 *                             PROXY parent is named at the root instead
 *                             (vms_enq_core_ex). A local parent lock means this
 *                             node masters that tree, so it masters the
 *                             sub-resource -- which is the book's answer, not a
 *                             shortcut. No hash is computed for one: a
 *                             sub-resource's value is a property of its parent
 *                             too (rd vms-4fb finding 3) and none was ever
 *                             captured.
 *   no value, and the
 *     identity is outside
 *     the proven coverage  -> SS$_UNSUPPORTED. The honest floor.
 *   vector unusable        -> SS$_UNSUPPORTED (mid-transition, or the vector
 *                             was refused; vms_dlm_ldwv.h SS3).
 *   otherwise              -> the vector's answer; 0 means THIS node.
 *
 * The answer is cached in the RSB together with the vector GENERATION it came
 * from, so it is re-resolved the instant the vector changes -- which is what
 * "every rsb->dir_csid is invalidated on a vector change" means here, enforced
 * by construction rather than by remembering to walk the database (Davis
 * p. 6-33; vms_dlm_proxy.h `dir_generation`).
 * ==========================================================================
 */

/*
 * Is this node in a cluster at all, as far as the DIRECTORY is concerned? With
 * no resolver installed there is no vector and no other member: this node is
 * the directory and the master for every name, which is a real answer and not
 * a computed one.
 */
static int dlm_directory_installed(void)
{
    struct vms_dlm_requester_ops ops = dlm_req_ops_get();

    return ops.dir_resolve != NULL;
}

/*
 * THE VALUE FOR A RESOURCE THIS NODE HOLDS NONE FOR -- computed from the
 * resource's OWN identity, which is why that identity had to become part of the
 * resource block (rd vms-b5b0). Caller holds res->lock.
 *
 * Every argument is an executive read: the name the block was created with, and
 * the group and access mode the creating $ENQ (or the parsed frame) stated.
 *
 * AND THE NAME IS ITS COUNTED BYTES (rd vms-326), which is what makes the
 * bytes hashed here the same bytes this node puts at body[48:48+n] on the
 * wire. It used to be strnlen'd, and for the one name family VMS fills with
 * NULs -- the RMS file-access lock -- that hashed SEVEN bytes of a 26-byte
 * name and routed the lookup at whatever directory node the wrong value
 * named. MEASURED on the real thing, 1,130 of 1,130 real cat-0x02 frames:
 * with the counted name this function's value IS the value the real VAX put
 * at body[128:132] for the same identity (tools/cluster/
 * dlm_rms_name_hash_check.py, ctest cluster_host_dlm_rms_name_hash) -- a
 * black-box (input, output) check against values VMS broadcast in the clear,
 * the same evidence class the function was determined from.
 */
static uint32_t dir_hash_compute(const struct vms_lock_resource *res,
                                 uint32_t *out)
{
    uint32_t len = res->name_len;

    if (res->parent != NULL)
        return SS__UNSUPPORTED;     /* not a root name: never computed */
    if (vms_dlm_name_hash_proven(res->res_group, res->res_mode,
                                 (const uint8_t *)res->name, len,
                                 out) != VMS_DLM_HASH_OK)
        return SS__UNSUPPORTED;     /* outside the proven coverage */
    return SS__NORMAL;
}

/* The value to route this resource by: held, or computed and then held. Caller
 * holds res->lock. SS$_UNSUPPORTED when this executive can honestly produce
 * neither. */
static uint32_t dir_hash_for_routing(struct vms_lock_resource *res)
{
    uint32_t h = 0u;

    if (res->hash_known)
        return SS__NORMAL;
    if (dir_hash_compute(res, &h) != SS__NORMAL)
        return SS__UNSUPPORTED;
    return dir_hash_store(res, h, 1 /* computed */);
}

/* ==========================================================================
 * WHAT dir_resolve ANSWERS, AND WHY THERE ARE THREE ANSWERS (rd vms-b5b0, the
 * lab regression in PR #1578)
 *
 * It used to answer with an SS$_ status and a CSID, and "I cannot route this
 * resource" came back as SS$_UNSUPPORTED -- which the enqueue path handed
 * straight to the caller. On a REAL booted node with a cluster stack bound
 * that refusal reached the ACP: 74 file operations failed with SS$_UNSUPPORTED
 * (3658) and STARTUP.COM died on `%RMS-E-FNF ... SYS$STARTUP:VMS$VMS.DAT`.
 * Baron's ruling on rd vms-dc2 had already judged that answer: option (B),
 * refuse an $ENQ this node cannot route, is "NEVER (it breaks the product to be
 * pedantic about a hole that has no exposure yet)" -- option A, master it
 * LOCALLY and label it honestly, is the behaviour for a resource with no
 * routable value.
 *
 * So the three answers are the three real situations, and only one of them is
 * a refusal of anything:
 *
 *   DLM_DIR_THIS_NODE   this node is the resource's directory. Either the
 *                       vector said so for the value we hold, or the vector
 *                       HAS NO OTHER ANSWER TO GIVE -- every one of its entries
 *                       is ours (`dir_all_ours`), and then `value mod n` cannot
 *                       choose anyone else, so no value is needed to know it
 *                       (Davis p. 6-32: a system's own entries read 0 in its own
 *                       copy). That second case is what makes an uncovered
 *                       identity still reach this node's own directory table,
 *                       and so still be protected from the two-master hole, in
 *                       the configuration where every root resource is directed
 *                       here.
 *   DLM_DIR_ELSEWHERE   *out_csid is the directory node, from the vector,
 *                       indexed by a value this executive holds.
 *   DLM_DIR_UNROUTABLE  this executive cannot route this resource AT ALL, and
 *                       there are exactly two ways to be here:
 *                         - NO USABLE VECTOR. The node is forming or joining,
 *                           or a transition is in flight, so there is no
 *                           committed Lock Directory Weight Vector at all (it
 *                           is discarded at Phase 1 and filled at Phase 2 --
 *                           p. 6-33, pp. 7-40..42). This is the state the lab
 *                           node booted in.
 *                         - NO PROVABLE VALUE. The resource's identity is
 *                           outside the hash's PROVEN COVERAGE (vms_dlm_hash.h:
 *                           supervisor mode, a UIC group with bit 14/15 set, a
 *                           23- or 29-byte name) and the vector has more than
 *                           this node in it, so the question cannot be dodged.
 *                       The caller masters the resource LOCALLY, COUNTS which
 *                       of the two it was, and SAYS it on the console once.
 *                       NOTHING goes on the wire -- which is the invariant that
 *                       actually matters (INV-6 is about what this node
 *                       ASSERTS, and a local grant asserts nothing to anybody).
 *
 * THE HONEST RESIDUAL, named rather than hidden: a resource mastered locally
 * under DLM_DIR_UNROUTABLE is mastered locally, not cluster-wide. If a real VMS
 * member masters the same resource, there are two masters for it until a
 * rebuild re-masters it (FC-P5.3..5.5). That is the pre-rd-vms-b5b0 floor for
 * the set of resources this executive cannot route -- which the proof narrowed
 * from "every name OVMX touches first" to "an identity outside the coverage, or
 * a resource first touched while no vector is committed". It is not a new hole;
 * it is the old one, now narrow, counted and announced.
 * ========================================================================== */
enum dlm_dir_answer {
    DLM_DIR_THIS_NODE = 0,
    DLM_DIR_ELSEWHERE = 1,
    DLM_DIR_UNROUTABLE = 2
};

/*
 * HOW MANY RESOURCES WERE MASTERED LOCALLY BECAUSE THIS EXECUTIVE COULD NOT
 * ROUTE THEM, split by the reason -- the two counters that make the residual
 * above measurable instead of invisible (rd vms-b5b0). Written under
 * vms_res_hash_lock, read the same way.
 */
static uint32_t vms_dlm_dir_no_vector_n;
static uint32_t vms_dlm_dir_uncovered_n;
static uint8_t  vms_dlm_dir_said_no_vector;
static uint8_t  vms_dlm_dir_said_uncovered;

uint32_t vms_lock_dlm_dir_no_vector(void)
{
    uint32_t n;

    exec_lock(&vms_res_hash_lock);
    n = vms_dlm_dir_no_vector_n;
    exec_unlock(&vms_res_hash_lock);
    return n;
}

uint32_t vms_lock_dlm_dir_hash_uncovered(void)
{
    uint32_t n;

    exec_lock(&vms_res_hash_lock);
    n = vms_dlm_dir_uncovered_n;
    exec_unlock(&vms_res_hash_lock);
    return n;
}

/*
 * SAY IT ONCE, on the node's console (exec_kbackend.h's console seam -- printk
 * at KERN_ERR / printf(9), so it survives the product boot's console level and
 * is safe from this path's spinlock). ONCE, because the ACP asks about hundreds
 * of resources: the lab's 74 identical failure lines were noise, and a single
 * named line plus a counter is what a transcript can actually be read for.
 */
static void dlm_dir_say_once(uint8_t *said, const char *msg)
{
    if (*said)
        return;
    *said = 1u;
    exec_console_printf("%s\n", msg);
}

/* Count + announce one UNROUTABLE resource. Caller holds res->lock; the
 * counters take vms_res_hash_lock, which is the outer lock nowhere on this
 * path, so they are taken here and not around the console write. */
static void dlm_dir_note_unroutable(int no_vector)
{
    exec_lock(&vms_res_hash_lock);
    if (no_vector)
        vms_dlm_dir_no_vector_n++;
    else
        vms_dlm_dir_uncovered_n++;
    exec_unlock(&vms_res_hash_lock);

    if (no_vector)
        dlm_dir_say_once(&vms_dlm_dir_said_no_vector,
            "%DLM, no lock directory vector is committed yet: resources locked "
            "now are mastered on THIS NODE ONLY until a cluster transition "
            "completes");
    else
        dlm_dir_say_once(&vms_dlm_dir_said_uncovered,
            "%DLM, resource-name hash coverage: a resource's identity is "
            "outside the values a real VMS node has been observed hashing "
            "(docs/design-dlm-name-hash.md) -- it is mastered on THIS NODE "
            "ONLY, and no cluster-wide claim is made for it");
}

static enum dlm_dir_answer dir_resolve(struct vms_lock_resource *res,
                                       uint32_t *out_csid, int *why_no_vector)
{
    struct vms_dlm_requester_ops ops = dlm_req_ops_get();
    uint32_t gen, csid = 0;

    *out_csid = 0;
    if (why_no_vector != NULL)
        *why_no_vector = 0;
    if (ops.dir_resolve == NULL)
        return DLM_DIR_THIS_NODE;          /* cluster of one: nothing to resolve */
    if (res->parent != NULL)
        return DLM_DIR_THIS_NODE;          /* a sub-resource: see the note above */

    if (dir_hash_for_routing(res) != SS__NORMAL) {
        /*
         * No value, and none can be PROVEN for this identity. The vector can
         * still answer if every one of its entries is ours: `value mod n`
         * cannot choose anyone else, so this node is the directory whatever
         * the value would have been. Otherwise the question is unanswerable.
         */
        if (ops.dir_all_ours != NULL && ops.dir_all_ours(ops.ctx))
            return DLM_DIR_THIS_NODE;
        return DLM_DIR_UNROUTABLE;
    }

    gen = (ops.dir_generation != NULL) ? ops.dir_generation(ops.ctx) : 0u;
    if (res->dir_valid && res->dir_gen == gen) {
        *out_csid = res->dir_csid;
        return res->dir_csid != 0u ? DLM_DIR_ELSEWHERE : DLM_DIR_THIS_NODE;
    }

    if (ops.dir_resolve(ops.ctx, res->dir_hash, &csid) != SS__NORMAL) {
        /* A value we hold, and no vector to index with it. */
        if (why_no_vector != NULL)
            *why_no_vector = 1;
        return DLM_DIR_UNROUTABLE;
    }

    res->dir_csid = csid;                  /* 0 == this node (p. 6-32) */
    res->dir_gen = gen;
    res->dir_valid = 1;
    *out_csid = csid;
    return csid != 0u ? DLM_DIR_ELSEWHERE : DLM_DIR_THIS_NODE;
}

/* Where a $ENQ for this resource must be served (FC-P4.4). */
enum dlm_route {
    DLM_ROUTE_LOCAL  = 0,   /* this node masters it: the local engine serves */
    DLM_ROUTE_REMOTE = 1    /* mastered elsewhere: a PROXY LKB + a posted request */
};

/*
 * dlm_resolve_master - resolve the directory + master for a resource, mastering
 * it locally on first use.
 *
 * Called with res->lock held. The published three-outcome model (Davis
 * pp. 6-31/6-32; IDSM lock management):
 *
 *   known master, and it is us      -> LOCAL   (nothing to resolve, p. 6-32:
 *                                      one lookup per tree while we hold a lock)
 *   known master, and it is not us  -> REMOTE, addressed to THE MASTER
 *   unknown master, we are the      -> LOCAL, and we master it on first use
 *     directory node                  ("simply assumes mastery", p. 6-31)
 *   unknown master, someone else is -> REMOTE, addressed to THE DIRECTORY NODE,
 *     the directory node               which answers with the master, or with
 *                                      "you master it" (p. 6-31 outcomes a/b/c)
 *   unknown master, and the directory  -> REFUSED, SS$_UNSUPPORTED. In a
 *     cannot be resolved                 cluster that means this node has no
 *                                        wire-learned hash for this root name
 *                                        (FC-P4.3: never computed, never
 *                                        guessed) or the vector is not
 *                                        authoritative right now (a transition
 *                                        is in flight). An honest refusal; the
 *                                        caller returns it to $ENQ unchanged.
 *
 * `inbound` is nonzero when this is a request that ARRIVED from another node
 * rather than a local $ENQ; see the comment at the refusal below for the one
 * row it changes.
 *
 * *dst_csid receives the node the request must be addressed to on a REMOTE
 * route. Never a guess: it is either a master CSID the cluster told us
 * (grant_recv stores it) or the directory CSID the cluster's own weight vector
 * named for the cluster's own hash of this name.
 *
 * ROOT NAMES ONLY, and the engine does not yet know the difference. Only a
 * tree's ROOT is looked up: the whole tree is mastered where its root is, and
 * the master's CSID propagates down every branch (p. 6-31/6-32). The RSB model
 * here carries no parent link (the tree lives on the LKBs' parent_id), so every
 * resource is treated as a root. That over-counts lookups for a sub-resource;
 * it never mis-routes one, because a sub-resource's own hash resolves through
 * the same vector. Binding a child RSB to its root's master belongs with the
 * tree/rebuild work (FC-P4.6/FC-P5.5) and is recorded here so it is not lost.
 */
/*
 * IS THE NODE NAMED HERE US? -- and the identity this node used to have
 * (rd vms-151, MEASURED: a booted node founded generation 1 and its userland
 * stopped dead at the next $ENQ).
 *
 * Every resource this node mastered BEFORE the cluster existed carries
 * `master_csid == <the placeholder CSID the substrate booted with>`. The
 * instant the cluster assigns a real one, a bare `== vms_local_csid` stops
 * matching those resources and each is routed REMOTE -- to a node whose CSID no
 * cluster ever assigned to anybody. The request goes nowhere and never
 * completes: the executive is healthy, the circuits are open, and the userland
 * is wedged on a lock request addressed to a node that does not exist.
 *
 * WHAT CHANGED AND WHAT DID NOT. This node still masters exactly what it
 * mastered a moment ago; learning one's own cluster identity moves no resource.
 * Only the NAME of the node holding them changed. So the previous identity is
 * recognised as this node's, and the record is RELABELLED here -- under the
 * res->lock the caller already holds, one resource at a time, on the one path
 * that asks the question. That is deliberately not a sweep: a sweep would have
 * to take the resource hash from the connection manager's own fork-thread
 * callback, and this is the only place the stale label can do any harm.
 *
 * INV-6: this asserts nothing new. `master_csid` said "this node" before and
 * says "this node" after; a resource mastered ELSEWHERE, or by nobody, never
 * matches either value and is untouched. `vms_prev_local_csid` is 0 until an
 * identity is really replaced, and 0 means "unmastered" throughout this file,
 * so before that this test cannot fire at all.
 */
static int dlm_master_is_us(struct vms_lock_resource *res)
{
    if (res->master_csid == vms_local_csid)
        return 1;
    if (vms_prev_local_csid == 0u || res->master_csid != vms_prev_local_csid)
        return 0;
    res->master_csid = vms_local_csid;       /* the same node, its new name */
    return 1;
}

/* Route to a master this node already knows, or say there is none yet.
 * Returns 1 when the answer is settled (the two "known master" rows above). */
static int dlm_route_known_master(struct vms_lock_resource *res,
                                  enum dlm_route *route, uint32_t *dst_csid)
{
    if (res->master_csid == 0)
        return 0;
    if (dlm_master_is_us(res))
        return 1;                            /* LOCAL: we master it */
    *route = DLM_ROUTE_REMOTE;               /* straight to the known master */
    *dst_csid = res->master_csid;
    return 1;
}

/*
 * THIS NODE'S OWN LOCK DIRECTORY, CONSULTED BEFORE MASTERY IS ASSUMED
 * (rd vms-025 / vms-db2a / vms-b5b0; vms_dlm_proxy.h `dir_local_lookup`).
 *
 * THE HOLE IT CLOSED, MEASURED. With a real VAX in the membership the retired
 * all-OVMX gate made dir_resolve() answer "this node" for EVERY name, so this
 * engine mastered everything locally -- while the directory entries THIS NODE
 * HOLDS said otherwise. A VAX that locked a name first had its lookup answered
 * here and RECORDED here (rd vms-8219): this node's own directory truthfully
 * named the VAX as the master, and the next local $ENQ for that name mastered it
 * here as well. Two masters for one resource; the first shared file is corrupt.
 *
 * WHEN IT IS ASKED, AND WHY THAT IS NOW THE GENERAL CASE. The caller has just
 * resolved the resource's directory node THROUGH THE VECTOR and it came back as
 * THIS NODE (dlm_resolve_master). So this node is where that name's
 * name->master mapping lives (p. 6-50), and "my table has no entry for this
 * resource" really does mean "no system in this cluster masters it" -- which is
 * p. 6-31's outcome 3. That used to be true only in the interim SOLE-DIRECTORY
 * configuration, because without a hash the vector could not be consulted per
 * name; it is now true in EVERY configuration, and the confinement is retired
 * along with the gate.
 *
 * WHAT THIS FUNCTION IS. One read of the directory this node already holds,
 * plus the record of this node's own mastery when nobody else has it. It is
 * keyed by the resource's full IDENTITY (name, UIC group, access mode): the
 * table holds entries for every resource domain this node directs, and
 * answering across domains would route one domain's lock request at another
 * domain's master.
 *
 * Caller holds res->lock. Returns 1 when the route is SETTLED.
 */
static int dlm_route_own_directory(struct vms_lock_resource *res,
                                   enum dlm_route *route, uint32_t *dst_csid,
                                   uint32_t *status)
{
    struct vms_dlm_requester_ops ops = dlm_req_ops_get();
    struct vms_dlm_dir_local a;
    struct vms_dlm_dir_ask q;
    uint32_t name_len;

    *status = SS__NORMAL;
    if (ops.dir_local_lookup == NULL)
        return 0;
    name_len = res->name_len;   /* counted, never strnlen'd (rd vms-326) */
    if (name_len == 0u)
        return 0;

    memset(&q, 0, sizeof(q));
    q.name = res->name;
    q.name_len = name_len;
    q.group = res->res_group;
    q.mode = res->res_mode;
    /* The value this node holds for it, if any: dir_resolve() has just stored
     * one (learned or computed), and a self-claim recorded WITH it is an entry
     * a real VAX's later lookup can be answered from completely. */
    q.hash = res->hash_known ? res->dir_hash : 0u;

    memset(&a, 0, sizeof(a));
    if (ops.dir_local_lookup(ops.ctx, &q, &a) != SS__NORMAL)
        return 0;              /* no table, or it cannot answer honestly */

    if (a.is_self || a.master_csid == 0u) {
        /*
         * NO SYSTEM MASTERS IT YET and this node is its directory: p. 6-31's
         * "simply assumes mastery". The mastery is also RECORDED in this node's
         * own directory, so a reader of that directory sees what the engine
         * sees.
         *
         * AND A FAILED RECORD IS NOT A FAILED $ENQ. The record is belt-and-
         * braces, not the protection: the directory role's FIRST question
         * about an incoming lookup is the ENGINE's own mastering record
         * (vms_lock_dlm_name_mastered_here), which needs no table entry, so a
         * name this node masters is answered "this node masters it" whether or
         * not the claim fit. Refusing the $ENQ because a fixed-size table was
         * full would turn a bounded table into a node that stops locking --
         * a worse failure than the one it would be guarding against, and one
         * the guard is not needed for. The table counts the refusal
         * (full_refusals) and this node masters the name, as it always did.
         */
        if (ops.dir_claim_self != NULL)
            (void)ops.dir_claim_self(ops.ctx, &q);
        res->master_csid = vms_local_csid;
        *route = DLM_ROUTE_LOCAL;
        *dst_csid = 0;
        return 1;
    }

    /*
     * ANOTHER SYSTEM MASTERS IT, and this node's own directory is where that
     * fact came from. Route the request THERE (p. 6-32: the RSB's master CSID
     * is why the next $ENQ in the tree goes straight to the master).
     *
     * THE HASH IS THE OTHER HALF AND IT IS NOT OPTIONAL. The frame that carries
     * this request also carries body[128:132], and the only value that may go
     * there is one the cluster itself produced for this exact name. The
     * directory entry carries the value off the frame that created it; it is
     * recorded on the RSB here (the same store the wire learner uses) so the
     * post is built from an executive read like every other field. With no such
     * value -- an entry created by a registration frame, which carries no
     * learnable hash -- the request is REFUSED rather than sent with a zero:
     * that zero made a real VAX install OVMX as master of resources it did not
     * master, at 35 frames a second.
     */
    if (a.dir_hash_known && a.dir_hash != 0u)
        (void)dir_hash_store(res, a.dir_hash, 0 /* learned */);
    /*
     * ...and if the entry carried none (a registration frame carries no
     * learnable hash), the value this node routes by is the one it COMPUTED for
     * this identity -- the same value dir_resolve() just resolved the directory
     * with, already stored on the block. `hash_known` is therefore set by the
     * time we get here in every served case; the refusal below is the honest
     * floor for an identity outside the proven coverage, which is the one way
     * this node can hold no value at all.
     */
    if (!res->hash_known) {
        *status = SS__UNSUPPORTED;
        return 1;
    }
    res->master_csid = a.master_csid;
    *route = DLM_ROUTE_REMOTE;
    *dst_csid = a.master_csid;
    return 1;
}

static uint32_t dlm_resolve_master(struct vms_lock_resource *res, int inbound,
                                   enum dlm_route *route, uint32_t *dst_csid)
{
    enum dlm_dir_answer where;
    uint32_t dir = 0, st;
    int no_vector = 0;

    *route = DLM_ROUTE_LOCAL;
    *dst_csid = 0;

    if (dlm_route_known_master(res, route, dst_csid))
        return SS__NORMAL;

    where = dir_resolve(res, &dir, &no_vector);
    if (where == DLM_DIR_UNROUTABLE) {
        /*
         * THIS EXECUTIVE CANNOT ROUTE THIS RESOURCE: no committed vector, or
         * no provable value for its identity. It is mastered HERE -- Baron's
         * option A on rd vms-dc2, honestly labelled -- and NOT refused: a
         * refusal reaches the ACP and takes the node's own file system with it
         * (the PR #1578 lab regression; see the note above dir_resolve).
         *
         * Counted and said once, so the residual is visible in a transcript
         * instead of being a silent local-only lock. NOTHING is put on the
         * wire for it, which is the invariant that matters: this node asserts
         * nothing to anybody about a resource it could not route.
         */
        dlm_dir_note_unroutable(no_vector);
        res->master_csid = vms_local_csid;
        return SS__NORMAL;
    }
    if (where == DLM_DIR_ELSEWHERE && dir != vms_local_csid) {
        if (inbound) {
            /*
             * WHY AN INBOUND REQUEST IS NOT ROUTED BY THIS NODE'S VECTOR. A
             * cross-node request arrived HERE because the SENDER resolved the
             * directory and the cluster addressed it at this node -- that
             * routing decision is a fact this node RECEIVED, and re-deriving
             * it is not required to honour it. It is served, or refused, as
             * the master role decides (enq_inbound_not_master), which is what
             * reporting the remote route below does.
             */
            *route = DLM_ROUTE_REMOTE;
            *dst_csid = dir;
            return SS__NORMAL;
        }
        *route = DLM_ROUTE_REMOTE;           /* the lookup goes to the directory */
        *dst_csid = dir;
        return SS__NORMAL;
    }

    /*
     * THIS NODE IS THE DIRECTORY FOR THIS RESOURCE (`dir == 0` is the vector's
     * own way of saying "your entry", p. 6-32; `dir == vms_local_csid` is the
     * same fact through a resolver that names us explicitly) -- so the directory
     * this node HOLDS is the authority on who masters it, and it is consulted
     * BEFORE mastery is assumed (rd vms-025/vms-b5b0). An entry naming another
     * system routes the request there; no entry is p. 6-31's "no master", and
     * then this node assumes mastery and records the claim.
     *
     * An INBOUND request is not routed by this node's directory: it arrived
     * here because the SENDER's cluster addressed it here, and that decision is
     * a fact this node received (the same reasoning as the refusal above). It
     * is served, or refused, as the master role decides.
     *
     * A SUB-RESOURCE IS NOT IN ANY DIRECTORY (rd vms-623). Only ROOT resources
     * are (Davis p. 6-29), and a tree has one master: dir_resolve() answers
     * "this node" for a sub only because its tree is mastered here (a sub of a
     * tree mastered elsewhere already took that master above, rd vms-b67a).
     * Looking the sub's NAME up here as if it were a root asked a question
     * that has no answer, and claiming it recorded an entry nothing ever
     * releases (dlm_dir_release_self takes back only roots). Measured on the
     * cluster web demo's Node A (V0.7-15 preflight on a30f53d81): every ACP
     * access takes the XQP's F11B$s<fid> sub-lock (rd vms-d63); the first ones
     * claimed F11B$s<fid> under the substrate's placeholder CSID 1, and once the
     * cluster assigned this node 0x00010002 the next lookup found that entry,
     * read it as ANOTHER system's mastery with no hash, and refused the $ENQ
     * SS$_UNSUPPORTED -- the ACP access failed, IMGACT reported
     * %IMGACT-F-IMGNOTFND for DCL.EXE, and the node did not boot.
     */
    if (!inbound && res->parent == NULL &&
        dlm_route_own_directory(res, route, dst_csid, &st))
        return st;

    /* Nobody masters it and we are its directory: master it here ("simply
     * assumes mastery", p. 6-31). */
    res->master_csid = vms_local_csid;
    return SS__NORMAL;
}

/* ================================================================
 * Lock compatibility checking
 * ================================================================ */

/*
 * IS THIS PROXY LKB A LOCK THE CLUSTER HAS GRANTED US? (rd vms-5cd)
 *
 * A fresh proxy is `waiting` -- pending AT THE MASTER (dlm_proxy_alloc) -- and
 * granted at NL, which only a message from the master raises
 * (vms_lock_dlm_xnode_grant_recv clears `waiting` and writes the mode, and does
 * so only for a non-NL grant). So these two fields, read together, are the
 * engine's own record of "the cluster says we hold this", and nothing else in
 * this file may assert it.
 *
 * A PENDING proxy is deliberately NOT a holder: nobody has granted it, and
 * treating it as one would block requests on the strength of a lock this node
 * does not have.
 */
static int proxy_is_held(const struct vms_lock_entry *lock)
{
    return lock->proxy && !lock->waiting &&
           lock->granted_mode != LCK_K_NLMODE;
}

uint32_t vms_lock_dlm_proxy_compat_blocks(void)
{
    return vms_dlm_proxy_compat_blocks_n;
}

/* The GRANTED queue's half of the answer: every lock this node has granted
 * locally or on behalf of another system. Caller holds res->lock. */
static int granted_queue_compatible(const struct vms_lock_resource *res,
                                    uint32_t requested,
                                    const struct vms_lock_entry *exclude)
{
    const struct vms_lock_entry *granted;

    exec_list_for_each_entry(granted, &res->granted, res_granted) {
        if (granted == exclude)
            continue;
        if (!compat[requested][granted->granted_mode])
            return 0;
    }
    return 1;
}

/* The PROXY queue's half: every lock the CLUSTER has granted this node and
 * that this node still carries as a requester-side image. Caller holds
 * res->lock. */
static int held_proxies_compatible(const struct vms_lock_resource *res,
                                   uint32_t requested,
                                   const struct vms_lock_entry *exclude)
{
    const struct vms_lock_entry *held;

    exec_list_for_each_entry(held, &res->proxies, res_proxy) {
        if (held == exclude || !proxy_is_held(held))
            continue;
        if (!compat[requested][held->granted_mode])
            return 0;
    }
    return 1;
}

/*
 * Check if a lock at mode 'requested' is compatible with EVERY lock this node
 * holds on the resource (excluding 'exclude') -- the granted queue AND the
 * proxies the cluster has granted us. See "the PROXY LKB" at the top of this
 * file for why the second queue is in this answer: without it a tree handed to
 * this node is decided against an EMPTY picture, which granted EX over a CR
 * this node's own process held (rd vms-5cd, measured twice).
 */
static int lock_compatible(struct vms_lock_resource *res,
                           uint32_t requested,
                           struct vms_lock_entry *exclude)
{
    if (!granted_queue_compatible(res, requested, exclude))
        return 0;
    if (!held_proxies_compatible(res, requested, exclude)) {
        vms_dlm_proxy_compat_blocks_n++;
        return 0;
    }
    return 1;
}

/* ================================================================
 * Deadlock detection (wait-for graph iterative BFS)
 * ================================================================ */

#define MAX_DEADLOCK_DEPTH 16

/*
 * Check if granting 'lock' would create a deadlock.
 *
 * Walk the wait-for graph iteratively using a fixed-size stack to
 * avoid recursive spinlock acquisition (the old recursive version
 * would exec_lock(&proc->lock_list_lock) while already holding
 * another proc's lock_list_lock, risking ABBA deadlock).
 *
 * Strategy: use exec_trylock on proc->lock_list_lock. If we can't get it,
 * conservatively assume potential deadlock at that branch (safe
 * because false positives just cause SS$_DEADLOCK, which the caller
 * retries or reports).
 */
static struct vms_proc *dlm_delivery_proc_get(void);

/* Upper bound on wait-for edges one search may visit. The stack bounds DEPTH,
 * not WORK: a cycle that does not pass through the requester re-pushes the same
 * locks forever (measured in the lab, rd vms-ci.6 ev11: CPU 0 spun here with
 * res->lock held -- an RCU stall -- the moment a local CONVERT queued behind a
 * remote system's EX). */
#define MAX_DEADLOCK_STEPS 256
static uint32_t deadlock_budget_hits;   /* searches that ran out of budget */

uint32_t vms_lock_deadlock_budget_hits(void)
{
    return deadlock_budget_hits;
}

static int check_deadlock(struct vms_lock_entry *lock,
                           int depth __attribute__((unused)))
{
    struct vms_proc *origin_proc = lock->proc;
    struct vms_proc *delivery = dlm_delivery_proc_get();
    struct vms_lock_entry *stack[MAX_DEADLOCK_DEPTH];
    int sp = 0;
    int steps = 0;

    stack[sp++] = lock;

    while (sp > 0) {
        struct vms_lock_entry *cur = stack[--sp];

        /* Out of budget: report no deadlock rather than spin. A real cycle
         * missed here keeps its waiters waiting -- never a fabricated
         * SS$_DEADLOCK, and never a wedged CPU. */
        if (++steps > MAX_DEADLOCK_STEPS) {
            deadlock_budget_hits++;
            return 0;
        }
        struct vms_lock_resource *res = cur->resource;
        struct vms_lock_entry *granted;

        /*
         * For each granted lock on cur's resource that blocks cur,
         * check if the blocking process is also waiting somewhere.
         * Note: res->lock is already held by the caller (vms_ioctl_enq
         * or vms_ioctl_convert) for the initial resource. For other
         * resources in the chain, we only read the granted list under
         * trylock to avoid lock-order inversions.
         */
        exec_list_for_each_entry(granted, &res->granted, res_granted) {
            if (compat[cur->requested_mode][granted->granted_mode])
                continue;  /* This one doesn't block us */

            /* Direct cycle: blocker is the original requester */
            if (granted->proc == origin_proc)
                return 1;  /* Deadlock! */

            /* A lock held FOR ANOTHER SYSTEM (the cluster delivery process
             * owns every remote holder's lock here, FC-P4.4/vms-c27). That
             * one owner stands for many systems, so its other waiting locks
             * are NOT this blocker's wait-for edges -- following them would
             * chain unrelated systems together (and loop: two remote systems
             * contending for one resource are both "the delivery process").
             * A cycle through another node is the distributed search's to
             * find (H11), not this node-local one's. */
            if (delivery != NULL && granted->proc == delivery)
                continue;
            if (granted->proc == NULL)
                continue;

            /* Check if the blocking process has any waiting locks */
            if (!exec_trylock(&granted->proc->lock_list_lock))
                continue;  /* Can't get lock — skip this branch */

            {
                struct vms_lock_entry *their_lock;
                exec_list_for_each_entry(their_lock, &granted->proc->locks, proc_list) {
                    /* A QUORUM-STALLED wait is not a wait-FOR edge (FC-P8.1):
                     * it is blocked on the cluster's votes, not on a lock any
                     * process in this graph holds, and following it would
                     * manufacture cycles out of a cluster-wide stall. */
                    if (their_lock->quorum_stall)
                        continue;
                    if (their_lock->waiting && sp < MAX_DEADLOCK_DEPTH) {
                        if (their_lock->proc == origin_proc) {
                            exec_unlock(&granted->proc->lock_list_lock);
                            return 1;  /* Deadlock! */
                        }
                        stack[sp++] = their_lock;
                    }
                }
            }
            exec_unlock(&granted->proc->lock_list_lock);
        }
    }

    return 0;
}

/* ================================================================
 * Grant waiting locks after a dequeue or conversion
 * ================================================================ */

/*
 * Queue a completion AST for a waiter that was just granted. This is the
 * async ($ENQ, no LCK_M_SYNC) path: the caller returned immediately with the
 * request queued, and asked to be notified via astadr when the lock is
 * finally granted. Delivered through the process's user-mode AST queue, which
 * userspace drains via VMS_IOCTL_DELIVERAST.
 *
 * Skipped for a sync waiter (LCK_M_SYNC): that caller is blocked in-kernel in
 * enq_wait_sync() and is woken directly, so there is nobody to drain an AST.
 * Skipped when no astadr was supplied.
 *
 * Called with res->lock held (from try_grant_waiters); allocates non-sleeping
 * and nests ast_state->lock inside res->lock (same order as
 * notify_blocking_asts, so no new lock-order inversion).
 */
static void queue_completion_ast(struct vms_lock_entry *lock)
{
    struct vms_ast_entry *ast;
    struct vms_ast_state *ast_state;

    /* No astadr, a sync waiter (woken directly instead), or a lock owned by no
     * local process -- a reconstructed PROXY LKB, which is the NODE's record of
     * a cluster-held lock and has no process to deliver to (FC-P4.4). */
    if (!lock->astadr || (lock->flags & LCK_M_SYNC) || !lock->proc)
        return;

    ast = exec_zalloc_atomic(sizeof(*ast));
    if (!ast)
        return;

    ast->astadr = lock->astadr;
    ast->astprm = lock->astprm;
    ast->acmode = PSL_C_USER;

    ast_state = &lock->proc->ast[PSL_C_USER];
    exec_lock(&ast_state->lock);
    if (ast_state->count < VMS_AST_MAX_PER_MODE) {
        exec_list_add_tail(&ast->list, &ast_state->pending);
        ast_state->count++;
        exec_unlock(&ast_state->lock);
        /* Async delivery (vms-feb): wake the lock's process if it is
         * hibernating so its $HIBER drains and runs this completion AST. After
         * ast_state->lock is dropped (hiber_lock must nest OUTSIDE it); res->lock
         * is still held, hiber_lock under it is a fresh edge. */
        vms_ast_notify_arrival(lock->proc);
    } else {
        exec_free(ast);
        exec_unlock(&ast_state->lock);
    }
}

static void try_grant_waiters(struct vms_lock_resource *res)
{
    struct vms_lock_entry *waiter, *tmp;

    exec_list_for_each_entry_safe(waiter, tmp, &res->waiting, res_waiting) {
        /*
         * A QUORUM-STALLED waiter is not grantable by a release (FC-P8.1). Its
         * wait has nothing to do with this resource's holders, so letting some
         * other process's $DEQ grant it would be the executive granting a
         * clustered lock during a quorum hang -- the exact thing the hang
         * exists to prevent. Only vms_lock_quorum_resume() clears the mark, and
         * FIFO order is preserved either way (this `break` is the same one the
         * incompatible case takes).
         */
        if (waiter->quorum_stall)
            break;
        if (lock_compatible(res, waiter->requested_mode, NULL)) {
            /* Grant it */
            exec_list_del(&waiter->res_waiting);
            waiter->granted_mode = waiter->requested_mode;
            waiter->waiting = 0;
            exec_list_add_tail(&waiter->res_granted, &res->granted);

            /* Copy resource value block if requested */
            if (waiter->flags & LCK_M_VALBLK)
                memcpy(waiter->valblk, res->valblk, LCK_VALBLK_SIZE);

            /*
             * Signal completion. Async waiters get a completion AST;
             * sync ($ENQW) waiters blocked in enq_wait_sync() are woken.
             * Both are cheap and safe under res->lock.
             *
             * The grant_state write and the wake both happen under res->lock --
             * the SAME lock the sync waiter holds across exec_cv_wait_timeout --
             * so the cv-idiom in enq_wait_sync is lost-wakeup-free (a waiter is
             * already enqueued on wait_wq before it drops res->lock, and this
             * waker cannot set grant_state or wake until it holds res->lock).
             */
            queue_completion_ast(waiter);
            waiter->grant_state = SS__NORMAL;
            exec_cv_broadcast(&waiter->wait_wq);
        } else {
            /* FIFO: stop at first non-grantable waiter
             * (VMS actually checks all waiters, but FIFO is simpler
             *  and prevents starvation) */
            break;
        }
    }
}

/*
 * Send blocking AST notifications to granted lock holders when
 * a new request is blocked.
 */
static void notify_blocking_asts(struct vms_lock_resource *res,
                                 struct vms_lock_entry *blocked)
{
    struct vms_lock_entry *granted;

    exec_list_for_each_entry(granted, &res->granted, res_granted) {
        if (!compat[blocked->requested_mode][granted->granted_mode] &&
            granted->blkastadr) {
            /*
             * Queue a blocking AST for the granted lock's process.
             * The blocking AST tells the process "someone is waiting
             * for your resource -- consider releasing or downgrading."
             */
            struct vms_ast_entry *ast;
            struct vms_ast_state *ast_state;

            ast = exec_zalloc_atomic(sizeof(*ast));
            if (!ast)
                continue;

            ast->astadr = granted->blkastadr;
            ast->astprm = granted->lkid;
            ast->acmode = PSL_C_USER;

            ast_state = &granted->proc->ast[PSL_C_USER];
            exec_lock(&ast_state->lock);
            if (ast_state->count < VMS_AST_MAX_PER_MODE) {
                exec_list_add_tail(&ast->list, &ast_state->pending);
                ast_state->count++;
                exec_unlock(&ast_state->lock);
                /* Async delivery (vms-feb): wake the granted holder if it is
                 * hibernating so its $HIBER drains and runs this blocking AST. */
                vms_ast_notify_arrival(granted->proc);
            } else {
                exec_free(ast);
                exec_unlock(&ast_state->lock);
            }
        }
    }
}

/* ================================================================
 * A QUEUE THIS NODE ADVANCED FOR ANOTHER SYSTEM (rd vms-28bd)
 * ================================================================
 *
 * WHAT WAS WRONG, MEASURED TWICE. try_grant_waiters() flips a cross-node
 * waiter from queued to GRANTED for real -- the master-side LKB is granted, and
 * $GETLKI reads the mode back. When the release that did it came over the wire
 * the arm hears about it (vms_lock_dlm_xnode_deq reports the flip and
 * dlm_arm_send_deferred_grant originates the grant, rd vms-f87). When it was a
 * LOCAL release, NOTHING was reported to any arm, so the peer was never told:
 * 2026-10-09 on vaxlab-3 and again 2026-10-21 (tests/lab/captures/
 * vms-3ac-promote-20261021), a real VAX's process sat in RWSCS indefinitely and
 * STOP could not complete it. The lock was granted in this executive's
 * database the whole time; only the frame was missing.
 *
 * It is the EVACUATION's own path, not an exotic one: OVMX holds the workload
 * lock, a real VAX queues behind it for EX, and OVMX's holder process EXITS.
 *
 * WHAT IS REPORTED, AND WHAT IS NOT. Only (csid, master_lkid) -- the system and
 * THIS node's own handle for the lock it granted that system. Not the mode, not
 * the requester's handle, not a frame: the arm reads those back through
 * vms_lock_dlm_grant_advance_read() at the moment it sends, so the grant
 * asserts a lock that still exists rather than one that existed when the queue
 * moved. A local waiter is never reported: its completion AST and its wake are
 * what tell it, and they already run.
 *
 * THE DISCIPLINE. The snapshot and the comparison run UNDER res->lock (they
 * walk the queues); the report runs with NO resource lock held, the same rule
 * the op-0x04 directory removal follows. A caller that cannot honour that
 * splits the two halves across its own unlock.
 */
#define DLM_FLIPS_MAX 8u

struct dlm_flips {
    uint32_t n;
    uint32_t overflow;        /* more cross-node waiters than slots         */
    struct {
        uint32_t lkid;        /* this node's handle for that system's lock  */
        uint32_t csid;        /* the system it is held FOR                   */
    } e[DLM_FLIPS_MAX];
};

/* Every CROSS-NODE waiter on the resource right now. res->lock HELD. */
static void dlm_flips_snapshot_locked(struct vms_lock_resource *res,
                                      struct dlm_flips *s)
{
    struct vms_lock_entry *w;

    memset(s, 0, sizeof(*s));
    exec_list_for_each_entry(w, &res->waiting, res_waiting) {
        if (w->req_csid == 0u)
            continue;          /* local: the AST and the wake tell it */
        if (s->n >= DLM_FLIPS_MAX) {
            s->overflow++;
            break;
        }
        s->e[s->n].lkid = w->lkid;
        s->e[s->n].csid = w->req_csid;
        s->n++;
    }
}

/* Keep only the snapshotted waiters that are now GRANTED. res->lock HELD. */
static void dlm_flips_keep_granted_locked(struct vms_lock_resource *res,
                                          struct dlm_flips *s)
{
    uint32_t i, kept = 0u;

    for (i = 0u; i < s->n; i++) {
        struct vms_lock_entry *g;

        exec_list_for_each_entry(g, &res->granted, res_granted) {
            if (g->lkid != s->e[i].lkid || g->waiting ||
                g->grant_state != SS__NORMAL)
                continue;
            s->e[kept++] = s->e[i];
            break;
        }
    }
    s->n = kept;
}

/* Carry one resource's survivors into a sweep-wide set. Any lock may be held:
 * this only copies. The bound is the same, and an overflow is the same fact. */
static void dlm_flips_append(struct dlm_flips *dst, const struct dlm_flips *src)
{
    uint32_t i;

    dst->overflow += src->overflow;
    for (i = 0u; i < src->n; i++) {
        if (dst->n >= DLM_FLIPS_MAX) {
            dst->overflow++;
            continue;
        }
        dst->e[dst->n++] = src->e[i];
    }
}

/* Tell the arm. NO RESOURCE LOCK HELD. Nothing to tell is not a silence worth
 * counting; an arm that is not there IS (INV-6: published, not hidden). */
static void dlm_flips_report(const struct dlm_flips *s)
{
    struct vms_dlm_requester_ops ops = dlm_req_ops_get();
    uint32_t i;

    vms_dlm_grant_flips_overflow_n += s->overflow;
    for (i = 0u; i < s->n; i++) {
        struct vms_dlm_grant_advance g;

        if (ops.grant_advanced == NULL) {
            vms_dlm_grant_flips_unreported_n++;
            continue;
        }
        memset(&g, 0, sizeof(g));
        g.csid = s->e[i].csid;
        g.master_lkid = s->e[i].lkid;
        ops.grant_advanced(ops.ctx, &g);
        vms_dlm_grant_flips_reported_n++;
    }
}

uint32_t vms_lock_dlm_grant_flips_reported(void)
{
    return vms_dlm_grant_flips_reported_n;
}

uint32_t vms_lock_dlm_grant_flips_unreported(void)
{
    return vms_dlm_grant_flips_unreported_n;
}

uint32_t vms_lock_dlm_grant_flips_overflow(void)
{
    return vms_dlm_grant_flips_overflow_n;
}

/*
 * vms_lock_dlm_grant_advance_read - read a master-side LKB back as a
 * deferred-grant report (rd vms-28bd).
 *
 * The arm calls this on the fork thread, after the notification above, to get
 * the four values the grant asserts -- and it gets them from the LOCK DATABASE
 * at that moment, not from the notification. A lock that has gone away, or is
 * not held for that system, or is not granted, is NOT reportable: there is then
 * no grant to send, which is an honest omission and not an error.
 */
uint32_t vms_lock_dlm_grant_advance_read(uint32_t csid, uint32_t master_lkid,
                                         struct vms_dlm_master_result *out)
{
    struct vms_lock_entry *lock;
    struct vms_lock_resource *res;
    uint32_t req_lkid;
    uint8_t mode, reqmode;
    int ok;

    if (out == NULL || csid == 0u || master_lkid == VMS_DLM_LKID_UNSET)
        return SS__BADPARAM;
    memset(out, 0, sizeof(*out));
    out->outcome = (uint8_t)VMS_DLM_MASTER_REFUSED;

    lock = lock_find_by_id(master_lkid);
    if (lock == NULL)
        return SS__IVLOCKID;
    res = lock->resource;
    if (lock->proxy || res == NULL || lock->req_csid != csid) {
        lock_put(lock);
        return SS__IVLOCKID;
    }
    /* BOTH MODE CELLS OF THE GRANT ARE READ HERE, under the resource's own
     * lock and in one pass, so the pair the frame carries is a pair this LKB
     * really held at one instant -- not two reads a grant could slip between
     * (rd vms-a4d7: body[30] is the granted mode, body[31] the requested one,
     * and they are not the same cell). */
    exec_lock(&res->lock);
    ok = (!lock->waiting && lock->grant_state == SS__NORMAL);
    mode = (uint8_t)lock->granted_mode;
    reqmode = (uint8_t)lock->requested_mode;
    req_lkid = lock->req_lkid;
    /*
     * ...AND THE RESOURCE'S VALUE BLOCK AND SEQUENCE, in the same pass (rd
     * vms-427). A real deferred grant carries them at body[36:52]/[52:56]:
     * where the master's last grant on that resource carried a block, the
     * op-0x02 carries the same block (41 of 42) and is never zero
     * (tools/cluster/dlm_late_grant_census.py section 7). The same RSB read
     * the immediate grant makes (dlm_master_read_valblk): a resource with
     * neither a block nor a sequence carries none.
     */
    memcpy(out->valblk, res->valblk, LCK_VALBLK_SIZE);
    out->valblk_seq = res->valblk_seq;
    exec_unlock(&res->lock);
    {
        int i;

        for (i = 0; i < LCK_VALBLK_SIZE; i++)
            if (out->valblk[i]) { out->valblk_present = 1u; break; }
        if (out->valblk_seq != 0u)
            out->valblk_present = 1u;
        if (!out->valblk_present)
            memset(out->valblk, 0, LCK_VALBLK_SIZE);
    }
    lock_put(lock);
    if (!ok || req_lkid == VMS_DLM_LKID_UNSET) {
        memset(out->valblk, 0, LCK_VALBLK_SIZE);   /* no grant, no block */
        out->valblk_seq = 0u;
        out->valblk_present = 0u;
        return SS__IVLOCKID;
    }

    out->outcome = (uint8_t)VMS_DLM_MASTER_RELEASED;
    out->deferred_grant = 1u;
    out->deferred_csid = csid;
    out->deferred_master_lkid = master_lkid;
    out->deferred_req_lkid = req_lkid;
    out->deferred_mode = mode;
    out->deferred_req_mode = reqmode;
    return SS__NORMAL;
}

/* ================================================================
 * Process lock cleanup -- and the RUNDOWN RELEASE the master must hear about
 * ================================================================
 *
 * E6, CLOSED BY FC-P4.6. A proxy LKB released through $DEQ tells the master
 * (deq_proxy_release, which posts from process context outside every lock). A
 * proxy torn down by PROCESS RUNDOWN used to tell nobody, because all three
 * teardown call sites hold proc->lock_list_lock -- a spinlock on the Linux
 * substrate -- and `post` is the cluster's implementation, not this file's, so
 * calling it there would push arbitrary code into atomic context.
 *
 * The fix is not to make `post` atomic-safe (that would constrain the wire arm
 * forever); it is to POST FROM A CONTEXT THAT MAY BLOCK. Teardown COLLECTS the
 * release -- filled by dlm_proxy_fill_post from the real LKB, at the moment the
 * LKB still exists, so every field is genuine executive state (INV-6) -- into a
 * small fixed batch on the caller's stack. The sweep then DROPS
 * proc->lock_list_lock and posts the batch, and repeats until no matching lock
 * is left. A full batch simply ends that pass, so nothing is ever dropped for
 * want of room and the bound on stack use is a constant.
 *
 * A failed post is reported by the requester path, not swallowed here: the
 * master may still believe it holds the lock, and reconciling that is the
 * departure/rebuild machinery's job (FC-P5.5), exactly as $DEQ already
 * documents.
 */

/* How many rundown releases one pass collects. An OVMX design value: small
 * enough that the batch is a few hundred bytes on a VAX kernel stack, and the
 * sweep loops, so it bounds stack use without bounding correctness. */
#define LOCK_RELEASE_BATCH 4u

struct dlm_release_batch {
    uint32_t                  n;
    struct vms_dlm_proxy_post p[LOCK_RELEASE_BATCH];
};

/* Post every collected release. Called with NO lock held (see above). */
static void dlm_release_batch_post(struct dlm_release_batch *b)
{
    uint32_t i;

    for (i = 0; i < b->n; i++)
        (void)dlm_proxy_post(&b->p[i]);
    b->n = 0;
}

/*
 * Collect the master release for a PROXY LKB about to be torn down. Caller
 * holds res->lock, so the fields are read out of the live LKB. Returns 0 when
 * there was no room -- and then the caller must NOT tear the lock down in this
 * pass, so the release is deferred, never lost.
 */
static int dlm_release_collect_locked(struct dlm_release_batch *b,
                                      struct vms_lock_entry *lock,
                                      struct vms_lock_resource *res)
{
    uint32_t dst;

    if (b == NULL)
        return 1;                 /* caller does not want releases collected */
    if (b->n >= LOCK_RELEASE_BATCH)
        return 0;

    dst = lock->master_csid ? lock->master_csid : res->master_csid;
    dlm_proxy_fill_post(lock, res, VMS_DLM_POST_DEQ, dst, &b->p[b->n]);
    b->n++;
    return 1;
}

/*
 * Tear down one lock and free it. Caller holds proc->lock_list_lock and has
 * already unlinked (or is about to unlink) the entry from proc->locks via the
 * exec_list_for_each_entry_safe cursor. Shared verbatim by full process teardown
 * (vms_proc_release_locks) and image rundown (vms_proc_rundown_locks) so the
 * two cannot drift.
 *
 * `b` collects the master release for a proxy LKB (see above); pass NULL to
 * tear down without one. Returns 0 -- WITHOUT tearing anything down -- when the
 * batch is full, which is how the sweep knows to drain it and come back.
 */
static int lock_teardown_locked(struct vms_lock_entry *lock,
                                struct dlm_release_batch *b,
                                struct dlm_flips *f)
{
    struct vms_lock_resource *res = lock->resource;
    struct dlm_flips mine;

    exec_lock(&res->lock);
    /* The release is read off the LKB while the LKB is still real. */
    if (lock->proxy && !dlm_release_collect_locked(b, lock, res)) {
        exec_unlock(&res->lock);
        return 0;
    }
    lock_unlink_from_res(lock);

    /* Write back value block if held. NOT for a proxy: the master owns that
     * resource's value block, and writing ours into the local RSB would invent
     * a value no node ever agreed on (FC-P4.4). */
    if (!lock->proxy && (lock->flags & LCK_M_VALBLK) && !lock->waiting)
        memcpy(res->valblk, lock->valblk, LCK_VALBLK_SIZE);

    /* A cross-node waiter this rundown grants must be TOLD (rd vms-28bd) --
     * an image rundown is how the evacuation's holder actually ends. The
     * report cannot happen here (the caller holds proc->lock_list_lock), so
     * the survivors ride out to lock_sweep_run's blockable context. */
    dlm_flips_snapshot_locked(res, &mine);
    try_grant_waiters(res);
    dlm_flips_keep_granted_locked(res, &mine);
    if (f != NULL)
        dlm_flips_append(f, &mine);
    exec_unlock(&res->lock);

    /* Remove from process list and ID tree */
    exec_list_del(&lock->proc_list);
    lock_remove_id(lock);

    resource_release(res);
    lock_entry_free(lock);
    return 1;
}

/*
 * ONE SWEEP, described by a filter, run in passes so the master releases it
 * collects are posted from a context that may block (E6, see above).
 *
 * `min_acmode`/`use_acmode` skip inner-mode (process-permanent) locks;
 * `parent_lkid` selects only sublocks of one parent. A pass ends when the
 * batch fills, and `*more` says whether to come back.
 */
struct lock_sweep {
    uint8_t  min_acmode;
    uint8_t  use_acmode;
    uint32_t parent_lkid;   /* 0 == every lock */
};

/*
 * CHILDREN BEFORE THEIR PARENT. A sweep releases a lock only once no lock it
 * will also release still names it as parent. A real VMS node's releases of a
 * tree go leaf-first: over every committed capture, 552 of 552 sub-locks whose
 * parent was released in the same capture were released BEFORE that parent.
 * The order is not cosmetic. On 2026-11-02 (lab33a, rd vms-33a fire) an OVMX
 * image rundown released a proxy ROOT ahead of its two sub-locks, and the real
 * V7.3 master bugchecked LOCKMGRERR on the root's master copy (R1 = the root's
 * handle) -- a parent with sub-locks is a state $DEQ itself refuses
 * (SS$_SUBLOCKS), and a master is never asked to hold it.
 *
 * Caller holds proc->lock_list_lock. The parent sweep (s->parent_lkid) takes a
 * parent's whole subtree, so the deferral sees grandchildren too.
 */
static int lock_sweep_in_subtree(struct vms_proc *proc,
                                 const struct vms_lock_entry *lock,
                                 uint32_t ancestor)
{
    uint32_t pid = lock->parent_id;
    uint32_t depth;

    /* Bounded walk: a parent chain longer than this, or a cycle, is not a
     * tree this sweep takes -- it falls back to the direct-child filter. */
    for (depth = 0; pid != 0 && depth < 32u; depth++) {
        const struct vms_lock_entry *up;
        int found = 0;

        if (pid == ancestor)
            return 1;
        exec_list_for_each_entry(up, &proc->locks, proc_list) {
            if (up->lkid == pid) {
                pid = up->parent_id;
                found = 1;
                break;
            }
        }
        if (!found)
            return 0;
    }
    return 0;
}

static int lock_sweep_takes(struct vms_proc *proc,
                            const struct vms_lock_entry *lock,
                            const struct lock_sweep *s)
{
    if (s->use_acmode && lock->acmode < s->min_acmode)
        return 0;
    if (s->parent_lkid != 0 && lock->parent_id != s->parent_lkid &&
        !lock_sweep_in_subtree(proc, lock, s->parent_lkid))
        return 0;
    return 1;
}

/* Does a lock this sweep will also release still name `lock` as parent? */
static int lock_sweep_child_pending(struct vms_proc *proc,
                                    const struct vms_lock_entry *lock,
                                    const struct lock_sweep *s)
{
    const struct vms_lock_entry *c;

    exec_list_for_each_entry(c, &proc->locks, proc_list) {
        if (c != lock && c->parent_id == lock->lkid &&
            lock_sweep_takes(proc, c, s))
            return 1;
    }
    return 0;
}

/* Returns nonzero when matching locks may remain (the batch filled, or a
 * parent waited for its children). Every pass releases at least one lock --
 * the deepest one the sweep takes has no pending child -- so it terminates. */
static int lock_sweep_pass(struct vms_proc *proc, const struct lock_sweep *s,
                           struct dlm_release_batch *b, struct dlm_flips *f)
{
    struct vms_lock_entry *lock, *tmp;
    int more = 0;

    exec_lock(&proc->lock_list_lock);
    exec_list_for_each_entry_safe(lock, tmp, &proc->locks, proc_list) {
        if (!lock_sweep_takes(proc, lock, s))
            continue;
        if (lock_sweep_child_pending(proc, lock, s)) {
            more = 1;    /* its children go first; it goes on a later pass */
            continue;
        }
        if (!lock_teardown_locked(lock, b, f)) {
            more = 1;    /* batch full: drain it and come back for this one */
            break;
        }
        if (proc->lock_count > 0)
            proc->lock_count--;
    }
    exec_unlock(&proc->lock_list_lock);
    return more;
}

static void lock_sweep_run(struct vms_proc *proc, const struct lock_sweep *s)
{
    struct dlm_release_batch b;
    struct dlm_flips f;
    int more;

    b.n = 0;
    do {
        memset(&f, 0, sizeof(f));
        more = lock_sweep_pass(proc, s, &b, &f);
        /* OUTSIDE proc->lock_list_lock: this is the blockable context E6 asks
         * the release to be posted from -- and the one the queue-advance
         * report needs too (rd vms-28bd). */
        dlm_release_batch_post(&b);
        dlm_flips_report(&f);
    } while (more);
}

void vms_proc_release_locks(struct vms_proc *proc)
{
    struct lock_sweep s;

    memset(&s, 0, sizeof(s));
    lock_sweep_run(proc, &s);

    exec_lock(&proc->lock_list_lock);
    proc->lock_count = 0;
    exec_unlock(&proc->lock_list_lock);
}

/*
 * release_child_locks - the parent-child AUTO-RELEASE CASCADE (vms-0dd / vms-489):
 * releasing a lock releases its child SUBLOCKS. RMS record locks carry their file-
 * access lock as parent (parent_id), so a $CLOSE that $DEQs the file lock releases
 * every record lock still held under it -- WITHOUT this, a record lock outlives its
 * file (the userspace RAB that held the lkid was re-initialized on reopen and lost
 * it), and the leaked lock then blocks the file's own re-read (the real correctness
 * bug test_syssvc_dcl_acp's copy-reopen-reread exercises). A child belongs to the
 * SAME process as its parent (RMS holds file + record locks in one process), so the
 * sweep is over proc->locks, mirroring vms_proc_release_locks' safe iteration. One
 * level is enough for record-under-file, but children are released depth-first so a
 * deeper tree unwinds too. Every release is a REAL teardown, never a fabricated
 * clear (INV-6).
 */
/* Does this process hold a lock whose parent is `parent_lkid`? */
static int lock_has_sublocks(struct vms_proc *proc, uint32_t parent_lkid)
{
    struct vms_lock_entry *lock;
    int found = 0;

    if (parent_lkid == 0)
        return 0;
    exec_lock(&proc->lock_list_lock);
    exec_list_for_each_entry(lock, &proc->locks, proc_list) {
        if (lock->parent_id == parent_lkid) {
            found = 1;
            break;
        }
    }
    exec_unlock(&proc->lock_list_lock);
    return found;
}

static void release_child_locks(struct vms_proc *proc, uint32_t parent_lkid)
{
    struct lock_sweep s;

    if (parent_lkid == 0)
        return;

    memset(&s, 0, sizeof(s));
    s.parent_lkid = parent_lkid;
    lock_sweep_run(proc, &s);
}

/*
 * vms_proc_rundown_locks - image rundown's lock release (vms-68f.v).
 *
 * Dequeue only the locks this process enqueued at access mode >= min_acmode
 * (image rundown passes PSL_C_USER, so only USER-mode locks an activated image
 * held), leaving inner-mode (process-permanent) locks granted. A skipped lock
 * keeps its lkid valid; a released one's lkid becomes SS$_IVLOCKID on the next
 * $DEQ, which is exactly the property test_kmod_rundown.c asserts. Grounding:
 * docs/design-image-rundown-resource-classes.md ($DEQ acmode semantics).
 */
void vms_proc_rundown_locks(struct vms_proc *proc, uint8_t min_acmode)
{
    struct lock_sweep s;

    memset(&s, 0, sizeof(s));
    s.min_acmode = min_acmode;
    s.use_acmode = 1;
    lock_sweep_run(proc, &s);
}

/* ================================================================
 * Synchronous ($ENQW) in-kernel blocking
 * ================================================================ */

/*
 * enq_wait_sync - Block the caller until its queued lock is granted, or a
 * deadlock is detected.
 *
 * Preconditions: `lock` is on res->waiting (lock->waiting == 1), res->lock is
 * NOT held, and lock->grant_state was reset to 0 before it was queued. The
 * lock entry stays alive for the duration of the wait: it is owned by the
 * calling process (only that process can DEQ it) and, for CONVERT, an extra
 * find-reference is held by the caller.
 *
 * `interrupted` (may be NULL): set to 1 when the wait was ABANDONED because a
 * signal is pending on the calling thread, with the request still queued. The
 * caller must then write NO status and return -ERESTARTSYS, so the signal is
 * handled in userspace and the wait is RE-ENTERED (libvmssys' kif_wait_call) --
 * the contract vms_eflag.c, vms_mbx.c and $HIBER already use, and the faithful
 * one: on VMS an AST interrupts a wait, runs, and THE WAIT RESUMES, which is
 * why $ENQW has no "your wait was interrupted" condition value to report.
 *
 * IGNORING THIS RETURN SPUN A CPU TO DEATH. In lab run ci6-evac-11 an OVMX
 * process converted NL->EX on a resource this node mastered whose blocker was a
 * remote VAX EX holder. exec_cv_wait_timeout does not sleep while a signal is
 * pending (it would be woken again at once), the loop re-tested a predicate
 * that was still false, and called straight back in: a tight loop taking and
 * dropping res->lock, a CPU that never left the kernel, and `rcu: INFO:
 * self-detected stall on CPU 0 (9931 ticks this GP)` growing to 98,763 ticks
 * while the fork thread on the other CPU served the cluster normally. Any
 * signal to a process blocked in $ENQW did it -- including the STOP sent to
 * get the process back.
 *
 * Returns:
 *   SS__NORMAL   - granted. try_grant_waiters moved the lock to res->granted,
 *                  set granted_mode, and set grant_state. Entry left intact.
 *   SS__DEADLOCK - a cycle was detected on a bounded re-scan. The entry has
 *                  been removed from res->waiting and lock->waiting cleared;
 *                  the caller decides how to unwind (free for a fresh ENQ,
 *                  restore granted mode for a CONVERT).
 *   anything else- a terminal status another executive path wrote into
 *                  grant_state. Today that is a PROXY LKB whose master left the
 *                  cluster (FC-P4.4, vms_ioctl_dlm_member_depart): the request
 *                  cannot be answered by a node that is gone, so the wait ends
 *                  honestly instead of hanging. Callers unwind on any non-NORMAL.
 *
 * A PROXY LKB waits here too, and the wait is the same wait -- but the wake can
 * only come from the MASTER (vms_lock_dlm_xnode_grant_recv), never from a local
 * grant, and the bounded deadlock re-scan is SKIPPED for it: the local
 * wait-for graph does not contain the cluster's holders, so running it on a
 * proxy would invent a cycle. Distributed deadlock search is its own mechanism
 * (rung H11 / FC-P5.6).
 *
 * A QUORUM-STALLED request waits here on the same terms (FC-P8.1): the wake
 * comes from vms_lock_quorum_resume() on the regain edge, and the deadlock
 * re-scan is skipped for exactly the proxy's reason -- the thing it waits for is
 * the cluster's votes, which no wait-for graph contains. This wait is UNBOUNDED
 * by design. A VMScluster that has lost quorum hangs until quorum returns; a
 * timeout here would be OVMX inventing a failure VMS does not have.
 *
 * WAIT MODEL. This is the executive's synchronous wait, expressed in the shim's
 * cv-idiom (design record §3, the wait/wake seam): the waiter holds res->lock --
 * the SAME lock that guards the predicate (lock->grant_state) and that every
 * waker (try_grant_waiters) holds while it sets grant_state and wakes -- and
 * loops re-testing the predicate. exec_cv_wait_timeout atomically drops res->lock,
 * sleeps up to VMS_DEADLOCK_WAIT_MS, and re-acquires res->lock before returning,
 * so the predicate is always re-tested under the lock and no wakeup is lost.
 * The wait is interruptible so a signal (e.g. an AST-delivery RT signal) can
 * wake us; the interrupt is ignored (we simply re-arm) because a VMS wait ends
 * only when its condition is satisfied. Only a genuine timeout (timed_out)
 * triggers a deadlock re-scan for this still-waiting request. On Linux this is
 * behaviour-identical to the former lock-free
 * wait_event_interruptible_timeout(wq, grant_state != 0, to) loop: the only
 * waker sets grant_state before waking, so the held-lock predicate test and the
 * lock-free READ_ONCE test observe the same transitions.
 */
static int enq_wait_sync(struct vms_lock_resource *res,
                         struct vms_lock_entry *lock, int *interrupted)
{
    int status;
    int timed_out;

    if (interrupted != NULL)
        *interrupted = 0;
    exec_lock(&res->lock);
    for (;;) {
        /* Predicate has priority (cv contract). Any nonzero grant_state is a
         * terminal answer: SS$_NORMAL granted, SS$_DEADLOCK a cycle, anything
         * else a status another executive path completed this request with. */
        if (lock->grant_state != 0) {
            status = lock->grant_state;
            break;
        }
        /* Granted between a wakeup and re-acquiring res->lock: the entry left
         * res->waiting but grant_state was not the value tested above. */
        if (!lock->waiting) {
            lock->grant_state = SS__NORMAL;
            status = SS__NORMAL;
            break;
        }

        /* Sleep until woken (grant/signal) or the timeout elapses. res->lock is
         * dropped across the sleep and held again on return. */
        if (exec_cv_wait_timeout(&lock->wait_wq, &res->lock,
                                 VMS_DEADLOCK_WAIT_MS, &timed_out)) {
            /*
             * INTERRUPTED, and this return must be HANDLED rather than
             * dropped -- see the header comment's measurement. An answer that
             * already exists outranks the interruption (exec_kbackend.h SS2),
             * so the predicate is re-tested FIRST; otherwise the wait is
             * abandoned with the request still queued and the caller writes
             * no status.
             */
            if (lock->grant_state != 0) {
                status = lock->grant_state;
                break;
            }
            if (!lock->waiting) {
                lock->grant_state = SS__NORMAL;
                status = SS__NORMAL;
                break;
            }
            if (interrupted != NULL)
                *interrupted = 1;
            status = SS__NORMAL;   /* unused: the caller writes no status */
            break;
        }

        /*
         * Woke without a grant recorded. On a genuine timeout re-run deadlock
         * detection for this still-waiting request; otherwise (signal wake or a
         * grant that raced in) fall through and re-test the predicate at the top.
         */
        if (timed_out && !lock->proxy && !lock->quorum_stall && lock->waiting &&
            lock->grant_state == 0 && check_deadlock(lock, 0)) {
            exec_list_del(&lock->res_waiting);
            lock->waiting = 0;
            lock->grant_state = SS__DEADLOCK;
            status = SS__DEADLOCK;
            break;
        }
        /* Signal wake or benign timeout: keep waiting. */
    }
    exec_unlock(&res->lock);
    return status;
}

/* ================================================================
 * PROXY LKB lifecycle (FC-P4.4)
 *
 * Six short functions, one job each: find, fill a post from real state, post,
 * allocate, unwind, and the $ENQ entry that ties them together. Nothing here
 * decides a lock's fate -- the MASTER does that, and its answer arrives at
 * vms_lock_dlm_xnode_grant_recv.
 * ================================================================ */

/*
 * dlm_proxy_find - the proxy LKB a cluster message names, by (req_csid,
 * req_lkid). req_lkid is a lock id of THIS node, so the lock-ID database IS the
 * index: one lookup, and a duplicate message can only find the one lock it
 * names. Returns NULL (holding no reference) when the id names no lock or names
 * something that is not a proxy -- a peer must never be able to reach this
 * node's master-copy or local locks through a requester-side handle.
 *
 * Takes a reference via lock_find_by_id; the caller drops it with lock_put.
 */
static struct vms_lock_entry *dlm_proxy_find(uint32_t req_lkid)
{
    struct vms_lock_entry *lock = lock_find_by_id(req_lkid);

    if (lock == NULL)
        return NULL;
    if (!lock->proxy) {
        lock_put(lock);
        return NULL;
    }
    return lock;
}

/*
 * dlm_proxy_alloc - a proxy LKB for `res`, owned by `proc` (NULL when the
 * cluster, not a local process, is what put it here). Granted mode NL: only the
 * master can raise it. `lkid_from_wire` is 0 for a request this node
 * originates (the id is minted here) or the id a master's message named.
 * Returns NULL if the allocation failed or the named id is already taken.
 */
static struct vms_lock_entry *dlm_proxy_alloc(struct vms_proc *proc,
                                              struct vms_lock_resource *res,
                                              const struct vms_enq_args *a,
                                              uint32_t lkid_from_wire)
{
    struct vms_lock_entry *lock = exec_zalloc(sizeof(struct vms_lock_entry));

    if (!lock)
        return NULL;

    lock->refcount       = 1;
    lock->proxy          = 1;
    lock->granted_mode   = LCK_K_NLMODE;   /* only the MASTER raises this */
    lock->requested_mode = a->lkmode;
    lock->flags          = a->flags;
    lock->astadr         = a->astadr;
    lock->astprm         = a->astprm;
    lock->blkastadr      = a->blkastadr;
    lock->resource       = res;
    lock->proc           = proc;
    lock->waiting        = 1;              /* pending AT THE MASTER */
    lock->grant_state    = 0;
    lock->req_csid       = vms_local_csid; /* we are the requester */
    lock->parent_id      = a->parid;
    exec_cv_init(&lock->wait_wq);
    if (a->flags & LCK_M_VALBLK)
        memcpy(lock->valblk, a->valblk, LCK_VALBLK_SIZE);

    if (lkid_from_wire != 0) {
        if (lock_insert_id_at(lock, lkid_from_wire) != 0) {
            lock_entry_free(lock);
            return NULL;
        }
    } else {
        lock_insert_id(lock);
    }
    return lock;
}

/* Link a fresh proxy onto its resource's proxy queue and, if a local process
 * owns it, onto that process's lock list. */
static void dlm_proxy_link(struct vms_proc *proc, struct vms_lock_resource *res,
                           struct vms_lock_entry *lock)
{
    exec_lock(&res->lock);
    exec_list_add_tail(&lock->res_proxy, &res->proxies);
    exec_unlock(&res->lock);

    if (proc) {
        exec_lock(&proc->lock_list_lock);
        exec_list_add_tail(&lock->proc_list, &proc->locks);
        proc->lock_count++;
        exec_unlock(&proc->lock_list_lock);
    }
}

/* Undo dlm_proxy_link + dlm_proxy_alloc. Drops the resource reference the
 * caller took, so the caller must not release it again. */
static void dlm_proxy_unwind(struct vms_proc *proc, struct vms_lock_resource *res,
                             struct vms_lock_entry *lock)
{
    if (proc) {
        exec_lock(&proc->lock_list_lock);
        exec_list_del(&lock->proc_list);
        if (proc->lock_count > 0)
            proc->lock_count--;
        exec_unlock(&proc->lock_list_lock);
    }
    exec_lock(&res->lock);
    exec_list_del(&lock->res_proxy);
    exec_unlock(&res->lock);
    lock_remove_id(lock);
    resource_release(res);
    lock_entry_free(lock);
}

/*
 * enq_proxy_request - the $ENQ path for a resource this node does NOT master
 * (FC-P4.4; design SS3.6 D-DLM-4, "outbound requests originate from a real proxy
 * LKB in waiting").
 *
 * Create the proxy, post the request to `dst_csid`, then let the caller SLEEP ON
 * THE LKB's condition variable exactly as a local $ENQW sleeps -- the wake comes
 * from the master's grant. An async $ENQ returns with the request outstanding
 * and gets its completion AST when the grant lands.
 *
 * `res` carries one reference from resource_find_or_create; it is handed to the
 * proxy on success and released on every failure path.
 */
/* ==========================================================================
 * A SUB-LOCK UNDER A PROXY PARENT (rd vms-b67a)
 *
 * WHAT WAS WRONG, MEASURED at two real V7.3 VAXes (the vms-c2b fire,
 * tests/lab/captures/vms-c2b-ovmx-holder-20261021). OVMX held the ROOT of a
 * tree a real VAX mastered -- routed correctly, directory then master, with the
 * master's SDA showing the MSTCPY. Its three SUB-locks then went to the
 * DIRECTORY NODE under each sub-NAME's own derived hash, as if each were a root,
 * were answered "no entry", and OVMX MASTERED THEM LOCALLY and reported them
 * granted at CW. The master's SDA lists no such locks. That is a grant no
 * master gave, and one sub-resource name mastered on two nodes at once.
 *
 * WHAT A REAL NODE DOES, and it is PUBLISHED as well as measured: only ROOT
 * resources are in the lock directory (Davis p. 6-29), and a resource TREE HAS
 * ONE MASTER -- so a lock whose PARID names a parent goes to the PARENT's
 * master, the only node that can grant it. Measured: all 7 real sub-lock
 * requests in the corpus are addressed to the node that granted their parent,
 * none is answered 0xf9, and each names its parent by the PAIR (its own parent
 * handle, that parent's master handle) at body[36:44] -- byte-for-byte the pair
 * the parent's own grant carried (tools/cluster/dlm_sublock_census.py, pinned
 * by ctest).
 *
 * SO THE FIX IS NOT A BYPASS BRANCH. dlm_resolve_master() consults
 * dlm_route_known_master() FIRST, which routes straight to res->master_csid
 * with no directory lookup at all. Giving the SUB-RESOURCE its tree's master
 * therefore makes the directory path UNREACHABLE for it by construction,
 * rather than by a test somebody can later delete.
 * ========================================================================== */

/* The three things a proxy parent tells its sub-lock, read off the parent LKB
 * in one pass while the $ENQ still holds a reference on it. */
struct enq_parent_facts {
	uint32_t master_csid;    /* the TREE's master                          */
	uint32_t own_lkid;       /* our own handle for the parent              */
	uint32_t master_lkid;    /* the handle that master gave the parent     */
	uint8_t  proxy;          /* the parent is a lock the CLUSTER holds     */
};

static void enq_read_parent_facts(const struct vms_lock_entry *plock,
                                  struct enq_parent_facts *f)
{
    f->proxy       = plock->proxy ? 1u : 0u;
    f->master_csid = plock->master_csid;
    f->own_lkid    = plock->lkid;
    f->master_lkid = plock->master_lkid;
}

/*
 * CAN A SUB-LOCK BE COMPOSED UNDER THIS PARENT AT ALL?
 *
 * Only when the cluster has named the tree's master AND that master has named
 * a handle for the parent. ZERO at body[40:44] is what a ROOT record means, so
 * a master receiving a sub request with a zero pair would create a SECOND root
 * for the name -- the same double-mastering this item is about, by a different
 * door. A parent whose grant has not arrived yet therefore produces an honest
 * refusal, never a frame.
 */
static int enq_parent_can_carry_a_sublock(const struct enq_parent_facts *f)
{
    return f->master_csid != 0u &&
           f->own_lkid != VMS_DLM_LKID_UNSET &&
           f->master_lkid != VMS_DLM_LKID_UNSET;
}

/*
 * THE SUB-RESOURCE INHERITS ITS TREE'S MASTER.
 *
 * Never overwrites a master this block already holds: a disagreement between a
 * tree's root and its own sub-resource is a contradiction, and it is REFUSED
 * rather than resolved by preference. Returns SS$_NORMAL when the block now
 * names that master.
 *
 * WHY REFUSING IS THE RIGHT FLOOR AND NOT A HANG WAITING TO HAPPEN. The one way
 * the two could disagree is a REMASTER between the sub-RSB being created and
 * this $ENQ -- and a remaster does not leave the disagreement behind: if the
 * tree comes HERE the adoption walks it and every resource in it becomes
 * locally mastered, and if it moves elsewhere the new master's own grant
 * rewrites res->master_csid on each resource it answers for
 * (vms_lock_dlm_grant_recv). So this branch is a state the design does not
 * produce, which is exactly the kind that must fail honestly rather than be
 * papered over: following the parent here would be this node DECIDING which of
 * two executive facts to believe, and the one thing it must never do is assert
 * a master it was not told (Rule 9, INV-6).
 */
static uint32_t enq_sub_adopt_tree_master(struct vms_lock_resource *res,
                                          uint32_t master_csid)
{
    uint32_t st = SS__NORMAL;

    exec_lock(&res->lock);
    if (res->master_csid == 0u)
        res->master_csid = master_csid;
    else if (res->master_csid != master_csid)
        st = SS__IVLOCKID;
    exec_unlock(&res->lock);
    return st;
}

/*
 * THE SUB-RESOURCE'S OWN HASH, off its ROOT parent's (rd vms-d63).
 *
 * The master of a tree finds a sub-RSB by the value the request carries at
 * body[128:132]. OVMX used to send zero there, and a real VAX master answered
 * every F11B$s<fid> request with a resource of its own making -- (0,0) value
 * block, vbseq 0 -- beside the RSB its XQP really uses, so the file-header
 * value block never crossed (vms-5fa r5, SDA RSB 879D7380: 0 of 600 samples).
 * The value is vms_dlm_sub_name_hash_proven() of the sub's identity and the
 * parent's held value, both read off the resource blocks; it is stored like a
 * COMPUTED root value (re-derivable, so it keeps no idle block alive).
 *
 * Only under a ROOT parent whose value this node holds: that is the whole
 * observed coverage (every real parent in the corpus is a root). Anything else
 * leaves the value unknown and the request carries the zero it always did --
 * no value is minted. Caller holds no engine lock.
 */
static void enq_sub_take_tree_hash(struct vms_lock_resource *res)
{
    struct vms_lock_resource *parent = res->parent;
    uint32_t ph = 0u, h = 0u;
    int have = 0;

    if (parent == NULL)
        return;
    exec_lock(&parent->lock);
    if (parent->parent == NULL && parent->hash_known) {
        ph = parent->dir_hash;
        have = 1;
    }
    exec_unlock(&parent->lock);
    if (!have)
        return;
    exec_lock(&res->lock);
    if (!res->hash_known &&
        vms_dlm_sub_name_hash_proven(ph, res->res_group, res->res_mode,
                                     (const uint8_t *)res->name,
                                     res->name_len, &h) == VMS_DLM_HASH_OK)
        (void)dir_hash_store(res, h, 1 /* computed */);
    exec_unlock(&res->lock);
}

static void enq_proxy_request(struct vms_proc *proc, struct vms_enq_args *a,
                              struct vms_lock_resource *res, uint32_t dst_csid,
                              const struct enq_parent_facts *pf, int *intr)
{
    struct vms_dlm_proxy_post post;
    struct vms_lock_entry *lock;
    uint32_t st;

    /* No cluster arm installed: this node cannot ask, so it says so. It must
     * NOT fall back to granting locally -- that is the fabrication INV-6 and
     * Rule 9 forbid, and it is what makes two masters for one tree. */
    if (dlm_req_ops_get().post == NULL) {
        resource_release(res);
        a->status = SS__UNSUPPORTED;
        return;
    }

    lock = dlm_proxy_alloc(proc, res, a, 0);
    if (!lock) {
        resource_release(res);
        a->status = SS__INSFMEM;
        return;
    }
    /* THE PARENT'S MASTER HANDLE, onto the LKB (rd vms-b67a). `parent_id` is
     * already there from the args; this is the half only the PARENT LKB holds,
     * and vms_enq_core_ex read it while it had a reference on that lock. Set
     * HERE, before dlm_proxy_fill_post, so the post reads BOTH halves off this
     * LKB and the fill stays the single place every wire value comes from. A
     * root request leaves it 0, which is what a root means on the wire. */
    lock->parent_master_lkid = (pf != NULL && pf->proxy) ? pf->master_lkid : 0u;
    dlm_proxy_link(proc, res, lock);

    exec_lock(&res->lock);
    dlm_proxy_fill_post(lock, res, VMS_DLM_POST_ENQ, dst_csid, &post);
    exec_unlock(&res->lock);

    st = dlm_proxy_post(&post);
    if (st != SS__NORMAL) {
        dlm_proxy_unwind(proc, res, lock);
        a->lkid = 0;
        a->status = st;                 /* honest: the request never left */
        return;
    }

    if (a->flags & LCK_M_SYNC) {
        /* The master's grant wakes us. A SIGNAL abandons the wait with the
         * request still outstanding AT THE MASTER, and the caller returns
         * -ERESTARTSYS so userspace re-enters it (lab run ci6-evac-11). */
        st = (uint32_t)enq_wait_sync(res, lock, intr);
        if (intr != NULL && *intr) {
            /* The abandoned request's id, for an IN-EXECUTIVE caller that
             * must $DEQ it before it lets the signal through (rd vms-b6e).
             * The ioctl path never copies it out. */
            a->lkid = lock->lkid;
            return;
        }
        if (st != SS__NORMAL) {
            dlm_proxy_unwind(proc, res, lock);
            a->lkid = 0;
            a->status = st;
            return;
        }
        a->lkid = lock->lkid;
        a->lk_status = lock->granted_mode;
        if (a->flags & LCK_M_VALBLK)
            memcpy(a->valblk, lock->valblk, LCK_VALBLK_SIZE);
        a->status = SS__NORMAL;
        return;
    }

    /* Async: the request is outstanding at the master. Report the handle and
     * the mode ASKED for -- granted_mode stays NL until the master answers. */
    a->lkid = lock->lkid;
    a->lk_status = lock->requested_mode;
    a->status = SS__NORMAL;
}

/*
 * convert_proxy_request - $ENQ/LCK$M_CONVERT on a PROXY LKB (FC-P4.4).
 *
 * The lock is granted at the master, so the conversion is a request TO the
 * master carrying the new mode, built from this lock block. The caller waits on
 * the same LKB (sync) or is told the request is outstanding (async). A failed
 * post restores the lock to the mode it is still genuinely granted at -- VMS
 * semantics: a failed conversion never loses the held lock.
 *
 * Caller holds a lock_find_by_id reference on `lock` and drops it afterwards.
 */
static uint32_t convert_proxy_request(struct vms_proc *proc,
                                      struct vms_enq_args *a,
                                      struct vms_lock_entry *lock,
                                      int *intr)
{
    struct vms_lock_resource *res = lock->resource;
    struct vms_dlm_proxy_post post;
    uint32_t held_mode, dst, st;

    (void)proc;

    exec_lock(&res->lock);
    held_mode = lock->granted_mode;
    if (a->blkastadr)
        lock->blkastadr = a->blkastadr;
    if (a->flags & LCK_M_VALBLK)
        memcpy(lock->valblk, a->valblk, LCK_VALBLK_SIZE);
    lock->requested_mode = a->lkmode;
    lock->flags = a->flags;
    lock->waiting = 1;            /* pending AT THE MASTER, again */
    lock->grant_state = 0;
    lock->queued_master_lkid = 0u;  /* not yet queued by the master (vms-1b68) */
    dst = lock->master_csid ? lock->master_csid : res->master_csid;
    dlm_proxy_fill_post(lock, res, VMS_DLM_POST_CONVERT, dst, &post);
    /*
     * A value-block WRITE replaces the block the master last granted with
     * this caller's, so the sequence that came with the old one no longer
     * describes what the LKB holds (rd vms-8159). What sequence the write
     * advances to is rd vms-85c1's; until then this node holds NONE for the
     * block, and a failover record carries the absent form rather than a
     * stale sequence beside new bytes.
     */
    if (post.write_valblk)
        lock->valblk_seq = 0u;
    exec_unlock(&res->lock);

    st = dlm_proxy_post(&post);
    if (st != SS__NORMAL) {
        exec_lock(&res->lock);
        lock->requested_mode = held_mode;   /* still held at the old mode */
        lock->waiting = 0;
        /* The caller's bytes were copied over the granted block above and
         * no grant will replace them: no sequence describes them. */
        if (a->flags & LCK_M_VALBLK)
            lock->valblk_seq = 0u;
        exec_unlock(&res->lock);
        return st;
    }

    if (a->flags & LCK_M_SYNC) {
        st = (uint32_t)enq_wait_sync(res, lock, intr);
        if (intr != NULL && *intr)
            return SS__NORMAL;   /* unused: the caller writes no status */
        if (st != SS__NORMAL) {
            exec_lock(&res->lock);
            lock->requested_mode = lock->granted_mode;
            lock->waiting = 0;
            exec_unlock(&res->lock);
            return st;
        }
        a->lk_status = lock->granted_mode;
        if (a->flags & LCK_M_VALBLK)
            memcpy(a->valblk, lock->valblk, LCK_VALBLK_SIZE);
        return SS__NORMAL;
    }

    a->lk_status = lock->requested_mode;
    return SS__NORMAL;
}

/* ================================================================
 * What the DLM's WIRE ARM may ask this engine for (FC-P4.6)
 * ================================================================
 *
 * Three entry points, declared in vms_dlm_proxy.h with the reasoning. All
 * three take res->lock briefly and none of them sleeps, waits or allocates,
 * so the cluster fork thread may call them (design SS3.2.6, E42/E45).
 */

/*
 * vms_lock_dlm_proxy_refill_post - re-read a proxy LKB into a fresh post.
 *
 * THE ANTI-LARP PRIMITIVE. Every transmission the requester FSM makes -- first
 * send, retransmit, retry at a new target, and above all the COMPLETION that
 * names the master's handle -- is built from a call to this, so no wire field
 * is ever a value remembered off an earlier frame. It is the same
 * dlm_proxy_fill_post() the original post used: one filler, one set of fields,
 * one moment of truth.
 */
uint32_t vms_lock_dlm_proxy_refill_post(uint32_t req_lkid, uint32_t op,
                                        uint32_t dst_csid,
                                        struct vms_dlm_proxy_post *out)
{
    struct vms_lock_entry *lock;
    struct vms_lock_resource *res;

    if (out == NULL || req_lkid == VMS_DLM_LKID_UNSET)
        return SS__BADPARAM;

    lock = dlm_proxy_find(req_lkid);
    if (lock == NULL)
        return SS__IVLOCKID;   /* no proxy of ours by that handle -- honest */

    res = lock->resource;
    exec_lock(&res->lock);
    dlm_proxy_fill_post(lock, res, op, dst_csid, out);
    exec_unlock(&res->lock);
    lock_put(lock);
    return SS__NORMAL;
}

/*
 * vms_lock_dlm_proxy_fail - end a PENDING proxy's wait with a real status.
 *
 * The mechanism the departure path already uses (dlm_proxies_master_departed):
 * grant_state under res->lock, then broadcast, so a $ENQW asleep in
 * enq_wait_sync wakes and returns `status`. A GRANTED proxy is left alone -- a
 * real lock is not something a timeout may take away.
 */
uint32_t vms_lock_dlm_proxy_fail(uint32_t req_lkid, uint32_t status)
{
    struct vms_lock_entry *lock;
    struct vms_lock_resource *res;

    if (req_lkid == VMS_DLM_LKID_UNSET || status == SS__NORMAL)
        return SS__BADPARAM;   /* "failed with success" is not a status */

    lock = dlm_proxy_find(req_lkid);
    if (lock == NULL)
        return SS__IVLOCKID;

    res = lock->resource;
    exec_lock(&res->lock);
    if (lock->waiting && lock->grant_state == 0) {
        lock->grant_state = status;
        exec_cv_broadcast(&lock->wait_wq);
    }
    exec_unlock(&res->lock);
    lock_put(lock);
    return SS__NORMAL;
}

/* ================================================================
 * A WAITING PROXY THAT OUTLIVES ITS MASTER (rd vms-1b68 / vms-0db)
 * ================================================================
 *
 * A proxy WAITING at a master -- a fresh $ENQ the master queued (0xfb), or a
 * convert queued on a lock the master granted -- is a lock in that master's
 * queue. A real holder describes it to the tree's next master with the rest of
 * its locks, in an op-0x12 hand-over and an op-0x08 rebuild alike, and says
 * which queue it is on (body[110], tests/lab/captures/
 * vms-0db-waiting-records-20261102). OVMX does the same for a waiter the
 * master really ACKNOWLEDGED; one it never answered has no copy at the master
 * to describe and ends SS$_UNSUPPORTED when that master leaves.
 */

/* enum vms_dlm_rb_queue, read off WHICH QUEUE the LKB is on -- never off a
 * mode comparison: 0 granted, 2 converting (a granted lock with a convert
 * pending), 1 waiting (a fresh request, never granted). */
static uint8_t dlm_proxy_queue_state(const struct vms_lock_entry *l)
{
    if (!l->waiting)
        return 0u;
    return (uint8_t)((l->flags & LCK_M_CONVERT) ? 2u : 1u);
}

/* The rank of that queue in a holder's record order (rd vms-0db PA5):
 * granted, then converting, then waiting. */
static uint32_t dlm_proxy_queue_rank(const struct vms_lock_entry *l)
{
    uint8_t qs = dlm_proxy_queue_state(l);

    return qs == 0u ? 0u : (qs == 2u ? 1u : 2u);
}

/* body[28] of the LKB's record: its flags as VMS names them (VALBLK 0x01,
 * CONVERT 0x02, SYSTEM 0x10) -- vms_ioctl.h numbers them differently. */
static uint8_t dlm_proxy_rec_flags(const struct vms_lock_entry *l)
{
    uint8_t f = 0u;

    if (l->flags & LCK_M_VALBLK)
        f |= 0x01u;
    if (l->flags & LCK_M_CONVERT)
        f |= 0x02u;
    if (l->flags & LCK_M_SYSTEM)
        f |= 0x10u;
    return f;
}

/* The one survival test (vms_dlm_proxy.h vms_lock_dlm_proxy_survives).
 * Caller holds res->lock. */
static int dlm_proxy_survives_locked(const struct vms_lock_entry *l)
{
    if (!l->proxy || !l->waiting || l->grant_state != 0 ||
        l->queued_master_lkid == VMS_DLM_LKID_UNSET || l->master_csid == 0u)
        return 0;
    /* A converting lock was granted, so its master named a handle. */
    if ((l->flags & LCK_M_CONVERT) && l->master_lkid == VMS_DLM_LKID_UNSET)
        return 0;
    return 1;
}

/* A proxy of ours a hand-over or rebuild record may describe: granted with
 * its master's handle, or a waiter the master acknowledged. */
static int dlm_proxy_describable_locked(const struct vms_lock_entry *l)
{
    return l->waiting ? dlm_proxy_survives_locked(l)
                      : l->master_lkid != VMS_DLM_LKID_UNSET;
}

uint32_t vms_lock_dlm_proxy_queued_recv(uint32_t req_lkid, uint32_t master_csid,
                                        uint32_t master_lkid)
{
    struct vms_lock_entry *lock;
    struct vms_lock_resource *res;
    uint32_t st = SS__IVLOCKID;

    if (req_lkid == VMS_DLM_LKID_UNSET || master_lkid == VMS_DLM_LKID_UNSET ||
        master_csid == 0u)
        return SS__BADPARAM;
    lock = dlm_proxy_find(req_lkid);
    if (lock == NULL)
        return SS__IVLOCKID;
    res = lock->resource;
    exec_lock(&res->lock);
    if (lock->waiting && lock->grant_state == 0) {
        lock->queued_master_lkid = master_lkid;
        lock->master_csid = master_csid;   /* the system that queued it */
        st = SS__NORMAL;
    }
    exec_unlock(&res->lock);
    lock_put(lock);
    return st;
}

int vms_lock_dlm_proxy_survives(uint32_t req_lkid)
{
    struct vms_lock_entry *lock;
    struct vms_lock_resource *res;
    int ok;

    if (req_lkid == VMS_DLM_LKID_UNSET)
        return 0;
    lock = dlm_proxy_find(req_lkid);
    if (lock == NULL)
        return 0;
    res = lock->resource;
    exec_lock(&res->lock);
    ok = dlm_proxy_survives_locked(lock);
    exec_unlock(&res->lock);
    lock_put(lock);
    return ok;
}

/*
 * dlm_proxy_stops_being_one_locked - the fields that stop an LKB from being a
 * requester-side IMAGE of a lock somebody else masters. Caller holds res->lock
 * and has already recorded this node as the resource's master.
 *
 * THE REMOTE IDENTITY GOES WITH THE PROXY STATE, and that is not cosmetic. On
 * res->granted a nonzero `req_csid` means "held FOR that system": it is what
 * the master path reports as a blocking holder's identity (the cross-node
 * BLKAST directive in vms_enq_core_ex, vms_ioctl_dlm_get_granted) and what
 * vms_lock_dlm_master_apply_valblk reads to tell a local lock from a remote
 * one. A proxy carries vms_local_csid there ("we are the requester"), so a
 * promoted lock that kept it would make this node name ITSELF as the remote
 * holder of its own lock -- and address a blocking AST at itself. A lock this
 * node holds for itself is a LOCAL lock, and a local lock carries 0.
 *
 * `master_lkid` goes for the reason rd vms-3ac was filed: a handle minted by a
 * node that no longer masters the resource is a handle nobody can resolve, and
 * a frame naming one bugchecked a real V7.3 node with INVLOCKID.
 */
static void dlm_proxy_stops_being_one_locked(struct vms_lock_entry *lock)
{
    exec_list_del(&lock->res_proxy);
    lock->proxy       = 0;
    lock->master_csid = vms_local_csid;     /* we master it now, for real */
    lock->master_lkid = VMS_DLM_LKID_UNSET; /* no remote handle exists */
    lock->req_csid    = 0u;                 /* ...and it is nobody else's */
    lock->req_lkid    = VMS_DLM_LKID_UNSET;
    lock->valblk_seq  = 0u;   /* a master's pair describes a PROXY (rd vms-8159) */
}

/*
 * dlm_promote_proxy_locked - turn a PENDING proxy LKB into a real local lock.
 * Caller holds res->lock and has already recorded this node as the master.
 *
 * The proxy comes off res->proxies and goes onto res->waiting, which is the
 * ONE act that makes it visible to the local granting algorithm (the split
 * queue is why the executive is structurally unable to grant a lock the
 * cluster masters elsewhere -- see the PROXY LKB comment at the top of this
 * file). try_grant_waiters() then decides it exactly as it decides every local
 * $ENQ: granted if the local queues allow, genuinely queued if they do not.
 *
 * ONLY FOR A REQUEST THAT IS NOT YET HELD. A proxy the old master GRANTED must
 * not pass through res->waiting -- a moment there is a moment the lock is not
 * held, and the local algorithm would re-decide a grant the cluster already
 * made. That one goes straight onto res->granted (dlm_adopt_promote_lkid).
 */
static void dlm_promote_proxy_locked(struct vms_lock_resource *res,
                                     struct vms_lock_entry *lock)
{
    dlm_proxy_stops_being_one_locked(lock);
    lock->waiting     = 1;
    lock->grant_state = 0;
    exec_list_add_tail(&lock->res_waiting, &res->waiting);
    /* rd vms-1b68: while a failover rebuild is collecting the survivors'
     * records, a waiter is not decided against a half-rebuilt tree -- the
     * settle at the window's close decides it with every record in. */
    if (!vms_dlm_rebuild_hold)
        try_grant_waiters(res);
}

/*
 * vms_lock_dlm_assume_mastery - Davis p. 6-31 OUTCOME 3, from the wire.
 *
 * The directory node answered "no master -- you master it". Record the mastery
 * and promote the outstanding proxy, so the requester's own $ENQW completes
 * from a genuine local grant rather than from a message this node invented.
 */
uint32_t vms_lock_dlm_assume_mastery(const char *resnam, uint32_t resnam_len,
                                     uint32_t req_lkid)
{
    struct vms_lock_entry *lock;
    struct vms_lock_resource *res;
    uint32_t st = SS__NORMAL;

    if (resnam == NULL || req_lkid == VMS_DLM_LKID_UNSET)
        return SS__BADPARAM;

    lock = dlm_proxy_find(req_lkid);
    if (lock == NULL)
        return SS__IVLOCKID;

    res = lock->resource;
    exec_lock(&res->lock);
    /* The answer must be about the lock it names. Acting on a directory reply
     * for one resource against a proxy on another would master the wrong
     * tree -- the shape of error that produces two masters. */
    if (!res_name_is(res, resnam, resnam_len)) {
        st = SS__BADPARAM;
    } else {
        res->master_csid = vms_local_csid;
        /* rd vms-c55: the directory node that answered holds an entry for
         * this resource now; only it may be told to forget it. */
        res->dir_told_csid = res->dir_csid;
        res->dir_valid = 0;          /* the routing question is settled now */
        dlm_promote_proxy_locked(res, lock);
    }
    exec_unlock(&res->lock);
    lock_put(lock);
    return st;
}

/* The two engine receive paths the kernel-core-typed doors below translate
 * onto. Defined further down beside the rest of the cross-node receive
 * handlers; declared here because the doors are part of the FC-P4.6 seam
 * block and belong beside the other three. */
static uint32_t vms_lock_dlm_xnode_grant_recv(struct vms_dlm_xnode_args *req);
/* What a grant says about the SEQUENCE of the block it carries (rd vms-8159):
 * the master's own (SET), nothing because it carried no block and the proxy's
 * pair stands (KEEP), or nothing although it overwrites the block (NONE). */
enum dlm_grant_seq { DLM_GRANT_SEQ_NONE, DLM_GRANT_SEQ_KEEP, DLM_GRANT_SEQ_SET };
static uint32_t dlm_xnode_grant_apply(struct vms_dlm_xnode_args *req,
                                      int granted, enum dlm_grant_seq seq_how,
                                      uint32_t valblk_seq);
static uint32_t vms_lock_dlm_xnode_blkast_recv(struct vms_proc *proc,
                                               struct vms_dlm_xnode_args *req);

/*
 * vms_lock_dlm_record_master - Davis p. 6-31 OUTCOME 2, from the wire.
 *
 * The directory node named the master. Store it on the proxy LKB and on the
 * RSB, and settle the routing question -- see vms_dlm_proxy.h for why the wire
 * arm must put the answer HERE and then re-read it, rather than remembering it.
 * Grants nothing and wakes nobody: a routing fact is not a completion.
 */
uint32_t vms_lock_dlm_record_master(const char *resnam, uint32_t resnam_len,
                                    uint32_t req_lkid, uint32_t master_csid)
{
    struct vms_lock_entry *lock;
    struct vms_lock_resource *res;
    uint32_t st = SS__NORMAL;

    if (resnam == NULL ||
        req_lkid == VMS_DLM_LKID_UNSET || master_csid == 0)
        return SS__BADPARAM;   /* 0 IS "unmastered" here, so it is no answer */

    lock = dlm_proxy_find(req_lkid);
    if (lock == NULL)
        return SS__IVLOCKID;

    res = lock->resource;
    exec_lock(&res->lock);
    if (!res_name_is(res, resnam, resnam_len)) {
        st = SS__BADPARAM;     /* an answer about some other lock */
    } else {
        lock->master_csid = master_csid;
        res->master_csid  = master_csid;
        res->dir_valid    = 0; /* the lookup is answered; nothing cached */
    }
    exec_unlock(&res->lock);
    lock_put(lock);
    return st;
}

/*
 * vms_lock_dlm_proxy_grant_recv - the kernel-core-typed door onto the engine's
 * requester-side grant receive (vms_dlm_proxy.h).
 *
 * One translation and one honesty rule, and nothing else: this function holds
 * no policy that vms_lock_dlm_xnode_grant_recv does not already hold.
 *
 * THE HONESTY RULE IS `valblk_present`. The engine's grant receive copies the
 * grant's value block onto the proxy whenever the granted mode is real. No
 * cat-0x02 LVB field is grounded, so a wire arm has nothing to put there -- and
 * a zero-filled block copied onto a proxy that holds a real value would destroy
 * data and call it a grant. When the wire carried none, the proxy's OWN current
 * bytes are what goes into the args, so the engine's copy is a no-op and the
 * value block is left exactly as it was.
 */
/*
 * THE MODE A PROXY LKB ASKED FOR (rd vms-b5b0) -- what a real grant means,
 * since the wire carries no granted mode. 0 (NL) when the handle names no
 * proxy of ours, which the grant-receive path then refuses as it always has:
 * never a mode invented for a lock this node cannot find.
 */
static uint32_t dlm_proxy_requested_mode(uint32_t req_lkid)
{
    struct vms_lock_entry *lock;
    uint32_t mode;

    lock = dlm_proxy_find(req_lkid);
    if (lock == NULL)
        return 0u;
    mode = lock->requested_mode;
    lock_put(lock);
    return mode;
}

static void dlm_grant_valblk_from_proxy(uint32_t req_lkid, uint8_t *out)
{
    struct vms_lock_entry *lock;
    struct vms_lock_resource *res;

    memset(out, 0, LCK_VALBLK_SIZE);
    lock = dlm_proxy_find(req_lkid);
    if (lock == NULL)
        return;
    res = lock->resource;
    exec_lock(&res->lock);
    memcpy(out, lock->valblk, LCK_VALBLK_SIZE);
    exec_unlock(&res->lock);
    lock_put(lock);
}

uint32_t vms_lock_dlm_proxy_grant_recv(const struct vms_dlm_proxy_grant *g)
{
    struct vms_dlm_xnode_args args;

    if (g == NULL)
        return SS__BADPARAM;

    memset(&args, 0, sizeof(args));
    args.op          = VMS_DLM_OP_GRANT;
    args.req_lkid    = g->req_lkid;
    args.master_lkid = g->master_lkid;
    args.master_csid = g->master_csid;
    args.req_csid    = vms_local_csid;
    /*
     * THE GRANTED MODE, FROM THE LOCK WHEN THE WIRE DOES NOT CARRY ONE (rd
     * vms-b5b0). 38 of 38 real master grants clear body[30]: a grant means the
     * mode the request ASKED for, and the only copy of that is this node's own
     * proxy LKB. Taking the wire's zero would grant NL to a lock that asked for
     * EX -- a fabricated completion, and the caller would hold a lock it did
     * not get. So the mode is READ OFF THE LKB here, and the wire's value is
     * used only when the frame really carried one.
     */
    args.lkmode      = g->granted_mode_present ? g->granted_mode
                                               : dlm_proxy_requested_mode(g->req_lkid);
    if (g->valblk_present)
        memcpy(args.valblk, g->valblk, LCK_VALBLK_SIZE);
    else
        dlm_grant_valblk_from_proxy(g->req_lkid, args.valblk);

    /*
     * rd vms-3ea: THROUGH THIS DOOR A GRANT IS A GRANT, WHATEVER ITS MODE. The
     * wire arm calls it only for the master's GRANT (the FSM's QUEUED event,
     * 0xfb, reports nothing to the engine), so an NL request the master granted
     * arrives here with lkmode NL and must WAKE its $ENQW -- the standing
     * F11B$v<label> lock $MOUNT takes is exactly that, and node B's MOUNT slept
     * forever on it (diagnostic run 41389303326: grants received=1,
     * proxy_lkbs=1). Only the ioctl door keeps "NL means queued-reply".
     */
    /*
     * ...AND THE BLOCK'S SEQUENCE (rd vms-8159). A grant that carried the
     * master's block carries its sequence beside it, and the proxy keeps the
     * PAIR: it is what this node's op-0x08 failover record relays if the
     * master leaves. A grant that carried no block leaves the pair as it was.
     */
    return dlm_xnode_grant_apply(&args, 1,
                                 g->valblk_present ? DLM_GRANT_SEQ_SET
                                                   : DLM_GRANT_SEQ_KEEP,
                                 g->valblk_seq);
}

/*
 * vms_lock_dlm_proxy_blkast_recv - the kernel-core-typed door onto the engine's
 * holder-side blocking-AST delivery (vms_dlm_proxy.h).
 *
 * `proc` is NULL because the cluster's receive context is not a process; the
 * engine then delivers to the process that OWNS the proxy, and honestly
 * declines (SS$_UNSUPPORTED) when none does.
 */
uint32_t vms_lock_dlm_proxy_blkast_recv(uint32_t req_lkid)
{
    struct vms_dlm_xnode_args args;

    memset(&args, 0, sizeof(args));
    args.op       = VMS_DLM_OP_BLKAST;
    args.req_lkid = req_lkid;
    args.req_csid = vms_local_csid;

    return vms_lock_dlm_xnode_blkast_recv(NULL, &args);
}

/* ================================================================
 * THE MASTER-SIDE DOOR (vms_dlm_master.h; rd vms-1ee, vms-c27)
 *
 * The wire arm is a kernel-core cluster TU and may not include the substrate's
 * vms_ioctl.h twin, so it cannot name `struct vms_dlm_xnode_args` or
 * `struct vms_proc`. This section is the translation, in the one translation
 * unit that sees both vocabularies -- the same division vms_lock_dlm_proxy_-
 * grant_recv() above already draws for the requester side.
 * ================================================================ */

/*
 * THE DELIVERY PROC (rd vms-c27, RULED). The process that issued
 * VMS_IOCTL_CLUSTER_START -- STARTUP.EXE, process-permanent -- owns the
 * master-side LKBs this node creates for remote requesters. It is the OWNER and
 * NOT the mode source: see the acmode stamp in vms_enq_core_ex, which records
 * PSL_C_KERNEL for a cross-node request precisely so a local image rundown on
 * this node cannot release a lock another node holds.
 *
 * Guarded by the same lock the requester ops use: both are install-once,
 * read-per-request pointers into state the cluster owns.
 */
static struct vms_proc *dlm_delivery_proc;   /* NULL = no cluster receive path */

void vms_lock_dlm_set_delivery_proc(void *proc)
{
    exec_lock(&vms_dlm_req_ops_lock);
    dlm_delivery_proc = (struct vms_proc *)proc;
    exec_unlock(&vms_dlm_req_ops_lock);
}

static struct vms_proc *dlm_delivery_proc_get(void)
{
    struct vms_proc *p;

    exec_lock(&vms_dlm_req_ops_lock);
    p = dlm_delivery_proc;
    exec_unlock(&vms_dlm_req_ops_lock);
    return p;
}

int vms_lock_dlm_have_delivery_proc(void)
{
    return dlm_delivery_proc_get() != NULL;
}

/*
 * THIS NODE'S CLUSTER IDENTITY (vms_dlm_master.h §1b states the whole case).
 *
 * `vms_local_csid` starts life as each substrate's insmod placeholder; the
 * cluster's real assignment lives in the connection manager's CLUB, and this is
 * how it reaches the lock engine. A zero is REFUSED rather than stored: 0 means
 * "unmastered" throughout this file, so it is not an identity, and an identity
 * the cluster has not assigned is one this node does not have.
 */
void vms_lock_dlm_set_local_csid(uint32_t csid)
{
    if (csid == 0u)
        return;
    exec_lock(&vms_dlm_req_ops_lock);
    /*
     * ... AND THE IDENTITY THIS NODE IS LEAVING BEHIND (rd vms-151; the whole
     * case is at dlm_master_is_us() above). It is RECORDED, not discarded,
     * because the lock database this node built while it carried that value
     * still names it. Only a REAL change records anything, so the connection
     * manager may make this call on every transition boundary and on its own
     * beat, as it does.
     */
    if (vms_local_csid != csid)
        vms_prev_local_csid = vms_local_csid;
    vms_local_csid = csid;
    exec_unlock(&vms_dlm_req_ops_lock);
}

uint32_t vms_lock_dlm_local_csid(void)
{
    uint32_t csid;

    exec_lock(&vms_dlm_req_ops_lock);
    csid = vms_local_csid;
    exec_unlock(&vms_dlm_req_ops_lock);
    return csid;
}

/*
 * The GRANTED MODE, read off the LKB the engine just minted -- not echoed back
 * from the request. They are equal today (the engine grants exactly the mode it
 * was asked for), and that is exactly why reading it matters: an asserted wire
 * field whose value came from the request rather than from the lock database is
 * the frame-to-frame plumbing INV-6 exists to stop, and it stays correct the day
 * the engine grants something else. 0xff means "no such lock", which the caller
 * treats as nothing to assert.
 */
static uint8_t dlm_master_read_lkb(uint32_t master_lkid, uint32_t *req_lkid)
{
    struct vms_lock_entry *lock;
    struct vms_lock_resource *res;
    uint8_t mode;

    *req_lkid = VMS_DLM_LKID_UNSET;
    lock = lock_find_by_id(master_lkid);
    if (lock == NULL)
        return 0xffu;
    res = lock->resource;
    exec_lock(&res->lock);
    mode = (uint8_t)lock->granted_mode;
    *req_lkid = lock->req_lkid;
    exec_unlock(&res->lock);
    lock_put(lock);
    return mode;
}

/*
 * HOW LONG THE NAME ON THIS INBOUND REQUEST IS (rd vms-326). The wire arm
 * states the count it read at body[47]; 0 with a nonempty NUL-terminated
 * spelling is a local caller of the master door that stated only the string,
 * and 0 with an empty one is a frame that carried NO name -- which is what the
 * refusals below are about.
 */
static uint32_t mreq_name_len(const struct vms_dlm_master_request *r)
{
    if (r->resnam_len != 0u)
        return (uint32_t)r->resnam_len;
    return (uint32_t)strnlen(r->resnam, sizeof(r->resnam));
}

/* A request this executive can act on at all: a named sender, a handle the
 * sender minted, and (for ENQ/CONVERT) a resource name. Refused rather than
 * defaulted -- a lock tagged with CSID 0 would name no owner (condition 2). */
static int dlm_master_request_ok(const struct vms_dlm_master_request *r)
{
    if (r == NULL)
        return 0;
    if (r->req_csid == 0u || r->req_lkid == VMS_DLM_LKID_UNSET)
        return 0;
    /*
     * WHICH RESOURCE, AND HOW IT IS NAMED (rd vms-b5b0).
     *
     * A FRESH request (ENQ) names its resource by NAME, and must say WHICH
     * resource of that name: the UIC group and the access mode that qualify it.
     * The arm reads both off the frame; without them this door refuses, because
     * the alternative is to pick a domain and master somebody else's resource.
     *
     * A CONVERT names an EXISTING LOCK by the handle THIS NODE minted for it,
     * and then the resource -- name, group and mode alike -- comes out of the
     * lock database (dlm_master_ident_of_lkid). That is not a concession: it is
     * the only honest source, because a real VAX's op-0x07 body carries a STALE
     * name and identity span (docs/design-dlm-name-hash.md §4a measured two
     * such frames whose readable name belonged to another resource entirely).
     * So a convert may arrive with an empty name and no stated identity, and
     * must then carry a master handle.
     */
    if (r->op == VMS_DLM_MREQ_ENQ &&
        (mreq_name_len(r) == 0u || !r->res_ident_valid))
        return 0;
    if (r->op == VMS_DLM_MREQ_CONVERT && !r->res_ident_valid &&
        r->master_lkid == VMS_DLM_LKID_UNSET)
        return 0;
    if (r->op == VMS_DLM_MREQ_CONVERT && r->res_ident_valid &&
        mreq_name_len(r) == 0u && r->master_lkid == VMS_DLM_LKID_UNSET)
        return 0;
    if (r->op == VMS_DLM_MREQ_DEQ && r->master_lkid == VMS_DLM_LKID_UNSET)
        return 0;
    return 1;
}

/*
 * THE RESOURCE A CONVERT NAMES, read out of the lock database (rd vms-b5b0).
 *
 * An inbound op-0x07 identifies the lock by the handle THIS node minted for it,
 * and that LKB points at its resource block -- so the name, the UIC group and
 * the access mode all come from here rather than from a frame span a real VAX
 * leaves stale (docs/design-dlm-name-hash.md §4a measured two such frames whose
 * readable name belonged to a different resource entirely). Returns 1 when the
 * handle really names a lock this node holds, 0 otherwise -- and then the
 * caller must refuse, never guess a domain.
 */
static int dlm_master_ident_of_lkid(uint32_t master_lkid, char *name,
                                    uint32_t name_cap, uint8_t *name_len,
                                    uint16_t *group, uint8_t *mode)
{
    struct vms_lock_entry *lock;
    struct vms_lock_resource *res;

    if (master_lkid == VMS_DLM_LKID_UNSET)
        return 0;
    lock = lock_find_by_id(master_lkid);
    if (lock == NULL)
        return 0;
    res = lock->resource;
    if (res == NULL || lock->proxy) {
        lock_put(lock);
        return 0;
    }
    exec_lock(&res->lock);
    /* COUNTED (rd vms-326): the block's name may contain NULs, and the caller
     * is about to put it on a request that carries its length. */
    {
        uint32_t n = res->name_len;

        if (n > name_cap)
            n = name_cap;
        memset(name, 0, name_cap);
        memcpy(name, res->name, n);
        *name_len = (uint8_t)n;
    }
    *group = res->res_group;
    *mode = res->res_mode;
    exec_unlock(&res->lock);
    lock_put(lock);
    return 1;
}

/* Returns 0 when the request cannot be given a resource identity at all, and
 * then the caller REFUSES it (the honest floor) rather than serving it against
 * a guessed domain. */
static int dlm_master_fill_args(const struct vms_dlm_master_request *r,
                                struct vms_dlm_xnode_args *a)
{
    memset(a, 0, sizeof(*a));
    a->lkmode      = r->lkmode;
    a->flags       = r->flags;
    a->req_csid    = r->req_csid;
    a->req_lkid    = r->req_lkid;
    a->master_lkid = r->master_lkid;
    /* The name, COUNTED, exactly as the frame carried it (rd vms-326). */
    {
        uint32_t n = mreq_name_len(r);

        if (n > sizeof(a->resnam))
            n = (uint32_t)sizeof(a->resnam);
        memcpy(a->resnam, r->resnam, n);
        a->resnam_len = (uint8_t)n;
    }
    a->res_group = r->res_group;
    a->res_mode = r->res_mode;
    /* A convert whose frame identity is stale: take the resource from the lock
     * the convert names (above). If that handle names no lock of ours there is
     * nothing to convert and nothing to name -- refuse. */
    if (r->op == VMS_DLM_MREQ_CONVERT &&
        (!r->res_ident_valid || mreq_name_len(r) == 0u) &&
        !dlm_master_ident_of_lkid(r->master_lkid, a->resnam,
                                  sizeof(a->resnam), &a->resnam_len,
                                  &a->res_group, &a->res_mode))
        return 0;
    if (r->valblk_present) {
        memcpy(a->valblk, r->valblk, LCK_VALBLK_SIZE);
        a->flags |= LCK_M_VALBLK;
    }
    return 1;
}

/*
 * THE LVB READ CROSSING, master side (vms-727). Read the master RESOURCE's
 * current value block by the master lock-id -- READ ONLY: it takes the resource
 * lock, copies res->valblk and res->valblk_seq, and touches nothing. Returns 1
 * when the block or its sequence is non-zero (the resource genuinely holds a
 * value block), 0 otherwise; `*seq_out` is the sequence on a 1. A grant
 * returns the block only on a 1, so the requester never receives sixteen zeros
 * dressed as data (INV-6). This never sets LCK_M_VALBLK and so never travels the
 * write path -- reading the LVB back to a requester must not perturb it.
 */
static uint8_t dlm_master_read_valblk(uint32_t master_lkid, uint8_t *out,
                                      uint32_t *seq_out)
{
    struct vms_lock_entry *lock;
    struct vms_lock_resource *res;
    int i;
    uint8_t has = 0u;
    uint32_t seq;

    memset(out, 0, LCK_VALBLK_SIZE);
    *seq_out = 0u;
    lock = lock_find_by_id(master_lkid);
    if (lock == NULL)
        return 0u;
    res = lock->resource;
    exec_lock(&res->lock);
    memcpy(out, res->valblk, LCK_VALBLK_SIZE);
    seq = res->valblk_seq;
    exec_unlock(&res->lock);
    lock_put(lock);
    for (i = 0; i < LCK_VALBLK_SIZE; i++)
        if (out[i]) { has = 1u; break; }
    /* rd vms-26e: the SEQUENCE rides with the block, read under the same lock.
     * A sequence with an all-zero block is still a block (the rule
     * dlm_adopt_fill_result states), so it is returned too. */
    if (seq != 0u)
        has = 1u;
    if (has)
        *seq_out = seq;
    return has;
}

/* ENQ / CONVERT: turn the engine's status + outputs into the FACT the arm
 * needs. Every value copied here was written by the dispatch out of a real LKB
 * or RSB; nothing is composed from the request. */
static void dlm_master_result_enq(uint32_t status,
                                  const struct vms_dlm_xnode_args *a,
                                  struct vms_dlm_master_result *out)
{
    if (status == (uint32_t)VMS_DLM_STS_REDIRECT) {
        out->outcome = (uint8_t)VMS_DLM_MASTER_REDIRECT;
        out->redirect_csid = a->master_csid;
        return;
    }
    if (status == SS__NOTQUEUED) {
        out->outcome = (uint8_t)VMS_DLM_MASTER_DENIED;
        return;
    }
    if (status == (uint32_t)VMS_DLM_STS_QUEUED && a->queued) {
        uint32_t held_for_lkid = VMS_DLM_LKID_UNSET;

        (void)dlm_master_read_lkb(a->master_lkid, &held_for_lkid);
        out->outcome = (uint8_t)VMS_DLM_MASTER_QUEUED;
        out->master_lkid = a->master_lkid;
        out->req_lkid = held_for_lkid;
        out->blocking_csid = a->blocking_csid;
        out->blocking_master_lkid = a->blocking_master_lkid;
        out->blocking_req_lkid = a->blocking_req_lkid;
        return;
    }
    if (status == SS__NORMAL && a->master_lkid != VMS_DLM_LKID_UNSET) {
        uint32_t held_for_lkid = VMS_DLM_LKID_UNSET;
        uint8_t mode = dlm_master_read_lkb(a->master_lkid, &held_for_lkid);

        if (mode == 0xffu || held_for_lkid == VMS_DLM_LKID_UNSET) {
            /* The lock went away between the grant and this read, or it
             * carries no requester handle to name in a reply. Nothing to
             * assert about it, so nothing is asserted (INV-6). */
            out->outcome = (uint8_t)VMS_DLM_MASTER_REFUSED;
            return;
        }
        out->outcome = (uint8_t)VMS_DLM_MASTER_GRANTED;
        out->master_lkid = a->master_lkid;
        out->req_lkid = held_for_lkid;
        out->granted_mode = mode;
        /* The LVB read crossing (vms-727): return the resource's block when it
         * holds one, so the requester's grant carries the master's LVB back. */
        out->valblk_present = dlm_master_read_valblk(a->master_lkid, out->valblk,
                                                     &out->valblk_seq);
        return;
    }
    out->outcome = (uint8_t)VMS_DLM_MASTER_REFUSED;
}

/* DEQ: the release itself, plus the deferred GRANT it may have flipped. The
 * dispatch reports that flip through the fields that are otherwise 0 on a DEQ
 * (see vms_lock_dlm_xnode_deq); this names them for what they are. */
static void dlm_master_result_deq(uint32_t status,
                                  const struct vms_dlm_xnode_args *a,
                                  struct vms_dlm_master_result *out)
{
    if (status != SS__NORMAL) {
        out->outcome = (uint8_t)VMS_DLM_MASTER_REFUSED;
        return;
    }
    out->outcome = (uint8_t)VMS_DLM_MASTER_RELEASED;
    if (!a->queued)
        return;
    out->deferred_grant = 1u;
    out->deferred_csid = a->blocking_csid;
    out->deferred_master_lkid = a->blocking_master_lkid;
    out->deferred_req_lkid = a->req_lkid;
    out->deferred_mode = (uint8_t)a->lkmode;
}

static uint32_t dlm_master_op_to_xnode(uint32_t op)
{
    switch (op) {
    case VMS_DLM_MREQ_CONVERT:
        /* A convert names an EXISTING LOCK, so it has an engine op of its own
         * (rd vms-14fd). It used to be collapsed onto the ENQ path, which
         * resolves by NAME at the top of the tree and therefore could not
         * convert a SUB-RESOURCE lock -- it minted a second lock on a second,
         * root-level resource instead. The convert op falls back to the ENQ
         * path by itself when the handle names no lock of ours. */
        return VMS_DLM_OP_CONVERT;
    case VMS_DLM_MREQ_ENQ:
        return VMS_DLM_OP_ENQ;
    case VMS_DLM_MREQ_DEQ:
        return VMS_DLM_OP_DEQ;
    default:
        return 0u;
    }
}

uint32_t vms_lock_dlm_master_serve(const struct vms_dlm_master_request *r,
                                   struct vms_dlm_master_result *out)
{
    struct vms_dlm_xnode_args a;
    struct vms_proc *proc;
    uint32_t xop, status;

    if (out == NULL)
        return SS__BADPARAM;
    memset(out, 0, sizeof(*out));
    out->outcome = (uint8_t)VMS_DLM_MASTER_REFUSED;

    if (!dlm_master_request_ok(r))
        return SS__BADPARAM;
    xop = dlm_master_op_to_xnode(r->op);
    if (xop == 0u)
        return SS__BADPARAM;

    /*
     * CONDITION 4 (rd vms-c27): no delivery proc, no service. A master-side LKB
     * must be owned by a real process; with none registered this executive
     * REFUSES rather than granting a lock nothing can account for.
     */
    proc = dlm_delivery_proc_get();
    if (proc == NULL)
        return SS__NORMAL;   /* out->outcome is REFUSED -- honest, counted */

    if (!dlm_master_fill_args(r, &a))
        return SS__NORMAL;   /* out->outcome is REFUSED -- honest, counted */
    a.op = xop;
    status = vms_lock_dlm_xnode_dispatch(proc, &a);

    if (xop == VMS_DLM_OP_DEQ)
        dlm_master_result_deq(status, &a, out);
    else
        dlm_master_result_enq(status, &a, out);
    return SS__NORMAL;
}

/*
 * vms_lock_dlm_master_apply_valblk - the op-0x06 RECEIVE half, master side
 * (vms-727). A remote holder demoted a lock it holds at a write mode (PW/EX)
 * with LCK$M_VALBLK and flushed the value block on an op-0x06 CONVERT frame;
 * this replicates that WIRE value into the MASTER resource so a subsequent
 * $ENQ on this (the mastering) node reads the updated block -- the same LVB
 * cross-node write the $DEQ path already does (vms_lock_dlm_xnode_deq), reached
 * from the convert frame instead of a release.
 *
 * AUTHORIZED EXACTLY LIKE THE DEQ MASTER-SERVE, by cluster identity not local
 * proc: the block is written only into a lock the master genuinely holds FOR
 * the sending CSID. A local lock (req_csid == 0), a lock held for a different
 * CSID, or a PROXY LKB (our own image of a lock someone else masters) is
 * refused SS$_IVLOCKID -- a peer may not write another node's value block. The
 * lock is NOT released or re-queued (a demote keeps the lock granted at the
 * lower mode); only res->valblk moves, keyed on the writer's real write intent.
 */
uint32_t vms_lock_dlm_master_apply_valblk(uint32_t req_csid, uint32_t master_lkid,
                                          const uint8_t *valblk)
{
    struct vms_lock_entry *lock;
    struct vms_lock_resource *res;

    if (valblk == NULL || master_lkid == VMS_DLM_LKID_UNSET || req_csid == 0u)
        return SS__BADPARAM;

    lock = lock_find_by_id(master_lkid);   /* takes a reference */
    if (!lock)
        return SS__IVLOCKID;
    if (lock->proxy || lock->req_csid == 0 || lock->req_csid != req_csid) {
        lock_put(lock);
        return SS__IVLOCKID;
    }

    res = lock->resource;
    exec_lock(&res->lock);
    /* !waiting: a queued request has not written the block; only a real
     * granted holder's demote flushes it (mirrors the xnode_deq guard). */
    if (!lock->waiting)
        memcpy(res->valblk, valblk, LCK_VALBLK_SIZE);
    exec_unlock(&res->lock);
    lock_put(lock);
    return SS__NORMAL;
}

/* ================================================================
 * REMASTER ADOPTION (rd vms-14fd) -- the contract is vms_dlm_adopt.h
 * ================================================================
 *
 * WHAT IS BUILT HERE, IN ONE SENTENCE: when the cluster hands this node a lock
 * tree, the engine ends up HOLDING it -- a real RSB per resource, a real LKB
 * per remote holder's lock, each stamped with the holder's identity -- so that
 * the handle this node answers a 0x12 record with is a handle it MINTED, and
 * the holder's next request on that lock is served by the shipping master path.
 *
 * WHAT IS NOT BUILT HERE: any op-0x14. See the header's INV-6 note -- two of
 * its cells are ungrounded, and a minted field has crashed two real lab peers.
 */

/* A refusal is a COUNTED fact, not a silence: every honest decline below comes
 * through here so the diagnostic and the behaviour cannot drift apart. Never
 * called with the adoption lock held. */
static uint32_t dlm_adopt_refuse(uint32_t status)
{
    exec_lock(&vms_dlm_adopt_lock_g);
    vms_dlm_adoptions_refused_n++;
    exec_unlock(&vms_dlm_adopt_lock_g);
    return status;
}

/* The tree's identity must be COMPLETE. "Which resource of that name" has no
 * honest default (rd vms-b5b0): guessing it adopts somebody else's tree. */
/* The counted length of a record's name (rd vms-326); 0 means the caller
 * stated only the NUL-terminated spelling, and an empty one is no name. */
static uint32_t adopt_tree_name_len(const struct vms_dlm_adopt_tree *t)
{
    if (t->resnam_len != 0u)
        return (uint32_t)t->resnam_len;
    return (uint32_t)strnlen(t->resnam, sizeof(t->resnam));
}

static uint32_t adopt_rec_name_len(const struct vms_dlm_adopt_lock_rec *r)
{
    if (r->resnam_len != 0u)
        return (uint32_t)r->resnam_len;
    return (uint32_t)strnlen(r->resnam, sizeof(r->resnam));
}

static int dlm_adopt_tree_ok(const struct vms_dlm_adopt_tree *t)
{
    if (t == NULL || !t->ident_valid)
        return 0;
    if (!res_name_len_ok(adopt_tree_name_len(t)))
        return 0;
    if (t->old_master_csid == 0u)
        return 0;   /* a hand-over from nobody is not a hand-over */
    return 1;
}

/* The res_key for a tree's ROOT resource: parentless, by definition. */
static struct res_key dlm_adopt_root_key(const struct vms_dlm_adopt_tree *t)
{
    struct res_key k;

    k.name = t->resnam;
    k.name_len = adopt_tree_name_len(t);
    k.parent = NULL;
    k.group = t->res_group;
    k.mode = t->res_mode;
    return k;
}

/* The open adoption of this tree, or NULL. Caller holds vms_dlm_adopt_lock_g.
 * Matched on the ROOT RESOURCE's full identity: the only thing that names a
 * tree. */
static struct dlm_adoption *dlm_adopt_find_locked(const struct vms_dlm_adopt_tree *t)
{
    struct dlm_adoption *a;

    exec_list_for_each_entry(a, &vms_dlm_adoptions, link) {
        struct vms_lock_resource *r = a->root;

        if (r->res_group == t->res_group && r->res_mode == t->res_mode &&
            res_name_is(r, t->resnam, adopt_tree_name_len(t)))
            return a;
    }
    return NULL;
}

/* The open adoption with this generation, or NULL. Caller holds the lock. */
static struct dlm_adoption *dlm_adopt_find_gen_locked(uint32_t gen)
{
    struct dlm_adoption *a;

    exec_list_for_each_entry(a, &vms_dlm_adoptions, link)
        if (a->gen == gen)
            return a;
    return NULL;
}

/* The next generation number. Never 0: 0 on an LKB means "no adoption
 * installed this", which is true of every other lock in the database. */
static uint32_t dlm_adopt_next_gen_locked(void)
{
    if (++vms_dlm_adopt_next_gen == 0u)
        vms_dlm_adopt_next_gen = 1u;
    return vms_dlm_adopt_next_gen;
}

uint32_t vms_lock_dlm_adopt_open(const struct vms_dlm_adopt_tree *t)
{
    struct dlm_adoption *a;
    struct vms_lock_resource *res;
    struct res_key k;

    if (!dlm_adopt_tree_ok(t))
        return dlm_adopt_refuse(SS__BADPARAM);
    /*
     * A NODE THAT DOES NOT KNOW WHO IT IS MAY NOT ASSERT MASTERY. vms_local_csid
     * is the cluster's own assignment (vms_dlm_master.h §1b); unassigned, every
     * LKB this adoption created would carry a placeholder identity.
     */
    if (vms_local_csid == 0u)
        return dlm_adopt_refuse(SS__UNSUPPORTED);
    /* Condition 4 (rd vms-c27): no delivery proc, no master-side locks. */
    if (dlm_delivery_proc_get() == NULL)
        return dlm_adopt_refuse(SS__UNSUPPORTED);

    a = exec_zalloc(sizeof(*a));           /* may sleep: before the lock */
    if (a == NULL)
        return dlm_adopt_refuse(SS__INSFMEM);

    k = dlm_adopt_root_key(t);
    res = resource_find_or_create_key(&k); /* may sleep; +1 reference */
    if (res == NULL) {
        exec_free(a);
        return dlm_adopt_refuse(SS__INSFMEM);
    }

    exec_lock(&vms_dlm_adopt_lock_g);
    if (dlm_adopt_find_locked(t) != NULL) {
        /* A second hand-over of a tree already being adopted. Taking it would
         * open a transaction whose abort could undo the first one's locks. */
        exec_unlock(&vms_dlm_adopt_lock_g);
        resource_release(res);
        exec_free(a);
        return dlm_adopt_refuse(SS__UNSUPPORTED);
    }
    a->root = res;
    a->gen = dlm_adopt_next_gen_locked();
    a->old_master_csid = t->old_master_csid;

    exec_lock(&res->lock);
    a->prev_master_csid = res->master_csid;
    res->master_csid = vms_local_csid;   /* this node masters it now */
    res->dir_valid = 0;                  /* the routing question is settled */
    exec_unlock(&res->lock);

    exec_list_add_tail(&a->link, &vms_dlm_adoptions);
    vms_dlm_adoptions_opened_n++;
    exec_unlock(&vms_dlm_adopt_lock_g);
    return SS__NORMAL;
}

/* One 0x12 record this executive can act on at all. A zero holder CSID or a
 * zero holder handle names a lock nothing can be tagged with; an all-NL record
 * is not a lock a remaster carries. Refused, never defaulted. */
static int dlm_adopt_rec_ok(const struct vms_dlm_adopt_lock_rec *r)
{
    if (r == NULL || !r->ident_valid)
        return 0;
    if (!res_name_len_ok(adopt_rec_name_len(r)))
        return 0;
    if (r->holder_csid == 0u || r->holder_lkid == VMS_DLM_LKID_UNSET)
        return 0;
    if (r->granted_mode > LCK_K_EXMODE || r->requested_mode > LCK_K_EXMODE)
        return 0;
    if (r->granted_mode == LCK_K_NLMODE && r->requested_mode == LCK_K_NLMODE)
        return 0;
    if (r->queue_state > 2u)
        return 0;
    return 1;
}

/* A root record must be about THE TREE THAT WAS HANDED OVER. A root record
 * naming another resource would adopt a second tree inside this transaction --
 * and an abort would then release locks of a tree nobody handed us. */
static int dlm_adopt_rec_is_the_root(const struct vms_dlm_adopt_tree *t,
                                     const struct vms_dlm_adopt_lock_rec *r)
{
    return r->res_group == t->res_group && r->res_mode == t->res_mode &&
           adopt_rec_name_len(r) == adopt_tree_name_len(t) &&
           memcmp(r->resnam, t->resnam, adopt_tree_name_len(t)) == 0;
}

/*
 * THE PARENT RESOURCE a sub-record's lock belongs under, LOOKED UP and not
 * trusted (rd vms-14fd). The record names body[40:44], the parent's NEW-MASTER
 * handle -- a value this engine itself minted and answered in the 82/01 for the
 * parent record. So it must name a lock that
 *
 *   exists here, is not a proxy, was installed by THIS adoption (adopt_gen),
 *   and is held for the SAME holder,
 *
 * or the record is refused. Those four checks are the difference between
 * building the holder's real tree and letting a frame field choose which
 * resource this node creates a lock under.
 *
 * Returns the parent LOCK, WITH ITS REFERENCE STILL HELD, or NULL. The caller
 * must lock_put() it only AFTER resource_find_or_create_key has taken its own
 * reference on the parent resource -- exactly the discipline vms_enq_core_ex's
 * sublock path follows, and for the same reason: a borrowed `->resource`
 * pointer is only valid while something holds the lock that owns it.
 */
static struct vms_lock_entry *dlm_adopt_parent_lock(uint32_t gen,
                                                    const struct vms_dlm_adopt_lock_rec *r)
{
    struct vms_lock_entry *plock = lock_find_by_id(r->parent_master_lkid);

    if (plock == NULL)
        return NULL;
    if (plock->proxy || plock->adopt_gen != gen ||
        plock->req_csid != r->holder_csid || plock->resource == NULL) {
        lock_put(plock);
        return NULL;
    }
    return plock;
}

/*
 * A RETRANSMITTED RECORD (D-DLM-5, the same idempotency the master's ENQ path
 * has). The holder re-sends its 0x12 when it has not seen the 82/01; minting a
 * second LKB would double the tree and give the holder two handles for one
 * lock. Caller holds res->lock. Returns the existing lock, or NULL.
 */
static struct vms_lock_entry *dlm_adopt_dup_locked(struct vms_lock_resource *res,
                                                   const struct vms_dlm_adopt_lock_rec *r)
{
    struct vms_lock_entry *l;

    exec_list_for_each_entry(l, &res->granted, res_granted) {
        if (!l->proxy && l->req_csid == r->holder_csid &&
            l->req_lkid == r->holder_lkid)
            return l;
    }
    exec_list_for_each_entry(l, &res->waiting, res_waiting) {
        if (!l->proxy && l->req_csid == r->holder_csid &&
            l->req_lkid == r->holder_lkid)
            return l;
    }
    return NULL;
}

/*
 * ALLOCATE the master-side LKB for one adopted lock and fill it from the
 * record. Nothing is linked yet, and nothing here may run under a spinlock:
 * both exec_zalloc and exec_cv_init may sleep on a substrate.
 *
 * The mode, the holder's identity and the holder's own handle are the holder's
 * REAL values, carried in the 0x12 record it built from its own lock database
 * -- the same provenance vms_lock_dlm_xnode_rebuild relies on.
 */
static struct vms_lock_entry *dlm_adopt_alloc_lkb(const struct vms_dlm_adopt_lock_rec *r,
                                                  uint32_t gen, uint32_t parent_lkid,
                                                  struct vms_proc *proc)
{
    struct vms_lock_entry *lock = exec_zalloc(sizeof(*lock));

    if (lock == NULL)
        return NULL;
    lock->refcount = 1;
    lock->granted_mode = r->granted_mode;
    lock->requested_mode = r->requested_mode;
    lock->proc = proc;
    lock->waiting = 0;
    lock->grant_state = SS__NORMAL;      /* granted -- and granted before us */
    lock->acmode = PSL_C_KERNEL;         /* condition 1: never proc->current_mode */
    lock->req_csid = r->holder_csid;     /* condition 2: held FOR this system */
    lock->req_lkid = r->holder_lkid;     /* the holder's OWN handle */
    lock->parent_id = parent_lkid;       /* OUR handle for its parent, or 0 */
    lock->adopt_gen = gen;
    /*
     * THE HOLDER'S OWN COPY OF THE VALUE BLOCK, when its record carried one.
     * It is what the holder read at its grant, so it is what this LKB holds;
     * $GETLKI on the master's copy then reports the block that exists rather
     * than sixteen zeros. A record with none leaves this zero -- the holder
     * did not tell us its copy, and inventing one is the placeholder INV-6
     * forbids (the RESOURCE's block is left alone for the same reason, in
     * dlm_adopt_link_lkb).
     */
    if (r->valblk_present)
        memcpy(lock->valblk, r->valblk, LCK_VALBLK_SIZE);
    exec_cv_init(&lock->wait_wq);
    return lock;
}

/*
 * THE FAILOVER REBUILD'S VALUE-BLOCK RULE (rd vms-427). Caller holds res->lock
 * and this node masters `res`. A pair a holder carries into the rebuild -- this
 * node's own proxy LKB's at a 0xf9 promotion, or a survivor's record's -- goes
 * onto the RSB only when the RSB holds none or holds an EARLIER sequence.
 *
 * Measured (tools/cluster/dlm_rebuild08_census.py section 10): of the real
 * 0xfa ROOT answers a holder gave after being told 0xf9 for that tree, 351
 * return its own record's pair where the incoming record carried the same
 * pair; where they differ, 3 return the incoming pair (its sequence higher)
 * and 1 its own (RA1b frame 7400: own seq 2, incoming seq 1). SDA on vms-2fa
 * arm 1 shows the 0xf9 holder's block on the RSB it then masters. A pair with
 * no sequence is no pair (336 of 336 real records with a block carry one), so
 * it never replaces anything.
 *
 * NOT DONE HERE: real VMS shows that RSB at Seqnum 2 and status INVALID after
 * the transition (vms-2fa arm 1, lab874f DEPU), while every answer inside the
 * rebuild window still returns the record's sequence (lab874f frame 5323). No
 * frame shows what a later grant says about that state, so it is not built.
 */
static void dlm_rsb_take_rebuild_pair_locked(struct vms_lock_resource *res,
                                             const uint8_t *valblk,
                                             uint32_t seq)
{
    if (seq == 0u)
        return;
    if (res->valblk_seq != 0u && seq <= res->valblk_seq)
        return;
    memcpy(res->valblk, valblk, LCK_VALBLK_SIZE);
    res->valblk_seq = seq;
}

/*
 * LINK the prepared LKB into the database: a fresh lock id, the delivery proc's
 * lock list, and the resource's GRANTED queue.
 *
 * Reconstructed DIRECTLY onto res->granted, exactly as
 * vms_lock_dlm_xnode_rebuild does and for the same reason: re-running the
 * enqueue core would re-DERIVE a grant against this node's (empty) queues
 * instead of preserving the grant the holder REALLY HOLDS right now.
 */
static void dlm_adopt_link_lkb(struct vms_lock_resource *res,
                               struct vms_lock_entry *lock,
                               const struct vms_dlm_adopt_lock_rec *r,
                               int rebuild)
{
    struct vms_proc *proc = lock->proc;

    lock->resource = res;
    lock_insert_id(lock);                /* a fresh lkid THIS engine minted */

    exec_lock(&proc->lock_list_lock);
    exec_list_add_tail(&lock->proc_list, &proc->locks);
    proc->lock_count++;
    exec_unlock(&proc->lock_list_lock);

    exec_lock(&res->lock);
    res->master_csid = vms_local_csid;   /* every resource in the tree */
    /*
     * THE VALUE BLOCK, ONLY WHEN THE RECORD CARRIED ONE. Absent means the
     * resource's own block is LEFT ALONE: sixteen zeros written over a real
     * block destroys data and calls it an adoption (INV-6).
     */
    if (r->valblk_present && rebuild) {
        /* A FAILOVER record (op 0x08) does not overwrite a LATER pair the
         * RSB already holds -- the 0xf9 holder's own, or an earlier
         * survivor's (rd vms-427, dlm_rsb_take_rebuild_pair_locked). */
        dlm_rsb_take_rebuild_pair_locked(res, r->valblk, r->valblk_seq);
    } else if (r->valblk_present) {
        memcpy(res->valblk, r->valblk, LCK_VALBLK_SIZE);
        /* ...and its SEQUENCE, which the record carried beside it
         * (body[104:108], rd vms-ed5). A block without its sequence tells the
         * holder its value block was reset. */
        res->valblk_seq = r->valblk_seq;
    }
    /*
     * ON THE QUEUE THE HOLDER SAID (rd vms-0db, body[110]): a real new master
     * puts a converting record on its conversion queue and a waiting one on
     * its waiting queue, still blocked (PA7, PB3). Neither is granted here:
     * the rebuild's settle (vms_lock_dlm_rebuild_settle) decides them once
     * every survivor's record is in.
     */
    if (r->queue_state == 0u) {
        exec_list_add_tail(&lock->res_granted, &res->granted);
    } else {
        lock->waiting = 1;
        lock->grant_state = 0;
        if (r->queue_state == 1u)
            lock->granted_mode = LCK_K_NLMODE;   /* never granted: body[31] 0 */
        else
            lock->flags |= LCK_M_CONVERT;        /* a conversion, held at [31] */
        exec_list_add_tail(&lock->res_waiting, &res->waiting);
        vms_dlm_rebuild_hold = 1;
    }
    exec_unlock(&res->lock);
}

/*
 * THE 82/01 ANSWER'S FIELDS, READ BACK OFF WHAT NOW EXISTS -- not copied from
 * the record and not carried down from the code above. That is what makes
 * body[20:24] an executive read rather than a counter put on the wire.
 */
static void dlm_adopt_fill_result(struct vms_lock_entry *lock,
                                  struct vms_lock_resource *res,
                                  uint8_t duplicate,
                                  struct vms_dlm_adopt_lock_result *out)
{
    int i;

    memset(out, 0, sizeof(*out));
    exec_lock(&res->lock);
    out->master_lkid  = lock->lkid;
    out->holder_lkid  = lock->req_lkid;
    out->granted_mode = (uint8_t)lock->granted_mode;
    memcpy(out->valblk, res->valblk, LCK_VALBLK_SIZE);
    out->valblk_seq = res->valblk_seq;
    exec_unlock(&res->lock);
    out->duplicate = duplicate;
    for (i = 0; i < LCK_VALBLK_SIZE; i++)
        if (out->valblk[i]) { out->valblk_present = 1u; break; }
    /* A sequence with an all-zero block is still a block: the resource has one
     * and it happens to read as zeros. 399 of 399 real records with a non-zero
     * block carry a non-zero sequence and 21 of 21 with a zero block carry
     * zero, so the two agree -- but neither is read as an assertion about the
     * other (rd vms-ed5). */
    if (out->valblk_seq != 0u)
        out->valblk_present = 1u;
    /* A resource with no block says so and carries none: sixteen zeros
     * presented as an LVB is the placeholder INV-6 forbids. */
    if (!out->valblk_present) {
        memset(out->valblk, 0, LCK_VALBLK_SIZE);
        out->valblk_seq = 0u;
    }
}

/* Is this adoption still open and still ours to add to? Caller holds the lock.
 * Checked AGAIN after the allocations above, because they may sleep and the
 * 0x13 (or an abort) can have closed the transaction in between. */
static struct dlm_adoption *dlm_adopt_still_open_locked(uint32_t gen)
{
    struct dlm_adoption *a = dlm_adopt_find_gen_locked(gen);

    return (a != NULL && !a->aborting) ? a : NULL;
}

/* Snapshot the open adoption of `t`: its generation, or 0 when there is none to
 * add to. A 0x12 outside an open adoption creates NO lock state -- a record for
 * a tree nobody handed us is a record this node has no authority over. */
static uint32_t dlm_adopt_gen_of(const struct vms_dlm_adopt_tree *t)
{
    struct dlm_adoption *a;
    uint32_t gen = 0u;

    exec_lock(&vms_dlm_adopt_lock_g);
    a = dlm_adopt_find_locked(t);
    if (a != NULL && !a->aborting)
        gen = a->gen;
    exec_unlock(&vms_dlm_adopt_lock_g);
    return gen;
}

uint32_t vms_lock_dlm_adopt_lock(const struct vms_dlm_adopt_tree *t,
                                 const struct vms_dlm_adopt_lock_rec *r,
                                 struct vms_dlm_adopt_lock_result *out)
{
    struct dlm_adoption *a;
    struct vms_lock_resource *res;
    struct vms_lock_entry *lock, *dup, *plock = NULL;
    struct vms_proc *proc;
    struct res_key k;
    uint32_t gen, parent_lkid = 0u;

    if (out == NULL)
        return SS__BADPARAM;
    memset(out, 0, sizeof(*out));
    if (!dlm_adopt_tree_ok(t) || !dlm_adopt_rec_ok(r))
        return dlm_adopt_refuse(SS__BADPARAM);

    proc = dlm_delivery_proc_get();
    if (proc == NULL)
        return dlm_adopt_refuse(SS__UNSUPPORTED);

    gen = dlm_adopt_gen_of(t);
    if (gen == 0u)
        return dlm_adopt_refuse(SS__IVLOCKID);

    if (r->parent_master_lkid == VMS_DLM_LKID_UNSET) {
        if (!dlm_adopt_rec_is_the_root(t, r))
            return dlm_adopt_refuse(SS__BADPARAM);
    } else {
        plock = dlm_adopt_parent_lock(gen, r);
        if (plock == NULL)
            return dlm_adopt_refuse(SS__IVLOCKID);
        parent_lkid = plock->lkid;
    }

    k.name = r->resnam;
    k.name_len = adopt_rec_name_len(r);
    /* NULL parent for the root record: a tree, not a flat set of same-named
     * roots. The parent lock's reference is still held, so k.parent cannot be
     * freed under resource_find_or_create_key. */
    k.parent = plock ? plock->resource : (struct vms_lock_resource *)0;
    k.group = r->res_group;
    k.mode = r->res_mode;
    res = resource_find_or_create_key(&k);     /* may sleep; +1 reference */
    if (plock != NULL)
        lock_put(plock);
    if (res == NULL)
        return dlm_adopt_refuse(SS__INSFMEM);

    lock = dlm_adopt_alloc_lkb(r, gen, parent_lkid, proc);  /* may sleep */
    if (lock == NULL) {
        resource_release(res);
        return dlm_adopt_refuse(SS__INSFMEM);
    }

    exec_lock(&vms_dlm_adopt_lock_g);
    a = dlm_adopt_still_open_locked(gen);
    if (a == NULL) {
        exec_unlock(&vms_dlm_adopt_lock_g);
        lock_entry_free(lock);
        resource_release(res);
        return dlm_adopt_refuse(SS__IVLOCKID);
    }
    /* The retransmit check is made HERE, under the resource lock and the
     * adoption lock, so two copies of one record cannot both install. */
    exec_lock(&res->lock);
    dup = dlm_adopt_dup_locked(res, r);
    exec_unlock(&res->lock);
    if (dup != NULL) {
        dlm_adopt_fill_result(dup, res, 1u, out);
        exec_unlock(&vms_dlm_adopt_lock_g);
        lock_entry_free(lock);
        resource_release(res);
        return SS__NORMAL;
    }
    dlm_adopt_link_lkb(res, lock, r, 0);
    a->n_locks++;
    dlm_adopt_fill_result(lock, res, 0u, out);
    exec_unlock(&vms_dlm_adopt_lock_g);
    /* The resource reference taken above is now held BY the lock, exactly as
     * the enqueue path holds it; it goes back when the lock is released. */
    return SS__NORMAL;
}

/*
 * THE END OF THE RECORDS (the 0x13). The transaction closes and its locks
 * become ordinary master-side locks: adopt_gen is cleared, so nothing can undo
 * them as a group any more -- the only things that release them now are their
 * holder's own $DEQ and its departure from the cluster (rd vms-4d3).
 */
static void dlm_adopt_clear_gen(uint32_t gen)
{
    struct vms_lock_resource *res;
    int bkt;

    exec_lock(&vms_res_hash_lock);
    exec_hash_for_each(vms_res_hash, bkt, res, hash_node) {
        struct vms_lock_entry *l;

        exec_lock(&res->lock);
        exec_list_for_each_entry(l, &res->granted, res_granted)
            if (l->adopt_gen == gen)
                l->adopt_gen = 0u;
        exec_list_for_each_entry(l, &res->waiting, res_waiting)
            if (l->adopt_gen == gen)
                l->adopt_gen = 0u;
        exec_unlock(&res->lock);
    }
    exec_unlock(&vms_res_hash_lock);
}

/* ================================================================
 * AND THIS NODE'S OWN LOCKS IN THE TREE STOP BEING PROXIES
 * ================================================================
 *
 * rd vms-3ac, THE COMPLETENESS FIX. The adoption above installs the OTHER
 * holders' locks. It used to leave THIS node's own locks on the adopted
 * resource exactly as they were: proxy LKBs naming the OLD master and the
 * handle the old master minted. Measured consequence, on a real V7.3 node
 * (tests/lab/captures/vms-3ac-invlockid-20261021): when the local holder ended,
 * the proxy release path did what a proxy release does -- it sent the recorded
 * master a cat-0x02 op-0x03 naming that handle -- and the recorded master, which
 * by then had no resource block for the name at all, took
 *
 *     **** Fatal BUG CHECK, version = V7.3  INVLOCKID, Invalid lock id
 *          R1 = 370004A7
 *
 * dumped memory and rebooted, and the cluster lost quorum behind it.
 *
 * dlm_proxy_post() REFUSES such a post (the fail-safe, and it stays), but the
 * stale handle is removed AT ITS SOURCE here: a tree this node has been handed
 * is a tree this node MASTERS, so its own locks on it are master-side locks.
 * Then the release is local by construction, a CONVERT of one is decided here
 * instead of failing honestly, and nothing is left for the fail-safe to catch.
 *
 * WHAT IS NOT DONE HERE, deliberately: the resource's VALUE BLOCK is not
 * installed from the promoted lock's own copy. That copy is what the lock's
 * GRANT returned, and the resource's block may have been written since. The
 * new master is TOLD the block instead: the old master sends it an op-0x1a for
 * every lock it holds in the tree, carrying the old RSB's block and sequence
 * (rd vms-26e: 1112 such frames in the corpus, RA7 fire A the controlled one),
 * and vms_lock_dlm_adopt_valblk() below writes it onto the resource while the
 * adoption is open -- so by the time this sweep runs the block is already the
 * one the old master held, and nothing here has to guess it.
 */

/*
 * How deep a sublock chain this walk will follow. A bound, not a policy: the
 * walk must terminate even if a resource chain were ever made cyclic, and VMS's
 * own sublock nesting is limited (Davis SS6: a lock's parent chain is finite and
 * shallow -- $ENQ returns SS$_EXDEPTH past the limit).
 */
#define DLM_RES_TREE_MAX_DEPTH 32

/*
 * Is `res` the adopted tree's root, or a resource somewhere under it?
 *
 * Walked up the PARENT CHAIN, which is the only thing that says a resource
 * belongs to a tree. A resource's parent is set when the block is created and
 * never changes, and a child holds a reference on its parent
 * (resource_find_or_create_key), so a live child's ancestors are live too and
 * this needs no second resource lock.
 */
static int dlm_res_within_tree(const struct vms_lock_resource *res,
                               const struct vms_lock_resource *root)
{
    int depth;

    for (depth = 0; res != NULL && depth <= DLM_RES_TREE_MAX_DEPTH; depth++) {
        if (res == root)
            return 1;
        res = res->parent;
    }
    return 0;
}

/*
 * The lock id of the next proxy LKB of OURS inside the adopted tree, either a
 * PENDING one or a granted one as `pending` asks.
 *
 * A SNAPSHOT, for the reason dlm_find_lock_of_csid states: the promotion itself
 * must run with the resource hash lock dropped, because promoting a pending
 * request runs try_grant_waiters() -- which nests the AST and hibernate locks
 * under res->lock. This sweep adds no lock edge the shipping grant path does
 * not already have.
 */
static int dlm_adopt_scan_own_proxy(const struct vms_lock_resource *root,
                                    int pending, uint32_t *lkid)
{
    struct vms_lock_resource *res;
    int bkt, found = 0;

    exec_lock(&vms_res_hash_lock);
    exec_hash_for_each(vms_res_hash, bkt, res, hash_node) {
        struct vms_lock_entry *l;

        if (!dlm_res_within_tree(res, root))
            continue;
        exec_lock(&res->lock);
        exec_list_for_each_entry(l, &res->proxies, res_proxy) {
            if (!!l->waiting != !!pending)
                continue;
            *lkid = l->lkid;
            found = 1;
            break;
        }
        exec_unlock(&res->lock);
        if (found)
            break;
    }
    exec_unlock(&vms_res_hash_lock);
    return found;
}

/*
 * Promote the one proxy LKB named by `lkid`, re-checking under the resource
 * lock everything the snapshot above read without it. Returns 1 when a proxy
 * really became a local lock.
 *
 * A GRANTED proxy goes STRAIGHT ONTO res->granted at the mode it is already
 * held at -- the same way the 0x12 records' locks are installed, and for the
 * same reason (vms_lock_dlm_xnode_rebuild's comment): re-running the local
 * granting algorithm would re-DERIVE a decision the cluster has already made
 * about a lock somebody is holding right now. A PENDING one, which nobody has
 * granted, is decided HERE now -- the transition vms_lock_dlm_assume_mastery
 * makes when the directory answers "there is no master, you master it".
 */
static int dlm_adopt_promote_lkid(uint32_t lkid,
                                  const struct vms_lock_resource *root)
{
    struct vms_lock_entry *lock = lock_find_by_id(lkid);
    struct vms_lock_resource *res;
    int promoted = 0;

    if (lock == NULL)
        return 0;
    res = lock->resource;
    if (res == NULL || !dlm_res_within_tree(res, root)) {
        lock_put(lock);
        return 0;
    }

    exec_lock(&res->lock);
    if (lock->proxy) {
        if (lock->waiting) {
            dlm_promote_proxy_locked(res, lock);
        } else {
            /*
             * THE BLOCK THIS LOCK WAS LAST TOLD BECOMES THE RSB'S (rd
             * vms-427). On the proxy side the pair lives on the LKB only (the
             * grant writes lock->valblk/valblk_seq, rd vms-8159), and this
             * node is now the resource's master: without this the RSB keeps
             * zeros and the next grant hands a remote requester a zero block
             * at sequence 0 -- what VAX2's SDA showed for DEPT in lab874f.
             * Read before dlm_proxy_stops_being_one_locked clears the LKB's
             * sequence; never a template.
             */
            dlm_rsb_take_rebuild_pair_locked(res, lock->valblk,
                                             lock->valblk_seq);
            dlm_proxy_stops_being_one_locked(lock);
            exec_list_add_tail(&lock->res_granted, &res->granted);
        }
        promoted = 1;
    }
    exec_unlock(&res->lock);
    lock_put(lock);
    return promoted;
}

/*
 * Convert every lock THIS NODE holds in the adopted tree out of proxy state.
 * Returns how many really went.
 *
 * GRANTED FIRST, then pending: a request this node has not been granted must be
 * decided against the holders that really hold the resource, and our own held
 * lock is one of them. Each promotion takes its LKB off res->proxies, so the
 * scan cannot return the same lock twice and the loop terminates; a lock that
 * went away under us ends its pass rather than spinning.
 */
static uint32_t dlm_adopt_promote_own_locks(const struct vms_lock_resource *root)
{
    uint32_t n = 0u;
    int pending;

    for (pending = 0; pending <= 1; pending++) {
        uint32_t lkid = 0u;

        while (dlm_adopt_scan_own_proxy(root, pending, &lkid)) {
            if (!dlm_adopt_promote_lkid(lkid, root))
                break;
            n++;
        }
    }
    return n;
}

/*
 * THE OLD MASTER'S VALUE BLOCK FOR A LOCK OF OURS (rd vms-26e, op 0x1a). The
 * contract is in vms_dlm_adopt.h; the shape of it is: find OUR proxy by our own
 * handle, find the OPEN adoption whose tree holds its resource and whose old
 * master is the sender, re-check the proxy's recorded master and handle under
 * the resource lock, then write the RESOURCE's block and sequence.
 *
 * LOCK ORDER is the adoption entry points' own: vms_dlm_adopt_lock_g, then
 * res->lock. dlm_proxy_find takes and drops the lock-id lock before either, and
 * the reference it returns keeps the resource -- and so its parent chain, which
 * dlm_res_within_tree walks -- alive.
 */
uint32_t vms_lock_dlm_adopt_valblk(const struct vms_dlm_adopt_valblk *v)
{
    struct vms_lock_entry *lock;
    struct vms_lock_resource *res;
    struct dlm_adoption *a;
    uint32_t st = SS__IVLOCKID;

    if (v == NULL || v->from_csid == 0u ||
        v->holder_lkid == VMS_DLM_LKID_UNSET ||
        v->master_lkid == VMS_DLM_LKID_UNSET)
        return SS__BADPARAM;

    lock = dlm_proxy_find(v->holder_lkid);
    if (lock == NULL)
        return SS__IVLOCKID;      /* no proxy of ours by that handle */
    res = lock->resource;

    exec_lock(&vms_dlm_adopt_lock_g);
    exec_list_for_each_entry(a, &vms_dlm_adoptions, link) {
        if (a->aborting || a->old_master_csid != v->from_csid)
            continue;
        if (!dlm_res_within_tree(res, a->root))
            continue;

        exec_lock(&res->lock);
        /* Still a proxy, still the sender's lock, still the sender's handle:
         * a frame naming somebody else's lock writes nothing. */
        if (lock->proxy && lock->master_csid == v->from_csid &&
            lock->master_lkid == v->master_lkid) {
            if (v->valblk_present) {
                memcpy(res->valblk, v->valblk, LCK_VALBLK_SIZE);
                res->valblk_seq = v->valblk_seq;
                vms_dlm_adopt_valblks_n++;
            }
            st = SS__NORMAL;
        }
        exec_unlock(&res->lock);
        break;
    }
    exec_unlock(&vms_dlm_adopt_lock_g);
    lock_put(lock);
    return st;
}

uint32_t vms_lock_dlm_adopt_valblks_applied(void)
{
    uint32_t n;

    exec_lock(&vms_dlm_adopt_lock_g);
    n = vms_dlm_adopt_valblks_n;
    exec_unlock(&vms_dlm_adopt_lock_g);
    return n;
}

/* ==========================================================================
 * THE HOLDER'S HALF OF A REMASTER (rd vms-33a; contract vms_dlm_adopt.h)
 *
 * This node holds locks in a tree a real VMS node is moving to a third node.
 * Three reads and one write, every one of them against the PROXY LKBs this
 * node already holds -- nothing here creates a lock or a resource:
 *
 *   _next    which of my locks in that tree still names the OLD master and is
 *            ready to be described (its parent, if it has one, already names
 *            the NEW master), and everything its op-0x12 record carries;
 *   _rehome  the new master answered: replace that proxy's master and handle;
 *   _valblk  the old master's op-0x1a: the resource's block and sequence,
 *            which the record relays.
 *
 * LOCK ORDER is the snapshot discipline dlm_adopt_scan_own_proxy uses: the
 * scan holds the hash lock and ONE resource lock at a time and returns only a
 * lock id; every later read re-finds the LKB by id and takes only its own
 * resource's lock. No two resource locks are ever held together.
 * ========================================================================== */

/* The root resource of `t`, or NULL. Caller holds vms_res_hash_lock. */
static struct vms_lock_resource *dlm_handover_root_locked(
    const struct vms_dlm_adopt_tree *t)
{
    struct res_key k = dlm_adopt_root_key(t);

    return resource_find_key(&k);
}

/*
 * The SMALLEST lock id above `after` of a proxy of ours in the tree that is
 * GRANTED, names `old_csid` as its master and carries that master's handle --
 * a snapshot (lock id and parent id), for the reason the header gives.
 */
static int dlm_handover_scan(const struct vms_dlm_adopt_tree *t,
                             uint64_t after, uint64_t *key,
                             uint32_t *parent_id)
{
    struct vms_lock_resource *root, *res;
    int bkt, found = 0;
    uint64_t best = 0u;
    uint32_t best_parent = 0u;

    exec_lock(&vms_res_hash_lock);
    root = dlm_handover_root_locked(t);
    if (root != NULL) {
        exec_hash_for_each(vms_res_hash, bkt, res, hash_node) {
            struct vms_lock_entry *l;

            if (!dlm_res_within_tree(res, root))
                continue;
            exec_lock(&res->lock);
            exec_list_for_each_entry(l, &res->proxies, res_proxy) {
                uint64_t k;

                if (l->master_csid != t->old_master_csid ||
                    !dlm_proxy_describable_locked(l))
                    continue;
                /* QUEUE ORDER (rd vms-0db): granted, converting, waiting
                 * -- then lock id. A tree of granted locks only keeps the
                 * lock-id order it always had. */
                k = ((uint64_t)dlm_proxy_queue_rank(l) << 32) | l->lkid;
                if (k <= after)
                    continue;
                if (!found || k < best) {
                    best = k;
                    best_parent = l->parent_id;
                    found = 1;
                }
            }
            exec_unlock(&res->lock);
        }
    }
    exec_unlock(&vms_res_hash_lock);
    if (found) {
        *key = best;
        *parent_id = best_parent;
    }
    return found;
}

/*
 * The NEW master's handle for a parent lock of ours: 1 and `*handle` when the
 * parent is a proxy that already names `new_csid` with a handle that master
 * minted; 0 otherwise (not yet re-homed, gone, or not a proxy).
 */
static int dlm_handover_parent_handle(uint32_t parent_id, uint32_t new_csid,
                                      uint32_t *handle)
{
    struct vms_lock_entry *p = lock_find_by_id(parent_id);
    struct vms_lock_resource *pres;
    int ok = 0;

    if (p == NULL)
        return 0;
    pres = p->resource;
    if (pres != NULL) {
        exec_lock(&pres->lock);
        if (p->proxy && p->master_csid == new_csid &&
            p->master_lkid != VMS_DLM_LKID_UNSET) {
            *handle = p->master_lkid;
            ok = 1;
        }
        exec_unlock(&pres->lock);
    }
    lock_put(p);
    return ok;
}

/* Fill `out` off the LKB and RSB, re-checking under the resource lock what the
 * scan read without it. 1 when the lock is still what the scan saw. */
static int dlm_handover_fill(uint32_t lkid, const struct vms_dlm_adopt_tree *t,
                             uint32_t parent_handle,
                             struct vms_dlm_handover_rec *out)
{
    struct vms_lock_entry *lock = dlm_proxy_find(lkid);
    struct vms_lock_resource *res;
    int ok = 0;

    if (lock == NULL)
        return 0;
    res = lock->resource;
    if (res != NULL) {
        exec_lock(&res->lock);
        if (lock->proxy && dlm_proxy_describable_locked(lock) &&
            lock->master_csid == t->old_master_csid &&
            res->name_len >= 1u && res->name_len <= sizeof(out->resnam)) {
            memset(out, 0, sizeof(*out));
            memcpy(out->resnam, res->name, res->name_len);
            out->resnam_len = res->name_len;
            out->res_group = res->res_group;
            out->res_mode = res->res_mode;
            out->holder_lkid = lock->lkid;
            /* The id of the process whose lock this is, off its PCB -- the
             * SAME EPID composition dlm_proxy_fill_post makes for
             * body[20:24] (rd vms-97c9). The remaster records carry the
             * holder's cluster-visible process id at the same cell, so the
             * two writers cannot disagree about the form -- which is the
             * point of minting once, in the executive. */
            out->holder_epid = (lock->proc != NULL)
                ? vms_epid_compose(vms_local_csid & 0xffffu,
                                   lock->proc->epid_local)
                : 0u;
            out->parent_lkid = lock->parent_id;
            out->parent_master_lkid = lock->parent_id != 0u ? parent_handle : 0u;
            /* rd vms-0db: the queue the LKB is on, its flags, and the
             * granted mode a WAITING lock does not have (body[31] = 0). */
            out->queue_state = dlm_proxy_queue_state(lock);
            out->rec_flags = dlm_proxy_rec_flags(lock);
            out->granted_mode = out->queue_state == 1u
                                    ? 0u : (uint8_t)lock->granted_mode;
            out->requested_mode = (uint8_t)lock->requested_mode;
            /* THE BLOCK RIDES ONLY WITH ITS SEQUENCE; every real record
             * that carries a block carries a non-zero sequence (op-0x12
             * 2,702 of 2,702; op-0x08 336 of 336). It is the pair the
             * MASTER LAST TOLD THIS LOCK (lock->valblk / valblk_seq, rd
             * vms-8159) -- executive state, never a template. By the
             * holder's last event for the lock
             * (tools/cluster/dlm_rebuild08_census.py section 9):
             *
             *  - an op-0x1a on a REMASTER, which vms_lock_dlm_handover_valblk
             *    writes onto the LKB: the record relays it in 251 of 259 real
             *    op-0x12s and 3 of 3 op-0x08s, zeros included;
             *  - otherwise the master's last GRANT (its body[36:56]) -- all a
             *    survivor has on a FAILOVER, where the master is gone: the
             *    record equals it in 500 of 508 (the 8 others all
             *    heldout-E5/E5b). RA1b: VAX3's and VAX2's RMT1 records carry
             *    RMLVB-0123456789 at 1, the master's LVB in SDA;
             *  - after this node's OWN write, none (convert_proxy_request):
             *    real records carry the bytes written (145 of 153 op-0x08)
             *    at a sequence no frame delivers -- rd vms-85c1. */
            if (lock->valblk_seq != 0u) {
                memcpy(out->valblk, lock->valblk, LCK_VALBLK_SIZE);
                out->valblk_seq = lock->valblk_seq;
                out->valblk_present = 1u;
            }
            if (res->hash_known) {
                out->dir_hash = res->dir_hash;
                out->hash_known = 1u;
            }
            ok = 1;
        }
        exec_unlock(&res->lock);
    }
    lock_put(lock);
    return ok;
}

int vms_lock_dlm_handover_next(const struct vms_dlm_adopt_tree *t,
                               uint32_t new_master_csid,
                               struct vms_dlm_handover_rec *out)
{
    uint64_t after = 0u, key = 0u;
    uint32_t lkid, parent_id = 0u;

    if (t == NULL || out == NULL || !dlm_adopt_tree_ok(t) ||
        new_master_csid == 0u || new_master_csid == t->old_master_csid)
        return 0;
    while (dlm_handover_scan(t, after, &key, &parent_id)) {
        uint32_t handle = 0u;

        after = key;
        lkid = (uint32_t)key;
        /* PARENT BEFORE CHILD: a sub-record carries its parent's NEW-master
         * handle, which exists only once that parent's 82/01 came back. */
        if (parent_id != 0u &&
            !dlm_handover_parent_handle(parent_id, new_master_csid, &handle))
            continue;
        if (dlm_handover_fill(lkid, t, handle, out))
            return 1;
    }
    memset(out, 0, sizeof(*out));
    return 0;
}

uint32_t vms_lock_dlm_handover_rehome(uint32_t holder_lkid,
                                      uint32_t old_master_csid,
                                      uint32_t new_master_csid,
                                      uint32_t new_master_lkid)
{
    struct vms_lock_entry *lock;
    struct vms_lock_resource *res;
    uint32_t parent_handle = 0u, st = SS__IVLOCKID;
    int have_parent = 0;

    if (holder_lkid == VMS_DLM_LKID_UNSET || old_master_csid == 0u ||
        new_master_csid == 0u || old_master_csid == new_master_csid ||
        new_master_lkid == VMS_DLM_LKID_UNSET)
        return SS__BADPARAM;
    lock = dlm_proxy_find(holder_lkid);
    if (lock == NULL)
        return SS__IVLOCKID;
    /* The parent's NEW handle, read before this lock's resource lock is
     * taken (no two resource locks at once). */
    if (lock->parent_id != 0u)
        have_parent = dlm_handover_parent_handle(lock->parent_id,
                                                 new_master_csid,
                                                 &parent_handle);
    res = lock->resource;
    if (res != NULL) {
        exec_lock(&res->lock);
        if (lock->proxy && lock->master_csid == old_master_csid) {
            lock->master_csid = new_master_csid;
            lock->master_lkid = new_master_lkid;
            /* The pair this lock's own later requests name its parent by
             * (rd vms-b67a) must name the parent's NEW handle too. */
            if (have_parent)
                lock->parent_master_lkid = parent_handle;
            /* ...and the resource's own master: the old one, or NONE -- a
             * departure sweep (vms_lock_dlm_member_departed) cleared it, and
             * the failover rebuild (rd vms-874f) is what names the new one. */
            if (res->master_csid == old_master_csid || res->master_csid == 0u)
                res->master_csid = new_master_csid;
            st = SS__NORMAL;
        }
        exec_unlock(&res->lock);
    }
    lock_put(lock);
    if (st == SS__NORMAL) {
        exec_lock(&vms_dlm_adopt_lock_g);
        vms_dlm_handover_rehomed_n++;
        exec_unlock(&vms_dlm_adopt_lock_g);
    }
    return st;
}

uint32_t vms_lock_dlm_handover_valblk(const struct vms_dlm_adopt_valblk *v)
{
    struct vms_lock_entry *lock;
    struct vms_lock_resource *res;
    uint32_t st = SS__IVLOCKID;
    int wrote = 0;

    if (v == NULL || v->from_csid == 0u ||
        v->holder_lkid == VMS_DLM_LKID_UNSET ||
        v->master_lkid == VMS_DLM_LKID_UNSET)
        return SS__BADPARAM;
    lock = dlm_proxy_find(v->holder_lkid);
    if (lock == NULL)
        return SS__IVLOCKID;
    res = lock->resource;
    if (res != NULL) {
        exec_lock(&res->lock);
        /* The sender must be this lock's master, naming the handle its own
         * grant gave it: only the system that holds the resource's block
         * may tell this node what it is. */
        if (lock->proxy && lock->master_csid == v->from_csid &&
            lock->master_lkid == v->master_lkid) {
            if (v->valblk_present) {
                memcpy(res->valblk, v->valblk, LCK_VALBLK_SIZE);
                res->valblk_seq = v->valblk_seq;
                wrote = 1;
            }
            /* ...and onto THIS LOCK, the pair its op-0x12 relays (rd
             * vms-8159): the op-0x1a supersedes the lock's last grant, and
             * one that carries no block leaves the record the absent form
             * (20 of 20 real records after a zero op-0x1a are zeros). */
            if (v->valblk_present) {
                memcpy(lock->valblk, v->valblk, LCK_VALBLK_SIZE);
                lock->valblk_seq = v->valblk_seq;
            } else {
                lock->valblk_seq = 0u;
            }
            st = SS__NORMAL;
        }
        exec_unlock(&res->lock);
    }
    lock_put(lock);
    if (wrote) {
        exec_lock(&vms_dlm_adopt_lock_g);
        vms_dlm_handover_valblks_n++;
        exec_unlock(&vms_dlm_adopt_lock_g);
    }
    return st;
}

uint32_t vms_lock_dlm_handover_rehomed(void)
{
    uint32_t n;

    exec_lock(&vms_dlm_adopt_lock_g);
    n = vms_dlm_handover_rehomed_n;
    exec_unlock(&vms_dlm_adopt_lock_g);
    return n;
}

uint32_t vms_lock_dlm_handover_valblks(void)
{
    uint32_t n;

    exec_lock(&vms_dlm_adopt_lock_g);
    n = vms_dlm_handover_valblks_n;
    exec_unlock(&vms_dlm_adopt_lock_g);
    return n;
}

/* ================================================================
 * THE FAILOVER REBUILD (rd vms-874f) -- the contract is vms_dlm_adopt.h
 * ================================================================
 *
 * A tree's master LEFT the cluster. vms_lock_dlm_member_departed kept every
 * GRANTED proxy of ours that named it (dlm_proxies_master_departed: "preserved
 * for the rebuild") and cleared the resource's master. These are the engine's
 * three reads and one write for what follows: which trees of ours are
 * orphaned, which master our proxies on a root name, and -- on the side that
 * becomes the tree's new master -- installing a surviving holder's lock from
 * its op-0x08 record. Describing our own locks and re-homing them is the
 * hand-over's _next/_rehome above, unchanged: an op-0x08 record carries the
 * op-0x12 record's cells.
 */

/* A ROOT resource carrying a GRANTED proxy of ours that names `csid` as its
 * master with that master's handle on it. Caller holds res->lock. */
static int dlm_rebuild_res_orphaned(const struct vms_lock_resource *res,
                                    uint32_t csid)
{
    const struct vms_lock_entry *l;

    if (res->parent != NULL)
        return 0;
    exec_list_for_each_entry(l, &res->proxies, res_proxy) {
        if (l->master_csid != csid)
            continue;
        /* ...or a waiter that survived the departure (rd vms-1b68). */
        if (dlm_proxy_describable_locked(l))
            return 1;
    }
    return 0;
}

static int dlm_rebuild_skipped(const struct vms_lock_resource *res,
                               const struct vms_dlm_adopt_tree *skip,
                               uint32_t n_skip)
{
    uint32_t i;

    for (i = 0u; skip != NULL && i < n_skip; i++) {
        if (res->res_group == skip[i].res_group &&
            res->res_mode == skip[i].res_mode &&
            res_name_is(res, skip[i].resnam, adopt_tree_name_len(&skip[i])))
            return 1;
    }
    return 0;
}

int vms_lock_dlm_rebuild_tree_next(uint32_t departed_csid,
                                   const struct vms_dlm_adopt_tree *skip,
                                   uint32_t n_skip,
                                   struct vms_dlm_adopt_tree *out)
{
    struct vms_lock_resource *res;
    int bkt, found = 0;

    if (out == NULL || departed_csid == 0u)
        return 0;
    memset(out, 0, sizeof(*out));
    exec_lock(&vms_res_hash_lock);
    exec_hash_for_each(vms_res_hash, bkt, res, hash_node) {
        if (res->parent != NULL || dlm_rebuild_skipped(res, skip, n_skip))
            continue;
        exec_lock(&res->lock);
        if (dlm_rebuild_res_orphaned(res, departed_csid) &&
            res->name_len >= 1u && res->name_len <= sizeof(out->resnam)) {
            memcpy(out->resnam, res->name, res->name_len);
            out->resnam_len = (uint8_t)res->name_len;
            out->res_group = res->res_group;
            out->res_mode = res->res_mode;
            out->ident_valid = 1u;
            out->old_master_csid = departed_csid;
            found = 1;
        }
        exec_unlock(&res->lock);
        if (found)
            break;
    }
    exec_unlock(&vms_res_hash_lock);
    return found;
}

int vms_lock_dlm_name_proxy_master(const char *resnam, uint32_t resnam_len,
                                   uint16_t group, uint8_t mode,
                                   uint32_t *out_csid)
{
    struct res_key k;
    struct vms_lock_resource *res;
    int found = 0;

    if (resnam == NULL || out_csid == NULL)
        return 0;
    k = res_key_counted(resnam, resnam_len, group, mode);
    if (!res_name_len_ok(k.name_len))
        return 0;
    exec_lock(&vms_res_hash_lock);
    res = resource_find_key(&k);
    if (res != NULL) {
        const struct vms_lock_entry *l;

        exec_lock(&res->lock);
        exec_list_for_each_entry(l, &res->proxies, res_proxy) {
            if (l->master_csid != 0u &&
                (!l->waiting || dlm_proxy_survives_locked(l))) {
                *out_csid = l->master_csid;
                found = 1;
                break;
            }
        }
        exec_unlock(&res->lock);
    }
    exec_unlock(&vms_res_hash_lock);
    return found;
}

/* A rebuild record this executive can install. Unlike a remaster record an
 * all-NL lock IS one (330 of 338 real op-0x08 SUB records are NL/NL): it is a
 * real lock a real holder holds. */
static int dlm_rebuild_rec_ok(const struct vms_dlm_adopt_lock_rec *r)
{
    if (r == NULL || !r->ident_valid)
        return 0;
    if (!res_name_len_ok(adopt_rec_name_len(r)))
        return 0;
    if (r->holder_csid == 0u || r->holder_lkid == VMS_DLM_LKID_UNSET)
        return 0;
    if (r->granted_mode > LCK_K_EXMODE || r->requested_mode > LCK_K_EXMODE)
        return 0;
    if (r->queue_state > 2u)
        return 0;
    return 1;
}

uint32_t vms_lock_dlm_rebuild_lock(const struct vms_dlm_adopt_lock_rec *r,
                                   struct vms_dlm_adopt_lock_result *out)
{
    struct vms_lock_resource *res;
    struct vms_lock_entry *lock, *dup, *plock = NULL;
    struct vms_proc *proc;
    struct res_key k;
    uint32_t parent_lkid = 0u;
    int ok;

    if (out == NULL)
        return SS__BADPARAM;
    memset(out, 0, sizeof(*out));
    if (!dlm_rebuild_rec_ok(r))
        return SS__BADPARAM;
    if (vms_local_csid == 0u)
        return SS__UNSUPPORTED;
    proc = dlm_delivery_proc_get();
    if (proc == NULL)
        return SS__UNSUPPORTED;

    k.name = r->resnam;
    k.name_len = adopt_rec_name_len(r);
    k.group = r->res_group;
    k.mode = r->res_mode;
    if (r->parent_master_lkid == VMS_DLM_LKID_UNSET) {
        /* A ROOT: the resource must already exist here and be MASTERED here
         * -- a rebuild record never creates a tree this node does not hold. */
        k.parent = NULL;
        exec_lock(&vms_res_hash_lock);
        res = resource_find_key(&k);
        ok = 0;
        if (res != NULL) {
            exec_lock(&res->lock);
            ok = res->master_csid != 0u && dlm_master_is_us(res);
            exec_unlock(&res->lock);
        }
        exec_unlock(&vms_res_hash_lock);
        if (!ok)
            return SS__IVLOCKID;
    } else {
        /* A SUB: its parent must be a MASTER-SIDE lock this engine holds FOR
         * THE SAME HOLDER (its own handle, answered moments ago), on a
         * resource this node masters. Looked up, never trusted. */
        plock = lock_find_by_id(r->parent_master_lkid);
        if (plock == NULL)
            return SS__IVLOCKID;
        ok = !plock->proxy && plock->req_csid == r->holder_csid &&
             plock->resource != NULL;
        if (ok) {
            exec_lock(&plock->resource->lock);
            ok = plock->resource->master_csid != 0u &&
                 dlm_master_is_us(plock->resource);
            exec_unlock(&plock->resource->lock);
        }
        if (!ok) {
            lock_put(plock);
            return SS__IVLOCKID;
        }
        parent_lkid = plock->lkid;
        k.parent = plock->resource;
    }
    res = resource_find_or_create_key(&k);     /* may sleep; +1 reference */
    if (plock != NULL)
        lock_put(plock);
    if (res == NULL)
        return SS__INSFMEM;

    lock = dlm_adopt_alloc_lkb(r, 0u, parent_lkid, proc);  /* may sleep */
    if (lock == NULL) {
        resource_release(res);
        return SS__INSFMEM;
    }

    exec_lock(&res->lock);
    dup = dlm_adopt_dup_locked(res, r);
    /* NEVER A SECOND INCOMPATIBLE GRANT. The holder held this lock under the
     * departed master, so it was compatible THERE; this node may have granted
     * since (it mastered the tree first). A lock that no longer fits is NOT
     * installed and NOT answered -- the double grant of rd vms-5cd is worse
     * than the holder's wait. */
    ok = dup != NULL || r->queue_state != 0u ||   /* queued: not a grant */
         (granted_queue_compatible(res, r->granted_mode, NULL) &&
          held_proxies_compatible(res, r->granted_mode, NULL));
    exec_unlock(&res->lock);
    if (dup != NULL) {
        dlm_adopt_fill_result(dup, res, 1u, out);
        lock_entry_free(lock);
        resource_release(res);
        return SS__NORMAL;
    }
    if (!ok) {
        lock_entry_free(lock);
        resource_release(res);
        return SS__UNSUPPORTED;
    }
    dlm_adopt_link_lkb(res, lock, r, 1);
    dlm_adopt_fill_result(lock, res, 0u, out);
    exec_lock(&vms_dlm_adopt_lock_g);
    vms_dlm_rebuild_installed_n++;
    exec_unlock(&vms_dlm_adopt_lock_g);
    return SS__NORMAL;
}

uint32_t vms_lock_dlm_rebuild_installed(void)
{
    uint32_t n;

    exec_lock(&vms_dlm_adopt_lock_g);
    n = vms_dlm_rebuild_installed_n;
    exec_unlock(&vms_dlm_adopt_lock_g);
    return n;
}

uint32_t vms_lock_dlm_adopt_promotions(void)
{
    uint32_t n;

    exec_lock(&vms_dlm_adopt_lock_g);
    n = vms_dlm_adopt_promotions_n;
    exec_unlock(&vms_dlm_adopt_lock_g);
    return n;
}

/* Count what the sweep really did. A promotion that happened is a number this
 * executive reports, like every other adoption fact here. */
static void dlm_adopt_count_promotions(uint32_t n)
{
    if (n == 0u)
        return;
    exec_lock(&vms_dlm_adopt_lock_g);
    vms_dlm_adopt_promotions_n += n;
    exec_unlock(&vms_dlm_adopt_lock_g);
}

/*
 * rd vms-b4d: A TREE MASTERED BY HAND-OVER HAS A DIRECTORY ENTRY NAMING THIS
 * NODE, so its removal is owed when the last lock goes -- exactly as for a
 * tree mastered on an 0xf9 (vms_lock_dlm_assume_mastery, rd vms-e09).
 *
 * Grounded both ways. (1) The directory names the new master once the remaster
 * is done: lab1b68 wire-1610, WKLD moved VAX1 -> OVMXE (op 0x0e..0x14, frames
 * 4852-4886, VAX1's 0x0f and 0x11 going to VAX2, the directory), and VAX2 then
 * answered VAX1's lookup 0xf8 naming OVMXE (6667/6668). (2) A real master that
 * got its tree by remaster sends that directory the named op-0x04 when its last
 * lock goes: tests/lab/captures/vms-cab-op0f-20261010/heldout{1,2}, VAX2 took
 * CACHE$cm trees from VAX1 (the directory there) by 0x0e..0x14 and later sent
 * VAX1 the removal, with the 0x0e's hash and no 0xf9 in between -- 6 of the 6
 * adopted trees whose mastery ended inside a capture without moving on. Without
 * this OVMXE freed WKLD and said nothing; VAX2 kept naming it, and the
 * resource got two masters.
 *
 * Only a directory that is ANOTHER member and that the vector names now is
 * recorded; a vector that cannot answer records nothing (rd vms-c55: a removal
 * is sent only where an entry is held). Caller holds no engine lock.
 */
static void dlm_adopt_note_directory(struct vms_lock_resource *root)
{
    struct vms_dlm_requester_ops ops = dlm_req_ops_get();
    uint32_t dir = 0u;

    if (root == NULL || ops.dir_resolve == NULL)
        return;
    exec_lock(&root->lock);
    if (root->master_csid != 0u && root->master_csid == vms_local_csid &&
        root->parent == NULL && root->name_len != 0u &&
        dir_hash_for_routing(root) == SS__NORMAL && root->hash_known &&
        ops.dir_resolve(ops.ctx, root->dir_hash, &dir) == SS__NORMAL &&
        dir != 0u && dir != vms_local_csid)
        root->dir_told_csid = dir;
    exec_unlock(&root->lock);
}

uint32_t vms_lock_dlm_adopt_end(const struct vms_dlm_adopt_tree *t,
                                uint32_t *n_locks)
{
    struct dlm_adoption *a;
    struct vms_lock_resource *root;
    uint32_t gen, n;

    if (n_locks != NULL)
        *n_locks = 0u;
    if (!dlm_adopt_tree_ok(t))
        return dlm_adopt_refuse(SS__BADPARAM);

    exec_lock(&vms_dlm_adopt_lock_g);
    a = dlm_adopt_find_locked(t);
    if (a == NULL || a->aborting) {
        exec_unlock(&vms_dlm_adopt_lock_g);
        return dlm_adopt_refuse(SS__IVLOCKID);
    }
    gen = a->gen;
    n = a->n_locks;
    root = a->root;
    exec_list_del(&a->link);
    vms_dlm_adoptions_completed_n++;
    /*
     * AND NOBODY IS TOLD FROM HERE. Completing an adoption emits nothing: the
     * op-0x14 that announces it belongs to the wire arm (vms_dlm_rm_fsm.h),
     * which calls vms_lock_dlm_adopt_reported() once its sends really went
     * out. Until it does, this completion is one of the `unreported` --
     * `completed` minus `reports` -- so an executive with no arm bound, or an
     * arm that could not send, reports the gap instead of implying a frame.
     */
    exec_unlock(&vms_dlm_adopt_lock_g);

    dlm_adopt_clear_gen(gen);
    dlm_adopt_note_directory(root);
    /*
     * ...AND THIS NODE'S OWN LOCKS IN THE TREE STOP BEING PROXIES (rd vms-3ac).
     * After the 0x13, not at adopt_open: an adoption that ABORTS gives the tree
     * back to the old master (vms_lock_dlm_adopt_abort), and our locks on it are
     * then genuinely still that master's to answer for. `root` still carries the
     * adoption's reference, so the tree is walkable here.
     */
    dlm_adopt_count_promotions(dlm_adopt_promote_own_locks(root));
    resource_release(root);
    exec_free(a);
    if (n_locks != NULL)
        *n_locks = n;
    return SS__NORMAL;
}

/*
 * THE FIRST LOCK AN ADOPTION INSTALLED, named by what a release needs. A
 * snapshot, for the reason dlm_find_lock_of_csid states: the release itself
 * must run with no lock of ours held.
 */
static int dlm_adopt_find_lock_of_gen(uint32_t gen, uint32_t *master_lkid,
                                      uint32_t *req_lkid, uint32_t *csid)
{
    struct vms_lock_resource *res;
    int bkt, found = 0;

    exec_lock(&vms_res_hash_lock);
    exec_hash_for_each(vms_res_hash, bkt, res, hash_node) {
        struct vms_lock_entry *l;

        exec_lock(&res->lock);
        exec_list_for_each_entry(l, &res->granted, res_granted) {
            if (l->proxy || l->adopt_gen != gen)
                continue;
            *master_lkid = l->lkid;
            *req_lkid = l->req_lkid;
            *csid = l->req_csid;
            found = 1;
            break;
        }
        /* ...and a converting or waiting one (rd vms-0db). */
        if (!found) {
            exec_list_for_each_entry(l, &res->waiting, res_waiting) {
                if (l->proxy || l->adopt_gen != gen)
                    continue;
                *master_lkid = l->lkid;
                *req_lkid = l->req_lkid;
                *csid = l->req_csid;
                found = 1;
                break;
            }
        }
        exec_unlock(&res->lock);
        if (found)
            break;
    }
    exec_unlock(&vms_res_hash_lock);
    return found;
}

/* Release everything this adoption installed, through the ONE real release
 * path -- exactly as vms_lock_dlm_release_csid_locks does, so the
 * authorization (the LKB's own req_csid tag), the LVB rules and
 * try_grant_waiters are the shipping ones and not a second copy. */
static uint32_t dlm_adopt_release_gen(uint32_t gen)
{
    uint32_t n = 0u;

    for (;;) {
        struct vms_dlm_master_request req;
        struct vms_dlm_master_result out;
        uint32_t master_lkid = 0u, req_lkid = 0u, csid = 0u;

        if (!dlm_adopt_find_lock_of_gen(gen, &master_lkid, &req_lkid, &csid))
            break;
        memset(&req, 0, sizeof(req));
        req.op = VMS_DLM_MREQ_DEQ;
        req.req_csid = csid;
        req.req_lkid = req_lkid;
        req.master_lkid = master_lkid;
        if (vms_lock_dlm_master_serve(&req, &out) != SS__NORMAL ||
            out.outcome != (uint8_t)VMS_DLM_MASTER_RELEASED)
            break;   /* stop rather than spin; nothing further is claimed */
        n++;
    }
    return n;
}

uint32_t vms_lock_dlm_adopt_abort(const struct vms_dlm_adopt_tree *t,
                                  uint32_t *n_undone)
{
    struct dlm_adoption *a;
    struct vms_lock_resource *root;
    uint32_t gen, prev, n;

    if (n_undone != NULL)
        *n_undone = 0u;
    if (!dlm_adopt_tree_ok(t))
        return dlm_adopt_refuse(SS__BADPARAM);

    exec_lock(&vms_dlm_adopt_lock_g);
    a = dlm_adopt_find_locked(t);
    if (a == NULL || a->aborting) {
        exec_unlock(&vms_dlm_adopt_lock_g);
        return dlm_adopt_refuse(SS__IVLOCKID);
    }
    /* Marked, then the lock is dropped: the release below re-enters the whole
     * engine and may not run under the adoption lock. `aborting` is what keeps
     * a concurrent record out while it does. */
    a->aborting = 1u;
    gen = a->gen;
    prev = a->prev_master_csid;
    root = a->root;
    exec_unlock(&vms_dlm_adopt_lock_g);

    n = dlm_adopt_release_gen(gen);

    /*
     * GIVE THE MASTERY BACK -- but only if the undo really left nothing.
     * Asserting ourselves master of a tree whose locks we have just released
     * is the fabrication this path exists to avoid; asserting we DON'T master
     * a tree whose root we still hold a lock in would be the mirror of it. So
     * the restore is conditional on the root's own queues being empty, read at
     * the moment of the restore.
     */
    exec_lock(&root->lock);
    if (exec_list_empty(&root->granted) && exec_list_empty(&root->waiting)) {
        root->master_csid = prev;
        root->dir_valid = 0;
    }
    exec_unlock(&root->lock);

    exec_lock(&vms_dlm_adopt_lock_g);
    exec_list_del(&a->link);
    exec_unlock(&vms_dlm_adopt_lock_g);

    resource_release(root);
    exec_free(a);
    if (n_undone != NULL)
        *n_undone = n;
    return SS__NORMAL;
}

int vms_lock_dlm_adopt_is_open(const struct vms_dlm_adopt_tree *t)
{
    int open;

    if (!dlm_adopt_tree_ok(t))
        return 0;
    exec_lock(&vms_dlm_adopt_lock_g);
    open = dlm_adopt_find_locked(t) != NULL;
    exec_unlock(&vms_dlm_adopt_lock_g);
    return open;
}

/*
 * THE TREE ONE OF THIS ENGINE'S OWN ADOPTED HANDLES BELONGS TO (rd vms-ed5).
 * The contract, and why the wire arm must ask rather than remember, is
 * vms_dlm_adopt.h.
 *
 * The identity is copied off the ADOPTION'S OWN ROOT RSB -- name, UIC group and
 * access mode, which are set when a resource block is created and never change
 * (src/kernel/vms_internal.h), the same fields dlm_adopt_find_locked matches
 * on -- plus the old master this adoption was opened for.
 */
int vms_lock_dlm_adopt_tree_of_lkid(uint32_t master_lkid,
                                    struct vms_dlm_adopt_tree *out)
{
    struct vms_lock_entry *lock;
    struct dlm_adoption *a;
    uint32_t gen;
    int found = 0;

    if (out == NULL)
        return 0;
    memset(out, 0, sizeof(*out));
    if (master_lkid == VMS_DLM_LKID_UNSET)
        return 0;

    lock = lock_find_by_id(master_lkid);
    if (lock == NULL)
        return 0;
    /* A PROXY is a lock this node holds SOMEWHERE ELSE, so it never names a
     * tree this node is adopting; adopt_gen 0 is every other lock. */
    if (lock->proxy || lock->adopt_gen == 0u) {
        lock_put(lock);
        return 0;
    }
    gen = lock->adopt_gen;
    lock_put(lock);

    exec_lock(&vms_dlm_adopt_lock_g);
    a = dlm_adopt_find_gen_locked(gen);
    if (a != NULL && !a->aborting && a->root != NULL) {
        /* COUNTED, like every other copy of a resource name (rd vms-326). */
        memset(out->resnam, 0, sizeof(out->resnam));
        memcpy(out->resnam, a->root->name, a->root->name_len);
        out->resnam_len = a->root->name_len;
        out->res_group = a->root->res_group;
        out->res_mode = a->root->res_mode;
        out->old_master_csid = a->old_master_csid;
        out->ident_valid = 1u;
        found = 1;
    }
    exec_unlock(&vms_dlm_adopt_lock_g);
    if (!found)
        memset(out, 0, sizeof(*out));
    return found;
}

int vms_lock_dlm_adopt_installed(const struct vms_dlm_adopt_tree *t)
{
    struct dlm_adoption *a;
    int n = -1;

    if (!dlm_adopt_tree_ok(t))
        return -1;
    exec_lock(&vms_dlm_adopt_lock_g);
    a = dlm_adopt_find_locked(t);
    if (a != NULL)
        n = (int)a->n_locks;
    exec_unlock(&vms_dlm_adopt_lock_g);
    return n;
}

static uint32_t dlm_adopt_counter_read(const uint32_t *p)
{
    uint32_t v;

    exec_lock(&vms_dlm_adopt_lock_g);
    v = *p;
    exec_unlock(&vms_dlm_adopt_lock_g);
    return v;
}

uint32_t vms_lock_dlm_adoptions_opened(void)
{
    return dlm_adopt_counter_read(&vms_dlm_adoptions_opened_n);
}

uint32_t vms_lock_dlm_adoptions_completed(void)
{
    return dlm_adopt_counter_read(&vms_dlm_adoptions_completed_n);
}

uint32_t vms_lock_dlm_adoptions_refused(void)
{
    return dlm_adopt_counter_read(&vms_dlm_adoptions_refused_n);
}

void vms_lock_dlm_adopt_reported(void)
{
    exec_lock(&vms_dlm_adopt_lock_g);
    /* Never past `completed`: a report of an adoption that did not complete
     * would make `unreported` wrap, and a counter that lies about a gap is
     * worse than the gap. */
    if (vms_dlm_adopt_reports_n < vms_dlm_adoptions_completed_n)
        vms_dlm_adopt_reports_n++;
    exec_unlock(&vms_dlm_adopt_lock_g);
}

uint32_t vms_lock_dlm_adopt_reports(void)
{
    return dlm_adopt_counter_read(&vms_dlm_adopt_reports_n);
}

uint32_t vms_lock_dlm_adopt_unreported(void)
{
    uint32_t completed, reported;

    exec_lock(&vms_dlm_adopt_lock_g);
    completed = vms_dlm_adoptions_completed_n;
    reported = vms_dlm_adopt_reports_n;
    exec_unlock(&vms_dlm_adopt_lock_g);
    return completed - reported;
}

/* ================================================================
 * ioctl handlers
 * ================================================================ */

/*
 * vms_ioctl_enq - Enqueue lock request ($ENQ equivalent)
 *
 * Requests a lock on a named resource. If compatible with all
 * granted locks, the lock is granted immediately. Otherwise,
 * if LCK_M_NOQUEUE is set, fails with SS$_NOTQUEUED. Otherwise,
 * the request is queued (caller blocks in kernel until granted).
 */
/*
 * vms_enq_core - the $ENQ logic, operating on an in-memory args struct (no
 * copyin/copyout). Reached two ways: (a) the vms_ioctl_enq wrapper marshals a
 * userspace $ENQ; (b) an in-kernel executive facility running in the caller's
 * ioctl context enqueues DIRECTLY (no /dev/vms round-trip) -- the Files-11 ACP's
 * per-volume synchronization lock (vms-233, vms_lock_acp_vol_ex below). The body
 * is unchanged from the original ioctl handler; only the copy in/out moved to
 * the callers, so every `goto out` writes the result back through *io.
 */
/*
 * Cross-node ($ENQ-over-SCS) enqueue outputs (DLM epic vms-7fa rung 3, vms-904c).
 * When the caller passes a non-NULL pointer, vms_enq_core_ex is in CROSS-NODE mode:
 *   - LOCAL wait-for-graph deadlock detection is SKIPPED. Two locks held for two
 *     different cluster identities are two different owners even though they share
 *     the local delivery proc, so the single-node detector (which keys on `proc`)
 *     would false-positive; cross-node/distributed deadlock detection is a later
 *     rung (vms-ec75) and is honestly out of scope here, not faked.
 *   - a QUEUED (blocked) request reports queued=1 and, if a cross-node holder
 *     blocks it, the identity that must receive a blocking AST (blocking_csid) and
 *     that holder's master lock handle (blocking_master_lkid).
 */
struct dlm_xnode_enq_out {
    uint32_t req_lkid;              /* IN: the remote requester's own lock handle,
                                    * stored on the master lock so a deferred
                                    * GRANT can name the original request (H5). */
    int      queued;
    uint32_t blocking_csid;
    uint32_t blocking_master_lkid;
    uint32_t blocking_req_lkid;    /* OUT: the blocking holder's REQUESTER-side lock
                                    * handle -- the value a BLKAST names so the
                                    * holder node finds its ORIGIN record (H6). */
    uint32_t not_master;           /* OUT: 1 when this node does NOT master the
                                    * tree the inbound request named, so nothing
                                    * was granted, queued or minted (vms-b96). */
    uint32_t redirect_csid;        /* OUT: with not_master, the MASTER this node
                                    * genuinely holds for the tree, read off the
                                    * RSB at the moment of the answer -- 0 when
                                    * it holds none and the answer is the honest
                                    * decline (rd vms-b96). */
    /*
     * IN: THE RESOURCE IDENTITY THE REQUESTER'S FRAME CARRIED (rd vms-b5b0) --
     * body[44:46] UIC group and body[46] access mode, read by the wire arm
     * through the codec and refused there when unparseable. They name WHICH
     * resource of that name is meant; they are deliberately NOT the access
     * mode the master-side LKB is stamped with (that is PSL_C_KERNEL, for the
     * lifetime reason at the stamp itself).
     */
    uint16_t res_group;
    uint8_t  res_mode;
};

/*
 * ==========================================================================
 * THE DIRECTORY REDIRECT (rd vms-b96)
 *
 * A cross-node request can arrive at a node that does not master the tree: the
 * SENDER's copy of the Lock Directory Weight Vector named us, or its resource
 * block still names us from before a remaster. The published answer is neither
 * to serve it nor to forward it -- it is to ANSWER WITH THE MASTER'S CSID and
 * let the requester re-address (Davis p. 6-31 outcome 2; the book-grounding
 * table's row D5, "answered by a grant only when the directory node is master
 * ... otherwise by the master's CSID (redirect)"). The requester half of that
 * exchange is already built and already bounded: dlm_req_fsm_redirect() ->
 * h_redirect(), capped at DLM_REQ_MAX_REDIRECTS (vms_dlm_scs_fsm.h).
 *
 * WHY A REPLY AND NOT A FORWARD -- which is also the whole termination
 * argument. A forward would build a chain of nodes (A->B->C->...) whose length
 * no node on it can see, and a cycle between two disagreeing vectors would be a
 * live retry storm on the wire: the exact failure this tree has already been
 * burned by. A REPLY cannot chain. Exactly one node answers, the requester
 * counts its OWN redirects, and that count is its own state. The bound is
 * therefore structural, and the three refusals below close the only ways a
 * single hop could still turn round on itself.
 *
 * WHAT MAY BE NAMED, AND IT IS EXACTLY ONE THING (INV-6). Only a master CSID
 * THIS EXECUTIVE HOLDS: res->master_csid, written from a GRANT a master really
 * sent (vms_lock_dlm_xnode_grant_recv) or from a directory reply the cluster
 * really returned (vms_lock_dlm_record_master). The DIRECTORY node our own
 * weight vector resolved is NOT a master and is never named as one -- "the
 * directory for this name is D" is not an answer this reply carries, and
 * asserting D as the master would be precisely the fabrication that made a real
 * VAX install OVMX as the master of resources it did not master (memory
 * cluster-promotion-gap). With no master held, the honest answer stays the
 * decline, which the requester's FSM already turns into a bounded re-resolve
 * through its own CURRENT vector (dq_reresolve: "a DECLINE is an ANSWER").
 * ==========================================================================
 */

/*
 * The CSID a redirect may name, or 0 when there is none to name honestly.
 * Caller holds res->lock: the value is READ HERE, at the moment of the answer,
 * rather than carried down from the routing decision that got us here.
 */
static uint32_t dlm_redirect_target(const struct vms_lock_resource *res,
                                    uint32_t requester_csid)
{
    uint32_t master = res->master_csid;

    if (master == 0)
        return 0;                  /* we hold no master: nothing to name */
    if (master == vms_local_csid)
        return 0;                  /* it is us -- not this arm's case at all */
    if (master == requester_csid)
        return 0;                  /* the answer would send the request straight
                                    * back to the node that sent it. "You master
                                    * it" is a DIFFERENT answer (p. 6-31 outcome
                                    * 3) that this reply has no grounded way to
                                    * give, so decline instead of loop. */
    return master;
}

/*
 * Answer an INBOUND cross-node request for a tree this node does not master.
 *
 * Fills a->status, and xn->redirect_csid when there is a master to name. It
 * never grants and never mints a lock: two masters for one tree is how a real
 * cluster breaks (design §3.6 D-DLM-4). Caller holds a reference on `res` and
 * releases it.
 *
 * `xn` IS NON-NULL BY CONSTRUCTION: the caller's OUTBOUND arm (`route == REMOTE
 * && !xn`) returned before this one, so reaching here means the request came in
 * from another node. There is no such thing as a local $ENQ that is "not the
 * master" -- a local $ENQ for a remote-mastered tree posts a proxy instead.
 */
static void enq_inbound_not_master(struct vms_lock_resource *res,
                                   struct vms_enq_args *a,
                                   struct dlm_xnode_enq_out *xn)
{
    uint32_t target;

    exec_lock(&res->lock);
    target = dlm_redirect_target(res, a->owner_csid);
    exec_unlock(&res->lock);

    xn->not_master = 1;
    xn->redirect_csid = target;
    a->status = target ? (uint32_t)VMS_DLM_STS_REDIRECT
                       : (uint32_t)SS__UNSUPPORTED;
}

/*
 * ==========================================================================
 * THE IDENTITY THIS REQUEST NAMES (rd vms-b5b0)
 *
 * A resource name alone does not name a resource (see `struct res_key`): the
 * UIC GROUP and the ACCESS MODE qualify it, and the same two values are its
 * identity on the cluster wire. Both are read from real executive state here,
 * because an invented one would route a lock request at the wrong directory
 * node -- the grant storm -- and would master a second copy of somebody
 * else's resource.
 *
 * A LOCAL $ENQ. The group is the enqueuing process's own UIC group, or 0 when
 * the request carries LCK$M_SYSTEM: that flag is what makes a name system-wide
 * rather than group-qualified ($ENQ, system services reference), and 0 is the
 * group a real VAX puts on the wire for such a name (the directory grounding
 * in vms_cluster_codec_dlm.h: "0 for a system-wide name; 1 on JOB_CONTROL's
 * QMAN$/JBC$ names", JOB_CONTROL being a UIC group 1 process). The mode is the
 * caller's current access mode, which is what this engine records on the LKB.
 *
 * AN INBOUND CROSS-NODE REQUEST. Both come off the FRAME (`xn`), parsed by the
 * wire arm through the codec; it refuses a request whose identity it could not
 * parse, so this path never has to invent one. Taking the delivery process's
 * UIC and mode instead would be exactly the conflation rd vms-c27 forbids: the
 * identity belongs to the requesting system, not to STARTUP.
 *
 * AN $ENQ THE EXECUTIVE ITSELF MAKES (rd vms-326), for a resource whose
 * identity is a property of the SERVICE and not of the process asking for it.
 * The RMS file-access lock is the case: a real VAX's is (UIC group 0, access
 * mode 1 = EXECUTIVE) on all 1,130 captured frames, because on a real VAX RMS
 * runs AT executive mode -- and a lock taken at a user-mode caller's mode 3
 * would be a DIFFERENT RESOURCE from the VAX's, so the two would not contend
 * and both nodes could hold EX on one file. `id` is that stated identity.
 *
 * AND IT IS NOT REACHABLE FROM USERSPACE, BY CONSTRUCTION. `id` is an argument
 * of an internal function; no field of the ioctl ABI carries it, and
 * vms_ioctl_enq's path passes NULL. A caller-supplied access mode would let any
 * process claim mode 1 and forge or steal another's RMS file locks -- which the
 * VMS protection model does not permit, and which is why privileged power is an
 * executive service here and not an ABI field (conductor's ruling, 2026-10-22).
 * ==========================================================================
 */
/* The identity an EXECUTIVE-INTERNAL $ENQ states for its own resource. */
struct dlm_enq_ident {
    uint16_t group;
    uint8_t  mode;
};

static void enq_resource_identity(struct vms_proc *proc,
                                  const struct vms_enq_args *a,
                                  const struct dlm_xnode_enq_out *xn,
                                  const struct dlm_enq_ident *id,
                                  uint16_t *out_group, uint8_t *out_mode)
{
    if (xn != NULL) {
        *out_group = xn->res_group;
        *out_mode = xn->res_mode;
        return;
    }
    if (id != NULL) {
        *out_group = id->group;
        *out_mode = id->mode;
        return;
    }
    *out_group = (a->flags & LCK_M_SYSTEM) ? (uint16_t)0
                                           : (uint16_t)(proc->uic >> 16);
    exec_lock(&proc->mode_lock);
    *out_mode = proc->current_mode;
    exec_unlock(&proc->mode_lock);
}

/*
 * `id` is the identity an executive-internal caller STATES for its own
 * resource (rd vms-326), NULL for every other path -- see
 * enq_resource_identity(). vms_enq_core_ex() below is the NULL case, which is
 * what the ioctl and the cross-node arm both reach.
 */
static long vms_deq_core(struct vms_proc *proc, struct vms_deq_args *io);

static long vms_enq_core_ident(struct vms_proc *proc, struct vms_enq_args *io,
                               struct dlm_xnode_enq_out *xn,
                               const struct dlm_enq_ident *id)
{
    struct vms_enq_args args = *io;
    struct vms_lock_entry *lock;
    struct vms_lock_resource *res;
    /* What a PROXY parent tells this sub-lock, read off the parent LKB below
     * (rd vms-b67a). All-zero for a root $ENQ and for an inbound cross-node
     * request, whose parid is the REQUESTER's handle and is stored, not
     * resolved here. */
    struct enq_parent_facts pfacts = { 0u, 0u, 0u, 0u };
    int stalled;

    if (args.lkmode > LCK_K_EXMODE) {
        args.status = SS__BADPARAM;
        goto out;
    }

    /*
     * THE NAME'S LENGTH, SETTLED ONCE (rd vms-326). A VMS resource name is a
     * counted 1..31-byte string that MAY CONTAIN NULs -- RMS's file-access
     * lock is 26 bytes with three of them -- so this path takes the caller's
     * count and only falls back to measuring the NUL-terminated spelling when
     * the caller stated none (`resnam_len` 0, which is what an ASCII caller
     * states; see struct vms_enq_args). Above 31 is the same refusal $ENQ
     * makes on the descriptor, SS$_IVBUFLEN.
     */
    if (args.resnam_len > VMS_RES_NAME_MAX) {
        args.status = SS__IVBUFLEN;
        goto out;
    }
    if (args.resnam_len == 0u)
        args.resnam_len = (uint32_t)strnlen(args.resnam, sizeof(args.resnam));
    if (args.resnam_len == 0u) {
        args.status = SS__BADPARAM;
        goto out;
    }

    /*
     * Find or create the resource -- under the parent lock's resource for a
     * sublock (rd vms-a3d). The parent must be a lock this process holds
     * (SS$_IVLOCKID otherwise). Only a local $ENQ names a parent this way; an
     * inbound cross-node request's parid is the requester's handle and is
     * stored, never resolved here.
     */
    {
        struct vms_lock_resource *pres = NULL;
        struct vms_lock_entry *plock = NULL;
        struct res_key k;

        if (args.parid != 0 && !xn) {
            plock = lock_find_by_id(args.parid);
            if (!plock || plock->proc != proc) {
                if (plock)
                    lock_put(plock);
                args.status = SS__IVLOCKID;
                goto out;
            }
            /*
             * THE SUB-TREE IS A TREE ON THIS NODE TOO, even when the parent is
             * a lock the CLUSTER holds (rd vms-b67a). The resource block goes
             * UNDER the parent's either way, so a later remaster and $GETLKI
             * see the real shape -- and the sub-resource then inherits the
             * tree's master below, which is what keeps it out of the lock
             * directory. It used to be named at the ROOT for a proxy parent,
             * which is how OVMX came to master S0/S1/S2 locally and report
             * grants no master gave.
             */
            pres = plock->resource;
            enq_read_parent_facts(plock, &pfacts);
            if (pfacts.proxy && !enq_parent_can_carry_a_sublock(&pfacts)) {
                /* The tree's master, or the parent's handle at it, is not
                 * known yet: this sub-lock cannot be stated to anybody. */
                lock_put(plock);
                args.status = SS__IVLOCKID;
                goto out;
            }
        }
        k.name = args.resnam;
        k.name_len = args.resnam_len;
        k.parent = pres;
        enq_resource_identity(proc, &args, xn, id, &k.group, &k.mode);
        res = resource_find_or_create_key(&k);
        if (plock)
            lock_put(plock);
    }
    if (!res) {
        args.status = SS__INSFMEM;
        goto out;
    }
    if (pfacts.proxy) {
        /* A TREE HAS ONE MASTER, and only ROOT resources are in the directory
         * (Davis p. 6-29). Giving the sub-resource the master read off its
         * parent LKB is what sends this request to the only node that can
         * grant it -- dlm_route_known_master answers before any directory
         * lookup is attempted. */
        uint32_t pst = enq_sub_adopt_tree_master(res, pfacts.master_csid);

        if (pst != SS__NORMAL) {
            resource_release(res);
            args.status = pst;
            goto out;
        }
    }
    /* rd vms-d63: a sub-resource's own hash, for every frame that will name
     * it -- the request to the tree's master, and the op-0x12/0x08 records
     * a re-home or a rebuild sends for it. */
    if (!xn)
        enq_sub_take_tree_hash(res);

    /*
     * DLM directory lookup + master resolution BEFORE anything is granted.
     * In a cluster of one -- and for every tree this node masters -- the route
     * is LOCAL and the single-node lock manager below runs unchanged.
     *
     * A REMOTE route means the cluster masters this tree (or its directory node
     * does) and the request must GO THERE: a proxy LKB is created, the request
     * is posted, and the caller sleeps on that LKB (FC-P4.4).
     *
     * A REMOTE route for an INBOUND cross-node request (xn set) means the
     * sender addressed a node that does not master the tree. That is not served
     * and it is not forwarded: it is answered with the master this node holds --
     * the directory REDIRECT, rd vms-b96 -- or declined when it holds none. See
     * "THE DIRECTORY REDIRECT" above enq_inbound_not_master().
     */
    {
        enum dlm_route route;
        uint32_t dst_csid, dlm_st;

        exec_lock(&res->lock);
        dlm_st = dlm_resolve_master(res, xn ? 1 : 0, &route, &dst_csid);
        exec_unlock(&res->lock);

        if (dlm_st != SS__NORMAL) {
            resource_release(res);
            args.status = dlm_st;
            goto out;
        }
        if (route == DLM_ROUTE_REMOTE && !xn) {
            int wait_intr = 0;

            enq_proxy_request(proc, &args, res, dst_csid, &pfacts,
                              &wait_intr);
            if (wait_intr) {
                io->lkid = args.lkid;  /* still outstanding at the master */
                return -ERESTARTSYS;   /* a signal, not an answer */
            }
            goto out;      /* enq_proxy_request owns `res` from here */
        }
        if (route == DLM_ROUTE_REMOTE) {
            /* An inbound cross-node request for a tree this node does not
             * master is never SERVED (D-DLM-4). It is REDIRECTED to the master
             * this node genuinely holds, or -- when it holds none -- declined
             * honestly. See "THE DIRECTORY REDIRECT" above. */
            enq_inbound_not_master(res, &args, xn);
            resource_release(res);
            goto out;
        }
    }

    /* Allocate lock entry */
    lock = exec_zalloc(sizeof(struct vms_lock_entry));
    if (!lock) {
        resource_release(res);
        args.status = SS__INSFMEM;
        goto out;
    }

    lock->refcount = 1;
    lock->granted_mode = LCK_K_NLMODE;
    lock->requested_mode = args.lkmode;
    lock->flags = args.flags;
    lock->astadr = args.astadr;
    lock->astprm = args.astprm;
    lock->blkastadr = args.blkastadr;
    lock->resource = res;
    lock->proc = proc;
    lock->waiting = 0;
    exec_cv_init(&lock->wait_wq);
    lock->grant_state = 0;
    /*
     * The PARENT lock (vms-0dd). 0 for a root lock -- every existing $ENQ leaves
     * args.parid 0 (the memset default), so parentless locks are unchanged. RMS
     * record locks pass the file-access lock's lkid so a record lock is
     * getlki-visible UNDER its file lock. Stored only; the parent-child
     * auto-release cascade is a follow-on (vms-489).
     */
    lock->parent_id = args.parid;
    /*
     * The cluster identity this lock is held FOR. 0 for an ordinary $ENQ (a
     * local process on this node owns the lock -- args.owner_csid is 0, the
     * memset default every userspace caller leaves in place). Non-zero only on
     * the cross-node DLM grant path (vms_lock_dlm_xnode_dispatch, vms-e8f1),
     * which sets owner_csid to the REMOTE requester's CSID so the master's lock
     * record carries the identity it is held on behalf of. Read back through
     * GET_RESMASTER.remote_holder_csid -- a genuine held-lock proof, not a
     * fabricated status (INV-6).
     */
    lock->req_csid = args.owner_csid;
    /*
     * The remote requester's OWN lock handle (vms-6ca, H5). Non-zero only on the
     * cross-node path (xn set), so that when this granted lock is later released
     * and its release grants a queued cross-node waiter, the master can name the
     * waiter's original request (req_lkid) in the deferred GRANT it wires back.
     */
    lock->req_lkid = xn ? xn->req_lkid : 0;

    /*
     * Record the access mode $ENQ was issued from, so image rundown can tell
     * an image-scoped (USER) lock from a process-permanent one (vms-68f.v).
     * VMS $ENQ takes an acmode maximized against the caller's mode; OVMX
     * records the caller's current mode. Note this is the ACCESS mode
     * (0-3), NOT the lock mode in requested_mode/granted_mode (NL..EX, 0-5).
     * See docs/design-image-rundown-resource-classes.md.
     *
     * *** EXCEPT FOR A LOCK HELD FOR ANOTHER SYSTEM (rd vms-c27 condition 1).
     * ***
     * A cross-node request (`xn` set) is served on the DELIVERY PROC -- the
     * process that issued VMS_IOCTL_CLUSTER_START, i.e. STARTUP.EXE. That
     * process is the OWNER of the resulting master-side LKB; it is NOT the
     * MODE SOURCE, and taking `proc->current_mode` here would be exactly the
     * conflation the ruling forbids: a remote system's lock would inherit
     * whatever mode STARTUP happened to be in, and a local image rundown on
     * THIS node could then release a lock another node still holds.
     *
     * The mode is therefore PSL_C_KERNEL: process-permanent, outside every
     * local image's rundown scope (vms_proc_rundown_locks releases acmode >=
     * min_acmode, and image rundown passes PSL_C_USER). That is the correct
     * lifetime, because a remote lock's release is driven by ITS OWNER
     * LEAVING THE CLUSTER -- the per-CSID departure path keyed on
     * lock->req_csid (rd vms-4d3) -- and by nothing local at all.
     *
     * HONEST OMISSION (INV-6): the requester's OWN access mode is not carried
     * by any grounded field of the DLM request (struct vms_dlm_xnode_args has
     * the LOCK mode and the flags, and no access mode), so this executive does
     * not know it and does not guess one. When a capture grounds such a field,
     * THIS is the line that reads it.
     */
    if (xn != NULL) {
        lock->acmode = PSL_C_KERNEL;
    } else {
        exec_lock(&proc->mode_lock);
        lock->acmode = proc->current_mode;
        exec_unlock(&proc->mode_lock);
    }

    if (args.flags & LCK_M_VALBLK)
        memcpy(lock->valblk, args.valblk, LCK_VALBLK_SIZE);

    /* Assign lock ID */
    lock_insert_id(lock);

    /* Add to process lock list */
    exec_lock(&proc->lock_list_lock);
    exec_list_add_tail(&lock->proc_list, &proc->locks);
    proc->lock_count++;
    exec_unlock(&proc->lock_list_lock);

    /*
     * THE QUORUM HANG, ASKED ONCE, BEFORE THE GRANT DECISION (FC-P8.1, rd
     * vms-b6d; contract in vms_dlm_quorum.h). Read outside res->lock because
     * the answer comes from the CONNECTION MANAGER's club, not from anything
     * this resource knows -- and read for every request, including an inbound
     * cross-node one: a node that has lost quorum must not grant to a peer
     * either. A stalled request is QUEUED, exactly as an incompatible one is;
     * it is never refused, because a quorum hang is a stall and not an error
     * (p. 7-4, "blocks activity and waits for quorum to be regained").
     */
    stalled = quorum_hang_active();

    /* Try to grant */
    exec_lock(&res->lock);
    if (!stalled && lock_compatible(res, args.lkmode, NULL)) {
        /* Granted immediately */
        if (xn)
            xn->queued = 0;
        lock->granted_mode = args.lkmode;
        exec_list_add_tail(&lock->res_granted, &res->granted);

        /* A NEW lock with LCK$M_VALBLK READS the resource's value block: it
         * was held in no mode, so it has nothing to write (rd vms-a3d). */
        if (args.flags & LCK_M_VALBLK)
            memcpy(lock->valblk, res->valblk, LCK_VALBLK_SIZE);

        /*
         * Granted at once. An asynchronous $ENQ still completes through its
         * AST (observed LOCK.ASYNC.DONE: asts=1) -- unless it asked for
         * LCK$M_SYNCSTS, which turns an at-once grant into SS$_SYNCH with no
         * AST and no event flag (observed LOCK.SYNCSTS / LOCK.SYNCSTS.EF).
         */
        if (!(args.flags & (LCK_M_SYNC | LCK_M_SYNCSTS)))
            queue_completion_ast(lock);

        exec_unlock(&res->lock);

        args.lkid = lock->lkid;
        args.lk_status = lock->granted_mode;
        if (args.flags & LCK_M_VALBLK)
            memcpy(args.valblk, lock->valblk, LCK_VALBLK_SIZE);
        args.status = SS__NORMAL;
        if (args.flags & LCK_M_SYNCSTS)
            args.status = SS__SYNCH;
    } else {
        /*
         * Not compatible -- or not grantable AT ALL while quorum is lost.
         *
         * LCK$M_NOQUEUE IS NOT CONSULTED DURING A HANG. NOQUEUE says "do not
         * queue me behind a HOLDER"; a quorum hang has no holder to queue
         * behind, and answering SS$_NOTQUEUED would hand the caller a
         * FAILURE where a real VAX hands it a wait. The flag resumes its
         * ordinary meaning the moment quorum does.
         */
        if (!stalled && (args.flags & LCK_M_NOQUEUE)) {
            exec_unlock(&res->lock);

            /* Clean up */
            exec_lock(&proc->lock_list_lock);
            exec_list_del(&lock->proc_list);
            proc->lock_count--;
            exec_unlock(&proc->lock_list_lock);
            lock_remove_id(lock);
            resource_release(res);
            lock_entry_free(lock);

            args.lkid = 0;
            args.status = SS__NOTQUEUED;
        } else {
            /* Queue the request */
            lock->waiting = 1;
            /*
             * WHY the request waits, recorded on the request. A quorum-stalled
             * waiter is not waiting for a HOLDER, so it is not an edge in any
             * wait-for graph (check_deadlock skips it) and try_grant_waiters
             * will not grant it until vms_lock_quorum_resume() clears the mark.
             */
            lock->quorum_stall = (uint8_t)(stalled ? 1 : 0);
            lock->grant_state = 0;
            exec_list_add_tail(&lock->res_waiting, &res->waiting);

            /*
             * Check for deadlock. Skipped in cross-node mode (xn set): the local
             * wait-for-graph detector keys on `proc`, but every cross-node lock
             * shares the delivery proc while representing a DIFFERENT cluster
             * owner, so it would false-positive; distributed deadlock detection is
             * a later rung (vms-ec75), honestly out of scope here.
             *
             * Skipped for a QUORUM-STALLED request too, and for the same kind of
             * reason: it is blocked on the cluster's votes, not on another
             * process's lock, so there is no cycle for the detector to find and
             * any answer it gave would be about the wrong graph.
             */
            if (!xn && !stalled && check_deadlock(lock, 0)) {
                exec_list_del(&lock->res_waiting);
                exec_unlock(&res->lock);

                exec_lock(&proc->lock_list_lock);
                exec_list_del(&lock->proc_list);
                proc->lock_count--;
                exec_unlock(&proc->lock_list_lock);
                lock_remove_id(lock);
                resource_release(res);
                lock_entry_free(lock);

                args.lkid = 0;
                args.status = SS__DEADLOCK;
            } else {
                /* Notify blocking AST holders (LOCAL holders -- a real user-mode
                 * blocking AST). A cross-node holder has no local blkastadr, so it
                 * is handled by the directive below instead. */
                notify_blocking_asts(res, lock);

                /*
                 * Cross-node BLKAST directive (vms-904c). Still under res->lock:
                 * find a currently-granted holder that (a) blocks this request and
                 * (b) is held for a REMOTE cluster identity (req_csid != 0). That
                 * holder must be sent a blocking AST over SCS -- which is the
                 * daemon's transport job -- so the master hands its identity and
                 * lock handle back to the caller. First blocking remote holder
                 * only (the foundational rung; several blocked holders => several
                 * BLKASTs is a refinement). This is the executive genuinely FIRING
                 * the blocking AST decision, not a fabricated notification.
                 */
                if (xn) {
                    struct vms_lock_entry *g;
                    xn->queued = 1;
                    exec_list_for_each_entry(g, &res->granted, res_granted) {
                        if (!compat[lock->requested_mode][g->granted_mode] &&
                            g->req_csid != 0) {
                            xn->blocking_csid = g->req_csid;
                            xn->blocking_master_lkid = g->lkid;
                            /* H6 (vms-76d): the holder's OWN (requester-side) lock
                             * handle, so the daemon can address the BLKAST to the
                             * holder node's ORIGIN record (keyed by req_lkid). */
                            xn->blocking_req_lkid = g->req_lkid;
                            break;
                        }
                    }
                }
                exec_unlock(&res->lock);

                if (args.flags & LCK_M_SYNC) {
                    int wait_intr = 0;
                    int wait_st;

                    /*
                     * Synchronous $ENQW: block in-kernel until the request
                     * is granted (by another process's DEQ/CONVERT, via
                     * try_grant_waiters) or a deadlock is detected. This
                     * replaces the old userspace GETLKI poll loop.
                     */
                    wait_st = enq_wait_sync(res, lock, &wait_intr);
                    if (wait_intr) {
                        /*
                         * THE ABANDONED REQUEST GOES (rd vms-b6e). The caller
                         * re-enters with the SAME arguments -- libvmssys'
                         * KIF_WAIT_CALL re-issues this $ENQ, an in-executive
                         * caller calls back in -- and every re-entry is a
                         * NEW request. Left queued, the old one is an orphan
                         * nobody holds the id of: granted later, it is a lock
                         * nobody ever releases. That is what wedged a volume
                         * (live VAX bench vms-0a7 S3): NETACP's timer signals
                         * interrupted its F11B$s wait over and over, each
                         * re-entry queued another EX, the first was granted
                         * when FAL's write ended, and every later writer on
                         * the volume -- FAL, LOGINOUT, NETACP itself --
                         * waited behind it for ever. $DEQ it here, so the
                         * re-entry is the only request; it may still be
                         * granted in the window since the wait ended, and a
                         * $DEQ of a granted lock releases it the same way.
                         */
                        struct vms_deq_args d;

                        memset(&d, 0, sizeof(d));
                        d.lkid = lock->lkid;
                        (void)vms_deq_core(proc, &d);
                        io->lkid = 0;
                        return -ERESTARTSYS;  /* a signal, not an answer */
                    }
                    if (wait_st == SS__DEADLOCK) {
                        /* Never granted: unwind the fresh request. */
                        exec_lock(&proc->lock_list_lock);
                        exec_list_del(&lock->proc_list);
                        proc->lock_count--;
                        exec_unlock(&proc->lock_list_lock);
                        lock_remove_id(lock);
                        resource_release(res);
                        lock_entry_free(lock);

                        args.lkid = 0;
                        args.status = SS__DEADLOCK;
                        goto out;
                    }

                    /* Granted at the requested mode. */
                    args.lkid = lock->lkid;
                    args.lk_status = lock->granted_mode;
                    if (args.flags & LCK_M_VALBLK)
                        memcpy(args.valblk, lock->valblk, LCK_VALBLK_SIZE);
                    args.status = SS__NORMAL;
                } else {
                    /*
                     * Async $ENQ: return the lock ID with the request
                     * queued (granted mode still NL). A completion AST is
                     * delivered later, on grant, if astadr was supplied.
                     */
                    args.lkid = lock->lkid;
                    args.lk_status = lock->requested_mode;
                    args.status = SS__NORMAL;
                }
            }
        }
    }

out:
    *io = args;
    return 0;
}

/*
 * The identity-free entry: the request's identity is the enqueuing process's
 * own (or the frame's, for an inbound cross-node request). Every caller that
 * is not the executive stating its OWN service's identity comes through here,
 * and the ioctl path is one of them -- which is what makes a stated access mode
 * unreachable from userspace (rd vms-326).
 */
static long vms_enq_core_ex(struct vms_proc *proc, struct vms_enq_args *io,
                            struct dlm_xnode_enq_out *xn)
{
    return vms_enq_core_ident(proc, io, xn, NULL);
}

long vms_ioctl_enq(struct vms_proc *proc, unsigned long arg)
{
    struct vms_enq_args args;

    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;
    /* A system-wide resource (LCK$M_SYSTEM) needs SYSLCK: SS$_NOSYSLCK without
     * it, no lock created (OpenVMS VAX V7.3, docs/oracle/semantics/privchk;
     * vms-768). NEGCTL-ANCHORED (enq-syslck-not-checked). */
    if ((args.flags & LCK_M_SYSTEM) && !(args.flags & LCK_M_CONVERT) &&
        !(proc->cur_privs & VMS_PRV_M_SYSLCK)) {
        args.status = SS__NOSYSLCK;
        args.lkid = 0;
        goto out;
    }
    {
        /*
         * PROPAGATE THE CORE's RETURN (rd vms-f87). It is 0 on every normal
         * path; a nonzero value is -ERESTARTSYS, meaning a signal abandoned a
         * $ENQW with the request still queued -- and then NO STATUS IS WRITTEN,
         * so userspace re-enters the wait (libvmssys' KIF_WAIT_CALL) exactly as
         * it does for $WAITFR. Dropping this return left the interruption
         * invisible to the caller, which is half of what spun a CPU into an RCU
         * stall in lab run ci6-evac-11.
         */
        long rc = vms_enq_core_ex(proc, &args, NULL);  /* local $ENQ */

        if (rc != 0)
            return rc;
    }
out:
    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/*
 * vms_ioctl_deq - Dequeue (release) a lock ($DEQ equivalent)
 */
/*
 * deq_proxy_release - the $DEQ half of a PROXY LKB (FC-P4.4).
 *
 * The lock lives at the MASTER, so the release is a message to the master built
 * from this very lock block -- including the value block, when the releaser
 * wrote one (LCK_M_VALBLK): the LVB write crossing travels with the release, as
 * it does on the cross-node $DEQ the master already implements.
 *
 * The local record is torn down either way. If the post failed, the caller gets
 * that status (the master may still believe it holds the lock; the cluster's
 * departure/rebuild machinery is what reconciles that) -- an honest report, not
 * a silent SS$_NORMAL.
 */
static uint32_t deq_proxy_release(struct vms_lock_entry *lock,
                                  struct vms_lock_resource *res)
{
    struct vms_dlm_proxy_post post;
    uint32_t dst;

    exec_lock(&res->lock);
    dst = lock->master_csid ? lock->master_csid : res->master_csid;
    dlm_proxy_fill_post(lock, res, VMS_DLM_POST_DEQ, dst, &post);
    exec_unlock(&res->lock);

    return dlm_proxy_post(&post);
}

static long vms_deq_core(struct vms_proc *proc, struct vms_deq_args *io)
{
    struct vms_deq_args args = *io;
    struct vms_lock_entry *lock;
    struct vms_lock_resource *res;
    struct dlm_flips flips;
    uint32_t proxy_st = SS__NORMAL;
    int deqall = (args.flags & LCK_M_DEQALL) != 0;

    /*
     * LCK$M_DEQALL with no lock ID: every lock this process holds at the
     * caller's access mode and the less privileged ones goes (observed
     * LOCK.DEQALL / LOCK.AFTER.DEQALL.* on VAX V7.3 and Alpha V8.4, rd vms-a3d).
     */
    if (args.lkid == 0 && deqall) {
        struct lock_sweep s;

        memset(&s, 0, sizeof(s));
        exec_lock(&proc->mode_lock);
        s.min_acmode = proc->current_mode;
        exec_unlock(&proc->mode_lock);
        s.use_acmode = 1;
        lock_sweep_run(proc, &s);
        args.status = SS__NORMAL;
        goto out;
    }

    lock = lock_find_by_id(args.lkid);
    if (!lock || lock->proc != proc) {
        if (lock)
            lock_put(lock);
        args.status = SS__IVLOCKID;
        goto out;
    }

    /*
     * A lock with sublocks is not dequeued on its own: SS$_SUBLOCKS, and the
     * lock stays (observed LOCK.DEQ.PARENT.WITH.SUB). LCK$M_DEQALL with the
     * lock ID releases the sublocks first, then the lock.
     */
    if (lock_has_sublocks(proc, args.lkid)) {
        if (!deqall) {
            lock_put(lock);
            args.status = SS__SUBLOCKS;
            goto out;
        }
        release_child_locks(proc, args.lkid);
    }

    res = lock->resource;

    /* A PROXY LKB releases at the MASTER first; only then is the local record
     * torn down. Its value block belongs to the master's RSB, never to ours,
     * so nothing is written back here. */
    if (lock->proxy)
        proxy_st = deq_proxy_release(lock, res);

    /* Remove from resource */
    exec_lock(&res->lock);

    /* Write back value block from lock to resource */
    if (!lock->proxy && (lock->flags & LCK_M_VALBLK) && !lock->waiting)
        memcpy(res->valblk, lock->valblk, LCK_VALBLK_SIZE);

    lock_unlink_from_res(lock);

    /* Try to grant waiters now that this lock is released. A cross-node waiter
     * this grants must be TOLD (rd vms-28bd): snapshot under the lock, compare
     * under the lock, report after it. */
    dlm_flips_snapshot_locked(res, &flips);
    try_grant_waiters(res);
    dlm_flips_keep_granted_locked(res, &flips);
    exec_unlock(&res->lock);
    dlm_flips_report(&flips);

    /* Remove from process list */
    exec_lock(&proc->lock_list_lock);
    exec_list_del(&lock->proc_list);
    proc->lock_count--;
    exec_unlock(&proc->lock_list_lock);

    /* Remove from ID tree and free */
    lock_remove_id(lock);
    resource_release(res);
    lock_put(lock);  /* drop lock_find_by_id reference */
    lock_put(lock);  /* drop "exists in system" reference — triggers free */

    /* Parent-child cascade (vms-0dd/vms-489): releasing this lock releases any
     * child sublocks held under it (RMS record locks under a file-access lock),
     * so a $CLOSE that $DEQs the file lock does not leak its record locks. Runs
     * after this lock is torn down and holds no other lock, so it nests nothing;
     * a leaf lock (no children) makes the sweep a cheap no-op. */
    release_child_locks(proc, args.lkid);

    args.status = proxy_st;   /* SS$_NORMAL for a local lock; for a proxy, what
                               * the post to the master actually returned */

out:
    *io = args;
    return 0;
}

long vms_ioctl_deq(struct vms_proc *proc, unsigned long arg)
{
    struct vms_deq_args args;

    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;
    vms_deq_core(proc, &args);
    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/*
 * ================================================================
 * In-kernel volume-synchronization lock for the Files-11 ACP (vms-233)
 * ================================================================
 *
 * The ODS-2 XQP serializes on-disk-structure updates through the distributed
 * lock manager's per-volume "volume synchronization" lock, NOT a userspace
 * flock (design-files11-acp-executive.md §4.7; OpenVMS I&DS Manual, XQP
 * execution model). The ACP runs in the caller's ioctl/process context, so it
 * enqueues DIRECTLY here -- no /dev/vms round-trip -- taking an EX-mode lock on
 * a per-volume resource across each allocate/read-modify-write/flush span.
 *
 * DEADLOCK-FREE BY CONSTRUCTION: an ACP write holds no other DLM lock while it
 * requests the volume lock and takes exactly one such lock at a time, so no
 * cross-resource wait cycle can form; the only wait is for another writer's
 * bounded critical section to end. Cluster/MSCP-ready by construction: the
 * resource name is the cluster-wide sync point, so a volume served to a second
 * node serializes through the same resource.
 */
/*
 * THE IDENTITY OF A FILES-11 XQP LOCK (rd vms-7649): SYSTEM-WIDE (UIC group 0)
 * at KERNEL mode (0), because on VMS the XQP takes these locks itself, in
 * kernel mode, for the volume -- not for the process whose I/O it is serving.
 * Measured both ways:
 *   - VAX1's SDA on the resource OVMX failed to reach (lab run vms-5fa,
 *     2026-11-02, tests/lab/captures/vms-5fa-shared-volume-20261102):
 *     "F11B$vEVAC5FA     ", Length 18, "Kernel mode", "System".
 *   - on the wire, every captured F11B$ request names (group 0, mode 0):
 *     fixtures dlm-real-enq-request (F11B$s, op-0x01) and
 *     dlm-rebuild-rejoin-f11b (F11B$a, op-0x0d).
 * The identity is part of the resource (the directory hash is computed over
 * it). These helpers used to take the MOUNTing process's own (UIC group 1,
 * user mode 3) -- a DIFFERENT resource, hashed to a different directory node:
 * OVMXE asked VAX2, was told "you master it", and mastered a second
 * F11B$vEVAC5FA beside VAX1's, so the two nodes' XQPs never contended.
 * Stated by the executive (enq_resource_identity's stated arm), never by a
 * caller, exactly as the RMS file-access lock's is.
 */
#define VMS_F11B_LOCK_GROUP   0u
#define VMS_F11B_LOCK_ACMODE  0u   /* PSL$C_KERNEL */

static const struct dlm_enq_ident vms_f11b_lock_ident = {
    VMS_F11B_LOCK_GROUP, VMS_F11B_LOCK_ACMODE
};

/* Every XQP lock's $ENQ goes through here, so its identity is stated once. */
static long acp_f11b_enq(struct vms_proc *proc, struct vms_enq_args *a)
{
    return vms_enq_core_ident(proc, a, NULL, &vms_f11b_lock_ident);
}

uint32_t vms_lock_acp_vol_ex(struct vms_proc *proc, const char *resnam,
                             uint32_t *lkid_out, int *intr_out)
{
    struct vms_enq_args a;

    if (lkid_out)
        *lkid_out = 0;
    if (intr_out)
        *intr_out = 0;
    memset(&a, 0, sizeof(a));
    a.lkmode = LCK_K_EXMODE;
    a.flags  = LCK_M_SYNC;      /* $ENQW: block in-kernel until granted */
    strscpy(a.resnam, resnam, sizeof(a.resnam));

    /*
     * AN INTERRUPTED WAIT ENDS THE ACP CALL (rd vms-b6e; was re-entered here,
     * rd vms-f87). This used to loop on the $ENQ until it came back granted.
     * But a signal stays pending until the caller returns to user mode, and
     * the wait does not sleep while one is pending: every pass came straight
     * back, and every pass was a NEW EX request queued behind the last. On
     * the live VAX bench (vms-0a7 S3) NETACP -- whose $SETIMR fires every
     * 5 ms -- did exactly that whenever FAL or LOGINOUT held the volume lock:
     * it spun in the kernel, and the first of its orphaned requests was
     * granted when the holder finished and was never released, so every
     * later ACP write on the volume (FAL's, LOGINOUT's, NETACP.LOG's) waited
     * for ever.
     *
     * The request the $ENQ abandoned is gone by the time it returns (a local
     * one is $DEQd in vms_enq_core_ident; a proxy's id comes back and is
     * $DEQd here), *intr_out says so, and the ACP service returns
     * -ERESTARTSYS before it has changed anything: the signal is delivered,
     * its AST runs, and the I/O is re-issued -- what VMS does when an AST
     * interrupts a wait. No caller can observe the interruption.
     */
    if (acp_f11b_enq(proc, &a) != 0) {
        if (a.lkid != 0u)
            (void)vms_lock_acp_vol_release(proc, a.lkid);
        if (intr_out)
            *intr_out = 1;
        return SS__NORMAL;     /* unused: the caller writes no status */
    }
    /* Whatever lock the $ENQ created is handed back, whatever status it reported,
     * so the caller's single exit releases it: a granted $ENQ may report SS$_SYNCH
     * as well as SS$_NORMAL, and a lock id kept only on SS$_NORMAL would leak the
     * EX volume lock and stall every later ACP write on the volume. */
    if (lkid_out)
        *lkid_out = a.lkid;
    return (a.status & 1u) ? SS__NORMAL : a.status;
}

/*
 * ================================================================
 * THE RMS FILE-ACCESS LOCK, TAKEN BY THE EXECUTIVE (rd vms-326)
 * ================================================================
 *
 * WHOSE LOCK THIS IS. RMS takes one DLM lock per ACCESSED FILE so two opens of
 * one file arbitrate. On a real VAX its resource is 'RMS$' + the 6-byte file id
 * + 0x02 + the 12-byte space-padded volume label + three NULs, at UIC group 0
 * and ACCESS MODE 1 -- EXECUTIVE -- on all 1,130 captured frames
 * (src/kernel-core/vms_rms_lockname.h carries the measurement and the form).
 *
 * WHY THE EXECUTIVE TAKES IT AND NOT RMS (conductor's ruling, 2026-10-22).
 * OVMX's RMS is a userspace library running at access mode 3. The access mode
 * is part of the RESOURCE'S IDENTITY -- the directory hash is computed over it
 * -- so a lock taken at mode 3 is a different resource from the VAX's: the two
 * would not contend, and both nodes could hold EX on one file. The fix is NOT
 * to let the $ENQ ABI carry a caller-supplied access mode: a process that could
 * claim mode 1 could forge or steal another's RMS file locks, which the VMS
 * protection model does not permit. So the lock is enqueued HERE, by the
 * executive, on RMS's behalf -- the Files-11 ACP is the caller, because at
 * IO$_ACCESS time it already holds both halves of the name (the file id it just
 * accessed and the mounted volume's label) -- and the identity is assigned by
 * this function, never stated by anybody outside the executive.
 *
 * `lkmode` is RMS's own sharing decision (LCK$K_*, from the FAB's FAC/SHR), and
 * `flags` its own LCK$M_* (NOQUEUE for an immediate SS$_NOTQUEUED answer, which
 * is what RMS turns into RMS$_FLK). NO SYSLCK CHECK, deliberately: the
 * privilege gate on vms_ioctl_enq exists for a USERSPACE caller naming a
 * system-wide resource; this is the executive naming its own service's.
 *
 * NO LABEL, NO LOCK. A name cannot be built without the volume label, and
 * there is no second-best name to fall back on: a blank or invented label span
 * would name a volume nobody has, and two nodes that both invented one would
 * collide on a resource that names no file (INV-6). SS$_BADPARAM says so, and
 * the refusal is counted so a node that is taking NO file locks is visible
 * rather than silently unprotected.
 */
static uint32_t vms_rms_file_enq_no_label;

uint32_t vms_lock_rms_file_enq_no_label(void)
{
    uint32_t n;

    exec_lock(&vms_res_hash_lock);
    n = vms_rms_file_enq_no_label;
    exec_unlock(&vms_res_hash_lock);
    return n;
}

uint32_t vms_lock_rms_file_enq(struct vms_proc *proc,
                               uint16_t fid_num, uint16_t fid_seq,
                               uint8_t fid_rvn, uint8_t fid_nmx,
                               const char *label, uint32_t label_len,
                               uint32_t lkmode, uint32_t flags,
                               uint32_t *lkid_out)
{
    struct dlm_enq_ident id;
    struct vms_enq_args a;
    uint8_t name[VMS_RMS_LOCKNAME_LEN];
    uint32_t n;

    if (lkid_out)
        *lkid_out = 0;
    if (proc == NULL)
        return SS__BADPARAM;

    n = vms_rms_lockname(fid_num, fid_seq, fid_rvn, fid_nmx, label, label_len,
                         name, (uint32_t)sizeof(name));
    if (n == 0u) {
        exec_lock(&vms_res_hash_lock);
        if (vms_rms_file_enq_no_label++ == 0u)
            exec_console_printf("%%RMS, no volume label for file (%u,%u,%u): "
                                "no file-access lock taken\n",
                                (unsigned)fid_num, (unsigned)fid_seq,
                                (unsigned)fid_rvn);
        exec_unlock(&vms_res_hash_lock);
        return SS__BADPARAM;
    }

    memset(&a, 0, sizeof(a));
    a.lkmode = lkmode;
    a.flags = flags;
    memcpy(a.resnam, name, n);
    a.resnam_len = n;             /* counted: the name carries three NULs */

    /* The identity the EXECUTIVE assigns to this service's resource. */
    id.group = (uint16_t)VMS_RMS_LOCKNAME_GROUP;
    id.mode = (uint8_t)VMS_RMS_LOCKNAME_ACMODE;

    /*
     * An INTERRUPTED wait is not a status (the reasoning at
     * vms_lock_acp_vol_ex): an in-kernel caller with no ioctl to restart
     * re-enters the wait itself. With LCK$M_NOQUEUE -- which is what RMS
     * passes -- nothing ever waits and this runs once.
     */
    while (vms_enq_core_ident(proc, &a, NULL, &id) != 0)
        ;
    if (lkid_out)
        *lkid_out = a.lkid;
    return a.status;
}

/*
 * vms_lock_rms_file_release - release the RMS file-access lock taken by
 * vms_lock_rms_file_enq (rd vms-326 piece 2b), with LCK$M_DEQALL: RMS's record
 * locks are taken UNDER the file-access lock, and a lock with sublocks is
 * otherwise refused SS$_SUBLOCKS and stays -- closing a file releases its
 * record locks with it, as RMS's close does on VMS. A zero lkid is a no-op.
 */
uint32_t vms_lock_rms_file_release(struct vms_proc *proc, uint32_t lkid)
{
    struct vms_deq_args d;

    if (lkid == 0)
        return SS__NORMAL;
    memset(&d, 0, sizeof(d));
    d.lkid = lkid;
    d.flags = LCK_M_DEQALL;
    vms_deq_core(proc, &d);
    return d.status;
}

/* Release the volume lock taken by vms_lock_acp_vol_ex -- and the file-access
 * lock taken by vms_lock_rms_file_enq, which is the same act: a $DEQ of a lock
 * this executive holds for the caller. A zero lkid (the lock
 * was never taken -- acquire failed, or the negctl dropped the enqueue) is a
 * no-op, so the ACP write path can release unconditionally at its single exit. */
uint32_t vms_lock_acp_vol_release(struct vms_proc *proc, uint32_t lkid)
{
    struct vms_deq_args d;

    if (lkid == 0)
        return SS__NORMAL;
    memset(&d, 0, sizeof(d));
    d.lkid = lkid;
    vms_deq_core(proc, &d);
    return d.status;
}

/*
 * vms_lock_acp_vol_standing - take the STANDING per-volume lock a faithful MOUNT
 * holds for the WHOLE mount life (vms-25e). Unlike vms_lock_acp_vol_ex (the
 * transient EX synchronization lock a single on-disk-structure write takes and
 * immediately drops), this is a NULL-mode (NL) lock held from $MOUNT to
 * $DISMOUNT. Its purpose is cluster registration, not serialization: it names the
 * volume in the DLM so the connection manager can register "this node has this
 * volume mounted" to the coordinator during a directory rebuild -- the standing
 * F11B$v<label> lock a real VMS node holds and re-registers on join.
 *
 * NL asserts PRESENCE, not exclusion: it takes a different resource (F11B$v) than
 * the XQP's per-write sync lock (F11B$s), holds nothing exclusive, and so can
 * never block the XQP, another writer, or another cluster node -- deadlock-free
 * and cluster-safe by construction. Released by vms_lock_acp_vol_release at
 * $DISMOUNT (or on the holder's rundown). Returns the executive status; on
 * SS$_NORMAL *lkid_out is the standing lock's handle for later registration,
 * and *remote_out (may be NULL) is 1 when the granted lock is a proxy -- the
 * resource is mastered by ANOTHER member, which therefore already holds it
 * (rd vms-3ea: $MOUNT's same-label check reads this).
 */
uint32_t vms_lock_acp_vol_standing(struct vms_proc *proc, const char *resnam,
                                   uint32_t *lkid_out, int *remote_out)
{
    struct vms_enq_args a;

    if (lkid_out)
        *lkid_out = 0;
    if (remote_out)
        *remote_out = 0;
    memset(&a, 0, sizeof(a));
    a.lkmode = LCK_K_NLMODE;    /* NL: a presence marker, holds nothing exclusive */
    a.flags  = LCK_M_SYNC;      /* $ENQW; an NL request grants immediately */
    strscpy(a.resnam, resnam, sizeof(a.resnam));

    /* Same contract as vms_lock_acp_vol_ex above (rd vms-f87): an interrupted
     * wait is re-entered here, never reported as a status. The identity is the
     * XQP's, not the MOUNTing process's (rd vms-7649). */
    while (acp_f11b_enq(proc, &a) != 0)
        ;
    if (a.status == SS__NORMAL && lkid_out)
        *lkid_out = a.lkid;
    /*
     * rd vms-3ea: WHO MASTERS IT. A granted lock that is a PROXY (FC-P4.4)
     * means another member already holds a lock on this resource -- the
     * directory named that member as master because the resource exists there
     * -- so another member has a volume of this label mounted. Read off the
     * lock block the engine itself built; nothing is asked of the wire.
     */
    if (a.status == SS__NORMAL && remote_out) {
        struct vms_lock_entry *lk = lock_find_by_id(a.lkid);

        if (lk) {
            *remote_out = lk->proxy ? 1 : 0;
            lock_put(lk);
        }
    }
    return a.status;
}

/*
 * ================================================================
 * THE XQP'S PER-FILE SERIALIZATION LOCK (rd vms-d63)
 * ================================================================
 *
 * "F11B$s" + the file number, a SUB-lock of "F11B$v" + the volume label, at
 * (UIC group 0, KERNEL mode), taken PW with LCK$M_VALBLK around an operation
 * on one file and released with the value block that says what the operation
 * changed (src/kernel-core/vms_f11b_ser.h carries the measurement and the
 * counter rules). It is how a node that caches a file's header -- a real VAX
 * does -- learns that ANOTHER node changed it: without it OVMX's header/EOF
 * update never reached VAX1's cached FCB, and VAX1 wrote over OVMX's records.
 *
 * THE PARENT IS THE CALLER'S OWN. The engine hangs a sub-lock only under a
 * lock the same process holds (vms_enq_core_ident: plock->proc == proc), and
 * the ACP runs in whichever process issued the I/O, while the volume's
 * standing F11B$v lock belongs to the process that MOUNTed it. So each
 * operation takes its own NL lock on the same F11B$v resource -- NL holds
 * nothing and blocks nobody (the standing lock's own reasoning, below) -- and
 * hangs the F11B$s lock under it; both go at the release. On the wire that is
 * an NL request to the volume's master and a PW sub-lock request to the same
 * node, the shape of a real XQP's traffic (rd vms-f4c0: every resolvable real
 * F11B$s request is parented on an F11B$v root).
 *
 * THE IDENTITY IS STATED HERE, as the RMS file-access lock's is (rd vms-326):
 * the XQP's locks are the executive's, not the issuing process's, and the
 * identity is part of the resource (the directory hash covers it).
 *
 * DEADLOCK: the volume lock is NL (grants at once, blocks nobody); the
 * sub-lock is the only one waited on, and the ACP takes it with its own
 * volume-sync lock held and no other F11B$s lock held, the one ordering every
 * ACP path uses. A VAX holding PW on the same file is a bounded critical
 * section on the VAX; the wait ends when it releases.
 */
static const struct dlm_enq_ident vms_f11b_ser_ident = {
    (uint16_t)VMS_F11B_SER_GROUP, (uint8_t)VMS_F11B_SER_ACMODE
};

uint32_t vms_lock_acp_file_ser(struct vms_proc *proc, const char *vresnam,
                               uint32_t vresnam_len, uint32_t fidnum,
                               uint8_t *vb_out, uint32_t *par_lkid_out,
                               uint32_t *lkid_out)
{
    struct vms_enq_args a;
    uint8_t name[VMS_F11B_SER_NAME_LEN];
    uint32_t par = 0;

    if (par_lkid_out)
        *par_lkid_out = 0;
    if (lkid_out)
        *lkid_out = 0;
    if (proc == NULL || vresnam == NULL || vresnam_len == 0u ||
        vresnam_len > 31u || fidnum == 0u || vb_out == NULL)
        return SS__BADPARAM;

    /* The parent: NL on the volume's F11B$v resource, in this process. */
    memset(&a, 0, sizeof(a));
    a.lkmode = LCK_K_NLMODE;
    /* SYSTEM and SYNCSTS, as on every real XQP F11B$ request (wire flags
     * 0x0639/0x0239/0x007d all carry 0x0018; tools/cluster/
     * dlm_request_flags_census.py). SYSTEM is part of how a master names the
     * resource: on all 76,116 real requests with it the identity's group is
     * 0, and the XQP's resources are exactly those (rd vms-d63, r4 fire). */
    a.flags = LCK_M_SYNC | LCK_M_SYSTEM | LCK_M_SYNCSTS;
    memcpy(a.resnam, vresnam, vresnam_len);
    a.resnam_len = vresnam_len;
    /* An interrupted wait is re-entered, never reported (vms_lock_acp_vol_ex). */
    while (vms_enq_core_ident(proc, &a, NULL, &vms_f11b_ser_ident) != 0)
        ;
    if (!(a.status & 1u)) {
        if (a.lkid)
            (void)vms_lock_acp_vol_release(proc, a.lkid);
        return a.status;
    }
    par = a.lkid;

    /* The file's serialization lock: PW, with its value block. */
    (void)vms_f11b_ser_name(fidnum, name, (uint32_t)sizeof(name));
    memset(&a, 0, sizeof(a));
    a.lkmode = LCK_K_PWMODE;
    /* On the wire this is 0x0019 (VALBLK|SYNCSTS|SYSTEM); a real XQP's is
     * 0x0239, which adds NOQUOTA and NODLCKWT -- semantics this executive's
     * lock manager does not have (no enqueue quota; deadlock search covers
     * every lock), so it does not claim them. */
    a.flags = LCK_M_SYNC | LCK_M_VALBLK | LCK_M_SYSTEM | LCK_M_SYNCSTS;
    a.parid = par;
    memcpy(a.resnam, name, VMS_F11B_SER_NAME_LEN);
    a.resnam_len = VMS_F11B_SER_NAME_LEN;   /* counted: the name has NULs */
    while (vms_enq_core_ident(proc, &a, NULL, &vms_f11b_ser_ident) != 0)
        ;
    if (!(a.status & 1u)) {
        if (a.lkid)
            (void)vms_lock_acp_vol_release(proc, a.lkid);
        (void)vms_lock_acp_vol_release(proc, par);
        return a.status;
    }
    memcpy(vb_out, a.valblk, VMS_F11B_SER_VALBLK_LEN);
    if (par_lkid_out)
        *par_lkid_out = par;
    if (lkid_out)
        *lkid_out = a.lkid;
    return SS__NORMAL;
}

/*
 * Release what vms_lock_acp_file_ser took, WRITING `vb` (the block the
 * operation computed with vms_f11b_ser_next) as the $DEQ of a PW holder
 * does: into the resource when this node masters it, on the release frame to
 * the master when another node does (body[36:52], marked written -- the form
 * a real XQP's release has). A zero handle is a no-op, so a caller can
 * release unconditionally at its single exit.
 */
uint32_t vms_lock_acp_file_ser_release(struct vms_proc *proc, uint32_t par_lkid,
                                       uint32_t lkid, const uint8_t *vb)
{
    uint32_t st = SS__NORMAL;

    if (lkid != 0u) {
        struct vms_lock_entry *lk = lock_find_by_id(lkid);

        if (lk) {
            if (vb != NULL && lk->proc == proc) {
                struct vms_lock_resource *res = lk->resource;

                exec_lock(&res->lock);
                if ((lk->flags & LCK_M_VALBLK) && !lk->waiting &&
                    lk->granted_mode >= LCK_K_PWMODE)
                    memcpy(lk->valblk, vb, LCK_VALBLK_SIZE);
                exec_unlock(&res->lock);
            }
            lock_put(lk);
        }
        st = vms_lock_acp_vol_release(proc, lkid);
    }
    if (par_lkid != 0u) {
        uint32_t pst = vms_lock_acp_vol_release(proc, par_lkid);

        if (st == SS__NORMAL)
            st = pst;
    }
    return st;
}

/*
 * vms_ioctl_convert - Convert lock mode ($ENQ with LCK$M_CONVERT)
 *
 * Changes the mode of an existing granted lock. If the new mode
 * is compatible, conversion happens immediately. Otherwise, the
 * lock is queued at the new mode (old mode remains until granted).
 */
long vms_ioctl_convert(struct vms_proc *proc, unsigned long arg)
{
    struct vms_enq_args args;
    struct vms_lock_entry *lock;
    struct vms_lock_resource *res;
    struct dlm_flips flips;
    int hang, stalled, vb_write;

    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;

    if (args.lkmode > LCK_K_EXMODE) {
        args.status = SS__BADPARAM;
        goto out;
    }

    lock = lock_find_by_id(args.lkid);
    if (!lock || lock->proc != proc) {
        if (lock)
            lock_put(lock);
        args.status = SS__IVLOCKID;
        goto out;
    }

    /* A PROXY LKB converts AT THE MASTER (FC-P4.4): the new mode is a request
     * over the wire, and the caller waits on the same LKB it already holds --
     * the local compatibility matrix has no say over a lock the cluster owns. */
    if (lock->proxy) {
        int wait_intr = 0;

        args.status = convert_proxy_request(proc, &args, lock, &wait_intr);
        lock_put(lock);
        if (wait_intr)
            return -ERESTARTSYS;       /* a signal, not an answer */
        goto out;
    }

    if (lock->waiting) {
        lock_put(lock);
        args.status = SS__CANCELGRANT;
        goto out;
    }

    res = lock->resource;

    /* Asked before res->lock, for the reason vms_enq_core_ex states: the answer
     * belongs to the connection manager, not to this resource. */
    hang = quorum_hang_active();

    exec_lock(&res->lock);

    /*
     * A QUORUM HANG STALLS AN UP-CONVERSION (FC-P8.1). Asking for a STRONGER
     * mode is an acquisition by another name, and during a hang the executive
     * grants no new strength. A DOWN-conversion (or a convert to the mode
     * already held) is the opposite -- it gives strength BACK, which is
     * something a node must always be able to do while it waits for quorum, or
     * a hung cluster could never be left in a state its rebuild can use. Same
     * rule as $DEQ, which a hang never touches at all.
     */
    stalled = (hang && args.lkmode > lock->granted_mode);

    /* Update blocking AST address if provided */
    if (args.blkastadr)
        lock->blkastadr = args.blkastadr;

    /*
     * THE VALUE BLOCK ON A CONVERSION (rd vms-a3d). A lock held in PW or EX
     * that converts to the same or a lower mode WRITES the caller's block to
     * the resource; every other conversion READS the resource's block into the
     * caller's once granted. A read never writes: an NL->CR read used to
     * overwrite the block with the reader's own (empty) one -- observed
     * LOCK.VAL.READ / LOCK.VAL.NEWLOCK on VAX V7.3 and Alpha V8.4.
     */
    vb_write = (args.flags & LCK_M_VALBLK) &&
               lock->granted_mode >= LCK_K_PWMODE &&
               args.lkmode <= lock->granted_mode;
    if (vb_write)
        memcpy(res->valblk, args.valblk, LCK_VALBLK_SIZE);

    /* Check compatibility (exclude self) */
    if (!stalled && lock_compatible(res, args.lkmode, lock)) {
        /* Immediate conversion */
        lock->granted_mode = args.lkmode;

        if (args.flags & LCK_M_VALBLK)
            memcpy(lock->valblk, vb_write ? args.valblk : res->valblk,
                   LCK_VALBLK_SIZE);

        /*
         * A DOWN-CONVERSION GIVES STRENGTH BACK, SO SOMEBODY MAY NOW BE
         * GRANTABLE (rd vms-9db). This branch used to set the mode and
         * unlock, and it was the ONLY try_grant_waiters() call site that did
         * not run the pass: a process holding EX that converted to CR left a
         * CR waiter on res->waiting until some unrelated event on that
         * resource ran it. Measured on the real engine, two local processes,
         * no cluster (test_lock_host.c, rd vms-9db).
         *
         * An UP-conversion cannot grant anyone, but the pass is run
         * unconditionally all the same: it is the same pass every other site
         * runs, it grants only what lock_compatible() allows, and a branch
         * that asked "is this a down-conversion?" would be a second, weaker
         * copy of that question.
         *
         * A cross-node waiter this grants must be TOLD, exactly as at the
         * release doors (rd vms-28bd): snapshot under the resource lock,
         * compare under it, report AFTER it is dropped.
         */
        dlm_flips_snapshot_locked(res, &flips);
        try_grant_waiters(res);
        dlm_flips_keep_granted_locked(res, &flips);

        exec_unlock(&res->lock);
        dlm_flips_report(&flips);

        args.lk_status = lock->granted_mode;
        if (args.flags & LCK_M_VALBLK)
            memcpy(args.valblk, lock->valblk, LCK_VALBLK_SIZE);
        args.status = SS__NORMAL;
    } else {
        /* NOQUEUE is not consulted during a hang -- see vms_enq_core_ex. */
        if (!stalled && (args.flags & LCK_M_NOQUEUE)) {
            exec_unlock(&res->lock);
            args.status = SS__NOTQUEUED;
        } else {
            /* Move to waiting list, keep granted mode until converted */
            lock->requested_mode = args.lkmode;
            lock->waiting = 1;
            lock->quorum_stall = (uint8_t)(stalled ? 1 : 0);
            lock->grant_state = 0;
            exec_list_del(&lock->res_granted);
            exec_list_add_tail(&lock->res_waiting, &res->waiting);

            /* Check deadlock (not for a quorum-stalled convert: it waits on
             * the cluster's votes, which are in no wait-for graph). */
            if (!stalled && check_deadlock(lock, 0)) {
                /* Undo: move back to granted */
                exec_list_del(&lock->res_waiting);
                lock->waiting = 0;
                exec_list_add_tail(&lock->res_granted, &res->granted);
                exec_unlock(&res->lock);
                args.status = SS__DEADLOCK;
            } else {
                notify_blocking_asts(res, lock);
                exec_unlock(&res->lock);

                if (args.flags & LCK_M_SYNC) {
                    /* Synchronous convert: block until granted at the new
                     * mode, or a deadlock is detected. On deadlock the lock
                     * retains its original granted mode (VMS semantics --
                     * a failed convert does not lose the held lock). */
                    int wait_intr = 0;
                    int wait_st;

                    wait_st = enq_wait_sync(res, lock, &wait_intr);
                    if (wait_intr) {
                        /* A signal, not an answer: the convert is still queued
                         * and the lock still held at its old mode. */
                        lock_put(lock);
                        return -ERESTARTSYS;
                    }
                    if (wait_st == SS__DEADLOCK) {
                        exec_lock(&res->lock);
                        lock->requested_mode = lock->granted_mode;
                        lock->waiting = 0;
                        exec_list_add_tail(&lock->res_granted, &res->granted);
                        exec_unlock(&res->lock);
                        args.status = SS__DEADLOCK;
                    } else {
                        args.lk_status = lock->granted_mode;
                        if (args.flags & LCK_M_VALBLK)
                            memcpy(args.valblk, lock->valblk, LCK_VALBLK_SIZE);
                        args.status = SS__NORMAL;
                    }
                } else {
                    args.lk_status = lock->requested_mode;
                    args.status = SS__NORMAL;
                }
            }
        }
    }

    lock_put(lock);  /* drop lock_find_by_id reference */

out:
    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/*
 * vms_ioctl_getlki - Get lock information ($GETLKI equivalent)
 */
long vms_ioctl_getlki(struct vms_proc *proc, unsigned long arg)
{
    struct vms_getlki_args args;
    struct vms_lock_entry *lock;

    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;

    /*
     * ONE OBJECT (FC-P4.4). A cross-node request this node issued is a PROXY
     * LKB in the same lock-ID database as every other lock, so there is no
     * fall-through table any more: this lookup finds it, and the fields below
     * report the master's genuine answer -- the NL->EX flip driven by the remote
     * master is observable here exactly as a local grant is. An unset value
     * block reads as zeros (the LKB is zero-allocated and only a real grant
     * writes it), never a stale or fabricated one.
     */
    lock = lock_find_by_id(args.lkid);
    if (!lock) {
        args.status = SS__IVLOCKID;
        goto out;
    }

    args.granted_mode = lock->granted_mode;
    args.requested_mode = lock->waiting ? lock->requested_mode : lock->granted_mode;
    args.parent_id = lock->parent_id; /* the lock's PARENT lkid (vms-0dd), 0 if root */

    /* LKI$_PID (rd vms-6f2): the owning process's PID, from the LKB's own
     * PCB -- but only for a lock a process on THIS node took. A master copy
     * held for a remote holder (req_csid != 0) carries the delivering SCS
     * daemon in ->proc, which is not the owner, so it reports no local
     * holder rather than the daemon's PID. */
    if (lock->req_csid == 0 && lock->proc) {
        args.holder_pid = lock->proc->vms_pid;
        args.holder_local = 1;
    }

    if (lock->resource) {
        struct vms_lock_resource *res = lock->resource;
        struct vms_lock_entry *granted;
        uint32_t n = 0;

        /* THE NAME, COUNTED (rd vms-326): $GETLKI's LKI$_RESNAM is a counted
         * string, and a strscpy would hand back the 7-byte prefix of a
         * 26-byte RMS file-access lock name. */
        memset(args.resnam, 0, sizeof(args.resnam));
        memcpy(args.resnam, res->name, res->name_len);
        args.resnam_len = res->name_len;
        memcpy(args.valblk, lock->valblk, LCK_VALBLK_SIZE);

        /*
         * LKI$_GRANTCOUNT (vms-b71) -- the resource's granted-queue length,
         * counted the same way vms_ioctl_get_resmaster's n_granted is: a walk
         * of res->granted under res->lock, not a cached counter. Real lock
         * state, not a value plumbed in from the request that got here.
         */
        exec_lock(&res->lock);
        exec_list_for_each_entry(granted, &res->granted, res_granted)
            n++;
        exec_unlock(&res->lock);
        args.grant_count = n;
    } else {
        memset(args.resnam, 0, sizeof(args.resnam));
        args.resnam_len = 0u;
        memset(args.valblk, 0, LCK_VALBLK_SIZE);
        args.grant_count = 0;
    }

    args.status = SS__NORMAL;
    lock_put(lock);  /* drop lock_find_by_id reference */

out:
    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/*
 * vms_ioctl_get_resmaster - read a resource's DLM directory + mastering state
 * (vms-ci.5 DB). READ-ONLY: it reports which node is the directory for the
 * name, which node masters the resource (0 = not yet mastered), whether this
 * node is the master, and how many locks are granted. It does NOT create or
 * master a resource -- an unknown name returns found=0, master_csid=0 -- so a
 * test can call it before and after an $ENQ to prove the local-master path
 * actually mastered the resource, instead of asserting a hand-set structure.
 */
/*
 * vms_ioctl_dlm_member_depart - a member of this cluster has left.
 *
 * WHAT IT DOES NOW (FC-P4.3). The membership this node's directory resolves
 * over is the connection manager's CLUB, reached through the injected
 * `dir_resolve`/`dir_generation` ops -- so a departure does not need to be
 * mirrored into the lock engine at all: the transition that removes the member
 * invalidates the Lock Directory Weight Vector at Phase 1 and refills it at
 * Phase 2 (Davis p. 6-33), the generation changes, and every cached
 * res->dir_csid is re-resolved by construction. The static insmod membership
 * vector this ioctl used to mutate (dlm_member_csids / dlm_member_departed) is
 * GONE with it.
 *
 * What is still this facility's own business is the LOCK STATE the departure
 * orphans, and that is what remains here: a resource MASTERED on the departed
 * node loses its master (it re-masters on first use), cached directory answers
 * are dropped eagerly rather than waiting for the next generation check, and a
 * proxy LKB still pending at the departed master is ended honestly rather than
 * left asleep forever. Reconstructing the locks themselves is the rebuild
 * (FC-P5.5), not this.
 *
 * `members_live` is reported as 0: the number of live members is the connection
 * manager's fact, not this engine's, and answering with a count the lock
 * manager no longer holds would be exactly the mirrored-membership fabrication
 * FC-P3.9 deleted. `found` reports whether the departed CSID actually mastered
 * anything here -- a real observation, not a lookup in a configured list.
 */

/*
 * dlm_proxies_master_departed - end the waits that the departed node was the
 * only possible answer to (FC-P4.4). Caller holds res->lock.
 *
 * A proxy LKB PENDING at a master that has left the cluster can never be
 * granted by that master. Rather than leave the requester asleep forever, the
 * executive completes the request with SS$_UNSUPPORTED -- honest: this node
 * cannot serve it, and re-driving it at the tree's new master is the rebuild's
 * job (FC-P5.5), which does not exist yet. A proxy already GRANTED is left
 * alone: it is a real lock the survivors must describe to the new master
 * (Davis p. 6-53), not something to throw away here.
 */
static void dlm_proxies_master_departed(struct vms_lock_resource *res,
                                        uint32_t departed_csid)
{
    struct vms_lock_entry *p;

    if (departed_csid == 0)
        return;
    exec_list_for_each_entry(p, &res->proxies, res_proxy) {
        if (p->master_csid != departed_csid)
            continue;
        if (!p->waiting || p->grant_state != 0)
            continue;                  /* granted: preserved for the rebuild */
        /* rd vms-1b68: a waiter the master ACKNOWLEDGED is a lock in its
         * queue -- preserved for the rebuild, which re-sends it (rd
         * vms-0db) and ends it if no record of it is answered
         * (vms_lock_dlm_rebuild_fail_unsent). */
        if (dlm_proxy_survives_locked(p)) {
            vms_dlm_rebuild_hold = 1;
            continue;
        }
        p->grant_state = SS__UNSUPPORTED;
        exec_cv_broadcast(&p->wait_wq);
    }
}

/*
 * dlm_find_lock_of_csid - the FIRST master-side LKB this node holds for `csid`,
 * named by the two handles a release needs. Returns 1 when one was found.
 *
 * A snapshot, deliberately: the release itself must run with no lock of ours
 * held (it takes the resource hash lock), so this reads the two ids under the
 * locks that make them coherent and lets go.
 *
 * `proxy` LKBs are skipped. A proxy is this node's own image of a lock SOMEBODY
 * ELSE masters; it is not a lock held for the departed system and its fate is
 * dlm_proxies_master_departed's business.
 */
static int dlm_find_lock_of_csid(uint32_t csid, uint32_t *master_lkid,
                                 uint32_t *req_lkid)
{
    struct vms_lock_resource *res;
    int bkt, found = 0;

    exec_lock(&vms_res_hash_lock);
    exec_hash_for_each(vms_res_hash, bkt, res, hash_node) {
        struct vms_lock_entry *l;

        exec_lock(&res->lock);
        exec_list_for_each_entry(l, &res->granted, res_granted) {
            if (l->proxy || l->req_csid != csid)
                continue;
            *master_lkid = l->lkid;
            *req_lkid = l->req_lkid;
            found = 1;
            break;
        }
        if (!found) {
            exec_list_for_each_entry(l, &res->waiting, res_waiting) {
                if (l->proxy || l->req_csid != csid)
                    continue;
                *master_lkid = l->lkid;
                *req_lkid = l->req_lkid;
                found = 1;
                break;
            }
        }
        exec_unlock(&res->lock);
        if (found)
            break;
    }
    exec_unlock(&vms_res_hash_lock);
    return found;
}

/*
 * vms_lock_dlm_release_csid_locks - ONE SYSTEM LEFT: release exactly the locks
 * this node holds FOR it (rd vms-4d3; vms-c27 binding condition 3).
 *
 * WHY THIS IS A RUNG OF ITS OWN AND WHY IT MATTERS HERE. Every master-side LKB
 * this node creates for a remote requester is OWNED by the delivery proc
 * (vms_dlm_master.h), so "the owner died" is a whole-cluster teardown and says
 * nothing about one member leaving. Without this sweep a departed system's locks
 * stay GRANTED on this master forever: the resource is wedged, and a waiter --
 * including the OVMX process that is supposed to take the workload over -- waits
 * for a holder that no longer exists. That is the evacuation gate's whole point.
 *
 * EVERY RELEASE GOES THROUGH THE ONE REAL RELEASE PATH. It builds the same
 * master-side DEQ request an inbound op-0x03 builds and calls the same
 * vms_lock_dlm_master_serve(), so the authorization (the LKB's own `req_csid`
 * tag, condition 2), the LVB rules and try_grant_waiters -- which is what GRANTS
 * the waiter -- are the shipping ones and not a second implementation. Nothing
 * is fabricated: a lock is released only because the lock database says this
 * node holds it for that CSID.
 *
 * Returns SS$_NORMAL; `*n_released` (optional) is how many really went.
 */
uint32_t vms_lock_dlm_release_csid_locks(uint32_t csid, uint32_t *n_released)
{
    uint32_t n = 0u;

    if (n_released != NULL)
        *n_released = 0u;
    if (csid == 0u)
        return SS__BADPARAM;

    for (;;) {
        struct vms_dlm_master_request r;
        struct vms_dlm_master_result out;
        uint32_t master_lkid = 0u, req_lkid = 0u;

        if (!dlm_find_lock_of_csid(csid, &master_lkid, &req_lkid))
            break;

        memset(&r, 0, sizeof(r));
        r.op = VMS_DLM_MREQ_DEQ;
        r.req_csid = csid;
        r.req_lkid = req_lkid;
        r.master_lkid = master_lkid;
        if (vms_lock_dlm_master_serve(&r, &out) != SS__NORMAL ||
            out.outcome != (uint8_t)VMS_DLM_MASTER_RELEASED) {
            /* The engine declined to release a lock it reported holding for
             * this CSID -- stop rather than spin. Nothing was released and
             * nothing is claimed. */
            break;
        }
        n++;
    }

    if (n_released != NULL)
        *n_released = n;
    return SS__NORMAL;
}

/*
 * The sweep itself, callable from kernel-core (vms_dlm_master.h): the DLM's
 * wire arm learns a departure as a DIRECT CALL from the connection manager, not
 * through an ioctl, so the ioctl below and the arm run the SAME code.
 */
void vms_lock_dlm_member_departed(uint32_t departed_csid, uint32_t *found)
{
    struct vms_lock_resource *res;
    int bkt;

    if (found != NULL)
        *found = 0u;

    exec_lock(&vms_res_hash_lock);

    /* Drop every cached directory answer: the vector the answers came from is
     * being rebuilt around this departure (p. 6-33). The generation check in
     * dir_resolve() would catch them anyway; clearing here makes the discard
     * immediate and keeps this path meaningful for a node whose connection
     * manager has not yet run the transition. A resource mastered ON the
     * departed node loses its master (re-master on first use); one mastered on
     * a survivor keeps it. */
    exec_hash_for_each(vms_res_hash, bkt, res, hash_node) {
        exec_lock(&res->lock);
        res->dir_valid = 0;
        res->dir_csid = 0;
        if (departed_csid != 0 && res->master_csid == departed_csid) {
            res->master_csid = 0;
            if (found != NULL)
                *found = 1u;
        }
        dlm_proxies_master_departed(res, departed_csid);
        exec_unlock(&res->lock);
    }

    exec_unlock(&vms_res_hash_lock);

    /* ... and the locks this node holds ON BEHALF OF the departed system are
     * released, which is what lets a waiter behind them run (rd vms-4d3). */
    (void)vms_lock_dlm_release_csid_locks(departed_csid, NULL);
}

/*
 * rd vms-8cb5: A STATE TRANSITION DISCARDS EVERY DIRECTORY ENTRY, SO NOTHING
 * THIS NODE TOLD A DIRECTORY BEFORE IT IS STILL HELD THERE.
 *
 * Phase 1 of every cluster state transition discards all directory information
 * cluster-wide (Davis p. 7-40/7-41, p. 6-33), and each MASTER re-registers its
 * resources at their directory nodes with op-0x0d rebuild records. A real V7.3
 * does exactly that toward OVMX (every 02/0d in the demo captures is VAXC's).
 * OVMX originates no op-0x0d, so after a transition the directory node holds NO
 * entry for a resource this node masters, however many lookups it answered
 * before.
 *
 * `dir_told_csid` is this node's record of "that directory holds my entry", and
 * it outlived the transition. When the resource's last lock went afterwards,
 * dlm_dir_remove_fill() found the vector still naming the same node and sent a
 * cat-0x02 op-0x04 removal for an entry the directory no longer had -- the
 * removal rd vms-c55 already established VMS never sends: the real VAX answered
 * cat-0x02 op-0x19 17 ms later and bugchecked LOCKMGRERR (V0.7-15 visitor
 * gate, c-first-legacy: OVMXA looked up RMS$ for file 80 on OVMXASYS at VAXC,
 * OVMXB's addition ran a full rebuild, OVMXA's removal followed -- the
 * captures are named in tests/lab/captures/vms-8cb5-transition-discards-
 * 20261103/).
 *
 * So the transition's start forgets every such record. A removal is sent again
 * only for an entry a directory is told about AFTER this point (a lookup it
 * answers 0xf9, or an adoption it names). Returns how many were forgotten.
 * Same lock order as vms_lock_dlm_member_departed().
 */
uint32_t vms_lock_dlm_directory_discarded(void)
{
    struct vms_lock_resource *res;
    uint32_t n = 0u;
    int bkt;

    exec_lock(&vms_res_hash_lock);
    exec_hash_for_each(vms_res_hash, bkt, res, hash_node) {
        exec_lock(&res->lock);
        if (res->dir_told_csid != 0u) {
            res->dir_told_csid = 0u;
            n++;
        }
        exec_unlock(&res->lock);
    }
    exec_unlock(&vms_res_hash_lock);
    return n;
}

/*
 * rd vms-fdeb: THE MASTER RE-REGISTERS ITS DIRECTORY ENTRIES (op-0x0d).
 *
 * After the transition above discarded every entry, each master tells the
 * directory node of every ROOT resource it masters (Davis pp. 7-40..7-42; a
 * real V7.3 does it after the coordinator's release 4 -- vms_dlm_rm_fsm.h has
 * the measurement). These two are the engine's half: which resource is owed a
 * record next, and recording that a directory answered one.
 *
 * Owed = a root this node masters, with a name and a known (or computable)
 * hash, whose directory node by the vector in force is ANOTHER member, and
 * which no directory has been told of since the discard (dir_told_csid 0).
 * `vms_lock_dlm_dirreg_told` takes exactly that predicate minus "not told", so
 * a resource it refuses is one `next` no longer yields either -- the walk
 * cannot hand the same resource out twice.
 */
static int dlm_dirreg_owed(struct vms_lock_resource *res, uint32_t *dir_out)
{
    struct vms_dlm_requester_ops ops = dlm_req_ops_get();
    uint32_t dir = 0u;

    if (res->parent != NULL || res->name_len == 0u ||
        !res_name_len_ok(res->name_len))
        return 0;
    if (res->master_csid == 0u || res->master_csid != vms_local_csid)
        return 0;
    if (ops.dir_resolve == NULL)
        return 0;
    if (dir_hash_for_routing(res) != SS__NORMAL || !res->hash_known)
        return 0;
    if (ops.dir_resolve(ops.ctx, res->dir_hash, &dir) != SS__NORMAL)
        return 0;
    if (dir == 0u || dir == vms_local_csid)
        return 0;   /* this node directs it: nothing goes on the wire */
    *dir_out = dir;
    return 1;
}

int vms_lock_dlm_dirreg_next(const struct vms_dlm_adopt_tree *skip,
                             uint32_t n_skip, struct vms_dlm_adopt_tree *out,
                             uint32_t *hash_out, uint32_t *dir_out)
{
    struct vms_lock_resource *res;
    int bkt, found = 0;
    uint32_t dir = 0u;

    if (out == NULL || hash_out == NULL || dir_out == NULL)
        return 0;
    memset(out, 0, sizeof(*out));
    exec_lock(&vms_res_hash_lock);
    exec_hash_for_each(vms_res_hash, bkt, res, hash_node) {
        if (res->parent != NULL || dlm_rebuild_skipped(res, skip, n_skip))
            continue;
        exec_lock(&res->lock);
        if (res->dir_told_csid == 0u && dlm_dirreg_owed(res, &dir) &&
            res->name_len <= sizeof(out->resnam)) {
            memcpy(out->resnam, res->name, res->name_len);
            out->resnam_len = (uint8_t)res->name_len;
            out->res_group = res->res_group;
            out->res_mode = res->res_mode;
            out->ident_valid = 1u;
            *hash_out = res->dir_hash;
            *dir_out = dir;
            found = 1;
        }
        exec_unlock(&res->lock);
        if (found)
            break;
    }
    exec_unlock(&vms_res_hash_lock);
    return found;
}

int vms_lock_dlm_dirreg_told(const struct vms_dlm_adopt_tree *id,
                             uint32_t dir_csid)
{
    struct res_key k;
    struct vms_lock_resource *res;
    uint32_t dir = 0u;
    int told = 0;

    if (id == NULL || dir_csid == 0u)
        return 0;
    k = res_key_counted(id->resnam, adopt_tree_name_len(id), id->res_group,
                        id->res_mode);
    if (!res_name_len_ok(k.name_len))
        return 0;
    exec_lock(&vms_res_hash_lock);
    res = resource_find_key(&k);
    if (res != NULL) {
        exec_lock(&res->lock);
        /* Only where the vector still names the node that answered. */
        if (dlm_dirreg_owed(res, &dir) && dir == dir_csid) {
            res->dir_told_csid = dir_csid;
            told = 1;
        }
        exec_unlock(&res->lock);
    }
    exec_unlock(&vms_res_hash_lock);
    return told;
}

/*
 * Clear the quorum-stall mark on every waiter of ONE resource. Caller holds
 * res->lock. Nothing else about the request changes: it keeps its place in the
 * FIFO, its requested mode, its value block and (for a convert) the mode it
 * still holds -- the stall is lifted, the request is not re-made.
 */
static void quorum_unstall_waiters(struct vms_lock_resource *res)
{
    struct vms_lock_entry *waiter;

    exec_list_for_each_entry(waiter, &res->waiting, res_waiting)
        waiter->quorum_stall = 0;
}

/*
 * vms_lock_quorum_resume - QUORUM IS BACK (FC-P8.1, rd vms-b6d; contract in
 * vms_dlm_quorum.h).
 *
 * The whole of the resume: lift the marks, then run the ORDINARY waiter pass on
 * each resource. There is no separate "ungrant/regrant" path and no saved
 * request to replay -- the stalled requests never left the waiting queue, so
 * what completes them is the same try_grant_waiters() a $DEQ uses, delivering
 * the same completion AST to an async waiter and the same wake to a synchronous
 * one. A request that was ALSO behind an incompatible holder simply stays
 * queued for that holder, which is correct: the hang is over, its wait is not.
 *
 * Called on the fork thread from the connection manager's regain edge, with the
 * same lock order vms_lock_dlm_member_departed() already uses (resource hash
 * outside, per-resource inside).
 */
void vms_lock_quorum_resume(void)
{
    struct vms_lock_resource *res;
    struct dlm_flips all, mine;
    int bkt;

    memset(&all, 0, sizeof(all));
    exec_lock(&vms_res_hash_lock);
    exec_hash_for_each(vms_res_hash, bkt, res, hash_node) {
        exec_lock(&res->lock);
        quorum_unstall_waiters(res);
        /* A cross-node request the hang was holding down is GRANTED by this
         * pass, and must be told (rd vms-28bd) -- the resume is a release of
         * strength like any other. Collected here, reported below: the report
         * may not run under the resource hash lock. */
        dlm_flips_snapshot_locked(res, &mine);
        try_grant_waiters(res);
        dlm_flips_keep_granted_locked(res, &mine);
        dlm_flips_append(&all, &mine);
        exec_unlock(&res->lock);
    }
    exec_unlock(&vms_res_hash_lock);
    dlm_flips_report(&all);
}

/*
 * vms_lock_dlm_rebuild_settle - THE REBUILD WINDOW CLOSED (rd vms-1b68;
 * contract in vms_dlm_adopt.h). Every survivor's record that was going to
 * arrive has arrived, so the waiters this node now masters -- its own promoted
 * ones and the queued locks other survivors re-sent -- are decided ONCE, by the
 * ordinary try_grant_waiters, and a cross-node waiter granted here is TOLD
 * through the same flip report a release uses (rd vms-28bd). Nothing happens
 * when no rebuild held a waiter, so a cluster with no queued locks sees no
 * change at all.
 */
uint32_t vms_lock_dlm_rebuild_settle(void)
{
    struct vms_lock_resource *res;
    struct dlm_flips all, mine;
    int bkt, hang;

    if (vms_dlm_rebuild_hold == 0)
        return 0u;
    /* rd vms-5d6: a window that closes while quorum is LOST has not run the
     * rebuild -- the rebuild table waits the hang out (vms_dlm_rm_fsm.h
     * rb_quorum_hang) -- so the hold outlives it: a waiter this node is
     * later promoted to master by is decided by the settle of the window
     * that regains quorum, with every survivor's record in. Read before the
     * resource hash lock, as the grant decision reads it outside res->lock. */
    hang = quorum_hang_active();
    memset(&all, 0, sizeof(all));
    exec_lock(&vms_res_hash_lock);
    vms_dlm_rebuild_hold = hang ? 1 : 0;
    exec_hash_for_each(vms_res_hash, bkt, res, hash_node) {
        exec_lock(&res->lock);
        if (!exec_list_empty(&res->waiting)) {
            dlm_flips_snapshot_locked(res, &mine);
            try_grant_waiters(res);
            dlm_flips_keep_granted_locked(res, &mine);
            dlm_flips_append(&all, &mine);
        }
        exec_unlock(&res->lock);
    }
    exec_unlock(&vms_res_hash_lock);
    dlm_flips_report(&all);
    return 1u;
}

/*
 * vms_lock_dlm_rebuild_fail_unsent - END THE SURVIVORS NO RECORD CARRIED (rd
 * vms-1b68; contract in vms_dlm_adopt.h). Every waiting proxy of ours that
 * survived `t->old_master_csid`'s departure and STILL names it -- within the
 * tree `t` names, or anywhere when `t->ident_valid` is 0 -- is ended
 * SS$_UNSUPPORTED, exactly as the departure would have ended it before. A
 * re-homed survivor names its new master and is left alone. Up to `max` of the
 * ended lock ids go to `lkids` (so the requester FSM can drop their blocks);
 * the return is how many were ended.
 */
uint32_t vms_lock_dlm_rebuild_fail_unsent(const struct vms_dlm_adopt_tree *t,
                                          uint32_t *lkids, uint32_t max)
{
    struct vms_lock_resource *res, *root = NULL;
    uint32_t n = 0u;
    int bkt;

    if (t == NULL || t->old_master_csid == 0u)
        return 0u;
    exec_lock(&vms_res_hash_lock);
    if (t->ident_valid) {
        root = dlm_handover_root_locked(t);
        if (root == NULL) {
            exec_unlock(&vms_res_hash_lock);
            return 0u;
        }
    }
    exec_hash_for_each(vms_res_hash, bkt, res, hash_node) {
        struct vms_lock_entry *l;

        if (root != NULL && !dlm_res_within_tree(res, root))
            continue;
        exec_lock(&res->lock);
        exec_list_for_each_entry(l, &res->proxies, res_proxy) {
            if (l->master_csid != t->old_master_csid ||
                !dlm_proxy_survives_locked(l))
                continue;
            l->grant_state = SS__UNSUPPORTED;
            exec_cv_broadcast(&l->wait_wq);
            if (lkids != NULL && n < max)
                lkids[n] = l->lkid;
            n++;
        }
        exec_unlock(&res->lock);
    }
    exec_unlock(&vms_res_hash_lock);
    return n;
}

long vms_ioctl_dlm_member_depart(struct vms_proc *proc, unsigned long arg)
{
    struct vms_dlm_depart_args args;

    (void)proc;
    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;

    vms_lock_dlm_member_departed(args.departed_csid, &args.found);

    args.members_live = 0;   /* the CLUB's fact, not this engine's */
    args.status = SS__NORMAL;
    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/*
 * vms_ioctl_dlm_get_granted - $DLM granted-lock readback (rd vms-dca9, H10b).
 * Report the FIRST remote-held granted lock on a resource (req_csid != 0) -- its
 * holder CSID, the holder's OWN lock handle (req_lkid) and the granted mode -- so
 * a test can VALUE-VERIFY a rebuilt cross-node lock EQUALS the one the holder
 * really held pre-departure, not merely that n_granted rose. INV-6: reports the
 * REAL res->granted state; found=0 (fields 0) when no remote-held lock exists.
 */
long vms_ioctl_dlm_get_granted(struct vms_proc *proc, unsigned long arg)
{
    struct vms_dlm_granted_args args;
    struct vms_lock_resource *res;

    (void)proc;
    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;

    args.resnam[sizeof(args.resnam) - 1] = '\0';
    if (args.resnam[0] == '\0') {
        args.status = SS__BADPARAM;
        goto out;
    }

    exec_lock(&vms_res_hash_lock);
    res = resource_find_by_name_any(args.resnam);
    if (res) {
        struct vms_lock_entry *granted;
        uint32_t n = 0;

        exec_lock(&res->lock);
        exec_list_for_each_entry(granted, &res->granted, res_granted) {
            n++;
            /* First REMOTE-held granted lock (held FOR a peer, req_csid != 0) --
             * the rebuilt cross-node lock the H10b harness value-verifies. */
            if (granted->req_csid != 0 && args.found == 0) {
                args.found = 1;
                args.holder_csid = granted->req_csid;
                args.holder_req_lkid = granted->req_lkid;
                args.granted_mode = granted->granted_mode;
            }
        }
        args.n_granted = n;
        exec_unlock(&res->lock);
    }
    exec_unlock(&vms_res_hash_lock);

    args.status = SS__NORMAL;

out:
    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/*
 * vms_ioctl_dlm_enum_waits - $DLM pending-wait enumeration (rd vms-ec75, H11).
 * The HOME authority for distributed deadlock search: enumerate THIS node's
 * outstanding cross-node requests that are still PENDING (a PROXY LKB with
 * granted_mode == NL). Each names a resource this node waits on (resnam), the
 * node mastering it (master_csid), and this node's own requester-side handle for
 * the wait (req_lkid) -- one outgoing wait-for edge for the edge-chase.
 * INV-6: a READ of the REAL proxy LKBs the master's replies completed (FC-P4.4;
 * formerly the vms_dlm_origin list); count 0 when nothing is pending, never a
 * fabricated edge. Surfaces EXISTING executive state -- no wait-for graph is
 * stored or guessed.
 */
long vms_ioctl_dlm_enum_waits(struct vms_proc *proc, unsigned long arg)
{
    struct vms_dlm_enum_waits_args args;
    struct vms_lock_resource *res;
    int bkt;

    (void)proc;
    memset(&args, 0, sizeof(args));

    exec_lock(&vms_res_hash_lock);
    exec_hash_for_each(vms_res_hash, bkt, res, hash_node) {
        struct vms_lock_entry *p;

        exec_lock(&res->lock);
        exec_list_for_each_entry(p, &res->proxies, res_proxy) {
            if (p->granted_mode != LCK_K_NLMODE)
                continue;             /* pending (NL) waits only -- a granted
                                       * proxy is a HOLD, not a wait-for edge */
            args.total++;
            if (args.count < VMS_DLM_ENUM_WAITS_MAX) {
                struct vms_dlm_wait_ent *e = &args.ent[args.count];
                /* The name's counted bytes (rd vms-326). This entry carries
                 * no length cell -- the 48-byte layout is ABI-frozen -- so a
                 * reader that needs the count asks $GETLKI by req_lkid; what
                 * must not happen is the 7-byte prefix of a binary name
                 * appearing here as if it were the whole of it. */
                memset(e->resnam, 0, sizeof(e->resnam));
                memcpy(e->resnam, res->name, res->name_len);
                e->master_csid = p->master_csid;
                e->req_lkid = p->lkid;
                e->req_csid = p->req_csid;
                e->granted_mode = p->granted_mode;
                args.count++;
            }
        }
        exec_unlock(&res->lock);
    }
    exec_unlock(&vms_res_hash_lock);

    args.status = SS__NORMAL;
    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/*
 * vms_lock_dlm_xnode_dlksrch - the distributed deadlock search VICTIM leg (rd
 * vms-ec75, DLM rung H11). The SEARCH legs of the edge-chase are pure reads
 * orchestrated in scsd over the two readback ioctls (DLM_ENUM_WAITS home authority
 * + DLM_GET_GRANTED master authority); only the VICTIM leg mutates executive state,
 * so only it is dispatched here.
 *
 * When a probe closes a cycle, the detecting node names the GLOBAL-min victim
 * (req->req_csid, req->req_lkid) and sends this to the node that MASTERS the
 * victim's queued request. That master aborts it: find the queued cross-node waiter
 * (a res->waiting entry with req_csid == victim_csid && req_lkid == victim_lkid),
 * remove it, and complete it with SS$_DEADLOCK exactly as the local detector's
 * unwind does. IDEMPOTENT (design §3): a second VICTIM naming an already-aborted
 * request finds no waiter and is a no-op (status SS$_NORMAL, queued 0), so a
 * concurrent A- and B-initiated search that agree on the victim abort it once.
 *
 * INV-6: aborts a REAL queued waiter read off res->waiting; when none matches it
 * fabricates nothing (queued 0). Returns via req->status: SS$_DEADLOCK when a
 * waiter was aborted this call, SS$_NORMAL when none matched (idempotent no-op).
 */
static uint32_t vms_lock_dlm_xnode_dlksrch(struct vms_dlm_xnode_args *req)
{
    struct vms_lock_resource *res;
    struct vms_lock_entry *victim = NULL;
    struct vms_lock_resource *victim_res = NULL;
    uint32_t victim_csid = req->req_csid;
    uint32_t victim_lkid = req->req_lkid;
    int bkt;

    req->queued = 0;

    /* Only the VICTIM leg reaches the executive; a SEARCH leg dispatched here is a
     * scsd bug (SEARCH is read-only orchestration), refused honestly. */
    if (req->flags != VMS_DLM_DLK_VICTIM)
        return SS__BADPARAM;
    if (victim_lkid == 0)
        return SS__BADPARAM;

    /* Scan every resource's waiting queue for the named cross-node waiter. The
     * victim's request carries req_csid == victim_csid (its home node), so a match
     * is (req_csid,req_lkid)-exact -- a REAL queued lock, not a guess. */
    exec_lock(&vms_res_hash_lock);
    exec_hash_for_each(vms_res_hash, bkt, res, hash_node) {
        struct vms_lock_entry *w;
        exec_lock(&res->lock);
        exec_list_for_each_entry(w, &res->waiting, res_waiting) {
            if (w->waiting && w->req_csid == victim_csid &&
                w->req_lkid == victim_lkid) {
                /* Remove the victim from the waiting queue under res->lock. A
                 * waiter blocks nobody (only granted holders do), so its removal
                 * grants no one here: the cycle breaks when the victim's PROCESS
                 * releases the lock it HELD (application back-off, the VMS
                 * contract), not by this abort. goto exits BOTH the bucket and the
                 * chain loop of the nested exec_hash_for_each cleanly. */
                victim = w;
                victim_res = res;
                exec_list_del(&victim->res_waiting);
                victim->waiting = 0;
                exec_unlock(&res->lock);
                goto found;
            }
        }
        exec_unlock(&res->lock);
    }
found:
    exec_unlock(&vms_res_hash_lock);

    if (!victim)
        return SS__NORMAL;    /* idempotent: nothing to abort (already gone) */

    /* Detach the aborted request from its owning proc and free it -- the same
     * unwind the local detector runs when check_deadlock trips (vms_enq_core_ex). */
    if (victim->proc) {
        exec_lock(&victim->proc->lock_list_lock);
        exec_list_del(&victim->proc_list);
        victim->proc->lock_count--;
        exec_unlock(&victim->proc->lock_list_lock);
    }
    lock_remove_id(victim);
    resource_release(victim_res);
    lock_entry_free(victim);

    req->queued = 1;          /* aborted this call (distinct from the idempotent no-op) */
    return SS__DEADLOCK;
}

long vms_ioctl_get_resmaster(struct vms_proc *proc, unsigned long arg)
{
    struct vms_resmaster_args args;
    struct vms_lock_resource *res;

    (void)proc;

    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;

    args.resnam[31] = '\0';
    if (args.resnam[0] == '\0') {
        args.status = SS__BADPARAM;
        goto out;
    }

    args.local_csid = vms_local_csid;
    /*
     * dir_csid is the DIRECTORY NODE for this name, and it is now reported only
     * when the executive genuinely holds the two things it takes (FC-P4.3): the
     * cluster's own 16-bit hash for the name, learned from the wire, and an
     * authoritative Lock Directory Weight Vector. It is filled in the found
     * branch below from the resource's real resolution.
     *
     * 0 therefore means "not resolved" -- no cluster, no wire-learned hash, or
     * a vector under rebuild -- exactly as master_csid 0 means "unmastered".
     * The predecessor reported a value for EVERY name, because it computed one
     * (exec_jhash % a static vector); a value computed from an OVMX hash is not
     * the cluster's directory node, and reporting it as one is what a readback
     * must never do (INV-6).
     *
     * The one name-independent case is a node with NO cluster: there is no
     * other member, so this node is the directory for everything, and that is
     * reportable whether or not a resource block exists.
     */
    if (!dlm_directory_installed())
        args.dir_csid = vms_local_csid;

    /*
     * Master reporting is AUTHENTIC, not directory-deterministic (vms-1bba). The
     * DIRECTORY node for a name is a deterministic property of the name + the
     * membership vector (dir_csid above -- identical on every node given the same
     * vector). The MASTER is NOT: on VMS a resource is UNMASTERED until its first
     * $ENQ (master_csid 0, is_local_master 0), then mastered ON FIRST USE -- and
     * the master need not be the directory node. So report the REAL mastering
     * state: 0/unmastered until a lock block exists here, the genuine
     * res->master_csid once it does (set in the found branch below; master_csid
     * and is_local_master default to 0 from the memset at entry). This preserves
     * the authentic "unmastered until locked" invariant (test_kmod_resdir).
     *
     * The cross-node CONSISTENCY this DB rung proves does NOT live in a
     * synthesized master field: it lives in dir_csid (every node computes the
     * SAME directory for a name) and in the enqueue split (a node grants/masters
     * a resource iff it is the directory -- else SS$_UNSUPPORTED). Reporting
     * dir_csid AS the master for an unmastered resource would conflate "who the
     * directory says is responsible" with "who actually masters it yet", and
     * fabricate a master where VMS has none.
     */

    /* Read the resource block, if one exists, without creating it. */
    exec_lock(&vms_res_hash_lock);
    res = resource_find_by_name_any(args.resnam);
    if (res) {
        struct vms_lock_entry *granted;
        uint32_t n = 0;

        uint32_t dir = 0;

        exec_lock(&res->lock);
        args.found = 1;
        /*
         * A READBACK NEVER COUNTS AND NEVER SAYS (rd vms-b5b0): it asks the
         * same resolver the router asks, and an UNROUTABLE answer is reported
         * as "no directory" (dir_csid 0), exactly as it was when the resolver
         * returned a status. Passing no `why_no_vector` is what keeps a
         * diagnostic read out of the fallback counters.
         */
        if (dir_resolve(res, &dir, NULL) != DLM_DIR_UNROUTABLE)
            args.dir_csid = (dir != 0) ? dir : vms_local_csid;
        /* The SAME "is that node us?" test the router applies (vms-151), so a
         * readback taken after this node learned its cluster identity names the
         * master this node's next $ENQ will actually route to -- rather than
         * the placeholder the record was stamped with before the cluster
         * existed, which would read as "somebody else masters it". */
        args.is_local_master =
            (res->master_csid != 0 && dlm_master_is_us(res)) ? 1 : 0;
        args.master_csid = res->master_csid;
        exec_list_for_each_entry(granted, &res->granted, res_granted) {
            n++;
            /*
             * Report the identity a REMOTE-held grant is held for (the first
             * one, if several). A local grant carries req_csid==0 and is
             * skipped, so remote_holder_csid stays 0 when every holder is
             * local. This is the held-lock proof the cross-node grant
             * (vms-e8f1) is verified by: after a peer's $ENQ, the master's DB
             * genuinely shows a lock held FOR that peer's CSID.
             */
            if (granted->req_csid != 0 && args.remote_holder_csid == 0)
                args.remote_holder_csid = granted->req_csid;
        }
        args.n_granted = n;
        exec_unlock(&res->lock);
    }
    exec_unlock(&vms_res_hash_lock);

    args.status = SS__NORMAL;

out:
    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/*
 * vms_lock_dlm_xnode_deq - the cross-node DLM RELEASE ($DEQ) on the master
 * (DLM epic vms-7fa rung 3, vms-904c).
 *
 * A peer's $DEQ arrived over SCS: release the master's lock record identified by
 * req->master_lkid, held FOR the releasing node (req->req_csid). Cross-node
 * AUTHORIZATION is by cluster identity, NOT local proc: a node may release only a
 * lock the master holds for THAT node's CSID -- a local lock (req_csid == 0) or a
 * lock held for a different CSID is refused SS$_IVLOCKID. Releasing runs
 * try_grant_waiters, so a request queued behind this holder (the contention case)
 * GRANTS now -- the block-then-grant flip, driven by a real release, never faked.
 */
static uint32_t vms_lock_dlm_xnode_deq(struct vms_dlm_xnode_args *req)
{
    struct vms_lock_entry *lock;
    struct vms_lock_resource *res;

    lock = lock_find_by_id(req->master_lkid);   /* takes a reference */
    if (!lock)
        return SS__IVLOCKID;
    if (lock->proxy || lock->req_csid == 0 || lock->req_csid != req->req_csid) {
        /* Not a cross-node lock, not held for the releasing node, or a PROXY
         * LKB -- this node's own requester-side image of a lock some OTHER node
         * masters, which no peer may release through the master path (FC-P4.4). */
        lock_put(lock);
        return SS__IVLOCKID;
    }

    res = lock->resource;

    exec_lock(&res->lock);
    /*
     * LVB replication, cross-node WRITE (rd vms-d81, rung 6). A remote holder
     * that wrote the value block on convert/$DEQ (LCK_M_VALBLK) sends the new
     * 16 bytes on the $DEQ frame; scsd marshals them into req->valblk. When the
     * releaser set the flag and is not a waiter, replicate that WIRE value into
     * the MASTER resource so a subsequent $ENQ on this (the mastering) node
     * reads the updated LVB -- "node A writes the LVB, node B reads it". This is
     * req->valblk, NOT lock->valblk: the master lock's stored block is stale;
     * the fresh value lives on the $DEQ request. Mirrors the single-node
     * writeback in vms_deq_core, keyed on the releaser's write intent. (The
     * symmetric case -- a client READING the master's LVB back over the wire on
     * a cross-node $ENQ -- is a later rung: it needs the GRANT reply to carry
     * the LVB and the requester's origin record to surface it.)
     */
    /* rd vms-d63: only a holder at a WRITE mode writes, whatever its frame
     * said -- the master's own LKB is what knows the mode, and a peer's NL
     * or CR lock must not overwrite a block it was never entitled to set. */
    if ((req->flags & LCK_M_VALBLK) && !lock->waiting &&
        lock->granted_mode >= LCK_K_PWMODE)
        memcpy(res->valblk, req->valblk, LCK_VALBLK_SIZE);
    lock_unlink_from_res(lock);

    /*
     * Deferred-GRANT discovery (vms-6ca, DLM epic vms-7fa rung H5). Snapshot the
     * FIRST cross-node waiter (held FOR a remote CSID) BEFORE the release, so
     * after try_grant_waiters we can tell whether THIS release flipped it from
     * queued to granted -- the block-then-grant transition the master must now
     * WIRE back to that requester as a deferred GRANT. We report the flipped
     * waiter's identity (its requester CSID + req_lkid + master lock handle +
     * granted mode) through the fields that are 0 on a DEQ, so the daemon that
     * delivered this $DEQ can transport the GRANT without a second round-trip.
     * First waiter only -- the same "first blocking holder" scope the contention
     * rung uses (vms-904c); several flipped waiters is a refinement. INV-6: this
     * REPORTS a grant the executive genuinely made; it fabricates nothing.
     */
    uint32_t pend_lkid = 0, pend_csid = 0, pend_req_lkid = 0;
    {
        struct vms_lock_entry *w;
        exec_list_for_each_entry(w, &res->waiting, res_waiting) {
            if (w->req_csid != 0) {
                pend_lkid = w->lkid;
                pend_csid = w->req_csid;
                pend_req_lkid = w->req_lkid;
                break;
            }
        }
    }

    /* The release grants any waiter now compatible -- the blocked cross-node
     * request flips from queued (grant_state 0) to granted (grant_state
     * SS$_NORMAL, granted_mode = requested). */
    try_grant_waiters(res);

    /* Did the snapshotted cross-node waiter just get granted? If so, name it in
     * the deferred-GRANT outputs (reusing the fields that are otherwise 0 on a
     * DEQ). We are still under res->lock, and the granted list is walked here. */
    req->queued = 0;
    req->blocking_csid = 0;
    req->blocking_master_lkid = 0;
    if (pend_lkid != 0) {
        struct vms_lock_entry *g;
        exec_list_for_each_entry(g, &res->granted, res_granted) {
            if (g->lkid == pend_lkid && !g->waiting &&
                g->grant_state == SS__NORMAL) {
                /* DEFERRED GRANT: this queued cross-node request is now granted. */
                req->queued = 1;                       /* "a waiter flipped"      */
                req->blocking_csid = pend_csid;        /* -> deferred-grant CSID  */
                req->blocking_master_lkid = g->lkid;   /* -> its master handle    */
                req->req_lkid = pend_req_lkid;         /* -> requester's handle   */
                req->lkmode = g->granted_mode;         /* -> the mode granted     */
                break;
            }
        }
        (void)pend_req_lkid;
    }
    exec_unlock(&res->lock);

    exec_lock(&lock->proc->lock_list_lock);
    exec_list_del(&lock->proc_list);
    if (lock->proc->lock_count > 0)
        lock->proc->lock_count--;
    exec_unlock(&lock->proc->lock_list_lock);

    lock_remove_id(lock);
    resource_release(res);
    lock_put(lock);  /* drop lock_find_by_id reference */
    lock_put(lock);  /* drop "exists in system" reference -- triggers free */
    return SS__NORMAL;
}

/*
 * dlm_proxy_reconstruct - create the proxy LKB a master's message names when
 * this node holds none (FC-P4.4).
 *
 * req_lkid is, by the protocol's own definition, a lock id of THIS node, so it
 * is inserted into the lock-ID database AT that id -- one keyspace, no side
 * table. The lock is owned by no local process (proc NULL): it is the NODE's
 * record of a lock the cluster holds for it, so no process rundown may take it
 * away. Every field comes from the master's message.
 *
 * Returns the new proxy (no extra reference; it lives on res->proxies) or NULL
 * when the id is already in use or the resource/lock cannot be made.
 */
static struct vms_lock_entry *dlm_proxy_reconstruct(struct vms_dlm_xnode_args *req)
{
    struct vms_lock_resource *res;
    struct vms_lock_entry *lock;
    struct vms_enq_args a;

    {
        struct res_key k = xnode_res_key(req);

        res = resource_find_or_create_key(&k);   /* +1 ref, held by the proxy */
    }
    if (!res)
        return NULL;

    memset(&a, 0, sizeof(a));
    a.lkmode = (req->lkmode > LCK_K_NLMODE) ? req->lkmode : LCK_K_NLMODE;

    lock = dlm_proxy_alloc(NULL, res, &a, req->req_lkid);
    if (!lock) {
        resource_release(res);
        return NULL;
    }
    /* The identity the MASTER addressed this request to. It is the CSID the
     * cluster knows us by, supplied by the cluster itself -- which is what a
     * later wait-for enumeration (DLM_ENUM_WAITS) must report, not a
     * locally-assumed one. Falls back to the executive's own CSID when the
     * message did not name it. */
    if (req->req_csid != 0)
        lock->req_csid = req->req_csid;
    dlm_proxy_link(NULL, res, lock);
    return lock;
}

/*
 * vms_lock_dlm_xnode_grant_recv - the REQUESTER-SIDE GRANT RECEIVE (vms-6ca, DLM
 * epic vms-7fa rung H5; retargeted onto the PROXY LKB by FC-P4.4).
 *
 * A GRANT / queued-reply message the MASTER sent back in answer to a cross-node
 * $ENQ THIS node issued lands here and completes the PROXY LKB that represents
 * the request -- so the request's status is genuine executive state, not a
 * per-process userspace flag (INV-6). The proxy's granted mode is set ONLY from
 * what the master genuinely sent:
 *   - a queued-reply carries lkmode == NL  -> the proxy stays PENDING
 *     (granted_mode NL): the requester genuinely sees "blocked", from the
 *     master's real waiting-queue decision transported over the wire.
 *   - a deferred GRANT carries lkmode == the granted mode (e.g. EX) and
 *     status SS$_NORMAL -> the proxy flips NL -> EX and any $ENQW asleep on it
 *     WAKES. THIS is the status flip observed on the REQUESTER node, driven by
 *     the master's real release.
 *
 * IDEMPOTENT BY CONSTRUCTION (D-DLM-5). The (req_csid, req_lkid) key IS the
 * lock-ID database: a retransmitted GRANT finds the SAME proxy and re-records
 * the same values -- it can never mint a second lock under one handle. And it
 * can never turn a lock this node MASTERS into a proxy: an id naming a
 * non-proxy lock is refused SS$_IVLOCKID.
 *
 * VMS_DLM_LKID_UNSET (the fc8540ae cluster-crasher): a GRANT that claims a
 * granted mode while carrying NO master handle is REFUSED. Recording a
 * placeholder handle is how a completion later put a fabricated lock id on the
 * wire, and a real VAX bugchecked (INVLOCKID) over exactly that.
 */
static uint32_t vms_lock_dlm_xnode_grant_recv(struct vms_dlm_xnode_args *req)
{
    /* The ioctl door (VMS_IOCTL_DLM_XNODE): its message carries no outcome of
     * its own, so a queued-reply is spelled lkmode == NL, as documented above. */
    /* This door's message carries no sequence: a block it grants is one
     * this node holds no sequence for. */
    return dlm_xnode_grant_apply(req, req->lkmode > LCK_K_NLMODE,
                                 DLM_GRANT_SEQ_NONE, 0u);
}

/*
 * dlm_xnode_grant_apply - the body of both grant doors. `granted` is the
 * CALLER's statement of what the master said: 1 = it granted the request (at
 * the mode the request asked for, which may be NL), 0 = it queued it. The mode
 * says WHICH mode was granted; it never decides WHETHER (rd vms-3ea).
 */
static uint32_t dlm_xnode_grant_apply(struct vms_dlm_xnode_args *req,
                                      int granted, enum dlm_grant_seq seq_how,
                                      uint32_t valblk_seq)
{
    struct vms_lock_entry *lock;
    struct vms_lock_resource *res;
    int created = 0;

    if (req->req_lkid == 0)
        return SS__BADPARAM;   /* a GRANT must name the requester's own handle */
    if (granted && req->master_lkid == VMS_DLM_LKID_UNSET)
        return SS__BADPARAM;   /* a grant with no master handle is not a grant */

    lock = lock_find_by_id(req->req_lkid);
    if (lock != NULL && !lock->proxy) {
        lock_put(lock);
        return SS__IVLOCKID;   /* names one of OUR locks, not one of our proxies */
    }
    if (lock == NULL) {
        if (xnode_name_len(req) == 0u)
            return SS__BADPARAM;
        lock = dlm_proxy_reconstruct(req);
        if (lock == NULL)
            return SS__INSFMEM;
        created = 1;
    }
    res = lock->resource;

    exec_lock(&res->lock);

    /* Record what the MASTER genuinely reported: its handle for the lock, its
     * CSID, and the mode it says the request is granted at. */
    if (req->master_lkid != VMS_DLM_LKID_UNSET)
        lock->master_lkid = req->master_lkid;
    if (req->master_csid != 0) {
        lock->master_csid = req->master_csid;
        /*
         * The cluster has told us who masters this tree. Storing it on the RSB
         * is what sends the NEXT $ENQ straight to the master instead of back
         * through the directory node (Davis p. 6-32: one lookup per tree while
         * this node holds a lock in it). It is a value the CLUSTER returned --
         * never one this node computed (Rule 8).
         */
        if (res->master_csid != vms_local_csid)
            res->master_csid = req->master_csid;
    }
    if (granted)
        lock->requested_mode = req->lkmode;
    lock->granted_mode = req->lkmode;   /* NL on a queued-reply; the mode on a grant */

    /*
     * LVB read crossing (rd vms-eeb, rung H9). A real GRANT (a non-NL granted
     * mode) carries the master's resource value block; store it ON THE PROXY so
     * GETLKI(req_lkid) surfaces it to the requester's $ENQ caller -- the mirror
     * of the write crossing (vms-d81). A queued-reply (NL) delivers no LVB and
     * writes none, so an ungranted proxy reports zeros honestly rather than a
     * stale block. The bytes are the master's real res->valblk transported over
     * SCS, never fabricated (INV-6).
     */
    if (granted) {
        memcpy(lock->valblk, req->valblk, LCK_VALBLK_SIZE);
        /*
         * ...WITH ITS SEQUENCE (rd vms-8159): the pair the master delivered,
         * which a survivor's op-0x08 record relays after that master leaves
         * (RA1b VAX3's RMT1 record: RMLVB-0123456789 at 1, the master's LVB
         * as SDA read it). A grant that carried no block keeps the pair; a
         * block granted with no sequence leaves none, never a made-up one.
         */
        if (seq_how == DLM_GRANT_SEQ_SET)
            lock->valblk_seq = valblk_seq;
        else if (seq_how == DLM_GRANT_SEQ_NONE)
            lock->valblk_seq = 0u;
    }

    /*
     * BLKAST WIRE (rung H6, vms-76d). When this GRANT establishes the proxy as a
     * HOLDER (a real granted mode) AND the holder registered a blocking-AST
     * routine, remember it so a BLKAST the master later sends can fire a genuine
     * user-mode AST. Recorded ONLY from what the holder supplied on its own $ENQ
     * (req->blkastadr) -- never fabricated. A queued-reply (NL), or a GRANT with
     * no blkastadr, leaves the proxy with no blocking AST, so a later BLKAST
     * honestly declines rather than inventing a delivery (INV-6).
     */
    if (req->blkastadr != 0 && granted) {
        lock->blkastadr = req->blkastadr;
        lock->blkastprm = req->blkastprm;
    }

    /*
     * WAKE THE REQUESTER. A granted proxy is no longer pending, so a $ENQW
     * asleep in enq_wait_sync on this very LKB is woken here -- under res->lock,
     * the same discipline try_grant_waiters uses, which is what makes the wait
     * lost-wakeup-free. A queued-reply leaves it pending and wakes nobody.
     */
    if (granted) {
        lock->waiting = 0;
        lock->grant_state = SS__NORMAL;
        queue_completion_ast(lock);      /* async $ENQ: the completion AST */
        exec_cv_broadcast(&lock->wait_wq);
    }
    exec_unlock(&res->lock);

    if (!created)
        lock_put(lock);   /* drop the lock_find_by_id reference */
    return SS__NORMAL;
}

/*
 * vms_lock_dlm_xnode_blkast_recv - the HOLDER-SIDE BLOCKING-AST DELIVERY (rung H6,
 * vms-76d; retargeted onto the PROXY LKB by FC-P4.4). The symmetric mirror of
 * vms_lock_dlm_xnode_grant_recv: a BLKAST the MASTER sent -- because a conflicting
 * request queued behind this node's granted lock -- lands here and FIRES the
 * holder's blocking AST for real.
 *
 * The object is the PROXY LKB the GRANT receive established (named by the
 * holder's own lock id, which the BLKAST frame carries as req_lkid). If it
 * exists and the holder registered a blocking-AST routine on its own $ENQ, a
 * REAL user-mode AST is queued -- the SAME mechanism notify_blocking_asts and
 * queue_completion_ast use -- so the holder genuinely receives the blocking AST
 * (drainable via VMS_IOCTL_DELIVERAST), not a log line. It goes to the process
 * that OWNS the proxy when one does; a proxy the cluster reconstructed has no
 * owner, so it goes to the delivering context, as before.
 *
 * Returns SS$_NORMAL and sets req->blkast_delivered=1 when an AST was genuinely
 * queued. Returns SS$_UNSUPPORTED (never faked) when the handle names no proxy of
 * ours, or that proxy carries no blocking-AST routine -- honest, per INV-6.
 */
static uint32_t vms_lock_dlm_xnode_blkast_recv(struct vms_proc *proc,
                                               struct vms_dlm_xnode_args *req)
{
    struct vms_lock_entry *lock;
    struct vms_lock_resource *res;
    struct vms_ast_entry *ast;
    struct vms_ast_state *ast_state;
    struct vms_proc *target;
    uint64_t blkastadr, blkastprm;

    if (req->req_lkid == 0)
        return SS__BADPARAM;   /* a BLKAST must name the holder's own handle */
    /*
     * `proc` MAY be NULL (FC-P4.6). The ioctl path always has one, but the
     * cluster's own receive context is not a process -- so the delivery target
     * is resolved below from the PROXY's owner, and a proxy with no owner is an
     * honest SS$_UNSUPPORTED rather than a BADPARAM about a caller that did
     * nothing wrong.
     */

    lock = dlm_proxy_find(req->req_lkid);
    if (lock == NULL)
        return SS__UNSUPPORTED;   /* no proxy of ours by that handle -- honest */

    res = lock->resource;
    exec_lock(&res->lock);
    blkastadr = lock->blkastadr;
    blkastprm = lock->blkastprm;
    target = lock->proc ? lock->proc : proc;
    if (blkastadr != 0 && target != NULL)
        lock->blkast_count++;     /* a REAL delivery, counted */
    exec_unlock(&res->lock);
    lock_put(lock);

    if (blkastadr == 0)
        return SS__UNSUPPORTED;   /* the holder registered none -- never faked */
    if (target == NULL)
        return SS__UNSUPPORTED;   /* nobody to deliver to -- never faked */

    /* Queue a REAL user-mode blocking AST to the holder. Mirrors
     * notify_blocking_asts: astprm is the holder's own request handle (VMS delivers
     * the lock id as the blocking AST parameter unless the holder supplied one). */
    ast = exec_zalloc_atomic(sizeof(*ast));
    if (ast == NULL)
        return SS__INSFMEM;
    ast->astadr = blkastadr;
    ast->astprm = blkastprm ? blkastprm : (uint64_t)req->req_lkid;
    ast->acmode = PSL_C_USER;

    ast_state = &target->ast[PSL_C_USER];
    exec_lock(&ast_state->lock);
    if (ast_state->count < VMS_AST_MAX_PER_MODE) {
        exec_list_add_tail(&ast->list, &ast_state->pending);
        ast_state->count++;
        exec_unlock(&ast_state->lock);
        vms_ast_notify_arrival(target);
    } else {
        exec_free(ast);
        exec_unlock(&ast_state->lock);
        return SS__INSFMEM;   /* queue full -- honest failure, no faked delivery */
    }

    req->blkast_delivered = 1;
    return SS__NORMAL;
}

/*
 * vms_lock_dlm_xnode_rebuild - remaster lock reconstruction (rd vms-dca9, rung
 * H10b). A surviving holder (req->req_csid) re-registers its cross-node lock on
 * THIS node -- the NEW master, after the old master gracefully departed and the
 * directory re-resolved the resource here. RECONSTRUCT the holder's EXACT prior
 * grant DIRECTLY into res->granted -- like vms_lock_dlm_xnode_deq manipulates the
 * queues directly, NOT through the enqueue/grant core: re-running the core would
 * re-derive a grant against this node's (empty) queue and lock_compatible rather
 * than preserve the holder's REAL pre-departure lock. The mode (req->lkmode), the
 * holder's identity (req->req_csid) and its own handle (req->req_lkid) are the
 * REAL values from the holder's own proxy LKB (it read them via GETLKI before
 * pushing this REBUILD), transported over SCS -- never a fabricated or defaulted
 * lock (INV-6). This node becomes the resource's master. Returns the new master's
 * handle for the rebuilt lock in req->master_lkid.
 */
static uint32_t vms_lock_dlm_xnode_rebuild(struct vms_proc *proc,
                                           struct vms_dlm_xnode_args *req)
{
    struct vms_lock_resource *res;
    struct vms_lock_entry *lock;

    /* A rebuild MUST name a real remote holder + its own handle + a grant mode;
     * a zero/NL rebuild would fabricate a lock, which INV-6 forbids. */
    if (req->req_csid == 0 || req->req_lkid == 0 || req->lkmode == LCK_K_NLMODE)
        return SS__BADPARAM;

    {
        struct res_key k = xnode_res_key(req);

        res = resource_find_or_create_key(&k);   /* +1 refcount, held by lock */
    }
    if (!res)
        return SS__INSFMEM;

    lock = exec_zalloc(sizeof(struct vms_lock_entry));
    if (!lock) {
        resource_release(res);
        return SS__INSFMEM;
    }

    lock->refcount = 1;
    lock->granted_mode = req->lkmode;      /* the mode the holder REALLY held */
    lock->requested_mode = req->lkmode;
    lock->resource = res;
    lock->proc = proc;                     /* the delivering (scsd) proc */
    lock->waiting = 0;
    exec_cv_init(&lock->wait_wq);
    lock->req_csid = req->req_csid;        /* held FOR this remote holder */
    lock->req_lkid = req->req_lkid;        /* the holder's OWN handle */
    lock_insert_id(lock);                  /* a fresh local lkid on the new master */

    exec_lock(&res->lock);
    res->master_csid = vms_local_csid;     /* this node is now the master */
    exec_list_add_tail(&lock->res_granted, &res->granted);
    exec_unlock(&res->lock);

    req->master_lkid = lock->lkid;
    return SS__NORMAL;
}

/*
 * vms_lock_dlm_xnode_enq_idempotent - RETRANSMIT IDEMPOTENCY at the master
 * (D-DLM-5; the anti-storm property, salvaged from feat/coord-rebuild-completion
 * and extended to the waiting queue by FC-P4.4).
 *
 * A cluster member that has not seen a STABLE granted lock re-sends the same
 * request. Without this, every re-send ran the full enqueue core and minted a
 * FRESH master lock record, so the handle the master returned changed on each
 * reply (0x328 -> 0x329 -> 0x32a ...) and the requester could never correlate a
 * held lock: it re-requested forever. That is the measured ~35/sec storm on
 * LNM$CWLOGICALS and F11B$aSYSDSK1. A real VMS master is idempotent to a
 * retransmit: the SAME (req_csid, req_lkid) on the SAME resource gets the SAME
 * master handle every time, and the same answer.
 *
 * Both queues are matched, because both states are re-sent:
 *   GRANTED at a mode that covers the request -> the same handle, SS$_NORMAL.
 *   still WAITING at the same requested mode  -> the same handle, and the
 *      caller returns VMS_DLM_STS_QUEUED again. Minting a second waiter would
 *      double-queue one request, which is how a queue grows without bound.
 * An UP-CONVERSION (the existing grant is weaker than the request) is NOT a
 * retransmit -- it falls through to the core, which must process it for real.
 *
 * Returns 1 when an existing lock answers the retransmit (with *queued telling
 * the caller which status to return), 0 to run the core. Cross-node only (both
 * ids non-zero); a local $ENQ is never deduped here. INV-6: the handle returned
 * names a REAL lock record on this master's own queue -- never a fabricated or
 * defaulted grant. A PROXY LKB can never match: proxies are on neither queue.
 */
static int vms_lock_dlm_xnode_enq_idempotent(struct vms_dlm_xnode_args *req,
                                             int *queued)
{
    struct vms_lock_resource *res;
    struct vms_lock_entry *lock;
    int handled = 0;

    *queued = 0;
    if (req->req_csid == 0 || req->req_lkid == 0)
        return 0;   /* a local ENQ or an unidentified requester: never dedup */

    {
        struct res_key k = xnode_res_key(req);

        res = resource_find_or_create_key(&k);
    }
    if (!res)
        return 0;   /* let the core report SS$_INSFMEM honestly */

    exec_lock(&res->lock);
    exec_list_for_each_entry(lock, &res->granted, res_granted) {
        if (lock->req_csid == req->req_csid &&
            lock->req_lkid == req->req_lkid &&
            lock->granted_mode >= req->lkmode) {
            req->master_lkid = lock->lkid;          /* the SAME stable handle */
            req->master_csid = vms_local_csid;
            memcpy(req->valblk, res->valblk, LCK_VALBLK_SIZE);
            handled = 1;
            break;
        }
    }
    if (!handled) {
        exec_list_for_each_entry(lock, &res->waiting, res_waiting) {
            if (lock->req_csid == req->req_csid &&
                lock->req_lkid == req->req_lkid &&
                lock->requested_mode == req->lkmode) {
                req->master_lkid = lock->lkid;      /* the SAME stable handle */
                req->master_csid = vms_local_csid;
                handled = 1;
                *queued = 1;
                break;
            }
        }
    }
    exec_unlock(&res->lock);

    resource_release(res);
    return handled;
}

/*
 * THE INBOUND $ENQ, master side -- lifted out of the dispatch switch verbatim
 * (rd vms-14fd) so that the CONVERT op below can fall back to it without a
 * duplicate copy. Nothing in it changed: it is the same request-by-NAME path
 * the switch has always run for cat-0x02 op-0x01.
 */
static uint32_t dlm_xnode_enq(struct vms_proc *proc,
                              struct vms_dlm_xnode_args *req)
{
    struct vms_enq_args a;
    struct dlm_xnode_enq_out xn;
    int dup_queued = 0;

    /* A request that names a resource must actually name one. */
    if (xnode_name_len(req) == 0u)
        return SS__BADPARAM;

    /*
     * RETRANSMIT FIRST (D-DLM-5). A re-send of a request this master is
     * already serving gets the SAME handle and the SAME answer -- it never
     * mints a second lock. This is what stops the re-request storm.
     */
    if (vms_lock_dlm_xnode_enq_idempotent(req, &dup_queued)) {
        req->queued = dup_queued ? 1u : 0u;
        return dup_queued ? (uint32_t)VMS_DLM_STS_QUEUED : SS__NORMAL;
    }

    /*
     * Marshal the decoded cross-node $ENQ into the single-node lock manager
     * on this (the mastering) node, in CROSS-NODE mode (xn): the lock is held
     * FOR the remote requester's cluster identity (owner_csid), local deadlock
     * detection is skipped (distributed, rung 7), and a blocked request is
     * QUEUED -- not declined. NOQUEUE is honored from the wire flags; so is
     * VALBLK (the lock value block read crossing, rd vms-eeb -- see below);
     * LCK_M_SYNC is not (it must never block the delivery thread).
     */
    memset(&a, 0, sizeof(a));
    a.lkmode = req->lkmode;
    a.flags = req->flags & (LCK_M_NOQUEUE | LCK_M_VALBLK);
    /* The name AND its count, so the master keys the resource by the same
     * bytes the requester named (rd vms-326). */
    memcpy(a.resnam, req->resnam, sizeof(a.resnam));
    a.resnam_len = xnode_name_len(req);
    a.owner_csid = req->req_csid;   /* held FOR the remote requester */
    /*
     * LVB READ crossing (rd vms-eeb, rung H9). Carry the requester's inbound
     * value block into the single-node core: with LCK_M_VALBLK set and a zero
     * inbound block, vms_enq_core_ex's grant path READS the master's current
     * res->valblk back into a.valblk. That read-back is copied into the reply
     * below, so the GRANT the master sends over SCS carries its LVB to the
     * requester -- "node B reads the master's updated LVB on a cross-node
     * $ENQ", the mirror of vms-d81's write crossing.
     */
    memcpy(a.valblk, req->valblk, sizeof(a.valblk));

    memset(&xn, 0, sizeof(xn));
    xn.req_lkid = req->req_lkid;    /* stamp the master lock with the
                                     * requester's own handle (H5) */
    /* WHICH resource of that name the requester means: the identity its
     * own frame carried (rd vms-b5b0). Never the delivery process's. */
    xn.res_group = req->res_group;
    xn.res_mode = req->res_mode;
    /* The cross-node serve never sets LCK_M_SYNC (it must not block the
     * delivery thread), so there is no wait here to interrupt and the
     * core's return is 0 by construction (rd vms-f87). */
    (void)vms_enq_core_ex(proc, &a, &xn);

    /*
     * NOT THE MASTER -- the directory REDIRECT (rd vms-b96). The request
     * reached a node that does not master the tree. Two answers, both read
     * out of the resource block at the moment of the answer and neither
     * carried in from the request (INV-6):
     *
     *   VMS_DLM_STS_REDIRECT  we hold the tree's master, so master_csid IS
     *                         that node -- Davis p. 6-31 outcome 2, "the
     *                         master is X". The requester re-addresses, and
     *                         its own redirect budget bounds the exchange.
     *   SS$_UNSUPPORTED       we hold none, so we name nobody: master_csid 0.
     *
     * Either way nothing was granted, nothing was queued and this node holds
     * NO lock for the request, so master_lkid stays unset rather than echoing
     * a handle with no object behind it (the fc8540ae INVLOCKID rule). In
     * particular master_csid is NOT set to this node below: saying "I am the
     * master" about a tree this node does not master is the fabrication the
     * whole redirect exists to stop.
     */
    if (xn.not_master) {
        req->master_csid = xn.redirect_csid;
        req->master_lkid = VMS_DLM_LKID_UNSET;
        req->queued = 0;
        return a.status;
    }

    /* Hand the master's lock id back (the GRANT reply's master_lkid) and the
     * contention outputs. On a NOQUEUE decline a.lkid is 0. */
    req->master_lkid = a.lkid;
    /* Return the master's current value block to the requester (rd vms-eeb).
     * The GRANT reply builder in scsd copies this into the wire frame. */
    memcpy(req->valblk, a.valblk, sizeof(req->valblk));
    req->master_csid = vms_local_csid; /* this node mastered the request */
    req->queued = xn.queued ? 1u : 0u;
    req->blocking_csid = xn.blocking_csid;
    req->blocking_master_lkid = xn.blocking_master_lkid;
    req->blocking_req_lkid = xn.blocking_req_lkid; /* H6 BLKAST target handle */

    /* A queued request is a REAL lock on the waiting queue, not a grant. */
    if (xn.queued)
        return VMS_DLM_STS_QUEUED;
    return a.status;
}

/*
 * THE LOCK AN INBOUND CONVERT NAMES, and the right to convert it (rd vms-14fd).
 *
 * A cat-0x02 op-0x07 identifies an EXISTING lock by the handle THIS node
 * minted; the only lock it may convert is a master-side lock this node really
 * holds FOR the sending system, with the sender's own handle. Takes a
 * reference on success. The four refusals are the same shape
 * vms_lock_dlm_xnode_deq applies to a release, and for the same reason: a
 * proxy LKB, a local lock, or another system's lock is not the caller's to
 * change.
 */
static struct vms_lock_entry *dlm_xnode_convert_target(const struct vms_dlm_xnode_args *req)
{
    struct vms_lock_entry *lock;

    if (req->master_lkid == VMS_DLM_LKID_UNSET)
        return NULL;
    lock = lock_find_by_id(req->master_lkid);   /* takes a reference */
    if (lock == NULL)
        return NULL;
    if (lock->proxy || lock->resource == NULL || lock->req_csid == 0u ||
        lock->req_csid != req->req_csid ||
        (req->req_lkid != 0u && lock->req_lkid != req->req_lkid)) {
        lock_put(lock);
        return NULL;
    }
    return lock;
}

/* The cross-node holder that BLOCKS this conversion, if any -- the same "first
 * blocking remote holder" scope the ENQ path uses (vms-904c), read off the
 * granted queue. Caller holds res->lock. */
static void dlm_xnode_convert_blocker(struct vms_lock_resource *res,
                                      const struct vms_lock_entry *self,
                                      uint32_t want,
                                      struct vms_dlm_xnode_args *req)
{
    struct vms_lock_entry *g;

    exec_list_for_each_entry(g, &res->granted, res_granted) {
        if (g == self || g->req_csid == 0u)
            continue;
        if (compat[want][g->granted_mode])
            continue;
        req->blocking_csid = g->req_csid;
        req->blocking_master_lkid = g->lkid;
        req->blocking_req_lkid = g->req_lkid;
        return;
    }
}

/*
 * THE VALUE BLOCK ON A CROSS-NODE CONVERSION (rd vms-a3d, the same rule
 * vms_ioctl_convert applies locally). A holder at PW or EX converting to the
 * same or a LOWER mode with LCK$M_VALBLK WRITES its block to the resource;
 * every other conversion READS the resource's block and writes nothing. A read
 * that wrote would overwrite a real block with the reader's empty one.
 * Caller holds res->lock.
 */
static void dlm_xnode_convert_valblk(struct vms_lock_resource *res,
                                     struct vms_lock_entry *lock,
                                     const struct vms_dlm_xnode_args *req)
{
    if (!(req->flags & LCK_M_VALBLK))
        return;
    if (lock->granted_mode >= LCK_K_PWMODE && req->lkmode <= lock->granted_mode)
        memcpy(res->valblk, req->valblk, LCK_VALBLK_SIZE);
    memcpy(lock->valblk, res->valblk, LCK_VALBLK_SIZE);
}

/*
 * vms_lock_dlm_xnode_convert - A REMOTE HOLDER CONVERTS A LOCK THIS NODE
 * MASTERS (rd vms-14fd).
 *
 * WHY THIS EXISTS AND WHY IT IS NOT THE ENQ PATH. A convert was routed through
 * the inbound $ENQ path, which resolves its resource BY NAME at the top of the
 * tree. That is right for a root lock and WRONG for a sub-resource lock, which
 * is exactly what a remastered tree is full of: the by-name lookup cannot see a
 * parent, so it found (or created) a second, root-level resource of the
 * sub-resource's name and minted a SECOND lock on it. The holder would then
 * hold two handles for one lock and its conversion would not have happened --
 * and on a down-convert the waiters behind the real lock would never be
 * granted. A convert names a LOCK; this converts THAT lock, on ITS OWN
 * resource block, parent and all.
 *
 * Semantics are vms_ioctl_convert's, minus the two things a cross-node request
 * must not have: no LOCAL deadlock check (two locks held for two cluster
 * identities share the delivery proc, so the single-node detector would
 * false-positive -- the same exemption the inbound ENQ path takes) and no
 * synchronous wait (it must never block the delivery thread).
 *
 * `*handled` is 0 when the request names no lock of ours, and then the caller
 * runs the by-name path exactly as before -- a real VAX may convert a lock this
 * node does not hold, and that is not this function's case.
 */
static uint32_t vms_lock_dlm_xnode_convert(struct vms_dlm_xnode_args *req,
                                           int *handled)
{
    struct vms_lock_entry *lock;
    struct vms_lock_resource *res;
    struct dlm_flips flips;
    uint32_t status;
    int hang, stalled;

    memset(&flips, 0, sizeof(flips));
    *handled = 0;
    if (req->lkmode > LCK_K_EXMODE)
        return SS__BADPARAM;
    lock = dlm_xnode_convert_target(req);
    if (lock == NULL)
        return SS__IVLOCKID;
    *handled = 1;

    res = lock->resource;
    /* Asked before res->lock, for the reason vms_enq_core_ex states: the
     * answer belongs to the connection manager, not to this resource. */
    hang = quorum_hang_active();

    exec_lock(&res->lock);
    if (lock->waiting) {
        /* A conversion is already outstanding on this lock. VMS answers the
         * second one SS$_CANCELGRANT rather than queueing two. */
        exec_unlock(&res->lock);
        lock_put(lock);
        return SS__CANCELGRANT;
    }

    /* A quorum hang stalls an UP-conversion and only an up-conversion: giving
     * strength BACK must always be possible (FC-P8.1, as vms_ioctl_convert). */
    stalled = (hang && req->lkmode > lock->granted_mode);
    dlm_xnode_convert_valblk(res, lock, req);

    if (!stalled && lock_compatible(res, req->lkmode, lock)) {
        lock->granted_mode = req->lkmode;
        lock->requested_mode = req->lkmode;
        /* A DOWN-conversion frees strength: whoever was waiting behind this
         * holder may now be granted, and that is the whole point of the
         * evacuation path. ANOTHER system's queued request granted here must
         * be TOLD (rd vms-28bd): this answer carries the CONVERTER's outcome
         * and has nowhere to report a THIRD system's grant, so it goes out by
         * the same notification a local release uses. */
        dlm_flips_snapshot_locked(res, &flips);
        try_grant_waiters(res);
        dlm_flips_keep_granted_locked(res, &flips);
        req->queued = 0;
        status = SS__NORMAL;
    } else if (!stalled && (req->flags & LCK_M_NOQUEUE)) {
        status = SS__NOTQUEUED;
    } else {
        lock->requested_mode = req->lkmode;
        lock->waiting = 1;
        lock->quorum_stall = (uint8_t)(stalled ? 1 : 0);
        lock->grant_state = 0;
        exec_list_del(&lock->res_granted);
        exec_list_add_tail(&lock->res_waiting, &res->waiting);
        notify_blocking_asts(res, lock);
        dlm_xnode_convert_blocker(res, lock, req->lkmode, req);
        req->queued = 1;
        status = (uint32_t)VMS_DLM_STS_QUEUED;
    }
    /* The handle does not change across a conversion: it is the SAME lock, and
     * saying otherwise is how a holder loses track of what it holds. */
    req->master_lkid = lock->lkid;
    req->master_csid = vms_local_csid;
    memcpy(req->valblk, res->valblk, LCK_VALBLK_SIZE);
    exec_unlock(&res->lock);
    lock_put(lock);
    dlm_flips_report(&flips);   /* rd vms-28bd: no resource lock held */
    return status;
}


/*
 * vms_lock_dlm_xnode_dispatch - the cross-node DLM RECEIVE handler
 * (vms-94c transport; DLM epic vms-7fa).
 *
 * A DLM request that arrived over SCS from a REMOTE node (decoded by
 * a peer, marshalled through VMS_IOCTL_DLM_XNODE) is dispatched
 * HERE -- the point at which the kernel lock manager acts on a peer's behalf, as
 * the resource's master (membership is a stub-of-one, so this node is directory +
 * master for the name and grants/queues locally; that is the mastering node's
 * REAL lock state, never a fabrication).
 *
 * RUNG 2 -- THE FOUNDATION GRANT (vms-e8f1): a COMPATIBLE cross-node $ENQ grants
 * (SS$_NORMAL), the lock held FOR the remote requester's CSID (owner_csid), so
 * GET_RESMASTER reports remote_holder_csid == the peer.
 *
 * RUNG 3 -- CROSS-NODE CONTENTION / BLOCK-THEN-GRANT + BLKAST (vms-904c). The ENQ
 * scope-fence is LIFTED on exactly three things, implemented for real:
 *   - An INCOMPATIBLE cross-node $ENQ (no NOQUEUE) now QUEUES on the master's real
 *     waiting queue instead of declining. The dispatch returns VMS_DLM_STS_QUEUED
 *     (0, "no completion posted") -- NOT SS$_NORMAL, NOT SS$_NOTQUEUED -- with
 *     req->queued=1 and req->master_lkid the queued lock's handle. It NEVER blocks
 *     the delivery thread (async queue, no LCK_M_SYNC). A wire NOQUEUE still
 *     declines SS$_NOTQUEUED (honest).
 *   - The master FIRES the blocking-AST decision: when the queued request blocks a
 *     REMOTE holder, req->blocking_csid / req->blocking_master_lkid name the holder
 *     that must receive a BLKAST over SCS (the daemon transports it).
 *   - VMS_DLM_OP_DEQ is IMPLEMENTED (vms_lock_dlm_xnode_deq): a peer's release
 *     runs try_grant_waiters, so the blocked request GRANTS -- the block-then-grant
 *     flip, driven by a real $DEQ.
 *
 * RUNG H6 -- THE BLKAST WIRE (vms-76d). VMS_DLM_OP_GRANT (requester-side GRANT
 * receive, H5) and VMS_DLM_OP_BLKAST (holder-side blocking-AST delivery, H6) are
 * both IMPLEMENTED RECEIVE ops now: a GRANT completes the requester's origin record,
 * and a BLKAST fires the holder's blocking AST for real (a genuine user-mode AST on
 * the holder's process). The ENQ path additionally reports blocking_req_lkid -- the
 * blocking holder's requester-side handle -- so the daemon can address the BLKAST to
 * the holder node's origin record. INV-6: a BLKAST with no matching holder record or
 * no registered blocking-AST routine declines SS$_UNSUPPORTED, never a faked AST.
 *
 * THE DIRECTORY REDIRECT (rd vms-b96). An inbound ENQ for a tree this node does
 * NOT master is no longer a blind decline. When the executive holds the tree's
 * master CSID, the dispatch answers VMS_DLM_STS_REDIRECT with master_csid set to
 * that node -- Davis p. 6-31 outcome 2, the directory node's "the master is X".
 * When it holds none, SS$_UNSUPPORTED still, because the only other thing this
 * node could name is the DIRECTORY its own vector resolved, and a directory is
 * not a master (INV-6). Full reasoning at enq_inbound_not_master().
 *
 * NO LONGER FENCED (comment corrected, rd vms-1ee). This note used to say LVB
 * replication (vms-d81), resource-directory consistency (vms-1bba),
 * remastering (vms-6ee) and distributed deadlock detection (vms-ec75) were
 * answered SS$_UNSUPPORTED. They are not: the switch below implements ALL SIX
 * ops -- ENQ, GRANT, DEQ, BLKAST, REBUILD and DLKSRCH -- and there is no
 * SS$_UNSUPPORTED arm left in it. The rungs those items name are reachable in
 * the engine; what they still lack is a wire arm to reach the engine ACROSS
 * nodes (src/kernel-core/vms_dlm_scs.c, still absent).
 *
 * The request is VALIDATED so a malformed message is rejected (SS$_BADPARAM)
 * rather than silently dropped -- the same discipline vms_enq_core applies.
 * The lock-mode bound itself is NOT re-checked here: every op that reads
 * req->lkmode (ENQ, the only one) marshals it into vms_enq_core_ex, which
 * already refuses lkmode > LCK_K_EXMODE with SS$_BADPARAM (the same guard
 * vms_ioctl_convert applies to a local $CVT). A second copy of that bound
 * here was provably unreachable in isolation -- ops that never read lkmode
 * (DEQ/GRANT/BLKAST/REBUILD/DLKSRCH) never needed it either -- so it was
 * removed rather than kept as untested decoration (vms-e7d negctl: the
 * duplicate made 'dlm-xnode-mode-unvalidated' unable to observe its own
 * mutation, since the sibling check in vms_enq_core_ex caught it anyway).
 */
uint32_t vms_lock_dlm_xnode_dispatch(struct vms_proc *proc,
                                     struct vms_dlm_xnode_args *req)
{
    if (!req)
        return SS__BADPARAM;
    if (!proc)
        return SS__BADPARAM;
    /*
     * THE NAME'S COUNT IS VALIDATED ONCE, HERE (rd vms-326). A resource name
     * is 1..31 counted bytes and may contain NULs, so this dispatch bounds the
     * count the caller stated instead of forcing a NUL into the last byte --
     * which a 31-byte binary name would have had truncated.
     */
    if (req->resnam_len > VMS_RES_NAME_MAX)
        return SS__IVBUFLEN;

    /* Clean contention outputs on every path; the ENQ branch fills them. */
    req->queued = 0;
    req->blocking_csid = 0;
    req->blocking_master_lkid = 0;
    req->blocking_req_lkid = 0;   /* H6: the BLKAST target handle (ENQ fills it) */
    req->blkast_delivered = 0;    /* H6: 1 only when a BLKAST receive fires an AST */

    switch (req->op) {
    case VMS_DLM_OP_ENQ:
        return dlm_xnode_enq(proc, req);
    case VMS_DLM_OP_CONVERT: {
        /*
         * A REMOTE HOLDER CONVERTS A LOCK THIS NODE MASTERS (rd vms-14fd).
         * Converted IN PLACE when the handle names a lock this node really
         * holds for the sender -- which is the only way a SUB-RESOURCE lock
         * (every remastered tree is full of them) can be converted at all, see
         * vms_lock_dlm_xnode_convert. When it names none, the by-name path
         * runs exactly as it always has: a real VAX may convert a lock this
         * node does not hold, and the ENQ path is the honest answer to that.
         */
        int handled = 0;
        uint32_t st = vms_lock_dlm_xnode_convert(req, &handled);

        if (handled)
            return st;
        return dlm_xnode_enq(proc, req);
    }
    case VMS_DLM_OP_DEQ:
        /*
         * NO RESOURCE NAME IS REQUIRED HERE, AND THAT IS THE PROTOCOL'S OWN
         * SHAPE (rd vms-c72).
         *
         * A release is a LOCK-ID-ONLY message: the grounded op-0x03 frame
         * carries body[20:24] (the releaser's handle) and body[24:28] (ours)
         * and NO name at all -- the codec refuses to read one, because the
         * bytes a real $DEQ leaves at body[46:] belong to whatever last used
         * the buffer (vms_cluster_codec_dlm.h). vms_lock_dlm_xnode_deq below
         * identifies the lock by `master_lkid` and authorizes it by
         * `req_csid`, and never looks at `resnam`.
         *
         * The check that used to stand here therefore refused a well-formed
         * wire release for a field the operation does not use and the wire
         * does not carry; only the ioctl path (whose userspace caller happened
         * to have a name) ever satisfied it. The master seam's own validator
         * has always said so -- dlm_master_request_ok exempts a DEQ from the
         * name requirement -- and this makes the engine agree with it. The
         * ENQ and REBUILD branches keep their check: those frames DO carry a
         * name, and acting on one without it would be acting on no resource.
         */
        return vms_lock_dlm_xnode_deq(req);
    case VMS_DLM_OP_GRANT:
        /* REQUESTER-SIDE GRANT RECEIVE (vms-6ca, H5). A GRANT / queued-reply the
         * MASTER sent back for a cross-node $ENQ THIS node issued completes the
         * requester's origin record -- genuine executive state, the status flip
         * observed on the requester node. Was SS$_UNSUPPORTED. */
        return vms_lock_dlm_xnode_grant_recv(req);
    case VMS_DLM_OP_BLKAST:
        /* HOLDER-SIDE BLKAST RECEIVE (rung H6, vms-76d). A BLKAST the master sent
         * over SCS -- because a conflicting request queued behind this node's
         * granted lock -- FIRES the holder's blocking AST for real: a genuine
         * user-mode AST queued to the holder's process (drainable via
         * VMS_IOCTL_DELIVERAST), the symmetric mirror of the requester-side GRANT
         * RECEIVE. Was SS$_UNSUPPORTED (the wire was deferred at H5). Still
         * SS$_UNSUPPORTED, never faked, when there is no holder record for the
         * named handle or it registered no blocking-AST routine (INV-6). */
        return vms_lock_dlm_xnode_blkast_recv(proc, req);
    case VMS_DLM_OP_REBUILD:
        /* REMASTER LOCK REBUILD (rd vms-dca9, rung H10b). A surviving holder
         * re-registers its cross-node lock on THIS node -- the NEW master after
         * the old master gracefully departed and the directory re-resolved here.
         * Reconstruct the holder's REAL pre-departure grant DIRECTLY into
         * res->granted (never re-derive it through the enqueue/grant core). */
        if (xnode_name_len(req) == 0u)
            return SS__BADPARAM;
        return vms_lock_dlm_xnode_rebuild(proc, req);
    case VMS_DLM_OP_DLKSRCH:
        /* DISTRIBUTED DEADLOCK SEARCH, VICTIM leg (rd vms-ec75, rung H11). A probe
         * that closed a cross-node deadlock cycle named the global-min victim; this
         * node MASTERS the victim's queued request and aborts it, completing that
         * $ENQ with SS$_DEADLOCK. The SEARCH legs never reach here -- they are
         * read-only orchestration in scsd over DLM_ENUM_WAITS + DLM_GET_GRANTED.
         * Idempotent (a second VICTIM finds no waiter -> no-op). INV-6: aborts a
         * REAL queued waiter read off res->waiting, never a fabricated cycle. */
        return vms_lock_dlm_xnode_dlksrch(req);
    default:
        return SS__BADPARAM;
    }
}

/*
 * vms_ioctl_dlm_xnode - VMS_IOCTL_DLM_XNODE marshalling wrapper (vms-94c).
 * Copies the decoded DLM request in, runs the cross-node handler, copies the
 * status back. Requires no registered process (like GET_RESMASTER): the daemon
 * that issues it is delivering a peer's request, not enqueuing its own.
 */
long vms_ioctl_dlm_xnode(struct vms_proc *proc, unsigned long arg)
{
    struct vms_dlm_xnode_args args;

    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;

    args.status = vms_lock_dlm_xnode_dispatch(proc, &args);

    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}
