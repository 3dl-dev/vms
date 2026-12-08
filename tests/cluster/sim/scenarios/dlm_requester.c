/* SPDX-License-Identifier: GPL-2.0 */
/*
 * scenarios/dlm_requester.c - FC-P4.6's rung-R2 leg: the REAL lock engine, the
 * REAL requester FSM and the REAL Lock Directory Weight Vector, in one host
 * process, against simulated master/directory systems.
 *
 * ==========================================================================
 * WHAT IS REAL HERE, AND IT IS NEARLY EVERYTHING
 * ==========================================================================
 *   the lock engine     src/kernel-core/vms_lock.c, on FC-P4.9's host backend.
 *                       A $ENQ here is the SAME $ENQ the executive runs: the
 *                       same proxy LKB, the same dlm_resolve_master, the same
 *                       dlm_proxy_fill_post, the same condition-variable wait.
 *   the requester FSM   src/kernel-core/vms_dlm_scs_fsm.c, unchanged.
 *   the directory       src/kernel-core/vms_dlm_ldwv.c, filled by the SHIPPING
 *                       cnxman_phase2_commit() from real CSBs on a real CLUB --
 *                       four systems, weights 1/3/0/2, six entries.
 *   the wire            src/kernel-core/vms_cluster_codec_dlm.c, both ways.
 *
 * SIMULATED: the peers' own lock managers, and the LAN (a function call). That
 * is the honest division -- the plan row says "requester vs SIMULATED
 * master/directory", and a second real engine is not possible in one process
 * anyway (vms_lock.c's databases are module globals, correctly).
 *
 * ==========================================================================
 * THE TWO THINGS ONE NODE CANNOT PROVE, WHICH IS WHY THIS RUNG EXISTS
 * ==========================================================================
 *   1. THAT THE LOOKUP LANDS. The requester resolves a hash through ITS copy of
 *      the vector and sends the lookup to the system it names; that system asks
 *      ITS OWN copy -- through the shipping cnxman_dir_lookup_received() --
 *      whether the lookup was addressed to it. That round trip is the CSV-order
 *      hypothesis's falsifier, and it needs a sender and a receiver.
 *   2. THAT A NOVEL NAME IS REFUSED WITHOUT POSTING. Not "returns an error" --
 *      that a $ENQ for a root name no system in this cluster has ever named on
 *      the wire puts ZERO FRAMES on the LAN. The strawman's defect was not a
 *      bad status, it was a frame leaving this node with a hash of 0, which
 *      made a real VAX install OVMX as master of resources it did not master
 *      (the 35/s grant storm). A status-only test passes on that build.
 */
#include <stdio.h>
#include <string.h>

/* The lock shim comes FIRST on this target's include path (see the CMake
 * comment), so these two names resolve to the host backend, exactly as they do
 * for tests/cluster/host/test_lock_dir.c. */
#include "vms_internal.h"
#include "exec_kbackend.h"

#include "cluster_test.h"
#include "sim_clock.h"

#include "vms_cluster.h"
#include "vms_cnxman.h"
#include "vms_cnxman_csb.h"
#include "vms_cnxman_phase2.h"
#include "vms_dlm_ldwv.h"
#include "vms_dlm_proxy.h"
#include "vms_dlm_scs_fsm.h"
#include "vms_frame_compose.h"
#include "vms_dlm_hash.h"

/* ==========================================================================
 * The four-system cluster (the same shape scenarios/dlm_directory.c uses, so
 * the two legs are talking about one vector).
 * ========================================================================== */
#define SIM_N 4u
#define SIM_OVMX 3u

static const vms_csid_t g_csid[SIM_N] = {
	0x00010001u, 0x00010002u, 0x00010000u, 0x00010003u
};
static const uint8_t g_weight[SIM_N] = { 1u, 3u, 0u, 2u };
static const char *g_name[SIM_N] = { "VAXA", "VAXB", "VAXC", "OVMXS" };

/* THE EXECUTIVE'S OWN CSID. vms_lock.c reads this global; it is OVMX's entry in
 * the cluster above, so the vector's "own entries read 0" rule and the engine's
 * own routing agree by construction rather than by coincidence. */
/* The renumbering keeps the four-node shape AND the census-pinned family
 * (rd vms-97c9): OVMXS -- the only member that COMPOSES EPID cells on this
 * wire -- takes grounded slot 3; VAXC, whose weight is 0 (no vector entries
 * to place either way), absorbs slot 0, whose low word the club machinery
 * treats as special. VAXA/VAXB keep slots 1..2, so the ascending-slot vector
 * run layout and the weight total (1+3+0+2 = six entries, Davis p. 6-32) are
 * exactly what the legs assert. */
uint32_t vms_local_csid = 0x00010003u;

struct simsys {
	struct vms_cluster cl;
	struct cnxman_ops  ops;
	uint32_t           logs;
};

static struct simsys g_sys[SIM_N];
static struct sim_clock g_clock;

static uint32_t sim_now_ms(void *ctx)
{
	(void)ctx;
	return (uint32_t)sim_clock_now_ms(&g_clock);
}

static void sim_log(void *ctx, const char *msg)
{
	(void)msg;
	((struct simsys *)ctx)->logs++;
}

static void sys_form(uint32_t me)
{
	struct simsys *s = &g_sys[me];
	uint32_t i;

	memset(s, 0, sizeof(*s));
	s->ops.now_ms = sim_now_ms;
	s->ops.log = sim_log;
	s->ops.ctx = s;

	memcpy(s->cl.params.scsnode, g_name[me], strlen(g_name[me]));
	s->cl.params.scsnode_len = (uint8_t)strlen(g_name[me]);
	s->cl.params.scssystemid = (uint64_t)g_csid[me];
	s->cl.params.vaxcluster = 2;
	(void)cnxman_club_init(&s->cl);

	for (i = 0; i < SIM_N; i++) {
		struct vms_csb *csb;

		if (i == me)
			continue;
		csb = cnxman_club_alloc_csb(&s->cl.club,
					    (vms_scs_sysid_t)g_csid[i], 1);
		cnxman_csb_set_csid(csb, g_csid[i]);
		cnxman_csb_set_lockdirwt(csb, g_weight[i]);
		cnxman_csb_set_flags(csb, (uint16_t)(VMS_CSB_F_SELECTED |
						     VMS_CSB_F_MEMBER));
	}
	{
		struct vms_csb *local = cnxman_club_local(&s->cl.club);

		cnxman_csb_set_csid(local, g_csid[me]);
		cnxman_csb_set_lockdirwt(local, g_weight[me]);
		cnxman_csb_set_flags(local, (uint16_t)(VMS_CSB_F_SELECTED |
						       VMS_CSB_F_MEMBER));
		cnxman_club_learn_local_csid(&s->cl.club, g_csid[me]);
	}
}

