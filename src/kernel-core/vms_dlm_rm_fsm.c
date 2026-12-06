// SPDX-License-Identifier: GPL-2.0
/*
 * vms_dlm_rm_fsm.c - THE NEW MASTER'S SIDE OF A LOCK-TREE REMASTER, as a table
 * (rd vms-ed5). The contract, the measured sequence, rules W1/W2 and the INV-6
 * argument are in vms_dlm_rm_fsm.h; this file is the machine.
 *
 * PURE on exactly the terms vms_dlm_scs_fsm.c is: no global, no clock, no
 * allocation, no substrate idiom, and the lock engine reached only through the
 * injected ops. Every cat-0x02 byte goes through the FC-P4.5 codec.
 *
 * INCLUDES: kernel-core headers only (CI gate
 * tools/ci/cluster_core_includes_gate.sh).
 */

#include "vms_dlm_rm_fsm.h"
#include "vms_dlm_hash.h"     /* the PROVEN name-hash derivation (rd vms-5b7b) */

/*
 * THE HASH CELL OF A FRAME THIS NODE EMITS IS NEVER AN UNGROUNDED ZERO.
 *
 * A real end-of-records (op-0x13) always carries the tree root's directory
 * hash at body[128:132] -- the vms-083 reference ends f5571/f5572/f7341 all
 * do, including the DIRECTORY NODE's own zero-holdings end (f5572) -- and
 * every real op-0x14 held announcement carries it too (68 of 68). The
 * cluster-lane fire ci6evac-20261206 (rd vms-5b7b) proved the negative the
 * hard way: an OVMX end for names this executive does not hold went out with
 * the hash cell ZERO -- vms_lock_dlm_dir_hash_of reads only what this node
 * HOLDS -- and the real V7.3 new master, mid-way through its owed-end
 * bookkeeping for the hand-over, bugchecked LOCKMGRERR ~20us after the
 * second one. Zero is a shape no real frame ever carries.
 *
 * So the cell is: the value the engine HOLDS (ops->dir_hash), else the PROVEN
 * derivation (vms_dlm_name_hash_proven -- the one entry point frame-building
 * may use; tools/ci/cluster_dlm_hash_gate.sh enforces it), else NOTHING is
 * sent and the withholding is counted (hash_ungrounded). Never extrapolated,
 * never zero: outside the proven coverage an ungroundable frame stalls the
 * tree honestly instead of crashing the peer.
 */
static int rm_frame_hash(struct vms_dlm_rm *f, const char *nm,
			 uint32_t name_len, uint16_t group, uint8_t mode,
			 uint32_t *out)
{
	uint32_t hash = 0u;

	if (f->ops->dir_hash(f->ops->ctx, nm, name_len, group, mode, &hash)) {
		*out = hash;
		return 1;
	}
	if (vms_dlm_name_hash_proven(group, mode, (const uint8_t *)nm,
				     name_len, out) == VMS_DLM_HASH_OK)
		return 1;
	return 0;
}

/* ==========================================================================
 * 0. Byte-wise zero. This TU calls no library and no seam primitive -- the
 * substrate spells memset differently and a pure TU must build on the host too
 * (the same note vms_cnxman_csb.c's csb_bzero carries). Nothing here clears
 * more than one tree slot.
 * ========================================================================== */
static void rm_bzero(void *p, uint32_t n)
{
	uint8_t *b = (uint8_t *)p;
	uint32_t i;

	for (i = 0u; i < n; i++)
		b[i] = 0u;
}

/* ==========================================================================
 * 1. Small reads of the machine's own state
 * ========================================================================== */

/* Are all the doors there? A missing one makes every step REFUSED -- the
 * honest floor for a node that cannot reach its engine. */
static int rm_ops_ok(const struct vms_dlm_rm *f)
{
	const struct vms_dlm_rm_ops *o;

	if (f == (const struct vms_dlm_rm *)0)
		return 0;
	o = f->ops;
	return o != (const struct vms_dlm_rm_ops *)0 &&
	       o->other_members != 0 && o->adopt_open != 0 &&
	       o->adopt_lock != 0 && o->adopt_end != 0 && o->adopt_abort != 0 &&
	       o->adopt_tree_of_lkid != 0 && o->adopt_reported != 0 &&
	       o->name_mastered_here != 0 && o->dir_hash != 0 &&
	       o->dir_node != 0 && o->stage_reply != 0 && o->send != 0 &&
	       o->residue_fill != 0 && o->adopt_valblk != 0 && o->log != 0;
}

static void rm_say(const struct vms_dlm_rm *f, const char *msg)
{
	if (f != (const struct vms_dlm_rm *)0 &&
	    f->ops != (const struct vms_dlm_rm_ops *)0 && f->ops->log != 0)
		f->ops->log(f->ops->ctx, msg);
}

/* Do two resource identities name the same resource? Group, access mode and
 * the name bytes -- the full identity, because "which resource of that name"
 * has no honest default (rd vms-b5b0). */
static int rm_ident_eq(const struct vms_dlm_res_ident *a,
		       const struct vms_dlm_res_ident *b)
{
	uint32_t i;

	if (a->group != b->group || a->mode != b->mode ||
	    a->name_len != b->name_len)
		return 0;
	for (i = 0u; i < a->name_len; i++) {
		if (a->name[i] != b->name[i])
			return 0;
	}
	return 1;
}

/* The identity, as the engine is asked about it: a C string plus group/mode. */
static void rm_ident_to_name(const struct vms_dlm_res_ident *id, char *out,
			     uint32_t cap)
{
	uint32_t n = id->name_len;
	uint32_t i;

	if (cap == 0u)
		return;
	if (n > cap - 1u)
		n = cap - 1u;
	for (i = 0u; i < n; i++)
		out[i] = (char)id->name[i];
	out[n] = '\0';
}

static struct vms_dlm_rm_tree *rm_slot_of(struct vms_dlm_rm *f,
					  const struct vms_dlm_res_ident *id,
					  uint8_t state)
{
	uint32_t i;

	for (i = 0u; i < VMS_DLM_RM_TREES; i++) {
		if (f->tree[i].state == state &&
		    rm_ident_eq(&f->tree[i].id, id))
			return &f->tree[i];
	}
	return (struct vms_dlm_rm_tree *)0;
}

/* The slot for this identity in ANY non-free state. */
static struct vms_dlm_rm_tree *rm_slot_any(struct vms_dlm_rm *f,
					   const struct vms_dlm_res_ident *id)
{
	struct vms_dlm_rm_tree *t = rm_slot_of(f, id, VMS_DLM_RM_ST_OPEN);

	return t != (struct vms_dlm_rm_tree *)0 ?
		t : rm_slot_of(f, id, VMS_DLM_RM_ST_HELD);
}

/*
 * A SLOT TO OPEN A TREE IN.
 *
 *   1. THE SLOT THAT ALREADY NAMES THIS TREE, if it is HELD. A fresh 0x0e for a
 *      tree this node already holds is that tree MOVING AWAY AND COMING BACK,
 *      and it must reuse that slot: two slots naming one identity would make
 *      the op-0x0f role readback (vms_dlm_rm_is_new_master) answer off whichever
 *      one it reached first, and answering "I am not the new master" for a tree
 *      that IS open here is a wrong answer on the wire.
 *   2. a FREE slot.
 *   3. failing that, any HELD one -- a tree whose 0x14s have gone out has
 *      nothing outstanding, so reusing its slot loses only the ability to
 *      recognise a late answer to it (counted as an unmatched reply, never as
 *      an answer).
 *
 * A slot in OPEN state is never taken: that tree's holders are still sending
 * records.
 */
static struct vms_dlm_rm_tree *rm_slot_free(struct vms_dlm_rm *f,
					    const struct vms_dlm_res_ident *id)
{
	struct vms_dlm_rm_tree *t = rm_slot_of(f, id, VMS_DLM_RM_ST_HELD);
	uint32_t i;

	if (t != (struct vms_dlm_rm_tree *)0)
		return t;
	for (i = 0u; i < VMS_DLM_RM_TREES; i++) {
		if (f->tree[i].state == VMS_DLM_RM_ST_FREE)
			return &f->tree[i];
	}
	for (i = 0u; i < VMS_DLM_RM_TREES; i++) {
		if (f->tree[i].state == VMS_DLM_RM_ST_HELD)
			return &f->tree[i];
	}
	return (struct vms_dlm_rm_tree *)0;
}

/* ==========================================================================
 * 2. The owed set -- who still has an end-of-records to send (rule W1/W2)
 * ========================================================================== */

/*
 * THE CLUB: the SELECTED members other than this node (p. 7-49), as the
 * connection manager holds them. Returns the count, or 0 when this node cannot
 * ENUMERATE its own cluster -- no member at all, or more than this file can
 * name. The owed set is no longer the whole club (rd vms-083), but the club is
 * still what says whether a system is a member at all, so a cluster this node
 * cannot enumerate is one where rule W1 cannot be honoured.
 */
static uint32_t rm_club(struct vms_dlm_rm *f, uint32_t *csids)
{
	uint32_t n = f->ops->other_members(f->ops->ctx, csids,
					   VMS_DLM_RM_MEMBERS);

	return (n == 0u || n > VMS_DLM_RM_MEMBERS) ? 0u : n;
}

/* Is `csid` a SELECTED member of this cluster other than this node? */
static int rm_is_member(struct vms_dlm_rm *f, uint32_t csid)
{
	uint32_t csids[VMS_DLM_RM_MEMBERS];
	uint32_t n = csid != 0u ? rm_club(f, csids) : 0u;
	uint32_t i;

	for (i = 0u; i < n; i++) {
		if (csids[i] == csid)
			return 1;
	}
	return 0;
}

/*
 * ADD one member to this tree's owed set. Idempotent: a member already in it
 * stays as it is, reported or not. Returns 1 when the set now contains `csid`,
 * 0 when it could not (unaddressable, or wider than the set).
 */
static int rm_owed_add(struct vms_dlm_rm *f, struct vms_dlm_rm_tree *t,
		       uint32_t csid)
{
	uint32_t i;

	if (csid == 0u)
		return 0;
	for (i = 0u; i < t->n_owed; i++) {
		if (t->owed[i] == csid)
			return 1;
	}
	if (t->n_owed >= VMS_DLM_RM_MEMBERS) {
		f->owed_overflow++;
		return 0;
	}
	t->owed[t->n_owed] = csid;
	t->done[t->n_owed] = VMS_DLM_RM_OWED_WAITING;
	t->n_owed++;
	return 1;
}

/*
 * THE TREE'S DIRECTORY NODE, or nothing. Two executive reads behind one door
 * (vms_dlm_rm_fsm.h): the hash this engine HOLDS for the root name, resolved
 * through the connection manager's own weight vector. `*out` is written only
 * when the answer is a member other than this node.
 */
static int rm_dir_member(struct vms_dlm_rm *f, const struct vms_dlm_rm_tree *t,
			 uint32_t *out)
{
	char nm[VMS_DLM_NAME_MAX + 1u];
	uint32_t csid = 0u;

	/* The COUNT comes off the identity, never from the C string: a VMS
	 * resource name may contain NULs of its own (rd vms-326). */
	rm_ident_to_name(&t->id, nm, (uint32_t)sizeof(nm));
	if (!f->ops->dir_node(f->ops->ctx, nm, t->id.name_len,
			      t->id.group, t->id.mode, &csid))
		return 0;
	if (csid == 0u)            /* this node is the directory itself */
		return 0;
	if (!rm_is_member(f, csid))
		return 0;
	*out = csid;
	return 1;
}

/*
 * SEED the owed set from EXECUTIVE STATE, not from the club wholesale
 * (rd vms-083's driven arm; the reasoning and the four runs are in
 * vms_dlm_rm_fsm.h). Two systems at open time: the OLD MASTER, which the 0x0e
 * came from, and the tree's DIRECTORY NODE when this node can name it. A
 * holder joins the set when its own 0x12 record is adopted.
 *
 * Returns 0 when the set names at least the old master. Non-zero means this
 * node cannot address the system handing it the tree, or cannot enumerate its
 * own cluster at all -- and then the tree is refused rather than half-waited
 * for, because a sender this node cannot recognise is one it cannot ack.
 */
