/* SPDX-License-Identifier: GPL-2.0 */
/*
 * test_dlm_deq_reachable.c - rd vms-49f8's R1: A CROSS-NODE $DEQ REALLY BUILDS
 * AN op-0x03 FRAME.
 *
 * ==========================================================================
 * THE BUG THIS FILE EXISTS TO MAKE UNREPEATABLE
 * ==========================================================================
 * rd vms-d7a3 (#1165) gave the requester arm a real op-0x03 $DEQ emit, and
 * tests/cluster/host/test_dlm_requester.c proved the emit itself: hand the FSM
 * a release post and a grounded frame comes out. What no test could see was
 * that NOTHING IN PRODUCTION EVER HANDED IT ONE. Measured on the live 2-node
 * rig (PR #1174): `releases_sent=0`, `releases_no_wire_op=0`,
 * `posts_lock_gone=2` -- not a gate refusing, a caller that never arrived.
 *
 * The root cause is a lifetime, not a gate. The glue used to queue a post to
 * the fork thread carrying ONLY the lock id and rebuild it there through
 * `refill_post` -- correct for an ENQ, a CONVERT and every retransmit, and
 * impossible for a release, because the $DEQ *is* the destruction of the proxy
 * LKB. By the time the fork thread ran there was no lock left to read.
 * dlm_release_batch_post (image rundown) died identically.
 *
 * ==========================================================================
 * WHAT IS REAL IN THIS FILE, AND WHY THAT IS THE WHOLE POINT
 * ==========================================================================
 * Four shipping objects, in one host process, on the path a real $DEQ takes:
 *
 *   the ENGINE        src/kernel-core/vms_lock.c, the REAL lock manager on
 *                     FC-P4.9's host backend. A real proxy LKB is created by a
 *                     real $ENQ, granted by a real inbound grant, and destroyed
 *                     by a real $DEQ. The post the arm receives is the one
 *                     dlm_proxy_fill_post() read out of that LKB.
 *   the RELEASE QUEUE src/kernel-core/vms_dlm_scs_fsm.c's `struct dlm_relq` --
 *                     the object under test, staged from the engine's post
 *                     before the LKB dies and claimed after it is gone.
 *   the REQUESTER FSM src/kernel-core/vms_dlm_scs_fsm.c, driven exactly as the
 *                     glue drives it.
 *   the CODEC         src/kernel-core/vms_cluster_codec_dlm.c -- every byte
 *                     asserted here is built AND parsed by the shipping codec,
 *                     never by byte arithmetic.
 *
 * What is NOT real is the substrate: the fork thread is a list this file
 * drains, and the executive lock around the queue is not needed in one thread.
 * The GLUE that binds those two (src/kernel-core/vms_dlm_scs.c) is not
 * host-linkable -- it names exec_kbackend.h and the FC-P0.5 fork API -- so its
 * wiring and ITS ORDER are pinned by source-scan in test_dlm_scs_arm.c, the
 * two-proof shape test_cnxman_glue.c established. This file proves the half a
 * scan cannot: that a real release, of a real lock, produces a real frame whose
 * every field traces to the lock database.
 *
 * ==========================================================================
 * THE ASSERTION WITH TEETH
 * ==========================================================================
 * `check_deq_traces_to_lkb` compares the emitted frame against a reading of the
 * LKB taken through the engine's OWN refill door immediately before the $DEQ.
 * So the claim is not "the fields look plausible": the frame is the image of an
 * executive read. And the root cause is pinned as its own assertion -- after
 * the $DEQ that same door answers SS$_IVLOCKID, which is exactly why a frame
 * built from a refill could never have existed.
 */
#include "cluster_test.h"

#include "vms_internal.h"     /* -> lock_shim/vms_internal.h (the real engine) */
#include "exec_kbackend.h"    /* -> lock_shim/exec_kbackend_linux.h            */
#include "vms_dlm_adopt.h"
#include "vms_dlm_master.h"
#include "vms_dlm_pending.h"  /* the retained request a deferred grant echoes  */
#include "vms_dlm_proxy.h"    /* the requester seam the engine posts through   */
#include "vms_dlm_scs_fsm.h"  /* the requester FSM + the release queue         */
#include "vms_frame_compose.h"

#include <stdio.h>
#include <string.h>

/* The executive globals vms_lock.c reads, and the AST hook it calls. */
uint32_t vms_local_csid = 1;

void vms_ast_notify_arrival(struct vms_proc *proc)
{
	(void)proc;
}

#define CSID_LOCAL     1u   /* this node                                   */
#define CSID_DIRECTORY 2u   /* the member the weight vector names          */
#define CSID_MASTER    3u   /* the node that masters the tree              */
#define CSID_PEER      4u   /* another member, holding locks of its own    */

/* ==========================================================================
 * 1. The arm, wired the way src/kernel-core/vms_dlm_scs.c wires it
 *
 * One difference and it is the substrate only: `fork_post` appends to an array
 * instead of cf_post()ing to the fork thread, and `fork_drain` is what the fork
 * thread's work handler does. Everything between the engine and the wire is the
 * shipping object.
 * ========================================================================== */

#define ARM_WORK_MAX 40u
#define ARM_SENT_MAX 40u

struct arm_work {
	uint16_t kind;    /* VMS_DLM_POST_ENQ / _CONVERT / _DEQ              */
	uint32_t arg0;    /* a lock id, or a release queue SLOT              */
	uint32_t arg1;    /* a destination, or a release queue GENERATION    */
};

struct arm_frame {
	uint32_t dst;
	uint8_t  body[DLM_REQ_BODY_LEN];
	uint32_t len;
};

struct arm {
	struct dlm_relq     relq;
	struct dlm_req_fsm  fsm;
	struct dlm_req_ops  ops;

	struct arm_work     work[ARM_WORK_MAX];
	uint32_t            n_work;

	struct arm_frame    sent[ARM_SENT_MAX];
	uint32_t            n_sent;

	/* rd vms-e09: the glue's staged directory removals (dlm_arm_post_dir_remove) */
	struct vms_dlm_proxy_post dirrm[8];
	uint32_t            dirrm_seq[8];
	uint32_t            dirrm_next;

	/* the glue's own counters, mirrored so this file can assert them */
	uint32_t releases_staged;
	uint32_t releases_no_slot;
	uint32_t releases_stale;
	uint32_t posts_lock_gone;
	uint32_t posts_refused;
	uint32_t posts_unqueued;

	int      send_fails;    /* RULE C: the CM refused the destination     */
	uint32_t now_ms;
	uint32_t dir_csid;
	uint32_t dir_gen;
};

static struct arm a;

/* ---- the FSM's doors: every engine door is the REAL engine entry point --- */

static int arm_send(void *ctx, vms_csid_t dst, const uint8_t *body, uint32_t len)
{
	struct arm_frame *f;

	(void)ctx;
	if (a.send_fails || a.n_sent >= ARM_SENT_MAX)
		return -1;
	f = &a.sent[a.n_sent++];
	memset(f, 0, sizeof(*f));
	f->dst = (uint32_t)dst;
	f->len = len > DLM_REQ_BODY_LEN ? DLM_REQ_BODY_LEN : len;
	memcpy(f->body, body, f->len);
	return 0;
}

static int arm_refill(void *ctx, uint32_t req_lkid, uint32_t op,
		      vms_csid_t dst_csid, struct vms_dlm_proxy_post *out)
{
	(void)ctx;
	return vms_lock_dlm_proxy_refill_post(req_lkid, op, (uint32_t)dst_csid,
					      out) == SS__NORMAL ? 0 : -1;
}

static int arm_dir_resolve(void *ctx, uint32_t hash16, vms_csid_t *out_csid)
{
	(void)ctx;
	(void)hash16;
	*out_csid = (vms_csid_t)a.dir_csid;
	return 0;
}

static uint32_t arm_dir_generation(void *ctx)
{
	(void)ctx;
	return a.dir_gen;
}

static int arm_record_master(void *ctx, const char *resnam, uint32_t resnam_len, uint32_t req_lkid,
			     vms_csid_t master_csid)
{
	(void)ctx;
	return vms_lock_dlm_record_master(resnam, resnam_len, req_lkid,
					  (uint32_t)master_csid) == SS__NORMAL ?
	       0 : -1;
}

static int arm_assume(void *ctx, const char *resnam, uint32_t resnam_len, uint32_t req_lkid)
{
	(void)ctx;
	return vms_lock_dlm_assume_mastery(resnam, resnam_len, req_lkid) == SS__NORMAL ?
	       0 : -1;
}

static int arm_grant_recv(void *ctx, const struct vms_dlm_proxy_grant *g)
{
	(void)ctx;
	return vms_lock_dlm_proxy_grant_recv(g) == SS__NORMAL ? 0 : -1;
}

static int arm_blkast(void *ctx, uint32_t req_lkid)
{
	(void)ctx;
	return vms_lock_dlm_proxy_blkast_recv(req_lkid) == SS__NORMAL ? 0 : -1;
}

static int arm_learn(void *ctx, const char *resnam, uint32_t resnam_len, uint16_t group,
		     uint8_t mode, uint32_t hash)
{
	(void)ctx;
	return vms_lock_dlm_learn_dir_hash(resnam, resnam_len, group, mode, hash) ==
	       SS__NORMAL ? 0 : -1;
}

static void arm_fail(void *ctx, uint32_t req_lkid, enum dlm_req_fail_reason why)
{
	(void)ctx;
	(void)why;
	(void)vms_lock_dlm_proxy_fail(req_lkid, SS__UNSUPPORTED);
}

static uint32_t arm_now(void *ctx)
{
	(void)ctx;
	return a.now_ms;
}

static void arm_log(void *ctx, const char *msg)
{
	(void)ctx;
	(void)msg;
}

/* ---- the ENGINE's door into the arm: vms_dlm_proxy.h's `post` ----------- */

/* cf_post's stand-in. Nonzero means the fork queue would not take it. */
static int arm_fork_post(uint16_t kind, uint32_t arg0, uint32_t arg1)
{
	if (a.n_work >= ARM_WORK_MAX) {
		a.posts_unqueued++;
		return -1;
	}
	a.work[a.n_work].kind = kind;
	a.work[a.n_work].arg0 = arg0;
	a.work[a.n_work].arg1 = arg1;
	a.n_work++;
	return 0;
}

/*
 * A RELEASE IS STAGED, NOT REBUILT -- dlm_arm_post_release(), with cf_post
 * replaced. `p` is the post the engine filled from the LIVE LKB, a few
 * instructions before vms_deq_core tears that LKB down.
 */
static uint32_t arm_post_release(const struct vms_dlm_proxy_post *p)
{
	uint32_t slot = 0u, seq = 0u;
	enum dlm_req_status st;

	st = dlm_relq_stage(&a.relq, p, &slot, &seq);
	if (st == DLM_REQ_E_NOSLOT) {
		a.releases_no_slot++;
		return SS__INSFMEM;
	}
	if (st != DLM_REQ_OK)
		return SS__BADPARAM;
	a.releases_staged++;

	if (arm_fork_post((uint16_t)VMS_DLM_POST_DEQ, slot, seq) != 0) {
		dlm_relq_abandon(&a.relq, slot, seq);
		return SS__INSFMEM;
	}
	return SS__NORMAL;
}

/* rd vms-e09: dlm_arm_post_dir_remove(), with cf_post replaced. The post is
 * the engine's read of a resource block it is freeing, so it is kept. */
static uint32_t arm_post_dir_remove(const struct vms_dlm_proxy_post *p)
{
	uint32_t i;

	for (i = 0u; i < 8u; i++)
		if (a.dirrm_seq[i] == 0u)
			break;
	if (i == 8u)
		return SS__INSFMEM;
	a.dirrm[i] = *p;
	a.dirrm_seq[i] = ++a.dirrm_next;
	return arm_fork_post((uint16_t)VMS_DLM_POST_DIR_REMOVE, i,
			     a.dirrm_seq[i]) == 0 ? (uint32_t)SS__NORMAL
						  : (uint32_t)SS__INSFMEM;
}

static uint32_t arm_post(void *ctx, const struct vms_dlm_proxy_post *p)
{
	(void)ctx;
	if (p != NULL && p->op == VMS_DLM_POST_DIR_REMOVE)
		return arm_post_dir_remove(p);
	if (p == NULL || p->req_lkid == VMS_DLM_LKID_UNSET)
		return SS__BADPARAM;
	if (p->op == VMS_DLM_POST_DEQ)
		return arm_post_release(p);
	return arm_fork_post((uint16_t)p->op, p->req_lkid, p->dst_csid) == 0 ?
	       (uint32_t)SS__NORMAL : (uint32_t)SS__INSFMEM;
}

/* ---- the fork thread's work handler ------------------------------------ */

static void arm_run_release(uint32_t slot, uint32_t seq)
{
	struct vms_dlm_proxy_post p;

	if (dlm_relq_claim(&a.relq, slot, seq, &p) != DLM_REQ_OK) {
		a.releases_stale++;
		return;
	}
	if (dlm_req_fsm_post(&a.fsm, &p) != DLM_REQ_OK)
		a.posts_refused++;
}

static void arm_run_post(uint16_t kind, uint32_t req_lkid, uint32_t dst_csid)
{
	struct vms_dlm_proxy_post p;

	if (arm_refill(NULL, req_lkid, kind, (vms_csid_t)dst_csid, &p) != 0) {
		a.posts_lock_gone++;
		return;
	}
	if (dlm_req_fsm_post(&a.fsm, &p) != DLM_REQ_OK)
		a.posts_refused++;
}

static void fork_drain(void)
{
	uint32_t i, n = a.n_work;

	for (i = 0; i < n; i++) {
		if (a.work[i].kind == (uint16_t)VMS_DLM_POST_DEQ)
			arm_run_release(a.work[i].arg0, a.work[i].arg1);
		else if (a.work[i].kind == (uint16_t)VMS_DLM_POST_DIR_REMOVE) {
			uint32_t sl = a.work[i].arg0;

			if (sl < 8u && a.dirrm_seq[sl] == a.work[i].arg1) {
				a.dirrm_seq[sl] = 0u;
				if (dlm_req_fsm_dir_remove(&a.fsm,
							   &a.dirrm[sl]) !=
				    DLM_REQ_OK)
					a.posts_refused++;
			}
		} else
			arm_run_post(a.work[i].kind, a.work[i].arg0,
				     a.work[i].arg1);
	}
	a.n_work = 0;
}

/* ==========================================================================
 * 2. Bring the whole path up: the real engine, the real ops, an empty arm
 * ========================================================================== */

