// SPDX-License-Identifier: GPL-2.0
/*
 * test_lock_proxy.c - R1 host-unit proof of the PROXY LKB (rd FC-P4.4), driven
 * against src/kernel-core/vms_lock.c -- the REAL lock engine -- on the FC-P4.9
 * host backend. No kernel, no boot, no wire: a fake MASTER is injected through
 * the one seam the engine has for reaching the cluster
 * (vms_lock_dlm_set_requester_ops, src/kernel-core/vms_dlm_proxy.h), and every
 * assertion reads REAL executive state back out through the engine's own entry
 * points ($ENQ/$ENQW/$DEQ/$CONVERT/$GETLKI/DLM_ENUM_WAITS/DLM_XNODE).
 *
 * WHAT IS BEING PROVEN (the plan's FC-P4.4 done-condition, item by item):
 *
 *   1. A $ENQ for a resource this node does NOT master creates a PROXY LKB and
 *      POSTS a request -- it does not grant locally. The posted request's every
 *      field is read out of that LKB (INV-6): the fake master asserts req_lkid
 *      IS the proxy's lock id, req_csid IS this node's CSID, the mode IS the
 *      one asked for, the name IS the RSB's.
 *   2. Routing follows the book's three-outcome lookup: the FIRST request for a
 *      tree goes to the DIRECTORY node; once the cluster has told us who
 *      masters it, every later request goes STRAIGHT TO THE MASTER (Davis
 *      p. 6-32, one lookup per tree).
 *   3. $GETLKI, convert, $DEQ, BLKAST delivery and the value block all operate
 *      on that one object -- which is the whole point of replacing the
 *      vms_dlm_origin side list.
 *   4. A synchronous $ENQW on a proxy really SLEEPS (in the engine's own
 *      enq_wait_sync, on the LKB's condition variable) and is woken by the
 *      master's grant arriving on another thread. Not a poll, not a fake.
 *   5. IDEMPOTENT RETRANSMIT, both directions: a duplicate GRANT completes the
 *      SAME proxy (never a second lock under one handle), and a duplicate
 *      inbound request at the MASTER returns the SAME master handle instead of
 *      minting a fresh one -- the property whose absence was the measured
 *      ~35/sec re-request storm.
 *   6. VMS_DLM_LKID_UNSET is REFUSED: no request is ever posted with lock id 0,
 *      and a "grant" that claims a mode while carrying no master handle is
 *      rejected. A placeholder lock id bugchecked a real VAX (INVLOCKID).
 *   7. With no cluster arm installed the engine REFUSES a remote-mastered
 *      resource (SS$_UNSUPPORTED) instead of granting it locally -- Rule 9,
 *      fail-honest, no fallback that fakes the service.
 *
 * HOW "REMOTE" IS ARRANGED WITHOUT FABRICATING A CLUSTER (revised by FC-P4.3).
 * The engine reaches the cluster's Lock Directory Weight Vector through the
 * injected `dir_resolve`/`dir_generation` ops (vms_dlm_proxy.h), so this test
 * plays the connection manager: its resolver answers with ONE directory member,
 * CSID 2, which is NOT this node (CSID 1) -- a genuine and entirely legitimate
 * VMS configuration (a satellite with LOCKDIRWT 0, design D-DLM-1). The static
 * insmod membership vector this test used to poke is gone with the exec_jhash
 * directory it fed.
 *
 * AND THE HASH COMES FROM "THE WIRE". FC-P4.3 makes a directory lookup
 * impossible without a 16-bit hash the CLUSTER supplied for that exact name
 * (Davis p. 6-50). This test is the cluster: wire_learn() below hands the
 * executive a value per resource name, exactly as vms_dlm_scs.c will hand it
 * one parsed out of a cat-0x02 frame. Nothing in the executive computes it, and
 * the honest refusal when it is absent is proved in test_lock_dir.c.
 */

#include "cluster_test.h"

#include "vms_internal.h"     /* -> lock_shim/vms_internal.h -> lock_host_internal.h */
#include "exec_kbackend.h"    /* -> lock_shim/exec_kbackend_linux.h -> exec_kbackend_host.h */
#include "vms_dlm_proxy.h"    /* the requester seam under test */
#include "vms_rms_lockname.h" /* the RMS file-access lock's name (rd vms-326) */
#include "vms_dlm_hash.h"     /* rd vms-d63: the sub-resource hash */
#include "vms_dlm_master.h"   /* the genesis-CSID setter/getter below calls;
			       * an implicit declaration is a CI build ERROR
			       * (rd vms-5b7b) */
#include "vms_f11b_ser.h"     /* the XQP per-file serialization lock (rd vms-d63) */

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* ================================================================
 * Real executive globals vms_lock.c reads. Rewritten per scenario below --
 * they are the module's own controlled configuration inputs, not a pretend
 * cluster: nothing here claims a member that is not configured (INV-6).
 * ================================================================ */
uint32_t vms_local_csid = 1;

#define CSID_LOCAL     1u    /* this node                                    */
#define CSID_DIRECTORY 2u    /* the only directory-participating member       */
#define CSID_MASTER    3u    /* the node the directory names as tree master   */
#define CSID_REQUESTER 4u    /* a fourth member, whose request arrives HERE   */

void vms_ast_notify_arrival(struct vms_proc *proc)
{
	(void)proc;   /* the AST queue is inspected directly below */
}

/* ================================================================
 * The fake MASTER: the smallest possible stand-in for the cluster's DLM arm.
 * It records what the engine posted and nothing else -- it never answers by
 * itself, because in the real system the answer comes back as a separate
 * inbound message (vms_dlm_scs.h RULE A: a reply never leaves by itself).
 * ================================================================ */
struct fake_master {
	pthread_mutex_t         lock;
	pthread_cond_t          arrived;
	int                     posts;
	struct vms_dlm_proxy_post last;
	struct vms_dlm_proxy_post hist[16];  /* rd vms-d63: every post, in order */
	uint32_t                fail_with;   /* nonzero => refuse every post   */
	int                     saw_zero_lkid;
};

static struct fake_master fm;

static void fm_init(void)
{
	memset(&fm, 0, sizeof(fm));
	pthread_mutex_init(&fm.lock, NULL);
	pthread_cond_init(&fm.arrived, NULL);
}

static uint32_t fm_post(void *ctx, const struct vms_dlm_proxy_post *p)
{
	struct fake_master *m = ctx;
	uint32_t st;

	pthread_mutex_lock(&m->lock);
	if (p->req_lkid == 0)
		m->saw_zero_lkid = 1;
	m->last = *p;
	if (m->posts >= 0 && m->posts < 16)
		m->hist[m->posts] = *p;
	m->posts++;
	st = m->fail_with ? m->fail_with : (uint32_t)SS__NORMAL;
	pthread_cond_broadcast(&m->arrived);
	pthread_mutex_unlock(&m->lock);
	return st;
}

/*
 * This test's stand-in for the connection manager's directory vector
 * (FC-P4.3). `test_dir_csid` is what the vector's entry at `hash mod n` reads:
 * 0 means "this node's own entry" (Davis p. 6-32), anything else names another
 * member. The generation is what the engine keys its cached resolution on.
 */
static uint32_t test_dir_csid;
static uint32_t test_dir_gen = 1;

static uint32_t fm_dir_resolve(void *ctx, uint32_t hash16, uint32_t *out_csid)
{
	(void)ctx;
	(void)hash16;   /* one directory member: every hash lands on it */
	*out_csid = test_dir_csid;
	return (uint32_t)SS__NORMAL;
}

static uint32_t fm_dir_generation(void *ctx)
{
	(void)ctx;
	return test_dir_gen;
}

static void fm_ops_fill(struct vms_dlm_requester_ops *ops)
{
	memset(ops, 0, sizeof(*ops));
	ops->post = fm_post;
	ops->dir_resolve = fm_dir_resolve;
	ops->dir_generation = fm_dir_generation;
	ops->ctx = &fm;
}

static void fm_install(void)
{
	struct vms_dlm_requester_ops ops;

	fm_ops_fill(&ops);
	vms_lock_dlm_set_requester_ops(&ops);
}

/*
 * Play the wire: give the executive the cluster's hash for `resnam`. A distinct
 * deterministic value per name, produced HERE in the test (which is standing in
 * for the sending VMS system), never by the executive.
 */
static void wire_learn(const char *resnam)
{
	uint16_t h = 0x4000u;
	const char *c;

	for (c = resnam; *c != '\0'; c++)
		h = (uint16_t)((h << 1) ^ (uint8_t)*c);
	/* Under the identity the test's own processes enqueue at (uic 0, access
	 * mode 0): a learned value belongs to an identity, not to a name
	 * (rd vms-b5b0). */
	(void)vms_lock_dlm_learn_dir_hash(resnam, 0u, 0u, 0u, h);
}

/* Wait (bounded) until at least `n` requests have been posted, then copy the
 * most recent one out. Returns 0 on timeout. */
static int fm_wait_posts(int n, struct vms_dlm_proxy_post *out)
{
	int i, ok = 0;

	for (i = 0; i < 200; i++) {
		pthread_mutex_lock(&fm.lock);
		if (fm.posts >= n) {
			if (out)
				*out = fm.last;
			ok = 1;
		}
		pthread_mutex_unlock(&fm.lock);
		if (ok)
			return 1;
		usleep(5 * 1000);
	}
	return 0;
}

/* ================================================================
 * Thin wrappers over the engine's real entry points.
 * ================================================================ */
static void proc_init(struct vms_proc *p)
{
	int i;

	memset(p, 0, sizeof(*p));
	exec_lock_init(&p->mode_lock);
	exec_lock_init(&p->lock_list_lock);
	exec_list_head_init(&p->locks);
	/* Every PCB the executive makes carries a process id, and the lock
	 * manager puts it at body[20:24] of a cross-node request that has no
	 * master handle yet (rd vms-c55). A PCB with none is one the executive
	 * never made, so the harness gives each one its own. */
	{
		static uint32_t next_vms_pid = 0x10000001u;

		p->vms_pid = next_vms_pid++;
	}
	for (i = 0; i < 4; i++) {
		exec_lock_init(&p->ast[i].lock);
		exec_list_head_init(&p->ast[i].pending);
	}
}

static uint32_t do_enq_full(struct vms_proc *proc, const char *resnam,
			    uint32_t lkmode, uint32_t flags, uint64_t blkastadr,
			    uint32_t *lkid_out)
{
	struct vms_enq_args a;

	memset(&a, 0, sizeof(a));
	a.lkmode = lkmode;
	a.flags = flags;
	a.blkastadr = blkastadr;
	strscpy(a.resnam, resnam, sizeof(a.resnam));
	wire_learn(resnam);   /* the cluster has named this resource (FC-P4.3) */
	vms_ioctl_enq(proc, (unsigned long)(void *)&a);
	if (lkid_out)
		*lkid_out = a.lkid;
	return a.status;
}

static uint32_t do_enq(struct vms_proc *proc, const char *resnam,
		       uint32_t lkmode, uint32_t flags, uint32_t *lkid_out)
{
	return do_enq_full(proc, resnam, lkmode, flags, 0, lkid_out);
}

static uint32_t do_convert(struct vms_proc *proc, uint32_t lkid,
			   uint32_t lkmode, uint32_t flags)
{
	struct vms_enq_args a;

	memset(&a, 0, sizeof(a));
	a.lkid = lkid;
	a.lkmode = lkmode;
	a.flags = flags;
	vms_ioctl_convert(proc, (unsigned long)(void *)&a);
	return a.status;
}

static uint32_t do_deq(struct vms_proc *proc, uint32_t lkid)
{
	struct vms_deq_args d;

	memset(&d, 0, sizeof(d));
	d.lkid = lkid;
	vms_ioctl_deq(proc, (unsigned long)(void *)&d);
	return d.status;
}

static uint32_t do_getlki(struct vms_proc *proc, uint32_t lkid,
			  struct vms_getlki_args *out)
{
	memset(out, 0, sizeof(*out));
	out->lkid = lkid;
	vms_ioctl_getlki(proc, (unsigned long)(void *)out);
	return out->status;
}

/* One inbound cluster message, exactly as the DLM's wire arm will deliver it. */
static uint32_t do_xnode(struct vms_proc *proc, struct vms_dlm_xnode_args *a)
{
	return vms_lock_dlm_xnode_dispatch(proc, a);
}

/* The master's answer to a request: a grant (mode > NL) or a queued-reply (NL). */
static uint32_t deliver_grant(struct vms_proc *proc, uint32_t req_lkid,
			      uint32_t mode, uint32_t master_lkid,
			      const char *resnam, const uint8_t *valblk,
			      uint64_t blkastadr, uint64_t blkastprm)
{
	struct vms_dlm_xnode_args a;

	memset(&a, 0, sizeof(a));
	a.op = VMS_DLM_OP_GRANT;
	a.lkmode = mode;
	a.req_lkid = req_lkid;
	a.master_lkid = master_lkid;
	a.req_csid = CSID_LOCAL;
	a.master_csid = CSID_MASTER;
	a.blkastadr = blkastadr;
	a.blkastprm = blkastprm;
	strscpy(a.resnam, resnam, sizeof(a.resnam));
	if (valblk)
		memcpy(a.valblk, valblk, LCK_VALBLK_SIZE);
	return do_xnode(proc, &a);
}