static void cluster_form(void)
{
	struct cnxman_phase2_in in;
	struct cnxman_phase2_stats st;
	uint32_t i;

	for (i = 0; i < SIM_N; i++) {
		sys_form(i);
		memset(&in, 0, sizeof(in));
		(void)cnxman_phase2_commit(&g_sys[i].cl, &in, &st,
					   &g_sys[i].ops);
	}
}

/* ==========================================================================
 * The virtual LAN: one function call, and a record of everything on it
 * ========================================================================== */
#define MAX_WIRE 64

struct wire_frame {
	vms_csid_t dst;
	uint8_t    body[DLM_REQ_BODY_LEN];
	uint32_t   len;
};

static struct wire_frame g_wire[MAX_WIRE];
static uint32_t g_wire_n;

static struct dlm_req_fsm g_fsm;
static struct vms_proc g_proc;

/* The resource identity this rig's process locks in: uic 0 and access mode 0
 * (proc_init leaves both), so (group 0, mode 0) -- rd vms-b5b0. */
#define SIM_RES_GROUP 0u
#define SIM_RES_MODE  0u

/* who the simulated cluster says masters the resource under test */
static vms_csid_t g_sim_master;
/* what handle that simulated master assigns */
static uint32_t g_sim_master_lkid;
/*
 * WHAT THE SIMULATED MASTER RECEIVED THAT IS NOT AN ENQ OR A CONVERT.
 *
 * This used to count a post-grant "completion 0x04 + commit 0x03" pair. The
 * vms-c03 capture of a real 2-node OpenVMS VAX 7.3 cluster showed that pair
 * does not exist (0x03 is $DEQ, 0x04 is BLKAST, 0x06 carries the value block,
 * and a real requester answers a grant with NO frame). So the counter inverted
 * its job: it now records any frame OVMX put on the simulated LAN that is not
 * one of the two opcodes this arm is cleared to emit, and every scenario
 * asserts it is zero. A reintroduced phantom frame reddens this leg wherever
 * it comes back -- which is more than "we deleted the call site" can claim.
 */
static uint32_t g_unexpected_ops_rx;
static uint8_t  g_unexpected_op_first;
/* the routing self-check's verdict, from the RECEIVER's own vector */
static uint32_t g_lookups_landed;
static uint32_t g_lookups_misaddressed;

static uint32_t which_sys(vms_csid_t csid)
{
	uint32_t i;

	for (i = 0; i < SIM_N; i++)
		if (g_csid[i] == csid)
			return i;
	return SIM_N;
}

/* Splice a captured body under a test-only link so the shipping codec will
 * classify it. Never transmitted; it exists for the length of one parse. */
static uint32_t splice(const uint8_t *body, uint32_t len, uint8_t *frame)
{
	struct vms_cm_link link;
	uint32_t written = 0;

	memset(&link, 0, sizeof(link));
	memset(frame, 0, VMS_CM_FRAME_LEN);
	(void)vms_frame_compose_link(&link, frame, VMS_CM_FRAME_LEN, &written);
	memcpy(frame + VMS_OFF_SYSAP_BODY, body,
	       len > DLM_REQ_BODY_LEN ? DLM_REQ_BODY_LEN : len);
	return VMS_CM_FRAME_LEN;
}

/*
 * Did the requester address this destination as a DIRECTORY node? Read from the
 * requester arm's own readback, which is the sender's routing decision.
 */
static int sender_addressed_the_directory(uint32_t req_lkid)
{
	const struct dlm_req *r = dlm_req_fsm_find(&g_fsm, req_lkid);

	return r != NULL && r->to_directory != 0u;
}

/*
 * A simulated master's GRANT (rd vms-b5b0): an ECHO OF THE REQUEST it answers,
 * which is the one shape a real master sends. `reqbody` is the body that
 * arrived at this simulated system -- so the grant carries the requester's own
 * handle back by construction rather than by the scenario asserting it.
 */
static uint32_t make_grant_frame(uint8_t *frame, const uint8_t *reqbody,
				 uint32_t reqlen, uint32_t master_lkid)
{
	struct vms_cm_link link;
	uint32_t written = 0;

	memset(&link, 0, sizeof(link));
	memset(frame, 0, VMS_CM_FRAME_LEN);
	(void)vms_frame_compose_link(&link, frame, VMS_CM_FRAME_LEN, &written);
	(void)vms_dlm_enq_response_build_grant(reqbody, reqlen, master_lkid,
					       NULL, 0u, frame, VMS_CM_FRAME_LEN,
					       &written);
	return VMS_CM_FRAME_LEN;
}

/*
 * ONE SIMULATED SYSTEM RECEIVES ONE cat-0x02 MESSAGE.
 *
 * It behaves the way Davis pp. 6-31/6-32 says a system behaves, and it makes
 * every decision from ITS OWN state: its own copy of the vector decides whether
 * it is the directory (through the SHIPPING cnxman_dir_lookup_received), and
 * the scenario's own g_sim_master decides who masters the tree.
 */
static void peer_receive(uint32_t sys, const uint8_t *body, uint32_t len)
{
	uint8_t frame[VMS_CM_FRAME_LEN];
	uint8_t rframe[VMS_CM_FRAME_LEN];
	struct vms_frame_info fi;
	struct vms_dlm_enq_request req;
	uint8_t opcode = 0;
	uint32_t flen = splice(body, len, frame);
	vms_wire_view_t v;
	uint8_t op;

	if (vms_frame_classify(frame, flen, &fi) != VMS_CODEC_OK)
		return;

	/*
	 * THE SUPERSESSION GUARD, at the RECEIVER. Read the opcode through the
	 * codec's own published offset and record anything that is not one of
	 * the two this arm is cleared to emit -- a $DEQ, a BLKAST, a value-block
	 * convert, or a resurrected phantom would all land here.
	 */
	vms_wire_view_init(&v, frame, flen);
	op = vms_wire_get_u8(&v, VMS_OFF_DLM_OP);
	if (op != VMS_DLM_WIREOP_ENQ && op != VMS_DLM_WIREOP_CONVERT) {
		if (g_unexpected_ops_rx == 0u)
			g_unexpected_op_first = op;
		g_unexpected_ops_rx++;
		return;
	}

	if (vms_dlm_enq_request_parse(frame, flen, &fi, &opcode, &req) !=
	    VMS_CODEC_OK)
		return;

	/*
	 * THE ORDER SELF-CHECK, run on the RECEIVER's own vector -- and only
	 * for a frame that really IS a directory lookup.
	 *
	 * op-0x01 is the same opcode either way (spec §4(f).1): what makes a
	 * frame a LOOKUP rather than a request is that the sender addressed it
	 * through the weight vector instead of at a master the cluster named.
	 * On a real wire the receiver infers that from its own vector; here the
	 * harness reads the SENDER's own routing decision out of the requester
	 * arm's readback (dlm_req_fsm_find on the frame's OWN req_lkid ->
	 * to_directory), which is the same
	 * fact without the inference. Running the check on a request addressed
	 * to a MASTER would be asking "are you the directory for a frame nobody
	 * sent you as a lookup", and its answer means nothing.
	 */
	if (sender_addressed_the_directory(req.req_lkid)) {
		if (cnxman_dir_lookup_received(&g_sys[sys].cl.club,
					       vms_ldwv_key(req.dir_hash),
					       g_csid[SIM_OVMX],
					       &g_sys[sys].ops))
			g_lookups_landed++;
		else
			g_lookups_misaddressed++;
	}

	if (g_csid[sys] == g_sim_master) {
		/* This system masters the tree: it GRANTS, with a handle of its
		 * own choosing. */
		uint32_t rlen = make_grant_frame(rframe, body, len,
						 g_sim_master_lkid);

		(void)dlm_req_fsm_reply(&g_fsm, g_csid[sys], 0u, rframe, rlen);
		return;
	}

	/* It is the directory but not the master: outcome 2. */
	(void)dlm_req_fsm_redirect(&g_fsm, req.req_lkid, g_sim_master);
}