static struct vms_dlm_requester_ops eng_ops;

static void arm_reset(void)
{
	memset(&a, 0, sizeof(a));
	a.now_ms = 1000u;
	a.dir_csid = CSID_DIRECTORY;
	a.dir_gen = 1u;

	dlm_relq_init(&a.relq);

	memset(&a.ops, 0, sizeof(a.ops));
	a.ops.send            = arm_send;
	a.ops.refill_post     = arm_refill;
	a.ops.dir_resolve     = arm_dir_resolve;
	a.ops.dir_generation  = arm_dir_generation;
	a.ops.record_master   = arm_record_master;
	a.ops.assume_mastery  = arm_assume;
	a.ops.grant_recv      = arm_grant_recv;
	a.ops.blkast_deliver  = arm_blkast;
	a.ops.learn_dir_hash  = arm_learn;
	a.ops.fail            = arm_fail;
	a.ops.now_ms          = arm_now;
	a.ops.log             = arm_log;
	a.ops.ctx             = &a;
	dlm_req_fsm_init(&a.fsm, &a.ops);
}

static uint32_t eng_dir_resolve(void *ctx, uint32_t hash16, uint32_t *out_csid)
{
	(void)ctx;
	(void)hash16;
	*out_csid = a.dir_csid;
	return SS__NORMAL;
}

static uint32_t eng_dir_generation(void *ctx)
{
	(void)ctx;
	return a.dir_gen;
}

static void engine_up(void)
{
	vms_local_csid = CSID_LOCAL;
	arm_reset();
	if (vms_lock_init() != 0) {
		ct_check(0, "vms_lock_init");
		return;
	}
	memset(&eng_ops, 0, sizeof(eng_ops));
	eng_ops.post           = arm_post;
	eng_ops.dir_resolve    = eng_dir_resolve;
	eng_ops.dir_generation = eng_dir_generation;
	eng_ops.ctx            = &a;
	vms_lock_dlm_set_requester_ops(&eng_ops);
}

static void engine_down(void)
{
	vms_lock_dlm_set_requester_ops(NULL);
	vms_lock_cleanup();
}

static void proc_init(struct vms_proc *p)
{
	int i;

	memset(p, 0, sizeof(*p));
	exec_lock_init(&p->mode_lock);
	exec_lock_init(&p->lock_list_lock);
	exec_list_head_init(&p->locks);
	/* Every PCB the executive makes carries the local half of its
	 * cluster-visible EPID, and the lock manager COMPOSES the census-
	 * pinned cell at body[20:24] of a cross-node request that has no
	 * master handle yet from that half and this node's live CSID slot
	 * (rd vms-97c9; the vms-c55 read this replaced put vms_pid there).
	 * A PCB with none is one the executive never made, so the harness
	 * gives each one its own -- inside the census range, or the composed
	 * cell would be the codec's zero refusal and these frames would never
	 * reach the wire this suite's checks observe. */
	{
		static uint32_t next_vms_pid = 0x10000001u;
		static uint32_t next_epid_half = 0x0202u;

		p->vms_pid = next_vms_pid++;
		p->epid_local = next_epid_half++;
	}
	for (i = 0; i < 4; i++) {
		exec_lock_init(&p->ast[i].lock);
		exec_list_head_init(&p->ast[i].pending);
	}
}

/*
 * Play the wire: give the executive the cluster's hash for `resnam`. Produced
 * HERE (this file stands in for the sending system), never by the executive --
 * the FC-P4.3 rule the whole directory path rests on.
 */
static void wire_learn(const char *resnam)
{
	uint16_t h = 0x4000u;
	const char *c;

	for (c = resnam; *c != '\0'; c++)
		h = (uint16_t)((h << 1) ^ (uint8_t)*c);
	/* ...under the identity this test's processes enqueue at (uic 0, access
	 * mode 0): a learned value belongs to an identity (rd vms-b5b0). */
	(void)vms_lock_dlm_learn_dir_hash(resnam, 0u, 0u, 0u, h);
}

static uint32_t do_enq(struct vms_proc *proc, const char *resnam,
		       uint32_t lkmode, uint32_t *lkid_out)
{
	struct vms_enq_args e;

	memset(&e, 0, sizeof(e));
	e.lkmode = lkmode;
	strscpy(e.resnam, resnam, sizeof(e.resnam));
	wire_learn(resnam);
	vms_ioctl_enq(proc, (unsigned long)(void *)&e);
	if (lkid_out)
		*lkid_out = e.lkid;
	return e.status;
}

static uint32_t do_deq(struct vms_proc *proc, uint32_t lkid)
{
	struct vms_deq_args d;

	memset(&d, 0, sizeof(d));
	d.lkid = lkid;
	vms_ioctl_deq(proc, (unsigned long)(void *)&d);
	return d.status;
}

/* The master's own grant, delivered through the engine's real inbound path --
 * which is what puts the master's handle and the granted mode ON THE LKB. */
static uint32_t deliver_grant(struct vms_proc *proc, uint32_t req_lkid,
			      uint32_t mode, uint32_t master_lkid,
			      const char *resnam)
{
	struct vms_dlm_xnode_args x;

	memset(&x, 0, sizeof(x));
	x.op = VMS_DLM_OP_GRANT;
	x.lkmode = mode;
	x.req_lkid = req_lkid;
	x.master_lkid = master_lkid;
	x.req_csid = CSID_LOCAL;
	x.master_csid = CSID_MASTER;
	strscpy(x.resnam, resnam, sizeof(x.resnam));
	return vms_lock_dlm_xnode_dispatch(proc, &x);
}

/* One granted cross-node lock, held at `mode` with the master's handle on it.
 * Returns the proxy's lock id. */
static uint32_t granted_proxy(struct vms_proc *proc, const char *resnam,
			      uint32_t mode, uint32_t master_lkid)
{
	uint32_t lkid = 0;

	(void)do_enq(proc, resnam, mode, &lkid);
	fork_drain();                       /* the ENQ leaves as a real frame */
	(void)deliver_grant(proc, lkid, mode, master_lkid, resnam);
	return lkid;
}

/* ==========================================================================
 * The engine's OWN readbacks, used by sections 9 and 10 so every claim about
 * the lock database is a read through a shipping door.
 * ========================================================================== */

/* $GETLKI on a handle. Returns 0 when the handle names no lock. */
static int getlki(struct vms_proc *proc, uint32_t lkid,
		  struct vms_getlki_args *out)
{
	memset(out, 0, sizeof(*out));
	out->lkid = lkid;
	vms_ioctl_getlki(proc, (unsigned long)(void *)out);
	return out->status == SS__NORMAL;
}

/* The granted-lock readback: how many locks are granted on a resource, and the
 * first one that is held FOR A REMOTE SYSTEM (req_csid != 0). */
static struct vms_dlm_granted_args granted_of(struct vms_proc *proc,
					      const char *resnam)
{
	struct vms_dlm_granted_args g;

	memset(&g, 0, sizeof(g));
	strscpy(g.resnam, resnam, sizeof(g.resnam));
	vms_ioctl_dlm_get_granted(proc, (unsigned long)(void *)&g);
	return g;
}

/* One inbound request through the SHIPPING master seam -- the door the wire arm
 * uses for an op-0x01 / op-0x07 / op-0x03 from a peer. */
static struct vms_dlm_master_result serve(uint32_t op, uint32_t csid,
					  uint32_t holder_lkid, uint8_t mode,
					  const char *name)
{
	struct vms_dlm_master_request r;
	struct vms_dlm_master_result out;

	memset(&r, 0, sizeof(r));
	memset(&out, 0, sizeof(out));
	r.op = op;
	r.req_csid = csid;
	r.req_lkid = holder_lkid;
	r.lkmode = mode;
	strscpy(r.resnam, name, sizeof(r.resnam));
	r.res_ident_valid = 1u;
	(void)vms_lock_dlm_master_serve(&r, &out);
	return out;
}

/* An inbound CONVERT, through the same master seam -- it needs the handle THIS
 * node minted for the converting system's lock, which an ENQ answer carried. */
static struct vms_dlm_master_result serve_convert(uint32_t csid,
						  uint32_t holder_lkid,
						  uint32_t master_lkid,
						  uint8_t mode,
						  const char *name)
{
	struct vms_dlm_master_request r;
	struct vms_dlm_master_result out;

	memset(&r, 0, sizeof(r));
	memset(&out, 0, sizeof(out));
	r.op = VMS_DLM_MREQ_CONVERT;
	r.req_csid = csid;
	r.req_lkid = holder_lkid;
	r.master_lkid = master_lkid;
	r.lkmode = mode;
	strscpy(r.resnam, name, sizeof(r.resnam));
	r.res_ident_valid = 1u;
	(void)vms_lock_dlm_master_serve(&r, &out);
	return out;
}

/* ==========================================================================
 * 3. Frame inspection -- through the SHIPPING codec, never byte arithmetic
 * ========================================================================== */

static uint32_t splice(const struct arm_frame *s, uint8_t *frame)
{
	struct vms_cm_link link;
	uint32_t written = 0;

	memset(&link, 0, sizeof(link));
	memset(frame, 0, VMS_CM_FRAME_LEN);
	(void)vms_frame_compose_link(&link, frame, VMS_CM_FRAME_LEN, &written);
	memcpy(frame + VMS_OFF_SYSAP_BODY, s->body, s->len);
	return VMS_CM_FRAME_LEN;
}

static int parse_deq(const struct arm_frame *s, struct vms_dlm_deq *out)
{
	uint8_t frame[VMS_CM_FRAME_LEN];
	struct vms_frame_info fi;
	uint32_t len = splice(s, frame);

	if (vms_frame_classify(frame, len, &fi) != VMS_CODEC_OK)
		return -1;
	if (vms_dlm_deq_parse(frame, len, &fi, out) != VMS_CODEC_OK)
		return -1;
	return 0;
}

static uint8_t sent_opcode(const struct arm_frame *s)
{
	uint8_t frame[VMS_CM_FRAME_LEN];
	vms_wire_view_t v;
	uint32_t len = splice(s, frame);

	vms_wire_view_init(&v, frame, len);
	return vms_wire_get_u8(&v, VMS_OFF_DLM_OP);
}

/*
 * *** THE ASSERTION WITH TEETH. *** The emitted release is compared to a
 * reading of the LKB taken through the ENGINE'S OWN refill door immediately
 * before the $DEQ. Three fields, three executive reads: a frame that carried a
 * templated mode, a remembered handle or anything but this node's own lock id
 * reddens here.
 */
static void check_deq_traces_to_lkb(const struct arm_frame *s,
				    const struct vms_dlm_proxy_post *lkb,
				    const char *label)
{
	struct vms_dlm_deq d;
	char what[200];

	/* Stated WITHOUT the scenario prefix the checks below carry, so the text
	 * is a literal in this file: the negative-control manifest names the
	 * assertions a mutation must redden and its self-test requires each to
	 * exist in the suite's source (host_defects.sh
	 * dlm-request-pid-not-read-from-pcb). Two scenarios reddening the same
	 * line is a set of one, which is what run_host_negctl.sh compares. */
	if (parse_deq(s, &d) != 0) {
		ct_check(0, "the frame parses as a grounded op-0x03");
		return;
	}
	ct_check(1, "the frame parses as a grounded op-0x03");

	snprintf(what, sizeof(what),
		 "%s: body[20:24] is the proxy LKB's OWN handle (0x%08x), as the "
		 "executive minted it", label, (unsigned)lkb->req_lkid);
	ct_check_eq_u32(d.req_lkid, lkb->req_lkid, what);

	snprintf(what, sizeof(what),
		 "%s: body[24:28] is the MASTER's handle (0x%08x), as the "
		 "master's own grant recorded it on the LKB", label,
		 (unsigned)lkb->master_lkid);
	ct_check_eq_u32(d.master_lkid, lkb->master_lkid, what);

	/* body[30] IS NOT THE MODE. rd vms-194's driven arm put nine real
	 * releases on a real two-node V7.3 wire -- every held mode NL..EX, a
	 * co-holder, and the roles swapped -- and all nine carry 0. This
	 * assertion read `== lkb->lkmode` and so pinned the defect: a release
	 * of an EX lock went out carrying a 5 no real release carries. */
	snprintf(what, sizeof(what),
		 "%s: body[30] is the MEASURED cell 0, not the %u the LKB "
		 "really held", label, (unsigned)lkb->lkmode);
	ct_check_eq_u32(d.rel_cell, 0u, what);
}

/* Read the LKB the way the arm's refill door does. Returns 0 when the lock is
 * gone -- which, after a $DEQ, is the whole root cause in one call. */
static int read_lkb(uint32_t lkid, uint32_t dst, struct vms_dlm_proxy_post *out)
{
	memset(out, 0, sizeof(*out));
	return vms_lock_dlm_proxy_refill_post(lkid, VMS_DLM_POST_DEQ, dst, out)
	       == SS__NORMAL;
}

/* ==========================================================================
 * 4. THE REACHABILITY PROOF
 * ========================================================================== */