/* Configure the executive as a node whose directory member is somebody else. */
static void configure_remote_directory(void)
{
	vms_local_csid = CSID_LOCAL;
	test_dir_csid = CSID_DIRECTORY;
	test_dir_gen++;
}

static void configure_local_only(void)
{
	vms_local_csid = CSID_LOCAL;
	test_dir_csid = 0;   /* our own entry: this node is the directory */
	test_dir_gen++;
}

/* ================================================================
 * 1. Lifecycle: enqueue -> post -> grant -> convert -> DEQ, all on ONE object.
 * ================================================================ */
static void proxy_lifecycle(void)
{
	static const uint8_t master_lvb[LCK_VALBLK_SIZE] = {
		0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03, 0x04,
		0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C
	};
	const uint32_t MASTER_LKID = 0x00004444u;
	struct vms_dlm_proxy_post post;
	struct vms_getlki_args gk;
	struct vms_proc proc;
	uint32_t lkid = 0, lkid2 = 0, st;

	printf("--- proxy lifecycle: enqueue, grant, convert, DEQ ---\n");
	configure_remote_directory();
	fm_init();
	if (vms_lock_init() != 0) {
		ct_check(0, "vms_lock_init");
		return;
	}
	fm_install();
	proc_init(&proc);

	/* (1) $ENQ for a tree this node does not master: a proxy + a posted
	 * request, NOT a local grant. */
	st = do_enq(&proc, "PROXYRES1", LCK_K_EXMODE, 0, &lkid);
	ct_check(st == SS__NORMAL && lkid != 0,
		 "$ENQ on a remote-mastered resource returns a real lock handle");
	ct_check(fm_wait_posts(1, &post), "the executive POSTED a request");
	ct_check_eq_u32(post.op, VMS_DLM_OP_ENQ, "posted op is ENQ");
	ct_check_eq_u32(post.dst_csid, CSID_DIRECTORY,
			"first request for the tree goes to the DIRECTORY node");
	ct_check_eq_u32(post.req_csid, CSID_LOCAL,
			"req_csid is read from the executive's own CSID");
	ct_check_eq_u32(post.req_lkid, lkid,
			"req_lkid IS the proxy LKB's lock id (not a wire echo)");
	ct_check_eq_u32(post.lkmode, LCK_K_EXMODE, "posted mode is the mode asked for");
	ct_check_eq_u32(post.master_lkid, 0,
			"no master handle is asserted before the master gave one");
	ct_check(strcmp(post.resnam, "PROXYRES1") == 0,
		 "posted resource name is the RSB's own name");

	/* (2) It is PENDING, honestly: granted NL until the master says otherwise. */
	st = do_getlki(&proc, lkid, &gk);
	ct_check(st == SS__NORMAL && gk.granted_mode == LCK_K_NLMODE &&
		 gk.requested_mode == LCK_K_EXMODE,
		 "$GETLKI on the proxy: pending (granted NL, requested EX)");
	ct_check(strcmp(gk.resnam, "PROXYRES1") == 0,
		 "$GETLKI reports the resource name from the proxy's RSB");

	/* (3) It is an outstanding wait the deadlock search can see. */
	{
		struct vms_dlm_enum_waits_args w;

		memset(&w, 0, sizeof(w));
		vms_ioctl_dlm_enum_waits(&proc, (unsigned long)(void *)&w);
		ct_check_eq_u32(w.count, 1, "DLM_ENUM_WAITS sees exactly one pending wait");
		ct_check(w.count == 1 && w.ent[0].req_lkid == lkid &&
			 strcmp(w.ent[0].resnam, "PROXYRES1") == 0,
			 "the enumerated wait names this proxy and its resource");
	}

	/* (4) The master's grant lands: the proxy flips NL -> EX and its value
	 * block becomes the master's (the LVB read crossing, on the proxy). */
	st = deliver_grant(&proc, lkid, LCK_K_EXMODE, MASTER_LKID, "PROXYRES1",
			   master_lvb, 0, 0);
	ct_check_eq_u32(st, SS__NORMAL, "the master's GRANT is accepted");
	st = do_getlki(&proc, lkid, &gk);
	ct_check(st == SS__NORMAL && gk.granted_mode == LCK_K_EXMODE,
		 "$GETLKI: the proxy FLIPPED NL -> EX, driven only by the master");
	ct_check(memcmp(gk.valblk, master_lvb, LCK_VALBLK_SIZE) == 0,
		 "$GETLKI returns the value block the master's grant carried (LVB)");
	{
		struct vms_dlm_enum_waits_args w;

		memset(&w, 0, sizeof(w));
		vms_ioctl_dlm_enum_waits(&proc, (unsigned long)(void *)&w);
		ct_check_eq_u32(w.count, 0, "a GRANTED proxy is a hold, not a wait-for edge");
	}

	/* (5) The cluster told us the master, so the NEXT request for this tree
	 * goes straight there (Davis p. 6-32: one lookup per tree). */
	st = do_enq(&proc, "PROXYRES1", LCK_K_CRMODE, 0, &lkid2);
	ct_check(st == SS__NORMAL && lkid2 != 0 && lkid2 != lkid,
		 "a second $ENQ on the tree gets its own proxy handle");
	ct_check(fm_wait_posts(2, &post), "the second request was posted");
	ct_check_eq_u32(post.dst_csid, CSID_MASTER,
			"the second request goes STRAIGHT TO THE MASTER, not the directory");
	ct_check(do_deq(&proc, lkid2) == SS__NORMAL, "the second proxy releases");

	/* (6) Convert operates on the proxy and carries the master's handle. */
	st = do_convert(&proc, lkid, LCK_K_PRMODE, 0);
	ct_check_eq_u32(st, SS__NORMAL, "$CONVERT on a proxy is accepted (posted)");
	ct_check(fm_wait_posts(4, &post), "the conversion was posted");
	ct_check_eq_u32(post.lkmode, LCK_K_PRMODE, "the posted conversion carries the new mode");
	ct_check_eq_u32(post.master_lkid, MASTER_LKID,
			"the conversion carries the MASTER's handle, as the master gave it");
	ct_check_eq_u32(post.dst_csid, CSID_MASTER, "the conversion is addressed to the master");
	st = deliver_grant(&proc, lkid, LCK_K_PRMODE, MASTER_LKID, "PROXYRES1",
			   master_lvb, 0, 0);
	ct_check_eq_u32(st, SS__NORMAL, "the master's conversion grant is accepted");
	st = do_getlki(&proc, lkid, &gk);
	ct_check(st == SS__NORMAL && gk.granted_mode == LCK_K_PRMODE,
		 "$GETLKI: the proxy is now granted at the converted mode (PR)");

	/* (7) $DEQ releases AT THE MASTER first, naming the master's handle. */
	st = do_deq(&proc, lkid);
	ct_check_eq_u32(st, SS__NORMAL, "$DEQ on the proxy succeeds");
	ct_check(fm_wait_posts(5, &post), "the release was posted to the master");
	ct_check_eq_u32(post.op, VMS_DLM_OP_DEQ, "posted op is DEQ");
	ct_check_eq_u32(post.master_lkid, MASTER_LKID, "the release names the master's handle");
	ct_check_eq_u32(post.dst_csid, CSID_MASTER, "the release is addressed to the master");
	ct_check_eq_u32(do_deq(&proc, lkid), SS__IVLOCKID,
			"the proxy is gone: a second $DEQ is SS$_IVLOCKID");
	ct_check(fm.saw_zero_lkid == 0,
		 "no request was ever posted with lock id 0 (VMS_DLM_LKID_UNSET)");

	vms_lock_dlm_set_requester_ops(NULL);
	vms_lock_cleanup();
}

/* ================================================================
 * 2. The synchronous wait: $ENQW posts, SLEEPS on the LKB, and the master's
 *    grant -- arriving on another thread -- wakes it.
 * ================================================================ */
struct sync_result {
	struct vms_proc *proc;
	uint32_t         status;
	uint32_t         lkid;
	uint32_t         granted;
};

static void *sync_enq_thread(void *arg)
{
	struct sync_result *r = arg;
	struct vms_enq_args a;

	memset(&a, 0, sizeof(a));
	a.lkmode = LCK_K_EXMODE;
	a.flags = LCK_M_SYNC;
	strscpy(a.resnam, "PROXYSYNC", sizeof(a.resnam));
	wire_learn("PROXYSYNC");   /* the cluster has named it (FC-P4.3) */
	vms_ioctl_enq(r->proc, (unsigned long)(void *)&a);
	r->status = a.status;
	r->lkid = a.lkid;
	r->granted = a.lk_status;
	return NULL;
}

static void proxy_sync_wait(void)
{
	struct vms_dlm_proxy_post post;
	struct sync_result sr;
	struct vms_proc proc;
	pthread_t th;

	printf("--- proxy $ENQW: post, sleep on the LKB, the grant wakes it ---\n");
	configure_remote_directory();
	fm_init();
	if (vms_lock_init() != 0) {
		ct_check(0, "vms_lock_init");
		return;
	}
	fm_install();
	proc_init(&proc);

	memset(&sr, 0, sizeof(sr));
	sr.proc = &proc;
	if (pthread_create(&th, NULL, sync_enq_thread, &sr) != 0) {
		ct_check(0, "pthread_create for the synchronous proxy $ENQW");
		vms_lock_cleanup();
		return;
	}

	/* The request must reach the master BEFORE any grant exists -- that is
	 * what makes the wake below a real wake and not an already-granted
	 * request returning immediately. */
	ct_check(fm_wait_posts(1, &post),
		 "$ENQW posted its request and did not return");
	usleep(30 * 1000);
	ct_check(sr.status == 0,
		 "the caller is still ASLEEP in the engine (no status yet)");

	/* Now the master answers, from this (the delivery) thread. */
	ct_check_eq_u32(deliver_grant(&proc, post.req_lkid, LCK_K_EXMODE,
				      0x00005555u, "PROXYSYNC", NULL, 0, 0),
			SS__NORMAL, "the master's GRANT is delivered");
	pthread_join(th, NULL);
	ct_check(sr.status == SS__NORMAL && sr.lkid == post.req_lkid &&
		 sr.granted == LCK_K_EXMODE,
		 "$ENQW WOKE and returned granted at EX (real cv wait/wake on the LKB)");

	vms_lock_dlm_set_requester_ops(NULL);
	vms_lock_cleanup();
}

/* ================================================================
 * 3. Blocking-AST delivery on the proxy: a BLKAST from the master fires the
 *    holder's own routine, on the process that owns the proxy.
 * ================================================================ */
static int drain_one_ast(struct vms_proc *proc, uint64_t *astadr, uint64_t *astprm)
{
	struct vms_ast_state *st = &proc->ast[PSL_C_USER];
	struct vms_ast_entry *e;
	int found = 0;

	exec_lock(&st->lock);
	exec_list_for_each_entry(e, &st->pending, list) {
		*astadr = e->astadr;
		*astprm = e->astprm;
		found = 1;
		break;
	}
	exec_unlock(&st->lock);
	return found;
}

static void proxy_blkast(void)
{
	const uint64_t HOLDER_BLKAST = 0xC0DE1234BEEF0000ull;
	const uint64_t HOLDER_PRM    = 0x00000000000000A1ull;
	struct vms_dlm_xnode_args x;
	struct vms_dlm_proxy_post post;
	struct vms_proc proc;
	uint64_t astadr = 0, astprm = 0;
	uint32_t lkid = 0, st;

	printf("--- proxy BLKAST: the master's blocking AST fires the holder's routine ---\n");
	configure_remote_directory();
	fm_init();
	if (vms_lock_init() != 0) {
		ct_check(0, "vms_lock_init");
		return;
	}
	fm_install();
	proc_init(&proc);

	st = do_enq_full(&proc, "PROXYBLK1", LCK_K_EXMODE, 0, HOLDER_BLKAST, &lkid);
	ct_check(st == SS__NORMAL && lkid != 0, "$ENQ with a blocking-AST routine");
	ct_check(fm_wait_posts(1, &post), "the request was posted");
	ct_check_eq_u32(deliver_grant(&proc, lkid, LCK_K_EXMODE, 0x00006666u,
				      "PROXYBLK1", NULL, HOLDER_BLKAST, HOLDER_PRM),
			SS__NORMAL, "the master GRANTS it, holder established");

	/* A BLKAST naming a handle that is not one of our proxies is refused. */
	memset(&x, 0, sizeof(x));
	x.op = VMS_DLM_OP_BLKAST;
	x.req_lkid = lkid + 0x1000u;
	x.req_csid = CSID_LOCAL;
	ct_check_eq_u32(do_xnode(&proc, &x), SS__UNSUPPORTED,
			"BLKAST for an unknown handle -> SS$_UNSUPPORTED (no fake AST)");
	ct_check_eq_u32(x.blkast_delivered, 0, "and nothing was delivered");

	/* The real one FIRES. */
	memset(&x, 0, sizeof(x));
	x.op = VMS_DLM_OP_BLKAST;
	x.req_lkid = lkid;
	x.req_csid = CSID_LOCAL;
	strscpy(x.resnam, "PROXYBLK1", sizeof(x.resnam));
	ct_check_eq_u32(do_xnode(&proc, &x), SS__NORMAL,
			"BLKAST on the proxy -> SS$_NORMAL");
	ct_check_eq_u32(x.blkast_delivered, 1, "a real blocking AST was queued");
	ct_check(drain_one_ast(&proc, &astadr, &astprm),
		 "the AST is on the owning process's USER-mode queue");
	ct_check(astadr == HOLDER_BLKAST && astprm == HOLDER_PRM,
		 "the queued AST carries the routine + parameter the holder registered");

	ct_check(do_deq(&proc, lkid) == SS__NORMAL, "the holder releases its proxy");
	vms_lock_dlm_set_requester_ops(NULL);
	vms_lock_cleanup();
}

