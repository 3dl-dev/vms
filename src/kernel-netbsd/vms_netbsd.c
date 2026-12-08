/*
 * vms_netbsd.c - the OVMX/NetBSD `vms' pseudo-device (rd vms-bfe P2b + vms-4b4
 * P2c, parent vms-dd8, epic vms-8e8; docs/design-ovmx-netbsd-syskrnl.md,
 * docs/design-netbsd-executive-core.md).
 *
 * The NetBSD-substrate sibling of the Linux executive (src/kernel/, vms.ko): a
 * real in-kernel cdevsw character device that creates /dev/vms and answers the
 * requests of the shared /dev/vms contract:
 *
 *   - P2b (vms-bfe): the version/ping handshake (vms_ping.h) -- proves a real
 *     in-kernel /dev/vms round-trips one ioctl through the transport seam.
 *   - P2c (vms-4b4): ONE real VMS EXECUTIVE FACILITY -- EVENT FLAGS -- run from
 *     the SAME source that the Linux vms.ko runs: src/kernel-core/vms_eflag.c.
 *     Nothing here re-implements event-flag semantics. This file is PURELY the
 *     NetBSD backend glue: it provides the exec_* and exec_list_* primitives (via
 *     exec_kbackend_netbsd.h / exec_list_netbsd.{h,c}), a per-pid process table,
 *     and the cdevsw d_ioctl dispatch that hands each request to the shared
 *     facility. The facility holds COMMON event flag clusters in module-global
 *     KERNEL memory, so a flag one process sets in a cluster it has $ASCEFC'd is
 *     visible to a DIFFERENT process that $ASCEFC's the same named cluster --
 *     the INV-6-decisive property (CLAUDE.md Rule 9). A per-process userspace
 *     fake could report ioctl success while sharing nothing; this cannot,
 *     because there is exactly one copy of the cluster and it lives in the
 *     kernel.
 *
 * THE COPY SEAM. The event-flag ioctls are _IOWR (like PING), so NetBSD's
 * generic cdevsw path copies the caller's argument into a kernel buffer BEFORE
 * calling us and copies our answer back out AFTER we return. We hand that kernel
 * buffer straight to the shared facility; its exec_copyin/exec_copyout are, on
 * the NetBSD backend, in-kernel copies between that buffer and the facility's
 * locals (the one real user boundary crossing is the framework's). This is the
 * honest, idiomatic NetBSD integration and leaves the shared facility source
 * unchanged -- see exec_kbackend_netbsd.h's COPY MODEL note.
 *
 * PROCESS MODEL. The Linux executive keeps a global, module-lifetime process
 * table keyed by pid; so does this one (vms_proctab), because the shared
 * facility needs a `struct vms_proc' whose per-process ASCEFC associations
 * (proc->ef.common[]) point at the shared clusters. Procs are created on demand
 * from the calling lwp's pid and torn down at module unload; the SHARED cluster
 * state a PERMANENT cluster holds outlives any one proc, which is exactly what
 * makes a set by an already-exited process observable to a later one.
 *
 * It is a LOADABLE module (module(9)); the harness (tests/netbsd/) builds it
 * in-guest against the installed kernel sources, loads it, and drives the proof
 * through the transport seam. TOOLING, NOT A RUNTIME (Rule 9): booting a real
 * NetBSD to load and test a real kernel module is exactly what tests/qemu/ does
 * for the Linux vms.ko.
 *
 * CLEAN ROOM (CLAUDE.md Rule 8). Written from the public NetBSD cdevsw(9) /
 * module(9) / mutex(9) / condvar(9) / kmem(9) interfaces and the OVMX /dev/vms
 * contract. No NetBSD or VSI source is copied. The event-flag semantics live in
 * the shared, oracle-pinned facility (src/kernel-core/vms_eflag.c).
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/conf.h>
#include <sys/device.h>
#include <sys/module.h>
#include <sys/kernel.h>
#include <sys/ioccom.h>
#include <sys/errno.h>
#include <sys/proc.h>       /* struct proc, p_pid */
#include <sys/lwp.h>        /* struct lwp, l_proc */
#include <sys/kmem.h>       /* vms_tt_rw_bounce (rd vms-f8c) */

#include "vms_ping.h"
/*
 * vms_internal.h is the NetBSD struct twin: it pulls exec_kbackend.h /
 * exec_list.h (selected to their NetBSD backends by OVMX_KBACKEND_NETBSD) and
 * vms_eflag_nb.h (the arg structs + the _IOWR request numbers), and declares
 * the shared facility's entry points. Including it here gives this glue the
 * exec_* primitives, `struct vms_proc', and the vms_ioctl_* prototypes.
 */
#include "vms_internal.h"
#include "vms_tt.h"           /* the terminal class driver $QIO surface (rd vms-f8c) */
#include "vms_dlm_epid.h"     /* the cluster-visible EPID's local half + policy (rd vms-97c9) */

/* ================================================================
 * The executive process table -- ONE table, shared by every facility (rd
 * vms-ca7). The Linux vms.ko defines vms_proc_hash + vms_proc_hash_lock in its
 * module-lifecycle glue (src/kernel/vms_module.c); on NetBSD the module
 * lifecycle IS this file, so the table lives here. Both are extern'd by the
 * struct twin (vms_internal.h) so the shared facility src/kernel-core/
 * vms_proctab.c walks the SAME table this glue populates -- $GETJPI must be able
 * to find the very proc that $ASCEFC'd a cluster or queued an AST, so there is
 * exactly one per-pid struct.
 *
 * These are NON-static (linked to by vms_proctab.c). All walks -- here and in
 * the facility -- run under vms_proc_hash_lock; there are no lockless readers on
 * this substrate, which is what makes the RCU-lite blessed fallback (immediate
 * exec_free_deferred) correct (exec_kbackend_netbsd.h §6).
 * ================================================================ */

EXEC_DEFINE_HASHTABLE(vms_proc_hash, VMS_PROC_HASH_BITS);
exec_lock_t vms_proc_hash_lock;

/*
 * This node's cluster system ID (P4-A locks, rd vms-ff7). DEFINED here in the
 * module glue, exactly as the Linux vms.ko defines it in vms_module.c -- the
 * CSID is a per-substrate module-lifecycle value, not portable executive logic
 * (design record §4). The shared lock manager (src/kernel-core/vms_lock.c) reads
 * it through the extern in vms_internal.h for its DLM directory/mastering
 * resolution. 0 is reserved for "unmastered", so the default is a non-zero OVMX
 * local placeholder; the connection manager assigns the real CSID at cluster
 * join (0.4). This is NOT a VMS-authentic CSID value or layout (CLAUDE.md
 * Rule 8).
 */
uint32_t vms_local_csid = 1;

/*
 * The static DLM directory membership vector (dlm_member_csids /
 * dlm_member_count, rd vms-1bba) is GONE with FC-P4.3. The membership a
 * directory resolves over is the connection manager's CLUB, indexed by the
 * cluster's own wire-carried resource hash through the Lock Directory Weight
 * Vector (src/kernel-core/vms_dlm_ldwv.h); the lock engine reaches it through
 * the injected dir_resolve/dir_generation ops (src/kernel-core/vms_dlm_proxy.h).
 * An insmod-supplied member list was a second, drifting copy of a fact the
 * executive already holds -- and it was only ever consumed by the exec_jhash
 * directory this item deleted.
 */

/*
 * vms_proc_find - the vms_proc of task `pid', or NULL: a task the executive
 * did not create has none (rd vms-2a5/vms-6ed). Every /dev/vms ioctl reaches
 * its caller's row through this and refuses a NULL with ESRCH (SS$_NONEXPR);
 * no ioctl creates a row for the task that issued it.
 */
static struct vms_proc *
vms_proc_find(pid_t pid)
{
	struct vms_proc *p;
	int bkt;

	exec_lock(&vms_proc_hash_lock);
	exec_hash_for_each(vms_proc_hash, bkt, p, hash_node) {
		if (p->pid == pid) {
			exec_unlock(&vms_proc_hash_lock);
			return p;
		}
	}
	exec_unlock(&vms_proc_hash_lock);
	return NULL;
}

/*
 * vms_proc_alloc - make the vms_proc for `pid' (or return the one it has). The
 * only callers are the two ways a VMS process comes to exist: its creator's
 * VMS_IOCTL_CREPRC_PCB (vms_proc_create_for) and the boot task's one
 * ESTABLISH_SYSTEM (vms_proc_create_boot_task). The row lives until its
 * process ends (vms_proc_exithook deletes it, rd vms-9f32) or module unload.
 * Allocation happens OUTSIDE the table lock -- exec_zalloc may sleep -- with a
 * re-check after re-acquiring the lock.
 *
 * The row is seeded with NO identity of its own: UIC 0, the default
 * privileges only. Its identity is the one its creator gives it (or SYSTEM,
 * for the boot task), applied by the caller -- never derived from the task's
 * substrate credentials (rd vms-6ed: the uid/gid-derived UIC and the
 * ROOT_GRANT a substrate-root task got are gone).
 */

/*
 * THE CLUSTER-VISIBLE EPID'S LOCAL HALF (rd vms-97c9) -- the same kernel-core
 * allocator policy the Linux twin uses (src/kernel-core/vms_dlm_epid.h): the
 * wire cell at body[20:24] composes this half with the node's LIVE CSID slot,
 * and the host pid that vms_pid tracks NEVER travels on the wire (that was
 * the fidelity bug this retires). The collision scan is this substrate's own
 * table walk under the table lock, run at the row's insert point (the tail of
 * vms_proc_alloc) where the row is not yet visible and the cursor cannot
 * race. Exhaustion refuses the creation the way a failed allocation does.
 */
static struct vms_epid_cursor vms_epid_cursor;

static int vms_epid_taken(void *ctx, uint32_t half)
{
	struct vms_proc *p;
	int bkt;

	(void)ctx;
	exec_hash_for_each(vms_proc_hash, bkt, p, hash_node) {
		if (p->epid_local == half)
			return 1;
	}
	return 0;
}