/* rd vms-97c2: the connection manager refusing to TAKE a frame (no send
 * credit, no open CDT yet, a send rolled back). Nothing reaches the LAN. */
static int g_send_refuses;

static int fsm_send(void *ctx, vms_csid_t dst, const uint8_t *body,
		    uint32_t len)
{
	uint32_t sys = which_sys(dst);

	(void)ctx;
	if (g_send_refuses)
		return -1;
	if (g_wire_n < MAX_WIRE) {
		struct wire_frame *w = &g_wire[g_wire_n++];

		memset(w, 0, sizeof(*w));
		w->dst = dst;
		w->len = len > DLM_REQ_BODY_LEN ? DLM_REQ_BODY_LEN : len;
		memcpy(w->body, body, w->len);
	}
	if (sys >= SIM_N)
		return -1;
	peer_receive(sys, body, len);
	return 0;
}

/* ==========================================================================
 * The FSM's engine doors, bound to the REAL vms_lock.c entry points
 * ========================================================================== */
static int fsm_refill(void *ctx, uint32_t req_lkid, uint32_t op,
		      vms_csid_t dst, struct vms_dlm_proxy_post *out)
{
	(void)ctx;
	return vms_lock_dlm_proxy_refill_post(req_lkid, op, dst, out) ==
	       (uint32_t)SS__NORMAL ? 0 : -1;
}

static int fsm_dir_resolve(void *ctx, uint32_t hash16, vms_csid_t *out)
{
	(void)ctx;
	return vms_ldwv_resolve(&g_sys[SIM_OVMX].cl.club.ldwv, vms_ldwv_key(hash16), out) ==
	       VMS_LDWV_OK ? 0 : -1;
}

static uint32_t fsm_dir_generation(void *ctx)
{
	(void)ctx;
	return vms_ldwv_generation(&g_sys[SIM_OVMX].cl.club.ldwv);
}

static int fsm_record_master(void *ctx, const char *resnam, uint32_t resnam_len, uint32_t req_lkid,
			     vms_csid_t master_csid)
{
	(void)ctx;
	return vms_lock_dlm_record_master(resnam, resnam_len, req_lkid, master_csid) ==
	       (uint32_t)SS__NORMAL ? 0 : -1;
}

static int fsm_assume(void *ctx, const char *resnam, uint32_t resnam_len, uint32_t req_lkid)
{
	(void)ctx;
	return vms_lock_dlm_assume_mastery(resnam, resnam_len, req_lkid) ==
	       (uint32_t)SS__NORMAL ? 0 : -1;
}

static int fsm_grant(void *ctx, const struct vms_dlm_proxy_grant *g)
{
	(void)ctx;
	return vms_lock_dlm_proxy_grant_recv(g) == (uint32_t)SS__NORMAL ? 0 : -1;
}

static int fsm_blkast(void *ctx, uint32_t req_lkid)
{
	(void)ctx;
	return vms_lock_dlm_proxy_blkast_recv(req_lkid) ==
	       (uint32_t)SS__NORMAL ? 0 : -1;
}

static int fsm_learn(void *ctx, const char *resnam, uint32_t resnam_len, uint16_t group,
		     uint8_t mode, uint32_t hash)
{
	(void)ctx;
	return vms_lock_dlm_learn_dir_hash(resnam, resnam_len, group, mode, hash) ==
	       (uint32_t)SS__NORMAL ? 0 : -1;
}

/*
 * enum dlm_req_fail_reason -> SS$_. The MAPPING is FC-P4.8's glue in
 * production; it is written out here because R2 drives the whole chain.
 *
 * Only two codes are used, and deliberately: SS$_NOTQUEUED for a master that
 * really declined, and SS$_UNSUPPORTED for everything else -- which is the
 * status the engine's OWN member-departure path already gives a proxy whose
 * master is gone (vms_lock.c dlm_proxies_master_departed). This tree defines no
 * SS$_TIMEOUT and no SS$_PATHLOST, and inventing a number for either would be
 * inventing a published constant (Rule 8). FC-P4.6 reports that as the residual
 * it is; a distinct code is an operator matter, not a test's.
 */
static void fsm_fail(void *ctx, uint32_t req_lkid, enum dlm_req_fail_reason why)
{
	uint32_t st = (why == DLM_REQ_FAIL_NOTQUEUED)
			      ? (uint32_t)SS__NOTQUEUED
			      : (uint32_t)SS__UNSUPPORTED;

	(void)ctx;
	(void)vms_lock_dlm_proxy_fail(req_lkid, st);
}

/*
 * IS A TRANSITION RUNNING? The REAL CLUB's own flag on the OVMX system in this
 * rig -- the same byte vms_cnxman_barrier_fsm.c sets at a transition open and
 * clears at the last release, and the same one the shipping arm reads. The
 * scenario moves it the way a barrier does; nothing here models the answer.
 */
static int fsm_transition_active(void *ctx)
{
	(void)ctx;
	return g_sys[SIM_OVMX].cl.club.transition_active != 0u;
}

static uint32_t fsm_now(void *ctx)
{
	(void)ctx;
	return (uint32_t)sim_clock_now_ms(&g_clock);
}

static void fsm_log(void *ctx, const char *msg)
{
	(void)ctx;
	(void)msg;
}

static struct dlm_req_ops g_fsm_ops;

/* ==========================================================================
 * The ENGINE's requester ops -- what vms_lock.c posts through. `post` is the
 * FSM, and the directory resolver is the SHIPPING vector. This is the FC-P4.8
 * binding, written out here so R2 exercises the real chain.
 * ========================================================================== */
static uint32_t eng_post(void *ctx, const struct vms_dlm_proxy_post *p)
{
	(void)ctx;
	return dlm_req_fsm_post(&g_fsm, p) == DLM_REQ_OK
		       ? (uint32_t)SS__NORMAL
		       : (uint32_t)SS__UNSUPPORTED;
}

static uint32_t eng_dir_resolve(void *ctx, uint32_t hash16, uint32_t *out)
{
	(void)ctx;
	return fsm_dir_resolve(NULL, hash16, out) == 0 ? (uint32_t)SS__NORMAL
						       : (uint32_t)SS__UNSUPPORTED;
}

