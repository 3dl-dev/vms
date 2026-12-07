/* SPDX-License-Identifier: GPL-2.0 */
/*
 * vms_dlm_epid.h - THE CLUSTER-VISIBLE PROCESS ID (EPID), the value a DLM
 * request carries at body[20:24] (abs 92) until a master names a handle.
 *
 * rd vms-97c9. The ruling (coordinator, 2026-10-15): the executive mints
 * VMS-FORMAT EPIDs, identical on Linux and NetBSD, never a host pid, with the
 * node-identifying bits grounded in the real EPID layout from the captures so
 * each id is cluster-unique across OVMX nodes. This header is that minting,
 * in the one place every builder and every substrate reaches: the FORM the
 * census pins, the refusal policy for what the census does not pin, and the
 * local-half allocator policy. vms_lock.c's dlm_proxy_fill_post() composes
 * the wire cell from a process's local half and the engine's live CSID; both
 * substrates mint the local half at process creation through the same
 * primitives, so the two executives cannot disagree about the form.
 *
 * ---------------------------------------------------------------------------
 * GROUNDING (clean-room, Rule 8 -- census of bytes on the wire, nothing else)
 *
 * Every bit here was COUNTED off what real OpenVMS VAX V7.3 nodes put in this
 * cell, by tools/cluster/dlm_pid_cell_census.py against the committed corpus
 * (tests/lab/captures). That tool's envelope predicate (its line 129) is
 * (v >> 24) == 0x20 && (v & 0xffff) < 0x1000. Re-measured fresh for this
 * header (2026-12-07, corpus as it stands): of 21,269 pid-form op-0x01
 * request cells,
 *
 *   - the HIGH HALF (bits 31..16) takes exactly FOUR values --
 *       0x2000 x8, 0x2020 x4268, 0x2040 x4754, 0x2060 x12239
 *     i.e. 0x2000 | (slot << 5), with slot = (high - 0x2000) >> 5 in 0..3;
 *   - the LOW WORD (bits 15..0) spans 0x0202..0x07cd, 40 distinct values,
 *     never below 0x0200, at most 22 distinct per sender per incarnation;
 *   - ZERO violations of every bit invariant: top byte == 0x20 (bit 29 set,
 *     bits 31..30 and 28..24 clear), bit 23 clear, bits 20..16 clear.
 *
 * WHAT THE SLOT MEANS is already grounded elsewhere, and this header only
 * reads that grounding: the CSID's low half is the coordinator's round-robin
 * CSV slot (Davis, VAXcluster Principles p. 7-25; oracle-proved NOT a
 * function of the SCSSYSTEMID -- rd vms-3a7c / vms-151, see the note on
 * vms_cm_csid_of() in vms_cluster_codec_cm.h). The census confirms the
 * mapping twice against SDA-known CSIDs: aa:00:04:00:01:04 (CSID 00010001)
 * used 0x2020 on 4,219 of its 4,221 requests; aa:00:04:00:02:04
 * (CSID 00010002) used 0x2040 on 427 of 427. And the form is not op-0x01's
 * alone: the RA6 arm named the SAME form in the remaster op-0x14
 * (0x20400217, 0x20400222, SDA-matched 2/2 -- capture
 * vms-50d-ra6-14cells-20261013), which is why the mint lives here, in the
 * executive, and not per-opcode (rd vms-380's builder will read it too).
 *
 * THE CLEAN-ROOM LINE, verbatim from the item: what the wire supports is the
 * OBSERVED RANGE and BIT PATTERN, not the semantics of the fields. This
 * header mints exactly what the census pins -- the four-value high half
 * chosen by this node's live slot, and a low word inside the observed range,
 * cluster-unique -- and INVENTS NOTHING: no sequence/index split inside the
 * low word, no meaning for bits 19..16, no wraparound rule of the real ids.
 * ---------------------------------------------------------------------------
 *
 * WHEN THE SLOT IS READ, AND WHY IT IS NEVER FROZEN. Compose-at-use: the slot
 * is read from the engine's live CSID global (vms_local_csid, which the wire
 * arm syncs from the CLUB -- vms_dlm_master.h) at the moment a frame is
 * built, never cached and never copied at process creation. The corpus shows
 * the slot changing WHOLESALE at a cluster transition with zero interleaving
 * (rd vms-20c's rebuild capture: one sender's cells went 0x2040 -> 0x2060 at
 * the barrier GO and it never re-asserted the old slot again; one MAC, two
 * high halves inside one corpus). The two failure modes are not symmetric: a
 * FROZEN slot the cluster has since reassigned puts ANOTHER node's process id
 * on the wire -- the collision class ovmx-never-crashes-a-peer exists for --
 * while an id that visibly changes across a transition cannot crash a peer.
 *
 * THE SLOT-BOUND POLICY. The census pins the slot family 0..3 (21,269 of
 * 21,269). A slot of 4..7 would keep the top byte 0x20 but lies OUTSIDE the
 * observed family; 8 and above breaks the envelope itself. A live slot
 * outside 0..3 is therefore INEXPRESSIBLE: vms_epid_compose() returns
 * VMS_EPID_NONE and the frame is refused -- the same honest answer cluster
 * genesis gives a CSV slot the wire has not grounded (the negctl case 4 of
 * test_cnxman_genesis_negctl.c: never mint an identity the protocol cannot
 * name). NEVER modulo-4: two nodes would share a high half and a directory
 * could no longer tell their processes apart.
 *
 * THE ZERO CONVENTION. VMS_EPID_NONE (0) is already the codec's refusal
 * value: a request with no process behind it leaves the cell at 0 and the
 * codec refuses the frame (dlm_proxy_fill_post's own discipline), and the
 * census shows a real directory answers a zero cell with body[34] = 0xfe on
 * 12 of 12 -- the last frame before each captured LOCKMGRERR. An EPID that
 * cannot be composed fails in exactly that honest shape; it is never
 * fabricated into something plausible.
 *
 * THE ALLOCATOR POLICY. The local half bumps upward from VMS_EPID_LOCAL_MIN
 * through VMS_EPID_LOCAL_MAX and wraps; every half the caller's taken() says
 * is LIVE is skipped (liveness lives in the substrate's process table and
 * core may not read it -- INV-6 -- so the caller supplies the scan, exactly
 * as assign_vms_pid() scans vms_proc_hash on Linux). Exhaustion -- every half
 * of the 1,484-value range live at once -- is an honest counted refusal,
 * never a reused live id. A half a process EXITS does not hand straight back
 * to the next: the cursor must complete a full pass of the range first. The
 * caller holds the process-table lock across the allocation (the same
 * requirement assign_vms_pid() carries). CONTINUE -- an image activated
 * inside an existing VMS process -- COPIES the parent's half instead of
 * allocating: one VMS process, one cluster-visible id, mirroring the vms_pid
 * share discipline (vms_proc_continue_identity on NetBSD, vms_module.c on
 * Linux). On this substrate pair the host pid never reaches the wire: the
 * NetBSD assignment vms_pid = (uint32_t)pid stays a substrate-local detail
 * and is not what any builder composes with.
 *
 * INCLUDES: vms_wire_types.h only (the sanctioned fixed-width selector; CI
 * gate tools/ci/cluster_core_includes_gate.sh RULE 1/2 -- on the host rung it
 * is plain stdint.h, so the R1 suite builds with no kernel headers).
 */