static void test_deq_reaches_the_wire(void)
{
	const uint32_t MASTER_LKID = 0x00C0FFEEu;
	struct vms_dlm_proxy_post before;
	struct vms_proc proc;
	uint32_t lkid, st;

	printf("-- a cross-node $DEQ on a real proxy LKB BUILDS a real op-0x03 "
	       "(rd vms-49f8)\n");
	engine_up();
	proc_init(&proc);

	lkid = granted_proxy(&proc, "DEQREACH1", LCK_K_PRMODE, MASTER_LKID);
	ct_check(lkid != 0, "a real proxy LKB exists, granted by a real master");

	/* What the lock database holds, one instant before the release. */
	ct_check(read_lkb(lkid, CSID_MASTER, &before),
		 "the engine reads the LKB: this is the release's ONLY source");
	ct_check_eq_u32(before.master_lkid, MASTER_LKID,
			"  it carries the master's handle from the GRANT");
	ct_check_eq_u32(before.lkmode, LCK_K_PRMODE,
			"  and the mode the lock is really held at (PR)");

	/* ---- the release ---- */
	st = do_deq(&proc, lkid);
	ct_check_eq_u32(st, SS__NORMAL, "$DEQ on the proxy is accepted");

	/*
	 * *** THE ROOT CAUSE, PINNED AS AN ASSERTION. *** The old fork-thread
	 * path rebuilt the post from the lock database at transmit time. This is
	 * what that rebuild would find now, and it is why the op-0x03 emit had
	 * no reachable caller: the release destroyed its own source.
	 */
	{
		struct vms_dlm_proxy_post gone;

		ct_check(!read_lkb(lkid, CSID_MASTER, &gone),
			 "*** the proxy LKB is GONE: a refill at transmit time "
			 "answers SS$_IVLOCKID -- the root cause of vms-49f8 ***");
	}

	ct_check_eq_u32(dlm_relq_pending(&a.relq), 1u,
			"*** the release was SNAPSHOTTED before the teardown: "
			"one staged, waiting for the fork thread ***");
	ct_check_eq_u32(a.releases_staged, 1u, "  counted as staged");

	/* ---- the fork thread ---- */
	fork_drain();

	ct_check_eq_u32(a.n_sent, 2u,
			"two frames total: the ENQ, and now the RELEASE");
	ct_check_eq_u32(sent_opcode(&a.sent[1]), VMS_DLM_WIREOP_DEQ,
			"*** the second frame is a grounded op-0x03 $DEQ ***");
	ct_check_eq_u32(a.sent[1].dst, CSID_MASTER,
			"  addressed to the MASTER, never a directory node");
	check_deq_traces_to_lkb(&a.sent[1], &before, "the release");

	ct_check_eq_u32(a.fsm.releases_sent, 1u,
			"*** releases_sent rose: the emit has a REACHABLE "
			"caller (it read 0 on the live rig) ***");
	ct_check_eq_u32(a.fsm.releases_no_wire_op, 0u,
			"  and nothing was counted as a gap");
	ct_check_eq_u32(a.posts_lock_gone, 0u,
			"*** posts_lock_gone did NOT rise: the release never "
			"went looking for a lock that no longer exists ***");
	ct_check_eq_u32(a.relq.claimed, 1u, "the snapshot was claimed once");
	ct_check_eq_u32(dlm_relq_pending(&a.relq), 0u,
			"  and the slot was given back");
	ct_check_eq_u32(a.releases_stale, 0u, "no stale claim");

	engine_down();
}

/* ==========================================================================
 * 5. IMAGE RUNDOWN reaches the emit too (the second dead path)
 *
 * dlm_release_batch_post() collects a release from the LIVE LKB under
 * res->lock, drops proc->lock_list_lock and posts it -- and then died exactly
 * as the interactive $DEQ did, because it reached the same glue. One fix, both
 * paths, and this is the half a $DEQ test would not have caught.
 * ========================================================================== */
static void test_rundown_release_reaches_the_wire(void)
{
	const uint32_t MASTER_LKID = 0x0BADF00Du;
	struct vms_dlm_proxy_post before;
	struct vms_proc proc;
	uint32_t lkid;

	printf("-- IMAGE RUNDOWN's release reaches the same emit "
	       "(dlm_release_batch_post)\n");
	engine_up();
	proc_init(&proc);

	lkid = granted_proxy(&proc, "DEQRUNDOWN", LCK_K_EXMODE, MASTER_LKID);
	ct_check(read_lkb(lkid, CSID_MASTER, &before),
		 "one granted proxy LKB, held by the process");

	vms_proc_rundown_locks(&proc, 0u);   /* the REAL image-rundown sweep */

	ct_check_eq_u32(a.releases_staged, 1u,
			"rundown STAGED the release from the live LKB");
	{
		struct vms_dlm_proxy_post gone;

		ct_check(!read_lkb(lkid, CSID_MASTER, &gone),
			 "  and then tore the LKB down, as rundown must");
	}

	fork_drain();
	ct_check_eq_u32(a.n_sent, 2u, "the ENQ, then the rundown RELEASE");
	ct_check_eq_u32(sent_opcode(&a.sent[1]), VMS_DLM_WIREOP_DEQ,
			"*** rundown emitted a real op-0x03 $DEQ ***");
	check_deq_traces_to_lkb(&a.sent[1], &before, "the rundown release");
	ct_check_eq_u32(a.fsm.releases_sent, 1u, "counted as sent");
	ct_check_eq_u32(a.posts_lock_gone, 0u,
			"and NOT as a lock that vanished under the arm");

	engine_down();
}

/* ==========================================================================
 * 5b. A TREE IS RELEASED LEAF-FIRST (lab33a, 2026-11-02)
 *
 * An OVMX image rundown released a proxy ROOT ahead of its two sub-locks and
 * the real V7.3 master bugchecked LOCKMGRERR on the root's master copy. Every
 * real node releases a tree leaf-first: 552 of 552 sub-locks whose parent was
 * released in the same capture went before that parent. Both sweeps that
 * release a tree -- image rundown and $DEQ LCK$M_DEQALL of the parent -- must
 * put the sub-locks' op-0x03s on the wire before the parent's.
 * ========================================================================== */
static uint32_t granted_proxy_sub(struct vms_proc *proc, uint32_t parid,
				  const char *resnam, uint32_t mode,
				  uint32_t master_lkid)
{
	struct vms_enq_args e;

	memset(&e, 0, sizeof(e));
	e.lkmode = mode;
	e.parid = parid;
	strscpy(e.resnam, resnam, sizeof(e.resnam));
	vms_ioctl_enq(proc, (unsigned long)(void *)&e);
	fork_drain();
	(void)deliver_grant(proc, e.lkid, mode, master_lkid, resnam);
	return e.lkid;
}

static void check_tree_released_leaf_first(int via_deqall)
{
	const uint32_t ROOT_M = 0x01000411u, S0_M = 0x01000412u,
		       S1_M = 0x01000413u;
	struct vms_proc proc;
	struct vms_dlm_deq d[3];
	uint32_t root, s0, s1, first, i, n_deq = 0;

	engine_up();
	proc_init(&proc);
	root = granted_proxy(&proc, via_deqall ? "LEAFQ" : "LEAFR",
			     LCK_K_CRMODE, ROOT_M);
	s0 = granted_proxy_sub(&proc, root, "S0", LCK_K_CRMODE, S0_M);
	s1 = granted_proxy_sub(&proc, root, "S1", LCK_K_CRMODE, S1_M);
	ct_check(root != 0 && s0 != 0 && s1 != 0,
		 "a granted proxy root and two granted proxy sub-locks");
	first = a.n_sent;

	if (via_deqall) {
		struct vms_deq_args q;

		memset(&q, 0, sizeof(q));
		q.lkid = root;
		q.flags = LCK_M_DEQALL;
		vms_ioctl_deq(&proc, (unsigned long)(void *)&q);
		ct_check_eq_u32(q.status, SS__NORMAL,
				"$DEQ LCK$M_DEQALL of the root is accepted");
	} else {
		vms_proc_rundown_locks(&proc, 0u);
	}
	fork_drain();

	for (i = first; i < a.n_sent && n_deq < 3u; i++)
		if (sent_opcode(&a.sent[i]) == VMS_DLM_WIREOP_DEQ &&
		    parse_deq(&a.sent[i], &d[n_deq]) == 0)
			n_deq++;
	ct_check_eq_u32(n_deq, 3u, "three releases reach the wire");
	if (n_deq != 3u) {
		engine_down();
		return;
	}
	ct_check(d[0].master_lkid != ROOT_M && d[1].master_lkid != ROOT_M,
		 "*** both sub-locks are released BEFORE their parent ***");
	ct_check_eq_u32(d[2].master_lkid, ROOT_M,
			"*** the parent's release is the LAST of the tree ***");
	engine_down();
}

static void test_tree_released_leaf_first(void)
{
	printf("-- a released tree goes leaf-first: rundown, then $DEQALL\n");
	check_tree_released_leaf_first(0);
	check_tree_released_leaf_first(1);
}

/* ==========================================================================
 * 6. THE NEGATIVE CONTROLS -- every way a staged release must NOT reach a wire
 *
 * The staging changes WHERE the release's fields come from. It changes NOTHING
 * about who may be sent one, and each gate is checked by the pair (nothing
 * sent, the refusal counted): a gate that only stops the frame, without saying
 * so, is indistinguishable from the bug this item fixed. Mutating any gate
 * reddens this function.
 * ========================================================================== */

/* Drive one real granted proxy to the point of release, then $DEQ it: the
 * release is staged. Returns the lock id. */
static uint32_t stage_one_release(struct vms_proc *proc, const char *resnam,
				  uint32_t master_lkid)
{
	uint32_t lkid = granted_proxy(proc, resnam, LCK_K_PRMODE, master_lkid);

	(void)do_deq(proc, lkid);
	return lkid;
}

static void expect_nothing_sent(uint32_t n_before, const char *label)
{
	char what[200];

	snprintf(what, sizeof(what), "%s: *** NOTHING went on the wire ***",
		 label);
	ct_check_eq_u32(a.n_sent, n_before, what);

	snprintf(what, sizeof(what), "%s: the refusal is COUNTED", label);
	ct_check_eq_u32(a.fsm.releases_no_wire_op, 1u, what);

	snprintf(what, sizeof(what), "%s: and nothing is counted as sent",
		 label);
	ct_check_eq_u32(a.fsm.releases_sent, 0u, what);

	snprintf(what, sizeof(what),
		 "%s: the snapshot was claimed and dropped, never left staged",
		 label);
	ct_check_eq_u32(dlm_relq_pending(&a.relq), 0u, what);
}

/*
 * WHICH SHAPES MAY FACE AN UNPROVEN MEMBER (rd vms-b5b0, replacing the retired
 * all-OVMX gate this test used to drive).
 *
 * The op-0x03 release used to be refused unless every member was proven-OVMX
 * (or this node was the sole directory node): a shape read off a real cluster's
 * wire and never watched going OUT at one. It is now emittable at any member,
 * and it HAS to be: once an OVMX $ENQ can take a lock at a real VAX master
 * (which is what rd vms-b5b0's routing does), withholding the release would
 * mean taking a cluster-wide lock and never giving it back.
 *
 * The decision moved to the CODEC, per SHAPE, applied by the connection manager
 * per DESTINATION -- so this is where the negative control now has teeth: the
 * shapes that may NOT face an unproven member must still be refused, and the
 * one that may must be admitted. (The destination half is test_gate_rule_c
 * below, unchanged: when the CM refuses, nothing is sent and it is counted.)
 */
static void test_shape_fitness_for_an_unproven_member(void)
{
	uint8_t body[DLM_REQ_BODY_LEN];

	printf("-- which cat-0x02 shapes may be addressed at an unproven member\n");

	/* op-0x03 DEQ: FIT. The shape this file exists for. */
	memset(body, 0, sizeof(body));
	body[8] = (uint8_t)VMS_DLM_CAT_REQUEST;
	body[9] = (uint8_t)VMS_DLM_WIREOP_DEQ;
	ct_check(vms_dlm_shape_fit_for_any_member(body, sizeof(body)) != 0,
		 "op-0x03 $DEQ is fit to address at a real VAX master");

	/* op-0x01/0x07/0x06: FIT -- the request shapes rd vms-b5b0 routes. */
	body[9] = (uint8_t)VMS_DLM_WIREOP_ENQ;
	ct_check(vms_dlm_shape_fit_for_any_member(body, sizeof(body)) != 0,
		 "op-0x01 ENQ / directory lookup is fit");
	body[9] = (uint8_t)VMS_DLM_WIREOP_CONVERT;
	ct_check(vms_dlm_shape_fit_for_any_member(body, sizeof(body)) != 0,
		 "op-0x07 CONVERT is fit");
	body[9] = (uint8_t)VMS_DLM_WIREOP_CONVERT_VALBLK;
	ct_check(vms_dlm_shape_fit_for_any_member(body, sizeof(body)) != 0,
		 "op-0x06 CONVERT-with-value-block is fit");

	/* op-0x05 BLKAST: NOT FIT -- body[30:32] is observed and not pinned. */
	body[9] = (uint8_t)VMS_DLM_WIREOP_BLKAST;
	ct_check(vms_dlm_shape_fit_for_any_member(body, sizeof(body)) == 0,
		 "op-0x05 BLKAST is NOT fit (its body[30:32] is "
		 "observed-and-not-pinned)");

	/* op-0x0d REBUILD: NOT FIT -- this node does not originate one. */
	body[9] = (uint8_t)VMS_DLM_WIREOP_REBUILD;
	ct_check(vms_dlm_shape_fit_for_any_member(body, sizeof(body)) == 0,
		 "op-0x0d registration is NOT fit (never originated here)");

	/* A cat-0x82 REPLY: NOT FIT -- RULE A, an uncorrelated reply. */
	body[8] = (uint8_t)(VMS_DLM_CAT_REQUEST | VMS_WIRE_RESPONSE_BIT);
	body[9] = (uint8_t)VMS_DLM_WIREOP_ENQ;
	ct_check(vms_dlm_shape_fit_for_any_member(body, sizeof(body)) == 0,
		 "a cat-0x82 reply is NOT fit (RULE A)");

	/* And a body too short to read reads NOT FIT: "nobody told us" and "it
	 * is safe" are different facts. */
	ct_check(vms_dlm_shape_fit_for_any_member(body, 2u) == 0,
		 "a body the codec cannot read is NOT fit");
}

static void test_gate_rule_c(void)
{
	struct vms_proc proc;
	uint32_t n;

	printf("-- NEGATIVE: RULE C -- the connection manager refuses the "
	       "destination\n");
	engine_up();
	proc_init(&proc);

	(void)stage_one_release(&proc, "DEQGATE2", 0x0778u);
	n = a.n_sent;
	a.send_fails = 1;                /* what an unproven peer looks like */
	fork_drain();
	expect_nothing_sent(n, "RULE C (the peer is not proven ours)");
	ct_check_eq_u32(a.fsm.send_failures, 1u,
			"  the connection manager's own refusal is counted too");

	engine_down();
}

static void test_gate_zero_master_lkid(void)
{
	struct vms_proc proc;
	uint32_t lkid = 0, n;

	printf("-- NEGATIVE: a release naming lock 0 -- the fc8540ae refusal\n");
	engine_up();
	proc_init(&proc);

	/*
	 * The directory answered "the master is X" and the master has not
	 * granted yet, so the LKB carries a real master CSID and NO master
	 * handle. That is the real configuration in which master_lkid is 0 --
	 * not a value anyone chose.
	 */
	(void)do_enq(&proc, "DEQGATE3", LCK_K_PRMODE, &lkid);
	fork_drain();
	ct_check_eq_u32(vms_lock_dlm_record_master("DEQGATE3", 0u, lkid,
						   CSID_MASTER),
			(uint32_t)SS__NORMAL,
			"the directory named the master; the master has not "
			"granted, so master_lkid is still 0");
	{
		struct vms_dlm_proxy_post p;

		ct_check(read_lkb(lkid, CSID_MASTER, &p) &&
			 p.master_lkid == VMS_DLM_LKID_UNSET,
			 "  confirmed out of the lock database, not assumed");
	}

	n = a.n_sent;
	(void)do_deq(&proc, lkid);
	ct_check_eq_u32(a.releases_staged, 1u,
			"the release is staged: the refusal is the CODEC's, "
			"not a silent drop upstream of it");
	fork_drain();
	expect_nothing_sent(n, "a release naming lock 0 (fc8540ae)");
	ct_check_eq_u32(a.fsm.codec_failures, 1u,
			"  the codec REFUSED to build it -- the placeholder "
			"that bugchecked a real VAX cannot reach a wire");

	engine_down();
}