static struct vms_proc *
vms_proc_alloc(pid_t pid)
{
	struct vms_proc *p, *np;
	int bkt;

	exec_lock(&vms_proc_hash_lock);
	exec_hash_for_each(vms_proc_hash, bkt, p, hash_node) {
		if (p->pid == pid) {
			exec_unlock(&vms_proc_hash_lock);
			return p;
		}
	}
	exec_unlock(&vms_proc_hash_lock);

	np = exec_zalloc(sizeof(*np));
	if (np == NULL)
		return NULL;
	np->pid = pid;
	/* pid_ref is the facility's opaque liveness handle: it carries just the
	 * pid on this substrate, so the storage is embedded in the PCB. uic,
	 * prcnam, username and terminal come zeroed; the caller applies the
	 * identity (see above). */
	np->pid_ref_store.pid = pid;
	np->pid_ref = &np->pid_ref_store;

	/* local[]=0 and common[]=NULL come from the zeroed allocation. Bring the
	 * per-process ef sync objects up before the proc is visible. */
	exec_lock_init(&np->ef.lock);
	exec_cv_init(&np->ef.waitq);

	/*
	 * Access-mode + AST state (P4-A). The zeroed allocation gives image_active=0
	 * and count=0; the rest must be brought up explicitly before the proc is
	 * visible. This mirrors src/kernel/vms_module.c's proc registration:
	 *   - current_mode starts at PSL_C_USER (a fresh process runs in user mode;
	 *     0 == PSL_C_KERNEL would be wrong, and zalloc gives 0).
	 *   - the authorized/current privilege masks start at VMS_DEFAULT_PRIVS
	 *     (TMPMBX|NETMBX), the privileges every VMS process holds; the caller
	 *     replaces them with the identity it applies.
	 *   - each per-mode AST queue is enabled by default (Linux vms_module.c) with
	 *     an empty (self-linked) pending ring and its own guard.
	 *   - the hibernate cv + its paired lock back async AST delivery (vms-feb).
	 */
	np->current_mode = PSL_C_USER;
	np->perm_privs = VMS_DEFAULT_PRIVS;
	np->cur_privs = np->perm_privs;
	exec_lock_init(&np->mode_lock);
	{
		int m;
		for (m = 0; m < 4; m++) {
			exec_list_head_init(&np->ast[m].pending);
			np->ast[m].count = 0;
			np->ast[m].enabled = 1;
			exec_lock_init(&np->ast[m].lock);
		}
	}
	exec_cv_init(&np->hiber_wq);
	exec_lock_init(&np->hiber_lock);

	/*
	 * Mailbox per-process state (P4-A, rd vms-d7a): the channel-number allocator
	 * and this process's (initially empty, self-linked) mailbox channel ring plus
	 * its guard. The identity fields stamp a created mailbox's owner (informational
	 * only). No separate VMS PID is assigned on this substrate, so vms_pid tracks
	 * the pid, exactly as the glue key does. What vms_pid is NEVER used for: the
	 * wire. The cluster-visible process id at body[20:24] is the EPID composed
	 * from epid_local (rd vms-97c9), minted at this row's insert point below.
	 */
	np->linux_pid = pid;
	np->vms_pid   = (uint32_t)pid;
	np->next_chan = 0;
	exec_lock_init(&np->chan_lock);
	exec_list_head_init(&np->mbx_channels);

	/*
	 * Files-11 (ODS-2) ACP file-class channels (rd vms-6a7f, epic vms-208) --
	 * this process's (initially empty) file-channel ring, same chan_lock/
	 * next_chan space as mbx_channels above. Only the list head is
	 * initialized here; vmsfs_acp.c is now a TU of this module (vms-d5d), so its
	 * release-all teardown IS wired below: vms_proc_free_claimed() calls
	 * vms_acp_release_all(proc) to $DASSGN every file channel at process death,
	 * beside the mailbox release.
	 */
	exec_list_head_init(&np->file_channels);

	/*
	 * L2 (raw datalink) handles (rd vms-9394) -- this process's (initially
	 * empty) ring of executive datalink handles on its OWN lock (an L2 handle
	 * is not a $ASSIGN channel), mirroring the Linux vms_module.c
	 * registration. vms_proc_free_claimed() gives them back at process death.
	 */
	exec_list_head_init(&np->l2_channels);
	exec_lock_init(&np->l2_lock);
	np->l2_next_handle = 0;

	/*
	 * DEVICE channels (rd vms-618) -- this process's (initially empty) ring of
	 * channels to executive device-table rows, on the SAME chan_lock/next_chan
	 * space as the mailbox and file channels above. vms_proc_release_channels()
	 * (src/kernel-core/vms_devtab.c) drains it at process death, and gives back
	 * any DEVICE this process had $ALLOCated.
	 */
	exec_list_head_init(&np->channels);

	/*
	 * Lock-manager per-process state (P4-A, rd vms-ff7): this process's (initially
	 * empty, self-linked) list of held locks, its count and their guard. Mirrors
	 * the Linux vms.ko's proc registration (vms_module.c: INIT_LIST_HEAD(&locks)
	 * + lock_count=0 + spin_lock_init(&lock_list_lock)). vms_proc_release_locks()
	 * drains this list at process death.
	 */
	exec_list_head_init(&np->locks);
	np->lock_count = 0;
	exec_lock_init(&np->lock_list_lock);

	exec_lock(&vms_proc_hash_lock);
	exec_hash_for_each(vms_proc_hash, bkt, p, hash_node) {
		if (p->pid == pid) {
			/* Lost the race: use the existing proc, drop ours. Its AST
			 * pending rings, mailbox channel ring and lock list are still
			 * empty (just created), so only the sync objects need tearing
			 * down before the free -- a live kmutex/kcondvar must be
			 * destroyed on NetBSD. */
			int m;
			exec_unlock(&vms_proc_hash_lock);
			exec_lock_destroy(&np->lock_list_lock);
			exec_lock_destroy(&np->chan_lock);
			exec_cv_destroy(&np->hiber_wq);
			exec_lock_destroy(&np->hiber_lock);
			for (m = 0; m < 4; m++)
				exec_lock_destroy(&np->ast[m].lock);
			exec_lock_destroy(&np->mode_lock);
			exec_cv_destroy(&np->ef.waitq);
			exec_lock_destroy(&np->ef.lock);
			exec_free(np);
			return p;
		}
	}
	/*
	 * The EPID local half (rd vms-97c9), minted under the same lock that is
	 * about to make the row visible: the taken() scan sees every OTHER live
	 * row and the cursor cannot race. An image-activation CONTINUE then
	 * OVERWRITES this fresh half with its VMS process's in
	 * vms_proc_continue_identity() -- one VMS process, one cluster-visible
	 * id; the fresh half goes back into the pool (the cursor recycles it once
	 * it completes a pass), never a second live id. Exhaustion refuses the
	 * creation the way a failed allocation does -- same teardown as the
	 * lost-race branch above.
	 */
	np->epid_local = vms_epid_local_alloc(&vms_epid_cursor, vms_epid_taken, NULL);
	if (np->epid_local == 0) {
		int m;

		exec_unlock(&vms_proc_hash_lock);
		exec_lock_destroy(&np->lock_list_lock);
		exec_lock_destroy(&np->chan_lock);
		exec_cv_destroy(&np->hiber_wq);
		exec_lock_destroy(&np->hiber_lock);
		for (m = 0; m < 4; m++)
			exec_lock_destroy(&np->ast[m].lock);
		exec_lock_destroy(&np->mode_lock);
		exec_cv_destroy(&np->ef.waitq);
		exec_lock_destroy(&np->ef.lock);
		exec_free(np);
		return NULL;
	}
	exec_hash_add(vms_proc_hash, &np->hash_node, (uint32_t)pid);
	exec_unlock(&vms_proc_hash_lock);
	return np;
}

static bool vms_proc_continue_identity(struct vms_proc *proc, pid_t parent_pid,
    bool share_pid);

/*
 * vms_proc_create_for - creator-driven creation, the NetBSD substrate half
 * (rd vms-c43; facility half vms_ioctl_creprc_pcb, kernel-core/vms_proctab.c;
 * Linux twin in src/kernel/vms_module.c). The task must be the creator's child
 * (or, detached, also its grandchild through the detach intermediate) and have no
 * row. Its identity is the creator's (process name cleared) or the given one;
 * its creator of record is `creator`. CONTINUE (rd vms-e50): DCL's image task,
 * the creator's own VMS process -- its VMS PID and identity, process name
 * included (the REGISTER_CONTINUE result, made by the creator).
 */
uint32_t
vms_proc_create_for(struct vms_proc *creator, uint32_t child_pid, uint32_t kind,
    const char *uname, uint32_t uic, uint64_t privs, uint32_t *vms_pid_out)
{
	const bool detached = kind == VMS_CREPRC_PCB_DETACHED;
	const bool cont = kind == VMS_CREPRC_PCB_CONTINUE;
	struct proc *cp, *anc;
	struct vms_proc *proc, *p;
	bool related = false, found = false;
	int bkt;

	mutex_enter(&proc_lock);
	cp = proc_find((pid_t)child_pid);
	if (cp != NULL) {
		anc = cp->p_pptr;
		/* DETACHED: the creator's own held child, or its grandchild
		 * through the live detach intermediate ($CREPRC). */
		if (detached && anc != NULL && anc->p_pid != creator->pid)
			anc = anc->p_pptr;
		related = anc != NULL && anc->p_pid == creator->pid;
	}
	mutex_exit(&proc_lock);
	if (cp == NULL)
		return SS__NONEXPR;
	if (!related)
		return SS__NOPRIV;

	exec_lock(&vms_proc_hash_lock);
	exec_hash_for_each(vms_proc_hash, bkt, p, hash_node) {
		if (p->pid == (pid_t)child_pid) {
			found = true;
			break;
		}
	}
	exec_unlock(&vms_proc_hash_lock);
	if (found)
		return SS__BADPARAM;            /* it already is a VMS process */

	proc = vms_proc_alloc((pid_t)child_pid);
	if (proc == NULL)
		return SS__INSFMEM;
	proc->owner_vms_pid = creator->vms_pid;
	proc->owner_linux_pid = (uint32_t)creator->linux_pid;
	if (cont) {
		(void)vms_proc_continue_identity(proc, creator->pid, true);
	} else if (!detached) {
		(void)vms_proc_continue_identity(proc, creator->pid, false);
		exec_lock(&vms_proc_hash_lock);
		proc->prcnam[0] = '\0';
		exec_unlock(&vms_proc_hash_lock);
	} else {
		vms_proc_apply_ticket_identity(proc, uname, uic, privs);
	}
	*vms_pid_out = proc->vms_pid;
	return SS__NORMAL;
}

/*
 * vms_netbsd_proc_current - the calling process's executive entry (find or
 * create), for paths that are not /dev/vms ioctls: the terminal line
 * discipline's VMS_TTIOC_BIND (vms_tt_netbsd.c, rd vms-f8c), whose privilege
 * check needs the caller's enabled privileges.
 */
void
vms_proc_count_bufio_current(uint32_t n)
{
	struct vms_proc *p;
	int bkt;
	pid_t pid = curlwp->l_proc->p_pid;

	if (n == 0)
		return;
	(void)bkt;
	exec_lock(&vms_proc_hash_lock);
	exec_hash_for_each(vms_proc_hash, bkt, p, hash_node) {
		if (p->pid == pid) {
			VMS_IO_COUNT(&p->io_buffered, n);
			break;
		}
	}
	exec_unlock(&vms_proc_hash_lock);
}

struct vms_proc *
vms_netbsd_proc_current(void)
{
	return vms_proc_find(curlwp->l_proc->p_pid);   /* NULL: not a VMS process */
}

/*
 * vms_proc_create_boot_task - the boot task's PCB (rd vms-2a5), for
 * ESTABLISH_SYSTEM's one call: the boot task has no creator, so this call
 * makes its row (the facility then stamps SYSTEM onto it). No other ioctl
 * makes a row for its caller (rd vms-6ed).
 */
struct vms_proc *
vms_proc_create_boot_task(void)
{
	return vms_proc_alloc(curlwp->l_proc->p_pid);
}

/*
 * vms_proc_continue_identity - stamp the calling task's REAL PARENT's executive
 * identity onto `proc' (a child PCB vms_proc_alloc() has just created and seeded
 * fresh) for VMS_IOCTL_REGISTER_CONTINUE. This is the NetBSD twin of
 * src/kernel/vms_module.c:vms_proc_continue_identity().
 *
 * WHY THIS EXISTS. On OpenVMS, RUN / a foreign command / a DCL utility
 * activates an image IN the current process -- same PID, UIC, privileges. OVMX
 * fork()s + execv()s instead (src/vmsdcl/dcl_cmd_process.c), and the child
 * calls vms_kif_register_continue() BEFORE execv while it is still DCL's child.
 * Without this the child's PCB carried the FRESH mask vms_proc_alloc() seeds
 * (VMS_DEFAULT_PRIVS; before rd vms-6ed also VMS_PRV_M_ENFORCED for a
 * root/kauth caller) -- which NEVER includes SYSPRV/BYPASS, since those arrive
 * only via $SETIDENT (VMS_IOCTL_SETIDENT) after login. So SYSTEM's DCL, holding
 * SYSPRV/BYPASS, activated AUTHORIZE/LOGINOUT into a child that did NOT, and the
 * activated image could not open the World-denied SYSUAF.DAT: %UAF-E-NAOFIL,
 * -RMS-E-PRV. The combined REGISTER/_CONTINUE case here fresh-seeded on BOTH
 * paths -- it never once looked at the parent -- which is the fabrication this
 * removes (INV-6): _CONTINUE claimed to continue the parent while handing back
 * a fresh, differently-privileged identity.
 *
 * WHAT IT COPIES. The parent's identity fields (uic/username/prcnam/terminal),
 * CLI invocation context (cli_present/length/command, so the image reads its
 * OWN invoking DCL command line back), and BOTH privilege masks -- the parent's
 * CURRENT (possibly $SETIDENT-reduced) cur_privs, so a non-privileged parent's
 * child stays non-privileged and a setident-down cannot be undone by a fork.
 * The child then SHARES the parent's vms_pid: to the rest of the executive DCL
 * and the image it activated are ONE VMS process ($GETJPI resolves either to
 * the same identity). Mirrors the Linux twin field-for-field; job_id is not
 * copied because the NetBSD substrate has no job glue yet (it stays 0 here, as
 * vms_proc_alloc leaves it -- honest omission, not a fake value).
 *
 * LOCKING. hash_lock (outer) covers the identity fields and vms_pid; each proc's
 * mode_lock (inner) covers its 64-bit privilege masks -- taken outer-then-inner,
 * the same order as elsewhere. The parent's masks are read into locals under the
 * parent's mode_lock, then written to the child under the child's mode_lock, so
 * the two mode_locks are never held at once and the 64-bit masks are never torn
 * (which matters on 32-bit VAX, where a uint64_t store is two words).
 *
 * The parent is matched by pid NUMBER -- the same key vms_proc_find() and every
 * walk of vms_proc_hash use on this substrate; the facility reaper clears a dead
 * PCB before its pid can recycle, which is what makes the number a safe key.
 *
 * Returns the parent's VMS PID (nonzero) that the child now shares, or 0 when
 * the task has no registered VMS parent to continue (0 is never a valid vms_pid;
 * assign-side keys never hand it out). On the 0 return the child's fresh seed is
 * left untouched and the caller fails the _CONTINUE honestly -- it does NOT
 * silently substitute a fresh identity for a continuation that was asked for.
 */