#ifndef OVMX_VMS_DLM_EPID_H
#define OVMX_VMS_DLM_EPID_H

#include "vms_wire_types.h"

/* The form the census pins, and nothing wider. Bit 29 is the fixed top byte
 * 0x20; the slot occupies bits 22..21 (the family 0..3); the observed high
 * half is VMS_EPID_BASE | (slot << 5) in the top 16 bits, i.e. slot << 21
 * whole; the local half occupies bits 15..0 inside the observed range. */
#define VMS_EPID_BASE        0x20000000u
#define VMS_EPID_SLOT_SHIFT  21u
#define VMS_EPID_SLOT_MAX    3u
#define VMS_EPID_LOCAL_MIN   0x0202u	/* corpus minimum, 21,269 of 21,269 */
#define VMS_EPID_LOCAL_MAX   0x07cdu	/* corpus maximum */
#define VMS_EPID_LOCAL_COUNT (VMS_EPID_LOCAL_MAX - VMS_EPID_LOCAL_MIN + 1u)
#define VMS_EPID_NONE        0u		/* the codec's refusal value */

/* The decode side, for the grounding tools and any reader that must not
 * re-derive the layout: the slot and the local half, losslessly. */
#define VMS_EPID_SLOT_OF(v)  (((v) >> VMS_EPID_SLOT_SHIFT) & VMS_EPID_SLOT_MAX)
#define VMS_EPID_LOCAL_OF(v) ((v) & 0xffffu)

/*
 * COMPOSE the cluster-visible id from a process's local half and this node's
 * LIVE slot (vms_local_csid & 0xffff, read at the moment of the call -- see
 * the header comment on why it is never frozen). Either input outside the
 * census-pinned envelope returns VMS_EPID_NONE: an inexpressible identity is
 * refused, never truncated, wrapped, or dressed up as a neighbour's.
 */
static inline uint32_t vms_epid_compose(uint32_t slot, uint32_t local_half)
{
	if (slot > VMS_EPID_SLOT_MAX)
		return VMS_EPID_NONE;
	if (local_half < VMS_EPID_LOCAL_MIN || local_half > VMS_EPID_LOCAL_MAX)
		return VMS_EPID_NONE;
	return VMS_EPID_BASE | (slot << VMS_EPID_SLOT_SHIFT) | local_half;
}

/*
 * THE LOCAL-HALF ALLOCATOR. One cursor per node (a substrate singleton, held
 * under the process-table lock like the vms_pid counter it sits beside);
 * `taken` reports whether a half is live on THIS node (the substrate's scan
 * of its own process table -- core cannot reach that table, INV-6). Returns
 * the next unlive half, or VMS_EPID_NONE when every half of the range is
 * live: a counted refusal, never the reuse of a live id.
 */
typedef int (*vms_epid_taken_fn)(void *ctx, uint32_t local_half);

struct vms_epid_cursor {
	uint32_t next;		/* 0 = untouched; 0 is never a valid half */
};

static inline void vms_epid_cursor_init(struct vms_epid_cursor *c)
{
	c->next = 0;
}

static inline uint32_t vms_epid_local_alloc(struct vms_epid_cursor *c,
					    vms_epid_taken_fn taken, void *ctx)
{
	uint32_t half, attempts;

	if (c->next < VMS_EPID_LOCAL_MIN)
		c->next = VMS_EPID_LOCAL_MIN;
	for (attempts = 0; attempts < VMS_EPID_LOCAL_COUNT; attempts++) {
		if (c->next > VMS_EPID_LOCAL_MAX)
			c->next = VMS_EPID_LOCAL_MIN;
		half = c->next++;
		if (!taken(ctx, half))
			return half;
	}
	return VMS_EPID_NONE;
}

#endif /* OVMX_VMS_DLM_EPID_H */