/* ================================================================
 * 4. Idempotent retransmit + the LKID_UNSET refusals.
 * ================================================================ */
static void proxy_idempotent_and_lkid_unset(void)
{
	const uint32_t MASTER_LKID = 0x00007777u;
	struct vms_dlm_xnode_args x;
	struct vms_dlm_proxy_post post;
	struct vms_getlki_args gk;
	struct vms_proc proc;
	uint32_t lkid = 0, st;

	printf("--- requester-side idempotency + VMS_DLM_LKID_UNSET refusal ---\n");
	configure_remote_directory();
	fm_init();
	if (vms_lock_init() != 0) {
		ct_check(0, "vms_lock_init");
		return;
	}
	fm_install();
	proc_init(&proc);

	st = do_enq(&proc, "PROXYDUP1", LCK_K_EXMODE, 0, &lkid);
	ct_check(st == SS__NORMAL && lkid != 0, "$ENQ creates the proxy");
	ct_check(fm_wait_posts(1, &post), "the request was posted");

	/* A grant, then the SAME grant again (a retransmit). */
	ct_check_eq_u32(deliver_grant(&proc, lkid, LCK_K_EXMODE, MASTER_LKID,
				      "PROXYDUP1", NULL, 0, 0),
			SS__NORMAL, "the master's GRANT completes the proxy");
	ct_check_eq_u32(deliver_grant(&proc, lkid, LCK_K_EXMODE, MASTER_LKID,
				      "PROXYDUP1", NULL, 0, 0),
			SS__NORMAL, "a DUPLICATE GRANT is accepted idempotently");
	st = do_getlki(&proc, lkid, &gk);
	ct_check(st == SS__NORMAL && gk.granted_mode == LCK_K_EXMODE,
		 "the proxy is still granted at EX -- not re-granted, not doubled");
	/* Exactly ONE object exists under that handle: it releases once. */
	ct_check_eq_u32(do_deq(&proc, lkid), SS__NORMAL,
			"the (single) proxy releases");
	ct_check_eq_u32(do_deq(&proc, lkid), SS__IVLOCKID,
			"no SECOND lock was minted by the duplicate grant");

	/* VMS_DLM_LKID_UNSET, both halves. */
	memset(&x, 0, sizeof(x));
	x.op = VMS_DLM_OP_GRANT;
	x.lkmode = LCK_K_EXMODE;
	x.req_lkid = 0;
	x.master_lkid = MASTER_LKID;
	x.req_csid = CSID_LOCAL;
	strscpy(x.resnam, "PROXYDUP1", sizeof(x.resnam));
	ct_check_eq_u32(do_xnode(&proc, &x), SS__BADPARAM,
			"a GRANT with NO requester handle is refused");

	memset(&x, 0, sizeof(x));
	x.op = VMS_DLM_OP_GRANT;
	x.lkmode = LCK_K_EXMODE;
	x.req_lkid = 0x00090077u;
	x.master_lkid = VMS_DLM_LKID_UNSET;
	x.req_csid = CSID_LOCAL;
	strscpy(x.resnam, "PROXYDUP1", sizeof(x.resnam));
	ct_check_eq_u32(do_xnode(&proc, &x), SS__BADPARAM,
			"a GRANT claiming a mode with NO master handle is refused "
			"(the fc8540ae placeholder-lock-id crasher)");

	vms_lock_dlm_set_requester_ops(NULL);
	vms_lock_cleanup();
}

/* ================================================================
 * 5. The MASTER side of idempotency: a retransmitted request gets the SAME
 *    handle instead of a fresh one (the anti-storm property).
 * ================================================================ */
static uint32_t master_enq(struct vms_proc *proc, uint32_t req_csid,
			   uint32_t req_lkid, uint32_t mode, const char *resnam,
			   uint32_t *master_lkid)
{
	struct vms_dlm_xnode_args a;
	uint32_t st;

	memset(&a, 0, sizeof(a));
	a.op = VMS_DLM_OP_ENQ;
	a.lkmode = mode;
	a.req_lkid = req_lkid;
	a.req_csid = req_csid;
	strscpy(a.resnam, resnam, sizeof(a.resnam));
	st = do_xnode(proc, &a);
	if (master_lkid)
		*master_lkid = a.master_lkid;
	return st;
}

static void master_idempotent_retransmit(void)
{
	const uint32_t PEER_A = 1025u, PEER_B = 1026u;
	struct vms_proc proc;
	uint32_t l1 = 0, l1b = 0, l2 = 0, l2b = 0, st;

	printf("--- master-side retransmit idempotency (the anti-storm property) ---\n");
	configure_local_only();      /* this node masters what it is sent */
	fm_init();
	if (vms_lock_init() != 0) {
		ct_check(0, "vms_lock_init");
		return;
	}
	proc_init(&proc);

	st = master_enq(&proc, PEER_A, 0x00000011u, LCK_K_EXMODE, "MASTERIDEM", &l1);
	ct_check(st == SS__NORMAL && l1 != 0, "peer A's cross-node $ENQ is GRANTED");

	st = master_enq(&proc, PEER_A, 0x00000011u, LCK_K_EXMODE, "MASTERIDEM", &l1b);
	ct_check_eq_u32(st, SS__NORMAL, "the RETRANSMIT is granted again");
	ct_check_eq_u32(l1b, l1,
			"and returns the SAME master handle -- no fresh lock was minted");

	st = master_enq(&proc, PEER_B, 0x00000022u, LCK_K_EXMODE, "MASTERIDEM", &l2);
	ct_check(st == (uint32_t)VMS_DLM_STS_QUEUED && l2 != 0 && l2 != l1,
		 "peer B's incompatible $ENQ QUEUES with its own handle");

	st = master_enq(&proc, PEER_B, 0x00000022u, LCK_K_EXMODE, "MASTERIDEM", &l2b);
	ct_check(st == (uint32_t)VMS_DLM_STS_QUEUED,
		 "B's RETRANSMIT is still QUEUED");
	ct_check_eq_u32(l2b, l2,
			"and returns the SAME queued handle -- the request was not double-queued");

	/* The master's own locks are not proxies, and a peer may not complete one
	 * as if it were this node's requester-side image. */
	{
		struct vms_dlm_xnode_args g;

		memset(&g, 0, sizeof(g));
		g.op = VMS_DLM_OP_GRANT;
		g.lkmode = LCK_K_EXMODE;
		g.req_lkid = l1;
		g.master_lkid = 0x00001234u;
		g.req_csid = PEER_A;
		strscpy(g.resnam, "MASTERIDEM", sizeof(g.resnam));
		ct_check_eq_u32(do_xnode(&proc, &g), SS__IVLOCKID,
				"a GRANT naming one of OUR OWN locks is refused, "
				"never converted into a proxy");
	}

	{
		uint32_t found = 0, n_granted = 0;
		struct vms_resmaster_args rm;

		memset(&rm, 0, sizeof(rm));
		strscpy(rm.resnam, "MASTERIDEM", sizeof(rm.resnam));
		vms_ioctl_get_resmaster(&proc, (unsigned long)(void *)&rm);
		found = rm.found;
		n_granted = rm.n_granted;
		ct_check(found == 1 && n_granted == 1,
			 "the master still holds exactly ONE grant after both retransmits");
	}

	vms_lock_cleanup();
}

/* ================================================================
 * 6. No cluster arm installed: the honest refusal (Rule 9, no fallback).
 * ================================================================ */
static void no_cluster_arm_refuses(void)
{
	struct vms_proc proc;
	uint32_t lkid = 0, st;

	printf("--- no cluster arm: a remote-mastered resource is REFUSED, not granted ---\n");
	configure_remote_directory();
	if (vms_lock_init() != 0) {
		ct_check(0, "vms_lock_init");
		return;
	}
	/*
	 * A node that IS in a cluster (the directory resolves, to somebody else)
	 * whose DLM wire arm cannot send. FC-P4.3 keeps the two halves separate
	 * on purpose: `post` absent is "cannot reach the cluster", while ops
	 * absent altogether is "there is no cluster", and only the first is a
	 * refusal -- a standalone node must still lock.
	 */
	{
		struct vms_dlm_requester_ops ops;

		fm_ops_fill(&ops);
		ops.post = NULL;
		vms_lock_dlm_set_requester_ops(&ops);
	}
	proc_init(&proc);

	st = do_enq(&proc, "PROXYNOARM", LCK_K_EXMODE, 0, &lkid);
	ct_check_eq_u32(st, SS__UNSUPPORTED,
			"$ENQ on a remote-mastered resource with no cluster arm "
			"-> SS$_UNSUPPORTED");
	ct_check_eq_u32(lkid, 0, "and no lock handle was invented");

	/* The same node still locks perfectly well for trees it masters. */
	configure_local_only();
	st = do_enq(&proc, "PROXYLOCAL", LCK_K_EXMODE, 0, &lkid);
	ct_check(st == SS__NORMAL && lkid != 0,
		 "a locally-mastered resource still grants normally");
	ct_check(do_deq(&proc, lkid) == SS__NORMAL, "and releases");

	vms_lock_cleanup();
}

/* ================================================================
 * 7. THE DIRECTORY REDIRECT (rd vms-b96): an inbound cross-node request that
 *    reached a node which does not master the tree is answered with the
 *    MASTER'S CSID (Davis p. 6-31 outcome 2) instead of being declined blind.
 *
 * THE FOUR ASSERTIONS, and each one is a way the redirect could have been a
 * LARP instead of an answer:
 *
 *   (a) IT REDIRECTS, AND TO THE RIGHT NODE. The target is the master THIS
 *       EXECUTIVE HOLDS -- and it is arranged the only way it can be, by the
 *       cluster GRANTING and naming that master, so the value under test came
 *       off the wire into the lock database and back out again.
 *   (b) IT MINTS NOTHING. A redirect is an answer, not a lock: no handle is
 *       echoed and no lock appears on the resource for the requester. Two
 *       masters for one tree is how a real cluster breaks (D-DLM-4).
 *   (c) THE LOOP GUARD. A redirect that would send the request straight back
 *       to the node that sent it is DECLINED, not sent. That is the only way
 *       one hop of a reply-based redirect can turn round on itself.
 *   (d) NO MASTER HELD, NO TARGET INVENTED. This node's own weight vector
 *       resolves a DIRECTORY (CSID 2) for every name here. A directory is not
 *       a master, so it is never named as one -- the request is declined and
 *       master_csid stays 0. This is the assertion that fails on a build that
 *       "helpfully" redirects to whatever dir_resolve returned.
 * ================================================================ */
static void inbound_redirect(void)
{
	const uint32_t MASTER_LKID = 0x00008888u;
	struct vms_dlm_xnode_args x;
	struct vms_resmaster_args rm;
	struct vms_proc proc;
	uint32_t lkid = 0, st;

	printf("--- inbound REDIRECT: a mis-addressed cross-node $ENQ is told "
	       "who masters the tree ---\n");
	configure_remote_directory();
	fm_init();
	if (vms_lock_init() != 0) {
		ct_check(0, "vms_lock_init");
		return;
	}
	fm_install();
	proc_init(&proc);

	/*
	 * Give this node a REAL master for the tree, the only way it can get
	 * one: a $ENQ posts a lookup and the CLUSTER answers with a GRANT that
	 * names the master. After this, res->master_csid is a value the cluster
	 * supplied -- which is exactly (and only) what a redirect may name.
	 */
	st = do_enq(&proc, "REDIRTREE", LCK_K_EXMODE, 0, &lkid);
	ct_check(st == SS__NORMAL && lkid != 0,
		 "$ENQ posts a lookup for a tree mastered elsewhere");
	ct_check_eq_u32(deliver_grant(&proc, lkid, LCK_K_EXMODE, MASTER_LKID,
				      "REDIRTREE", NULL, 0, 0),
			SS__NORMAL,
			"the cluster GRANTS and names CSID 3 as the tree's master");

	/* (a) THE REDIRECT. A fourth member asks US for a lock on that tree. */
	memset(&x, 0, sizeof(x));
	x.op = VMS_DLM_OP_ENQ;
	x.lkmode = LCK_K_EXMODE;
	x.req_lkid = 0x00A10001u;
	x.req_csid = CSID_REQUESTER;
	strscpy(x.resnam, "REDIRTREE", sizeof(x.resnam));
	st = do_xnode(&proc, &x);
	ct_check_eq_u32(st, (uint32_t)VMS_DLM_STS_REDIRECT,
			"*** a mis-addressed inbound $ENQ REDIRECTS (it was "
			"SS$_UNSUPPORTED) ***");
	ct_check_eq_u32(x.master_csid, CSID_MASTER,
			"*** and names the master THIS EXECUTIVE HOLDS -- not "
			"the directory node its vector resolved ***");

	/* (b) IT MINTS NOTHING. */
	ct_check_eq_u32(x.master_lkid, 0u,
			"no handle is echoed: this node holds no lock for it");
	ct_check_eq_u32(x.queued, 0u, "and nothing was queued");
	memset(&rm, 0, sizeof(rm));
	strscpy(rm.resnam, "REDIRTREE", sizeof(rm.resnam));
	vms_ioctl_get_resmaster(&proc, (unsigned long)(void *)&rm);
	ct_check_eq_u32(rm.is_local_master, 0u,
			"this node still does not master the tree");
	ct_check_eq_u32(rm.n_granted, 0u,
			"and granted NOTHING to the requester (D-DLM-4: never "
			"two masters for one tree)");

	/* (c) THE LOOP GUARD. */
	memset(&x, 0, sizeof(x));
	x.op = VMS_DLM_OP_ENQ;
	x.lkmode = LCK_K_EXMODE;
	x.req_lkid = 0x00A10002u;
	x.req_csid = CSID_MASTER;      /* the very node we would redirect TO */
	strscpy(x.resnam, "REDIRTREE", sizeof(x.resnam));
	st = do_xnode(&proc, &x);
	ct_check_eq_u32(st, (uint32_t)SS__UNSUPPORTED,
			"*** a redirect that would bounce the request back to "
			"its sender is DECLINED, never sent ***");
	ct_check_eq_u32(x.master_csid, 0u, "and it names nobody");

	/* (d) NO MASTER HELD, NO TARGET INVENTED. */
	wire_learn("REDIRUNKNOWN");    /* the cluster named it; we master nothing */
	memset(&x, 0, sizeof(x));
	x.op = VMS_DLM_OP_ENQ;
	x.lkmode = LCK_K_EXMODE;
	x.req_lkid = 0x00A10003u;
	x.req_csid = CSID_REQUESTER;
	strscpy(x.resnam, "REDIRUNKNOWN", sizeof(x.resnam));
	st = do_xnode(&proc, &x);
	ct_check_eq_u32(st, (uint32_t)SS__UNSUPPORTED,
			"an inbound request for a tree we hold no master for "
			"is DECLINED");
	ct_check_eq_u32(x.master_csid, 0u,
			"*** and the DIRECTORY the vector resolved is NEVER "
			"named as the master (INV-6) ***");

	ct_check(do_deq(&proc, lkid) == SS__NORMAL, "the proxy releases");
	vms_lock_dlm_set_requester_ops(NULL);
	vms_lock_cleanup();
}