/* ==========================================================================
 * 7. THE QUEUE's OWN REFUSALS -- full, and claimed twice
 *
 * Both are places this object declines rather than invents: a full queue stages
 * NOTHING (an evicted release is a lock the master still believes we hold), and
 * a second claim of one staging emits NOTHING (a release is transmitted once or
 * not at all).
 * ========================================================================== */
static void test_queue_full_is_an_honest_refusal(void)
{
	struct vms_proc proc;
	char name[32];
	uint32_t lkid[DLM_RELQ_SLOTS + 1u];
	uint32_t i, st;

	printf("-- the release queue FULL: an honest counted refusal, never an "
	       "evicted release\n");
	engine_up();
	proc_init(&proc);

	for (i = 0; i < DLM_RELQ_SLOTS + 1u; i++) {
		snprintf(name, sizeof(name), "DEQFULL%02u", (unsigned)i);
		lkid[i] = granted_proxy(&proc, name, LCK_K_PRMODE,
					0x1000u + i);
	}
	a.n_sent = 0;   /* the ENQs are not what this scenario is about */

	{
		uint32_t accepted = 0;

		for (i = 0; i < DLM_RELQ_SLOTS; i++) {
			st = do_deq(&proc, lkid[i]);
			if (st == SS__NORMAL)
				accepted++;
		}
		ct_check_eq_u32(accepted, DLM_RELQ_SLOTS,
				"every release stages while there is room");
	}
	ct_check_eq_u32(dlm_relq_pending(&a.relq), DLM_RELQ_SLOTS,
			"the queue is full: every slot holds a real release");

	st = do_deq(&proc, lkid[DLM_RELQ_SLOTS]);
	ct_check_eq_u32(st, (uint32_t)SS__INSFMEM,
			"*** the release past capacity is REFUSED, and the "
			"releaser is told so ***");
	ct_check_eq_u32(a.releases_no_slot, 1u, "  counted");
	ct_check_eq_u32(a.relq.full_refused, 1u, "  by the queue itself");
	ct_check_eq_u32(dlm_relq_pending(&a.relq), DLM_RELQ_SLOTS,
			"  and NOTHING already staged was evicted for it");

	fork_drain();
	ct_check_eq_u32(a.n_sent, DLM_RELQ_SLOTS,
			"every staged release really went out");
	ct_check_eq_u32(a.fsm.releases_sent, DLM_RELQ_SLOTS, "  and is counted");

	engine_down();
}

static void test_a_claim_happens_once(void)
{
	struct vms_proc proc;
	uint32_t slot, seq, n;

	printf("-- a staging is claimed ONCE: a replayed work item emits "
	       "nothing\n");
	engine_up();
	proc_init(&proc);

	(void)stage_one_release(&proc, "DEQONCE1", 0x0779u);
	ct_check_eq_u32(a.n_work, 1u, "one work item names the staging");
	slot = a.work[0].arg0;
	seq  = a.work[0].arg1;

	fork_drain();
	n = a.n_sent;
	ct_check_eq_u32(a.fsm.releases_sent, 1u, "the release went out once");

	/* Replay the SAME work item -- a duplicate the fork queue could hand
	 * back, or a stale one left by a cluster stop. */
	arm_run_release(slot, seq);
	ct_check_eq_u32(a.n_sent, n,
			"*** the replay emitted NOTHING: the slot is gone ***");
	ct_check_eq_u32(a.releases_stale, 1u, "  and the stale claim is counted");
	ct_check_eq_u32(a.relq.stale_refused, 1u, "  by the queue itself");

	/* A generation that never existed names nothing either. */
	arm_run_release(slot, seq + 0x1000u);
	ct_check_eq_u32(a.n_sent, n, "an invented generation names nothing");
	ct_check_eq_u32(a.releases_stale, 2u, "  counted again");

	engine_down();
}

/* $ENQ with no learned hash: the engine computes the proven one, so the block
 * is reclaimed at its last lock (rd vms-b5b0) -- the case DC1b's
 * F11B$sOVMXSYS was. */
static uint32_t do_enq_computed(struct vms_proc *proc, const char *resnam,
				uint32_t lkmode, uint32_t *lkid_out)
{
	struct vms_enq_args e;

	memset(&e, 0, sizeof(e));
	e.lkmode = lkmode;
	strscpy(e.resnam, resnam, sizeof(e.resnam));
	vms_ioctl_enq(proc, (unsigned long)(void *)&e);
	if (lkid_out)
		*lkid_out = e.lkid;
	return e.status;
}

/*
 * rd vms-e09, end to end through the shipping engine, FSM and codec: a lookup
 * goes to the remote directory, the directory answers 0xf9, this node masters
 * the resource, the last lock goes -- and a named op-0x04 for the SAME
 * identity and hash reaches the send door, addressed to that directory node.
 */
static void test_e09_removal_reaches_the_wire(void)
{
	struct vms_proc proc;
	struct vms_dlm_res_ident look, rm;
	uint8_t ans[VMS_OFF_SYSAP_BODY + DLM_REQ_BODY_LEN];
	uint32_t lkid = 0u, n0, written = 0u;
	const struct arm_frame *f;

	printf("--- rd vms-e09: a freed mastered resource's directory entry is "
	       "removed on the wire ---\n");
	engine_up();
	proc_init(&proc);

	ct_check(do_enq_computed(&proc, "F11B$sE09WIRE", LCK_K_EXMODE, &lkid) ==
		 SS__NORMAL && lkid != 0u, "$ENQ for a remotely-directed name");
	fork_drain();
	ct_check(a.n_sent == 1u && a.sent[0].dst == CSID_DIRECTORY &&
		 a.sent[0].body[9] == 0x01u,
		 "the lookup (op 0x01) went to the directory node");
	if (a.n_sent != 1u) {
		engine_down();
		return;
	}
	ct_check(vms_dlm_res_ident_parse_body(a.sent[0].body, DLM_REQ_BODY_LEN,
					      &look) == VMS_CODEC_OK,
		 "and it names a resource for a directory");

	/* The directory node answers "nobody masters it -- you do". */
	ct_check(vms_dlm_dir_answer_build(a.sent[0].body, DLM_REQ_BODY_LEN,
					  VMS_DLM_DIR_YOU_MASTER, 0u, ans,
					  sizeof(ans), &written) == VMS_CODEC_OK,
		 "the directory's 0xf9 answer is built from that lookup");
	ct_check(dlm_req_fsm_reply_body(&a.fsm, (vms_csid_t)CSID_DIRECTORY,
					lkid, ans + VMS_OFF_SYSAP_BODY,
					DLM_REQ_BODY_LEN) == DLM_REQ_OK,
		 "this node assumes mastery on it");

	n0 = a.n_sent;
	ct_check(do_deq(&proc, lkid) == SS__NORMAL, "the last lock goes");
	fork_drain();
	ct_check_eq_u32(a.n_sent, n0 + 1u,
			"*** exactly one frame left: the removal ***");
	if (a.n_sent != n0 + 1u) {
		engine_down();
		return;
	}
	f = &a.sent[n0];
	ct_check_eq_u32(f->dst, CSID_DIRECTORY,
			"*** addressed to the directory node holding the entry ***");
	ct_check(f->body[8] == 0x02u && f->body[9] == 0x04u,
		 "*** a cat-0x02 op-0x04 ***");
	ct_check(vms_dlm_body_is_notification(f->body, DLM_REQ_BODY_LEN),
		 "a notification: it opens no transaction (R3)");
	ct_check(vms_dlm_res_ident_parse_body(f->body, DLM_REQ_BODY_LEN, &rm) ==
		 VMS_CODEC_OK &&
		 rm.hash == look.hash && rm.group == look.group &&
		 rm.mode == look.mode && rm.name_len == look.name_len &&
		 memcmp(rm.name, look.name, rm.name_len) == 0,
		 "*** for exactly the identity and hash the lookup carried (R1) ***");
	ct_check_eq_u32(a.fsm.dir_removes_sent, 1u, "counted as sent");
	engine_down();
}

/* ==========================================================================
 * 9. rd vms-3ac: ADOPTING A TREE CONVERTS THIS NODE'S OWN LOCKS IN IT OUT OF
 *    PROXY STATE -- SO THE RELEASE THAT BUGCHECKED A REAL VAX IS RIGHT BY
 *    CONSTRUCTION, NOT ONLY REFUSED
 *
 * 2026-10-21, lab labc2b (tests/lab/captures/vms-3ac-invlockid-20261021): a
 * real V7.3 node remastered a tree ONTO the OVMX node; the OVMX node's own
 * lock in that tree stayed a PROXY pointing at the old master; the lock's
 * release sent that old master a cat-0x02 op-0x03 naming the handle it had
 * minted before the move; and the old master -- which by then had no RSB for
 * the resource at all -- took
 *
 *     **** Fatal BUG CHECK, version = V7.3  INVLOCKID, Invalid lock id
 *          R1 = 370004A7
 *
 * with that very handle in R1, dumped memory and rebooted.
 *
 * TWO THINGS ANSWER IT, AND THIS SECTION IS THE FIRST.
 *
 * THE FIX, here: a tree this node is handed is a tree this node MASTERS, so
 * vms_lock_dlm_adopt_end CONVERTS this node's own locks on it out of proxy
 * state -- a granted one onto res->granted at the mode it is already held at,
 * without passing through res->waiting (a held lock is not re-decided). The
 * stale handle is then gone AT ITS SOURCE: the release is a LOCAL release, no
 * frame is built at all, and the fail-safe below never has to fire. That the
 * refusal counter stays 0 is how the fix is told from the fail-safe.
 *
 * THE FAIL-SAFE, section 10: dlm_proxy_post still refuses any post about a
 * resource this node masters, for the proxy states an adoption does not reach.
 *
 * THE ADOPTION IS DRIVEN FOR REAL here (vms_lock_dlm_adopt_open/_end), not
 * simulated: the thing that makes this node the master in the field is a real
 * VAX handing it the tree, and that is the door that happens through.
 * ========================================================================== */
static void test_adoption_converts_our_own_lock(void)
{
	const uint32_t MASTER_LKID = 0x370004A7u;   /* the real crash's handle */
	const uint32_t PEER_LKID = 0x14000382u;     /* VAX2's own handle, RA7 */
	struct vms_dlm_adopt_tree t;
	struct vms_dlm_master_result m;
	struct vms_dlm_granted_args g;
	struct vms_getlki_args lki;
	struct vms_dlm_proxy_post post;
	struct vms_proc proc, delivery;
	uint32_t lkid, n0, refused0, promo0, n_locks = 0u, st;

	printf("--- rd vms-3ac: adopting a tree CONVERTS this node's own lock "
	       "in it ---\n");
	engine_up();
	proc_init(&proc);
	/* The adoption engine refuses to create master-side locks without a
	 * delivery process (condition 4, rd vms-c27) -- a real node has one. */
	proc_init(&delivery);
	vms_lock_dlm_set_delivery_proc(&delivery);

	/* 1. This node holds a lock the OLD MASTER granted it. */
	lkid = granted_proxy(&proc, "RA7T", LCK_K_CRMODE, MASTER_LKID);
	ct_check(lkid != 0u,
		 "a real proxy LKB on RA7T, granted by the master that then "
		 "hands the tree over");
	ct_check_eq_u32(vms_lock_dlm_proxy_refill_post(lkid, VMS_DLM_POST_DEQ,
						       CSID_MASTER, &post),
			SS__NORMAL,
			"  and while it IS a proxy the engine can still read a "
			"release out of it...");
	ct_check_eq_u32(post.master_lkid, MASTER_LKID,
			"  ...naming 370004A7, the handle the old master minted "
			"-- the value R1 held in the bugcheck");

	/* 2. That master remasters the tree ONTO this node, for real. */
	memset(&t, 0, sizeof(t));
	strscpy(t.resnam, "RA7T", sizeof(t.resnam));
	t.res_group = 0u;
	t.res_mode = 0u;
	t.ident_valid = 1u;
	t.old_master_csid = CSID_MASTER;
	promo0 = vms_lock_dlm_adopt_promotions();
	ct_check_eq_u32(vms_lock_dlm_adopt_open(&t), SS__NORMAL,
			"the old master hands this node the tree (adopt_open)");
	ct_check_eq_u32(vms_lock_dlm_adopt_end(&t, &n_locks), SS__NORMAL,
			"  and the adoption completes: this node masters RA7T");

	/* 3. *** THE CONVERSION ***, read back through the engine's own doors. */
	ct_check_eq_u32(vms_lock_dlm_adopt_promotions(), promo0 + 1u,
			"*** the adoption converted exactly one lock of this "
			"node's own out of proxy state ***");
	ct_check_eq_u32(vms_lock_dlm_proxy_refill_post(lkid, VMS_DLM_POST_DEQ,
						       CSID_MASTER, &post),
			SS__IVLOCKID,
			"*** and the engine holds no PROXY by that handle any "
			"more: there is no stale handle left to build a frame "
			"from ***");
	ct_check(getlki(&proc, lkid, &lki),
		 "the lock itself is still there -- a hand-over does not "
		 "release anybody's lock");
	ct_check_eq_u32(lki.granted_mode, LCK_K_CRMODE,
			"*** still GRANTED at CR: a held lock went onto the "
			"master's granted queue at its own mode, it was not "
			"re-decided ***");
	g = granted_of(&proc, "RA7T");
	ct_check_eq_u32(g.n_granted, 1u,
			"one lock is granted on the resource this node now "
			"masters: ours");
	ct_check_eq_u32(g.found, 0u,
			"*** and it is NOT reported as held for a remote "
			"system: a lock of our own carries no requester CSID, "
			"or this node would name ITSELF as the holder ***");

	/* 4. ...and the master algorithm really counts it. A peer's EX request
	 * on the adopted resource must be QUEUED behind our CR -- which only
	 * happens if the promoted lock is on res->granted -- and nothing
	 * CROSS-NODE may be reported as blocking it, because what blocks it is
	 * this node's own lock. */
	m = serve(VMS_DLM_MREQ_ENQ, CSID_PEER, PEER_LKID, LCK_K_EXMODE, "RA7T");
	ct_check_eq_u32(m.outcome, VMS_DLM_MASTER_QUEUED,
			"*** a peer's EX on the adopted resource is QUEUED "
			"behind the converted lock ***");
	ct_check_eq_u32(m.blocking_csid, 0u,
			"*** and no cross-node holder is named as blocking it: "
			"this node does not address a blocking AST at itself "
			"***");

	/* 5. Now release the lock this node holds in it. */
	n0 = a.n_sent;
	refused0 = vms_lock_dlm_proxy_self_mastered();
	st = do_deq(&proc, lkid);
	fork_drain();

	ct_check_eq_u32(st, SS__NORMAL,
			"$DEQ succeeds: a release on a resource this node "
			"masters is a LOCAL release, and nothing failed");
	ct_check_eq_u32(a.n_sent, n0,
			"*** NOTHING went on the wire: no op-0x03 naming "
			"370004A7 at the node that no longer masters RA7T -- "
			"the INVLOCKID frame is not emitted ***");
	ct_check_eq_u32(vms_lock_dlm_proxy_self_mastered(), refused0,
			"*** and the fail-safe did not have to fire: the "
			"release had no master to address because the lock was "
			"already master-side (0 refusals) ***");

	/*
	 * ...and the release had its MASTER-SIDE effect: the peer's queued EX
	 * is granted by this node's own try_grant_waiters. TELLING the peer is
	 * a separate gap -- a LOCAL release reports no deferred grant to the
	 * wire arm (rd vms-28bd) -- and this assertion deliberately claims only
	 * what the lock database says, which is what the engine owns.
	 */
	ct_check(getlki(&delivery, m.master_lkid, &lki) &&
		 lki.granted_mode == LCK_K_EXMODE,
		 "the peer's queued EX is granted by the release, in this "
		 "node's own lock database");

	vms_lock_dlm_set_delivery_proc(NULL);
	engine_down();
}

