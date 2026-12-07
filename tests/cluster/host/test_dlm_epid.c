/* SPDX-License-Identifier: GPL-2.0 */
/*
 * test_dlm_epid.c - the cluster-visible EPID, the POSITIVE half (test-ladder
 * rung R1; rd vms-97c9).
 *
 * WHAT THIS PROVES. Every bit the executive mints into the DLM request cell
 * body[20:24] is the bit pattern real OpenVMS VAX V7.3 nodes put there, as
 * counted fresh off the committed corpus (tools/cluster/dlm_pid_cell_census.py;
 * 21,269 pid-form op-0x01 cells at the 2026-12-07 re-measurement, zero
 * invariant violations). Four claims:
 *
 *   1. THE FORM. compose(slot, half) == 0x20000000 | (slot << 21) | half for
 *      every slot 0..3 and every half in the observed range 0x0202..0x07cd --
 *      swept in full (5,936 cells) against every census invariant: top byte
 *      0x20, bit 29 set, bit 23 and bits 20..16 clear, low word inside the
 *      observed range, and the decode extractors lossless.
 *   2. THE ANCHORS. The four high halves the corpus shows are exactly the four
 *      this composer produces from slots 0..3, and two EPIDs measured on real
 *      hardware by a DIFFERENT lane are reproduced byte-exact: the RA6 arm's
 *      SDA-matched op-0x14 values 0x20400217 and 0x20400222 (same form, same
 *      low-word range -- the corroboration rd vms-97c9 cites), and the corpus
 *      minimum low word 0x0202 on CSID-known slot 1.
 *   3. CLUSTER UNIQUENESS. For one half, the four slot-ids differ in EXACTLY
 *      the node bits (the XOR identity), the extractors recover (slot, half)
 *      losslessly for every cell, and no valid compose is ever 0 -- together
 *      those make the (slot, half) -> id map injective, which is what
 *      "cluster-unique across OVMX nodes" means in bits.
 *   4. THE ALLOCATOR POLICY. Bump from 0x0202 through 0x07cd skipping every
 *      live half the caller's taken() marks; a half a process EXITED does not
 *      hand straight back (it sits below the cursor -- the wrap case proves
 *      its earliest reappearance is exactly one full pass later); and when
 *      every half of the range is live the allocator refuses with
 *      VMS_EPID_NONE, repeatably, never reusing a live id.
 *
 * The refusals are the sibling suite (test_dlm_epid_negctl.c): the envelope
 * edges, the inexpressible-slot policy, and the stability of a refusal.
 * Both-substrates-identical is structural (one header, one policy, called by
 * both process-creation paths) and is proved at the wiring layer when the
 * substrates compose the wire cell from it; the fire proof (a real V7.3
 * directory answering with no 0xfe and no bugcheck) is the item's closing
 * evidence, recorded on rd vms-97c9.
 */
#include <stdio.h>
#include <string.h>

#include "cluster_test.h"
#include "vms_dlm_epid.h"

/* A live-set simulator for the allocator: which halves this node holds. */
static uint8_t live[VMS_EPID_LOCAL_COUNT];

static int taken_fn(void *ctx, uint32_t half)
{
	(void)ctx;
	return live[half - VMS_EPID_LOCAL_MIN] != 0;
}

static void live_set(uint32_t half)   { live[half - VMS_EPID_LOCAL_MIN] = 1; }
static void live_clear(uint32_t half) { live[half - VMS_EPID_LOCAL_MIN] = 0; }
static void live_all(int on)
{
	uint32_t h;
	for (h = VMS_EPID_LOCAL_MIN; h <= VMS_EPID_LOCAL_MAX; h++)
		live[h - VMS_EPID_LOCAL_MIN] = (uint8_t)on;
}