static int rm_owed_seed(struct vms_dlm_rm *f, struct vms_dlm_rm_tree *t)
{
	uint32_t csids[VMS_DLM_RM_MEMBERS];
	uint32_t dir = 0u;

	t->n_owed = 0u;
	t->n_done = 0u;
	if (rm_club(f, csids) == 0u)
		return -1;
	if (!rm_owed_add(f, t, t->tree.old_master_csid))
		return -1;
	if (rm_dir_member(f, t, &dir)) {
		if (!rm_owed_add(f, t, dir))
			return -1;
		f->owed_dir_named++;
	} else {
		f->owed_dir_unknown++;
	}
	return 0;
}

/* Mark `csid` as having sent its end-of-records. Returns 1 when it was owed
 * one and had not sent it, 0 otherwise (an unexpected or repeated 0x13). */
static int rm_owed_mark(struct vms_dlm_rm_tree *t, uint32_t csid)
{
	uint32_t i;

	for (i = 0u; i < t->n_owed; i++) {
		if (t->owed[i] != csid || t->done[i])
			continue;
		t->done[i] = VMS_DLM_RM_OWED_REPORTED;
		t->n_done++;
		return 1;
	}
	return 0;
}

/* Every member this tree was waiting for has either reported or left. */
static int rm_owed_complete(const struct vms_dlm_rm_tree *t)
{
	return t->n_owed != 0u && t->n_done == t->n_owed;
}

/* Is `csid` in this tree's owed set at all? (Who may be sent an op-0x14.) */
static int rm_owed_has(const struct vms_dlm_rm_tree *t, uint32_t csid)
{
	uint32_t i;

	for (i = 0u; i < t->n_owed; i++) {
		if (t->owed[i] == csid)
			return 1;
	}
	return 0;
}

/*
 * A DEPARTED member stops being waited for -- it will not be sending an
 * end-of-records -- and stops being a recipient, but it is NOT removed from the
 * set: `owed` is the membership the CLUB named when the tree was handed over,
 * and that record is what makes "this tree was announced to everyone who
 * reported, and to nobody else" checkable afterwards. Returns 1 only when the
 * member really was still owing one.
 */
static int rm_owed_strike(struct vms_dlm_rm_tree *t, uint32_t csid)
{
	uint32_t i;

	for (i = 0u; i < t->n_owed; i++) {
		if (t->owed[i] != csid || t->done[i])
			continue;
		t->done[i] = VMS_DLM_RM_OWED_DEPARTED;
		t->n_done++;
		return 1;
	}
	return 0;
}

/* ==========================================================================
 * 3. The two answers this node stages, both built by the codec
 * ========================================================================== */

/* RULE 1's 82/15 echo. `new_master` is a ROLE and only an op-0x0f answer uses
 * it; the caller passes 1 only when this node really holds an open remaster
 * for that tree. */
static int rm_stage_ack(struct vms_dlm_rm *f, const uint8_t *body,
			uint32_t len, int new_master)
{
	if (vms_dlm_rm_ack_build(body, len, new_master, f->txframe,
				 (uint32_t)sizeof(f->txframe),
				 (uint32_t *)0) != VMS_CODEC_OK) {
		f->codec_failures++;
		return -1;
	}
	if (f->ops->stage_reply(f->ops->ctx, f->txframe + VMS_OFF_SYSAP_BODY,
				VMS_CM_BODY_LEN) != 0)
		return -1;
	f->acks_sent++;
	return 0;
}

/* RULE 2's 82/01 grant. Every field comes out of `res` -- the engine's
 * read-back of the LKB and RSB it just created. */
static int rm_stage_lock_answer(struct vms_dlm_rm *f, const uint8_t *body,
				uint32_t len,
				const struct vms_dlm_adopt_lock_result *res)
{
	struct vms_dlm_rm_lock_answer a;
	uint32_t i;

	rm_bzero(&a, (uint32_t)sizeof(a));
	a.master_lkid = res->master_lkid;
	a.valblk_present = res->valblk_present;
	a.valblk_seq = res->valblk_seq;
	for (i = 0u; i < VMS_DLM_VALBLK_WIRE_LEN; i++)
		a.valblk[i] = res->valblk[i];
	if (vms_dlm_rm_lock_answer_build(body, len, &a, f->txframe,
					 (uint32_t)sizeof(f->txframe),
					 (uint32_t *)0) != VMS_CODEC_OK) {
		f->codec_failures++;
		return -1;
	}
	return f->ops->stage_reply(f->ops->ctx,
				   f->txframe + VMS_OFF_SYSAP_BODY,
				   VMS_CM_BODY_LEN);
}

/* ==========================================================================
 * 4. The op-0x14: "the tree is held here"
 * ========================================================================== */

/*
 * THE TWO EXECUTIVE READS BEHIND THE STATEMENT, and the hash.
 *
 * `adopt_end` has already returned SS$_NORMAL for this exact tree, which it
 * does only when an adoption of that root resource really was open here. This
 * is the SECOND, independent read: does this executive master the name now? A
 * no means something released the tree between the two calls, and then nothing
 * is sent -- `held_not_mastered`, counted.
 */
static int rm_held_body(struct vms_dlm_rm *f, const struct vms_dlm_rm_tree *t)
{
	struct vms_dlm_rm_held h;
	char nm[VMS_DLM_NAME_MAX + 1u];
	uint32_t hash = 0u;

	rm_ident_to_name(&t->id, nm, (uint32_t)sizeof(nm));
	/* The COUNT comes off the identity, not from the C string (rd
	 * vms-326): `nm` is NUL-terminated for a diagnostic's sake, and a
	 * resource name may contain NULs of its own. */
	if (!f->ops->name_mastered_here(f->ops->ctx, nm, t->id.name_len,
					t->id.group, t->id.mode))
		return -1;

	rm_bzero(&h, (uint32_t)sizeof(h));
	h.id = t->id;
	/* The cell is never an ungrounded zero (rd vms-5b7b): held, else
	 * proven-derived, else withheld -- the real op-0x14 carries it in 68
	 * of 68 frames. */
	if (!rm_frame_hash(f, nm, t->id.name_len, t->id.group, t->id.mode,
			   &hash)) {
		f->hash_ungrounded++;
		rm_say(f, "%DLM, an op-0x14 is owed but this name has no "
			  "grounded hash cell: withheld (see counters)");
		return -1;
	}
	h.id.hash = hash;
	h.hash_known = 1u;
	h.residue_fill = f->ops->residue_fill(f->ops->ctx);
	if (vms_dlm_rm_held_build(&h, f->txframe, (uint32_t)sizeof(f->txframe),
				  (uint32_t *)0) != VMS_CODEC_OK) {
		f->codec_failures++;
		return -1;
	}
	return 0;
}

/*
 * RULE W1/W2: one op-0x14 per op-0x13, to its sender, after the last one is in.
 * Returns how many really went out.
 */
static uint32_t rm_send_held(struct vms_dlm_rm *f, struct vms_dlm_rm_tree *t)
{
	uint32_t i, sent = 0u;

	if (rm_held_body(f, t) != 0) {
		f->held_not_mastered++;
		rm_say(f, "%DLM, a lock tree this node finished adopting is no "
			  "longer mastered here: the old master is NOT told it "
			  "moved (see the DLM counters)");
		return 0u;
	}
	for (i = 0u; i < t->n_owed; i++) {
		/* RULE W1: ONLY a member that really sent an end-of-records.
		 * Not one that is still owing one (it is not part of this
		 * hand-over as far as this node can tell), and not one that
		 * has LEFT the cluster. */
		if (t->done[i] != VMS_DLM_RM_OWED_REPORTED)
			continue;
		if (f->ops->send(f->ops->ctx, t->owed[i],
				 f->txframe + VMS_OFF_SYSAP_BODY,
				 VMS_CM_BODY_LEN) != 0) {
			f->held_unsent++;
			continue;
		}
		sent++;
	}
	return sent;
}

/*
 * THE TREE IS COMPLETE: close the adoption, then announce it. In that order,
 * because the 0x14 says the tree is HELD and `adopt_end` is what makes that
 * true (it is also what turns the adopted locks into ordinary master-side locks
 * the holders' next $ENQ is served from).
 */
static void rm_complete(struct vms_dlm_rm *f, struct vms_dlm_rm_tree *t)
{
	uint32_t n_locks = 0u, sent;

	if (!f->ops->adopt_end(f->ops->ctx, &t->tree, &n_locks)) {
		/* The engine has no such adoption: this node holds nothing to
		 * announce, so it announces nothing. The tree slot goes, and
		 * the holders' records were refused as they arrived. */
		rm_bzero(t, (uint32_t)sizeof(*t));
		rm_say(f, "%DLM, a lock-tree hand-over completed on the wire "
			  "and this node's lock database has no such adoption: "
			  "nothing is announced");
		return;
	}
	t->records = n_locks;
	t->state = (uint8_t)VMS_DLM_RM_ST_HELD;
	f->trees_held++;

	sent = rm_send_held(f, t);
	t->held_sent = sent;
	f->held_sent += sent;
	/*
	 * REPORTED when AT LEAST ONE op-0x14 really went out: the engine's
	 * `unreported` counts completions NOBODY was told about, and this one
	 * was told to somebody. A member that was owed one and did not get it
	 * is named by `held_unsent`, per frame -- the two counters answer
	 * different questions and neither stands in for the other.
	 */
	if (sent != 0u)
		f->ops->adopt_reported(f->ops->ctx);
}

/* ==========================================================================
 * 4b. THE HOLDER'S HALF (rd vms-33a) -- vms_dlm_rm_fsm.h states the machine,
 * vms_cluster_codec_dlm.h H1..H4 the measurements behind it.
 * ========================================================================== */

/* All three holder doors bound, on top of the table's own. */
static int rm_ho_ok(const struct vms_dlm_rm *f)
{
	return rm_ops_ok(f) && f->ops->ho_next != 0 &&
	       f->ops->ho_rehome != 0 && f->ops->ho_valblk != 0;
}

/* The holder slot for (tree, old master) in `state`, or NULL. */
static struct vms_dlm_ho_tree *rm_ho_slot(struct vms_dlm_rm *f,
					  const struct vms_dlm_res_ident *id,
					  uint32_t old_master, uint8_t state)
{
	uint32_t i;

	for (i = 0u; i < VMS_DLM_HO_TREES; i++) {
		struct vms_dlm_ho_tree *h = &f->ho[i];

		if (h->state == state && h->tree.old_master_csid == old_master &&
		    rm_ident_eq(&h->id, id))
			return h;
	}
	return (struct vms_dlm_ho_tree *)0;
}

static void rm_ho_free(struct vms_dlm_ho_tree *h)
{
	rm_bzero(h, (uint32_t)sizeof(*h));
}

/*
 * ARM on an op-0x0f this node answered in the PLAIN-MEMBER role: the frame
 * names the new master (H1). The name is checked against the CLUB before a
 * single frame is addressed at it -- a selected member, not this node (the
 * club lists only the others), and not the old master itself.
 */
static void rm_ho_arm(struct vms_dlm_rm *f, uint32_t from_csid,
		      const struct vms_dlm_rm_step *step,
		      const uint8_t *body, uint32_t len)
{
	struct vms_dlm_ho_tree *h;
	uint32_t n = 0u, i;

	if (!rm_ho_ok(f))
		return;
	if (vms_dlm_rm_0f_new_master(body, len, &n) != VMS_CODEC_OK ||
	    n == from_csid || !rm_is_member(f, n) ||
	    !rm_is_member(f, from_csid)) {
		f->ho_unaddressable++;
		return;
	}
	/* A hand-over of this tree from this old master already SENDING is not
	 * disturbed by a repeated 0x0f; one only ARMED takes the newer name. */
	if (rm_ho_slot(f, &step->id, from_csid, VMS_DLM_HO_ST_AWAIT) !=
	    (struct vms_dlm_ho_tree *)0)
		return;
	h = rm_ho_slot(f, &step->id, from_csid, VMS_DLM_HO_ST_ARMED);
	if (h == (struct vms_dlm_ho_tree *)0) {
		for (i = 0u; i < VMS_DLM_HO_TREES; i++) {
			if (f->ho[i].state == (uint8_t)VMS_DLM_HO_ST_FREE) {
				h = &f->ho[i];
				break;
			}
		}
	}
	/* Every slot busy: one that only waits for a 0x14 to answer is the one
	 * given up (its hand-over is complete; only the courtesy is lost). */
	if (h == (struct vms_dlm_ho_tree *)0) {
		for (i = 0u; i < VMS_DLM_HO_TREES; i++) {
			if (f->ho[i].state == (uint8_t)VMS_DLM_HO_ST_ENDED) {
				h = &f->ho[i];
				f->ho_held_unacked++;
				break;
			}
		}
	}
	if (h == (struct vms_dlm_ho_tree *)0) {
		f->ho_no_slot++;
		rm_say(f, "%DLM, a lock-tree hand-over could not be tracked "
			  "(every holder slot is busy): this node will not "
			  "report its locks in that tree to the new master");
		return;
	}
	rm_ho_free(h);
	h->id = step->id;
	for (i = 0u; i < step->id.name_len && i < sizeof(h->tree.resnam); i++)
		h->tree.resnam[i] = (char)step->id.name[i];
	h->tree.resnam_len = step->id.name_len;
	h->tree.res_group = step->id.group;
	h->tree.res_mode = step->id.mode;
	h->tree.ident_valid = 1u;
	h->tree.old_master_csid = from_csid;
	h->new_master = n;
	h->state = (uint8_t)VMS_DLM_HO_ST_ARMED;
	f->ho_armed++;
}