/* ==========================================================================
 * 10. rd vms-3ac: AND THE FAIL-SAFE IS STILL ARMED
 *
 * Section 9 removes the stale handle at its source for the state the measured
 * crash came from. It does not reach EVERY proxy a node can be left holding on
 * a resource it masters, and the one below is real and reachable today:
 *
 *   two local processes $ENQ the same remote-mastered name, so two proxy LKBs
 *   exist and two lookups go out; the directory answers the FIRST of them
 *   "there is no master -- YOU master it" (Davis p. 6-31 outcome 3), which
 *   makes this node the master and promotes THAT proxy
 *   (vms_lock_dlm_assume_mastery) -- and leaves the second one a proxy on a
 *   resource this node now masters.
 *
 * Releasing the second one is the crash frame by another route. dlm_proxy_post
 * refuses it from the RSB's own master_csid, says so once on the console and
 * counts every one. That refusal is what must survive the fix, so it is
 * asserted here rather than inferred from section 9's silence.
 * ========================================================================== */
static void test_the_fail_safe_is_still_armed(void)
{
	struct vms_proc p1, p2;
	uint32_t lkid1 = 0u, lkid2 = 0u, n0, refused0, st;
	uint8_t ans[VMS_CM_FRAME_LEN];
	uint32_t written = 0;

	printf("--- rd vms-3ac: the fail-safe still refuses a post about a "
	       "resource THIS node masters ---\n");
	engine_up();
	proc_init(&p1);
	proc_init(&p2);

	/* Two of this node's processes ask for the same remote-mastered name;
	 * both requests are real proxy LKBs and both lookups really leave. */
	ct_check_eq_u32(do_enq(&p1, "GUARDED", LCK_K_CRMODE, &lkid1), SS__NORMAL,
			"process 1's $ENQ is outstanding at the directory");
	ct_check_eq_u32(do_enq(&p2, "GUARDED", LCK_K_CRMODE, &lkid2), SS__NORMAL,
			"process 2's $ENQ on the same name, likewise");
	fork_drain();
	ct_check(a.n_sent >= 1u && a.sent[0].dst == CSID_DIRECTORY,
		 "the lookup went to the directory node");
	if (a.n_sent < 1u) {
		engine_down();
		return;
	}

	/* The directory answers process 1: nobody masters it, you do. */
	ct_check(vms_dlm_dir_answer_build(a.sent[0].body, DLM_REQ_BODY_LEN,
					  VMS_DLM_DIR_YOU_MASTER, 0u, ans,
					  sizeof(ans), &written) == VMS_CODEC_OK,
		 "the directory's 0xf9 answer is built from that lookup");
	ct_check(dlm_req_fsm_reply_body(&a.fsm, (vms_csid_t)CSID_DIRECTORY,
					lkid1, ans + VMS_OFF_SYSAP_BODY,
					DLM_REQ_BODY_LEN) == DLM_REQ_OK,
		 "this node assumes mastery on it -- and promotes THAT proxy");

	/* Process 2's lock is still a proxy, on a resource this node masters. */
	n0 = a.n_sent;
	refused0 = vms_lock_dlm_proxy_self_mastered();
	st = do_deq(&p2, lkid2);
	fork_drain();

	ct_check_eq_u32(a.n_sent, n0,
			"*** its release puts NOTHING on the wire: a post "
			"about a resource this node masters can only name a "
			"handle the addressee cannot resolve ***");
	ct_check_eq_u32(vms_lock_dlm_proxy_self_mastered(), refused0 + 1u,
			"*** and the fail-safe COUNTED it, not silently "
			"dropped it ***");
	ct_check_eq_u32(st, SS__NORMAL,
			"the release itself succeeded locally: nothing is left "
			"for anybody to tell");
	engine_down();
}

/* ==========================================================================
 * 11. rd vms-85f: A QUEUED MASTER-SEAM OUTCOME PRODUCES A FRAME
 *
 * The defect was not in the engine. The engine queued the request correctly and
 * reported VMS_DLM_MASTER_QUEUED; the ARM then said nothing, because the 0xfb
 * answer to a first ENQ had never been grounded. A real VAX therefore waited in
 * RWSCS for ever on a lock OVMX really held for it (measured on hardware,
 * tests/lab/captures/vms-3ac-promote-20261021).
 *
 * This section proves the half the source-scan in test_dlm_scs_arm.c cannot:
 * that the engine's QUEUED outcome carries the two handles the answer asserts,
 * that both are reads of this node's own lock database, and that the SHIPPING
 * codec turns them into a frame. The arrangement is deliberately NOT section
 * 9's: here a REMOTE peer holds EX and a SECOND remote system queues behind it,
 * so blocking_csid is real and a BLKAST is owed as well.
 * ========================================================================== */
#define EVAC_RES    "EVAC$WORKLOAD"
#define HOLDER_LKID 0x05000311u   /* the EX holder's own handle              */
#define WAITER_LKID 0x07000412u   /* the queued requester's own handle       */

/* The frame the queued requester really sent us, composed by the SHIPPING
 * request builder -- the same object that composes OVMX's own requests. */
static uint32_t queued_requester_body(uint8_t *frame, uint32_t cap)
{
	struct vms_dlm_enq_request r;
	uint32_t written = 0;

	/* Zero first, exactly as the shipping send path zeroes its frame
	 * scratch: the request builder writes its own fields and nothing else,
	 * so an unzeroed buffer would hand the answer builder stack garbage in
	 * the cells it reads (body[36:44] among them). */
	memset(frame, 0, cap);
	memset(&r, 0, sizeof(r));
	r.mode = LCK_K_EXMODE;
	r.req_lkid = WAITER_LKID;
	r.req_pid = 0x10000031u;
	r.res_group = 0u;
	r.res_acmode = 0u;
	r.res_ident_valid = 1u;
	r.name_len = (uint8_t)strlen(EVAC_RES);
	memcpy(r.name, EVAC_RES, r.name_len);
	if (vms_dlm_enq_request_build(&r, VMS_DLM_WIREOP_ENQ, frame, cap,
				      &written) != VMS_CODEC_OK)
		return 0u;
	return written;
}

static void test_a_queued_outcome_produces_a_frame(void)
{
	struct vms_proc delivery, holder;
	struct vms_dlm_adopt_tree t;
	struct vms_dlm_master_result q;
	struct vms_dlm_enq_response rsp;
	struct vms_getlki_args lki;
	uint8_t reqframe[VMS_OFF_SYSAP_BODY + VMS_CM_BODY_LEN];
	uint8_t ans[VMS_OFF_SYSAP_BODY + VMS_CM_BODY_LEN];
	const uint8_t *reqbody = reqframe + VMS_OFF_SYSAP_BODY;
	uint32_t written = 0, held = 0u, n_locks = 0u;

	printf("--- rd vms-85f: a request this master QUEUED is ANSWERED, and "
	       "the answer's two handles are lock-database reads ---\n");
	engine_up();
	proc_init(&delivery);
	vms_lock_dlm_set_delivery_proc(&delivery);

	/* 1. THE MEASURED ARRANGEMENT (the lab fire's, exactly): a real VAX
	 *    handed this node the tree, and a local process of ours holds the
	 *    workload lock in it at CR. Section 9 proves the hand-over; what
	 *    this section needs from it is a resource THIS node masters with a
	 *    conflicting holder on its granted queue. */
	proc_init(&holder);
	held = granted_proxy(&holder, EVAC_RES, LCK_K_CRMODE, 0x37000512u);
	ct_check(held != 0u, "a local lock at CR, granted by the old master");
	memset(&t, 0, sizeof(t));
	strscpy(t.resnam, EVAC_RES, sizeof(t.resnam));
	t.ident_valid = 1u;
	t.old_master_csid = CSID_MASTER;
	ct_check_eq_u32(vms_lock_dlm_adopt_open(&t), SS__NORMAL,
			"the old master hands this node the tree");
	ct_check_eq_u32(vms_lock_dlm_adopt_end(&t, &n_locks), SS__NORMAL,
			"  and the adoption completes: this node masters it, "
			"with our CR lock on its granted queue");

	/* 2. A real VAX asks for EX and is queued behind it. */
	q = serve(VMS_DLM_MREQ_ENQ, CSID_PEER, WAITER_LKID, LCK_K_EXMODE,
		  EVAC_RES);
	ct_check_eq_u32(q.outcome, VMS_DLM_MASTER_QUEUED,
			"*** the peer's EX is QUEUED behind the local CR ***");
	ct_check_eq_u32(q.blocking_csid, 0u,
			"  and no cross-node holder is named: what blocks it is "
			"this node's own lock, so no BLKAST is addressed at a "
			"peer");
	ct_check(q.master_lkid != 0u && q.req_lkid == WAITER_LKID,
		 "  the outcome carries BOTH handles the answer asserts: the "
		 "one this engine minted and the requester's own, read back "
		 "off the LKB");

	/* 3. ...and the handle it reports really is a lock in this database,
	 *    queued (not granted) for that system. Nothing is asserted that
	 *    $GETLKI cannot show. */
	ct_check(getlki(&delivery, q.master_lkid, &lki),
		 "$GETLKI resolves the handle the outcome named: a real LKB");
	ct_check_eq_u32(lki.granted_mode, 0u,
			"  and it is NOT granted -- the lock is on the waiting "
			"queue, which is what 0xfb means");

	/* 4. THE FRAME. The shipping codec, the request the peer really sent,
	 *    and the two handles from step 2. */
	ct_check(queued_requester_body(reqframe, sizeof(reqframe)) != 0u,
		 "the requester's own op-0x01 composes");
	memset(ans, 0, sizeof(ans));
	ct_check(vms_dlm_enq_response_build_queued(reqbody, VMS_CM_BODY_LEN,
						   q.master_lkid, q.req_lkid,
						   ans, sizeof(ans),
						   &written) == VMS_CODEC_OK,
		 "*** the queued outcome produces a frame ***");
	ct_check_eq_u32(ans[VMS_OFF_DLM_CAT], 0x82u, "  cat 0x82");
	ct_check_eq_u32(ans[VMS_OFF_DLM_OP], VMS_DLM_WIREOP_ENQ,
			"  op stays 0x01");
	ct_check_eq_u32(ans[VMS_OFF_SYSAP_BODY + 34u], VMS_DLM_REPLY_QUEUED,
			"  outcome byte 0xfb (251)");
	/* READ BACK THROUGH THE SHIPPING PARSER, never byte arithmetic -- and
	 * it is the parser a real VAX's answer meets on OVMX's own requester
	 * side, so this round trip proves both halves agree on 0xfb. */
	ct_check(vms_dlm_enq_response_parse_body(ans + VMS_OFF_SYSAP_BODY,
						 VMS_CM_BODY_LEN, &rsp) ==
		 VMS_CODEC_OK, "  and the shipping parser reads it back");
	ct_check_eq_u32((uint32_t)rsp.outcome, (uint32_t)VMS_DLM_ENQ_QUEUED,
			"*** the parser calls it QUEUED, not GRANTED: a 0xfb "
			"must never be reported as a lock this node holds ***");
	ct_check(rsp.master_lkid == q.master_lkid,
		 "*** body[20:24] is the handle $GETLKI just resolved -- an "
		 "executive read, not a byte from the request ***");
	ct_check(rsp.req_lkid == q.req_lkid,
		 "*** body[24:28] is the requester handle the ENGINE recorded "
		 "***");
	ct_check_eq_u32(ans[VMS_OFF_SYSAP_BODY + 30u], LCK_K_EXMODE,
			"  and the mode it asked for rides back");

	/* 5. NEGATIVE CONTROL: the same outcome with a handle this database
	 *    does not hold is not answerable -- the builder's refusal is what
	 *    stops a frame naming a lock that does not exist. */
	ct_check(vms_dlm_enq_response_build_queued(reqbody, VMS_CM_BODY_LEN,
						   q.master_lkid,
						   WAITER_LKID + 1u, ans,
						   sizeof(ans), &written) !=
		 VMS_CODEC_OK,
		 "a requester handle the engine did not record produces NO "
		 "frame");

	vms_lock_dlm_set_delivery_proc(NULL);
	engine_down();
}