/* $ENQ with NO wire-learned hash: the engine computes the proven one itself
 * (rd vms-b5b0), so the resource block is reclaimed at its last lock. */
static uint32_t do_enq_computed(struct vms_proc *proc, const char *resnam,
				uint32_t lkmode, uint32_t *lkid_out)
{
	struct vms_enq_args a;

	memset(&a, 0, sizeof(a));
	a.lkmode = lkmode;
	strscpy(a.resnam, resnam, sizeof(a.resnam));
	vms_ioctl_enq(proc, (unsigned long)(void *)&a);
	if (lkid_out)
		*lkid_out = a.lkid;
	return a.status;
}

/*
 * rd vms-e09: A MASTER THAT FREES ITS RESOURCE REMOVES ITS DIRECTORY ENTRY.
 *
 * Lab DC1b: OVMXA mastered F11B$sOVMXSYS on VAX1's 0xf9, freed it, and told
 * nobody. VAX1 then sent OVMXB to OVMXA with an 0xf8, and OVMXA had nothing to
 * serve. A real master sends the directory node a named op-0x04 as the
 * resource goes (8106 real removals, PREDICTION.md R1/R3).
 */
static void e09_master_removes_its_directory_entry(void)
{
	struct vms_dlm_proxy_post enq, rm;
	struct vms_proc proc;
	uint32_t lkid = 0, st;
	int before;

	printf("--- rd vms-e09: the master removes its directory entry as the "
	       "resource goes ---\n");
	configure_remote_directory();
	fm_init();
	if (vms_lock_init() != 0) {
		ct_check(0, "vms_lock_init");
		return;
	}
	fm_install();
	proc_init(&proc);

	st = do_enq_computed(&proc, "F11B$sE09SYS", LCK_K_EXMODE, &lkid);
	ct_check(st == SS__NORMAL && lkid != 0,
		 "$ENQ posts a lookup to the remote directory node");
	if (!fm_wait_posts(1, &enq)) {
		ct_check(0, "the lookup was posted");
		vms_lock_dlm_set_requester_ops(NULL);
		vms_lock_cleanup();
		return;
	}
	ct_check(enq.to_directory && enq.dst_csid == CSID_DIRECTORY &&
		 enq.dir_hash_known,
		 "the lookup goes to CSID 2 carrying a hash the engine holds");

	/* The directory answers 0xf9: "nobody masters it -- you do". */
	ct_check_eq_u32(vms_lock_dlm_assume_mastery("F11B$sE09SYS", 0u, lkid),
			SS__NORMAL, "this node assumes mastery on the 0xf9");

	pthread_mutex_lock(&fm.lock);
	before = fm.posts;
	pthread_mutex_unlock(&fm.lock);
	ct_check(do_deq(&proc, lkid) == SS__NORMAL, "the last lock goes");
	if (!fm_wait_posts(before + 1, &rm)) {
		ct_check(0, "*** freeing the mastered resource posts something ***");
		vms_lock_dlm_set_requester_ops(NULL);
		vms_lock_cleanup();
		return;
	}
	ct_check_eq_u32(rm.op, VMS_DLM_POST_DIR_REMOVE,
			"*** it is the directory-entry removal ***");
	ct_check_eq_u32(rm.dst_csid, CSID_DIRECTORY,
			"... to the directory node that holds the entry");
	ct_check(strcmp(rm.resnam, "F11B$sE09SYS") == 0,
		 "... for the resource that went");
	ct_check(rm.dir_hash_known && rm.dir_hash == enq.dir_hash,
		 "... with the hash the lookup carried (R1)");
	ct_check(rm.res_group == enq.res_group &&
		 rm.res_acmode == enq.res_acmode,
		 "... and the identity the lookup carried (R1)");
	ct_check_eq_u32(rm.req_lkid, 0u,
			"it names no lock: the resource is gone");
	ct_check_eq_u32(vms_lock_dlm_dir_removes_posted(), 1u,
			"and the engine counted one removal posted");

	vms_lock_dlm_set_requester_ops(NULL);
	vms_lock_cleanup();
}

/* ...and NOTHING when this node is the directory itself, or not the master. */
static void e09_no_removal_without_a_remote_entry(void)
{
	struct vms_proc proc;
	uint32_t lkid = 0;
	int before;

	printf("--- rd vms-e09: no removal when no remote directory holds an "
	       "entry naming this node ---\n");
	configure_local_only();
	fm_init();
	if (vms_lock_init() != 0) {
		ct_check(0, "vms_lock_init");
		return;
	}
	fm_install();
	proc_init(&proc);

	(void)do_enq_computed(&proc, "F11B$sE09OWN", LCK_K_EXMODE, &lkid);
	pthread_mutex_lock(&fm.lock);
	before = fm.posts;
	pthread_mutex_unlock(&fm.lock);
	ct_check(do_deq(&proc, lkid) == SS__NORMAL, "the lock goes");
	usleep(50 * 1000);
	pthread_mutex_lock(&fm.lock);
	ct_check_eq_u32((uint32_t)fm.posts, (uint32_t)before,
			"this node is the directory: nothing goes on the wire");
	pthread_mutex_unlock(&fm.lock);

	vms_lock_dlm_set_requester_ops(NULL);
	vms_lock_cleanup();
}

/*
 * rd vms-c55: NO REMOVAL FOR AN ENTRY NO DIRECTORY EVER HELD. A resource this
 * node mastered while no remote directory was in play (before the cluster
 * committed a vector) was registered at nobody. When its last lock goes after
 * the vector names a remote directory, telling that node to forget it is a
 * removal VMS never sends: the real V7.3 answers cat-0x02 op-0x19 and
 * bugchecks LOCKMGRERR (4 of 4 captured crashes, 0 of ~190 clean removals).
 */
static void c55_no_removal_for_an_unregistered_entry(void)
{
	struct vms_proc proc;
	uint32_t lkid = 0;
	int before;

	printf("--- rd vms-c55: no removal for a resource no directory holds ---\n");
	configure_local_only();
	fm_init();
	if (vms_lock_init() != 0) {
		ct_check(0, "vms_lock_init");
		return;
	}
	fm_install();
	proc_init(&proc);

	(void)do_enq_computed(&proc, "F11B$sC55PRE", LCK_K_EXMODE, &lkid);
	configure_remote_directory();    /* the vector now names another node */
	pthread_mutex_lock(&fm.lock);
	before = fm.posts;
	pthread_mutex_unlock(&fm.lock);
	ct_check(do_deq(&proc, lkid) == SS__NORMAL, "the lock goes");
	usleep(50 * 1000);
	pthread_mutex_lock(&fm.lock);
	ct_check_eq_u32((uint32_t)fm.posts, (uint32_t)before,
			"*** a resource mastered before any directory held an "
			"entry for it is NOT removed from the directory ***");
	pthread_mutex_unlock(&fm.lock);

	vms_lock_dlm_set_requester_ops(NULL);
	vms_lock_cleanup();
}


/*
 * rd vms-8cb5: NO REMOVAL FOR AN ENTRY A STATE TRANSITION DISCARDED.
 *
 * The V0.7-15 LOCKMGRERR, replayed on the real engine. A directory node DID
 * hold this node's entry -- it answered the lookup 0xf9 -- and then a state
 * transition ran (OVMXB's addition). Phase 1 discards every directory entry
 * cluster-wide, a real master re-registers its own with op-0x0d, and OVMX sends
 * none, so the directory holds nothing for the resource afterwards. The vector
 * still names the SAME directory node, so the rd vms-c55 check passed and the
 * last $DEQ sent a removal for an entry the VAX no longer had: it answered
 * cat-0x02 op-0x19 17 ms later and bugchecked (capture frames 1722/1724 lookup
 * + 0xf9, epoch-4 rebuild, 2741 removal, 2743 op-0x19).
 */
static void p8cb5_no_removal_after_a_transition_discarded_the_entry(void)
{
	struct vms_proc proc;
	struct vms_dlm_proxy_post enq;
	uint32_t lkid = 0, st;
	int before;

	printf("--- rd vms-8cb5: no removal for an entry a state transition "
	       "discarded ---\n");
	configure_remote_directory();
	fm_init();
	if (vms_lock_init() != 0) {
		ct_check(0, "vms_lock_init");
		return;
	}
	fm_install();
	proc_init(&proc);

	st = do_enq_computed(&proc, "F11B$s8CB5SYS", LCK_K_EXMODE, &lkid);
	ct_check(st == SS__NORMAL && lkid != 0,
		 "$ENQ posts a lookup to the remote directory node");
	if (!fm_wait_posts(1, &enq)) {
		ct_check(0, "the lookup was posted");
		vms_lock_dlm_set_requester_ops(NULL);
		vms_lock_cleanup();
		return;
	}
	ct_check_eq_u32(vms_lock_dlm_assume_mastery("F11B$s8CB5SYS", 0u, lkid),
			SS__NORMAL, "the directory answers 0xf9: this node masters it");

	/* OVMXB's addition: the transition's Phase 1. */
	ct_check_eq_u32(vms_lock_dlm_directory_discarded(), 1u,
			"the transition forgets the one directory this node told");
	ct_check_eq_u32(vms_lock_dlm_directory_discarded(), 0u,
			"... once: a second transition has nothing left to forget");

	pthread_mutex_lock(&fm.lock);
	before = fm.posts;
	pthread_mutex_unlock(&fm.lock);
	ct_check(do_deq(&proc, lkid) == SS__NORMAL, "the last lock goes");
	usleep(50 * 1000);
	pthread_mutex_lock(&fm.lock);
	ct_check_eq_u32((uint32_t)fm.posts, (uint32_t)before,
			"*** a resource whose directory entry a transition "
			"discarded is NOT removed from that directory ***");
	pthread_mutex_unlock(&fm.lock);

	/* ...and the NEXT mastery, told after the transition, is removed as
	 * before: the record is forgotten, not the mechanism. */
	lkid = 0;
	(void)do_enq_computed(&proc, "F11B$s8CB5SYS", LCK_K_EXMODE, &lkid);
	if (!fm_wait_posts(before + 1, &enq)) {
		ct_check(0, "the re-lookup was posted");
		vms_lock_dlm_set_requester_ops(NULL);
		vms_lock_cleanup();
		return;
	}
	ct_check_eq_u32(vms_lock_dlm_assume_mastery("F11B$s8CB5SYS", 0u, lkid),
			SS__NORMAL, "a post-transition lookup is answered 0xf9");
	ct_check(do_deq(&proc, lkid) == SS__NORMAL, "the lock goes again");
	if (!fm_wait_posts(before + 2, &enq)) {
		ct_check(0, "*** an entry told AFTER the transition is removed ***");
	} else {
		ct_check_eq_u32(enq.op, VMS_DLM_POST_DIR_REMOVE,
				"an entry told AFTER the transition is removed");
	}

	vms_lock_dlm_set_requester_ops(NULL);
	vms_lock_cleanup();
}