/*
 * SEND THE NEXT THING THIS HAND-OVER OWES: the next lock's record, or -- when
 * the engine has none left that still names the old master -- the op-0x13.
 * Every record field is read from the engine NOW, never from the slot.
 */
static void rm_ho_pump(struct vms_dlm_rm *f, struct vms_dlm_ho_tree *h)
{
	struct vms_dlm_handover_rec r;
	struct vms_dlm_rm_lock_rec w;
	char nm[VMS_DLM_NAME_MAX + 1u];
	uint32_t hash = 0u, i;
	int known;

	rm_bzero(&r, (uint32_t)sizeof(r));
	if (f->ops->ho_next(f->ops->ctx, &h->tree, h->new_master, &r)) {
		rm_bzero(&w, (uint32_t)sizeof(w));
		w.id.group = r.res_group;
		w.id.mode = r.res_mode;
		w.id.name_len = r.resnam_len;
		for (i = 0u; i < r.resnam_len && i < VMS_DLM_NAME_MAX; i++)
			w.id.name[i] = (uint8_t)r.resnam[i];
		w.id.hash = r.dir_hash;
		w.holder_epid = r.holder_epid;
		w.holder_lkid = r.holder_lkid;
		w.parent_holder_lkid = r.parent_lkid;
		w.parent_master_lkid = r.parent_master_lkid;
		w.granted_mode = r.granted_mode;
		w.requested_mode = r.requested_mode;
		w.queue_state = r.queue_state;     /* rd vms-0db: body[110] */
		w.flags = r.rec_flags;             /* ...and body[28]       */
		w.valblk_present = r.valblk_present;
		w.valblk_seq = r.valblk_seq;
		for (i = 0u; i < VMS_DLM_VALBLK_WIRE_LEN; i++)
			w.valblk[i] = r.valblk[i];
		if (vms_dlm_rm_lock_rec_build(&w, r.hash_known ? 1 : 0,
					      f->txframe,
					      (uint32_t)sizeof(f->txframe),
					      (uint32_t *)0) != VMS_CODEC_OK) {
			f->codec_failures++;
			f->ho_records_unsent++;
			rm_say(f, "%DLM, a lock this node holds could not be "
				  "described to a tree's new master: the "
				  "hand-over is stopped (see the DLM counters)");
			rm_ho_free(h);
			return;
		}
		if (f->ops->send(f->ops->ctx, h->new_master,
				 f->txframe + VMS_OFF_SYSAP_BODY,
				 VMS_CM_BODY_LEN) != 0) {
			f->ho_records_unsent++;
			rm_say(f, "%DLM, a lock record for a tree's new master "
				  "could not be sent: the hand-over is stopped "
				  "(see the DLM counters)");
			rm_ho_free(h);
			return;
		}
		f->ho_records_sent++;
		h->await_lkid = r.holder_lkid;
		h->state = (uint8_t)VMS_DLM_HO_ST_AWAIT;
		return;
	}

	/* Nothing of ours left naming the old master: end-of-records (H2). */
	rm_ident_to_name(&h->id, nm, (uint32_t)sizeof(nm));
	/* The hash cell is never an ungrounded zero (rd vms-5b7b): held, else
	 * proven-derived, else withheld -- a zero-hash end bugchecked a real
	 * V7.3 new master mid-hand-over (ci6evac-20261206). */
	known = rm_frame_hash(f, nm, h->id.name_len, h->id.group, h->id.mode,
			      &hash);
	if (!known) {
		f->hash_ungrounded++;
		rm_say(f, "%DLM, an end-of-records is owed but this name has "
			  "no grounded hash cell: withheld (see counters)");
		rm_ho_free(h);
		return;
	}
	{
		struct vms_dlm_res_ident id = h->id;

		id.hash = hash;
		if (vms_dlm_rm_end_build(&id, known, f->txframe,
					 (uint32_t)sizeof(f->txframe),
					 (uint32_t *)0) != VMS_CODEC_OK) {
			f->codec_failures++;
			f->ho_ends_unsent++;
			rm_ho_free(h);
			return;
		}
	}
	if (f->ops->send(f->ops->ctx, h->new_master,
			 f->txframe + VMS_OFF_SYSAP_BODY, VMS_CM_BODY_LEN) != 0) {
		f->ho_ends_unsent++;
		rm_say(f, "%DLM, the end-of-records for a tree's new master "
			  "could not be sent (see the DLM counters)");
		rm_ho_free(h);
		return;
	}
	f->ho_ends_sent++;
	/*
	 * THE NEW MASTER ANSWERS THE 0x13 WITH AN op-0x14, AND THAT IS OWED AN
	 * 82/15 (rule W1: one 0x14 per 0x13 sender; RA2's holder VAX3 answered
	 * VAX2's). Lab33a, 2026-11-02: this node freed the slot here, left the
	 * real new master's 0x14 unanswered, and VAX2's tree sat RM_IP/RM_WAIT
	 * until the next release of it bugchecked VAX2. The slot stays, ENDED,
	 * so that 0x14 -- from THIS new master, for THIS tree -- is answered.
	 */
	h->state = (uint8_t)VMS_DLM_HO_ST_ENDED;
}

/*
 * op 0x14 from a NEW MASTER this node sent its op-0x13 to: answer it 82/15
 * (the grounded echo, dlm_rm_ack) and close the hand-over. Returns 1 when the
 * 0x14 was this node's to answer.
 */
static int rm_ho_held(struct vms_dlm_rm *f, uint32_t from_csid,
		      const struct vms_dlm_res_ident *id,
		      const uint8_t *body, uint32_t len)
{
	uint32_t i;

	for (i = 0u; i < VMS_DLM_HO_TREES; i++) {
		struct vms_dlm_ho_tree *h = &f->ho[i];

		if (h->state != (uint8_t)VMS_DLM_HO_ST_ENDED ||
		    h->new_master != from_csid || !rm_ident_eq(&h->id, id))
			continue;
		if (rm_stage_ack(f, body, len, 0) != 0) {
			f->ho_held_unacked++;
			rm_say(f, "%DLM, a tree's new master announced it holds "
				  "the tree and the answer could not be sent "
				  "(see the DLM counters)");
		} else {
			f->ho_held_acked++;
		}
		rm_ho_free(h);
		return 1;
	}
	return 0;
}

/* op 0x11 from the old master: FIRE the hand-over its 0x0f armed. */
static void rm_ho_fire(struct vms_dlm_rm *f, uint32_t from_csid,
		       const struct vms_dlm_rm_step *step)
{
	struct vms_dlm_ho_tree *h;

	if (!rm_ho_ok(f)) {
		f->ho_unbound++;
		return;
	}
	if (rm_ho_slot(f, &step->id, from_csid, VMS_DLM_HO_ST_AWAIT) !=
	    (struct vms_dlm_ho_tree *)0) {
		f->ho_repeats++;
		return;
	}
	h = rm_ho_slot(f, &step->id, from_csid, VMS_DLM_HO_ST_ARMED);
	if (h == (struct vms_dlm_ho_tree *)0) {
		/* No 0x0f named the new master (665 of 665 real op-0x11s had
		 * one first): this node cannot address one, and does not
		 * guess. */
		f->ho_unarmed++;
		rm_say(f, "%DLM, told a lock tree moved without being told "
			  "where: nothing is sent (see the DLM counters)");
		return;
	}
	rm_ho_pump(f, h);
}

/* op 0x1a to a HOLDER: admitted only from an old master that armed a
 * hand-over here; the ENGINE checks the lock, the sender and the handle. */
static int rm_ho_valblk(struct vms_dlm_rm *f,
			const struct vms_dlm_adopt_valblk *v)
{
	uint32_t i;

	if (!rm_ho_ok(f))
		return 0;
	for (i = 0u; i < VMS_DLM_HO_TREES; i++) {
		if (f->ho[i].state != (uint8_t)VMS_DLM_HO_ST_FREE &&
		    f->ho[i].tree.old_master_csid == v->from_csid)
			break;
	}
	if (i == VMS_DLM_HO_TREES)
		return 0;
	if (!f->ops->ho_valblk(f->ops->ctx, v))
		return 0;
	f->ho_valblks_taken++;
	return 1;
}

/* ==========================================================================
 * 4c. THE FAILOVER REBUILD (rd vms-874f) -- vms_dlm_rm_fsm.h states the
 * machine, vms_cluster_codec_dlm.h R1..R4 the measurements behind it.
 * ========================================================================== */

/* Every door the rebuild needs: the table's, the holder's (describe and
 * re-home), and its own. */
static int rm_rb_ok(const struct vms_dlm_rm *f)
{
	return rm_ho_ok(f) && f->ops->rb_ready != 0 &&
	       f->ops->rb_tree_next != 0 && f->ops->rb_dir_entry != 0 &&
	       f->ops->rb_dir_claim != 0 && f->ops->rb_install != 0;
}

static void rm_rb_free(struct vms_dlm_rb_tree *t)
{
	rm_bzero(t, (uint32_t)sizeof(*t));
}

/* The wire identity of an engine tree: group, mode, counted name. */
static void rm_rb_ident(const struct vms_dlm_adopt_tree *t,
			struct vms_dlm_res_ident *id)
{
	uint32_t i;

	rm_bzero(id, (uint32_t)sizeof(*id));
	id->group = t->res_group;
	id->mode = t->res_mode;
	id->name_len = t->resnam_len;
	for (i = 0u; i < t->resnam_len && i < VMS_DLM_NAME_MAX &&
		    i < sizeof(t->resnam); i++)
		id->name[i] = (uint8_t)t->resnam[i];
}

/* rd vms-1b68: a rebuild ENDED for `tree` -- whatever waiting survivor of
 * ours it did not carry to a new master is ended now, never left waiting. */
static void rm_rb_end_unsent(struct vms_dlm_rm *f,
			     const struct vms_dlm_adopt_tree *tree)
{
	if (f->ops->rb_unsent != (uint32_t (*)(void *,
				 const struct vms_dlm_adopt_tree *))0)
		f->rb_waiters_ended += f->ops->rb_unsent(f->ops->ctx, tree);
}

/* ...and every survivor still naming `csid`, in any tree: a departure no
 * rebuild will run for. */
static void rm_rb_end_departed(struct vms_dlm_rm *f, uint32_t csid)
{
	struct vms_dlm_adopt_tree all;

	rm_bzero(&all, (uint32_t)sizeof(all));
	all.old_master_csid = csid;          /* ident_valid 0: every tree */
	rm_rb_end_unsent(f, &all);
}

static void rm_rb_stop(struct vms_dlm_rm *f, struct vms_dlm_rb_tree *t,
		       const char *why)
{
	t->state = (uint8_t)VMS_DLM_RB_ST_STOPPED;
	t->await_lkid = 0u;
	rm_say(f, why);
	rm_rb_end_unsent(f, &t->tree);
}

/* Record that this node now MASTERS the tree by a rebuild: the authority a
 * survivor's later ROOT record is admitted under. Reuses the slot for the same
 * identity, then a free one, then the oldest (slot 0) -- a bounded table. */