static uint32_t eng_dir_generation(void *ctx)
{
	(void)ctx;
	return fsm_dir_generation(NULL);
}

/*
 * THE ALL-OVMX GATE, as this simulator can honestly answer it (rd vms-d7a3).
 * Every node in this rig IS an OVMX executive -- there is no simulated VAX and
 * no foreign software version anywhere in it -- so the gate the connection
 * manager would compute over the real weight vector reads OPEN here, by
 * construction rather than by assumption. Binding it is what keeps the R2 rung
 * driving the same configuration the R1 rung does; leaving it NULL would make
 * the FSM fail-close on a frame shape this rig is entitled to emit, and the
 * difference would show up as a counter nobody was looking at.
 */
static void bind_everything(void)
{
	struct vms_dlm_requester_ops eng;

	memset(&g_fsm_ops, 0, sizeof(g_fsm_ops));
	g_fsm_ops.send = fsm_send;
	g_fsm_ops.refill_post = fsm_refill;
	g_fsm_ops.dir_resolve = fsm_dir_resolve;
	g_fsm_ops.dir_generation = fsm_dir_generation;
	g_fsm_ops.transition_active = fsm_transition_active;
	g_fsm_ops.record_master = fsm_record_master;
	g_fsm_ops.assume_mastery = fsm_assume;
	g_fsm_ops.grant_recv = fsm_grant;
	g_fsm_ops.blkast_deliver = fsm_blkast;
	g_fsm_ops.learn_dir_hash = fsm_learn;
	g_fsm_ops.fail = fsm_fail;
	g_fsm_ops.now_ms = fsm_now;
	g_fsm_ops.log = fsm_log;
	dlm_req_fsm_init(&g_fsm, &g_fsm_ops);

	memset(&eng, 0, sizeof(eng));
	eng.post = eng_post;
	eng.dir_resolve = eng_dir_resolve;
	eng.dir_generation = eng_dir_generation;
	vms_lock_dlm_set_requester_ops(&eng);
}

/* ==========================================================================
 * Harness
 * ========================================================================== */
void vms_ast_notify_arrival(struct vms_proc *proc);
void vms_ast_notify_arrival(struct vms_proc *proc)
{
	(void)proc;
}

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
		static uint32_t next_epid_half = 0x0202u;

		p->vms_pid = next_vms_pid++;
		/* The local half of the cluster-visible EPID (rd vms-97c9): the
		 * engine composes body[20:24] from this and the node's live CSID
		 * slot; without it the cell is the codec's zero refusal and the
		 * node's requests never reach the wire. */
		p->epid_local = next_epid_half++;
	}
	for (i = 0; i < 4; i++) {
		exec_lock_init(&p->ast[i].lock);
		exec_list_head_init(&p->ast[i].pending);
	}
}

static uint32_t do_enq(const char *resnam, uint32_t lkmode, uint32_t *lkid_out)
{
	struct vms_enq_args a;

	memset(&a, 0, sizeof(a));
	a.lkmode = lkmode;
	strscpy(a.resnam, resnam, sizeof(a.resnam));
	vms_ioctl_enq(&g_proc, (unsigned long)(void *)&a);
	if (lkid_out)
		*lkid_out = a.lkid;
	return a.status;
}

static void do_getlki(uint32_t lkid, struct vms_getlki_args *out)
{
	memset(out, 0, sizeof(*out));
	out->lkid = lkid;
	vms_ioctl_getlki(&g_proc, (unsigned long)(void *)out);
}

/*
 * Teach OVMX a root name's directory hash the ONLY way it can be taught: a
 * frame another system sent, carrying both the name and its own 32-bit value,
 * through the shipping dlm_req_fsm_observe().
 */
static void wire_teaches_hash(const char *resnam, uint32_t hash)
{
	uint8_t frame[VMS_CM_FRAME_LEN];
	struct vms_cm_link link;
	struct vms_dlm_enq_request req;
	uint32_t written = 0;

	memset(&req, 0, sizeof(req));
	req.mode = VMS_LCK_PR;
	req.req_lkid = 0x5150u;      /* the SENDER's handle, not ours */
	req.dir_hash = hash;
	req.dir_hash_valid = 1u;
	/* ...and the IDENTITY the value is of (rd vms-b5b0): the domain this
	 * rig's own process locks in, so the value is learned for the resource
	 * the $ENQ below will name. The builder refuses a frame that states no
	 * identity at all. */
	req.res_group = SIM_RES_GROUP;
	req.res_acmode = SIM_RES_MODE;
	req.res_ident_valid = 1u;
	req.name_len = (uint8_t)strlen(resnam);
	memcpy(req.name, resnam, req.name_len);
	/* body[20:24]: the scripted VMS node's REQUESTING PID until a master
	 * names a handle (rd vms-c55) */
	req.req_pid = 0x20200204u;

	memset(&link, 0, sizeof(link));
	memset(frame, 0, sizeof(frame));
	(void)vms_frame_compose_link(&link, frame, VMS_CM_FRAME_LEN, &written);
	(void)vms_dlm_enq_request_build(&req, VMS_DLM_WIREOP_ENQ, frame,
					VMS_CM_FRAME_LEN, &written);
	(void)dlm_req_fsm_observe(&g_fsm, frame, VMS_CM_FRAME_LEN);
}

/* Find a 16-bit value the SHIPPING vector routes to `want` -- the scenario
 * never computes a hash from a name, it picks a wire value with a known
 * destination, which is exactly what the "hash from the wire" rung permits. */
/* Some WIRE value (32 bits, body[128:132]) whose index key -- its high 16
 * bits, vms_ldwv_key() -- the shipping vector routes to `want`. The low half
 * is deliberately nonzero, so a key taken from the wrong half would route
 * somewhere else and the scenario would say so. */
static int hash_routing_to(vms_csid_t want, uint32_t *out)
{
	uint32_t k;

	for (k = 0; k < 65536u; k++) {
		vms_csid_t csid = 0;
		uint32_t wire = (k << 16) | 0x5a5au;

		if (vms_ldwv_resolve(&g_sys[SIM_OVMX].cl.club.ldwv,
				     vms_ldwv_key(wire), &csid) != VMS_LDWV_OK)
			continue;
		if (csid == want) {
			*out = wire;
			return 0;
		}
	}
	return -1;
}

static void reset_wire(void)
{
	g_send_refuses = 0;
	g_wire_n = 0;
	g_unexpected_ops_rx = 0;
	g_unexpected_op_first = 0;
	g_lookups_landed = 0;
	g_lookups_misaddressed = 0;
}

/*
 * Every scenario ends here. `g_unexpected_ops_rx` counts frames the simulated
 * peers received that are neither op 0x01 nor op 0x07 -- so this is the R2
 * statement of the same contract test_dlm_requester.c states at R1: after a
 * grant, OVMX puts NOTHING on the LAN.
 */