/*
 * ==========================================================================
 * rd vms-326: A COUNTED, BINARY RESOURCE NAME IS ITS OWN RESOURCE.
 *
 * THE DEFECT THIS CLOSES, measured on a real cluster and in a real demo. VMS
 * names RMS's file-access lock
 *
 *     'RMS$' | 6 FID bytes | 0x02 | 12-byte space-padded volume label | 00 00 00
 *
 * -- 26 bytes with three NULs in it, on 1,130 real cat-0x02 frames
 * (tools/cluster/dlm_rms_name_hash_check.py). The executive keyed resources by a
 * NUL-TERMINATED C string, so the two names below -- the SAME file id on two
 * DIFFERENT volumes -- compared equal at their first NUL and became ONE
 * cluster-wide resource. Node A writing NETACP.LOG then refused node B's read
 * of a different file on another disk (rd vms-acf3), and the 7-byte truncation
 * is what went on the wire.
 *
 * WHAT IS PROVEN HERE, against the real engine:
 *   1. two names that differ only AFTER an embedded NUL are two resources --
 *      both $ENQ EX requests are granted;
 *   2. and that is not vacuous: the SAME name from another process at EX with
 *      NOQUEUE is refused SS$_NOTQUEUED, so these resources really do conflict;
 *   3. the POST the wire arm would transmit carries the COUNT (26) and all 26
 *      bytes -- read off the resource block by dlm_proxy_fill_post, the INV-6
 *      chokepoint -- and the two names' directory hashes DIFFER, so the two
 *      lookups go to the identity the cluster would compute for each;
 *   4. $GETLKI reads the 26-byte name back whole, not as its 7-byte prefix;
 *   5. a count outside 1..31 is SS$_IVBUFLEN, the refusal $ENQ makes on the
 *      descriptor.
 * ==========================================================================
 */

/* The measured RMS file-access name for (fid, volume label). `out` is 32. */
static uint32_t rms326_name(char *out, uint16_t fid_num, uint16_t fid_seq,
			    uint8_t fid_rvn, uint8_t fid_nmx,
			    const char *label)
{
	uint32_t i;

	memset(out, 0, 32);
	memcpy(out, "RMS$", 4);
	out[4] = (char)(fid_num & 0xffu);
	out[5] = (char)((fid_num >> 8) & 0xffu);
	out[6] = (char)(fid_seq & 0xffu);
	out[7] = (char)((fid_seq >> 8) & 0xffu);
	out[8] = (char)fid_rvn;
	out[9] = (char)fid_nmx;
	out[10] = (char)0x02;
	for (i = 0u; i < 12u; i++)
		out[11 + i] = (label[i] != '\0') ? label[i] : ' ';
	/* out[23..25] stay NUL -- the three the measured form ends with. */
	return 26u;
}

/* $ENQ a COUNTED name: the length is stated, exactly as $ENQ states the
 * descriptor's dsc$w_length (src/libvms/syssvc/sys_lock.c). */
static uint32_t do_enq_counted(struct vms_proc *proc, const char *resnam,
			       uint32_t resnam_len, uint32_t lkmode,
			       uint32_t flags, uint32_t *lkid_out)
{
	struct vms_enq_args a;

	memset(&a, 0, sizeof(a));
	a.lkmode = lkmode;
	a.flags = flags;
	memcpy(a.resnam, resnam, sizeof(a.resnam));
	a.resnam_len = resnam_len;
	vms_ioctl_enq(proc, (unsigned long)(void *)&a);
	if (lkid_out)
		*lkid_out = a.lkid;
	return a.status;
}

static void rms326_counted_binary_names(void)
{
	char n1[32], n2[32];
	struct vms_dlm_proxy_post p1, p2;
	struct vms_getlki_args gk;
	struct vms_proc proc1, proc2;
	uint32_t len, lkid1 = 0, lkid2 = 0, lkid3 = 0, st;

	printf("--- rd vms-326: a counted binary resource name is its own "
	       "resource ---\n");
	len = rms326_name(n1, 0x011cu, 1u, 0u, 0u, "SYSDSK1");
	(void)rms326_name(n2, 0x011cu, 1u, 0u, 0u, "VAX1DATA");
	ct_check(len == 26u && memcmp(n1, n2, 11) == 0 && n1[7] == '\0',
		 "the two names share their first 11 bytes and both carry a "
		 "NUL inside them");

	configure_remote_directory();
	fm_init();
	if (vms_lock_init() != 0) {
		ct_check(0, "vms_lock_init");
		return;
	}
	fm_install();
	proc_init(&proc1);
	proc_init(&proc2);

	/* (1) Two resources, not one. Both are mastered elsewhere here (the
	 * directory is another node), so each $ENQ posts and reports the
	 * request outstanding -- what matters is that there are TWO of them. */
	st = do_enq_counted(&proc1, n1, len, LCK_K_EXMODE, 0, &lkid1);
	ct_check(st == SS__NORMAL && lkid1 != 0,
		 "$ENQ on the SYSDSK1 name is accepted");
	ct_check(fm_wait_posts(1, &p1), "...and posted");
	st = do_enq_counted(&proc2, n2, len, LCK_K_EXMODE, 0, &lkid2);
	ct_check(st == SS__NORMAL && lkid2 != 0 && lkid2 != lkid1,
		 "*** $ENQ on the VAX1DATA name is a SECOND lock, not the same "
		 "resource ***");
	ct_check(fm_wait_posts(2, &p2), "...and posted on its own");

	/* (3) The post carries the COUNT and every byte, read off the RSB. */
	ct_check_eq_u32(p2.resnam_len, 26u,
			"*** the post states the name's 26-byte COUNT ***");
	ct_check(memcmp(p2.resnam, n2, 26) == 0,
		 "*** ...and carries all 26 bytes, NULs included ***");
	ct_check(p1.dir_hash_known && p2.dir_hash_known &&
		 p1.dir_hash != p2.dir_hash,
		 "*** and the two identities have DIFFERENT directory hashes: "
		 "the truncation had one ***");

	/* (4) $GETLKI reads the whole name back. */
	st = do_getlki(&proc1, lkid1, &gk);
	ct_check(st == SS__NORMAL, "$GETLKI on the first lock");
	ct_check_eq_u32(gk.resnam_len, 26u,
			"*** LKI$_RESNAM reads back 26 bytes ***");
	ct_check(memcmp(gk.resnam, n1, 26) == 0,
		 "*** ...byte-for-byte the name that was enqueued ***");

	/* (5) The refusals at the boundary. */
	ct_check_eq_u32(do_enq_counted(&proc1, n1, 32u, LCK_K_EXMODE, 0, NULL),
			SS__IVBUFLEN,
			"a 32-byte count is SS$_IVBUFLEN");
	ct_check_eq_u32(do_enq_counted(&proc1, n1, 99u, LCK_K_EXMODE, 0, NULL),
			SS__IVBUFLEN,
			"...and so is one past the field");

	vms_lock_dlm_set_requester_ops(NULL);
	vms_lock_cleanup();

	/*
	 * (2) THE NON-VACUITY CONTROL, on a node that masters its own
	 * resources: the same 26-byte name from a second process at EX with
	 * NOQUEUE must be REFUSED. If the counted key had made every name
	 * unique -- the opposite error -- this would be granted too.
	 */
	configure_local_only();
	fm_init();
	if (vms_lock_init() != 0) {
		ct_check(0, "vms_lock_init");
		return;
	}
	fm_install();
	proc_init(&proc1);
	proc_init(&proc2);

	st = do_enq_counted(&proc1, n1, len, LCK_K_EXMODE, 0, &lkid1);
	ct_check(st == SS__NORMAL, "the SYSDSK1 name is granted locally at EX");
	st = do_enq_counted(&proc2, n2, len, LCK_K_EXMODE, LCK_M_NOQUEUE,
			    &lkid2);
	ct_check(st == SS__NORMAL && lkid2 != 0,
		 "*** the VAX1DATA name is granted at EX at the same time: two "
		 "files, two resources ***");
	st = do_enq_counted(&proc2, n1, len, LCK_K_EXMODE, LCK_M_NOQUEUE,
			    &lkid3);
	ct_check_eq_u32(st, SS__NOTQUEUED,
			"*** and the SAME name is REFUSED -- the resources do "
			"conflict (the control that makes the two grants above "
			"mean something) ***");

	vms_lock_dlm_set_requester_ops(NULL);
	vms_lock_cleanup();
}

/* ================================================================
 * rd vms-b67a: A SUB-LOCK UNDER A PROXY PARENT
 *
 * WHAT WENT WRONG AT TWO REAL V7.3 VAXes (tests/lab/captures/
 * vms-c2b-ovmx-holder-20261021). OVMX held the ROOT of a tree a real VAX
 * mastered -- routed the full two-hop path, with that master's SDA showing the
 * MSTCPY. Its three SUB-locks then went to the DIRECTORY NODE under each sub
 * NAME's own derived hash, as if each were a root; the directory answered "no
 * entry"; and OVMX MASTERED THEM LOCALLY and reported them granted at CW. The
 * master's SDA lists no such locks. A grant no master gave, and one
 * sub-resource name mastered on two nodes at once.
 *
 * WHAT A REAL NODE DOES, published AND measured: only ROOT resources are in the
 * lock directory (Davis p. 6-29) and a resource TREE HAS ONE MASTER, so a lock
 * whose PARID names a parent goes to the PARENT's master. All 7 real sub-lock
 * requests in the corpus are addressed to the node that granted their parent,
 * none is answered 0xf9, and each names its parent by the pair (its own parent
 * handle, that parent's master handle) at body[36:44] -- byte-for-byte the pair
 * the parent's own grant carried (tools/cluster/dlm_sublock_census.py).
 *
 * These two cases drive the REAL engine for both halves of that: the route, and
 * the honest refusal when the parent cannot yet be named.
 * ================================================================ */
static void b67a_sublock_goes_to_the_parents_master(void)
{
	/* A real parent-master handle, from the 2026-10-22 driven arm: VAX1's
	 * master lock id for RMT9's root, which its SDA printed as the
	 * sub-lock's "Par. id: 3C000695". */
	const uint32_t PARENT_MASTER_LKID = 0x3c000695u;
	struct vms_dlm_proxy_post post, root_post;
	struct vms_proc proc;
	uint32_t root = 0, sub = 0, rootS0 = 0, st;

	printf("--- rd vms-b67a: a sub-lock under a PROXY parent goes to the "
	       "PARENT'S MASTER, never to the directory ---\n");
	configure_remote_directory();
	fm_init();
	if (vms_lock_init() != 0) {
		ct_check(0, "vms_lock_init");
		return;
	}
	fm_install();
	proc_init(&proc);

	/* (1) THE ROOT, routed the long way and GRANTED -- which is the only
	 *     thing that gives this node a parent handle to name. */
	st = do_enq(&proc, "RMT9", LCK_K_CRMODE, 0, &root);
	ct_check(st == SS__NORMAL && root != 0,
		 "the root $ENQ creates a proxy and posts a request");
	ct_check(fm_wait_posts(1, &post), "the root's request was posted");
	root_post = post;
	ct_check_eq_u32(post.dst_csid, CSID_DIRECTORY,
			"the ROOT's first request goes to the DIRECTORY node");
	ct_check(post.parent_own_lkid == 0u && post.parent_master_lkid == 0u,
		 "*** a ROOT request names NO parent -- both halves of "
		 "body[36:44] are 0, which is what a root MEANS on the wire "
		 "(74,730 of the corpus's 74,737 real requests) ***");
	st = deliver_grant(&proc, root, LCK_K_CRMODE, PARENT_MASTER_LKID,
			   "RMT9", NULL, 0, 0);
	ct_check_eq_u32(st, SS__NORMAL,
			"the master GRANTS the root and names its own handle");

	/* (2) THE SUB-LOCK. Nothing is learned for the sub NAME: its hash is
	 *     COMPUTED (rd vms-d63) from its identity and the root's held value
	 *     -- the value the tree's master finds the sub-RSB by. */
	{
		struct vms_enq_args a;

		memset(&a, 0, sizeof(a));
		a.lkmode = LCK_K_CWMODE;
		a.parid = root;
		strscpy(a.resnam, "S0", sizeof(a.resnam));
		vms_ioctl_enq(&proc, (unsigned long)(void *)&a);
		st = a.status;
		sub = a.lkid;
	}
	ct_check(st == SS__NORMAL && sub != 0,
		 "*** the sub-lock $ENQ is accepted with no hash LEARNED for "
		 "its name ***");
	ct_check(fm_wait_posts(2, &post), "the sub-lock's request was posted");
	ct_check_eq_u32(post.dst_csid, CSID_MASTER,
			"*** and it goes to the PARENT'S MASTER -- never to the "
			"directory, as 7 of 7 real sub-lock requests do ***");
	ct_check_eq_u32(post.to_directory, 0u,
			"  ...and it is NOT a directory lookup");
	ct_check_eq_u32(post.parent_own_lkid, root,
			"*** body[36:40] is OUR OWN handle for the parent, read "
			"off the parent LKB ***");
	ct_check_eq_u32(post.parent_master_lkid, PARENT_MASTER_LKID,
			"*** body[40:44] is the handle THE PARENT'S MASTER gave "
			"it -- the pair that parent's own grant carried ***");
	{
		uint32_t want = 0u;

		ct_check(root_post.dir_hash_known &&
			 vms_dlm_sub_name_hash_proven(root_post.dir_hash,
						      post.res_group,
						      post.res_acmode,
						      (const uint8_t *)"S0", 2u,
						      &want) == VMS_DLM_HASH_OK,
			 "  the root carried its value; the sub hash is defined");
		ct_check(post.dir_hash_known && post.dir_hash == want,
			 "*** and it carries the SUB's hash, off the root's value "
			 "(rd vms-d63; the function is VAX2's own on S0 under RMT9, "
			 "b67a frame 235 -- test_dlm_hash) ***");
	}
	ct_check(strcmp(post.resnam, "S0") == 0,
		 "the posted name is the sub-resource's own");
	ct_check_eq_u32(post.lkmode, LCK_K_CWMODE,
			"body[30] is the sub-lock's own requested mode");

	/* (3) IT IS A SUB-RESOURCE, not a second root called S0. Asked the way
	 *     that can tell them apart: a ROOT $ENQ for the same name, with a
	 *     hash learned for it, still routes through the DIRECTORY and still
	 *     names no parent -- so it is a different resource block. */
	st = do_enq(&proc, "S0", LCK_K_CRMODE, 0, &rootS0);
	ct_check(st == SS__NORMAL && rootS0 != 0 && rootS0 != sub,
		 "a ROOT $ENQ for the same name gets its own lock");
	ct_check(fm_wait_posts(3, &post), "its request was posted too");
	ct_check_eq_u32(post.dst_csid, CSID_DIRECTORY,
			"*** and THAT one goes to the DIRECTORY: the sub-resource "
			"under RMT9 and the root called S0 are different "
			"resources, so the sub-lock was not named at the root ***");
	ct_check(post.parent_own_lkid == 0u && post.parent_master_lkid == 0u,
		 "  ...naming no parent, as a root does");
}