static void rm_rbm_note(struct vms_dlm_rm *f, const struct vms_dlm_res_ident *id,
			uint32_t departed)
{
	struct vms_dlm_rb_mastered *m = (struct vms_dlm_rb_mastered *)0;
	uint32_t i;

	for (i = 0u; i < VMS_DLM_RB_TREES; i++) {
		if (f->rbm[i].used && rm_ident_eq(&f->rbm[i].id, id)) {
			m = &f->rbm[i];
			break;
		}
	}
	for (i = 0u; m == (struct vms_dlm_rb_mastered *)0 &&
		    i < VMS_DLM_RB_TREES; i++) {
		if (!f->rbm[i].used)
			m = &f->rbm[i];
	}
	if (m == (struct vms_dlm_rb_mastered *)0)
		m = &f->rbm[0];
	m->id = *id;
	m->departed = departed;
	m->used = 1u;
}

static int rm_rbm_has(const struct vms_dlm_rm *f,
		      const struct vms_dlm_res_ident *id)
{
	uint32_t i;

	for (i = 0u; i < VMS_DLM_RB_TREES; i++) {
		if (f->rbm[i].used && rm_ident_eq(&f->rbm[i].id, id))
			return 1;
	}
	return 0;
}

/*
 * THIS NODE BECOMES THE TREE'S MASTER (a 0xf9, or this node is the directory
 * and nobody has claimed it). Through the ADOPTION ENGINE: open, then close at
 * once -- the close is what turns every proxy of ours in the tree into a local
 * lock (rd vms-3ac), and there are no records to wait for from the departed
 * master. Survivors' records arrive afterwards and are installed by
 * vms_dlm_rm_rb_record. 1 when the engine really did both.
 */
static int rm_rb_become_master(struct vms_dlm_rm *f, struct vms_dlm_rb_tree *t)
{
	uint32_t n = 0u;

	if (!f->ops->adopt_open(f->ops->ctx, &t->tree)) {
		f->rb_master_refused++;
		return 0;
	}
	if (!f->ops->adopt_end(f->ops->ctx, &t->tree, &n)) {
		uint32_t undone = 0u;

		(void)f->ops->adopt_abort(f->ops->ctx, &t->tree, &undone);
		f->rb_master_refused++;
		return 0;
	}
	rm_rbm_note(f, &t->id, t->tree.old_master_csid);
	f->rb_mastered++;
	return 1;
}

/*
 * MAY A REBUILD RECORD GO ON THE WIRE NOW (rd vms-bcb, vms-2fa)? Only while
 * the rebuild window is open: after the barrier release of step R and before
 * the next one (the window section of vms_dlm_rm_fsm.h). Outside it the tree
 * is STOPPED, counted and said -- this node's locks there are not rebuilt,
 * which is a loss this node owns; a record a real VAX receives outside that
 * step is a LOCKMGRERR bugcheck on the receiver (lab33a, 2026-11-02).
 */
static int rm_rb_in_window(struct vms_dlm_rm *f, struct vms_dlm_rb_tree *t)
{
	if (f->rb_window_open)
		return 1;
	f->rb_out_of_window++;
	rm_rb_stop(f, t, "%DLM, a tree whose master left would be rebuilt "
			 "by a record outside the state transition's rebuild "
			 "step: its locks there are not rebuilt (see the DLM "
			 "counters)");
	return 0;
}

/*
 * SEND THE NEXT RECORD THIS TREE OWES, or finish it. Every cell is read from
 * the engine NOW (vms_lock_dlm_handover_next: our next proxy still naming the
 * departed master, root first, a sub only once its parent names `dst`).
 */
static void rm_rb_pump(struct vms_dlm_rm *f, struct vms_dlm_rb_tree *t)
{
	struct vms_dlm_handover_rec r;
	struct vms_dlm_rm_lock_rec w;
	uint32_t i;

	rm_bzero(&r, (uint32_t)sizeof(r));
	if (!f->ops->ho_next(f->ops->ctx, &t->tree, t->dst, &r)) {
		/* Nothing of ours left this node can describe naming the
		 * departed master: any waiter still naming it is ended. */
		f->rb_trees_done++;
		rm_rb_end_unsent(f, &t->tree);
		rm_rb_free(t);
		return;
	}
	/* A record is owed: it goes only inside the window -- the first one
	 * and every one after an answer alike. */
	if (!rm_rb_in_window(f, t))
		return;
	rm_bzero(&w, (uint32_t)sizeof(w));
	w.id.group = r.res_group;
	w.id.mode = r.res_mode;
	w.id.name_len = r.resnam_len;
	for (i = 0u; i < r.resnam_len && i < VMS_DLM_NAME_MAX; i++)
		w.id.name[i] = (uint8_t)r.resnam[i];
	w.id.hash = r.dir_hash;
	w.holder_epid = r.holder_epid;
	w.holder_lkid = r.holder_lkid;
	w.parent_holder_lkid = r.parent_lkid;
	w.parent_master_lkid = r.parent_master_lkid;
	w.granted_mode = r.granted_mode;
	w.requested_mode = r.requested_mode;
	w.queue_state = r.queue_state;             /* rd vms-0db: body[110] */
	w.flags = r.rec_flags;                     /* ...and body[28]       */
	w.valblk_present = r.valblk_present;
	w.valblk_seq = r.valblk_seq;
	for (i = 0u; i < VMS_DLM_VALBLK_WIRE_LEN; i++)
		w.valblk[i] = r.valblk[i];
	/* A SUB record carries no hash this node may assert (its real value is
	 * neither its own name's hash nor its parent's -- the census): only a
	 * ROOT carries the one the engine holds. */
	if (vms_dlm_rb_rec_build(&w, (r.hash_known && r.parent_lkid == 0u) ?
				 1 : 0, f->txframe,
				 (uint32_t)sizeof(f->txframe),
				 (uint32_t *)0) != VMS_CODEC_OK) {
		f->codec_failures++;
		f->rb_records_unsent++;
		rm_rb_stop(f, t, "%DLM, a lock this node holds in a tree whose "
				 "master left could not be described: that "
				 "tree's rebuild is stopped (see the DLM "
				 "counters)");
		return;
	}
	if (f->ops->send(f->ops->ctx, t->dst, f->txframe + VMS_OFF_SYSAP_BODY,
			 VMS_CM_BODY_LEN) != 0) {
		f->rb_records_unsent++;
		rm_rb_stop(f, t, "%DLM, a rebuild record for a tree whose "
				 "master left could not be sent: that tree's "
				 "rebuild is stopped (see the DLM counters)");
		return;
	}
	f->rb_records_sent++;
	t->await_lkid = r.holder_lkid;
	t->await_root = (uint8_t)(r.parent_lkid == 0u ? 1u : 0u);
	t->state = (uint8_t)VMS_DLM_RB_ST_AWAIT;
}

/*
 * TAKE UP ONE ORPHANED TREE (R2): find where its ROOT record goes, or become
 * its master when this node is its directory and nobody else has claimed it.
 */
static void rm_rb_start(struct vms_dlm_rm *f, struct vms_dlm_rb_tree *t,
			const struct vms_dlm_adopt_tree *tree)
{
	char nm[VMS_DLM_NAME_MAX + 1u];
	uint32_t dir = 0u, master = 0u;
	int e;

	rm_rb_free(t);
	t->tree = *tree;
	rm_rb_ident(tree, &t->id);
	f->rb_trees_started++;
	rm_ident_to_name(&t->id, nm, (uint32_t)sizeof(nm));
	if (!f->ops->dir_node(f->ops->ctx, nm, t->id.name_len, t->id.group,
			      t->id.mode, &dir)) {
		f->rb_unaddressable++;
		rm_rb_stop(f, t, "%DLM, a tree whose master left has no "
				 "directory this node can name: its locks "
				 "there are not rebuilt (see the DLM counters)");
		return;
	}
	if (dir != 0u) {
		if (dir == tree->old_master_csid || !rm_is_member(f, dir)) {
			f->rb_unaddressable++;
			rm_rb_stop(f, t, "%DLM, a tree whose master left names "
					 "a directory that is not a member: its "
					 "locks there are not rebuilt");
			return;
		}
		t->dst = dir;
		rm_rb_pump(f, t);
		return;
	}
	/* THIS NODE is the directory. Its own entry says who is master now. */
	{
		struct vms_dlm_res_ident id = t->id;
		uint32_t hash = 0u;

		/* Derived on miss where the engine holds nothing (rd vms-5b7b):
		 * the rebuild routing then reads the same grounded value the
		 * frames carry. Ungroundable (outside the proven coverage)
		 * keeps the pre-vms-5b7b behavior -- id.hash stays whatever
		 * the armed tree carried and the directory read below
		 * stumbles honestly -- no withholding here: this path routes,
		 * and no real-frame grounding pins an emitted cell at this
		 * site. */
		if (rm_frame_hash(f, nm, id.name_len, id.group, id.mode,
				  &hash))
			id.hash = hash;
		e = f->ops->rb_dir_entry(f->ops->ctx, &id, &master);
		if (e == 1) {
			if (master != 0u && master != tree->old_master_csid &&
			    rm_is_member(f, master)) {
				/* RA1b: the directory-holder addresses the
				 * master it has just answered 0xf9. */
				t->dst = master;
				rm_rb_pump(f, t);
				return;
			}
			f->rb_unaddressable++;
			rm_rb_stop(f, t, "%DLM, this node's directory names a "
					 "master for a tree whose master left "
					 "that is not a member: not rebuilt");
			return;
		}
		/* No entry (or our own): THIS node masters it -- then says so
		 * in its own directory, so a survivor's ROOT that arrives next
		 * is served by the master and never answered 0xf9 again. */
		if (!rm_rb_become_master(f, t)) {
			rm_rb_stop(f, t, "%DLM, this node could not become the "
					 "master of a tree whose master left: "
					 "its locks there are not rebuilt (see "
					 "the DLM counters)");
			return;
		}
		if (e == 0 && !f->ops->rb_dir_claim(f->ops->ctx, &id)) {
			f->rb_claim_failed++;
			rm_say(f, "%DLM, this node masters a rebuilt tree it "
				  "directs and could not record that in its "
				  "own directory (see the DLM counters)");
		}
	}
	rm_rb_free(t);
}

static void rm_rb_forget_departed(struct vms_dlm_rm *f, uint32_t i)
{
	uint32_t d = f->rb_departed[i], k;

	f->rb_departed[i] = 0u;
	/* Its stopped trees are not retried: their identities only mattered as
	 * the scan's exclusions while the scan was still running. */
	for (k = 0u; k < VMS_DLM_RB_TREES; k++) {
		if (f->rb[k].state == (uint8_t)VMS_DLM_RB_ST_STOPPED &&
		    f->rb[k].tree.old_master_csid == d)
			rm_rb_free(&f->rb[k]);
	}
}

/* ==========================================================================
 * 5. The handlers -- one per (state, event) cell
 * ========================================================================== */

struct rm_in {
	uint32_t from_csid;
	const uint8_t *body;
	uint32_t len;
	const struct vms_dlm_rm_step *step;        /* NULL for an op-0x12 */
	const struct vms_dlm_rm_lock_rec *rec;     /* op-0x12 only        */
};

typedef enum vms_dlm_rm_status (*rm_handler_t)(struct vms_dlm_rm *f,
					       struct vms_dlm_rm_tree *t,
					       const struct rm_in *in);

/* An event this node will not act on in this state. Counted by the caller. */
static enum vms_dlm_rm_status rm_h_refuse(struct vms_dlm_rm *f,
					  struct vms_dlm_rm_tree *t,
					  const struct rm_in *in)
{
	(void)f;
	(void)t;
	(void)in;
	return VMS_DLM_RM_REFUSED;
}

/*
 * op 0x0e -- "you are the new master of this tree". The hand-over OPENS here:
 * the adoption is opened BEFORE the answer is staged, because a 82/15 is this
 * node saying it will take the tree, and a node that cannot adopt it must not
 * say so (the old master would then hand over a tree nobody holds).
 */