/* ==========================================================================
 * 12. rd vms-28bd: A LOCAL RELEASE THAT ADVANCES A CROSS-NODE QUEUE IS TOLD
 *
 * Section 9 proves the half the lock database owns: a local $DEQ in an adopted
 * tree really grants the peer's queued EX. Its own closing comment names what
 * was missing -- "TELLING the peer is a separate gap: a LOCAL release reports
 * no deferred grant to the wire arm". Measured twice on real hardware, and both
 * times a real VAX process in RWSCS that STOP could not complete.
 *
 * This section is that gap closed, end to end, through the shipping objects:
 * the engine NOTIFIES (vms_dlm_requester_ops.grant_advanced), the notification
 * carries only the key, the arm's own door reads the four values back out of
 * the lock database (vms_lock_dlm_grant_advance_read), and the pending table
 * plus the codec turn them into THE REQUESTER'S OWN FRAME. Then the same thing
 * through the RUNDOWN door, because an image rundown is how the evacuation's
 * holder actually ends. And the counted silence when no arm is bound.
 * ========================================================================== */
#define ADV_RES    "EVAC$ADVANCE"

/* What the engine told this arm, recorded as it arrives. */
static struct {
	uint32_t n;
	uint32_t csid;
	uint32_t master_lkid;
} g_adv;

static void eng_grant_advanced(void *ctx, const struct vms_dlm_grant_advance *g)
{
	(void)ctx;
	g_adv.n++;
	g_adv.csid = g->csid;
	g_adv.master_lkid = g->master_lkid;
}

/* The arrangement, built from the engine's own doors: a real VAX hands this
 * node the tree, a local process holds the root at CR, and a peer's EX queues
 * behind it. Returns the local lock's handle, 0 on failure. */
static uint32_t adv_arrangement(struct vms_proc *holder, const char *resnam,
				struct vms_dlm_master_result *q)
{
	struct vms_dlm_adopt_tree t;
	uint32_t lkid, n_locks = 0u;

	proc_init(holder);
	lkid = granted_proxy(holder, resnam, LCK_K_CRMODE, 0x37000611u);
	if (lkid == 0u)
		return 0u;
	memset(&t, 0, sizeof(t));
	strscpy(t.resnam, resnam, sizeof(t.resnam));
	t.ident_valid = 1u;
	t.old_master_csid = CSID_MASTER;
	if (vms_lock_dlm_adopt_open(&t) != SS__NORMAL ||
	    vms_lock_dlm_adopt_end(&t, &n_locks) != SS__NORMAL)
		return 0u;
	*q = serve(VMS_DLM_MREQ_ENQ, CSID_PEER, WAITER_LKID, LCK_K_EXMODE,
		   resnam);
	return (q->outcome == (uint8_t)VMS_DLM_MASTER_QUEUED) ? lkid : 0u;
}

/* The fork-thread half the glue runs, with the shipping objects: read the lock
 * back and build the DEFERRED GRANT from what that read reported (rd vms-a4d7
 * -- a cat-0x02 op-0x02 keyed by the two handles, which needs no retained
 * request body: the echo this used to build is a shape no real master sends). */
static int adv_grant_frame(const struct vms_dlm_grant_advance *g,
			   uint8_t *frame, uint32_t cap,
			   struct vms_dlm_master_result *out)
{
	struct vms_dlm_grant_notify gn;
	uint32_t written = 0;

	if (vms_lock_dlm_grant_advance_read(g->csid, g->master_lkid, out) !=
	    SS__NORMAL)
		return 0;
	memset(&gn, 0, sizeof(gn));
	gn.master_lkid  = out->deferred_master_lkid;
	gn.req_lkid     = out->deferred_req_lkid;
	gn.granted_mode = out->deferred_mode;
	gn.req_mode     = out->deferred_req_mode;
	/* ...and the RSB's value block, as dlm_arm_fill_grant_notify does
	 * (rd vms-427). */
	gn.valblk_present = out->valblk_present;
	memcpy(gn.valblk, out->valblk, sizeof(gn.valblk));
	gn.valblk_seq = out->valblk_seq;
	memset(frame, 0, cap);
	return vms_dlm_grant_notify_build(&gn, frame, cap, &written) ==
	       VMS_CODEC_OK;
}

static void test_a_local_release_tells_the_peer(void)
{
	struct vms_proc holder, delivery;
	struct vms_dlm_master_result q, r;
	struct vms_dlm_pending pending;
	struct vms_dlm_grant_advance g;
	struct vms_dlm_grant_notify gn;
	struct vms_getlki_args lki;
	uint8_t reqframe[VMS_OFF_SYSAP_BODY + VMS_CM_BODY_LEN];
	uint8_t ans[VMS_OFF_SYSAP_BODY + VMS_CM_BODY_LEN];
	uint32_t lkid, rep0, unrep0;

	printf("--- rd vms-28bd: a LOCAL release that advances a cross-node "
	       "queue is TOLD, and the grant is the requester's own frame ---\n");
	engine_up();
	proc_init(&delivery);
	vms_lock_dlm_set_delivery_proc(&delivery);
	memset(&g_adv, 0, sizeof(g_adv));
	eng_ops.grant_advanced = eng_grant_advanced;
	vms_lock_dlm_set_requester_ops(&eng_ops);
	vms_dlm_pending_init(&pending);

	lkid = adv_arrangement(&holder, ADV_RES, &q);
	ct_check(lkid != 0u,
		 "the arrangement: an adopted tree, our CR lock in it, and a "
		 "peer's EX queued behind it");
	if (lkid == 0u) {
		engine_down();
		return;
	}
	/* The arm keeps the requester's own frame when it answers 'queued'
	 * (rd vms-f87) -- which is what the deferred grant is built from. */
	ct_check(queued_requester_body(reqframe, sizeof(reqframe)) != 0u,
		 "the peer's own op-0x01 composes");
	ct_check(vms_dlm_pending_keep(&pending, CSID_PEER, q.req_lkid,
				      reqframe + VMS_OFF_SYSAP_BODY,
				      VMS_CM_BODY_LEN) == 1,
		 "  and it is retained, because we owe that peer an answer");

	rep0 = vms_lock_dlm_grant_flips_reported();
	ct_check_eq_u32(do_deq(&holder, lkid), SS__NORMAL,
			"our holder releases its CR lock -- a LOCAL release");

	/* 1. THE NOTIFICATION. */
	ct_check_eq_u32(g_adv.n, 1u,
			"*** the engine told the arm exactly once that it "
			"advanced a queue for another system ***");
	ct_check_eq_u32(vms_lock_dlm_grant_flips_reported(), rep0 + 1u,
			"  and counted it as reported");
	ct_check(g_adv.csid == CSID_PEER && g_adv.master_lkid == q.master_lkid,
		 "  naming the SYSTEM and this node's own handle for its lock "
		 "-- and nothing else");

	/* 2. THE READ BACK, at the moment of the send. */
	g.csid = g_adv.csid;
	g.master_lkid = g_adv.master_lkid;
	memset(ans, 0, sizeof(ans));
	ct_check(adv_grant_frame(&g, ans, sizeof(ans), &r),
		 "*** and that key produces a GRANT FRAME: the lock reads back "
		 "as granted for that system, and the op-0x02 the corpus puts "
		 "at that moment is built from what the read reported ***");
	ct_check(r.deferred_grant == 1u && r.deferred_csid == CSID_PEER &&
		 r.deferred_req_lkid == WAITER_LKID &&
		 r.deferred_master_lkid == q.master_lkid,
		 "  the four values are the lock database's, read at send time");
	ct_check_eq_u32(r.deferred_mode, LCK_K_EXMODE,
			"  including the mode the engine really granted (EX)");
	ct_check_eq_u32(r.deferred_req_mode, LCK_K_EXMODE,
			"  and the SECOND read, the mode that LKB asked for -- "
			"equal at a grant, and body[31] on the wire");
	ct_check(getlki(&delivery, q.master_lkid, &lki) &&
		 lki.granted_mode == LCK_K_EXMODE,
		 "  which is what $GETLKI says about that LKB independently");
	ct_check(vms_dlm_grant_notify_parse_body(ans + VMS_OFF_SYSAP_BODY,
						 VMS_CM_BODY_LEN, &gn) ==
		 VMS_CODEC_OK &&
		 gn.master_lkid == q.master_lkid &&
		 gn.req_lkid == WAITER_LKID,
		 "*** and the frame the peer receives is a cat-0x02 op-0x02 "
		 "naming its own handle and ours ***");
	ct_check(gn.granted_mode == LCK_K_EXMODE &&
		 gn.req_mode == LCK_K_EXMODE,
		 "*** with the mode $GETLKI independently says this engine "
		 "granted, in BOTH mode cells -- 95 of 95 real deferred "
		 "grants carry them equal ***");
	ct_check(ans[VMS_OFF_SYSAP_BODY + 4u] == 0u &&
		 ans[VMS_OFF_SYSAP_BODY + 5u] == 0u &&
		 ans[VMS_OFF_SYSAP_BODY + 6u] == 0u &&
		 ans[VMS_OFF_SYSAP_BODY + 7u] == 0u,
		 "  and it opens no transaction: nobody answers a deferred "
		 "grant, so no token is minted for a reply that never comes");
	vms_lock_dlm_set_delivery_proc(NULL);
	engine_down();

	/* 3. THE RUNDOWN DOOR -- how the evacuation's holder actually ends. */
	engine_up();
	proc_init(&delivery);
	vms_lock_dlm_set_delivery_proc(&delivery);
	memset(&g_adv, 0, sizeof(g_adv));
	eng_ops.grant_advanced = eng_grant_advanced;
	vms_lock_dlm_set_requester_ops(&eng_ops);
	lkid = adv_arrangement(&holder, ADV_RES, &q);
	ct_check(lkid != 0u, "the same arrangement again");
	if (lkid != 0u) {
		/* min_acmode 0 == every mode, which is what process death
		 * sweeps; these locks are enqueued at mode 0. The DOOR is
		 * what matters: lock_sweep_run -> lock_teardown_locked, the
		 * one the $DEQALL sweep and the image rundown share. */
		vms_proc_rundown_locks(&holder, 0u);
		ct_check_eq_u32(g_adv.n, 1u,
				"*** the RUNDOWN / $DEQALL SWEEP door reports "
				"the flip too -- reported from the sweep's own "
				"blockable context, not the $DEQ path ***");
		ct_check(getlki(&delivery, q.master_lkid, &lki) &&
			 lki.granted_mode == LCK_K_EXMODE,
			 "  and the peer's lock really is granted");
	}
	vms_lock_dlm_set_delivery_proc(NULL);
	engine_down();

	/* 4. NEGATIVE CONTROL: no arm bound. The flip still happens, and the
	 *    fact that nobody could be told is COUNTED, not silent. */
	engine_up();
	proc_init(&delivery);
	vms_lock_dlm_set_delivery_proc(&delivery);
	memset(&g_adv, 0, sizeof(g_adv));
	eng_ops.grant_advanced = NULL;        /* a node with no wire arm */
	vms_lock_dlm_set_requester_ops(&eng_ops);
	unrep0 = vms_lock_dlm_grant_flips_unreported();
	lkid = adv_arrangement(&holder, ADV_RES, &q);
	ct_check(lkid != 0u, "the same arrangement, with no arm bound");
	if (lkid != 0u) {
		ct_check_eq_u32(do_deq(&holder, lkid), SS__NORMAL,
				"the local release still succeeds");
		ct_check_eq_u32(g_adv.n, 0u, "nothing was reported");
		ct_check_eq_u32(vms_lock_dlm_grant_flips_unreported(),
				unrep0 + 1u,
				"*** ...and the flip nobody could be told about "
				"is COUNTED, not dropped ***");
	}
	eng_ops.grant_advanced = NULL;
	vms_lock_dlm_set_delivery_proc(NULL);
	engine_down();
}

/*
 * ...AND THE FIFTH DOOR, which the item's own list did not name and the code's
 * own comment did: an INBOUND CONVERT. vms_lock_dlm_xnode_convert's
 * down-conversion branch says "whoever was waiting behind this holder may now
 * be granted, and that is the whole point of the evacuation path" -- and the
 * answer it builds carries the CONVERTER's outcome, with nowhere to report a
 * THIRD system's grant. So a real VAX demoting EX to CR on a resource OVMX
 * masters granted another VAX's queued request and told it nothing: the same
 * silence, in the same sequence, by one more door. One release of strength,
 * one notification path.
 */
static void test_an_inbound_convert_tells_the_third_system(void)
{
	const uint32_t EX_LKID = 0x0b000711u;   /* peer A's own handle   */
	const uint32_t CR_LKID = 0x0c000712u;   /* peer B's own handle   */
	struct vms_proc holder, delivery;
	struct vms_dlm_master_result q, qb, cv;
	struct vms_getlki_args lki;
	uint32_t lkid, a_master_lkid;

	printf("--- rd vms-28bd: a remote holder's DOWN-CONVERT grants a THIRD "
	       "system, and that system is told ---\n");
	engine_up();
	proc_init(&delivery);
	vms_lock_dlm_set_delivery_proc(&delivery);
	memset(&g_adv, 0, sizeof(g_adv));
	eng_ops.grant_advanced = eng_grant_advanced;
	vms_lock_dlm_set_requester_ops(&eng_ops);

	/* The same arrangement as above, and then one step further: our own
	 * release hands peer A the EX, so the only holder left is remote. */
	lkid = adv_arrangement(&holder, ADV_RES, &q);
	ct_check(lkid != 0u, "the arrangement: peer A's EX queued behind our CR");
	if (lkid == 0u) {
		vms_lock_dlm_set_delivery_proc(NULL);
		engine_down();
		return;
	}
	ct_check_eq_u32(do_deq(&holder, lkid), SS__NORMAL,
			"our holder releases, so peer A now holds EX alone");
	a_master_lkid = q.master_lkid;
	ct_check(getlki(&delivery, a_master_lkid, &lki) &&
		 lki.granted_mode == LCK_K_EXMODE,
		 "  and the lock database says so");

	/* Peer B queues behind peer A. */
	qb = serve(VMS_DLM_MREQ_ENQ, CSID_DIRECTORY, CR_LKID, LCK_K_CRMODE,
		   ADV_RES);
	ct_check_eq_u32(qb.outcome, VMS_DLM_MASTER_QUEUED,
			"peer B's CR is QUEUED behind peer A's EX");

	/* *** Peer A demotes EX -> CR. That is a DISMOUNT, on the wire. *** */
	memset(&g_adv, 0, sizeof(g_adv));
	cv = serve_convert(CSID_PEER, WAITER_LKID, a_master_lkid,
			   LCK_K_CRMODE, ADV_RES);
	ct_check_eq_u32(cv.outcome, VMS_DLM_MASTER_GRANTED,
			"peer A's down-convert to CR is granted at once");
	ct_check(getlki(&delivery, qb.master_lkid, &lki) &&
		 lki.granted_mode == LCK_K_CRMODE,
		 "*** and peer B's queued CR is GRANTED by it, in this node's "
		 "own lock database ***");
	ct_check_eq_u32(g_adv.n, 1u,
			"*** ...and peer B is TOLD -- the convert's own answer "
			"goes to peer A and has nowhere to carry peer B's "
			"grant ***");
	ct_check(g_adv.csid == CSID_DIRECTORY &&
		 g_adv.master_lkid == qb.master_lkid,
		 "  naming peer B and the handle this node granted it, not the "
		 "converter's");

	(void)EX_LKID;
	eng_ops.grant_advanced = NULL;
	vms_lock_dlm_set_delivery_proc(NULL);
	engine_down();
}