/*
 * ...AND THE OTHER HALF: a parent this node holds as a proxy but has NO master
 * handle for yet (its grant has not arrived) cannot carry a sub-lock at all.
 * body[40:44] = 0 is what a ROOT record means, so a master receiving one for a
 * sub-lock would create a SECOND root for the name. Refused honestly, and
 * NOTHING is posted.
 */
static void b67a_sublock_refuses_a_parent_with_no_master_handle(void)
{
	struct vms_proc proc;
	uint32_t root = 0, sub = 0, st;
	int posts_before;

	printf("--- rd vms-b67a: a sub-lock under a parent with no master "
	       "handle is REFUSED, not sent ---\n");
	configure_remote_directory();
	fm_init();
	if (vms_lock_init() != 0) {
		ct_check(0, "vms_lock_init");
		return;
	}
	fm_install();
	proc_init(&proc);

	/* The root is POSTED and still PENDING: no grant has arrived, so this
	 * node holds no handle the master would recognise for it. */
	st = do_enq(&proc, "RMTA", LCK_K_CRMODE, 0, &root);
	ct_check(st == SS__NORMAL && root != 0, "the root $ENQ is outstanding");
	ct_check(fm_wait_posts(1, NULL), "its request was posted");
	pthread_mutex_lock(&fm.lock);
	posts_before = fm.posts;
	pthread_mutex_unlock(&fm.lock);

	{
		struct vms_enq_args a;

		memset(&a, 0, sizeof(a));
		a.lkmode = LCK_K_CWMODE;
		a.parid = root;
		strscpy(a.resnam, "S1", sizeof(a.resnam));
		vms_ioctl_enq(&proc, (unsigned long)(void *)&a);
		st = a.status;
		sub = a.lkid;
	}
	ct_check_eq_u32(st, SS__IVLOCKID,
			"*** a sub-lock under a parent whose grant has not "
			"arrived is REFUSED ***");
	ct_check_eq_u32(sub, 0u, "  ...and no lock handle is returned");
	{
		int posts_after;

		pthread_mutex_lock(&fm.lock);
		posts_after = fm.posts;
		pthread_mutex_unlock(&fm.lock);
		ct_check_eq_u32((uint32_t)posts_after, (uint32_t)posts_before,
				"*** and NOTHING WAS POSTED: a zero at "
				"body[40:44] reads to the master as a ROOT and "
				"would create a second root for the name ***");
	}
}


/*
 * ==========================================================================
 * rd vms-326: THE EXECUTIVE TAKES THE RMS FILE-ACCESS LOCK, AND USERSPACE
 * CANNOT REACH ITS IDENTITY.
 *
 * The access mode is part of a resource's IDENTITY -- the directory hash is
 * computed over it -- and a real VAX's RMS file-access lock is (UIC group 0,
 * access mode 1 = EXECUTIVE) on all 1,130 captured frames, because on a real
 * VAX RMS runs AT executive mode. OVMX's RMS is a userspace library at mode 3,
 * so a lock it took for itself would be a DIFFERENT RESOURCE from the VAX's:
 * the two would not contend and both nodes could hold EX on one file.
 *
 * The ruling (conductor, 2026-10-22) is that the EXECUTIVE takes this lock on
 * RMS's behalf and assigns the identity, and that no caller-supplied access
 * mode goes on the $ENQ ABI -- a process that could claim mode 1 could forge or
 * steal another's RMS file locks. This proves both halves against the real
 * engine: what the executive's own enqueue puts on the wire, and that the
 * ioctl path cannot produce it.
 * ==========================================================================
 */
static void rms326_the_executive_takes_the_file_lock(void)
{
	struct vms_dlm_proxy_post post;
	struct vms_proc proc1, proc2;
	uint8_t want[VMS_RMS_LOCKNAME_LEN];
	uint32_t lkid1 = 0, lkid2 = 0, lkid3 = 0, st, before;

	printf("--- rd vms-326: the EXECUTIVE takes the file-access lock, at "
	       "the identity a real VAX uses ---\n");
	ct_check(vms_rms_lockname(284u, 1u, 0u, 0u, "SYSDSK1", 7u, want,
				  (uint32_t)sizeof(want)) ==
		 VMS_RMS_LOCKNAME_LEN,
		 "the measured 26-byte name for (284,1,0) on SYSDSK1");

	configure_remote_directory();
	fm_init();
	if (vms_lock_init() != 0) {
		ct_check(0, "vms_lock_init");
		return;
	}
	fm_install();
	proc_init(&proc1);
	proc_init(&proc2);
	/* A realistic user-mode process: UIC group 20, access mode USER. */
	proc1.uic = (20u << 16) | 7u;
	proc1.current_mode = 3u;
	proc2.uic = proc1.uic;
	proc2.current_mode = 3u;

	/* (1) WHAT THE EXECUTIVE PUTS ON THE WIRE. */
	st = vms_lock_rms_file_enq(&proc1, 284u, 1u, 0u, 0u, "SYSDSK1", 7u,
				   LCK_K_EXMODE, LCK_M_NOQUEUE, &lkid1);
	ct_check(st == SS__NORMAL && lkid1 != 0,
		 "the executive's file-access $ENQ is accepted");
	if (!fm_wait_posts(1, &post)) {
		ct_check(0, "it was posted");
		vms_lock_dlm_set_requester_ops(NULL);
		vms_lock_cleanup();
		return;
	}
	ct_check_eq_u32(post.resnam_len, VMS_RMS_LOCKNAME_LEN,
			"*** the post carries the 26-byte count ***");
	ct_check(memcmp(post.resnam, want, VMS_RMS_LOCKNAME_LEN) == 0,
		 "*** ...and the exact bytes a real VAX sends for that file ***");
	ct_check_eq_u32((uint32_t)post.res_group, 0u,
			"*** at UIC group 0 -- not the process's group 20 ***");
	ct_check_eq_u32((uint32_t)post.res_acmode, 1u,
			"*** and ACCESS MODE 1 (executive) -- not the "
			"process's mode 3 ***");

	/* (2) THE SAME 26 BYTES THROUGH THE IOCTL PATH ARE A DIFFERENT
	 *     RESOURCE: userspace cannot name the executive's. */
	st = do_enq_counted(&proc2, (const char *)want, VMS_RMS_LOCKNAME_LEN,
			    LCK_K_EXMODE, LCK_M_NOQUEUE, &lkid2);
	ct_check(st == SS__NORMAL && lkid2 != 0,
		 "a process $ENQs the same 26 bytes and is granted");
	ct_check(fm_wait_posts(2, &post), "...and that posts too");
	ct_check(memcmp(post.resnam, want, VMS_RMS_LOCKNAME_LEN) == 0,
		 "the name on the wire is the same 26 bytes");
	ct_check(post.res_group == 20u && post.res_acmode == 3u,
		 "*** but at the PROCESS's identity (group 20, mode 3): a "
		 "user-mode caller cannot claim the executive's ***");

	vms_lock_dlm_set_requester_ops(NULL);
	vms_lock_cleanup();

	/* (3) IT REALLY SERIALIZES, on a node that masters its own resources:
	 *     two accesses of ONE file conflict, two files never do. */
	configure_local_only();
	fm_init();
	if (vms_lock_init() != 0) {
		ct_check(0, "vms_lock_init");
		return;
	}
	fm_install();
	proc_init(&proc1);
	proc_init(&proc2);

	st = vms_lock_rms_file_enq(&proc1, 284u, 1u, 0u, 0u, "SYSDSK1", 7u,
				   LCK_K_EXMODE, LCK_M_NOQUEUE, &lkid1);
	ct_check(st == SS__NORMAL, "file (284,1,0) on SYSDSK1 is granted EX");
	st = vms_lock_rms_file_enq(&proc2, 284u, 1u, 0u, 0u, "SYSDSK1", 7u,
				   LCK_K_EXMODE, LCK_M_NOQUEUE, &lkid2);
	ct_check_eq_u32(st, SS__NOTQUEUED,
			"*** a second access of the SAME file is refused -- the "
			"lock serializes ***");
	st = vms_lock_rms_file_enq(&proc2, 284u, 1u, 0u, 0u, "VAX1DATA", 8u,
				   LCK_K_EXMODE, LCK_M_NOQUEUE, &lkid3);
	ct_check(st == SS__NORMAL && lkid3 != 0,
		 "*** ...while the same file id on ANOTHER VOLUME is granted: "
		 "the collision rd vms-acf3 measured is gone ***");

	/* (4) NO LABEL, NO LOCK -- and it is counted, not silent. */
	before = vms_lock_rms_file_enq_no_label();
	ct_check_eq_u32(vms_lock_rms_file_enq(&proc1, 284u, 1u, 0u, 0u, NULL,
					      0u, LCK_K_EXMODE, LCK_M_NOQUEUE,
					      &lkid3),
			SS__BADPARAM,
			"a file on a volume with no label takes NO lock");
	ct_check_eq_u32(vms_lock_rms_file_enq_no_label(), before + 1u,
			"*** ...and the refusal is COUNTED, so a node taking no "
			"file locks is visible ***");

	vms_lock_dlm_set_requester_ops(NULL);
	vms_lock_cleanup();
}

/* ================================================================
 * rd vms-3ea: AN NL REQUEST THE MASTER GRANTS WAKES ITS $ENQW.
 *
 * MEASURED (diagnostic run 41389303326, the 2-node CLUSTER_CONFIG_LAN e2e):
 * node B's $MOUNT of a volume whose label node A already had mounted never
 * returned. CNXTRACE on B read `requests sent=1 grants received=1
 * proxy_lkbs=1` and on A `received=1 grants sent=1`: the master answered,
 * the wire arm took the grant -- and the $ENQW of the standing F11B$v<label>
 * lock (NL) slept on. The engine's grant receive woke a waiter only for a
 * mode ABOVE NL, because its ioctl ancestry used NL to mean "queued-reply".
 * The wire arm never hands it a queued reply (the FSM's 0xfb event calls no
 * grant_recv), so through that door an NL grant IS a grant.
 *
 * Driven exactly as the MOUNT path drives it: vms_lock_acp_vol_standing on a
 * thread, the master's grant through vms_lock_dlm_proxy_grant_recv -- the
 * door the wire arm uses -- carrying no mode (38 of 38 real grants clear
 * body[30]). The wait is bounded HERE, in the test, so a regression fails
 * instead of hanging the suite.
 * ================================================================ */
struct standing_result {
	struct vms_proc *proc;
	uint32_t         status;
	uint32_t         lkid;
	int              remote;
	volatile int     done;
};

static void *standing_thread(void *arg)
{
	struct standing_result *r = arg;

	wire_learn("F11B$vOVMXDATA");
	r->status = vms_lock_acp_vol_standing(r->proc, "F11B$vOVMXDATA",
					      &r->lkid, &r->remote);
	r->done = 1;
	return NULL;
}