static enum vms_dlm_rm_status rm_h_open(struct vms_dlm_rm *f,
					struct vms_dlm_rm_tree *t,
					const struct rm_in *in)
{
	struct vms_dlm_rm_tree *slot = rm_slot_free(f, &in->step->id);

	(void)t;
	if (slot == (struct vms_dlm_rm_tree *)0) {
		f->no_slot++;
		f->opens_refused++;
		rm_say(f, "%DLM, a VMS system is handing this node another lock "
			  "tree and every remaster slot is busy: NOT accepted, "
			  "the tree stays with its old master");
		return VMS_DLM_RM_REFUSED;
	}

	rm_bzero(slot, (uint32_t)sizeof(*slot));
	slot->id = in->step->id;
	slot->tree.old_master_csid = in->from_csid;
	slot->tree.res_group = in->step->id.group;
	slot->tree.res_mode = in->step->id.mode;
	slot->tree.ident_valid = 1u;
	rm_ident_to_name(&in->step->id, slot->tree.resnam,
			 (uint32_t)sizeof(slot->tree.resnam));

	if (rm_owed_seed(f, slot) != 0) {
		f->opens_refused++;
		rm_say(f, "%DLM, a lock tree is being handed to this node and "
			  "it cannot address the system handing it over: NOT "
			  "accepted");
		rm_bzero(slot, (uint32_t)sizeof(*slot));
		return VMS_DLM_RM_REFUSED;
	}
	if (!f->ops->adopt_open(f->ops->ctx, &slot->tree)) {
		f->opens_refused++;
		rm_say(f, "%DLM, this node was asked to become the master of a "
			  "lock tree and its lock database would not open the "
			  "adoption: NOT accepted, nothing is answered");
		rm_bzero(slot, (uint32_t)sizeof(*slot));
		return VMS_DLM_RM_REFUSED;
	}
	slot->state = (uint8_t)VMS_DLM_RM_ST_OPEN;
	f->opens++;
	if (rm_stage_ack(f, in->body, in->len, 0) != 0)
		return VMS_DLM_RM_REFUSED;
	return VMS_DLM_RM_HANDLED;
}

/*
 * op 0x0f -- sent to EVERY member. The answer is the same echo either way
 * except for one cell: the NEW MASTER additionally clears body[28:32] (63 of 70
 * real pairs; rd vms-cab grounds the same rule on 3,299). The role is read off
 * this machine's own state -- a tree really open here -- never off the frame.
 */
static enum vms_dlm_rm_status rm_h_role(struct vms_dlm_rm *f,
					struct vms_dlm_rm_tree *t,
					const struct rm_in *in)
{
	int new_master = (t != (struct vms_dlm_rm_tree *)0 &&
			  t->state == (uint8_t)VMS_DLM_RM_ST_OPEN) ? 1 : 0;

	if (rm_stage_ack(f, in->body, in->len, new_master) != 0)
		return VMS_DLM_RM_REFUSED;
	if (new_master)
		f->roles_as_new_master++;
	else
		rm_ho_arm(f, in->from_csid, in->step, in->body, in->len);
	return VMS_DLM_RM_HANDLED;
}

/* op 0x10 -- the third opening step, answered with the same echo. Only for a
 * tree really open here: answering otherwise claims a role this node has not
 * taken. */
static enum vms_dlm_rm_status rm_h_prep(struct vms_dlm_rm *f,
					struct vms_dlm_rm_tree *t,
					const struct rm_in *in)
{
	(void)t;
	if (rm_stage_ack(f, in->body, in->len, 0) != 0)
		return VMS_DLM_RM_REFUSED;
	return VMS_DLM_RM_HANDLED;
}

/*
 * ABANDON a tree after a refused record (vms_dlm_adopt.h): release exactly what
 * this transaction installed and give the tree back. A HALF adopted tree must
 * never be served -- the locks it is missing are locks a holder still believes
 * it holds.
 */
static void rm_abandon(struct vms_dlm_rm *f, struct vms_dlm_rm_tree *t)
{
	uint32_t undone = 0u;

	(void)f->ops->adopt_abort(f->ops->ctx, &t->tree, &undone);
	f->aborts++;
	rm_say(f, "%DLM, a lock record in a tree being handed to this node "
		  "could not be adopted: the WHOLE tree is given back to its "
		  "old master, and no lock in it is served from here");
	rm_bzero(t, (uint32_t)sizeof(*t));
}

/* Fill the engine's record from the parsed one plus the CONNECTION MANAGER's
 * identification of the sender -- spec SS4(a)'s cluster-logical source address,
 * the one grounded answer to "whose lock is this". The body carries no CSID. */
static void rm_fill_rec(const struct rm_in *in,
			struct vms_dlm_adopt_lock_rec *out)
{
	uint32_t i;

	rm_bzero(out, (uint32_t)sizeof(*out));
	rm_ident_to_name(&in->rec->id, out->resnam,
			 (uint32_t)sizeof(out->resnam));
	out->holder_csid = in->from_csid;
	out->holder_lkid = in->rec->holder_lkid;
	out->parent_master_lkid = in->rec->parent_master_lkid;
	out->res_group = in->rec->id.group;
	out->res_mode = in->rec->id.mode;
	out->ident_valid = 1u;
	out->granted_mode = in->rec->granted_mode;
	out->requested_mode = in->rec->requested_mode;
	out->queue_state = in->rec->queue_state;   /* rd vms-0db */
	out->valblk_present = in->rec->valblk_present;
	out->valblk_seq = in->rec->valblk_seq;
	for (i = 0u; i < VMS_DLM_VALBLK_WIRE_LEN; i++)
		out->valblk[i] = in->rec->valblk[i];
}

/*
 * op 0x12 -- ONE LOCK a holder holds in the tree. The engine creates a real
 * master-side LKB on a real resource block and hands back the handle it minted;
 * the answer is built from that read-back and from nothing else.
 */
static enum vms_dlm_rm_status rm_h_record(struct vms_dlm_rm *f,
					  struct vms_dlm_rm_tree *t,
					  const struct rm_in *in)
{
	struct vms_dlm_adopt_lock_rec rec;
	struct vms_dlm_adopt_lock_result res;

	rm_fill_rec(in, &rec);
	if (!f->ops->adopt_lock(f->ops->ctx, &t->tree, &rec, &res)) {
		f->records_refused++;
		rm_abandon(f, t);
		return VMS_DLM_RM_REFUSED;
	}
	if (res.duplicate)
		f->records_duplicate++;
	else
		f->records_adopted++;
	/*
	 * A HOLDER THAT REALLY SENT A RECORD WILL SEND AN END-OF-RECORDS, so it
	 * joins the owed set here -- the third of the owed set's three sources
	 * (rd vms-083), and the only one that is a FACT rather than a
	 * resolution. Idempotent, so k records from one holder add it once.
	 */
	(void)rm_owed_add(f, t, in->from_csid);
	if (rm_stage_lock_answer(f, in->body, in->len, &res) != 0)
		return VMS_DLM_RM_REFUSED;
	return VMS_DLM_RM_HANDLED;
}

/*
 * op 0x13 -- "that is every record from me". A NOTIFICATION: 68 of 68 real ones
 * open no transaction and are never answered. When the LAST owed member has
 * sent one, the tree is complete and the op-0x14s go out (rule W2).
 */
static enum vms_dlm_rm_status rm_h_end(struct vms_dlm_rm *f,
				       struct vms_dlm_rm_tree *t,
				       const struct rm_in *in)
{
	if (!rm_owed_mark(t, in->from_csid)) {
		/*
		 * NOT PREDICTED, BUT A MEMBER. The owed set is what this node
		 * computed from its own state; the SENDERS are a fact, and rule
		 * W1 owes each of them a 0x14. So a 0x13 from a selected member
		 * the seed did not name is ADMITTED (counted apart), where one
		 * from a system that is no member of this cluster is refused.
		 */
		if (!rm_is_member(f, in->from_csid) ||
		    !rm_owed_add(f, t, in->from_csid) ||
		    !rm_owed_mark(t, in->from_csid)) {
			f->ends_unexpected++;
			return VMS_DLM_RM_REFUSED;
		}
		f->ends_admitted++;
	}
	f->ends_seen++;
	if (rm_owed_complete(t))
		rm_complete(f, t);
	return VMS_DLM_RM_HANDLED;
}

/* ==========================================================================
 * 6. THE TABLE
 * ========================================================================== */
static const rm_handler_t rm_table[VMS_DLM_RM_ST__COUNT][VMS_DLM_RM_EV__COUNT] = {
	/*
	 * No tree here. Only a 0x0e opens one. A 0x0f for a tree this node is
	 * not adopting is still ANSWERED -- as every member other than the new
	 * master answers it (888 of 888 real pairs, rd vms-cab): left
	 * unanswered it stalls the sender's file system. The other three name a
	 * tree nobody handed this node, so there is nothing to act on.
	 */
	[VMS_DLM_RM_ST_FREE] = {
		[VMS_DLM_RM_EV_OPEN]   = rm_h_open,
		[VMS_DLM_RM_EV_ROLE]   = rm_h_role,
		[VMS_DLM_RM_EV_PREP]   = rm_h_refuse,
		[VMS_DLM_RM_EV_RECORD] = rm_h_refuse,
		[VMS_DLM_RM_EV_END]    = rm_h_refuse,
	},
	/*
	 * The adoption is open. A SECOND 0x0e for the same tree is refused: the
	 * engine refuses a second hand-over of a tree already being adopted,
	 * and taking it would reset the owed set under the holders' feet.
	 */
	[VMS_DLM_RM_ST_OPEN] = {
		[VMS_DLM_RM_EV_OPEN]   = rm_h_refuse,
		[VMS_DLM_RM_EV_ROLE]   = rm_h_role,
		[VMS_DLM_RM_EV_PREP]   = rm_h_prep,
		[VMS_DLM_RM_EV_RECORD] = rm_h_record,
		[VMS_DLM_RM_EV_END]    = rm_h_end,
	},
	/*
	 * The tree is held and announced. A 0x0e is a FRESH hand-over of the
	 * same tree (it moved away and came back) and opens a new slot. A 0x12
	 * or 0x13 now is a record for a transaction that is closed: refused and
	 * counted, never answered with a handle from the closed adoption.
	 */
	[VMS_DLM_RM_ST_HELD] = {
		[VMS_DLM_RM_EV_OPEN]   = rm_h_open,
		[VMS_DLM_RM_EV_ROLE]   = rm_h_role,
		[VMS_DLM_RM_EV_PREP]   = rm_h_refuse,
		[VMS_DLM_RM_EV_RECORD] = rm_h_refuse,
		[VMS_DLM_RM_EV_END]    = rm_h_refuse,
	},
};

/* ==========================================================================
 * 7. The door: one inbound step
 * ========================================================================== */

/* The table axis for a wire opcode. -1 for anything that is not a step. */
static int rm_event_of(uint8_t op)
{
	switch (op) {
	case VMS_DLM_WIREOP_RM_0E:
		return (int)VMS_DLM_RM_EV_OPEN;
	case VMS_DLM_WIREOP_RM_0F:
		return (int)VMS_DLM_RM_EV_ROLE;
	case VMS_DLM_WIREOP_RM_10:
		return (int)VMS_DLM_RM_EV_PREP;
	case VMS_DLM_WIREOP_RM_12:
		return (int)VMS_DLM_RM_EV_RECORD;
	case VMS_DLM_WIREOP_RM_13:
		return (int)VMS_DLM_RM_EV_END;
	default:
		return -1;
	}
}

/*
 * WHICH TREE DOES AN op-0x12 BELONG TO? A ROOT record (no parent) names its
 * tree directly. A SUB record names only its own resource, so the ENGINE is
 * asked which open adoption minted the parent handle at body[40:44]; a handle
 * no open adoption minted resolves to no tree, and the record is refused.
 */
static struct vms_dlm_rm_tree *rm_tree_of_record(struct vms_dlm_rm *f,
						 const struct vms_dlm_rm_lock_rec *r)
{
	struct vms_dlm_adopt_tree parent;
	struct vms_dlm_res_ident id;
	uint32_t i;

	if (r->is_root)
		return rm_slot_of(f, &r->id, VMS_DLM_RM_ST_OPEN);
	if (!f->ops->adopt_tree_of_lkid(f->ops->ctx, r->parent_master_lkid,
					&parent))
		return (struct vms_dlm_rm_tree *)0;
	rm_bzero(&id, (uint32_t)sizeof(id));
	id.group = parent.res_group;
	id.mode = parent.res_mode;
	for (i = 0u; i < VMS_DLM_NAME_MAX && parent.resnam[i] != '\0'; i++)
		id.name[i] = (uint8_t)parent.resnam[i];
	id.name_len = (uint8_t)i;
	if (id.name_len == 0u)
		return (struct vms_dlm_rm_tree *)0;
	return rm_slot_of(f, &id, VMS_DLM_RM_ST_OPEN);
}