static bool
vms_proc_continue_identity(struct vms_proc *proc, pid_t parent_pid,
    bool share_pid)
{
	struct vms_proc *p, *parent = NULL;
	uint64_t parent_perm, parent_cur, parent_img;
	bool inherited = false;
	int bkt;

	if (parent_pid == 0)
		return false;

	exec_lock(&vms_proc_hash_lock);
	exec_hash_for_each(vms_proc_hash, bkt, p, hash_node) {
		if (p->pid == parent_pid) {
			parent = p;
			break;
		}
	}
	if (parent != NULL) {
		/* Identity fields: read parent + write child under hash_lock. */
		proc->uic = parent->uic;
		memcpy(proc->username, parent->username, sizeof(proc->username));
		memcpy(proc->prcnam,   parent->prcnam,   sizeof(proc->prcnam));
		memcpy(proc->terminal, parent->terminal, sizeof(proc->terminal));
		proc->cli_present = parent->cli_present;
		proc->cli_length  = parent->cli_length;
		memcpy(proc->cli_command, parent->cli_command,
		       sizeof(proc->cli_command));
		proc->dfprot     = parent->dfprot;      /* $SETDFPROT is inherited */
		proc->dfprot_set = parent->dfprot_set;
		memcpy(proc->ddir, parent->ddir, sizeof(proc->ddir)); /* $SETDDIR too */
		/* parse style (rd vms-b9c), as the Linux module: the permanent
		 * style carries over and the new image starts at it */
		proc->parse_style_perm  = parent->parse_style_perm;
		proc->parse_style_image = parent->parse_style_perm;
		memcpy(proc->rights_id, parent->rights_id, sizeof(proc->rights_id));
		memcpy(proc->rights_attr, parent->rights_attr, sizeof(proc->rights_attr));
		proc->rights_n = parent->rights_n;   /* the process rights list (vms-7d5a) */
		proc->pri_base = parent->pri_base;   /* base priority (vms-768) */
		proc->pri_set  = parent->pri_set;

		/* Privilege masks: read parent under its mode_lock into locals... */
		exec_lock(&parent->mode_lock);
		parent_perm = parent->perm_privs;
		parent_cur  = parent->cur_privs;
		parent_img  = parent->image_privs;
		exec_unlock(&parent->mode_lock);
		/* ...then write the child under the child's mode_lock. An image
		 * activated in the SAME VMS process runs down the previous image's
		 * installed privileges; a subprocess keeps its creator's current
		 * privileges as its own (rd vms-bdc1, the Linux twin). */
		exec_lock(&proc->mode_lock);
		proc->perm_privs = parent_perm;
		proc->cur_privs  = parent_cur;
		proc->image_privs = share_pid ? parent_img : 0;
		exec_unlock(&proc->mode_lock);

		/*
		 * SHARE the parent's VMS PID only for an image-activation CONTINUE
		 * (share_pid). A SUBPROCESS (_SUBPROCESS, vms-19e9) inherits the
		 * identity above but KEEPS the fresh vms_pid vms_proc_alloc() minted --
		 * a genuinely new VMS process, as $CREPRC creates. The Linux twin
		 * mirror.
		 *
		 * The EPID's local half shares the same discipline (rd vms-97c9):
		 * CONTINUE carries the parent's half -- one VMS process, one
		 * cluster-visible id -- replacing the fresh one vms_proc_alloc()
		 * minted for this row (that half goes back into the pool, recycled
		 * after the cursor completes a pass). A subprocess keeps its own.
		 */
		if (share_pid) {
			proc->vms_pid = parent->vms_pid;
			proc->epid_local = parent->epid_local;
		}
		inherited = true;
	}
	exec_unlock(&vms_proc_hash_lock);

	return inherited;
}

/*
 * vms_proc_exechook - image activation (rd vms-bdc1): every successful exec of
 * a VMS process runs down the previous image's installed privileges and grants
 * an image installed /PRIVILEGED its own, decided by the executive from the
 * text vnode the kernel actually exec'd (vms_kfe_exec_privs: the executive's
 * own pinned copy, by object). Runs in the exec'ing process, which alone can
 * delete its row (vms_proc_exithook), so the row stays valid after the lookup.
 */
static void
vms_proc_exechook(struct proc *p, void *arg __unused)
{
	struct vms_proc *proc, *row = NULL;
	uint64_t privs;
	int bkt;

	exec_lock(&vms_proc_hash_lock);
	exec_hash_for_each(vms_proc_hash, bkt, proc, hash_node) {
		if (proc->pid == p->p_pid) {
			row = proc;
			break;
		}
	}
	exec_unlock(&vms_proc_hash_lock);
	if (row == NULL)
		return;
	privs = vms_kfe_exec_privs(p->p_textvp);
	vms_proc_image_activated(row, privs);
}

/*
 * vms_proc_free_claimed - tear down a PCB the process-exit hook has ALREADY
 * unlinked from vms_proc_hash under vms_proc_hash_lock (rd vms-ca7). That unlink
 * is the ownership claim (exactly one caller reaches here per entry), so this
 * runs unlocked and reclaims everything the process owned:
 *
 *   - its mailbox channels (dropping each mailbox's reference), while the
 *     mailbox list guard is still alive;
 *   - any ASTs still queued at all four modes (min PSL_C_KERNEL == 0);
 *   - its COMMON event-flag associations -- UNLIKE the module-unload teardown
 *     below, this DOES call vms_proc_release_common_ef(), because the reaped
 *     process dies mid-life while the clusters it $ASCEFC'd are still live and
 *     their refcounts must be decremented (a temporary cluster whose last
 *     associate this was is then freed). The unload path must NOT do this
 *     (vms_eflag_cleanup has already freed the clusters), which is the one
 *     asymmetry between the two teardown paths.
 *
 * Then it destroys the per-process sync objects and frees the PCB through
 * exec_free_deferred -- IMMEDIATE on NetBSD (no lockless readers; the blessed
 * grace-period fallback), mirroring the Linux vms_proc_free_claimed's kfree_rcu.
 * This is the glue half of the RCU-lite seam: the facility unlinks with
 * exec_hash_del_rcu and reclaims with exec_free_deferred -- two halves of one
 * idiom (exec_kbackend.h §6 GRACE-PERIOD CONTRACT).
 */
static void
vms_proc_rcu_free(exec_rcu_head_t *h)
{
	struct vms_proc *proc =
	    (struct vms_proc *)((char *)h - offsetof(struct vms_proc, rcu));
	exec_free(proc);
}

void
vms_proc_free_claimed(struct vms_proc *proc)
{
	int m;

	/* LNM$PROCESS: image rundown or process deletion (rd vms-ef21). */
	vms_lnm_proc_gone(proc);

	/*
	 * Release every DEVICE channel this process still held -- which ends any
	 * ownership resting on those channels -- and give back any device it had
	 * $ALLOCated (rd vms-618). vms_proc_release_channels() (vms_devtab.c) calls
	 * vms_mbx_release_all() itself as its last step, so the mailbox release
	 * that used to be here is INSIDE it now, not dropped. A device left owned
	 * by a process that no longer exists is not a state VMS has.
	 */
	vms_proc_release_channels(proc);
	/* Release every Files-11 ACP file-class channel this process still held
	 * ($DASSGN-all at process death, vms-d5d) -- the file_channels twin of the
	 * mailbox release above, mirroring the Linux vms.ko's vms_acp_release_all in
	 * vms_module.c's proc free. */
	vms_acp_release_all(proc);
	/* Close every executive L2 datalink handle this process still held (rd
	 * vms-9394) -- the Linux vms.ko's vms_l2_release_all in its proc free --
	 * so a NETACP that dies without L2_CLOSE leaves no port armed and no
	 * promiscuous reference on the NIC. */
	vms_l2_release_all(proc);
	exec_lock_destroy(&proc->l2_lock);
	/* Clear this process's $SETCLUEVT registration, if any (FC-P3.8) --
	 * mirrors the Linux vms.ko's vms_cnxman_proc_gone call in vms_module.c's
	 * proc free. A no-op when the cluster stack never started or this
	 * process never registered. */
	vms_cnxman_proc_gone(vms_cluster_node(), (void *)proc);
	/* Release every lock this process still held ($DEQ-all at process death, P4-A
	 * rd vms-ff7). Runs while lock_list_lock is still alive, before it is
	 * destroyed below -- mirrors the Linux vms.ko's vms_proc_release_locks call
	 * in vms_module.c's proc free. */
	vms_proc_release_locks(proc);
	vms_proc_rundown_asts(proc, PSL_C_KERNEL);
	vms_proc_release_common_ef(proc);

	exec_lock_destroy(&proc->lock_list_lock);
	exec_lock_destroy(&proc->chan_lock);
	exec_cv_destroy(&proc->hiber_wq);
	exec_lock_destroy(&proc->hiber_lock);
	for (m = 0; m < 4; m++)
		exec_lock_destroy(&proc->ast[m].lock);
	exec_lock_destroy(&proc->mode_lock);
	exec_cv_destroy(&proc->ef.waitq);
	exec_lock_destroy(&proc->ef.lock);

	/* NetBSD: exec_free_deferred runs the callback at once -- no reader can
	 * still reach a node the reaper unlinked under vms_proc_hash_lock. */
	exec_free_deferred(&proc->rcu, vms_proc_rcu_free);
}

/*
 * vms_proc_exithook - the process `p' is ending: delete its PCB now (rd vms-003b,
 * vms-9f32 -- the ONLY place a PCB is deleted on this substrate; there is no
 * reaper).
 *
 * On VMS a process is deleted when it ends, however it ends, and a creator that
 * armed a /NOWAIT completion on it is notified then. NetBSD calls exit hooks from exit1() after
 * exit_lwps() (no other LWP of `p' remains) and fd_free() (no ioctl can reach
 * /dev/vms from it any more), in the exiting process's own context, which may
 * sleep. Unlink under vms_proc_hash_lock (the claim), let the facility tell
 * the creator how it ended (vms_proc_rundown_locked: termination record +
 * armed completion) under that same lock, then free outside it -- the same
 * sequence as the Linux module's exit hook.
 */
static void *vms_exithook_cookie;
static void *vms_exechook_cookie;   /* rd vms-bdc1 */

static void
vms_proc_exithook(struct proc *p, void *arg __unused)
{
	struct vms_termination t;
	struct vms_proc *proc, *victim = NULL;
	int bkt;

	/* Claim + capture, release, then tell the creator (rd vms-9f32): the
	 * creator hears of the end only once the process's resources are gone. */
	exec_lock(&vms_proc_hash_lock);
	exec_hash_for_each(vms_proc_hash, bkt, proc, hash_node) {
		if (proc->pid == p->p_pid) {
			exec_hash_del_rcu(&proc->hash_node);
			vms_proc_termination_capture(proc, &t);
			proc->compl_armed = 0;
			victim = proc;
			break;
		}
	}
	exec_unlock(&vms_proc_hash_lock);
	if (victim == NULL)
		return;

	vms_proc_free_claimed(victim);

	exec_lock(&vms_proc_hash_lock);
	vms_proc_termination_post_locked(&t);
	exec_unlock(&vms_proc_hash_lock);
	vms_proc_termination_mailbox(&t);	/* may sleep (rd vms-6d9) */
}

/*
 * vms_proctab_teardown - free every proc at module unload, walking the hash. The
 * COMMON clusters are freed separately by vms_eflag_cleanup(); we do NOT call
 * vms_proc_release_common_ef() here (it would touch clusters this teardown's
 * sibling has already freed) -- the one asymmetry with vms_proc_free_claimed
 * above, which runs mid-life while the clusters are still owned. We only tear
 * down each proc's own sync objects and free it. proc->ef.common[] pointers are
 * never dereferenced again. exec_hash_for_each_safe lets the body free the entry
 * it is standing on (the scratch `tmp' cursor captures ->next before the free).
 */
static void
vms_proctab_teardown(void)
{
	struct vms_proc *p;
	exec_hash_node_t *tmp;
	int bkt;

	exec_lock(&vms_proc_hash_lock);
	exec_hash_for_each_safe(vms_proc_hash, bkt, tmp, p, hash_node) {
		int m;
		exec_hash_del_rcu(&p->hash_node);
		/* Give back this process's mailbox channels first (dropping each
		 * mailbox's reference, freeing temporary/deleted mailboxes whose last
		 * channel this was) -- runs while the mailbox list guard is still alive
		 * (vms_mbx_cleanup() runs AFTER this, in vms_modcmd's FINI). Then free
		 * any AST entries still queued at unload (all four modes: min
		 * PSL_C_KERNEL == 0), then tear down each mode's guard and the mailbox/
		 * access/hibernate sync objects. In the harness every process has closed
		 * the device and no wait is in flight, so this is unraced.
		 *
		 * We do NOT call vms_proc_release_locks() here: vms_lock_cleanup() (run
		 * just before this in vms_modcmd's FINI) has already freed every lock
		 * entry by walking the resource database, so the entries this process's
		 * p->locks list pointed at are gone -- the same asymmetry as the COMMON
		 * event-flag teardown above (freed by vms_eflag_cleanup, not here). We
		 * only destroy this process's lock_list_lock guard, which vms_lock_cleanup
		 * did not own. */
		vms_proc_release_channels(p);
		vms_l2_release_all(p);           /* rd vms-9394 */
		exec_lock_destroy(&p->l2_lock);
		vms_proc_rundown_asts(p, PSL_C_KERNEL);
		exec_lock_destroy(&p->lock_list_lock);
		exec_lock_destroy(&p->chan_lock);
		exec_cv_destroy(&p->hiber_wq);
		exec_lock_destroy(&p->hiber_lock);
		for (m = 0; m < 4; m++)
			exec_lock_destroy(&p->ast[m].lock);
		exec_lock_destroy(&p->mode_lock);
		exec_cv_destroy(&p->ef.waitq);
		exec_lock_destroy(&p->ef.lock);
		exec_free(p);
	}
	exec_unlock(&vms_proc_hash_lock);
}

