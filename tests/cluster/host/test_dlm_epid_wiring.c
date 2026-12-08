/* SPDX-License-Identifier: GPL-2.0 */
/*
 * test_dlm_epid_wiring.c - rd vms-97c9 increment 2: WHAT THE ENGINE PUTS ON
 * THE WIRE IS THE COMPOSED EPID -- mint path, live slot, refusals, all through
 * the REAL lock manager.
 *
 * The form and the allocator policy are proven in test_dlm_epid.c /
 * test_dlm_epid_negctl.c (the mechanism increment, PR #2102). This suite
 * proves the WIRING: the real engine (src/kernel-core/vms_lock.c on the
 * FC-P4.9 host backend -- the same objects the kernel builds link) composes
 * the census-pinned form at the post it emits, from EXECUTIVE STATE ONLY:
 * the process's own local half and this node's LIVE CSID slot.
 *
 *   1. THE MINT PATH. A cross-node $ENQ by a process whose PCB carries local
 *      half 0x0217, on a node whose CSID is 0x00010002 (slot 2 -- the
 *      SDA-confirmed mapping), emits a post whose req_pid is 0x20400217:
 *      byte-exact the EPID the RA6 arm SDA-matched on real VAX hardware
 *      (capture vms-50d-ra6-14cells-20261013). The process's vms_pid is set
 *      to substrate junk (0xdeadbeef) in the same breath -- it NEVER reaches
 *      the wire, which is the whole fidelity claim.
 *   2. COMPOSE-AT-USE. The SAME process, asked again after this node's CSID
 *      moved to 0x00010003 (slot 3), emits 0x20600217: the slot is read live
 *      at post time, never frozen at creation. That is what the rebuild
 *      capture demands -- a frozen slot the cluster has reassigned would put
 *      ANOTHER node's process id on the wire (the collision class), while a
 *      live one follows the node.
 *   3. THE REFUSALS WIRE THROUGH AS ZERO. A PCB with no local half, and a
 *      live slot outside the census family (0x00010005 -> slot 5), both leave
 *      req_pid at 0 -- the codec's existing refusal value (the codec refuses
 *      the frame; that half of the discipline shipped with vms-c55 and is not
 *      re-proved here). Slot 5 must NOT alias onto slot 0's high half: the
 *      refusal is checked against the aliased value explicitly.
 *
 * The SECOND writer (the remaster record's holder_epid) makes the identical
 * compose call on the identical two inputs -- proven at the kernel-build
 * level (vms.ko links) and by the closing fire, because driving a remaster
 * record on the host needs the whole FSM context this file stays out of. The
 * NULL-proc arm of both writers is the vms-c55 expression, unchanged.
 */
#include "cluster_test.h"

#include "vms_internal.h"     /* -> lock_shim/vms_internal.h (the real engine) */
#include "exec_kbackend.h"    /* -> lock_shim/exec_kbackend_linux.h            */
#include "vms_dlm_master.h"
#include "vms_dlm_proxy.h"    /* the requester seam + struct vms_dlm_proxy_post */
#include "vms_dlm_epid.h"     /* VMS_EPID_NONE -- the refusal value asserted below */

#include <stdio.h>
#include <string.h>

/* The executive globals vms_lock.c reads, and the AST hook it calls. */
uint32_t vms_local_csid = 1;

void vms_ast_notify_arrival(struct vms_proc *proc)
{
	(void)proc;
}

/* CSIDs whose low words are the SDA-confirmed slot pairs (and one that is
 * deliberately OUTSIDE the census family 0..3). */
#define CSID_THIS_S2   0x00010002u   /* slot 2 -> high half 0x2040 */
#define CSID_THIS_S3   0x00010003u   /* slot 3 -> high half 0x2060 */
#define CSID_THIS_S5   0x00010005u   /* slot 5 -> INEXPRESSIBLE    */
#define CSID_DIRECTORY 9u            /* some other member; never a local value */

#define HALF_RA6       0x0217u       /* RA6's SDA-matched local half (ACT2) */

/* ---- the capture arm: the seam's post op, capturing the whole post ------ */

#define CAP_MAX 8u
static struct vms_dlm_proxy_post caps[CAP_MAX];
static uint32_t n_caps;

static uint32_t arm_post(void *ctx, const struct vms_dlm_proxy_post *p)
{
	(void)ctx;
	if (p == NULL || p->req_lkid == VMS_DLM_LKID_UNSET)
		return SS__BADPARAM;
	if (n_caps < CAP_MAX)
		caps[n_caps] = *p;
	n_caps++;
	return SS__NORMAL;
}

static uint32_t arm_dir_resolve(void *ctx, uint32_t hash16, uint32_t *out_csid)
{
	(void)ctx;
	(void)hash16;
	*out_csid = CSID_DIRECTORY;
	return SS__NORMAL;
}

static uint32_t arm_dir_generation(void *ctx)
{
	(void)ctx;
	return 1u;
}

static struct vms_dlm_requester_ops eng_ops;