static void check_no_phantom_frames(const char *label)
{
	char what[192];

	snprintf(what, sizeof(what),
		 "%s: *** every frame OVMX put on the LAN is op 0x01 / op 0x07 "
		 "-- no post-grant completion, no commit ***", label);
	if (g_unexpected_ops_rx != 0u)
		printf("   unexpected opcode 0x%02x seen %u time(s)\n",
		       (unsigned)g_unexpected_op_first,
		       (unsigned)g_unexpected_ops_rx);
	ct_check(g_unexpected_ops_rx == 0u, what);
}

/* ==========================================================================
 * 1. A NOVEL ROOT NAME: COMPUTED and routed; AN UNPROVEN IDENTITY: refused,
 *    and NOTHING goes on the LAN (rd vms-b5b0)
 *
 * This scenario used to assert the first half of that as a refusal too, because
 * a value could only be LEARNED. It is now determined and proven, so a novel
 * root name routes -- and what still has to be true, on the LAN and not merely
 * in a status, is that an identity NO VMS NODE HAS BEEN WATCHED HASHING puts
 * ZERO FRAMES out. The strawman's defect was not a bad status: it was a frame
 * leaving this node with a value nobody derived, which made a real VAX install
 * OVMX as master of resources it did not master (the 35/s grant storm).
 * ========================================================================== */
static void a_novel_name_routes_and_an_unproven_identity_does_not(void)
{
	uint32_t lkid = 0xdeadu, st, expect = 0;

	printf("--- a novel root name: computed and routed; an unproven "
	       "identity: zero frames ---\n");
	reset_wire();

	ct_check(vms_dlm_name_hash(SIM_RES_GROUP, SIM_RES_MODE,
				   (const uint8_t *)"OVMX$NEVER_SEEN", 15u,
				   &expect) == VMS_DLM_HASH_OK,
		 "the proven function answers for this identity");
	st = do_enq("OVMX$NEVER_SEEN", LCK_K_EXMODE, &lkid);
	ct_check(st == (uint32_t)SS__NORMAL && lkid != 0u,
		 "$ENQ on a name no system has ever named is ACCEPTED");
	ct_check(g_wire_n >= 1u, "and a frame went on the LAN");
	{
		uint8_t frame[VMS_CM_FRAME_LEN];
		struct vms_frame_info fi;
		struct vms_dlm_enq_request sent;
		uint8_t opcode = 0;
		uint32_t flen = splice(g_wire[0].body, g_wire[0].len, frame);

		ct_check(vms_frame_classify(frame, flen, &fi) == VMS_CODEC_OK &&
			 vms_dlm_enq_request_parse(frame, flen, &fi, &opcode,
						   &sent) == VMS_CODEC_OK,
			 "  it parses as a cat-02 op-01");
		ct_check_eq_u32(sent.dir_hash, expect,
				"*** carrying the value the PROVEN function "
				"computes for the resource's identity ***");
		ct_check_eq_u32((unsigned long)sent.res_ident_valid, 1u,
				"  with the identity span stated");
		ct_check_eq_u32((unsigned long)sent.res_group, SIM_RES_GROUP,
				"  the UIC group it is a value of");
		ct_check_eq_u32((unsigned long)sent.res_acmode, SIM_RES_MODE,
				"  and the access mode");
	}

	/* *** AND WHERE THE RISK ACTUALLY LIVES: NOTHING ON THE LAN. *** */
	{
	uint32_t arm_before = g_fsm.hash_unknown_refused + g_fsm.lookups_sent;
	uint32_t unc_before = vms_lock_dlm_dir_hash_uncovered();

	reset_wire();
	lkid = 0xdeadu;
	g_proc.current_mode = PSL_C_SUPER;       /* mode 2: never observed */
	st = do_enq("OVMX$SUPERMODE", LCK_K_EXMODE, &lkid);
	g_proc.current_mode = (uint8_t)SIM_RES_MODE;
	/*
	 * It is GRANTED, not refused (rd vms-b5b0): on a real booted node the
	 * refusal reached the ACP and killed STARTUP.COM. What must be true --
	 * and is -- is that an identity no VMS node has been watched hashing
	 * puts NOTHING on the LAN, and that the local-only mastery is counted.
	 */
	ct_check(st == (uint32_t)SS__NORMAL && lkid != 0u,
		 "$ENQ at an UNPROVEN access mode is GRANTED (mastered here)");
	ct_check_eq_u32(vms_lock_dlm_dir_hash_uncovered(), unc_before + 1u,
			"  and the local-only mastery is COUNTED");
	ct_check_eq_u32(g_wire_n, 0u,
			"*** NOT ONE FRAME went on the LAN ***");
	ct_check_eq_u32(g_fsm.hash_unknown_refused + g_fsm.lookups_sent,
			arm_before,
			"the requester arm was never even reached: the ENGINE "
			"refused first");
	}
}

/* ==========================================================================
 * 2. THE FULL CROSS-NODE PATH, end to end through the real chain
 * ========================================================================== */