/* ================================================================
 * Cross-facility image-rundown helpers (P4-A) -- ALL THREE NOW REAL.
 *
 * vms_ioctl_image_rundown() (src/kernel-core/vms_access.c) releases the image's
 * locks, channels and ASTs at rundown by calling three per-facility helpers.
 * vms_proc_rundown_asts is DEFINED (vms_ast.c), vms_proc_rundown_locks is
 * DEFINED (vms_lock.c, rd vms-ff7) and vms_proc_rundown_channels is DEFINED as
 * of the device-table port (vms_devtab.c, rd vms-618) -- it deassigns the USER-
 * mode DEVICE channels an activated image took. So the WEAK no-op stub this file
 * used to carry for the third one is GONE: nothing here shadows a real facility
 * any more. (Deleting it, rather than leaving it weak beside a strong twin, is
 * deliberate -- the static-link weak-seam trap: a weak stub that wins the link
 * makes a facility silently do nothing, which is the failure mode this project
 * has already been bitten by once.)
 * ================================================================ */

/* ================================================================
 * cdevsw
 * ================================================================ */

static dev_type_open(vms_open);
static dev_type_close(vms_close);
static dev_type_ioctl(vms_ioctl);
/*
 * The read-only logical-name arena's d_mmap (LNM$SYSTEM, rd vms-72da). Its
 * DEFINITION lives in the dedicated glue TU src/kernel-netbsd/vms_lnm_arena_netbsd.c
 * -- NOT here -- because it needs the uvm/pmap KPIs (<uvm/uvm_extern.h>) whose
 * transitive <sys/rbtree.h> collides with the executive's exec_rbtree_netbsd.h
 * that this TU includes (via vms_internal.h, for the DLM). So it is an EXTERNAL
 * reference here: dev_type_mmap declares it (external linkage), the cdevsw points
 * at it, and the glue TU defines it. See that file's header for the mapping. */
dev_type_mmap(vms_mmap);

static struct cdevsw vms_cdevsw = {
	.d_open     = vms_open,
	.d_close    = vms_close,
	.d_read     = noread,
	.d_write    = nowrite,
	.d_ioctl    = vms_ioctl,
	.d_stop     = nostop,
	.d_tty      = notty,
	.d_poll     = nopoll,
	.d_mmap     = vms_mmap,   /* read-only logical-name arena (LNM$SYSTEM, vms-72da) */
	.d_kqfilter = nokqfilter,
	.d_discard  = nodiscard,
	.d_flag     = D_OTHER,
};

/*
 * THE EXECUTIVE ENTRY POINT IS NOT PRIVILEGE-GATED, exactly as on the Linux
 * substrate (src/kernel/vms_module.c). On OpenVMS the change-mode-to-kernel that
 * a $-service jackets is an unprivileged instruction available to every process;
 * access control lives INSIDE each service. So opening /dev/vms is open to any
 * process. The device node's mode is chosen by the harness (mknod; chmod 666) --
 * an OVMX design choice, not a VMS-authentic value, since /dev/vms has no VMS
 * counterpart (Rule 8).
 */
static int
vms_open(dev_t self __unused, int flag __unused, int mode __unused,
    struct lwp *l __unused)
{
	return 0;
}

static int
vms_close(dev_t self __unused, int flag __unused, int mode __unused,
    struct lwp *l __unused)
{
	return 0;
}

/*
 * Map the shared facility's Linux-style return (0, -EFAULT, -ERESTARTSYS) to a
 * NetBSD errno. The VMS status the caller actually reads is written INTO the
 * user arg struct by the facility (copied out via exec_copyout); this return
 * only distinguishes clean delivery (0) from a copy fault or the
 * unreachable-by-design interrupted wait. -ERESTARTSYS -> ERESTART restarts the
 * ioctl syscall and re-enters the wait (the "re-enter" effect libvmssys gives
 * on Linux).
 */
static int
vms_facility_errno(long r)
{
	if (r == 0)
		return 0;
	if (r == -EFAULT)
		return EFAULT;
	if (r == -ERESTARTSYS)
		return ERESTART;
	/* DELIVERAST returns -EAGAIN when no AST is deliverable at the caller's
	 * mode; userspace's deliver loop keys on EAGAIN to stop draining, so it
	 * must survive the mapping rather than collapse to EINVAL. */
	if (r == -EAGAIN)
		return EAGAIN;
	return EINVAL;
}

/*
 * vms_mbx_bigio - dispatch a MESSAGE-TRANSFER mailbox ioctl (WRITE/READ) whose
 * argument exceeds NetBSD's one-page IOCPARM_MAX (P4-A, rd vms-d7a; Option B).
 *
 * These two ops are encoded IOC_VOID (vms_mbx_nb.h), so the cdevsw framework did
 * NOT pre-copy the argument -- it stored the raw USER pointer in `data'
 * (sys_generic.c: `*(void **)data = SCARG(uap, data)'). We do the boundary
 * crossing ourselves: copyin the caller's argument into a kernel buffer, hand
 * that buffer to the SHARED facility (whose exec_copyin/exec_copyout are then
 * in-kernel copies against it, exactly as on the _IOWR control path), and copyout
 * the answer only on success. On -ERESTARTSYS (an interrupted mailbox read, the
 * WAITFR precedent) the facility wrote no status, so we skip the copyout and let
 * ERESTART re-enter. A bad user address is rejected here by copyin/copyout,
 * never fabricated (INV-6). `fn' is the facility handler; `argsz' its struct size.
 */
static int
vms_mbx_bigio(struct lwp *l, void *data, size_t argsz,
    long (*fn)(struct vms_proc *, unsigned long))
{
	void *uaddr = *(void **)data;   /* IOC_VOID: the caller's struct address */
	struct vms_proc *proc;
	void *kbuf;
	long r;

	kbuf = exec_alloc(argsz);
	if (kbuf == NULL)
		return ENOMEM;
	if (copyin(uaddr, kbuf, argsz)) {
		exec_free(kbuf);
		return EFAULT;
	}

	proc = vms_proc_find(l->l_proc->p_pid);
	if (proc == NULL) {
		exec_free(kbuf);
		return ESRCH;
	}

	r = fn(proc, (unsigned long)kbuf);
	if (r == 0 && copyout(kbuf, uaddr, argsz))
		r = -EFAULT;

	exec_free(kbuf);
	return vms_facility_errno(r);
}

/*
 * vms_acp_rw_bounce - dispatch the Files-11 ACP READVBLK/WRITEVBLK, whose arg
 * (vms_acp_rw_args) carries a SEPARATE user data-buffer POINTER (.buffer), not
 * an inline payload like every other facility. NetBSD's cdevsw framework does
 * exactly ONE user<->kernel boundary crossing -- for the _IOWR arg struct
 * itself -- so the SHARED handler's exec_copyout(args.buffer, ...), an in-kernel
 * memcpy on this backend, cannot reach that user address. We bounce the payload
 * here with the SAME manual-copy technique vms_mbx_bigio() uses for the mailbox
 * transfer ops: kmem a kernel buffer, rewrite args.buffer to it so the shared
 * (BYTE-UNCHANGED) handler memcpys against the bounce, then copyout the result
 * to the caller. DO NOT "simplify" this into the shared path: the shared handler
 * is platform-agnostic by design, and this user-copy glue belongs in the
 * platform dispatch, exactly where mbx's lives (vms-d5d).
 */
static int
vms_acp_rw_bounce(struct lwp *l, void *data, int for_write)
{
	struct vms_acp_rw_args *a = (struct vms_acp_rw_args *)data;
	void *ubuf = (void *)(uintptr_t)a->buffer;   /* caller's separate data buffer */
	uint32_t len = a->length;
	struct vms_proc *proc;
	void *bounce = NULL;
	long r;

	proc = vms_proc_find(l->l_proc->p_pid);
	if (proc == NULL)
		return ESRCH;

	/*
	 * Bounce only an in-range transfer. len == 0 moves nothing; len > 1 MiB
	 * (ACP_RW_MAX_XFER) the shared handler rejects with SS$_BADPARAM BEFORE it
	 * touches .buffer -- so both fall through with .buffer left as the user
	 * pointer, and we never kmem an attacker-sized bounce.
	 */
	if (len > 0 && len <= (1u << 20)) {
		bounce = exec_alloc(len);
		if (bounce == NULL)
			return ENOMEM;
		if (for_write && ubuf != NULL && copyin(ubuf, bounce, len)) {
			exec_free(bounce);
			return EFAULT;
		}
		a->buffer = (uint64_t)(uintptr_t)bounce;   /* handler memcpys the bounce */
	}

	r = for_write ? vms_ioctl_acp_writevb(proc, (unsigned long)data)
	              : vms_ioctl_acp_readvb(proc, (unsigned long)data);

	if (!for_write && bounce != NULL && r == 0 && a->xferred > 0) {
		uint32_t n = a->xferred > len ? len : a->xferred;
		if (copyout(bounce, ubuf, n))
			r = -EFAULT;
	}
	if (bounce != NULL) {
		/* Restore the caller's pointer so the framework's arg copyout does not
		 * leak the kernel bounce address back to userspace. */
		a->buffer = (uint64_t)(uintptr_t)ubuf;
		exec_free(bounce);
	}
	return vms_facility_errno(r);
}

/*
 * vms_tt_rw_bounce - dispatch a terminal $QIO read/write (rd vms-f8c). Like the
 * ACP's, the arg struct carries separate user pointers -- the data buffer and,
 * for a READPROMPT, the prompt -- which the shared handler's exec_copyin/out (an
 * in-kernel memcpy on this backend) cannot reach. Bounce them: copy the prompt
 * (and a write's data) in, rewrite the pointers to the kernel copies, run the
 * shared handler, copy a read's data out, restore the caller's pointers.
 */
#define VMS_TT_BOUNCE_MAX 1024     /* VMS_TT_LINE_MAX / VMS_TT_PROMPT_MAX bound */
static int
vms_tt_rw_bounce(struct lwp *l, u_long cmd, void *data)
{
	struct vms_proc *proc;
	void *kbuf = NULL, *kprompt = NULL, *kini = NULL;
	uint64_t ubuf, uprompt = 0, uini = 0;
	uint32_t len, plen = 0, ilen = 0;
	long r;

	proc = vms_proc_find(l->l_proc->p_pid);
	if (proc == NULL)
		return ESRCH;

	if (cmd == VMS_IOCTL_TT_READ) {
		struct vms_tt_read_args *a = data;

		ubuf = a->buf;
		len = a->bufsz > VMS_TT_BOUNCE_MAX ? VMS_TT_BOUNCE_MAX : a->bufsz;
		uprompt = a->prompt;
		plen = a->promptsz > VMS_TT_BOUNCE_MAX ? VMS_TT_BOUNCE_MAX : a->promptsz;
		if (len > 0) {
			kbuf = kmem_alloc(len, KM_SLEEP);
			a->buf = (uint64_t)(uintptr_t)kbuf;
			a->bufsz = len;
		}
		if (uprompt != 0 && plen > 0) {
			kprompt = kmem_alloc(plen, KM_SLEEP);
			if (copyin((void *)(uintptr_t)uprompt, kprompt, plen)) {
				r = -EFAULT;
				goto out_read;
			}
			a->prompt = (uint64_t)(uintptr_t)kprompt;
			a->promptsz = plen;
		}
		/* the initial line (TRM$_INISTRNG, rd vms-eb3d) is a third user
		 * buffer */
		uini = a->inistr;
		ilen = a->inisz > VMS_TT_BOUNCE_MAX ? VMS_TT_BOUNCE_MAX : a->inisz;
		if ((a->flags & VMS_TT_RD_INISTR) && uini != 0 && ilen > 0) {
			kini = kmem_alloc(ilen, KM_SLEEP);
			if (copyin((void *)(uintptr_t)uini, kini, ilen)) {
				r = -EFAULT;
				goto out_read;
			}
			a->inistr = (uint64_t)(uintptr_t)kini;
			a->inisz = ilen;
		}
		r = vms_ioctl_tt_read(proc, (unsigned long)data);
		if (r == 0 && kbuf != NULL && a->count > 0 &&
		    copyout(kbuf, (void *)(uintptr_t)ubuf,
		        a->count > len ? len : a->count))
			r = -EFAULT;
out_read:
		a->buf = ubuf;
		a->prompt = uprompt;
		a->inistr = uini;
		if (kbuf != NULL)
			kmem_free(kbuf, len);
		if (kprompt != NULL)
			kmem_free(kprompt, plen);
		if (kini != NULL)
			kmem_free(kini, ilen);
		return vms_facility_errno(r);
	} else {
		struct vms_tt_write_args *a = data;
		uint32_t done = 0, total = a->len, k;

		ubuf = a->buf;
		kbuf = kmem_alloc(VMS_TT_BOUNCE_MAX, KM_SLEEP);
		r = 0;
		a->status = SS__NORMAL;
		/* in slices: a write is not bounded by the line length. At least
		 * one pass: an EMPTY record (P2 = 0, P4 " ") is still a record --
		 * its new line and carriage return are a blank line, as DCL's
		 * blank output lines are on VAX V7.3 (the vax-show-cpu /
		 * vax-show-process goldens). Skipping it dropped every blank line
		 * DCL wrote on NetBSD (rd vms-1b6a). */
		do {
			k = total - done > VMS_TT_BOUNCE_MAX ? VMS_TT_BOUNCE_MAX : total - done;
			if (k && copyin((void *)(uintptr_t)(ubuf + done), kbuf, k)) {
				r = -EFAULT;
				break;
			}
			a->buf = (uint64_t)(uintptr_t)kbuf;
			a->len = k;
			r = vms_ioctl_tt_write(proc, (unsigned long)data);
			if (r != 0 || !(a->status & 1))
				break;
			done += k;
		} while (done < total);
		a->buf = ubuf;
		a->len = total;
		kmem_free(kbuf, VMS_TT_BOUNCE_MAX);
		return vms_facility_errno(r);
	}
}