/* The slot an event applies to, and the state to dispatch in. */
static struct vms_dlm_rm_tree *rm_dispatch_slot(struct vms_dlm_rm *f,
						const struct rm_in *in,
						int ev, uint8_t *state)
{
	struct vms_dlm_rm_tree *t;

	if (ev == (int)VMS_DLM_RM_EV_RECORD)
		t = rm_tree_of_record(f, in->rec);
	else
		t = rm_slot_any(f, &in->step->id);
	*state = (t != (struct vms_dlm_rm_tree *)0) ? t->state :
						      (uint8_t)VMS_DLM_RM_ST_FREE;
	return t;
}

/*
 * op 0x1a -- the old master's value block for ONE lock this node holds in the
 * tree (rd vms-26e). Every cell goes to the ENGINE, which checks it against the
 * lock and the adoption it really holds; this table copies the parse and the
 * connection manager's sender identification across and asserts nothing.
 */
static enum vms_dlm_rm_status rm_valblk(struct vms_dlm_rm *f,
					uint32_t from_csid,
					const uint8_t *body, uint32_t len)
{
	struct vms_dlm_rm_valblk w;
	struct vms_dlm_adopt_valblk v;
	uint32_t i;

	if (from_csid == 0u || !rm_ops_ok(f))
		return VMS_DLM_RM_REFUSED;
	if (vms_dlm_rm_valblk_parse_body(body, len, &w) != VMS_CODEC_OK) {
		f->codec_failures++;
		return VMS_DLM_RM_REFUSED;
	}
	rm_bzero(&v, (uint32_t)sizeof(v));
	v.from_csid = from_csid;
	v.master_lkid = w.master_lkid;
	v.holder_lkid = w.holder_lkid;
	v.valblk_present = w.valblk_present;
	v.valblk_seq = w.valblk_seq;
	for (i = 0u; i < VMS_DLM_VALBLK_WIRE_LEN; i++)
		v.valblk[i] = w.valblk[i];
	if (!f->ops->adopt_valblk(f->ops->ctx, &v)) {
		/* Not a tree this node is adopting -- but it may be one this
		 * node HOLDS locks in and is about to describe (rd vms-33a). */
		if (rm_ho_valblk(f, &v))
			return VMS_DLM_RM_HANDLED;
		f->valblks_refused++;
		return VMS_DLM_RM_REFUSED;
	}
	f->valblks_taken++;
	return VMS_DLM_RM_HANDLED;
}

enum vms_dlm_rm_status vms_dlm_rm_step(struct vms_dlm_rm *f, uint32_t from_csid,
				       uint8_t category, uint8_t opcode,
				       const uint8_t *body, uint32_t len)
{
	struct vms_dlm_rm_step step;
	struct vms_dlm_rm_lock_rec rec;
	struct vms_dlm_rm_tree *t;
	struct rm_in in;
	uint8_t state = (uint8_t)VMS_DLM_RM_ST_FREE;
	int ev;

	if (f == (struct vms_dlm_rm *)0 || body == (const uint8_t *)0 ||
	    len < VMS_CM_BODY_LEN)
		return VMS_DLM_RM_NOT_MINE;
	if (category != (uint8_t)VMS_DLM_CAT_REQUEST)
		return VMS_DLM_RM_NOT_MINE;
	if (opcode == (uint8_t)VMS_DLM_WIREOP_RM_1A)
		return rm_valblk(f, from_csid, body, len);
	/*
	 * op 0x11 -- some OTHER member is the new master of a tree, and THIS
	 * node owes it an op-0x13, after its own records (H2). A notification:
	 * nothing is staged whatever happens.
	 */
	if (opcode == (uint8_t)VMS_DLM_WIREOP_RM_11) {
		if (from_csid == 0u || !rm_ops_ok(f))
			return VMS_DLM_RM_REFUSED;
		if (vms_dlm_rm_step_parse_body(body, len, &step) !=
		    VMS_CODEC_OK)
			return VMS_DLM_RM_REFUSED;
		f->notifications++;
		rm_ho_fire(f, from_csid, &step);
		return VMS_DLM_RM_HANDLED;
	}
	/*
	 * op 0x14 TO A HOLDER (rd vms-bc51): the new master this node reported
	 * its locks to says it holds the tree. The new-master side never
	 * receives a 0x14 (it sends them), so this is the only 0x14 this table
	 * answers; any other is not this node's.
	 */
	if (opcode == (uint8_t)VMS_DLM_WIREOP_RM_14) {
		struct vms_dlm_res_ident hid;

		if (from_csid == 0u || !rm_ops_ok(f))
			return VMS_DLM_RM_NOT_MINE;
		if (vms_dlm_rm_held_ident(body, len, &hid) != VMS_CODEC_OK)
			return VMS_DLM_RM_NOT_MINE;
		return rm_ho_held(f, from_csid, &hid, body, len) ?
		       VMS_DLM_RM_HANDLED : VMS_DLM_RM_NOT_MINE;
	}
	ev = rm_event_of(opcode);
	if (ev < 0)
		return VMS_DLM_RM_NOT_MINE;
	/* A system that cannot be named cannot hand a tree over, hold a lock in
	 * one, or be sent an op-0x14 (spec SS4(a)). */
	if (from_csid == 0u || !rm_ops_ok(f))
		return VMS_DLM_RM_REFUSED;

	rm_bzero(&in, (uint32_t)sizeof(in));
	in.from_csid = from_csid;
	in.body = body;
	in.len = len;
	if (ev == (int)VMS_DLM_RM_EV_RECORD) {
		if (vms_dlm_rm_lock_rec_parse_body(body, len, &rec) !=
		    VMS_CODEC_OK)
			return VMS_DLM_RM_REFUSED;
		in.rec = &rec;
	} else {
		if (vms_dlm_rm_step_parse_body(body, len, &step) !=
		    VMS_CODEC_OK)
			return VMS_DLM_RM_REFUSED;
		in.step = &step;
	}

	t = rm_dispatch_slot(f, &in, ev, &state);
	return rm_table[state][ev](f, t, &in);
}

/* ==========================================================================
 * 8. The rest of the door
 * ========================================================================== */

void vms_dlm_rm_init(struct vms_dlm_rm *f, const struct vms_dlm_rm_ops *ops)
{
	if (f == (struct vms_dlm_rm *)0)
		return;
	rm_bzero(f, (uint32_t)sizeof(*f));
	f->ops = ops;
}

int vms_dlm_rm_held_ack(struct vms_dlm_rm *f, uint32_t from_csid,
			uint8_t category, uint8_t opcode,
			const uint8_t *body, uint32_t len)
{
	struct vms_dlm_res_ident id;
	uint32_t i;

	if (f == (struct vms_dlm_rm *)0 || body == (const uint8_t *)0 ||
	    len < VMS_CM_BODY_LEN || from_csid == 0u)
		return 0;
	if (category != (uint8_t)(VMS_DLM_CAT_REQUEST |
				  VMS_WIRE_RESPONSE_BIT) ||
	    opcode != (uint8_t)VMS_DLM_WIREOP_RM_ACK)
		return 0;
	/*
	 * A real 82/15 is the request echoed, so it still names the tree -- the
	 * only correlation available, because the connection manager's own
	 * transaction token is not surfaced to the DLM today (the same note
	 * dlm_arm_handle_reply carries). An answer that names a tree this node
	 * really announced TO THAT SYSTEM is the answer to that announcement.
	 */
	if (vms_dlm_rm_ack_ident(body, len, &id) != VMS_CODEC_OK)
		return 0;
	for (i = 0u; i < VMS_DLM_RM_TREES; i++) {
		struct vms_dlm_rm_tree *t = &f->tree[i];

		if (t->state != (uint8_t)VMS_DLM_RM_ST_HELD ||
		    t->held_sent == 0u || !rm_owed_has(t, from_csid))
			continue;
		if (!rm_ident_eq(&t->id, &id))
			continue;
		f->acks_received++;
		return 1;
	}
	return 0;
}

void vms_dlm_rm_notified(struct vms_dlm_rm *f)
{
	if (f != (struct vms_dlm_rm *)0)
		f->notifications++;
}

int vms_dlm_rm_ho_answer(struct vms_dlm_rm *f, uint32_t from_csid,
			 uint8_t category, uint8_t opcode,
			 const uint8_t *body, uint32_t len)
{
	struct vms_dlm_rm_lock_grant g;
	struct vms_dlm_ho_tree *h = (struct vms_dlm_ho_tree *)0;
	uint32_t i;

	if (f == (struct vms_dlm_rm *)0 || body == (const uint8_t *)0 ||
	    len < VMS_CM_BODY_LEN || from_csid == 0u || !rm_ho_ok(f))
		return 0;
	if (category != (uint8_t)(VMS_DLM_CAT_REQUEST |
				  VMS_WIRE_RESPONSE_BIT) ||
	    opcode != (uint8_t)VMS_DLM_WIREOP_ENQ)
		return 0;
	if (vms_dlm_rm_lock_grant_parse_body(body, len, &g) != VMS_CODEC_OK)
		return 0;
	for (i = 0u; i < VMS_DLM_HO_TREES; i++) {
		if (f->ho[i].state == (uint8_t)VMS_DLM_HO_ST_AWAIT &&
		    f->ho[i].new_master == from_csid &&
		    f->ho[i].await_lkid == g.holder_lkid) {
			h = &f->ho[i];
			break;
		}
	}
	if (h == (struct vms_dlm_ho_tree *)0)
		return 0;
	/*
	 * THE REPLACEMENT. The proxy now names the new master and the handle
	 * it minted -- the only write the hand-over makes, and only when the
	 * answer is a grant and the engine still finds the lock naming the old
	 * master. Anything else STOPS the hand-over (the header says why).
	 */
	if (!g.granted ||
	    !f->ops->ho_rehome(f->ops->ctx, g.holder_lkid,
			       h->tree.old_master_csid, h->new_master,
			       g.master_lkid)) {
		f->ho_answers_refused++;
		rm_say(f, "%DLM, a tree's new master did not grant a lock this "
			  "node described, or the lock moved: the hand-over is "
			  "stopped (see the DLM counters)");
		rm_ho_free(h);
		return 1;
	}
	f->ho_answers++;
	h->records++;
	h->await_lkid = 0u;
	rm_ho_pump(f, h);
	return 1;
}

uint32_t vms_dlm_rm_ho_in_state(const struct vms_dlm_rm *f,
				enum vms_dlm_ho_state st)
{
	uint32_t i, n = 0u;

	if (f == (const struct vms_dlm_rm *)0)
		return 0u;
	for (i = 0u; i < VMS_DLM_HO_TREES; i++) {
		if (f->ho[i].state == (uint8_t)st)
			n++;
	}
	return n;
}

void vms_dlm_rm_member_departed(struct vms_dlm_rm *f, uint32_t csid)
{
	uint32_t i;

	if (f == (struct vms_dlm_rm *)0 || csid == 0u || !rm_ops_ok(f))
		return;
	/*
	 * THE FAILOVER REBUILD (rd vms-874f). A tree whose records are going to
	 * the system that left has nobody to answer them: stopped, counted.
	 * Then the departed system is recorded as a master whose trees this
	 * node may hold locks in, and the rebuild is kicked (it waits, inside,
	 * for a directory it can resolve).
	 */
	for (i = 0u; i < VMS_DLM_RB_TREES; i++) {
		if (f->rb[i].state == (uint8_t)VMS_DLM_RB_ST_AWAIT &&
		    f->rb[i].dst == csid) {
			f->rb_dst_departed++;
			rm_rb_stop(f, &f->rb[i], "%DLM, the system a rebuild "
						 "was reporting to left: that "
						 "tree's rebuild is stopped");
		}
	}
	for (i = 0u; i < VMS_DLM_RB_DEPARTED; i++) {
		if (f->rb_departed[i] == csid)
			break;
	}
	if (i == VMS_DLM_RB_DEPARTED) {
		for (i = 0u; i < VMS_DLM_RB_DEPARTED; i++) {
			if (f->rb_departed[i] == 0u) {
				f->rb_departed[i] = csid;
				f->rb_departures++;
				break;
			}
		}
		if (i == VMS_DLM_RB_DEPARTED) {
			f->rb_departed_full++;
			rm_say(f, "%DLM, too many masters left at once to track: "
				  "this node's locks in one departed master's "
				  "trees are not rebuilt");
			rm_rb_end_departed(f, csid);
		}
	}
	/* A hand-over whose NEW master left has nobody to report to. One
	 * whose OLD master left goes on: the new master still waits for it. */
	for (i = 0u; i < VMS_DLM_HO_TREES; i++) {
		if (f->ho[i].state != (uint8_t)VMS_DLM_HO_ST_FREE &&
		    f->ho[i].new_master == csid) {
			/* An ENDED slot's hand-over is complete: nothing stopped. */
			if (f->ho[i].state != (uint8_t)VMS_DLM_HO_ST_ENDED)
				f->ho_departed++;
			rm_ho_free(&f->ho[i]);
		}
	}
	for (i = 0u; i < VMS_DLM_RM_TREES; i++) {
		struct vms_dlm_rm_tree *t = &f->tree[i];

		if (t->state != (uint8_t)VMS_DLM_RM_ST_OPEN)
			continue;
		if (!rm_owed_strike(t, csid))
			continue;
		f->departures_struck++;
		/* The tree may have been waiting only for the system that just
		 * left. An owed set emptied by departures is NOT completed:
		 * nobody is left to announce it to, and `adopt_end` would
		 * report a tree no member asked for. */
		if (rm_owed_complete(t))
			rm_complete(f, t);
	}
	vms_dlm_rm_rb_kick(f);
}