static void cross_node_enq_resolves_and_grants(void)
{
	struct vms_getlki_args gk;
	struct vms_dlm_proxy_post db;
	uint8_t frame[VMS_CM_FRAME_LEN];
	struct vms_frame_info fi;
	struct vms_dlm_enq_request sent;
	uint8_t opcode = 0;
	uint32_t hash = 0;
	uint32_t lkid = 0, st, flen;
	uint32_t settled_before = g_fsm.grants_settled;

	printf("--- lookup -> directory -> master -> grant -> completion "
	       "---\n");
	reset_wire();

	/* The vector routes this value to VAXB; VAXB is the directory, VAXA
	 * masters the tree. Two DIFFERENT systems, which is the case a
	 * single-node test cannot construct. */
	ct_check(hash_routing_to(g_csid[1], &hash) == 0,
		 "the shipping vector routes some wire value to VAXB");
	g_sim_master = g_csid[0];
	g_sim_master_lkid = 0x00C0FFEEu;

	wire_teaches_hash("F11B$aSYSDSK1", hash);
	ct_check_eq_u32(g_fsm.hashes_learned, 1u,
			"the hash was LEARNED from a frame, never computed");

	st = do_enq("F11B$aSYSDSK1", LCK_K_EXMODE, &lkid);
	ct_check(st == (uint32_t)SS__NORMAL && lkid != 0u,
		 "$ENQ creates a real proxy LKB and posts");

	ct_check(g_wire_n >= 2u, "at least a lookup and a request went out");
	ct_check_eq_u32(g_wire[0].dst, g_csid[1],
			"frame 1 went to the DIRECTORY node the vector named");
	ct_check_eq_u32(g_lookups_landed, 1u,
			"*** and the RECEIVER's own vector agrees it was "
			"addressed to it ***");
	ct_check_eq_u32(g_lookups_misaddressed, 0u,
			"no lookup was misaddressed");

	/* The hash on the wire is byte-for-byte the value the wire taught us. */
	flen = splice(g_wire[0].body, g_wire[0].len, frame);
	ct_check(vms_frame_classify(frame, flen, &fi) == VMS_CODEC_OK &&
		 vms_dlm_enq_request_parse(frame, flen, &fi, &opcode, &sent) ==
			 VMS_CODEC_OK,
		 "the lookup parses as a cat-02 op-01");
	ct_check_eq_u32(sent.dir_hash, hash,
			"*** body[128:132] is the value the WIRE taught us ***");
	ct_check_eq_u32(sent.req_lkid, lkid,
			"body[20:24] is the executive's own lock handle");

	ct_check_eq_u32(g_wire[1].dst, g_csid[0],
			"frame 2 went to the MASTER the directory named");
	ct_check_eq_u32(g_fsm.redirects_followed, 1u, "outcome 2, followed");

	/* The grant landed in the REAL lock database. */
	do_getlki(lkid, &gk);
	ct_check_eq_u32(gk.status, (uint32_t)SS__NORMAL, "$GETLKI succeeds");
	ct_check_eq_u32(gk.granted_mode, (uint32_t)LCK_K_EXMODE,
			"*** the proxy is GRANTED at EX in the real engine ***");
	/*
	 * $GETLKI carries no master handle, so the master's identity is read
	 * out of the executive the same way the FSM reads it -- through
	 * vms_lock_dlm_proxy_refill_post(), the INV-6 chokepoint itself.
	 */
	memset(&db, 0, sizeof(db));
	ct_check_eq_u32(vms_lock_dlm_proxy_refill_post(lkid, VMS_DLM_POST_ENQ,
						       0u, &db),
			(uint32_t)SS__NORMAL, "the lock database re-reads");
	ct_check_eq_u32(db.master_lkid, 0x00C0FFEEu,
			"it holds the MASTER's own handle");
	ct_check_eq_u32(db.master_csid, g_csid[0], "and the master's CSID");
	ct_check_eq_u32(db.to_directory, 0u,
			"and no longer needs the directory for this tree");

	/*
	 * *** SETTLE ON GRANT, through the REAL chain. ***
	 *
	 * Two frames crossed the simulated LAN -- the lookup and the request --
	 * and the grant ended the exchange. The master got nothing back, which
	 * is what a real OpenVMS master gets back (vms-c03), and the requester
	 * arm's block is in its terminal settled state with no slot held open
	 * for an acknowledgement that is never coming.
	 */
	check_no_phantom_frames("cross-node enq");
	ct_check_eq_u32(g_wire_n, 2u,
			"*** exactly TWO frames total: lookup + request. The "
			"grant was answered with silence ***");
	ct_check_eq_u32(g_fsm.grants_settled, settled_before + 1u,
			"the requester arm settled on the grant");
	{
		const struct dlm_req *r = dlm_req_fsm_find(&g_fsm, lkid);

		/*
		 * ST_GRANTED + settled is the terminal state, and `settled` is
		 * the load-bearing half: the beat skips a settled block, so the
		 * retry counter cannot start a ladder whatever it holds. It is
		 * deliberately NOT asserted here (R1 does that): this harness
		 * delivers the peer's reply RE-ENTRANTLY inside ops->send, so
		 * the outer dq_transmit resumes and counts its own try after
		 * the settle. A real executive cannot do that -- ops->send
		 * hands the body to the connection manager for the fork thread
		 * and must not wait (vms_dlm_scs_fsm.h SSCONTEXT) -- so this is
		 * an artifact of the simulated LAN being a function call, not a
		 * property of the object under test. What matters is proved
		 * directly below: 32 beats, zero frames.
		 */
		ct_check(r != NULL && r->state == (uint8_t)DLM_REQ_ST_GRANTED &&
			 r->settled == 1u,
			 "  its block is ST_GRANTED and SETTLED");
	}

	/* And the beat leaves it alone for good: no dangling retransmit. */
	{
		uint32_t i, before = g_wire_n;

		for (i = 0; i < 32u; i++)
			(void)dlm_req_fsm_tick(&g_fsm);
		ct_check_eq_u32(g_wire_n, before,
				"*** 32 beats later, still not one further "
				"frame ***");
	}
}

/* ==========================================================================
 * 3. Outcome 1: the directory node IS the master (p. 6-31, the common case)
 * ========================================================================== */
static void directory_is_the_master(void)
{
	struct vms_getlki_args gk;
	struct vms_dlm_proxy_post db;
	uint32_t hash = 0;
	uint32_t lkid = 0, st;
	uint32_t settled_before = g_fsm.grants_settled;

	printf("--- outcome 1: the directory node masters it, one round trip "
	       "---\n");
	reset_wire();

	ct_check(hash_routing_to(g_csid[0], &hash) == 0,
		 "the vector routes another wire value to VAXA");
	g_sim_master = g_csid[0];        /* the directory IS the master */
	g_sim_master_lkid = 0x00BEEF01u;

	wire_teaches_hash("F11B$aUSERDSK", hash);
	st = do_enq("F11B$aUSERDSK", LCK_K_PWMODE, &lkid);
	ct_check(st == (uint32_t)SS__NORMAL && lkid != 0u, "$ENQ posts");

	ct_check_eq_u32(g_wire[0].dst, g_csid[0], "one lookup, to VAXA");
	ct_check_eq_u32(g_lookups_landed, 1u, "it landed");
	do_getlki(lkid, &gk);
	ct_check_eq_u32(gk.granted_mode, (uint32_t)LCK_K_PWMODE,
			"granted at PW without a redirect");
	memset(&db, 0, sizeof(db));
	(void)vms_lock_dlm_proxy_refill_post(lkid, VMS_DLM_POST_ENQ, 0u, &db);
	ct_check_eq_u32(db.master_lkid, 0x00BEEF01u, "with the master's handle");
	check_no_phantom_frames("directory is the master");
	ct_check_eq_u32(g_wire_n, 1u,
			"*** ONE frame for the whole exchange: the lookup. A "
			"grant ends it ***");
	ct_check_eq_u32(g_fsm.grants_settled, settled_before + 1u,
			"and the arm settled on it");
}

/* ==========================================================================
 * 3b. THE MIRROR: OVMX AS THE MIS-ADDRESSED NODE -- the directory REDIRECT
 *     (rd vms-b96)
 *
 * Every leg above has OVMX as the REQUESTER. This one turns the exchange
 * round: a peer sends OVMX a lock request for a tree OVMX does not master, and
 * the REAL dispatch (vms_lock_dlm_xnode_dispatch) has to answer it. It used to
 * decline blind; now it answers with the master's CSID -- Davis p. 6-31
 * outcome 2, the same answer peer_receive() above gives OVMX.
 *
 * WHY THIS NEEDS N NODES AND CANNOT BE A SECOND R1. The assertion is not "the
 * dispatch returned a number". It is that the CSID OVMX names is a system that,
 * in the SIMULATED cluster's own state, really masters the tree -- and that it
 * is a member this cluster can address at all. A single-node test can only
 * check the value against the value it injected; here it is checked against a
 * different system's facts.
 * ========================================================================== */