static void e3ea_nl_grant_wakes_the_standing_lock(void)
{
	struct vms_dlm_proxy_post post;
	struct vms_dlm_proxy_grant g;
	struct standing_result sr;
	struct vms_proc proc;
	pthread_t th;
	int i;

	printf("--- rd vms-3ea: the master's grant of an NL $ENQW wakes it ---\n");
	configure_remote_directory();
	fm_init();
	if (vms_lock_init() != 0) {
		ct_check(0, "vms_lock_init");
		return;
	}
	fm_install();
	proc_init(&proc);

	memset(&sr, 0, sizeof(sr));
	sr.proc = &proc;
	if (pthread_create(&th, NULL, standing_thread, &sr) != 0) {
		ct_check(0, "pthread_create for the standing-lock $ENQW");
		vms_lock_cleanup();
		return;
	}
	ct_check(fm_wait_posts(1, &post),
		 "the standing NL request was POSTED to the cluster");
	ct_check_eq_u32(post.lkmode, LCK_K_NLMODE, "the posted mode is NL");
	usleep(30 * 1000);
	ct_check(!sr.done, "the $ENQW is asleep until the master answers");

	/* The master's grant, as the wire arm's FSM hands it to the engine. */
	memset(&g, 0, sizeof(g));
	g.req_lkid = post.req_lkid;
	g.master_lkid = 0x00006666u;
	g.master_csid = CSID_MASTER;
	ct_check_eq_u32(vms_lock_dlm_proxy_grant_recv(&g), SS__NORMAL,
			"the master's GRANT of the NL request is accepted");

	for (i = 0; i < 400 && !sr.done; i++)
		usleep(5 * 1000);
	ct_check(sr.done,
		 "*** the NL $ENQW WOKE on the master's grant (was: slept forever, "
		 "node B's MOUNT hang) ***");
	if (!sr.done) {
		/* The waiter cannot be unblocked; leave it rather than tear the
		 * engine down under a sleeping thread. The check above failed. */
		pthread_detach(th);
		return;
	}
	pthread_join(th, NULL);
	ct_check(sr.status == SS__NORMAL && sr.lkid == post.req_lkid,
		 "the standing lock is granted, under the proxy's own handle");

	/* The refusal path's release: a DEQ posted to the master, never waited
	 * on, and the proxy is gone. */
	ct_check_eq_u32(vms_lock_acp_vol_release(&proc, sr.lkid), SS__NORMAL,
			"the refusal path's release returns without waiting");
	ct_check(fm_wait_posts(2, &post), "the release was posted");
	ct_check_eq_u32(post.op, VMS_DLM_OP_DEQ, "posted op is DEQ");
	ct_check_eq_u32(post.master_lkid, 0x00006666u,
			"the release names the master's handle, as the master gave it");
	ct_check_eq_u32(post.dst_csid, CSID_MASTER,
			"the release is addressed to the master");
	ct_check_eq_u32(do_deq(&proc, sr.lkid), SS__IVLOCKID,
			"the proxy is gone after the release");

	vms_lock_dlm_set_requester_ops(NULL);
	vms_lock_cleanup();
}

/* ================================================================
 * rd vms-3ea: NODE B'S WHOLE SIDE OF THE 2-NODE E2E, REFUSED THEN ADMITTED.
 *
 * MEASURED (diagnostic run 41401687365): after node A dismounted OVMXDATA,
 * node B's second MOUNT was refused again -- A, the label's DIRECTORY,
 * holding nothing, served B's lookup as master. The directory half of the fix
 * is the wire arm's (test_dlm_scs_arm.c); this is the requester half it
 * relies on, driven through the doors the wire arm uses:
 *   1. B's first standing lock is granted by A as master: a PROXY (refused).
 *   2. B releases it -- and holds nothing, so B's next $ENQ must ask the
 *      DIRECTORY again, not go straight to A as a master it remembers.
 *   3. The directory answers "you master it" (0xf9 -> assume_mastery): the
 *      lock is LOCAL, not a proxy, and the MOUNT is admitted.
 *   4. B's DISMOUNT tells the directory to drop the entry it was given.
 * ================================================================ */
static int standing_wait(struct standing_result *sr)
{
	int i;

	for (i = 0; i < 400 && !sr->done; i++)
		usleep(5 * 1000);
	return sr->done;
}

static void e3ea_refused_then_admitted_after_the_label_is_freed(void)
{
	struct vms_dlm_proxy_post post;
	struct vms_dlm_proxy_grant g;
	struct standing_result sr;
	struct vms_proc proc;
	pthread_t th;
	int n;

	printf("--- rd vms-3ea: B refused while A holds the label, admitted "
	       "after ---\n");
	configure_remote_directory();
	fm_init();
	if (vms_lock_init() != 0) {
		ct_check(0, "vms_lock_init");
		return;
	}
	fm_install();
	proc_init(&proc);

	/* 1. A holds the label: its grant makes B's standing lock a proxy. */
	memset(&sr, 0, sizeof(sr));
	sr.proc = &proc;
	if (pthread_create(&th, NULL, standing_thread, &sr) != 0) {
		ct_check(0, "pthread_create (first MOUNT)");
		vms_lock_cleanup();
		return;
	}
	ct_check(fm_wait_posts(1, &post) && post.to_directory &&
		 post.dst_csid == CSID_DIRECTORY,
		 "B's first standing lock asks the label's DIRECTORY");
	memset(&g, 0, sizeof(g));
	g.req_lkid = post.req_lkid;
	g.master_lkid = 0x00007777u;
	g.master_csid = CSID_DIRECTORY;   /* the directory is the master: it holds */
	ct_check_eq_u32(vms_lock_dlm_proxy_grant_recv(&g), SS__NORMAL,
			"A, directory and master, grants it");
	if (!standing_wait(&sr)) {
		ct_check(0, "the first standing $ENQW woke");
		pthread_detach(th);
		return;
	}
	pthread_join(th, NULL);
	ct_check(sr.status == SS__NORMAL && sr.remote == 1,
		 "the granted lock is a PROXY: VOLALRMNT");
	ct_check_eq_u32(vms_lock_acp_vol_release(&proc, sr.lkid), SS__NORMAL,
			"the refusal releases it");
	ct_check(fm_wait_posts(2, &post) && post.op == VMS_DLM_POST_DEQ,
		 "  (a DEQ to the master)");

	/* 2./3. A has dismounted; B's MOUNT again. */
	memset(&sr, 0, sizeof(sr));
	sr.proc = &proc;
	if (pthread_create(&th, NULL, standing_thread, &sr) != 0) {
		ct_check(0, "pthread_create (second MOUNT)");
		vms_lock_cleanup();
		return;
	}
	ct_check(fm_wait_posts(3, &post), "B's second standing lock is posted");
	ct_check(post.op == VMS_DLM_POST_ENQ && post.to_directory &&
		 post.dst_csid == CSID_DIRECTORY,
		 "*** it asks the DIRECTORY again: B kept no master for a "
		 "resource it holds nothing on ***");
	ct_check_eq_u32(vms_lock_dlm_assume_mastery("F11B$vOVMXDATA", 0u,
						    post.req_lkid),
			SS__NORMAL,
			"the directory answers 0xf9: nobody holds it, B masters it");
	if (!standing_wait(&sr)) {
		ct_check(0, "the second standing $ENQW woke");
		pthread_detach(th);
		return;
	}
	pthread_join(th, NULL);
	ct_check(sr.status == SS__NORMAL && sr.lkid != 0u && sr.remote == 0,
		 "*** the lock is LOCAL, not a proxy: the MOUNT is admitted ***");

	/* 4. B's DISMOUNT: the entry the directory gave it goes. */
	pthread_mutex_lock(&fm.lock);
	n = fm.posts;
	pthread_mutex_unlock(&fm.lock);
	ct_check_eq_u32(vms_lock_acp_vol_release(&proc, sr.lkid), SS__NORMAL,
			"B dismounts");
	ct_check(fm_wait_posts(n + 1, &post) &&
		 post.op == VMS_DLM_POST_DIR_REMOVE &&
		 post.dst_csid == CSID_DIRECTORY,
		 "*** and tells the directory to drop B's entry ***");

	vms_lock_dlm_set_requester_ops(NULL);
	vms_lock_cleanup();
}

/* ================================================================
 * rd vms-d63: THE XQP'S PER-FILE SERIALIZATION LOCK, ON A VOLUME A VAX
 * MASTERS.
 *
 * The lab (tests/lab/captures/vms-5fa-shared-volume-r2-20261102): OVMX
 * appended to EVAC.DAT and rewrote its header on a volume VAX1 serves and
 * masters, and never touched F11B$s -- so VAX1's cached header kept its old
 * EOF and VAX1 wrote over OVMX's records. Driven here through the doors the
 * ACP uses (vms_lock_acp_file_ser / _release), with the volume's tree mastered
 * by another node:
 *   1. the parent: NL on F11B$vEVAC5FA, at (group 0, KERNEL), to the directory;
 *   2. the file's lock: 'F11B$s' + LE32(12), COUNTED (10 bytes, NULs inside),
 *      PW with LCK$M_VALBLK, a SUB-lock -- addressed to the tree's MASTER
 *      with the parent pair, never to the directory;
 *   3. the master's grant hands out the value block (2,1), and the caller
 *      gets exactly that;
 *   4. the release WRITES the block the ACP computed -- (3,1), the header
 *      counter stepped -- on the $DEQ to the master, marked written; the
 *      parent's release writes nothing.
 * ================================================================ */
#define D63_VRES      "F11B$vEVAC5FA     "   /* 18 bytes, as VAX1's SDA */
#define D63_FID       12u                    /* EVAC.DAT (12,1,0)       */
#define D63_V_MASTER  0x00006a01u
#define D63_S_MASTER  0x00006a02u

struct d63_take {
	struct vms_proc *proc;
	uint8_t          vb[16];
	uint32_t         par;
	uint32_t         lkid;
	uint32_t         status;
	volatile int     done;
};

static void *d63_take_thread(void *arg)
{
	struct d63_take *t = arg;

	t->status = vms_lock_acp_file_ser(t->proc, D63_VRES, 18u, D63_FID,
					  t->vb, &t->par, &t->lkid);
	t->done = 1;
	return NULL;
}

/* ================================================================
 * rd vms-d63: THE F11B$s VALUE-BLOCK RULES ARE THE CAPTURED ONES.
 * Every vector is a real (granted, released) pair off
 * tests/lab/captures/vms-b20-mscp-read-20261011/mscp-read-write.pcap
 * (tools/cluster/f11b_ser_valblk_census.py (b) pins the same three).
 * ================================================================ */
static void d63_value_block_rules_are_the_captured_ones(void)
{
	static const struct {
		uint32_t gh, gd;      /* granted (header, data) */
		int hdr, data;        /* what the holder changed */
		uint32_t rh, rd;      /* released                */
		const char *what;
	} v[] = {
		{ 0, 0, 1, 0, 2, 1, "file 13 created: (0,0) + header -> (2,1)" },
		{ 2, 1, 1, 0, 3, 1, "file 13 closed: (2,1) + header -> (3,1)" },
		{ 1, 3, 0, 1, 1, 4, "the MFD takes the entry: (1,3) + data -> (1,4)" },
		{ 0, 0, 0, 0, 1, 1, "a file only looked at: (0,0) -> (1,1)" },
		{ 3, 1, 0, 0, 3, 1, "a holder that changed nothing writes back what it got" },
	};
	uint8_t name[16];
	uint32_t i;

	printf("--- rd vms-d63: the F11B$s value-block rules are the captured ones ---\n");
	for (i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
		uint8_t vb[16];

		memset(vb, 0xEE, sizeof(vb));
		vms_f11b_ser_wr32(vb, v[i].gh);
		vms_f11b_ser_wr32(vb + 4, v[i].gd);
		vms_f11b_ser_next(vb, v[i].hdr, v[i].data);
		ct_check(vms_f11b_ser_hdr_seq(vb) == v[i].rh &&
			 vms_f11b_ser_data_seq(vb) == v[i].rd &&
			 vb[8] == 0 && vb[15] == 0, v[i].what);
	}
	{
		uint8_t vb[16];

		memset(vb, 0, sizeof(vb));
		vms_f11b_ser_wr32(vb, 0xffffffffu);
		vms_f11b_ser_wr32(vb + 4, 7u);
		vms_f11b_ser_next(vb, 1, 0);
		ct_check(vms_f11b_ser_hdr_seq(vb) == 1u,
			 "a wrapping counter never lands on 0, the forgotten-resource value");
	}
	ct_check(vms_f11b_ser_name(0x0001042au, name, sizeof(name)) == 10u &&
		 memcmp(name, "F11B$s\x2a\x04\x01\x00", 10) == 0,
		 "the name is 'F11B$s' + LE32(num | nmx << 16), as VAX1's SDA "
		 "shows 'F11B$s*.' Length 10");
	ct_check(vms_f11b_ser_name(12u, name, 9u) == 0u,
		 "and a buffer too small for it is refused");
}