int vms_dlm_rm_is_new_master(const struct vms_dlm_rm *f,
			     const struct vms_dlm_res_ident *id)
{
	uint32_t i;

	if (f == (const struct vms_dlm_rm *)0 ||
	    id == (const struct vms_dlm_res_ident *)0 || id->name_len == 0u)
		return 0;
	/* Scans for an OPEN match specifically, and not "the first slot naming
	 * this tree": the role is "an adoption of it is open HERE, now". */
	for (i = 0u; i < VMS_DLM_RM_TREES; i++) {
		if (f->tree[i].state == (uint8_t)VMS_DLM_RM_ST_OPEN &&
		    rm_ident_eq(&f->tree[i].id, id))
			return 1;
	}
	return 0;
}

const struct vms_dlm_rm_tree *
vms_dlm_rm_find(const struct vms_dlm_rm *f, const struct vms_dlm_res_ident *id)
{
	uint32_t i;

	if (f == (const struct vms_dlm_rm *)0 ||
	    id == (const struct vms_dlm_res_ident *)0 || id->name_len == 0u)
		return (const struct vms_dlm_rm_tree *)0;
	for (i = 0u; i < VMS_DLM_RM_TREES; i++) {
		if (f->tree[i].state != (uint8_t)VMS_DLM_RM_ST_FREE &&
		    rm_ident_eq(&f->tree[i].id, id))
			return &f->tree[i];
	}
	return (const struct vms_dlm_rm_tree *)0;
}

uint32_t vms_dlm_rm_trees_in_state(const struct vms_dlm_rm *f,
				   enum vms_dlm_rm_state st)
{
	uint32_t i, n = 0u;

	if (f == (const struct vms_dlm_rm *)0)
		return 0u;
	for (i = 0u; i < VMS_DLM_RM_TREES; i++) {
		if (f->tree[i].state == (uint8_t)st)
			n++;
	}
	return n;
}

/* ==========================================================================
 * 7b. THE FAILOVER REBUILD'S PUBLIC DOORS (rd vms-874f)
 * ========================================================================== */

void vms_dlm_rm_rb_kick(struct vms_dlm_rm *f)
{
	struct vms_dlm_adopt_tree skip[VMS_DLM_RB_TREES];
	struct vms_dlm_adopt_tree t;
	uint32_t i, k, n;

	if (f == (struct vms_dlm_rm *)0)
		return;
	for (i = 0u; i < VMS_DLM_RB_DEPARTED && f->rb_departed[i] == 0u; i++)
		;
	if (i == VMS_DLM_RB_DEPARTED)
		return;                       /* nobody left: nothing to do */
	if (!rm_rb_ok(f)) {
		f->rb_unbound++;
		/* No rebuild can run: no survivor waits for one (rd vms-1b68). */
		for (i = 0u; i < VMS_DLM_RB_DEPARTED; i++) {
			if (f->rb_departed[i] != 0u)
				rm_rb_end_departed(f, f->rb_departed[i]);
		}
		return;
	}
	/*
	 * rd vms-5d6: QUORUM IS LOST. The cluster blocks lock activity until
	 * quorum is regained, and a rebuild is lock activity: outside a state
	 * transition's rebuild window nothing is taken up -- no tree started,
	 * none stopped, no survivor ended. The departed masters stay recorded
	 * and their survivors stay queued; the window of the transition that
	 * regains quorum re-sends them. (Inside an open window the records go
	 * as always: real VMS sent its op-0x08s in the departure transition
	 * that left it without quorum -- vms-0db arm B.)
	 */
	if (!f->rb_window_open &&
	    f->ops->rb_quorum_hang != (int (*)(void *))0 &&
	    f->ops->rb_quorum_hang(f->ops->ctx)) {
		f->rb_quorum_waits++;
		return;
	}
	if (!f->ops->rb_ready(f->ops->ctx))
		return;                       /* no directory yet: wait      */
	for (i = 0u; i < VMS_DLM_RB_DEPARTED; i++) {
		uint32_t dep = f->rb_departed[i];

		if (dep == 0u)
			continue;
		for (;;) {
			struct vms_dlm_rb_tree *slot =
				(struct vms_dlm_rb_tree *)0;

			for (k = 0u, n = 0u; k < VMS_DLM_RB_TREES; k++) {
				if (f->rb[k].state ==
				    (uint8_t)VMS_DLM_RB_ST_FREE) {
					if (slot == (struct vms_dlm_rb_tree *)0)
						slot = &f->rb[k];
				} else if (f->rb[k].tree.old_master_csid ==
					   dep) {
					skip[n++] = f->rb[k].tree;
				}
			}
			if (!f->ops->rb_tree_next(f->ops->ctx, dep, skip, n,
						  &t)) {
				rm_rb_forget_departed(f, i);
				break;
			}
			if (slot == (struct vms_dlm_rb_tree *)0) {
				f->rb_no_slot++;
				return;       /* a finishing tree kicks again */
			}
			rm_rb_start(f, slot, &t);
		}
	}
}

int vms_dlm_rm_rb_answer(struct vms_dlm_rm *f, uint32_t from_csid,
			 uint8_t category, uint8_t opcode,
			 const uint8_t *body, uint32_t len)
{
	struct vms_dlm_rm_lock_grant g;
	struct vms_dlm_rb_tree *t = (struct vms_dlm_rb_tree *)0;
	uint32_t i;

	if (f == (struct vms_dlm_rm *)0 || body == (const uint8_t *)0 ||
	    len < VMS_CM_BODY_LEN || from_csid == 0u || !rm_rb_ok(f))
		return 0;
	if (category != (uint8_t)(VMS_DLM_CAT_REQUEST |
				  VMS_WIRE_RESPONSE_BIT) ||
	    opcode != (uint8_t)VMS_DLM_WIREOP_ENQ)
		return 0;
	if (vms_dlm_rm_lock_grant_parse_body(body, len, &g) != VMS_CODEC_OK)
		return 0;
	for (i = 0u; i < VMS_DLM_RB_TREES; i++) {
		if (f->rb[i].state == (uint8_t)VMS_DLM_RB_ST_AWAIT &&
		    f->rb[i].dst == from_csid &&
		    f->rb[i].await_lkid == g.holder_lkid) {
			t = &f->rb[i];
			break;
		}
	}
	if (t == (struct vms_dlm_rb_tree *)0)
		return 0;

	/* 0xf9: THIS NODE now masters the tree -- only ever the answer to the
	 * tree's first ROOT record (149 of 149 real ones). No sub follows. */
	if (g.outcome == (uint8_t)VMS_DLM_DIR_YOU_MASTER && t->await_root &&
	    t->records == 0u) {
		if (!rm_rb_become_master(f, t)) {
			rm_rb_stop(f, t, "%DLM, told to master a tree whose "
					 "master left, and the adoption could "
					 "not be made: not rebuilt");
		} else {
			rm_rb_free(t);
		}
		vms_dlm_rm_rb_kick(f);
		return 1;
	}
	/* 0xfa: the answerer masters it and minted the handle. Anything else --
	 * or a lock the engine will not re-home -- STOPS the tree. */
	if (!g.granted ||
	    !f->ops->ho_rehome(f->ops->ctx, g.holder_lkid,
			       t->tree.old_master_csid, t->dst,
			       g.master_lkid)) {
		f->rb_answers_refused++;
		rm_rb_stop(f, t, "%DLM, a rebuild record was not granted, or "
				 "the lock moved: that tree's rebuild is "
				 "stopped (see the DLM counters)");
		vms_dlm_rm_rb_kick(f);
		return 1;
	}
	f->rb_answers++;
	t->records++;
	t->await_lkid = 0u;
	rm_rb_pump(f, t);
	if (t->state == (uint8_t)VMS_DLM_RB_ST_FREE)
		vms_dlm_rm_rb_kick(f);
	return 1;
}

enum vms_dlm_rm_status vms_dlm_rm_rb_record(struct vms_dlm_rm *f,
					    uint32_t from_csid,
					    const uint8_t *body, uint32_t len)
{
	struct vms_dlm_rm_lock_rec w;
	struct vms_dlm_adopt_lock_rec r;
	struct vms_dlm_adopt_lock_result res;
	struct vms_dlm_rm_lock_answer a;
	uint32_t i;

	if (f == (struct vms_dlm_rm *)0 || body == (const uint8_t *)0 ||
	    !rm_rb_ok(f))
		return VMS_DLM_RM_NOT_MINE;
	if (vms_dlm_rb_rec_parse_body(body, len, &w) != VMS_CODEC_OK)
		return VMS_DLM_RM_NOT_MINE;
	/* A ROOT is ours to serve only for a tree this node came to master by
	 * a rebuild; any other is a directory lookup (rd vms-629). */
	if (w.is_root && !rm_rbm_has(f, &w.id))
		return VMS_DLM_RM_NOT_MINE;
	if (from_csid == 0u || !rm_is_member(f, from_csid)) {
		f->rb_in_refused++;
		return VMS_DLM_RM_REFUSED;
	}
	rm_bzero(&r, (uint32_t)sizeof(r));
	for (i = 0u; i < w.id.name_len && i < sizeof(r.resnam); i++)
		r.resnam[i] = (char)w.id.name[i];
	r.resnam_len = w.id.name_len;
	r.holder_csid = from_csid;
	r.holder_lkid = w.holder_lkid;
	r.parent_master_lkid = w.parent_master_lkid;
	r.res_group = w.id.group;
	r.res_mode = w.id.mode;
	r.ident_valid = 1u;
	r.granted_mode = w.granted_mode;
	r.requested_mode = w.requested_mode;
	r.queue_state = w.queue_state;             /* rd vms-0db */
	r.valblk_present = w.valblk_present;
	r.valblk_seq = w.valblk_seq;
	for (i = 0u; i < VMS_DLM_VALBLK_LEN && i < VMS_DLM_VALBLK_WIRE_LEN; i++)
		r.valblk[i] = w.valblk[i];
	rm_bzero(&res, (uint32_t)sizeof(res));
	if (!f->ops->rb_install(f->ops->ctx, &r, &res) ||
	    res.master_lkid == 0u) {
		f->rb_in_refused++;
		rm_say(f, "%DLM, a surviving system's rebuild record could not "
			  "be installed here: not answered (see the DLM "
			  "counters)");
		return VMS_DLM_RM_REFUSED;
	}
	/* THE ANSWER, off what the engine created (the 0x12 grant's rule). */
	rm_bzero(&a, (uint32_t)sizeof(a));
	a.master_lkid = res.master_lkid;
	a.valblk_present = res.valblk_present;
	a.valblk_seq = res.valblk_seq;
	for (i = 0u; i < VMS_DLM_VALBLK_WIRE_LEN && i < VMS_DLM_VALBLK_LEN; i++)
		a.valblk[i] = res.valblk[i];
	if (vms_dlm_rm_lock_answer_build(body, len, &a, f->txframe,
					 (uint32_t)sizeof(f->txframe),
					 (uint32_t *)0) != VMS_CODEC_OK) {
		f->codec_failures++;
		return VMS_DLM_RM_REFUSED;
	}
	if (f->ops->stage_reply(f->ops->ctx, f->txframe + VMS_OFF_SYSAP_BODY,
				VMS_CM_BODY_LEN) != 0) {
		f->rb_in_refused++;
		return VMS_DLM_RM_REFUSED;
	}
	f->rb_in_installed++;
	return VMS_DLM_RM_HANDLED;
}