/* ==========================================================================
 * 14. rd vms-9db: A LOCAL DOWN-CONVERT IS THE SAME DOOR
 *
 * Section 13 is the INBOUND convert: a remote holder demotes and a third
 * system is granted. This is its local twin, and it was missing twice over --
 * vms_ioctl_convert's immediate branch ran no grant pass at all (measured on
 * two purely local processes in test_lock_host.c), so it could neither grant a
 * local waiter nor tell a remote one. With the pass in place it is just
 * another release door, and it must report like one.
 *
 * It is the evacuation's own shape: this node masters the workload's tree, a
 * real VAX is queued for EX behind a local holder, and the holder DEMOTES
 * rather than exiting -- which is what a process that keeps the file open but
 * drops write access does.
 * ========================================================================== */
/* adv_arrangement, with the two modes named: the local holder takes
 * `held`, the peer asks for `want`. The adoption is what makes this node the
 * master, which is what lets the master seam serve the peer at all. */
static uint32_t adv_arrangement_at(struct vms_proc *holder, const char *resnam,
				   uint32_t held, uint8_t want,
				   struct vms_dlm_master_result *q)
{
	struct vms_dlm_adopt_tree t;
	uint32_t lkid, n_locks = 0u;

	proc_init(holder);
	lkid = granted_proxy(holder, resnam, held, 0x37000612u);
	if (lkid == 0u)
		return 0u;
	memset(&t, 0, sizeof(t));
	strscpy(t.resnam, resnam, sizeof(t.resnam));
	t.ident_valid = 1u;
	t.old_master_csid = CSID_MASTER;
	if (vms_lock_dlm_adopt_open(&t) != SS__NORMAL ||
	    vms_lock_dlm_adopt_end(&t, &n_locks) != SS__NORMAL)
		return 0u;
	*q = serve(VMS_DLM_MREQ_ENQ, CSID_PEER, WAITER_LKID, want, resnam);
	return (q->outcome == (uint8_t)VMS_DLM_MASTER_QUEUED) ? lkid : 0u;
}

static uint32_t local_convert(struct vms_proc *proc, uint32_t lkid,
			      uint32_t mode)
{
	struct vms_enq_args c;

	memset(&c, 0, sizeof(c));
	c.lkid = lkid;
	c.lkmode = mode;
	vms_ioctl_convert(proc, (unsigned long)(void *)&c);
	return c.status;
}

static void test_a_local_convert_tells_the_peer(void)
{
	struct vms_proc holder, delivery;
	struct vms_dlm_master_result q;
	struct vms_getlki_args lki;
	uint32_t lkid = 0u, unrep0;

	printf("--- rd vms-9db: a LOCAL down-convert grants the peer, and tells "
	       "it ---\n");
	engine_up();
	proc_init(&delivery);
	vms_lock_dlm_set_delivery_proc(&delivery);
	memset(&g_adv, 0, sizeof(g_adv));
	eng_ops.grant_advanced = eng_grant_advanced;
	vms_lock_dlm_set_requester_ops(&eng_ops);

	/* The evacuation's arrangement, built from the engine's own doors, the
	 * same way section 12 builds it -- a real VAX hands this node the tree
	 * -- except that the local process holds the root at EX, so the peer's
	 * CR genuinely has to wait. A tree this node has not been handed is
	 * refused by the master seam (VMS_DLM_MASTER_REFUSED), which is why the
	 * adoption is part of the arrangement and not scenery. */
	lkid = adv_arrangement_at(&holder, "CVT$EVAC", LCK_K_EXMODE,
				  LCK_K_CRMODE, &q);
	if (lkid == 0u) {
		ct_check(0, "the arrangement: a peer's CR queued behind our EX");
		goto out;
	}
	ct_check_eq_u32(q.outcome, VMS_DLM_MASTER_QUEUED,
			"the peer's CR is QUEUED behind this node's EX");

	/* *** The one event: a LOCAL demotion, through the shipping ioctl. *** */
	ct_check_eq_u32(local_convert(&holder, lkid, LCK_K_CRMODE), SS__NORMAL,
			"the local holder converts EX -> CR immediately");
	ct_check(getlki(&delivery, q.master_lkid, &lki) &&
		 lki.granted_mode == LCK_K_CRMODE,
		 "*** and the peer's queued CR is GRANTED by the convert, in "
		 "this node's own lock database (rd vms-9db) ***");
	ct_check_eq_u32(g_adv.n, 1u,
			"*** ...and the peer is TOLD: a local convert is a "
			"release door like every other ***");
	ct_check(g_adv.csid == CSID_PEER && g_adv.master_lkid == q.master_lkid,
		 "  naming the peer and the handle this node granted it");
	(void)do_deq(&holder, lkid);
	vms_lock_dlm_set_delivery_proc(NULL);
	engine_down();

	/* NEGATIVE CONTROL: no arm bound. The grant still happens and the fact
	 * that nobody could be told is COUNTED, exactly as at the other doors. */
	engine_up();
	proc_init(&delivery);
	vms_lock_dlm_set_delivery_proc(&delivery);
	memset(&g_adv, 0, sizeof(g_adv));
	eng_ops.grant_advanced = NULL;
	vms_lock_dlm_set_requester_ops(&eng_ops);
	unrep0 = vms_lock_dlm_grant_flips_unreported();
	lkid = adv_arrangement_at(&holder, "CVT$EVAC2", LCK_K_EXMODE,
				  LCK_K_CRMODE, &q);
	ct_check(lkid != 0u, "the same arrangement, with no arm bound");
	if (lkid != 0u) {
		ct_check_eq_u32(local_convert(&holder, lkid, LCK_K_CRMODE),
				SS__NORMAL, "the convert still succeeds");
		ct_check_eq_u32(g_adv.n, 0u, "nothing was reported");
		ct_check_eq_u32(vms_lock_dlm_grant_flips_unreported(),
				unrep0 + 1u,
				"*** ...and the grant nobody could be told "
				"about is COUNTED ***");
		(void)do_deq(&holder, lkid);
	}
out:
	eng_ops.grant_advanced = NULL;
	vms_lock_dlm_set_delivery_proc(NULL);
	engine_down();
}

/* ==========================================================================
 * 15. THE LAB SEQUENCE, AND THE KEY IT TURNS ON (fire q85f1, 2026-10-22)
 *
 * Section 12 proves the deferred grant end to end -- and the SAME chain, run at
 * two real V7.3 VAXes two days later, did not send the frame:
 * `deferred grants sent=0 owed=1  local advances=1 stale=0`
 * (tests/lab/captures/vms-85f-queued-answer-20261021/FIRE.md). The engine
 * reported the flip; nothing reached the wire; the real VAX stayed in LEF.
 *
 * WHAT SECTION 12 CANNOT SEE, and this section exists for. The retained frame
 * is stored under a KEY and taken back under a SEPARATELY DERIVED key:
 *
 *   keep   (vms_dlm_scs.c, the QUEUED branch): (in->from_csid,
 *          res.req_lkid ? res.req_lkid : e->req_lkid)
 *   take   (the grant-advance fork half):      (g->csid, lock->req_lkid)
 *
 * Section 12 passes `q.req_lkid` to BOTH sides, so the two derivations can
 * never disagree there -- and disagreement is precisely what produces
 * `owed=1`. So this section drives the engine through THE LAB'S OWN SEQUENCE,
 * including the step section 12 has no analogue for: the first requester's
 * request was ANSWERED queued, then CANCELLED by an inbound release (the real
 * `STOP HOLD2`), and a SECOND request with a FRESH handle was queued behind the
 * same holder. Both keys are asserted against each other explicitly, and the
 * stale entry the cancelled request left behind must not be what the grant
 * carries.
 *
 * The handles are the ones the capture recorded, so a reader can line this test
 * up against frames.txt: VAX2's two locks were 0x3a0001dd and 0x41000351.
 * ========================================================================== */
#define LABSEQ_RES   "RA7T"
#define LAB_W1_LKID  0x3a0001ddu  /* VAX2's first handle (frame f84)         */
#define LAB_W2_LKID  0x41000351u  /* its second, after STOP destroyed HOLD2  */

/* The frame a queued requester really sent, for an arbitrary handle and name --
 * composed by the SHIPPING request builder, like queued_requester_body(). */
static uint32_t labseq_body(uint8_t *frame, uint32_t cap, uint32_t req_lkid,
			    uint32_t req_pid)
{
	struct vms_dlm_enq_request r;
	uint32_t written = 0;

	memset(frame, 0, cap);
	memset(&r, 0, sizeof(r));
	r.mode = LCK_K_EXMODE;
	r.req_lkid = req_lkid;
	r.req_pid = req_pid;
	r.res_ident_valid = 1u;
	r.name_len = (uint8_t)strlen(LABSEQ_RES);
	memcpy(r.name, LABSEQ_RES, r.name_len);
	if (vms_dlm_enq_request_build(&r, VMS_DLM_WIREOP_ENQ, frame, cap,
				      &written) != VMS_CODEC_OK)
		return 0u;
	return written;
}

/* The arm's own key expression for the QUEUED branch, written once here so the
 * test keys the table the way the shipping arm keys it and not some other way. */
static uint32_t arm_keep_key(const struct vms_dlm_master_result *q,
			     uint32_t wire_req_lkid)
{
	return q->req_lkid != 0u ? q->req_lkid : wire_req_lkid;
}

/* An inbound release, through the master seam -- the door `STOP HOLD2` reached:
 * a peer dropping a lock it has, named by BOTH handles. */
static struct vms_dlm_master_result serve_deq(uint32_t csid,
					      uint32_t holder_lkid,
					      uint32_t master_lkid,
					      const char *name)
{
	struct vms_dlm_master_request r;
	struct vms_dlm_master_result out;

	memset(&r, 0, sizeof(r));
	memset(&out, 0, sizeof(out));
	r.op = VMS_DLM_MREQ_DEQ;
	r.req_csid = csid;
	r.req_lkid = holder_lkid;
	r.master_lkid = master_lkid;
	strscpy(r.resnam, name, sizeof(r.resnam));
	r.res_ident_valid = 1u;
	(void)vms_lock_dlm_master_serve(&r, &out);
	return out;
}

static void test_the_lab_sequence_keys_agree(void)
{
	struct vms_proc holder, delivery;
	struct vms_dlm_master_result q1, q2, r;
	struct vms_dlm_pending pending;
	struct vms_dlm_grant_advance g;
	struct vms_dlm_grant_notify gn;
	struct vms_getlki_args lki;
	struct vms_dlm_adopt_tree t;
	uint8_t body1[VMS_OFF_SYSAP_BODY + VMS_CM_BODY_LEN];
	uint8_t body2[VMS_OFF_SYSAP_BODY + VMS_CM_BODY_LEN];
	uint8_t ans[VMS_OFF_SYSAP_BODY + VMS_CM_BODY_LEN];
	uint32_t lkid = 0u, n_locks = 0u, key1, key2;

	printf("--- fire q85f1: the lab's own sequence -- a cancelled queued "
	       "request, then a fresh one, then the local release ---\n");
	engine_up();
	proc_init(&delivery);
	vms_lock_dlm_set_delivery_proc(&delivery);
	memset(&g_adv, 0, sizeof(g_adv));
	eng_ops.grant_advanced = eng_grant_advanced;
	vms_lock_dlm_set_requester_ops(&eng_ops);
	vms_dlm_pending_init(&pending);

	/* Steps 1-3 of the fire: a real VAX masters the tree, this node holds
	 * the root at CR in it, and then the tree is handed over. */
	proc_init(&holder);
	lkid = granted_proxy(&holder, LABSEQ_RES, LCK_K_CRMODE, 0x2900050fu);
	memset(&t, 0, sizeof(t));
	strscpy(t.resnam, LABSEQ_RES, sizeof(t.resnam));
	t.ident_valid = 1u;
	t.old_master_csid = CSID_MASTER;
	ct_check(lkid != 0u &&
		 vms_lock_dlm_adopt_open(&t) == SS__NORMAL &&
		 vms_lock_dlm_adopt_end(&t, &n_locks) == SS__NORMAL,
		 "steps 1-3: the tree is handed to this node and our own CR "
		 "lock is in it");
	if (lkid == 0u)
		goto out;

	/* Step 4: the peer's EX is QUEUED and the arm retains its frame. */
	q1 = serve(VMS_DLM_MREQ_ENQ, CSID_PEER, LAB_W1_LKID, LCK_K_EXMODE,
		   LABSEQ_RES);
	ct_check_eq_u32(q1.outcome, VMS_DLM_MASTER_QUEUED,
			"step 4: the peer's first EX request is QUEUED");
	key1 = arm_keep_key(&q1, LAB_W1_LKID);
	ct_check_eq_u32(key1, LAB_W1_LKID,
			"  and the key the arm retains it under IS the "
			"requester's own handle");
	ct_check(labseq_body(body1, sizeof(body1), LAB_W1_LKID,
			      0x20400218u) != 0u &&
		 vms_dlm_pending_keep(&pending, CSID_PEER, key1,
				      body1 + VMS_OFF_SYSAP_BODY,
				      VMS_CM_BODY_LEN) == 1,
		 "  the requester's own frame is retained");

	/* Step 6: STOP HOLD2 -- the peer cancels the request it is waiting on.
	 * The real VAX sent one cat-0x02 op-0x03 (frame 7320 of the capture). */
	(void)serve_deq(CSID_PEER, LAB_W1_LKID, q1.master_lkid, LABSEQ_RES);
	ct_check(!getlki(&delivery, q1.master_lkid, &lki),
		 "step 6: the cancelled request's LKB is gone from this node's "
		 "database");

	/* Step 7: a FRESH process on the peer asks again -- a new handle, and a
	 * new handle on our side too. */
	q2 = serve(VMS_DLM_MREQ_ENQ, CSID_PEER, LAB_W2_LKID, LCK_K_EXMODE,
		   LABSEQ_RES);
	ct_check_eq_u32(q2.outcome, VMS_DLM_MASTER_QUEUED,
			"step 7: the peer's SECOND EX request is QUEUED too");
	ct_check(q2.master_lkid != q1.master_lkid,
		 "  under a handle of ours that is not the cancelled one");
	key2 = arm_keep_key(&q2, LAB_W2_LKID);
	ct_check_eq_u32(key2, LAB_W2_LKID,
			"  and the arm's key for it is the SECOND requester "
			"handle");
	ct_check(labseq_body(body2, sizeof(body2), LAB_W2_LKID,
			      0x20400219u) != 0u &&
		 vms_dlm_pending_keep(&pending, CSID_PEER, key2,
				      body2 + VMS_OFF_SYSAP_BODY,
				      VMS_CM_BODY_LEN) == 1,
		 "  and its frame is retained beside the stale one");

	/* Step 8: ^Y -- the LOCAL release of our own lock in the adopted tree. */
	ct_check_eq_u32(do_deq(&holder, lkid), SS__NORMAL,
			"step 8: our holder's LOCAL release");
	ct_check_eq_u32(g_adv.n, 1u,
			"the engine reports exactly one advanced queue -- what "
			"the lab read as `local advances=1`");
	ct_check(g_adv.csid == CSID_PEER && g_adv.master_lkid == q2.master_lkid,
		 "  naming the peer and the SECOND LKB, not the cancelled one");

	/* *** THE KEY AGREEMENT. This is what `owed=1` means. *** */
	g.csid = g_adv.csid;
	g.master_lkid = g_adv.master_lkid;
	ct_check_eq_u32(vms_lock_dlm_grant_advance_read(g.csid, g.master_lkid,
							&r),
			SS__NORMAL, "the lock reads back as granted for that "
			"system at the moment of the send");
	ct_check_eq_u32(r.deferred_req_lkid, key2,
			"*** and the key the GRANT path takes with is the key "
			"the arm RETAINED under -- the one thing section 12 "
			"could not disagree about ***");
	memset(ans, 0, sizeof(ans));
	ct_check(adv_grant_frame(&g, ans, sizeof(ans), &r),
		 "*** so the deferred grant is built from that read ***");
	ct_check(vms_dlm_grant_notify_parse_body(ans + VMS_OFF_SYSAP_BODY,
						 VMS_CM_BODY_LEN, &gn) ==
		 VMS_CODEC_OK &&
		 gn.req_lkid == LAB_W2_LKID &&
		 gn.master_lkid == q2.master_lkid,
		 "  and it names the SECOND requester's handle and the SECOND "
		 "LKB, so the cancelled request cannot be what the peer "
		 "receives -- the engine's own read is the only source");

	/* The stale entry is still there, uncollected -- stated rather than
	 * assumed, because an entry nothing ever takes is a slot leak and the
	 * table is 16 deep. */
	ct_check_eq_u32(vms_dlm_pending_take(&pending, CSID_PEER, key1,
					     ans + VMS_OFF_SYSAP_BODY,
					     VMS_CM_BODY_LEN),
			(uint32_t)VMS_CM_BODY_LEN,
			"the cancelled request's frame is STILL RETAINED: a "
			"cancel drops no pending entry today");
out:
	eng_ops.grant_advanced = NULL;
	vms_lock_dlm_set_delivery_proc(NULL);
	engine_down();
}