/*
 * One simulated system sends OVMX a cat-02 op-01, delivered exactly as the DLM
 * wire arm will deliver it (vms_dlm_scs.h §3.2: "AS A DIRECT CALL, no ioctl"),
 * and the answer is read back the way the wire arm will read it: the dispatch's
 * status plus the master_csid it filled in.
 */
static uint32_t peer_enqs_at_ovmx(uint32_t from_sys, const char *resnam,
				  uint32_t req_lkid, vms_csid_t *out_target,
				  uint32_t *out_master_lkid)
{
	struct vms_dlm_xnode_args x;
	uint32_t st;

	memset(&x, 0, sizeof(x));
	x.op = VMS_DLM_OP_ENQ;
	x.lkmode = LCK_K_EXMODE;
	x.req_lkid = req_lkid;
	x.req_csid = g_csid[from_sys];
	strscpy(x.resnam, resnam, sizeof(x.resnam));

	st = vms_lock_dlm_xnode_dispatch(&g_proc, &x);
	if (out_target)
		*out_target = x.master_csid;
	if (out_master_lkid)
		*out_master_lkid = x.master_lkid;
	return st;
}

static void misaddressed_inbound_is_redirected(void)
{
	struct vms_dlm_proxy_post db;
	vms_csid_t target = 0;
	uint32_t hash = 0;
	uint32_t lkid = 0, st, mlk = 0, frames_before;

	printf("--- a peer mis-addresses OVMX: it is REDIRECTED to the real "
	       "master ---\n");
	reset_wire();

	/* VAXB is the directory for this wire value; VAXA masters the tree.
	 * OVMX takes a lock in it the long way round, so its lock database ends
	 * up holding VAXA as the tree's master -- a value the CLUSTER gave it,
	 * which is the only kind a redirect may name. */
	ct_check(hash_routing_to(g_csid[1], &hash) == 0,
		 "a wire value the vector routes to VAXB");
	g_sim_master = g_csid[0];
	g_sim_master_lkid = 0x00D1CE01u;
	wire_teaches_hash("F11B$aSHARED9", hash);
	st = do_enq("F11B$aSHARED9", LCK_K_EXMODE, &lkid);
	ct_check(st == (uint32_t)SS__NORMAL && lkid != 0u,
		 "OVMX takes a lock in the tree, mastered at VAXA");

	frames_before = g_wire_n;

	/* VAXC now sends OVMX a request for that tree. VAXA masters it, so the
	 * request is mis-addressed -- the case a stale vector or a stale RSB on
	 * the sender produces on a real wire. */
	st = peer_enqs_at_ovmx(2u, "F11B$aSHARED9", 0x00C30001u, &target, &mlk);
	ct_check_eq_u32(st, (uint32_t)VMS_DLM_STS_REDIRECT,
			"*** OVMX REDIRECTS it (it used to decline blind) ***");
	ct_check_eq_u32(target, g_sim_master,
			"*** and names the system the SIMULATED CLUSTER really "
			"has mastering the tree ***");
	ct_check(which_sys(target) < SIM_N,
		 "the target is a real member of this cluster, addressable on "
		 "the LAN -- never a value nobody can reach");
	ct_check_eq_u32(mlk, 0u,
			"and no lock handle is echoed: OVMX holds none for it");

	/* The value came out of the LOCK DATABASE, not out of the request. The
	 * INV-6 chokepoint says the same thing about the same tree. */
	memset(&db, 0, sizeof(db));
	ct_check_eq_u32(vms_lock_dlm_proxy_refill_post(lkid, VMS_DLM_POST_ENQ,
						       0u, &db),
			(uint32_t)SS__NORMAL, "the lock database re-reads");
	ct_check_eq_u32(db.master_csid, target,
			"*** and the redirect target IS what the executive "
			"holds for the tree ***");

	/* A REPLY, not a forward: answering emitted nothing of its own. */
	ct_check_eq_u32(g_wire_n, frames_before,
			"*** the answer put NO frame on the LAN: a redirect is "
			"a reply the connection manager carries, never a "
			"forward this layer sends ***");

	/* TERMINATION, at this node: the one hop that could turn round on
	 * itself -- a request FROM the very system we would redirect to -- is
	 * declined instead, so no A->B->A cycle exists to enter. */
	target = 0xffffffffu;
	st = peer_enqs_at_ovmx(0u /* VAXA, the master itself */,
			       "F11B$aSHARED9", 0x00A00001u, &target, &mlk);
	ct_check_eq_u32(st, (uint32_t)SS__UNSUPPORTED,
			"*** a request from the master itself is DECLINED, not "
			"bounced back to it ***");
	ct_check_eq_u32(target, 0u, "and names nobody");

	/* And a tree OVMX holds no master for names nobody at all -- the
	 * directory its own vector resolves is NOT a master (INV-6). */
	wire_teaches_hash("F11B$aUNHELD9", hash);
	target = 0xffffffffu;
	st = peer_enqs_at_ovmx(2u, "F11B$aUNHELD9", 0x00C30002u, &target, &mlk);
	ct_check_eq_u32(st, (uint32_t)SS__UNSUPPORTED,
			"a tree OVMX holds no master for is DECLINED");
	ct_check_eq_u32(target, 0u,
			"*** and the DIRECTORY the vector resolves is never "
			"named as its master ***");
	check_no_phantom_frames("misaddressed inbound");
}

/* ==========================================================================
 * 4. A member departs while a request is outstanding
 * ========================================================================== */
static void master_departs_mid_request(void)
{
	struct vms_getlki_args gk;
	uint32_t hash = 0;
	uint32_t lkid = 0, st, n;

	printf("--- a member leaves with a request outstanding at it ---\n");
	reset_wire();

	ct_check(hash_routing_to(g_csid[1], &hash) == 0, "a value routing to VAXB");
	/* Nobody answers: the simulated master is a system that is not there. */
	g_sim_master = 0u;
	g_sim_master_lkid = 0u;

	wire_teaches_hash("F11B$aSILENT", hash);
	st = do_enq("F11B$aSILENT", LCK_K_EXMODE, &lkid);
	ct_check(st == (uint32_t)SS__NORMAL && lkid != 0u,
		 "$ENQ posts and returns a handle (async)");
	ct_check(dlm_req_fsm_find(&g_fsm, lkid) != NULL,
		 "the request is outstanding in the requester arm");

	n = dlm_req_fsm_peer_gone(&g_fsm, g_csid[1]);
	ct_check_eq_u32(n, 1u, "the departure ends exactly that request");
	ct_check(dlm_req_fsm_find(&g_fsm, lkid) == NULL,
		 "the wire record is gone");

	do_getlki(lkid, &gk);
	ct_check_eq_u32(gk.granted_mode, (uint32_t)LCK_K_NLMODE,
			"*** and the proxy was NOT granted anything ***");
	check_no_phantom_frames("master departs");
}