static void d63_file_ser_lock_on_a_vax_mastered_volume(void)
{
	static const uint8_t want_name[10] = { 'F', '1', '1', 'B', '$', 's',
					       12, 0, 0, 0 };
	static const uint8_t granted[16] = { 2, 0, 0, 0, 1, 0, 0, 0 };
	static const uint8_t written[16] = { 3, 0, 0, 0, 1, 0, 0, 0 };
	struct vms_dlm_proxy_post post, sub_post;
	struct vms_dlm_proxy_grant g;
	struct d63_take t;
	struct vms_proc proc;
	uint8_t vb[16];
	pthread_t th;
	int i;

	printf("--- rd vms-d63: the F11B$s lock on a VAX-mastered volume ---\n");
	configure_remote_directory();
	fm_init();
	if (vms_lock_init() != 0) {
		ct_check(0, "vms_lock_init");
		return;
	}
	fm_install();
	proc_init(&proc);
	/* the value OVMX's own root request carried and VAX1 echoed (r5 frames
	 * 3493/3494) */
	(void)vms_lock_dlm_learn_dir_hash(D63_VRES, 18u, 0u, 0u, 0xa0261e5fu);

	memset(&t, 0, sizeof(t));
	t.proc = &proc;
	if (pthread_create(&th, NULL, d63_take_thread, &t) != 0) {
		ct_check(0, "pthread_create");
		vms_lock_cleanup();
		return;
	}

	/* 1. the parent */
	ct_check(fm_wait_posts(1, &post), "the parent's request was posted");
	ct_check(post.op == VMS_DLM_POST_ENQ && post.lkmode == LCK_K_NLMODE,
		 "  an NL $ENQ");
	ct_check(post.resnam_len == 18u &&
		 memcmp(post.resnam, D63_VRES, 18u) == 0,
		 "  on F11B$v + the 12-byte padded label, 18 bytes");
	ct_check(post.res_group == 0u && post.res_acmode == 0u,
		 "*** at (UIC group 0, KERNEL mode): the XQP's identity, not the "
		 "issuing process's ***");
	ct_check(post.to_directory && post.dst_csid == CSID_DIRECTORY,
		 "  asked of the label's directory");
	memset(&g, 0, sizeof(g));
	g.req_lkid = post.req_lkid;
	g.master_lkid = D63_V_MASTER;
	g.master_csid = CSID_MASTER;
	ct_check_eq_u32(vms_lock_dlm_proxy_grant_recv(&g), SS__NORMAL,
			"the master grants the parent");

	/* 2. the file's lock */
	ct_check(fm_wait_posts(2, &sub_post), "the file's lock was posted");
	ct_check(sub_post.op == VMS_DLM_POST_ENQ &&
		 sub_post.lkmode == LCK_K_PWMODE &&
		 (sub_post.flags & LCK_M_VALBLK),
		 "*** a PW $ENQ with LCK$M_VALBLK ***");
	ct_check(sub_post.resnam_len == 10u &&
		 memcmp(sub_post.resnam, want_name, 10u) == 0,
		 "*** named 'F11B$s' + 0c 00 00 00, COUNTED: 10 bytes with "
		 "their NULs ***");
	ct_check(sub_post.res_group == 0u && sub_post.res_acmode == 0u,
		 "  at (UIC group 0, KERNEL mode)");
	ct_check(!sub_post.to_directory && sub_post.dst_csid == CSID_MASTER,
		 "*** a SUB-lock: addressed to the tree's MASTER, not the "
		 "directory ***");
	ct_check(sub_post.parent_master_lkid == D63_V_MASTER &&
		 sub_post.parent_own_lkid == post.req_lkid,
		 "  naming its parent by the pair (own handle, master's handle)");
	{
		uint32_t want = 0u;

		ct_check(vms_dlm_sub_name_hash_proven(0xa0261e5fu, 0u, 0u,
						      want_name, 10u, &want) ==
			 VMS_DLM_HASH_OK, "  the proven sub hash is defined here");
		ct_check(sub_post.dir_hash_known && sub_post.dir_hash == want &&
			 want != 0u,
			 "*** and carrying the SUB's hash, off its parent's held value "
			 "-- the value VAX1 finds its own F11B$s<12> RSB by, never the "
			 "zero that made it grant a fresh RSB (vms-5fa r5) ***");
	}

	/* 3. the grant hands out the value block */
	memset(&g, 0, sizeof(g));
	g.req_lkid = sub_post.req_lkid;
	g.master_lkid = D63_S_MASTER;
	g.master_csid = CSID_MASTER;
	g.valblk_present = 1u;
	memcpy(g.valblk, granted, 16);
	g.valblk_seq = 5u;
	ct_check_eq_u32(vms_lock_dlm_proxy_grant_recv(&g), SS__NORMAL,
			"the master grants the file's lock, with its value block");
	for (i = 0; i < 400 && !t.done; i++)
		usleep(5 * 1000);
	ct_check(t.done, "vms_lock_acp_file_ser returned");
	if (!t.done) {
		pthread_detach(th);
		return;
	}
	pthread_join(th, NULL);
	ct_check_eq_u32(t.status, SS__NORMAL, "  SS$_NORMAL");
	ct_check(memcmp(t.vb, granted, 16) == 0,
		 "*** the caller holds the MASTER's value block (2,1) ***");
	ct_check(t.par == post.req_lkid && t.lkid == sub_post.req_lkid,
		 "  and both handles");

	/* 4. the release writes the ACP's next block */
	memcpy(vb, t.vb, 16);
	vms_f11b_ser_next(vb, 1, 0);
	ct_check(memcmp(vb, written, 16) == 0,
		 "the ACP's next block after a header write is (3,1)");
	ct_check_eq_u32(vms_lock_acp_file_ser_release(&proc, t.par, t.lkid, vb),
			SS__NORMAL, "the release");
	ct_check(fm_wait_posts(4, NULL), "two releases were posted");
	pthread_mutex_lock(&fm.lock);
	post = fm.last;
	pthread_mutex_unlock(&fm.lock);
	ct_check(post.op == VMS_DLM_POST_DEQ && post.req_lkid == t.par &&
		 !post.write_valblk,
		 "  the parent's NL release writes nothing");
	pthread_mutex_lock(&fm.lock);
	sub_post = fm.hist[2];
	i = fm.posts;
	pthread_mutex_unlock(&fm.lock);
	ct_check(i == 4, "  exactly four posts: 2 $ENQ, 2 $DEQ");
	ct_check(sub_post.op == VMS_DLM_POST_DEQ && sub_post.req_lkid == t.lkid &&
		 sub_post.master_lkid == D63_S_MASTER &&
		 sub_post.dst_csid == CSID_MASTER,
		 "  the file's lock is released FIRST, at its master");
	ct_check(sub_post.write_valblk == 1u,
		 "*** and its release is MARKED as writing the value block ***");
	ct_check(memcmp(sub_post.valblk, written, 16) == 0,
		 "*** carrying (3,1): the header counter VAX1 will compare with "
		 "the 2 it cached -- the rd vms-d63 fix ***");
	ct_check_eq_u32(do_deq(&proc, t.lkid), SS__IVLOCKID,
			"  the file's lock is gone");
	ct_check_eq_u32(do_deq(&proc, t.par), SS__IVLOCKID,
			"  and the parent");

	vms_lock_dlm_set_requester_ops(NULL);
	vms_lock_cleanup();
}

/* ================================================================
 * rd vms-623: THE F11B$s LOCK ON THIS NODE'S OWN VOLUME SURVIVES THE CLUSTER
 * ASSIGNING THIS NODE ITS CSID.
 *
 * The cluster web demo's Node A (V0.7-15 preflight on a30f53d81) booted its
 * own system disk before it joined, with the substrate's placeholder CSID 1.
 * Every ACP access takes the XQP's F11B$s<fid> sub-lock under the volume's
 * F11B$v tree (rd vms-d63), which THIS node masters. The engine looked the
 * SUB's name up in its own lock directory as if it were a root and claimed
 * it there under CSID 1; when the join assigned 0x00010002 the next lookup
 * found that entry, took it for another system's mastery with no hash, and
 * refused the $ENQ SS$_UNSUPPORTED -- IO$_ACCESS failed and IMGACT reported
 * %IMGACT-F-IMGNOTFND for DCL.EXE. Only ROOT resources are in a directory
 * (Davis p. 6-29); a sub of a tree mastered here is mastered here.
 *
 * The directory here is the smallest faithful stand-in for the arm's
 * (vms_dlm_scs.c dlm_arm_eng_dir_local_lookup / _claim_self): it records a
 * claim under the CSID the engine holds at the time, and answers a lookup
 * with that master, `is_self` only when it equals the CSID held now.
 * ================================================================ */
#define E623_VRES   "F11B$vOVMXASYS    "   /* 18 bytes, the demo's label */
#define E623_FID    11u                    /* the access that failed: SYS0.DIR */
#define E623_JOINED 0x00010002u            /* Node A's CSID once a member */

struct e623_entry {
	uint8_t  name[32];
	uint32_t name_len;
	uint32_t master;
};
static struct e623_entry e623_dir[16];
static int e623_ndir;
static int e623_sub_asked;     /* the directory was asked about F11B$s */

static int e623_is_sub_name(const struct vms_dlm_dir_ask *q)
{
	return q->name_len >= 6u && memcmp(q->name, "F11B$s", 6) == 0;
}

static uint32_t e623_lookup(void *ctx, const struct vms_dlm_dir_ask *q,
			    struct vms_dlm_dir_local *out)
{
	int i;

	(void)ctx;
	if (e623_is_sub_name(q))
		e623_sub_asked++;
	memset(out, 0, sizeof(*out));
	for (i = 0; i < e623_ndir; i++) {
		if (e623_dir[i].name_len != q->name_len ||
		    memcmp(e623_dir[i].name, q->name, q->name_len) != 0)
			continue;
		out->master_csid = e623_dir[i].master;
		out->is_self = e623_dir[i].master == vms_lock_dlm_local_csid();
		return (uint32_t)SS__NORMAL;
	}
	return (uint32_t)SS__NORMAL;    /* no entry: master_csid 0 */
}

static uint32_t e623_claim(void *ctx, const struct vms_dlm_dir_ask *q)
{
	int i;

	(void)ctx;
	if (e623_is_sub_name(q))
		e623_sub_asked++;
	for (i = 0; i < e623_ndir; i++)
		if (e623_dir[i].name_len == q->name_len &&
		    memcmp(e623_dir[i].name, q->name, q->name_len) == 0)
			return (uint32_t)SS__NORMAL;
	if (e623_ndir >= 16 || q->name_len > sizeof(e623_dir[0].name))
		return (uint32_t)SS__INSFMEM;
	memcpy(e623_dir[e623_ndir].name, q->name, q->name_len);
	e623_dir[e623_ndir].name_len = q->name_len;
	e623_dir[e623_ndir].master = vms_lock_dlm_local_csid();
	e623_ndir++;
	return (uint32_t)SS__NORMAL;
}

static void e623_file_ser_survives_the_csid_assignment(void)
{
	struct vms_dlm_requester_ops ops;
	struct vms_proc proc;
	uint32_t vol_lkid = 0, par = 0, lk = 0;
	uint8_t vb[16];
	int remote = 0;

	printf("--- rd vms-623: the F11B$s lock on this node's own volume, across the CSID assignment ---\n");
	configure_local_only();             /* this node is the directory */
	fm_init();
	fm.fail_with = SS__UNSUPPORTED;     /* nothing may be posted at all */
	memset(e623_dir, 0, sizeof(e623_dir));
	e623_ndir = 0;
	e623_sub_asked = 0;
	if (vms_lock_init() != 0) {
		ct_check(0, "vms_lock_init");
		return;
	}
	fm_ops_fill(&ops);
	ops.dir_local_lookup = e623_lookup;
	ops.dir_claim_self = e623_claim;
	vms_lock_dlm_set_requester_ops(&ops);
	vms_lock_dlm_set_local_csid(CSID_LOCAL);   /* the substrate placeholder */
	proc_init(&proc);

	/* MOUNT: the standing F11B$v lock, mastered here. */
	ct_check_eq_u32(vms_lock_acp_vol_standing(&proc, E623_VRES, &vol_lkid,
						  &remote), SS__NORMAL,
			"MOUNT takes the volume's standing F11B$v lock");
	ct_check(vol_lkid != 0u && remote == 0, "  mastered on THIS node");

	/* An ACP access before the join. */
	ct_check_eq_u32(vms_lock_acp_file_ser(&proc, E623_VRES, 18u, E623_FID,
					      vb, &par, &lk), SS__NORMAL,
			"an access before the join takes F11B$s<11>");
	(void)vms_lock_acp_file_ser_release(&proc, par, lk, vb);

	/* The join: the cluster assigns this node its CSID. */
	vms_lock_dlm_set_local_csid(E623_JOINED);

	/* negctl: dlm-623-sublock-in-own-directory */

	ct_check_eq_u32(vms_lock_acp_file_ser(&proc, E623_VRES, 18u, E623_FID,
					      vb, &par, &lk), SS__NORMAL,
			"*** an access after the join takes F11B$s<11> too -- "
			"never SS$_UNSUPPORTED (the IMGNOTFND DCL.EXE of rd vms-623) ***");
	(void)vms_lock_acp_file_ser_release(&proc, par, lk, vb);
	ct_check(e623_sub_asked == 0,
		 "*** the lock directory is never asked about, or told of, the "
		 "F11B$s SUB-resource: only roots are in a directory ***");
	ct_check(fm.posts == 0,
		 "  and nothing went on the wire: the tree is mastered here");

	(void)vms_lock_acp_vol_release(&proc, vol_lkid);
	vms_lock_dlm_set_requester_ops(NULL);
	vms_lock_cleanup();
	vms_local_csid = CSID_LOCAL;
}

int main(void)
{
	printf("=== test_lock_proxy (FC-P4.4 proxy LKB, real engine, R1 host unit) ===\n");
	proxy_lifecycle();
	proxy_sync_wait();
	proxy_blkast();
	proxy_idempotent_and_lkid_unset();
	master_idempotent_retransmit();
	no_cluster_arm_refuses();
	inbound_redirect();
	e09_master_removes_its_directory_entry();
	e09_no_removal_without_a_remote_entry();
	c55_no_removal_for_an_unregistered_entry();
	p8cb5_no_removal_after_a_transition_discarded_the_entry();
	rms326_counted_binary_names();
	b67a_sublock_goes_to_the_parents_master();
	b67a_sublock_refuses_a_parent_with_no_master_handle();
	rms326_the_executive_takes_the_file_lock();
	e3ea_nl_grant_wakes_the_standing_lock();
	e3ea_refused_then_admitted_after_the_label_is_freed();
	d63_value_block_rules_are_the_captured_ones();
	d63_file_ser_lock_on_a_vax_mastered_volume();
	e623_file_ser_survives_the_csid_assignment();
	return ct_summary("test_lock_proxy");
}