void vms_dlm_rm_rb_transition_begin(struct vms_dlm_rm *f)
{
	uint32_t i;

	if (f == (struct vms_dlm_rm *)0)
		return;
	for (i = 0u; i < VMS_DLM_RB_TREES; i++)
		rm_bzero(&f->rbm[i], (uint32_t)sizeof(f->rbm[i]));
}

/* ==========================================================================
 * 7c. THE REBUILD WINDOW (rd vms-2fa) -- the barrier's own state, told here.
 * ========================================================================== */

uint32_t vms_dlm_rb_release_step(uint32_t own_lockdirwt)
{
	return own_lockdirwt != 0u ? VMS_DLM_RB_REL_WEIGHTED
				   : VMS_DLM_RB_REL_UNWEIGHTED;
}

void vms_dlm_rm_rb_barrier_released(struct vms_dlm_rm *f, uint32_t step,
				    uint32_t own_lockdirwt, uint32_t now_ms)
{
	if (f == (struct vms_dlm_rm *)0)
		return;
	if (step != vms_dlm_rb_release_step(own_lockdirwt)) {
		/* Before R nothing may go; after it, R+1 is released only once
		 * every record was answered (the barrier held it), so nothing
		 * is in flight to strand. A late answer finds the window shut
		 * and its tree's next record is stopped, never sent. */
		vms_dlm_rm_rb_window_close(f);
		return;
	}
	if (!f->rb_window_open) {
		f->rb_window_open = 1u;
		f->rb_window_step = (uint8_t)step;
		f->rb_window_opened_ms = now_ms;
		f->rb_windows_opened++;
	}
	/* THE RECORDS GO NOW: every orphaned tree of ours is taken up while
	 * the barrier is between release R and this node's next frame. */
	vms_dlm_rm_rb_kick(f);
}

void vms_dlm_rm_rb_window_close(struct vms_dlm_rm *f)
{
	if (f == (struct vms_dlm_rm *)0)
		return;
	f->rb_window_open = 0u;
	f->rb_window_step = 0u;
	/* rd vms-1b68: every survivor's record that was coming is in -- the
	 * waiters this node now masters are decided once. */
	if (f->ops != (const struct vms_dlm_rm_ops *)0 &&
	    f->ops->rb_settle != (void (*)(void *))0)
		f->ops->rb_settle(f->ops->ctx);
}

int vms_dlm_rm_rb_window_open(const struct vms_dlm_rm *f)
{
	return (f != (const struct vms_dlm_rm *)0 && f->rb_window_open) ? 1 : 0;
}

uint32_t vms_dlm_rm_rb_outstanding(const struct vms_dlm_rm *f)
{
	return vms_dlm_rm_rb_in_state(f, VMS_DLM_RB_ST_AWAIT);
}

uint32_t vms_dlm_rm_rb_expire(struct vms_dlm_rm *f, uint32_t now_ms,
			      uint32_t limit_ms)
{
	uint32_t i, n = 0u;

	if (f == (struct vms_dlm_rm *)0 || !f->rb_window_open ||
	    limit_ms == 0u ||
	    (uint32_t)(now_ms - f->rb_window_opened_ms) < limit_ms)
		return 0u;
	for (i = 0u; i < VMS_DLM_RB_TREES; i++) {
		if (f->rb[i].state != (uint8_t)VMS_DLM_RB_ST_AWAIT)
			continue;
		f->rb_answer_expired++;
		rm_rb_stop(f, &f->rb[i], "%DLM, a rebuild record went "
					 "unanswered for the cluster's "
					 "reconnection interval: that tree's "
					 "rebuild is stopped and the state "
					 "transition goes on (see the DLM "
					 "counters)");
		n++;
	}
	return n;
}

/* ==========================================================================
 * 7d. THE DIRECTORY RE-REGISTRATION (rd vms-fdeb) -- a MASTER's op-0x0d.
 *
 * The header states the grounding. Everything put on the wire is read from the
 * engine at the moment the record is built (dr_next): the identity and hash
 * from the RSB, the destination from the weight vector in force. The slot keeps
 * a copy only to recognise the answer.
 * ========================================================================== */

static int rm_dr_ok(const struct vms_dlm_rm *f)
{
	return f != (const struct vms_dlm_rm *)0 &&
	       f->ops != (const struct vms_dlm_rm_ops *)0 &&
	       f->ops->send != 0 && f->ops->dr_next != 0 &&
	       f->ops->dr_told != 0;
}

static void rm_dr_free_all(struct vms_dlm_rm *f)
{
	uint32_t i;

	for (i = 0u; i < VMS_DLM_DR_WINDOW; i++) {
		if (f->dr[i].state == (uint8_t)VMS_DLM_DR_ST_AWAIT)
			f->dr_abandoned++;
		rm_bzero(&f->dr[i], (uint32_t)sizeof(f->dr[i]));
	}
}

static void rm_dr_stop(struct vms_dlm_rm *f, const char *why)
{
	if (!f->dr_stopped)
		rm_say(f, why);
	f->dr_stopped = 1u;
}

/* Fill every free slot with the next resource owed a record. */
static void rm_dr_pump(struct vms_dlm_rm *f)
{
	struct vms_dlm_res_ident skip[VMS_DLM_DR_WINDOW];
	struct vms_dlm_res_ident id;
	uint32_t i, n_skip, dir;
	uint32_t written = 0u;

	while (f->dr_open && !f->dr_stopped) {
		struct vms_dlm_dr_slot *slot = (struct vms_dlm_dr_slot *)0;

		n_skip = 0u;
		for (i = 0u; i < VMS_DLM_DR_WINDOW; i++) {
			if (f->dr[i].state == (uint8_t)VMS_DLM_DR_ST_AWAIT)
				skip[n_skip++] = f->dr[i].id;
			else if (slot == (struct vms_dlm_dr_slot *)0)
				slot = &f->dr[i];
		}
		if (slot == (struct vms_dlm_dr_slot *)0)
			return;   /* the window is full; an answer refills it */
		dir = 0u;
		rm_bzero(&id, (uint32_t)sizeof(id));
		if (!f->ops->dr_next(f->ops->ctx, skip, n_skip, &id, &dir))
			return;   /* nothing more is owed a record */
		if (dir == 0u ||
		    vms_dlm_dir_reg_build(&id, f->txframe,
					  (uint32_t)sizeof(f->txframe),
					  &written) != VMS_CODEC_OK) {
			f->dr_codec_failures++;
			rm_dr_stop(f, "%DLM, a directory re-registration could "
				      "not be built: no more are sent in this "
				      "transition (see the DLM counters)");
			return;
		}
		if (f->ops->send(f->ops->ctx, dir,
				 f->txframe + VMS_OFF_SYSAP_BODY,
				 VMS_CM_BODY_LEN) != 0) {
			f->dr_send_failed++;
			rm_dr_stop(f, "%DLM, a directory re-registration could "
				      "not be sent: no more are sent in this "
				      "transition (see the DLM counters)");
			return;
		}
		slot->state = (uint8_t)VMS_DLM_DR_ST_AWAIT;
		slot->dst = dir;
		slot->id = id;
		f->dr_sent++;
	}
}

void vms_dlm_rm_dr_close(struct vms_dlm_rm *f)
{
	if (f == (struct vms_dlm_rm *)0)
		return;
	rm_dr_free_all(f);
	f->dr_open = 0u;
	f->dr_stopped = 0u;
}

void vms_dlm_rm_dr_barrier_released(struct vms_dlm_rm *f, uint32_t step,
				    uint32_t now_ms)
{
	if (f == (struct vms_dlm_rm *)0)
		return;
	if (step != VMS_DLM_DR_REL_STEP) {
		/* Release 5 goes only once every record was answered (the
		 * barrier held it), so nothing is in flight to strand. */
		vms_dlm_rm_dr_close(f);
		return;
	}
	if (!rm_dr_ok(f)) {
		f->dr_unbound++;
		return;
	}
	if (!f->dr_open) {
		rm_dr_free_all(f);
		f->dr_open = 1u;
		f->dr_stopped = 0u;
		f->dr_opened_ms = now_ms;
		f->dr_windows_opened++;
	}
	rm_dr_pump(f);
}

int vms_dlm_rm_dr_answer(struct vms_dlm_rm *f, uint32_t from_csid,
			 uint8_t category, uint8_t opcode,
			 const uint8_t *body, uint32_t len)
{
	struct vms_dlm_dir_reg r;
	uint8_t stamp = 0u;
	uint32_t i;

	if (f == (struct vms_dlm_rm *)0 || body == (const uint8_t *)0 ||
	    from_csid == 0u || !rm_dr_ok(f))
		return 0;
	if (category != (uint8_t)(VMS_DLM_CAT_REQUEST |
				  VMS_WIRE_RESPONSE_BIT) ||
	    opcode != (uint8_t)VMS_DLM_WIREOP_REBUILD)
		return 0;
	if (vms_dlm_dir_reg_answer_parse_body(body, len, &r, &stamp) !=
	    VMS_CODEC_OK)
		return 0;
	for (i = 0u; i < VMS_DLM_DR_WINDOW; i++) {
		struct vms_dlm_dr_slot *s = &f->dr[i];

		if (s->state != (uint8_t)VMS_DLM_DR_ST_AWAIT ||
		    s->dst != from_csid || s->id.hash != r.id.hash ||
		    !rm_ident_eq(&s->id, &r.id))
			continue;
		if (stamp != (uint8_t)VMS_DLM_RESULT_STAMP_REBUILD) {
			/* Never seen from a real directory: the entry is not
			 * taken as held, and nothing more is sent. */
			f->dr_answers_odd++;
			rm_bzero(s, (uint32_t)sizeof(*s));
			rm_dr_stop(f, "%DLM, a directory answered a "
				      "re-registration with an outcome this "
				      "node does not know: no more are sent in "
				      "this transition");
			return 1;
		}
		f->dr_answers++;
		if (f->ops->dr_told(f->ops->ctx, &s->id, s->dst))
			f->dr_told++;
		rm_bzero(s, (uint32_t)sizeof(*s));
		rm_dr_pump(f);
		return 1;
	}
	return 0;
}

uint32_t vms_dlm_rm_dr_outstanding(const struct vms_dlm_rm *f)
{
	uint32_t i, n = 0u;

	if (f == (const struct vms_dlm_rm *)0)
		return 0u;
	for (i = 0u; i < VMS_DLM_DR_WINDOW; i++) {
		if (f->dr[i].state == (uint8_t)VMS_DLM_DR_ST_AWAIT)
			n++;
	}
	return n;
}

uint32_t vms_dlm_rm_dr_expire(struct vms_dlm_rm *f, uint32_t now_ms,
			      uint32_t limit_ms)
{
	uint32_t i, n = 0u;

	if (f == (struct vms_dlm_rm *)0 || !f->dr_open || limit_ms == 0u ||
	    (uint32_t)(now_ms - f->dr_opened_ms) < limit_ms)
		return 0u;
	for (i = 0u; i < VMS_DLM_DR_WINDOW; i++) {
		if (f->dr[i].state != (uint8_t)VMS_DLM_DR_ST_AWAIT)
			continue;
		f->dr_expired++;
		rm_bzero(&f->dr[i], (uint32_t)sizeof(f->dr[i]));
		n++;
	}
	if (n != 0u)
		rm_dr_stop(f, "%DLM, a directory re-registration went "
			      "unanswered for the cluster's reconnection "
			      "interval: no more are sent and the state "
			      "transition goes on (see the DLM counters)");
	return n;
}

uint32_t vms_dlm_rm_rb_in_state(const struct vms_dlm_rm *f,
				enum vms_dlm_rb_state st)
{
	uint32_t i, n = 0u;

	if (f == (const struct vms_dlm_rm *)0)
		return 0u;
	for (i = 0u; i < VMS_DLM_RB_TREES; i++) {
		if (f->rb[i].state == (uint8_t)st)
			n++;
	}
	return n;
}

uint32_t vms_dlm_rm_rb_stopped(const struct vms_dlm_rm *f)
{
	if (f == (const struct vms_dlm_rm *)0)
		return 0u;
	return f->rb_departed_full + f->rb_unbound + f->rb_records_unsent +
	       f->rb_answers_refused + f->rb_master_refused +
	       f->rb_unaddressable + f->rb_dst_departed + f->rb_in_refused +
	       f->rb_out_of_window + f->rb_answer_expired;
}