static void engine_up(uint32_t csid)
{
	memset(&eng_ops, 0, sizeof(eng_ops));
	n_caps = 0;
	vms_local_csid = csid;
	if (vms_lock_init() != 0) {
		ct_check(0, "vms_lock_init");
		return;
	}
	eng_ops.post           = arm_post;
	eng_ops.dir_resolve    = arm_dir_resolve;
	eng_ops.dir_generation = arm_dir_generation;
	eng_ops.ctx            = NULL;
	vms_lock_dlm_set_requester_ops(&eng_ops);
}

static void engine_down(void)
{
	vms_lock_dlm_set_requester_ops(NULL);
	vms_lock_cleanup();
}

static void proc_init(struct vms_proc *p)
{
	memset(p, 0, sizeof(*p));
	exec_lock_init(&p->mode_lock);
	exec_lock_init(&p->lock_list_lock);
	exec_list_head_init(&p->locks);
}

/* The directory hash the resource is learned under, exactly as the sibling
 * suites learn it (uic 0, access mode 0 -- the identity this test's processes
 * enqueue at). */
static void wire_learn(const char *resnam)
{
	uint16_t h = 0;
	const char *c;

	for (c = resnam; *c != '\0'; c++)
		h = (uint16_t)((h << 1) ^ (uint8_t)*c);
	(void)vms_lock_dlm_learn_dir_hash(resnam, 0u, 0u, 0u, h);
}

static uint32_t do_enq(struct vms_proc *proc, const char *resnam,
		       uint32_t *lkid_out)
{
	struct vms_enq_args e;

	memset(&e, 0, sizeof(e));
	e.lkmode = LCK_K_EXMODE;
	strscpy(e.resnam, resnam, sizeof(e.resnam));
	wire_learn(resnam);
	vms_ioctl_enq(proc, (unsigned long)(void *)&e);
	if (lkid_out)
		*lkid_out = e.lkid;
	return e.status;
}

int main(void)
{
	struct vms_proc proc;
	uint32_t lkid = 0;

	printf("== 1. THE MINT PATH: live slot + own half, byte-exact ==\n");
	engine_up(CSID_THIS_S2);
	proc_init(&proc);
	proc.vms_pid    = 0xdeadbeefu;   /* substrate junk: NEVER on the wire */
	proc.epid_local = HALF_RA6;
	(void)do_enq(&proc, "$EPIDWIRE1", &lkid);
	ct_check_eq_u32(n_caps, 1u, "the cross-node $ENQ posted exactly once");
	ct_check(n_caps >= 1u, "a post was captured");
	if (n_caps >= 1u) {
		ct_check_eq_u32(caps[0].req_pid, 0x20400217u,
			"req_pid == 0x20400217 -- slot 2 of CSID 0x00010002 + half 0x0217 (RA6's SDA-matched EPID, byte-exact)");
		ct_check_eq_u32(caps[0].req_csid, CSID_THIS_S2,
			"req_csid is still this node's own CSID (the vms-c55 read, unchanged)");
		ct_check(caps[0].req_pid != proc.vms_pid,
			"the process's vms_pid never reaches the wire cell");
	}

	printf("== 2. COMPOSE-AT-USE: the slot is live, never frozen ==\n");
	vms_local_csid = CSID_THIS_S3;   /* the cluster moved this node's slot */
	n_caps = 0;
	(void)do_enq(&proc, "$EPIDWIRE2", &lkid);
	ct_check_eq_u32(n_caps, 1u, "the second $ENQ posted exactly once");
	if (n_caps >= 1u) {
		ct_check_eq_u32(caps[0].req_pid, 0x20600217u,
			"same process, slot moved to 3 -> 0x20600217 (the id followed the LIVE slot)");
		ct_check(caps[0].req_pid != 0x20400217u,
			"the id did NOT stay frozen at the creation-time slot");
	}

	printf("== 3. THE REFUSALS WIRE THROUGH AS ZERO ==\n");
	vms_local_csid = CSID_THIS_S2;
	proc.epid_local = 0u;            /* a PCB the allocator never served */
	n_caps = 0;
	(void)do_enq(&proc, "$EPIDWIRE3", &lkid);
	ct_check_eq_u32(n_caps, 1u, "the no-half $ENQ still posted (the codec is what refuses the frame)");
	if (n_caps >= 1u) {
		ct_check_eq_u32(caps[0].req_pid, VMS_EPID_NONE,
			"no local half -> req_pid 0, the codec's refusal value");
	}
	proc.epid_local = HALF_RA6;
	vms_local_csid = CSID_THIS_S5;   /* slot 5: outside the census family */
	n_caps = 0;
	(void)do_enq(&proc, "$EPIDWIRE4", &lkid);
	ct_check_eq_u32(n_caps, 1u, "the ungrounded-slot $ENQ posted");
	if (n_caps >= 1u) {
		ct_check_eq_u32(caps[0].req_pid, VMS_EPID_NONE,
			"slot 5 -> req_pid 0: inexpressible, refused");
		ct_check(caps[0].req_pid != 0x20000217u,
			"slot 5 NEVER aliases onto slot 0's high half -- no modulo truncation");
	}

	engine_down();
	return ct_summary("test_dlm_epid_wiring");
}