static int
vms_ioctl(dev_t self __unused, u_long cmd, void *data, int flag __unused,
    struct lwp *l)
{
	struct vms_ping_args *pa;
	struct vms_proc *proc;
	void *uarg;
	long r;

	switch (cmd) {
	case VMS_IOCTL_PING:
		/*
		 * PING is _IOWR: NetBSD has ALREADY copied the caller's struct into
		 * the kernel-resident `data' and will copy our answer out after we
		 * return. So we operate on `data' directly -- no copyin/copyout here.
		 */
		pa = (struct vms_ping_args *)data;
		if (pa->magic != VMS_PING_REQ) {
			pa->magic       = 0;
			pa->abi_version = VMS_PING_ABI_VERSION;
			pa->substrate   = VMS_SUBSTRATE_NETBSD;
			pa->status      = VMS_SS_BADPARAM;
			return 0;
		}
		pa->magic       = VMS_PING_ACK;
		pa->abi_version = VMS_PING_ABI_VERSION;
		pa->substrate   = VMS_SUBSTRATE_NETBSD;
		pa->status      = VMS_SS_NORMAL;
		return 0;

	/*
	 * System memory statistics ($GETSYI-style; SHOW MEMORY's "Physical Memory
	 * Usage" section, rd vms-a3cd). System-wide, so -- like PING above and
	 * unlike the process-table group below -- it needs no proc lookup: it reads
	 * the global uvm counters directly. _IOWR, so `data' is the kernel-resident
	 * copy NetBSD copies back out on return 0. ovmx_sysmem_bytes() (the
	 * dedicated uvm-only TU vms_sysmem_netbsd.c) sources total/free physical
	 * memory in bytes via the MAINTAINED accessor uvm_availmem(true); when uvm
	 * is not yet up it returns 0 and we leave VMS_SYIMEM_V_PHYS clear so the
	 * renderer honestly omits the section (INV-6), never a fabricated 0. */
	case VMS_IOCTL_GETSYIMEM: {
		struct vms_getsyi_mem_args *ma = (struct vms_getsyi_mem_args *)data;
		uint64_t total_b = 0, free_b = 0;

		ma->info.total_bytes  = 0;
		ma->info.free_bytes   = 0;
		ma->info.fields_valid = 0;
		ma->info.reserved     = 0;
		ma->reserved          = 0;
		if (ovmx_sysmem_bytes(&total_b, &free_b)) {
			ma->info.total_bytes  = total_b;
			ma->info.free_bytes   = free_b;
			ma->info.fields_valid = VMS_SYIMEM_V_PHYS;
		}
		ma->status = VMS_SS_NORMAL;
		return 0;
	}

	/*
	 * Event-flag facility. These are _IOWR: NetBSD has already copied the
	 * caller's argument into the kernel buffer `data' and will copy our answer
	 * back out after we return. We hand `data' straight to the shared facility,
	 * whose exec_copyin/exec_copyout are in-kernel copies on this backend.
	 * Nothing here interprets the argument -- the facility
	 * (src/kernel-core/vms_eflag.c), identical to the Linux one, does.
	 */
	case VMS_IOCTL_SETEF:
	case VMS_IOCTL_CLREF:
	case VMS_IOCTL_WAITFR:
	case VMS_IOCTL_WFLOR:
	case VMS_IOCTL_WFLAND:
	case VMS_IOCTL_READEF:
	case VMS_IOCTL_ASCEFC:
	case VMS_IOCTL_DACEFC:
	case VMS_IOCTL_DLCEFC:
		uarg = data;
		proc = vms_proc_find(l->l_proc->p_pid);
		if (proc == NULL)
			return ESRCH;

		switch (cmd) {
		case VMS_IOCTL_SETEF:
			r = vms_ioctl_setef(proc, (unsigned long)uarg);  break;
		case VMS_IOCTL_CLREF:
			r = vms_ioctl_clref(proc, (unsigned long)uarg);  break;
		case VMS_IOCTL_WAITFR:
			r = vms_ioctl_waitfr(proc, (unsigned long)uarg); break;
		case VMS_IOCTL_WFLOR:
			r = vms_ioctl_wflor(proc, (unsigned long)uarg);  break;
		case VMS_IOCTL_WFLAND:
			r = vms_ioctl_wfland(proc, (unsigned long)uarg); break;
		case VMS_IOCTL_READEF:
			r = vms_ioctl_readef(proc, (unsigned long)uarg); break;
		case VMS_IOCTL_ASCEFC:
			r = vms_ioctl_ascefc(proc, (unsigned long)uarg); break;
		case VMS_IOCTL_DACEFC:
			r = vms_ioctl_dacefc(proc, (unsigned long)uarg); break;
		case VMS_IOCTL_DLCEFC:
			r = vms_ioctl_dlcefc(proc, (unsigned long)uarg); break;
		default:
			return ENOTTY;   /* unreachable */
		}
		return vms_facility_errno(r);

	/*
	 * System time, $GETTIM/$GETUTC/$SETIME (rd vms-642): the shared facility
	 * src/kernel-core/vms_systime.c, the same dispatch shape as the event
	 * flags above (the caller's proc carries the privileges $SETIME needs).
	 */
	case VMS_IOCTL_SYSTIME:
		proc = vms_proc_find(l->l_proc->p_pid);
		if (proc == NULL)
			return ESRCH;
		return vms_facility_errno(vms_ioctl_systime(proc, (unsigned long)data));

	/*
	 * AST facility (src/kernel-core/vms_ast.c) and access-mode facility
	 * (src/kernel-core/vms_access.c) -- P4-A. Same dispatch shape as event
	 * flags: find-or-create the caller's proc, hand the framework's kernel
	 * buffer `data' straight to the shared facility, map its Linux-style
	 * return to a NetBSD errno. Nothing here interprets the argument.
	 *
	 * DIRECTION / COPY (see vms_ast_nb.h): the request numbers carry the SAME
	 * direction class as vms_ioctl.h. For _IOWR ($SETAST/$SETPRV/$CHKPRIV/
	 * ENTER_IMAGE/IMAGE_RUNDOWN) the framework copies `data' IN before and OUT
	 * after -- full round-trip. For _IOR ($GETMODE/DELIVERAST) it zeroes `data',
	 * the facility fills it (neither reads input), and the framework copies OUT.
	 * For _IOW ($SETMODE/$DCLAST) the framework copies the request IN but does
	 * NOT copy OUT, so the facility's args.status is applied but not returned to
	 * userspace on NetBSD (the driver never sees the user address). That is a
	 * property of the shared _IOW request number, not a fabricated result: the
	 * command's EFFECT is observable through the paired _IOR/_IOWR command
	 * ($GETMODE after $SETMODE, DELIVERAST after $DCLAST). No silent success is
	 * faked (INV-6). DELIVERAST's "no AST pending" is -EAGAIN -> EAGAIN.
	 */
	case VMS_IOCTL_DCLAST:
	case VMS_IOCTL_SETAST:
	case VMS_IOCTL_DELIVERAST:
	case VMS_IOCTL_SETMODE:
	case VMS_IOCTL_GETMODE:
	case VMS_IOCTL_SETPRV:
	case VMS_IOCTL_CHKPRIV:
	case VMS_IOCTL_ENTER_IMAGE:
	case VMS_IOCTL_IMAGE_RUNDOWN:
	case VMS_IOCTL_SUBSTRATE_ID:   /* rd vms-ac48 */
	case VMS_IOCTL_KFE:            /* rd vms-7c64: the known-file list */
	case VMS_IOCTL_NATIVE_PAGE0:   /* rd vms-b869: CMKRNL, once, activator only */
	case VMS_IOCTL_POWER:          /* rd vms-137e */
	case VMS_IOCTL_NETCFG:         /* rd vms-137e */
		uarg = data;
		proc = vms_proc_find(l->l_proc->p_pid);
		if (proc == NULL)
			return ESRCH;

		switch (cmd) {
		case VMS_IOCTL_DCLAST:
			r = vms_ioctl_dclast(proc, (unsigned long)uarg);        break;
		case VMS_IOCTL_SETAST:
			r = vms_ioctl_setast(proc, (unsigned long)uarg);        break;
		case VMS_IOCTL_DELIVERAST:
			r = vms_ioctl_deliverast(proc, (unsigned long)uarg);    break;
		case VMS_IOCTL_SETMODE:
			r = vms_ioctl_setmode(proc, (unsigned long)uarg);       break;
		case VMS_IOCTL_GETMODE:
			r = vms_ioctl_getmode(proc, (unsigned long)uarg);       break;
		case VMS_IOCTL_SETPRV:
			r = vms_ioctl_setprv(proc, (unsigned long)uarg);        break;
		case VMS_IOCTL_CHKPRIV:
			r = vms_ioctl_chkpriv(proc, (unsigned long)uarg);       break;
		case VMS_IOCTL_ENTER_IMAGE:
			r = vms_ioctl_enter_image(proc, (unsigned long)uarg);   break;
		case VMS_IOCTL_IMAGE_RUNDOWN:
			r = vms_ioctl_image_rundown(proc, (unsigned long)uarg); break;
		case VMS_IOCTL_SUBSTRATE_ID:
			r = vms_ioctl_substrate_id(proc, (unsigned long)uarg);  break;
		case VMS_IOCTL_KFE:
			r = vms_ioctl_kfe(proc, (unsigned long)uarg);           break;
		case VMS_IOCTL_NATIVE_PAGE0:
			r = vms_ioctl_native_page0(proc, (unsigned long)uarg);  break;
		case VMS_IOCTL_POWER:
			r = vms_ioctl_power(proc, (unsigned long)uarg);         break;
		case VMS_IOCTL_NETCFG:
			r = vms_ioctl_netcfg(proc, (unsigned long)uarg);        break;
		default:
			return ENOTTY;   /* unreachable */
		}
		return vms_facility_errno(r);

	/*
	 * Mailbox CONTROL ioctls (MBAn:, P4-A). All _IOWR and <= 40 bytes, so the
	 * same framework pre-copy model as event flags: NetBSD copied the argument
	 * into `data' and copies our answer back out. We hand `data' to the shared
	 * facility (src/kernel-core/vms_mbx.c), identical to the Linux one.
	 */
	case VMS_IOCTL_MBX_CREATE:
	case VMS_IOCTL_MBX_ASSIGN:
	case VMS_IOCTL_MBX_DELMBX:
	case VMS_IOCTL_MBX_SET_WRTATTN:
	case VMS_IOCTL_MBX_CHKACC:
		uarg = data;
		proc = vms_proc_find(l->l_proc->p_pid);
		if (proc == NULL)
			return ESRCH;

		switch (cmd) {
		case VMS_IOCTL_MBX_CREATE:
			r = vms_ioctl_mbx_create(proc, (unsigned long)uarg);      break;
		case VMS_IOCTL_MBX_ASSIGN:
			r = vms_ioctl_mbx_assign(proc, (unsigned long)uarg);      break;
		case VMS_IOCTL_MBX_DELMBX:
			r = vms_ioctl_mbx_delmbx(proc, (unsigned long)uarg);      break;
		case VMS_IOCTL_MBX_SET_WRTATTN:
			r = vms_ioctl_mbx_set_wrtattn(proc, (unsigned long)uarg); break;
		case VMS_IOCTL_MBX_CHKACC:
			r = vms_ioctl_mbx_chkacc(proc, (unsigned long)uarg);      break;
		default:
			return ENOTTY;   /* unreachable */
		}
		return vms_facility_errno(r);

	/*
	 * Mailbox MESSAGE-TRANSFER ioctls. IOC_VOID (their >page argument can't ride
	 * the framework pre-copy path, Option B) -- the driver does the copyin/copyout
	 * itself. See vms_mbx_bigio() and vms_mbx_nb.h's COPY MODEL note.
	 */
	case VMS_IOCTL_MBX_WRITE:
		return vms_mbx_bigio(l, data, sizeof(struct vms_mbx_write_args),
		    vms_ioctl_mbx_write);
	case VMS_IOCTL_MBX_READ:
		return vms_mbx_bigio(l, data, sizeof(struct vms_mbx_read_args),
		    vms_ioctl_mbx_read);

	/*
	 * Files-11 (ODS-2) ACP file operations (vms-d5d, epic vms-208): the VAX
	 * runtime reaches SYS$DISK over the executive ACP, not the vmsfs.ko VFS
	 * mount. These are _IOWR and <= 344 bytes (fileop_args), so they ride the
	 * framework pre-copy path -- hand `data' straight to the shared handler
	 * (src/kernel-core/vmsfs_acp.c), identical to the Linux vms.ko dispatch
	 * (vms_module.c). READVBLK/WRITEVBLK are the EXCEPTION: their arg carries a
	 * separate user data-buffer pointer, so they route through vms_acp_rw_bounce.
	 */
	case VMS_IOCTL_ACP_MOUNT:
	case VMS_IOCTL_ACP_DMOUNT:
	case VMS_IOCTL_ACP_ASSIGN:
	case VMS_IOCTL_ACP_ACCESS:
	case VMS_IOCTL_ACP_DEACCESS:
	case VMS_IOCTL_ACP_FLOCK:
	case VMS_IOCTL_ACP_ACPCONTROL:
	case VMS_IOCTL_ACP_FILEOP:
	case VMS_IOCTL_GETVOL:
	case VMS_IOCTL_DISK_RESOLVE:
	case VMS_IOCTL_TERM_CREATE:
	case VMS_IOCTL_TERM_DELETE:
	case VMS_IOCTL_TERM_RESOLVE:
	case VMS_IOCTL_TERM_SETLOGIN:
	case VMS_IOCTL_TERM_GETLOGIN:
	case VMS_IOCTL_TERM_SETRPI:
	case VMS_IOCTL_TERM_GETRPI:
	case VMS_IOCTL_TERM_SETCHAR:
		uarg = data;
		proc = vms_proc_find(l->l_proc->p_pid);
		if (proc == NULL)
			return ESRCH;

		switch (cmd) {
		case VMS_IOCTL_ACP_MOUNT:
			r = vms_ioctl_acp_mount(proc, (unsigned long)uarg);      break;
		case VMS_IOCTL_ACP_DMOUNT:
			r = vms_ioctl_acp_dmount(proc, (unsigned long)uarg);     break;
		case VMS_IOCTL_ACP_ASSIGN:
			r = vms_ioctl_acp_assign(proc, (unsigned long)uarg);     break;
		case VMS_IOCTL_ACP_ACCESS:
			r = vms_ioctl_acp_access(proc, (unsigned long)uarg);     break;
		case VMS_IOCTL_ACP_DEACCESS:
			r = vms_ioctl_acp_deaccess(proc, (unsigned long)uarg);   break;
		case VMS_IOCTL_ACP_FLOCK:       /* rd vms-326 piece 2b */
			r = vms_ioctl_acp_flock(proc, (unsigned long)uarg);      break;
		case VMS_IOCTL_ACP_ACPCONTROL:
			r = vms_ioctl_acp_acpcontrol(proc, (unsigned long)uarg); break;
		case VMS_IOCTL_ACP_FILEOP:
			r = vms_ioctl_acp_fileop(proc, (unsigned long)uarg);     break;
		case VMS_IOCTL_GETVOL:
			r = vms_ioctl_acp_getvol(proc, (unsigned long)uarg);     break;
		case VMS_IOCTL_DISK_RESOLVE:
			r = vms_ioctl_disk_resolve(proc, (unsigned long)uarg);   break;
		case VMS_IOCTL_TERM_CREATE:
			r = vms_ioctl_term_create(proc, (unsigned long)uarg);    break;
		case VMS_IOCTL_TERM_DELETE:
			r = vms_ioctl_term_delete(proc, (unsigned long)uarg);    break;
		case VMS_IOCTL_TERM_RESOLVE:
			r = vms_ioctl_term_resolve(proc, (unsigned long)uarg);   break;
		case VMS_IOCTL_TERM_SETLOGIN:
			r = vms_ioctl_term_setlogin(proc, (unsigned long)uarg);  break;
		case VMS_IOCTL_TERM_GETLOGIN:
			r = vms_ioctl_term_getlogin(proc, (unsigned long)uarg);  break;
		case VMS_IOCTL_TERM_SETRPI:
			r = vms_ioctl_term_setrpi(proc, (unsigned long)uarg);    break;
		case VMS_IOCTL_TERM_GETRPI:
			r = vms_ioctl_term_getrpi(proc, (unsigned long)uarg);    break;
		case VMS_IOCTL_TERM_SETCHAR:
			r = vms_ioctl_term_setchar(proc, (unsigned long)uarg);   break;
		default:
			return ENOTTY;   /* unreachable */
		}
		return vms_facility_errno(r);

	/*
	 * DEVICE-TABLE facility (src/kernel-core/vms_devtab.c) -- rd vms-618, the
	 * LAST executive facility to join this module. Same dispatch shape as every
	 * other facility above: find-or-create the caller's proc, hand the
	 * framework's kernel buffer `data' straight to the SHARED facility, map its
	 * Linux-style return to a NetBSD errno. Nothing here interprets the
	 * argument, and nothing here is substrate-local: $ALLOC's answer comes from
	 * the ONE executive-resident device table every process on the node shares,
	 * which is the whole point (INV-6 -- a substrate-local ALLOC that returned
	 * success with no real table would pass every single-process test and still
	 * be a facade; the decisive property is that a SECOND process is refused
	 * SS$_DEVALLOC).
	 *
	 * $ALLOC (0x55) is the DCL MOUNT prerequisite: dcl_cmd_misc.c's cmd_mount()
	 * calls vms_kif_alloc(dev) BEFORE vms_kif_acp_mount(), so while this
	 * answered ENOTTY no MOUNT of any device could succeed on NetBSD/vax.
	 *
	 * $DASSGN (0x51, wired by vms-329) MOVES HERE from the substrate-local
	 * fallback chain this file used to carry: vms_devtab.c's handler is a strict
	 * superset -- device channels FIRST, then file-class (ACP), then mailbox --
	 * so there is now exactly one $DASSGN implementation, and a device channel
	 * (impossible before the table existed) is released correctly. A channel
	 * that is none of the three still gets SS$_IVCHAN, never a fabricated
	 * success.
	 */
	/*
	 * Device-table facility (src/kernel-core/vms_devtab.c). rd vms-6a6: the
	 * $ASSIGN/$GETDVI/device-scan/terminal ioctls were handled by the SHARED
	 * kernel-core code (already compiled + linked into vms.kmod, declared in
	 * vms_internal.h) but were NEVER routed here -- they fell through the outer
	 * default: ENOTTY -> SS$_ILLIOFUNC, so on VAX SHOW DEVICE printed nothing,
	 * SHOW DEVICES enumerated nothing, and SHOW USERS reported 0 users (no login
	 * could bind its console terminal via $ASSIGN + SETTERM, so vms_proctab's
	 * classifier never stamped any process INTERACTIVE). The device table AND the
	 * console terminal OPA0: are already populated on VAX (vms_devtab_init() +
	 * vms_blockdev_netbsd_register_units at attach); this just wires the dispatch,
	 * exactly as x86 does (src/kernel/vms_module.c). Same marshaling as the
	 * $DASSGN/$ALLOC group: find-or-create the caller's proc, hand the framework's
	 * kernel buffer `data' straight to the shared (proc, arg) handler.
	 */
	case VMS_IOCTL_ASSIGN:
	case VMS_IOCTL_DASSGN:
	case VMS_IOCTL_ALLOC:
	case VMS_IOCTL_DALLOC:
	case VMS_IOCTL_GETDVI:
	case VMS_IOCTL_DEVSCAN:
	case VMS_IOCTL_TTSETMODE:
	case VMS_IOCTL_SETTERM:
		uarg = data;
		proc = vms_proc_find(l->l_proc->p_pid);
		if (proc == NULL)
			return ESRCH;

		switch (cmd) {
		case VMS_IOCTL_ASSIGN:
			r = vms_ioctl_assign(proc, (unsigned long)uarg);    break;
		case VMS_IOCTL_DASSGN:
			r = vms_ioctl_dassgn(proc, (unsigned long)uarg);    break;
		case VMS_IOCTL_ALLOC:
			r = vms_ioctl_alloc(proc, (unsigned long)uarg);     break;
		case VMS_IOCTL_DALLOC:
			r = vms_ioctl_dalloc(proc, (unsigned long)uarg);    break;
		case VMS_IOCTL_GETDVI:
			r = vms_ioctl_getdvi(proc, (unsigned long)uarg);    break;
		case VMS_IOCTL_DEVSCAN:
			r = vms_ioctl_devscan(proc, (unsigned long)uarg);   break;
		case VMS_IOCTL_TTSETMODE:
			r = vms_ioctl_ttsetmode(proc, (unsigned long)uarg); break;
		case VMS_IOCTL_SETTERM:
			r = vms_ioctl_setterm(proc, (unsigned long)uarg);   break;
		default:
			return ENOTTY;   /* unreachable */
		}
		return vms_facility_errno(r);

	/*
	 * The terminal class driver (rd vms-f8c, src/kernel-core/vms_tt.c):
	 * $QIO terminal reads/writes carry SEPARATE user buffer pointers (the
	 * data, the READPROMPT prompt), bounced here exactly as the ACP's are.
	 */
	case VMS_IOCTL_TT_READ:
	case VMS_IOCTL_TT_WRITE:
		return vms_tt_rw_bounce(l, cmd, data);
	case VMS_IOCTL_TT_SETMODE:
		proc = vms_proc_find(l->l_proc->p_pid);
		if (proc == NULL)
			return ESRCH;
		return vms_facility_errno(vms_ioctl_tt_setmode(proc, (unsigned long)data));
	case VMS_IOCTL_TT_SENSE:
		proc = vms_proc_find(l->l_proc->p_pid);
		if (proc == NULL)
			return ESRCH;
		return vms_facility_errno(vms_ioctl_tt_sense(proc, (unsigned long)data));
	case VMS_IOCTL_TT_OOBAST:        /* rd vms-f0fb: out-of-band ASTs */
		proc = vms_proc_find(l->l_proc->p_pid);
		if (proc == NULL)
			return ESRCH;
		return vms_facility_errno(vms_ioctl_tt_oobast(proc, (unsigned long)data));
	case VMS_IOCTL_TT_BRKTHRU:       /* rd vms-53a: broadcast to a terminal */
		proc = vms_proc_find(l->l_proc->p_pid);
		if (proc == NULL)
			return ESRCH;
		return vms_facility_errno(vms_ioctl_tt_brkthru(proc, (unsigned long)data));
	case VMS_IOCTL_TT_TYPAHD:        /* rd vms-d3cd: IO$M_TYPEAHDCNT */
		proc = vms_proc_find(l->l_proc->p_pid);
		if (proc == NULL)
			return ESRCH;
		return vms_facility_errno(vms_ioctl_tt_typahd(proc, (unsigned long)data));
	case VMS_IOCTL_TT_CANCEL:        /* rd vms-0a7 S2: $CANCEL of a read */
		proc = vms_proc_find(l->l_proc->p_pid);
		if (proc == NULL)
			return ESRCH;
		return vms_facility_errno(vms_ioctl_tt_cancel(proc, (unsigned long)data));

	case VMS_IOCTL_ACP_READVBLK:
		return vms_acp_rw_bounce(l, data, 0);
	case VMS_IOCTL_ACP_WRITEVBLK:
		return vms_acp_rw_bounce(l, data, 1);

	/*
	 * Process-table facility (src/kernel-core/vms_proctab.c) -- P4-A, rd
	 * vms-ca7. Same dispatch shape as event flags: find-or-create the caller's
	 * proc, hand the framework's kernel buffer `data' straight to the shared
	 * facility, map its Linux-style return to a NetBSD errno. All _IOWR and <=
	 * 288 bytes (getjpi_args), so all ride the framework pre-copy path -- no
	 * IOC_VOID big-io shape (unlike the mailbox WRITE/READ transfer ops).
	 *
	 * $GETJPI/$PROCSCAN read a process's identity + real host accounting out of
	 * the ONE executive process table (vms_proc_hash) every process shares;
	 * $SETPRN records this process's name there where another process's $GETJPI
	 * can resolve it -- the INV-6-decisive property, the whole reason the name
	 * lives in the kernel and not in the asking process. $HIBER/$WAKE block/
	 * release in the executive (interruptible by deliverable ASTs); $SETIDENT/
	 * $ESTABLISH_SYSTEM stamp an authenticated / SYSTEM identity, gated by the
	 * executive itself: ESTABLISH_SYSTEM once per boot, SETIDENT for a process being
	 * logged in that holds CMKRNL (rd vms-a2c).
	 */
	case VMS_IOCTL_SETPRN:
	case VMS_IOCTL_GETJPI:
	case VMS_IOCTL_PROCSCAN:
	case VMS_IOCTL_SETIDENT:
	case VMS_IOCTL_ESTABLISH_SYSTEM:
	case VMS_IOCTL_HIBER:
	case VMS_IOCTL_WAKE:
	case VMS_IOCTL_SETEXIT:
	case VMS_IOCTL_GETEXIT:
	case VMS_IOCTL_SETCLI:
	case VMS_IOCTL_GETCLI:
	case VMS_IOCTL_DFPROT:
	case VMS_IOCTL_DDIR:
	case VMS_IOCTL_PPROP:
	case VMS_IOCTL_LGI:
	case VMS_IOCTL_RIGHTS:
	case VMS_IOCTL_PRI:
	case VMS_IOCTL_BRKAUTH:
	case VMS_IOCTL_PROCCTL:
	case VMS_IOCTL_CREPRC_PCB:
	case VMS_IOCTL_PQL_LOAD:
	case VMS_IOCTL_SPAWN_NOTIFY:
	case VMS_IOCTL_CREPRC_SYNC:
		uarg = data;
		/* $CREPRC's creation record (rd vms-416d): ARRIVE/HOLD come from a
		 * task with no PCB yet; the facility takes NULL and makes none. */
		if (cmd == VMS_IOCTL_CREPRC_SYNC)
			return vms_facility_errno(vms_ioctl_creprc_sync(
			    vms_proc_find(l->l_proc->p_pid), (unsigned long)uarg));
		/* ESTABLISH_SYSTEM is the boot task's, which has no row yet: the
		 * facility makes it (vms_proc_create_boot_task). Every other caller
		 * the executive did not create is refused. */
		proc = vms_proc_find(l->l_proc->p_pid);
		if (proc == NULL && cmd != VMS_IOCTL_ESTABLISH_SYSTEM)
			return ESRCH;

		switch (cmd) {
		case VMS_IOCTL_SETPRN:
			r = vms_ioctl_setprn(proc, (unsigned long)uarg);            break;
		case VMS_IOCTL_GETJPI:
			r = vms_ioctl_getjpi(proc, (unsigned long)uarg);           break;
		case VMS_IOCTL_PROCSCAN:
			r = vms_ioctl_procscan(proc, (unsigned long)uarg);         break;
		case VMS_IOCTL_SETIDENT:
			r = vms_ioctl_setident(proc, (unsigned long)uarg);         break;
		case VMS_IOCTL_ESTABLISH_SYSTEM:
			r = vms_ioctl_establish_system(proc, (unsigned long)uarg); break;
		case VMS_IOCTL_HIBER:
			r = vms_ioctl_hiber(proc, (unsigned long)uarg);            break;
		case VMS_IOCTL_WAKE:
			r = vms_ioctl_wake(proc, (unsigned long)uarg);             break;
		/* $EXIT/$STATUS + CLI invocation context (vms-f60d) */
		case VMS_IOCTL_SETEXIT:
			r = vms_ioctl_setexit(proc, (unsigned long)uarg);          break;
		case VMS_IOCTL_GETEXIT:
			r = vms_ioctl_getexit(proc, (unsigned long)uarg);          break;
		case VMS_IOCTL_SETCLI:
			r = vms_ioctl_setcli(proc, (unsigned long)uarg);           break;
		case VMS_IOCTL_GETCLI:
			r = vms_ioctl_getcli(proc, (unsigned long)uarg);           break;
		case VMS_IOCTL_DFPROT:
			r = vms_ioctl_dfprot(proc, (unsigned long)uarg);           break;
		case VMS_IOCTL_DDIR:
			r = vms_ioctl_ddir(proc, (unsigned long)uarg);             break;
		case VMS_IOCTL_PPROP:
			r = vms_ioctl_pprop(proc, (unsigned long)uarg);            break;
		case VMS_IOCTL_LGI:
			r = vms_ioctl_lgi(proc, (unsigned long)uarg);              break;
		case VMS_IOCTL_RIGHTS:
			r = vms_ioctl_rights(proc, (unsigned long)uarg);           break;
		case VMS_IOCTL_PRI:
			r = vms_ioctl_pri(proc, (unsigned long)uarg);              break;
		case VMS_IOCTL_BRKAUTH:
			r = vms_ioctl_brkauth(proc, (unsigned long)uarg);          break;
		case VMS_IOCTL_PROCCTL:   /* rd vms-8e9 */
			r = vms_ioctl_procctl(proc, (unsigned long)uarg);          break;
		case VMS_IOCTL_CREPRC_PCB:   /* rd vms-c43 */
			r = vms_ioctl_creprc_pcb(proc, (unsigned long)uarg);       break;
		case VMS_IOCTL_PQL_LOAD:     /* rd vms-89dd8 */
			r = vms_ioctl_pql_load(proc, (unsigned long)uarg);         break;
		/* /NOWAIT subprocess-exit completion arm (vms-e9a B1) */
		case VMS_IOCTL_SPAWN_NOTIFY:
			r = vms_ioctl_spawn_notify(proc, (unsigned long)uarg);     break;
		default:
			return ENOTTY;   /* unreachable */
		}
		return vms_facility_errno(r);

	/*
	 * Cluster diagnostic reads -- CLUSTER_DIAG_PORT/_CONN/_CSB (E47,
	 * docs/cluster-integration-notes.md). The port's SDA SHOW PORT-
	 * equivalent (vms_pe.c), SCS's SHOW CONNECTIONS-equivalent (vms_scs.c)
	 * and the connection manager's own CLUB/CSB read (vms_cnxman.c) are
	 * DISPATCH-ALWAYS: each is a pure projection of real executive cluster
	 * state under the fork mutex, honestly SS$_NOSUCHDEV + an all-zero row
	 * before CLUSTER_START (INV-6), never an ioctl-level failure. Like
	 * VMS_IOCTL_GETSYIMEM above and unlike the lock-manager group below,
	 * they need no proc lookup at all: every handler ignores its `proc`
	 * argument (`(void)proc;` in vms_devtab.c), so a caller that has never
	 * registered a VMS process still gets the executive's real answer.
	 */
	case VMS_IOCTL_CLUSTER_DIAG_PORT:
		return vms_facility_errno(
		    vms_ioctl_cluster_diag_port(NULL, (unsigned long)data));
	case VMS_IOCTL_CLUSTER_DIAG_CONN:
		return vms_facility_errno(
		    vms_ioctl_cluster_diag_conn(NULL, (unsigned long)data));
	case VMS_IOCTL_CLUSTER_DIAG_CSB:
		return vms_facility_errno(
		    vms_ioctl_cluster_diag_csb(NULL, (unsigned long)data));
	/* E69: the join transition ring, same DISPATCH-ALWAYS terms as the
	 * three above -- a read-only projection of real executive state, whose
	 * whole purpose is to be readable on a node whose join is stuck. */
	case VMS_IOCTL_CLUSTER_DIAG_JOIN:
		return vms_facility_errno(
		    vms_ioctl_cluster_diag_join(NULL, (unsigned long)data));
	/* rd vms-94c: the DLM arm's emit ledger, same DISPATCH-ALWAYS terms --
	 * a read-only projection of struct vms_dlm_scs under the fork mutex,
	 * and the run that most needs it is one where the arm never started. */
	case VMS_IOCTL_CLUSTER_DIAG_DLM:
		return vms_facility_errno(
		    vms_ioctl_cluster_diag_dlm(NULL, (unsigned long)data));

	/*
	 * Lock-manager facility (DLM, src/kernel-core/vms_lock.c) -- P4-A, rd
	 * vms-ff7, the LAST executive facility. Same dispatch shape as the others:
	 * find-or-create the caller's proc, hand the framework's kernel buffer `data'
	 * straight to the shared facility, map its Linux-style return to a NetBSD
	 * errno. All five are _IOWR and small (<= 104 bytes, vms_enq_args), so all
	 * ride the framework pre-copy path -- no IOC_VOID big-io shape (unlike the
	 * mailbox WRITE/READ transfer ops).
	 *
	 * $ENQ/$CONVERT take/upgrade a lock on a NAMED resource held in the ONE
	 * executive resource database (vms_res_hash) every process shares, so an
	 * incompatible request from a DIFFERENT process genuinely blocks or is
	 * refused -- the INV-6-decisive property. A synchronous ($ENQW) request that
	 * cannot be granted at once BLOCKS in the executive (exec_cv_wait_timeout in
	 * enq_wait_sync) until granted or a wait-for cycle is detected (SS$_DEADLOCK);
	 * that in-kernel wait can return -ERESTARTSYS, which vms_facility_errno maps
	 * to ERESTART so the ioctl restarts, exactly as the event-flag WAITFR path
	 * does. GET_RESMASTER is a read-only DLM directory/mastering view.
	 * DLM_XNODE (FC-P0.12, dispatch parity with the Linux vms_module.c switch,
	 * vms-94c/DLM epic vms-7fa rung 1) delivers a decoded remote DLM request to
	 * vms_lock_dlm_xnode_dispatch; rung 1 returns SS$_UNSUPPORTED (no fabricated
	 * cross-node grant, INV-6).
	 */
	case VMS_IOCTL_ENQ:
	case VMS_IOCTL_DEQ:
	case VMS_IOCTL_CONVERT:
	case VMS_IOCTL_GETLKI:
	case VMS_IOCTL_GET_RESMASTER:
	case VMS_IOCTL_DLM_MEMBER_DEPART:
	case VMS_IOCTL_DLM_GET_GRANTED:
	case VMS_IOCTL_DLM_ENUM_WAITS:
	case VMS_IOCTL_DLM_ENUM_STANDING:
	case VMS_IOCTL_DLM_XNODE:
	case VMS_IOCTL_CLUSTER_MEMBER_GET:
	case VMS_IOCTL_CLUSTER_SETCLUEVT:
	case VMS_IOCTL_CLUSTER_GETSYI:
	case VMS_IOCTL_SYSGEN_LOAD:
	case VMS_IOCTL_CLUSTER_START:
	case VMS_IOCTL_CLUSTER_STOP:
		uarg = data;
		proc = vms_proc_find(l->l_proc->p_pid);
		if (proc == NULL)
			return ESRCH;

		switch (cmd) {
		case VMS_IOCTL_ENQ:
			r = vms_ioctl_enq(proc, (unsigned long)uarg);           break;
		case VMS_IOCTL_DEQ:
			r = vms_ioctl_deq(proc, (unsigned long)uarg);           break;
		case VMS_IOCTL_CONVERT:
			r = vms_ioctl_convert(proc, (unsigned long)uarg);       break;
		case VMS_IOCTL_GETLKI:
			r = vms_ioctl_getlki(proc, (unsigned long)uarg);        break;
		case VMS_IOCTL_GET_RESMASTER:
			r = vms_ioctl_get_resmaster(proc, (unsigned long)uarg); break;
		case VMS_IOCTL_DLM_MEMBER_DEPART:
			r = vms_ioctl_dlm_member_depart(proc, (unsigned long)uarg); break;
		case VMS_IOCTL_DLM_GET_GRANTED:
			r = vms_ioctl_dlm_get_granted(proc, (unsigned long)uarg); break;
		case VMS_IOCTL_DLM_ENUM_WAITS:
			r = vms_ioctl_dlm_enum_waits(proc, (unsigned long)uarg); break;
		case VMS_IOCTL_DLM_ENUM_STANDING:
			r = vms_ioctl_dlm_enum_standing(proc, (unsigned long)uarg); break;
		case VMS_IOCTL_DLM_XNODE:
			r = vms_ioctl_dlm_xnode(proc, (unsigned long)uarg);      break;
		case VMS_IOCTL_CLUSTER_MEMBER_GET:
			r = vms_ioctl_cluster_member_get(proc, (unsigned long)uarg); break;
		case VMS_IOCTL_CLUSTER_SETCLUEVT:
			r = vms_ioctl_cluster_setcluevt(proc, (unsigned long)uarg); break;
		case VMS_IOCTL_CLUSTER_GETSYI:
			r = vms_ioctl_cluster_getsyi(proc, (unsigned long)uarg); break;
		case VMS_IOCTL_SYSGEN_LOAD:
			r = vms_ioctl_sysgen_load(proc, (unsigned long)uarg);   break;
		case VMS_IOCTL_CLUSTER_START:
			r = vms_ioctl_cluster_start(proc, (unsigned long)uarg); break;
		/* rd vms-abd: the clean DEPARTURE, CLUSTER_START's twin. */
		case VMS_IOCTL_CLUSTER_STOP:
			r = vms_ioctl_cluster_stop(proc, (unsigned long)uarg); break;
		default:
			return ENOTTY;   /* unreachable */
		}
		return vms_facility_errno(r);

	/*
	 * Executive L2 datalink (rd vms-9394) -- src/kernel-core/vms_l2.c, the SAME
	 * facility the Linux vms.ko dispatches, over this substrate's in-kernel
	 * ifnet binding (exec_l2_* in vms_socket_netbsd.c). OPEN is gated on the
	 * caller's VMS PHY_IO privilege inside the facility: a non-root NETACP
	 * gets its DECnet datalink from the executive, never from bpf(4). All four
	 * are _IOWR and <= 2072 bytes (vms_l2_send_args), under this port's
	 * one-page IOCPARM_MAX, so they ride the framework pre-copy path -- hand
	 * `data' straight to the facility, whose exec_copyin/out are in-kernel
	 * copies. RECV may sleep (bounded by its timeout_ms) holding no lock.
	 */
	case VMS_IOCTL_L2_OPEN:
	case VMS_IOCTL_L2_SEND:
	case VMS_IOCTL_L2_RECV:
	case VMS_IOCTL_L2_CLOSE:
	case VMS_IOCTL_LAN_SENSE:        /* rd vms-d3cd: IO$_SENSEMODE on ETH0: */
		uarg = data;
		proc = vms_proc_find(l->l_proc->p_pid);
		if (proc == NULL)
			return ESRCH;

		switch (cmd) {
		case VMS_IOCTL_L2_OPEN:
			r = vms_ioctl_l2_open(proc, (unsigned long)uarg);  break;
		case VMS_IOCTL_L2_SEND:
			r = vms_ioctl_l2_send(proc, (unsigned long)uarg);  break;
		case VMS_IOCTL_L2_RECV:
			r = vms_ioctl_l2_recv(proc, (unsigned long)uarg);  break;
		case VMS_IOCTL_L2_CLOSE:
			r = vms_ioctl_l2_close(proc, (unsigned long)uarg); break;
		case VMS_IOCTL_LAN_SENSE:
			r = vms_ioctl_lan_sense(proc, (unsigned long)uarg); break;
		default:
			return ENOTTY;   /* unreachable */
		}
		return vms_facility_errno(r);

	/*
	 * Logical-name facility (LNM$SYSTEM/GROUP/JOB, src/kernel-core/vms_lnm.c) --
	 * rd vms-72da. Same dispatch shape as the others: find-or-create the caller's
	 * proc (the facility derives its LNM$GROUP/JOB scope from the PCB's uic/job_id
	 * and gates DEFINE/DELETE on the PCB's cur_privs), hand the framework's kernel
	 * buffer `data' straight to the shared facility, map its Linux-style return to
	 * a NetBSD errno. All three are _IOWR; the largest (vms_lnm_def_args, 2352 B)
	 * is <= one page (NBPG == 4096 on NetBSD/vax), so all ride the framework
	 * pre-copy path -- no IOC_VOID big-io shape (unlike the mailbox WRITE/READ
	 * transfer ops). Translation is NOT here: it is a zero-syscall read of the
	 * read-only arena the char device's d_mmap (vms_mmap) publishes.
	 *
	 * These CREATE and RESOLVE SYS$STARTUP / SYS$LOGIN / SYS$UPDATE (and the whole
	 * LNM$SYSTEM table) during PROVISION's STARTUP phase -- the INV-6-decisive
	 * property: a name one process defines in LNM$SYSTEM is visible to every other
	 * process on the node, because the table lives in the executive and is shared,
	 * not faked per-process.
	 */
	case VMS_IOCTL_LNM_DEFINE:
	case VMS_IOCTL_LNM_DELETE:
	case VMS_IOCTL_LNM_GETSCOPE:
		uarg = data;
		proc = vms_proc_find(l->l_proc->p_pid);
		if (proc == NULL)
			return ESRCH;

		switch (cmd) {
		case VMS_IOCTL_LNM_DEFINE:
			r = vms_ioctl_lnm_define(proc, (unsigned long)uarg);   break;
		case VMS_IOCTL_LNM_DELETE:
			r = vms_ioctl_lnm_delete(proc, (unsigned long)uarg);   break;
		case VMS_IOCTL_LNM_GETSCOPE:
			r = vms_ioctl_lnm_getscope(proc, (unsigned long)uarg); break;
		default:
			return ENOTTY;   /* unreachable */
		}
		return vms_facility_errno(r);

	default:
		return ENOTTY;
	}
}

