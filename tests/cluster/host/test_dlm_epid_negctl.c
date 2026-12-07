/* SPDX-License-Identifier: GPL-2.0 */
/*
 * test_dlm_epid_negctl.c - the HONEST-REFUSAL negative control for the
 * cluster-visible EPID (test-ladder rung R1; rd vms-97c9).
 *
 * THIS IS THE TEETH. The EPID is a value that travels to a REAL VMS lock
 * manager on every cross-node request, and the class of bug this suite guards
 * is the one ovmx-never-crashes-a-peer exists for: an identity the executive
 * MINTS that a real node cannot honour. Two real-VAX bugchecks sit behind this
 * rule (minted port-buffer names, a misplaced Con.ID -- both "placeholder
 * that reads like data"), and a third failure mode is structural: an id that
 * aliases ANOTHER node's process is a collision waiting to corrupt a stranger's
 * lock state. The controls:
 *
 *   1. BELOW THE ENVELOPE. A half under the corpus minimum (0x0202) is
 *      refused -- 0x0000, 0x0001, 0x01ff, 0x0201. The census never saw one;
 *      minting one is inventing form.
 *   2. ABOVE THE ENVELOPE. A half over the corpus maximum (0x07cd) is
 *      refused -- 0x07ce, 0x0800, 0x0fff, 0xffff. Note 0x0fff passes the
 *      tool's raw (< 0x1000) bound but was NEVER observed: the observed family
 *      is what OVMX may mint, not the widest bound a predicate allows.
 *   3. THE INEXPRESSIBLE SLOT. A live CSID slot outside the census family
 *      0..3 is refused -- 4..7 (outside the observed family even though the
 *      top byte would survive) and 8+ (breaks the envelope itself). And the
 *      refusal is a REFUSAL, never a modulo: compose(half, 4) must NOT equal
 *      compose(half, 0) -- truncating would put two nodes' processes under one
 *      high half, which is the aliasing collision, not a smaller problem.
 *   4. REFUSAL STABILITY. A refusal erodes nothing: a thousand refusals in a
 *      row against an all-live set are a thousand refusals -- the cursor state
 *      under refusal mints nothing and accumulates nothing toward one (the
 *      genesis control's repetition rule, applied here).
 *   5. THE ENVELOPE IS THE CLASSIFIER'S OWN. Every id this header mints that
 *      is not the refusal value satisfies the census tool's own pid-shaped
 *      predicate (dlm_pid_cell_census.py line 129: top byte 0x20, low word
 *      < 0x1000) -- swept over the whole family, so what OVMX puts on the wire
 *      is what a real directory's classifier recognises, by the same test the
 *      corpus was measured with.
 *
 * The positive form claims live in the sibling suite (test_dlm_epid.c).
 */
#include <stdio.h>
#include <string.h>

#include "cluster_test.h"
#include "vms_dlm_epid.h"

/* The all-live set: nothing may ever be minted from it. */
static int taken_all(void *ctx, uint32_t half)
{
	(void)ctx;
	(void)half;
	return 1;
}

int main(void)
{
	uint32_t slot, half, v;
	unsigned long below, above, slot_viol, alias_viol, stab_viol, env_viol;

	printf("== 1. BELOW THE ENVELOPE: refused, never minted ==\n");
	below = 0;
	{
		static const uint32_t lows[] = { 0x0000u, 0x0001u, 0x01ffu, 0x0201u };
		unsigned i;
		for (i = 0; i < sizeof(lows) / sizeof(lows[0]); i++) {
			for (slot = 0; slot <= VMS_EPID_SLOT_MAX; slot++) {
				if (vms_epid_compose(slot, lows[i]) != VMS_EPID_NONE)
					below++;
			}
		}
	}
	ct_check(below == 0, "halfs under the corpus minimum (0x0000/0x0001/0x01ff/0x0201) refuse on every slot");

	printf("== 2. ABOVE THE ENVELOPE: refused, even inside the raw predicate ==\n");
	above = 0;
	{
		static const uint32_t highs[] = { 0x07ceu, 0x0800u, 0x0fffu, 0xffffu };
		unsigned i;
		for (i = 0; i < sizeof(highs) / sizeof(highs[0]); i++) {
			for (slot = 0; slot <= VMS_EPID_SLOT_MAX; slot++) {
				if (vms_epid_compose(slot, highs[i]) != VMS_EPID_NONE)
					above++;
			}
		}
	}
	ct_check(above == 0, "halfs over the corpus maximum (0x07ce/0x0800/0x0fff/0xffff) refuse -- 0x0fff included: unobserved is un-mintable");

	printf("== 3. THE INEXPRESSIBLE SLOT: refused, never aliased ==\n");
	slot_viol = alias_viol = 0;
	for (slot = 4; slot <= 8; slot++) {
		for (half = VMS_EPID_LOCAL_MIN; half <= VMS_EPID_LOCAL_MAX; half += 997) {
			if (vms_epid_compose(slot, half) != VMS_EPID_NONE)
				slot_viol++;
		}
	}
	/* THE MODULO CONTROL: truncating slot 4 onto the 0..3 family would put
	 * two nodes' processes under one high half. The answer must be the
	 * refusal -- and the refusal must never equal the slot-0 id. */
	for (half = VMS_EPID_LOCAL_MIN; half <= VMS_EPID_LOCAL_MAX; half++) {
		v = vms_epid_compose(4, half);
		if (v != VMS_EPID_NONE || v == vms_epid_compose(0, half))
			alias_viol++;
	}
	ct_check(slot_viol == 0, "slots 4..8 refuse on legal halfs -- outside the observed family, no id is minted");
	ct_check(alias_viol == 0, "slot 4 NEVER aliases onto slot 0's high half (no modulo truncation), swept whole");

	printf("== 4. REFUSAL STABILITY: a refusal erodes nothing ==\n");
	stab_viol = 0;
	{
		struct vms_epid_cursor cur;
		uint32_t got;
		int i;
		vms_epid_cursor_init(&cur);
		for (i = 0; i < 1000; i++) {
			got = vms_epid_local_alloc(&cur, taken_all, NULL);
			if (got != VMS_EPID_NONE)
				stab_viol++;
		}
	}
	ct_check(stab_viol == 0, "1000 refusals in a row against an all-live set: all refusals, cursor state mints nothing");

	printf("== 5. THE ENVELOPE IS THE CLASSIFIER'S OWN ==\n");
	env_viol = 0;
	for (slot = 0; slot <= VMS_EPID_SLOT_MAX; slot++) {
		for (half = VMS_EPID_LOCAL_MIN; half <= VMS_EPID_LOCAL_MAX; half++) {
			v = vms_epid_compose(slot, half);
			/* dlm_pid_cell_census.py:129 -- the corpus tool's own
			 * pid-shaped predicate, verbatim. */
			if (!((v >> 24) == 0x20u && (v & 0xffffu) < 0x1000u))
				env_viol++;
		}
	}
	ct_check(env_viol == 0, "every minted id satisfies the census tool's pid-shaped predicate (5,936 cells swept)");

	return ct_summary("test_dlm_epid_negctl");
}