int main(void)
{
	uint32_t slot, half, v, base;
	unsigned long form_viol, inv_top, inv_29, inv_23, inv_1620, inv_range;
	unsigned long extract_viol, xor_viol, nonzero_viol;

	printf("== 1. THE FORM: full sweep, half 0x0202..0x07cd x slot 0..3 ==\n");
	form_viol = inv_top = inv_29 = inv_23 = inv_1620 = inv_range = 0;
	extract_viol = xor_viol = nonzero_viol = 0;
	for (half = VMS_EPID_LOCAL_MIN; half <= VMS_EPID_LOCAL_MAX; half++) {
		base = 0;
		for (slot = 0; slot <= VMS_EPID_SLOT_MAX; slot++) {
			v = vms_epid_compose(slot, half);
			if (v != (VMS_EPID_BASE | (slot << VMS_EPID_SLOT_SHIFT) | half))
				form_viol++;
			if ((v >> 24) != 0x20u)
				inv_top++;
			if (!(v & 0x20000000u))
				inv_29++;
			if ((v >> 23) & 1u)
				inv_23++;
			if ((v >> 16) & 0x1fu)
				inv_1620++;
			if (VMS_EPID_LOCAL_OF(v) < VMS_EPID_LOCAL_MIN ||
			    VMS_EPID_LOCAL_OF(v) > VMS_EPID_LOCAL_MAX)
				inv_range++;
			if (VMS_EPID_SLOT_OF(v) != slot || VMS_EPID_LOCAL_OF(v) != half)
				extract_viol++;
			if (v == VMS_EPID_NONE)
				nonzero_viol++;
			/* THE XOR IDENTITY: within one half, any two slots' ids
			 * differ in EXACTLY the node bits -- the halves are the
			 * same and nothing else moves. Checked against slot 0. */
			if (slot == 0) {
				base = v;
			} else if ((base ^ v) != (slot << VMS_EPID_SLOT_SHIFT)) {
				xor_viol++;
			}
		}
	}
	ct_check(form_viol == 0,  "compose == 0x20000000|(slot<<21)|half over all 5,936 corpus-form cells");
	ct_check(inv_top == 0,    "census invariant: top byte == 0x20, every cell");
	ct_check(inv_29 == 0,     "census invariant: bit 29 set, every cell");
	ct_check(inv_23 == 0,     "census invariant: bit 23 clear, every cell");
	ct_check(inv_1620 == 0,   "census invariant: bits 20..16 clear, every cell");
	ct_check(inv_range == 0,  "census invariant: low word inside 0x0202..0x07cd, every cell");
	ct_check(extract_viol == 0, "decode extractors lossless (slot and half), every cell");
	ct_check(nonzero_viol == 0, "no valid compose is ever VMS_EPID_NONE (0)");
	ct_check(xor_viol == 0,   "within a half, slots differ in EXACTLY the node bits (injective map)");

	printf("== 2. THE ANCHORS: corpus high halves + real-hardware EPIDs ==\n");
	ct_check_eq_u32(vms_epid_compose(0, VMS_EPID_LOCAL_MIN) >> 16, 0x2000u, "slot 0 -> high half 0x2000 (corpus: x8)");
	ct_check_eq_u32(vms_epid_compose(1, VMS_EPID_LOCAL_MIN) >> 16, 0x2020u, "slot 1 -> high half 0x2020 (corpus: x4268; CSID 00010001)");
	ct_check_eq_u32(vms_epid_compose(2, VMS_EPID_LOCAL_MIN) >> 16, 0x2040u, "slot 2 -> high half 0x2040 (corpus: x4754; CSID 00010002)");
	ct_check_eq_u32(vms_epid_compose(3, VMS_EPID_LOCAL_MIN) >> 16, 0x2060u, "slot 3 -> high half 0x2060 (corpus: x12239)");
	/* The RA6 op-0x14 EPIDs, SDA-matched on real VAX hardware
	 * (capture vms-50d-ra6-14cells-20261013): the same form a different
	 * lane measured on a different opcode. Byte-exact. */
	ct_check_eq_u32(vms_epid_compose(2, 0x0217), 0x20400217u, "RA6 ACT2 EPID 0x20400217 reproduced byte-exact");
	ct_check_eq_u32(vms_epid_compose(2, 0x0222), 0x20400222u, "RA6 BCT4 EPID 0x20400222 reproduced byte-exact");
	ct_check_eq_u32(vms_epid_compose(1, 0x0202), 0x20200202u, "corpus minimum low word on CSID-known slot 1");

	printf("== 3. THE ALLOCATOR: bump, skip-live, full-pass reuse, refusal ==\n");
	{
		struct vms_epid_cursor cur;
		uint32_t got, first, last;
		unsigned long seq_viol, skip_viol, reuse_viol, wrap_viol, refuse_viol;

		/* Bump order from a fresh cursor. */
		live_all(0);
		vms_epid_cursor_init(&cur);
		seq_viol = 0;
		got = vms_epid_local_alloc(&cur, taken_fn, NULL);
		first = got;
		for (half = 1; half < VMS_EPID_LOCAL_COUNT; half++) {
			got = vms_epid_local_alloc(&cur, taken_fn, NULL);
			if (got != VMS_EPID_LOCAL_MIN + half)
				seq_viol++;
		}
		last = got;
		if (first != VMS_EPID_LOCAL_MIN || last != VMS_EPID_LOCAL_MAX)
			seq_viol++;
		ct_check(seq_viol == 0, "fresh cursor walks 0x0202..0x07cd in order");

		/* Skips what taken() says is live. */
		live_all(0);
		live_set(VMS_EPID_LOCAL_MIN);
		live_set(VMS_EPID_LOCAL_MIN + 1);
		vms_epid_cursor_init(&cur);
		skip_viol = 0;
		got = vms_epid_local_alloc(&cur, taken_fn, NULL);
		if (got != VMS_EPID_LOCAL_MIN + 2) skip_viol++;
		got = vms_epid_local_alloc(&cur, taken_fn, NULL);
		if (got != VMS_EPID_LOCAL_MIN + 3) skip_viol++;
		ct_check(skip_viol == 0, "alloc skips every half taken() reports live");

		/* An EXITED process's half does not hand straight back: the
		 * cursor has passed it, so its earliest reappearance is one
		 * full pass later. */
		live_all(0);
		vms_epid_cursor_init(&cur);
		reuse_viol = 0;
		got = vms_epid_local_alloc(&cur, taken_fn, NULL); /* 0x0202 */
		live_set(got);
		got = vms_epid_local_alloc(&cur, taken_fn, NULL); /* 0x0203 */
		live_set(got);
		live_clear(got);                                  /* it exited */
		got = vms_epid_local_alloc(&cur, taken_fn, NULL);
		if (got == VMS_EPID_LOCAL_MIN + 1) reuse_viol++;  /* straight back */
		if (got != VMS_EPID_LOCAL_MIN + 2) reuse_viol++;
		/* Everything live now except the minimum; one more alloc scans
		 * the tail, wraps, and re-mints the MINIMUM -- and the next one
		 * the exited half 0x0203, exactly one full pass later. */
		live_all(1);
		live_clear(VMS_EPID_LOCAL_MIN);
		live_set(VMS_EPID_LOCAL_MIN + 1);  /* still "live": tests the skip during wrap */
		got = vms_epid_local_alloc(&cur, taken_fn, NULL);
		if (got != VMS_EPID_LOCAL_MIN) reuse_viol++;
		live_clear(VMS_EPID_LOCAL_MIN + 1);               /* it exited too */
		got = vms_epid_local_alloc(&cur, taken_fn, NULL);
		if (got != VMS_EPID_LOCAL_MIN + 1) reuse_viol++;  /* NOT straight back -- one pass later */
		ct_check(reuse_viol == 0, "an exited half reappears only after a full pass, at its position");

		/* Wrap: after MAX the cursor returns to the minimum. */
		live_all(0);
		vms_epid_cursor_init(&cur);
		wrap_viol = 0;
		for (half = 0; half < VMS_EPID_LOCAL_COUNT; half++)
			(void)vms_epid_local_alloc(&cur, taken_fn, NULL);
		got = vms_epid_local_alloc(&cur, taken_fn, NULL);
		if (got != VMS_EPID_LOCAL_MIN) wrap_viol++;
		ct_check(wrap_viol == 0, "after the full range the wrap re-mints the minimum");

		/* Exhaustion: every half live -> counted refusal, repeatably,
		 * never a live id. */
		live_all(1);
		vms_epid_cursor_init(&cur);
		refuse_viol = 0;
		for (half = 0; half < 3; half++) {
			got = vms_epid_local_alloc(&cur, taken_fn, NULL);
			if (got != VMS_EPID_NONE) {
				refuse_viol++;
				if (!live[got - VMS_EPID_LOCAL_MIN])
					refuse_viol++;
			}
		}
		ct_check(refuse_viol == 0, "all-live range refuses with NONE, repeatably, never a live id");
	}

	printf("== 4. THE CONVENTIONS ==\n");
	ct_check_eq_u32(VMS_EPID_NONE, 0u, "VMS_EPID_NONE is the codec's zero-refusal value");
	ct_check_eq_u32(VMS_EPID_LOCAL_COUNT, 0x07cdu - 0x0202u + 1u, "the range holds 1,484 halves (0x0202..0x07cd)");

	return ct_summary("test_dlm_epid");
}