/* ==========================================================================
 * 16. rd vms-5cd: A TREE THIS NODE HAS BEEN HANDED BUT HAS NOT FINISHED
 *     ADOPTING DOES NOT GRANT AWAY A LOCK THIS NODE HOLDS
 *
 * MEASURED ON REAL HARDWARE, TWICE IN FOUR MINUTES (2026-10-22, pod lab85f,
 * OVMX LOCKDIRWT 0 and two V7.3 VAXes at 1 -- the GENERAL configuration;
 * tests/lab/captures/vms-5cd-doublegrant-20261022):
 *
 *   OVMXE held RA7V's root at CR (`RMHOLD 100-RA7V`, lkid 01000356), process
 *   hibernating and still holding. VAX1 -- the old master -- handed the tree
 *   over: 02/0e, 02/0f, 02/10 each answered 82/15 by OVMX, then one 02/13.
 *   And then NOTHING: no op-0x14 ever left OVMX, polled every 15s for 120
 *   seconds. Two minutes later VAX2's $ENQ for EX on RA7V arrived and OVMX
 *   answered cat-0x82 op-0x01 body[34]=0xfa -- GRANTED. VAX2's process went to
 *   HIB believing it held EX while OVMX's own process was still hibernating on
 *   its CR. Same shape again on a second fresh tree, RA7W.
 *
 * WHY: vms_lock_dlm_adopt_open makes this node the master AT ONCE (it must --
 * the 0x12 records that follow are master-side locks), while this node's OWN
 * lock in the tree stays a PROXY until adopt_END runs the rd vms-3ac
 * conversion. The compatibility check walked only res->granted, so the
 * resource looked EMPTY and EX was compatible with nothing.
 *
 * WHY THE ADOPTION NEVER ENDED, since this section's arrangement depends on it:
 * the op-0x14 goes out only after the LAST owed op-0x13 is in (rule W2,
 * vms_dlm_rm_fsm.h, 7 of 7 real episodes), and the owed set is the CLUB -- every
 * other member. For RA7V only ONE member sent an op-0x13, because the name
 * hashed the DIRECTORY onto the old master, so there was no separate directory
 * node to send a second one. The run 100 minutes earlier, whose name hashed
 * elsewhere, had TWO senders, reached held=1, and correctly answered VAX2 0xfb
 * QUEUED. That LIVENESS half -- who really owes an op-0x13 -- is a wire rule
 * this executive does not have grounding for and is filed separately
 * (rd vms-083). THIS section is the SAFETY half: in that state, a conflicting
 * request is QUEUED and never granted.
 *
 * The test drives the measured state exactly: adopt_OPEN with NO adopt_end.
 * ========================================================================== */
#define DG_RES  "RA7V"            /* the tree of fire 5, by its real name */

static void test_an_unfinished_adoption_grants_nothing_away(void)
{
	struct vms_proc holder, delivery;
	struct vms_dlm_master_result q;
	struct vms_dlm_granted_args gr;
	struct vms_dlm_adopt_tree t;
	struct vms_getlki_args lki;
	uint32_t lkid, blocks0, n_locks = 0u;

	printf("--- rd vms-5cd: an UNFINISHED adoption grants nothing away ---\n");
	engine_up();
	proc_init(&delivery);
	vms_lock_dlm_set_delivery_proc(&delivery);

	/* 1. A local process holds the root at CR -- granted by the node that
	 *    masters it, which is the state `RMHOLD 100-RA7V` left behind. */
	proc_init(&holder);
	lkid = granted_proxy(&holder, DG_RES, LCK_K_CRMODE, 0x29000510u);
	ct_check(lkid != 0u,
		 "this node's own process holds RA7V's root at CR, granted by "
		 "the old master");

	/* 2. The old master hands the TREE over -- and that is all. No 0x13 from
	 *    the second member ever comes, so the arm never calls adopt_end: the
	 *    measured `trees opened=1 records adopted=0 trees held=0`. */
	memset(&t, 0, sizeof(t));
	strscpy(t.resnam, DG_RES, sizeof(t.resnam));
	t.ident_valid = 1u;
	t.old_master_csid = CSID_MASTER;
	ct_check_eq_u32(vms_lock_dlm_adopt_open(&t), SS__NORMAL,
			"the old master hands this node the tree (adopt_open)");

	/* 3. The state the defect lived in, asserted rather than assumed: this
	 *    node masters the resource, NOTHING is on its granted queue, and our
	 *    own lock is still a proxy. */
	gr = granted_of(&holder, DG_RES);
	ct_check_eq_u32(gr.n_granted, 0u,
			"*** the granted queue is EMPTY: the adoption has not "
			"converted our lock, which is the picture the grant was "
			"decided against ***");
	ct_check(getlki(&holder, lkid, &lki) &&
		 lki.granted_mode == LCK_K_CRMODE,
		 "  and our own lock is nevertheless GRANTED at CR");

	/* 4. *** THE FRAME OVMX PUT ON THE WIRE. *** A peer's EX, through the
	 *    same master seam the wire arm serves an op-0x01 with. */
	blocks0 = vms_lock_dlm_proxy_compat_blocks();
	q = serve(VMS_DLM_MREQ_ENQ, CSID_PEER, WAITER_LKID, LCK_K_EXMODE,
		  DG_RES);
	ct_check_eq_u32(q.outcome, VMS_DLM_MASTER_QUEUED,
			"*** the peer's EX is QUEUED, not granted: a resource "
			"this node's own process holds at CR is not handed to "
			"another system at EX ***");
	ct_check_eq_u32(vms_lock_dlm_proxy_compat_blocks(), blocks0 + 1u,
			"*** and the engine COUNTED the withheld grant, so a "
			"fire can attribute the queue to this executive ***");
	ct_check(getlki(&delivery, q.master_lkid, &lki) &&
		 lki.granted_mode == LCK_K_NLMODE,
		 "  the peer's lock exists here and is granted at NL -- it is "
		 "waiting, not holding");
	ct_check(getlki(&holder, lkid, &lki) &&
		 lki.granted_mode == LCK_K_CRMODE,
		 "  and our own CR is untouched by the request");

	/* 5. The adoption then COMPLETES. The conversion puts our lock on the
	 *    granted queue, and the peer is STILL queued -- the promotion does
	 *    not re-decide a grant the cluster made, and CR still blocks EX. */
	ct_check_eq_u32(vms_lock_dlm_adopt_end(&t, &n_locks), SS__NORMAL,
			"the adoption completes (the second op-0x13 arrives)");
	gr = granted_of(&holder, DG_RES);
	ct_check_eq_u32(gr.n_granted, 1u,
			"our converted lock is on the granted queue now");
	ct_check(getlki(&delivery, q.master_lkid, &lki) &&
		 lki.granted_mode == LCK_K_NLMODE,
		 "*** and the peer is still QUEUED: the two halves of the fix "
		 "agree rather than one covering for the other ***");

	/* 6. ...and the release is what grants it, as section 9 proves for the
	 *    completed case. The outcome is a WAIT that ends, not a wait for
	 *    ever: the defect's honest alternative. */
	ct_check_eq_u32(do_deq(&holder, lkid), SS__NORMAL,
			"our holder releases");
	ct_check(getlki(&delivery, q.master_lkid, &lki) &&
		 lki.granted_mode == LCK_K_EXMODE,
		 "*** the peer's EX is granted by the RELEASE -- after the "
		 "holder let go, which is when a real VAX gets it ***");

	vms_lock_dlm_set_delivery_proc(NULL);
	engine_down();
}

/* ==========================================================================
 * 17. rd vms-5cd, THE NEGATIVE CONTROL'S OTHER SIDE: A PENDING PROXY IS NOT A
 *     HOLDER
 *
 * The fix counts a proxy the CLUSTER HAS GRANTED. A proxy that is still
 * PENDING at its master is a lock NOBODY has granted, and counting that one
 * would be the mirror-image fabrication: queueing a request behind a lock this
 * node does not hold. This section is the floor under section 16 -- it is what
 * stops "see every granted lock" from becoming "see every lock block".
 * ========================================================================== */
#define PG_RES  "RA7X"

static void test_a_pending_proxy_is_not_a_holder(void)
{
	struct vms_proc asker, delivery;
	struct vms_dlm_master_result q;
	struct vms_dlm_adopt_tree t;
	struct vms_getlki_args lki;
	uint32_t lkid = 0u, blocks0;

	printf("--- rd vms-5cd: a PENDING proxy is not a holder ---\n");
	engine_up();
	proc_init(&delivery);
	vms_lock_dlm_set_delivery_proc(&delivery);

	/* A local process ASKS for EX on a tree the old master still has, and
	 * the master has not answered: a proxy LKB, pending. */
	proc_init(&asker);
	(void)do_enq(&asker, PG_RES, LCK_K_EXMODE, &lkid);
	fork_drain();
	ct_check(lkid != 0u && getlki(&asker, lkid, &lki) &&
		 lki.granted_mode == LCK_K_NLMODE,
		 "our own request is outstanding at the master: granted at NL");

	/* The tree is then handed to this node, so the resource is ours to
	 * decide -- with an UNANSWERED request of our own on it. */
	memset(&t, 0, sizeof(t));
	strscpy(t.resnam, PG_RES, sizeof(t.resnam));
	t.ident_valid = 1u;
	t.old_master_csid = CSID_MASTER;
	ct_check_eq_u32(vms_lock_dlm_adopt_open(&t), SS__NORMAL,
			"the tree is handed over while our request is pending");

	blocks0 = vms_lock_dlm_proxy_compat_blocks();
	q = serve(VMS_DLM_MREQ_ENQ, CSID_PEER, WAITER_LKID, LCK_K_EXMODE,
		  PG_RES);
	ct_check_eq_u32(q.outcome, VMS_DLM_MASTER_GRANTED,
			"*** the peer's EX is GRANTED: nobody holds this "
			"resource, and an unanswered request of ours is not a "
			"lock ***");
	ct_check_eq_u32(vms_lock_dlm_proxy_compat_blocks(), blocks0,
			"  and nothing was counted as withheld");

	vms_lock_dlm_set_delivery_proc(NULL);
	engine_down();
}

int main(void)
{
	printf("=== test_dlm_deq_reachable (rd vms-49f8: the op-0x03 $DEQ has a "
	       "REACHABLE caller) ===\n");
	test_deq_reaches_the_wire();
	test_rundown_release_reaches_the_wire();
	test_tree_released_leaf_first();
	test_shape_fitness_for_an_unproven_member();
	test_gate_rule_c();
	test_gate_zero_master_lkid();
	test_queue_full_is_an_honest_refusal();
	test_a_claim_happens_once();
	test_e09_removal_reaches_the_wire();
	test_adoption_converts_our_own_lock();
	test_the_fail_safe_is_still_armed();
	test_a_queued_outcome_produces_a_frame();
	test_a_local_release_tells_the_peer();
	test_an_inbound_convert_tells_the_third_system();
	test_a_local_convert_tells_the_peer();
	test_the_lab_sequence_keys_agree();
	test_an_unfinished_adoption_grants_nothing_away();
	test_a_pending_proxy_is_not_a_holder();
	return ct_summary("test_dlm_deq_reachable");
}