/*
 * rd vms-97c2: A POST THE CONNECTION MANAGER COULD NOT TAKE, AGAINST THE REAL
 * LOCK ENGINE.
 *
 * R1 proves the FSM retains the request block. Only this rung can show the
 * other half: that the REAL vms_lock.c proxy LKB the $ENQ created is still
 * there, still pending, and is GRANTED FOR REAL when the next beat finally
 * gets the frame out. The shipped behaviour before this was to drop the block
 * -- after which the proxy sat pending for ever with nothing able to complete
 * it, which is what stopped the demo's OVMX/VAX member in the middle of
 * STARTUP.COM (visitor-gate run 38760989407).
 */
static void a_refused_send_is_retried_and_granted_for_real(void)
{
	struct vms_getlki_args gk;
	uint32_t hash = 0;
	uint32_t lkid = 0, st;

	printf("--- the connection manager refuses the frame; the beat "
	       "retries it ---\n");
	reset_wire();

	ct_check(hash_routing_to(g_csid[1], &hash) == 0,
		 "a wire value the vector routes to VAXB");
	g_sim_master = g_csid[0];
	g_sim_master_lkid = 0x00BEEF01u;
	wire_teaches_hash("F11B$sOVMXSYS", hash);

	g_send_refuses = 1;
	st = do_enq("F11B$sOVMXSYS", LCK_K_EXMODE, &lkid);
	ct_check(st == (uint32_t)SS__NORMAL && lkid != 0u,
		 "$ENQ creates the proxy LKB and the post is accepted");
	ct_check_eq_u32(g_wire_n, 0u, "*** NOTHING reached the LAN ***");
	ct_check(dlm_req_fsm_find(&g_fsm, lkid) != NULL,
		 "*** the requester arm STILL HOLDS the request ***");

	do_getlki(lkid, &gk);
	ct_check_eq_u32(gk.granted_mode, (uint32_t)LCK_K_NLMODE,
			"the real proxy is pending, granted nothing");

	/* The refusal clears; the very next beat sends it for real. */
	g_send_refuses = 0;
	g_clock.now_ms += (uint64_t)DLM_REQ_RETRY_MS + 1u;
	(void)dlm_req_fsm_tick(&g_fsm);

	ct_check(g_wire_n >= 1u, "*** the beat put the deferred frame out ***");
	do_getlki(lkid, &gk);
	ct_check_eq_u32(gk.status, (uint32_t)SS__NORMAL, "$GETLKI succeeds");
	ct_check_eq_u32(gk.granted_mode, (uint32_t)LCK_K_EXMODE,
			"*** and the REAL engine granted the lock at EX ***");
	check_no_phantom_frames("refused send, retried");
}

/*
 * A TRANSITION HOLDS A REAL $ENQ AND THE REAL ENGINE GRANTS IT AFTERWARDS
 * (rd vms-c55).
 *
 * The R1 leg proves the FSM holds and releases against a fake engine. What one
 * node cannot prove there is the thing this change could plausibly break: that
 * holding a frame does not strand the REAL $ENQW vms_lock.c put to sleep on
 * its proxy LKB. Here the engine is the shipping one, the CLUB is a real CLUB,
 * and the lock is read back through $GETLKI.
 */
static void a_transition_holds_a_real_enq_and_then_grants_it(void)
{
	struct vms_getlki_args gk;
	uint32_t hash = 0;
	uint32_t lkid = 0, st;

	printf("--- a cluster state transition holds the request, and the "
	       "engine grants it when the transition ends ---\n");
	reset_wire();

	ct_check(hash_routing_to(g_csid[1], &hash) == 0,
		 "a wire value the vector routes to VAXB");
	g_sim_master = g_csid[0];
	g_sim_master_lkid = 0x00BEEF02u;
	wire_teaches_hash("F11B$sOVMXSYS", hash);

	/* The barrier opens: the real CLUB flag, set the way the FSM sets it. */
	g_sys[SIM_OVMX].cl.club.transition_active = 1u;

	st = do_enq("F11B$sOVMXSYS", LCK_K_EXMODE, &lkid);
	ct_check(st == (uint32_t)SS__NORMAL && lkid != 0u,
		 "$ENQ creates the proxy LKB and the post is accepted");
	ct_check_eq_u32(g_wire_n, 0u,
			"*** NOTHING reached the LAN during the transition ***");
	ct_check(dlm_req_fsm_find(&g_fsm, lkid) != NULL,
		 "the requester arm still holds the request");

	do_getlki(lkid, &gk);
	ct_check_eq_u32(gk.granted_mode, (uint32_t)LCK_K_NLMODE,
			"the real proxy is pending, granted nothing");

	/* Beat past the whole ladder: the hold must not spend it. */
	{
		uint32_t i;

		for (i = 0; i < (uint32_t)DLM_REQ_MAX_TRIES * 3u; i++) {
			g_clock.now_ms += (uint64_t)DLM_REQ_RETRY_MS + 1u;
			(void)dlm_req_fsm_tick(&g_fsm);
		}
	}
	ct_check_eq_u32(g_wire_n, 0u, "still nothing on the LAN");
	ct_check(dlm_req_fsm_find(&g_fsm, lkid) != NULL,
		 "*** and the request was NOT failed off the ladder ***");
	do_getlki(lkid, &gk);
	ct_check_eq_u32(gk.granted_mode, (uint32_t)LCK_K_NLMODE,
			"  the real $ENQ is still waiting, not errored");

	/* The coordinator releases the last step. */
	g_sys[SIM_OVMX].cl.club.transition_active = 0u;
	ct_check(dlm_req_fsm_transition_ended(&g_fsm) >= 1u,
		 "*** the end of the transition releases the held request ***");
	ct_check(g_wire_n >= 1u, "and a real frame reached the LAN");

	do_getlki(lkid, &gk);
	ct_check_eq_u32(gk.status, (uint32_t)SS__NORMAL, "$GETLKI succeeds");
	ct_check_eq_u32(gk.granted_mode, (uint32_t)LCK_K_EXMODE,
			"*** and the REAL engine granted the lock at EX ***");
	check_no_phantom_frames("transition hold");
}

int main(void)
{
	printf("== FC-P4.6 R2: the requester against a simulated cluster ==\n");
	sim_clock_init(&g_clock, 0);

	if (vms_lock_init() != 0) {
		ct_check(0, "vms_lock_init");
		return 1;
	}
	proc_init(&g_proc);
	cluster_form();
	ct_check(g_sys[SIM_OVMX].cl.club.ldwv.valid != 0u,
		 "the SHIPPING Phase 2 filled OVMX's directory vector");
	ct_check_eq_u32(g_sys[SIM_OVMX].cl.club.ldwv.n, 6u,
			"1 + 3 + 0 + 2 == six entries (Davis p. 6-32)");
	bind_everything();

	a_novel_name_routes_and_an_unproven_identity_does_not();
	cross_node_enq_resolves_and_grants();
	directory_is_the_master();
	misaddressed_inbound_is_redirected();
	master_departs_mid_request();
	a_refused_send_is_retried_and_granted_for_real();
	a_transition_holds_a_real_enq_and_then_grants_it();

	return ct_summary("dlm_requester");
}