MODULE(MODULE_CLASS_DRIVER, vms, NULL);

static int
vms_modcmd(modcmd_t cmd, void *arg __unused)
{
	/* -1 (NODEVMAJOR) asks devsw_attach for a dynamically assigned major;
	 * bdev is NULL because this is a character-only pseudo-device. */
	devmajor_t bmajor = -1, cmajor = -1;
	int error;

	switch (cmd) {
	case MODULE_CMD_INIT:
		/*
		 * Bring the executive's locks up BEFORE the device can be opened, so
		 * no ioctl can race an uninitialised lock. vms_eflag_init() inits the
		 * facility's common-cluster list guard (the shared source's own
		 * global); the process table has its own guard and its buckets are
		 * emptied here. (vms_proctab.c's reap serializer, vms_reap_mutex, is a
		 * file-static exec_mutex that initializes itself on first use -- see
		 * exec_kbackend_netbsd.h -- so it needs no init here.)
		 */
		exec_lock_init(&vms_proc_hash_lock);
		exec_hash_init(vms_proc_hash);
		vms_eflag_init();
		vms_creprc_sync_init();	/* rd vms-416d */
		/* Bring up the mailbox table's list guard too (the table starts empty
		 * -- mailboxes are created on demand by $CREMBX). */
		vms_mbx_init();
		/* Bring up the lock manager (P4-A, rd vms-ff7): its two runtime-init'd
		 * guards (resource hash + lock-ID tree) and the empty resource-database
		 * bucket array, before any $ENQ can run. */
		vms_lock_init();
		/* The executive L2 datalink's locks (rd vms-9394), before the
		 * cdevsw attach so no VMS_IOCTL_L2_* can reach them uninitialised. */
		vms_l2_netbsd_init();
		/* Bring up the logical-name arena (rd vms-72da) BEFORE /dev/vms exists,
		 * so no open/mmap can race a NULL arena. vms_lnm_init allocates the ONE
		 * read-only-publishable arena (uvm_km_alloc(UVM_KMF_WIRED)); a failure
		 * here is out of memory, so unwind the facilities brought up above and
		 * refuse to attach rather than expose a device whose LNM path can only
		 * fail. */
		error = vms_lnm_init();
		if (error != 0) {
			printf("vms: vms_lnm_init failed: %d\n", error);
			vms_eflag_cleanup();
			vms_creprc_sync_cleanup();
			vms_lock_cleanup();
			vms_proctab_teardown();
			vms_mbx_cleanup();
			exec_lock_destroy(&vms_proc_hash_lock);
			return ENOMEM;
		}
		/* Prove the arena seam on THIS substrate before /dev/vms is openable
		 * (rd vms-72da): one console line reporting the arena kva -> pa ->
		 * magic roundtrip, so a broken mmap publish is visible here, not only as
		 * a downstream SYS$SYSTEM resolution failure. */
		vms_lnm_arena_selftest();

		/*
		 * Bring up the EXECUTIVE DEVICE TABLE (rd vms-618) BEFORE /dev/vms
		 * exists, so no $ALLOC can race an uninitialised list guard. Two
		 * steps, in the order a real VMS system initializes:
		 *   1. vms_devtab_init() creates the console terminal OPA0: -- no
		 *      process registers it; a process that never asked for it still
		 *      sees it, exactly as the terminal driver creates the console
		 *      unit during system initialization.
		 *   2. vms_blockdev_netbsd_register_units() enters this node's DISK
		 *      units from the device-native unit map (DUA0: -> ra1c,
		 *      DUA100: -> ra2c), and ONLY for a device that really resolves
		 *      -- an absent disk gets no row, so $ALLOC of it is an honest
		 *      SS$_NOSUCHDEV rather than an invented unit (INV-6).
		 * A failure here is out of memory: unwind exactly as the lnm arm above.
		 */
		error = vms_devtab_init();
		if (error != 0) {
			printf("vms: vms_devtab_init failed: %d\n", error);
			vms_lnm_cleanup();
			vms_eflag_cleanup();
			vms_creprc_sync_cleanup();
			vms_lock_cleanup();
			vms_proctab_teardown();
			vms_mbx_cleanup();
			exec_lock_destroy(&vms_proc_hash_lock);
			return ENOMEM;
		}
		vms_blockdev_netbsd_register_units();

		error = devsw_attach("vms", NULL, &bmajor, &vms_cdevsw, &cmajor);
		if (error != 0) {
			printf("vms: devsw_attach failed: %d\n", error);
			vms_devtab_cleanup();
			vms_lnm_cleanup();
			vms_eflag_cleanup();
			vms_creprc_sync_cleanup();
			vms_lock_cleanup();
			vms_proctab_teardown();
			vms_mbx_cleanup();
			exec_lock_destroy(&vms_proc_hash_lock);
			return error;
		}
		/* The harness reads this line back from dmesg to mknod /dev/vms with
		 * the dynamically assigned major. */
		printf("vms: registered, char major %d\n", cmajor);
		/* Bring up the Files-11 ODS-2 ACP global state (vms-d5d) AFTER the device
		 * is attached: no ioctl can arrive until userspace opens /dev/vms, which
		 * is after INIT returns, and vms_acp_init cannot fail (vmsfs_acp.c), so it
		 * needs no unwind. Mirrors the Linux vms.ko init. */
		vms_acp_init();
		/* The system time cell (rd vms-642, kernel-core/vms_systime.c): same
		 * reasoning as the ACP above -- no ioctl before INIT returns, cannot
		 * fail, so no unwind. */
		vms_systime_init();
		/* FC-P0.4: prove the cluster seam (SS14..SS18) at module load,
		 * the same "self-test on the console" posture
		 * vms_lnm_arena_selftest() takes for the arena seam above -- no
		 * ioctl exists to drive exec_lan_, exec_kthread_ or
		 * exec_timer_ yet (that is FC-P0.9), so this is how the R3 substrate-
		 * contract test proves the real bindings on a booted node. */
		vms_cluster_seam_selftest();
		/* A process ending deletes its PCB at once (rd vms-003b), not only
		 * when a later table operation happens to reap it. */
		vms_exithook_cookie = exithook_establish(vms_proc_exithook, NULL);
		/* An image's installed privileges are granted and run down at
		 * each exec (rd vms-bdc1). */
		vms_exechook_cookie = exechook_establish(vms_proc_exechook, NULL);
		/* rd vms-f8c: the terminal PORT driver -- the executive's line
		 * discipline "vms_tt". A failure leaves every terminal row portless:
		 * a terminal $QIO answers SS$_DEVOFFLINE and binding the console
		 * fails, both honestly. */
		error = vms_tt_netbsd_init();
		if (error == 0)
			printf("vms: terminal class driver ready (line discipline vms_tt)\n");
		else
			printf("vms: terminal line discipline not attached: %d\n", error);
		return 0;

	case MODULE_CMD_FINI:
		/*
		 * Called as a bare statement so this compiles whether the running
		 * NetBSD declares devsw_detach as returning void or int. In the
		 * harness every process has closed the device before unload, so it is
		 * not busy and no facility wait is in flight.
		 */
		if (vms_exechook_cookie != NULL) {
			exechook_disestablish(vms_exechook_cookie);
			vms_exechook_cookie = NULL;
		}
		if (vms_exithook_cookie != NULL) {
			exithook_disestablish(vms_exithook_cookie);
			vms_exithook_cookie = NULL;
		}
		devsw_detach(NULL, &vms_cdevsw);
		vms_tt_netbsd_fini();            /* rd vms-f8c */
		/* Free the shared common-EF clusters and every lock entry + resource
		 * (vms_lock_cleanup, walking the resource database) FIRST, then tear down
		 * the procs (this gives back each proc's mailbox channels, drains its
		 * ASTs and destroys its lock_list_lock while the mailbox list guard is
		 * still alive -- the lock ENTRIES it pointed at are already gone), then
		 * free any remaining permanent mailboxes and destroy the mailbox list
		 * guard, then the proc-table guard. Ordering mirrors the eflag asymmetry:
		 * the facility frees its shared objects, then proctab_teardown frees the
		 * PCBs without re-releasing them. */
		vms_eflag_cleanup();
		vms_creprc_sync_cleanup();
		vms_lock_cleanup();
		vms_proctab_teardown();
		vms_mbx_cleanup();
		/* Tear down the Files-11 ODS-2 ACP (vms-d5d): free its global volume/
		 * channel state (each proc already gave back its file channels via
		 * vms_proc_free_claimed above), then close the cached backing device
		 * vnode the ACP $MOUNT opened. Mirrors the Linux vms.ko FINI. */
		vms_acp_cleanup();
		vms_systime_cleanup();           /* rd vms-642 */
		/* Free the device table's rows AFTER the procs are gone (rd vms-618):
		 * vms_proctab_teardown above ran each proc's vms_proc_release_channels,
		 * which unlinks its channels FROM these rows, so nothing points at a
		 * device row by the time it is freed. */
		vms_devtab_cleanup();
		vms_blockdev_netbsd_release_all();
		/* Every L2 handle went with its proc above; now restore any NIC
		 * input routine the L2 binding interposed (rd vms-9394). */
		vms_l2_netbsd_fini();
		/* Free the logical-name arena LAST (rd vms-72da): no process can reach it
		 * anymore (the device is detached) and no facility above references it. */
		vms_lnm_cleanup();
		exec_lock_destroy(&vms_proc_hash_lock);
		printf("vms: unregistered\n");
		return 0;

	default:
		return ENOTTY;
	}
}
