#!/bin/sh
#
# host_defects.sh - the R1 host-side mutation manifest for
# tests/cluster/host (vms-8e7).
#
# WHY THIS EXISTS
#
# tests/qemu/facility_defects.sh proves the QEMU/real-/dev/vms executive
# facilities can go red under an injected defect. The 46 R1 host suites in
# THIS directory (tests/cluster/host/) had NO analogous gate: nothing proved
# a single one of them could ever go red. A suite that has never been shown
# capable of failing is not a control, it is a tautology with printf calls.
#
# This file is the FIRST INCREMENT of that gate: one minimal defect, so the
# pattern exists and every later Bucket D/E TU can be added the same way --
# one DEFECTS entry, one `defect_field` case, one `apply_edit` case, one
# `/* negctl: <name> */` anchor above the assertion(s) it names.
#
# SHAPE, DELIBERATELY BORROWED FROM tests/qemu/facility_defects.sh
#
# Same idiom (DEFECTS list, a per-defect `case` exposing facility/targets/
# suites_red/isolation/why/require_fail, an `apply` subcommand that sed(1)s
# the source and PROVES the edit landed by comparing against a pristine copy,
# a `list` subcommand, and a `selftest` that applies to a throwaway copy and
# asserts the anchor still matches) -- but HOST-NATIVE: no QEMU, no /dev/vms,
# no vms.ko. tests/cluster/host builds with a plain host C compiler against
# src/kernel-core alone (see tests/cluster/host/CMakeLists.txt's own header),
# so the driver that actually EXECUTES a mutation
# (tests/cluster/host/run_host_negctl.sh) is a cmake build + run, not a QEMU
# boot. THIS FILE, like facility_defects.sh, is otherwise STATIC: `list`,
# `field` and the injection half of `apply` touch no suite and prove nothing
# about what goes red. Only run_host_negctl.sh executes anything.
#
# NOT PORTED (deliberately, this increment): the coverage/floor/scope-out
# machinery (facility_defects.sh's cmd_coverage, the count floor, the
# SCOPE_OUT_* declarations). With one defect there is nothing to floor or
# scope; that machinery belongs to the item that grows DEFECTS to cover the
# other 17 Bucket D/E TUs.
#
# THE ONE DEFECT (vms-8e7)
#
#   coord-genesis-refusal-uncounted   src/kernel-core/vms_cnxman_coord_fsm.c
#   drops the `c->genesis_refused_noquorum++;` counter bump inside the
#   NO_QUORUM refusal branch of cnxman_coord_found()'s genesis path. The
#   refusal itself (coord_found_refuse(..., CNXMAN_COORD_REF_NO_QUORUM, ...))
#   is UNTOUCHED -- a node that may not found still refuses to found -- only
#   the anti-LARP tripwire that counts how many times it refused goes silent.
#   That is exactly the shape of defect this suite's own header warns about:
#   "a thousand refusals must still be a thousand refusals -- nothing
#   accumulates toward a mint", proven only by a counter nobody would notice
#   is wrong from the refusal's rc/state/CLUB-unchanged side alone.
#
# GROWN (vms-55e) to six more Bucket-D TUs, each the same shape: one minimal
# single-property mutation, isolated to ONE existing R1 suite, with its
# require_fail set MEASURED (not guessed) against a real host build --
#
#   codec-vc-zero-incarnation-not-refused    vms_cluster_codec_vc.c
#   codec-cm-short-body-not-refused          vms_cluster_codec_cm.c
#   codec-blk-no-trailer-not-honest          vms_cluster_codec_blk.c
#   barrier-bit0-uncounted                   vms_cnxman_barrier_fsm.c
#   phase2-count-mismatch-uncounted          vms_cnxman_phase2.c
#   recnx-last-gasp-uncounted                vms_cnxman_recnx_fsm.c
#   ldwv-refusal-uncounted                   vms_dlm_ldwv.c
#   dlm-dir-remove-by-anyone                 vms_dlm_dir.c   (rd vms-8219)
#   dlm-learner-unbounded                    vms_lock.c      (rd vms-4e9)
#   dlm-own-directory-not-consulted          vms_lock.c      (rd vms-025)
#   dlm-dir-matched-by-name-alone            vms_dlm_dir.c   (rd vms-b5b0)
#
# (vms_dlm_ldwv.c above -- FC-P4.3's Lock Directory Weight Vector -- was the
# seventh TU named by the item that grew this manifest; see its own defect
# entry below for the shape.)
#
# GROWN (vms-b2a) to Bucket E: the ten MSCP/DLM TUs (vms_cluster_codec_dlm.c,
# vms_dlm_scs_fsm.c, vms_cluster_codec_mscp.c, vms_mscp_cl.c,
# vms_mscp_cl_conn_fsm.c, vms_mscp_cl_fsm.c, vms_mscp_cl_io_fsm.c,
# vms_mscp_srv.c, vms_mscp_srv_fsm.c, vms_mscp_srv_io.c). Three of these
# (vms_mscp_cl.c, vms_mscp_srv.c, vms_mscp_srv_io.c) are GLUE that names
# exec_kbackend.h and so is never compiled by any host target -- their
# existing suites (test_mscp_cl.c, test_mscp_srv.c) instead source-scan the
# SHIPPING file at runtime (the same two-proof shape test_cnxman_glue.c
# established). For those three, apply_edit inserts one forbidden substring
# rather than disarming a guard: the suite's own NEGATIVE half already reads
# "this substring must NEVER appear in the glue" (the pure layer must own
# the property, not the fork-context glue), so making it appear is the
# minimal single-property injection for a file nothing ever compiles here.
#
#   dlm-lkid-guard-disabled              vms_cluster_codec_dlm.c
#   dlm-requester-hash-refusal-uncounted vms_dlm_scs_fsm.c
#   codec-mscp-gus-tail2-invented        vms_cluster_codec_mscp.c
#   mscp-cl-glue-device-name-leaked      vms_mscp_cl.c
#   mscp-cl-conn-refusal-uncounted       vms_mscp_cl_conn_fsm.c
#   mscp-cl-fsm-unit-uncounted           vms_mscp_cl_fsm.c
#   mscp-cl-io-empty-cell-uncounted      vms_mscp_cl_io_fsm.c
#   mscp-srv-glue-end-message-leaked     vms_mscp_srv.c
#   mscp-srv-fsm-writeprotect-uncounted  vms_mscp_srv_fsm.c
#   mscp-srv-io-worker-registers-handler vms_mscp_srv_io.c
#
# GROWN (vms-4f0) with the defect that BLOCKED CN=3 against a real OpenVMS VAX
# V7.3 -- a member that does not answer the coordinator's op-0x12 relay:
#
#   join-relay-unanswered                vms_cnxman_join_fsm.c
#
# GROWN (vms-6d3d) with the COLD-FORMATION vote sum, the property that decides
# whether an executive may mint a cluster system id:
#
#   quorum-form-set-ignores-peers        vms_cnxman_quorum.c
#   makes cnxman_quorum_form_set() sum only the LOCAL system's votes, i.e.
#   restores the pre-vms-6d3d rule that a node may found only a cluster its
#   OWN votes already carry. Every refusal in the negctl suite still holds
#   (a lone or non-voting node still founds nothing); what goes is the
#   documented two-node VMScluster -- VOTES=1 / EXPECTED_VOTES=2 on both --
#   which two real OpenVMS VAX V7.3 systems do form
#   (tests/lab/captures/vms-6d3d-coldform-ev2-20260924/) and which no pair of
#   OVMX nodes could form under the old rule.
#
# GROWN (vms-1ac) with the four properties of an admission this node
# COORDINATES -- the defect class that bugchecked a real OpenVMS VAX V7.3:
#
#   coord-relay-epoch-advanced-early      vms_cnxman_coord_fsm.c
#   coord-membrec-epoch-zero              vms_cnxman_coord_fsm.c
#   coord-admission-not-selected-disarmed vms_cnxman_coord_fsm.c
#   coord-admission-open-gate-disarmed    vms_cnxman_coord_fsm.c
#
# GROWN (vms-f297) with the Phase 1 cells an OVMX coordinator now carries to a
# real VAX member, and the cluster facts behind them:
#
#   coord-open-cells-not-attached         vms_cnxman_coord_fsm.c
#   coord-open-withhold-disarmed          vms_cnxman_coord_fsm.c
#   club-open-facts-unlearned             vms_cnxman_barrier_fsm.c
#   removal-pair-not-rederived            vms_cnxman_phase2.c
#   join-swallows-step-reports            vms_cnxman_join_fsm.c
#   coord-step-ack-unmarked               vms_cluster_codec_cm.c
#   coord-open-skips-records-wait         vms_cnxman_coord_fsm.c
#   coord-ignores-rejection               vms_cnxman_coord_fsm.c
#   join-asks-before-telling-members      vms_cnxman_join_fsm.c
#   scs-accept-conndata-dropped           vms_scs_fsm.c
#   csb-accept-resume-disarmed            vms_cnxman_csb.c
#   csb-resume-reintroduces               vms_cnxman_csb.c
#
SELF="$0"

DEFECTS="coord-genesis-refusal-uncounted
dlm-d63-xqp-lock-not-system
dlm-d63-sub-request-carries-no-hash
dlm-d63-release-queue-drops-the-value-block
dlm-d63-request-asks-for-no-value-block
dlm-d63-release-writes-no-value-block
dlm-d63-read-holder-writes-the-master-block
dlm-623-sublock-in-own-directory
dlm-f29f-deferred-grant-not-read
dlm-f29f-deferred-grant-declined-by-the-arm
dlm-7649-f11b-lock-takes-the-mounters-identity
blk-port-op-not-stamped
blk-send-data-not-confirmed
rdev-dismount-absent-status-wrong
rdev-answer-before-write-back
coord-open-cells-not-attached
coord-open-withhold-disarmed
club-open-facts-unlearned
removal-pair-not-rederived
join-swallows-step-reports
coord-step-ack-unmarked
coord-open-skips-records-wait
coord-ignores-rejection
join-asks-before-telling-members
scs-accept-conndata-dropped
csb-accept-resume-disarmed
csb-resume-reintroduces
pe-receive-hold-disarmed
csb-abandoned-connect-keeps-conid
quorum-form-set-ignores-peers
codec-vc-zero-incarnation-not-refused
codec-cm-short-body-not-refused
codec-blk-no-trailer-not-honest
barrier-bit0-uncounted
phase2-count-mismatch-uncounted
recnx-last-gasp-uncounted
ldwv-refusal-uncounted
ldwv-drops-our-own-membership
join-promotion-records-nothing
dlm-deferred-grant-not-sent
dlm-deferred-grant-as-an-answer
dlm-deferred-grant-at-nl
dlm-deferred-grant-opens-a-transaction
lock-interrupted-wait-ignored
dlm-pending-overflow-overwrites
dlm-dir-remove-by-anyone
dlm-learner-unbounded
dlm-own-directory-not-consulted
dlm-master-unserved-said-as-not-mastered
dlm-sublock-looked-up-in-the-directory
dlm-sublock-parent-pair-zeroed
dlm-dir-matched-by-name-alone
dlm-resource-name-keyed-by-c-string
dlm-exec-enq-takes-the-callers-identity
dlm-lkid-guard-disabled
dlm-requester-hash-refusal-uncounted
dlm-requester-drops-the-untransmitted-post
dlm-hash-empty-name-not-refused
cm-close-state-volume-wrong
dlm-hash-coverage-claims-too-much
dlm-engine-extrapolates-the-hash
dlm-unroutable-refuses-the-caller
dlm-grant-handles-swapped
dlm-grant-record-omitted
dlm-echo-guard-never-caps
dlm-deadlock-search-follows-remote-holders
dlm-queued-convert-answered-as-granted
dlm-queued-enq-not-answered
dlm-queued-answer-read-as-granted
dlm-queued-sublock-answered-anyway
dlm-local-release-tells-nobody
dlm-rundown-release-tells-nobody
dlm-grant-advance-uncounted
dlm-convert-tells-the-converter-only
dlm-release-opens-a-transaction
dlm-release-carries-the-lock-mode
dlm-local-convert-grants-nobody
dlm-local-convert-tells-nobody
dlm-proxy-holder-not-in-compat
dlm-proxy-compat-reads-the-asked-mode
dlm-op0f-member-answers-as-new-master
codec-mscp-gus-tail2-invented
mscp-cl-glue-device-name-leaked
mscp-cl-conn-refusal-uncounted
mscp-cl-fsm-unit-uncounted
mscp-cl-io-empty-cell-uncounted
mscp-srv-glue-end-message-leaked
mscp-srv-fsm-writeprotect-uncounted
mscp-srv-io-worker-registers-handler
join-own-connect-not-suppressed
join-relay-unanswered
coord-relay-epoch-advanced-early
coord-membrec-epoch-zero
coord-admission-not-selected-disarmed
coord-admission-open-gate-disarmed
coord-removal-open-gate-disarmed
pe-last-gasp-once-per-port
pe-late-frame-revives-channel
codec-conndata-ack-cell-dropped
csb-reconnect-never-carries
csb-resume-ignores-peer-position
pe-start-refusal-silent
pe-reformation-stacks-before-it-starts
pe-peer-start-keeps-dead-echo
codec-remove-nodemap-unread
csb-dead-found-by-sysid
pe-station-filter-disarmed
recnx-attempt-supersedes-in-flight
csb-dropped-spare-reads-as-loss
csb-continued-dialogue-not-followed
csb-conndata-count-ignored
join-asks-the-last-discovered
join-connectivity-gate-disarmed
join-unheard-gate-disarmed
join-same-breath-gate-disarmed
join-follow-csb-conn-disarmed
join-member-count-to-foreign
join-asks-a-system-in-no-cluster
join-does-not-reach-ours
coord-genesis-ignores-says-member
join-no-member-backoff-not-cut
join-drive-stays-on-a-joiner
csb-phase1-named-not-carried
barrier-phase1-not-marked
barrier-phase1-not-cleared
join-transition-loss-redriven
join-transition-reoffers-burst
glue-close-abandons-held-transition
csb-new-incarnation-carried
barrier-stalled-refuses-new-transition
barrier-stalled-ignores-new-go
join-reply-to-the-join-target
join-k10-close-withheld
join-k5-close-withheld
csb-0b01-answer-ignores-join-order
guard-ignores-category-0b
refused-send-always-keeps-number
dir-remove-unregistered-entry
dir-told-survives-transition
dirreg-not-sent-at-release-4
dirreg-answer-not-recorded
join-lnm-answered-unapplied
join-lnm-db-not-applied
join-lnm-db-corrupt-unanswered
arm-dirrm-races-the-lookup
dlm-request-pid-cell-zeroed
dlm-request-pid-not-read-from-pcb
join-lnm-db-corrupt-not-reported
lnm-unsync-still-serves
pe-blk-frame-unringed
coord-own-class-unrecorded
advertise-relay-empty-cell
engine-dir-remove-never-posted
codec-dir-remove-no-hash
cnxman-dir-remove-opens-txn
barrier-merge-runs-steps
coord-merge-waits-for-steps
coord-0b05-read-as-record-ack
dlm-adopt-parent-not-verified
dlm-adopt-abort-leaves-mastery
dlm-adopt-unreported-not-counted
dlm-adopt-lvb-zeroes-the-block
dlm-convert-by-name
cnxman-db-pull-ignores-ready
join-db-ready-unlearned
codec-params-ready-ignores-flag
dlm-request-not-held-in-transition
dlm-dir-remove-sent-in-transition
dlm-transition-hold-spends-the-ladder
dlm-transition-hold-is-silent
arm-transition-never-releases-the-hold
dlm-rm-ack-rewrites-the-grant-record
dlm-rm-lock-answer-echoes-the-handle
dlm-rm-lock-answer-invents-a-valblk
dlm-rm-14-leaks-the-caller-buffer
dlm-rm-14-pattern-overruns-a-field
dlm-rm-lock-answer-record-omitted
dlm-rm-held-before-the-last-end
dlm-rm-held-to-a-member-that-reported-nothing
dlm-rm-owed-set-is-the-whole-club
dlm-rm-open-answered-when-refused
dlm-rm-half-tree-left-adopted
dlm-rm-held-reported-though-unsent
dlm-rm-role-claimed-without-an-adoption
dlm-rebuild-0xf9-not-adopted
dlm-rebuild-record-sent-as-op12
dlm-rebuild-install-ignores-compat
dlm-rebuild-sent-outside-the-step
dlm-rebuild-window-opens-early
dlm-rebuild-records-wait-past-release
dlm-966e-at-requester-refused
dlm-966e-elsewhere-refused
dlm-966e-elsewhere-refused-fuzz
barrier-step-not-held-for-own-rebuild
coord-release-not-held-for-own-rebuild
dlm-rebuild-record-drops-the-granted-valblk
dlm-rebuild-record-stale-seq-after-own-write
dlm-f9-promotion-drops-the-valblk
dlm-rebuild-record-overwrites-a-later-pair
grant-notify-drops-the-valblk
dlm-0db-queue-read-from-modes
dlm-0db-answer-ignores-body108
dlm-1b68-waiter-ended-at-departure
dlm-1b68-waiter-not-described
dlm-1b68-waiter-granted-before-settle
dlm-1b68-survivor-never-ended
dlm-1b68-survivor-block-dropped
dlm-5d6-rebuild-runs-in-quorum-hang
dlm-5d6-hold-lifted-in-quorum-hang
dlm-b4d-adopted-tree-dir-untold
dlm-b4d-undirected-answers-you
dlm-b4d-undirected-answers-you-fuzz
dlm-departed-holder-locks-kept
dlm-1e58-noqueue-not-read
dlm-1e58-deny-record-not-written
tt-oper-line-splices-write
dlm-end-hash-ungrounded"

# ---------------------------------------------------------------------------
# HOST_OWNED_UNITS (vms-181, 2026-09-13)
#
# The cluster-family kernel-core translation-unit domain THIS ladder OWNS --
# every cluster-family TU under src/kernel-core/ MINUS the 6 Bucket-A TUs
# tests/qemu/facility_defects.sh already reaches single-node (vms_cluster_
# api.c, vms_cluster_fork.c, vms_cluster_fork_bind.c, vms_cnxman.c,
# vms_pe.c, vms_scs.c). Those 6 execute on a lone QEMU guest with no peer at
# all, so that gate covers them; every TU below executes only against a REAL
# peer that speaks SCA back (a join, a barrier, a directory lookup, an MSCP
# server accepting a connect) -- something a single-node VAXCLUSTER=0 QEMU
# guest structurally cannot produce -- so it is THIS ladder's to floor.
#
# STATIC, not derived from a directory listing: peer-vs-single-node is a
# human judgment call, not a mechanical property of a file's name or
# location (docs/design/negctl-coverage-paydown.md SS0.1). `cmd_owned` below
# hands this list, live, to facility_defects.sh's cmd_coverage, which trusts
# it as ITS derived scope-out for section 1 -- a TU named here is this
# ladder's coverage problem (cmd_coverage below), not that script's.
# ---------------------------------------------------------------------------
HOST_OWNED_UNITS="kernel-core/vms_cluster_codec.c
kernel-core/vms_cluster_codec_blk.c
kernel-core/vms_cluster_codec_cm.c
kernel-core/vms_cluster_codec_dlm.c
kernel-core/vms_cluster_codec_hello.c
kernel-core/vms_cluster_codec_mscp.c
kernel-core/vms_cluster_codec_scs.c
kernel-core/vms_cluster_codec_vc.c
kernel-core/vms_cluster_emit_guard.c
kernel-core/vms_cluster_sysgen.c
kernel-core/vms_cnxman_barrier_fsm.c
kernel-core/vms_cnxman_coord_fsm.c
kernel-core/vms_cnxman_csb.c
kernel-core/vms_cnxman_diag.c
kernel-core/vms_cnxman_join_fsm.c
kernel-core/vms_cnxman_phase2.c
kernel-core/vms_cnxman_quorum.c
kernel-core/vms_cnxman_recnx_fsm.c
kernel-core/vms_dlm_dir.c
kernel-core/vms_dlm_echo_guard.c
kernel-core/vms_dlm_hash.c
kernel-core/vms_dlm_ldwv.c
kernel-core/vms_dlm_pending.c
kernel-core/vms_dlm_scs.c
kernel-core/vms_dlm_scs_fsm.c
kernel-core/vms_dlm_rm_fsm.c
kernel-core/vms_mscp_cl.c
kernel-core/vms_mscp_cl_conn_fsm.c
kernel-core/vms_mscp_cl_fsm.c
kernel-core/vms_mscp_cl_io_fsm.c
kernel-core/vms_mscp_srv.c
kernel-core/vms_mscp_srv_fsm.c
kernel-core/vms_mscp_srv_io.c
kernel-core/vms_pe_fsm.c
kernel-core/vms_scs_dir.c
kernel-core/vms_scs_fsm.c"

cmd_owned() { echo "$HOST_OWNED_UNITS"; }

# ---------------------------------------------------------------------------
# Metadata (same field meanings as tests/qemu/facility_defects.sh):
#   facility     human-readable name of the property under test.
#   targets      source files, relative to a src/ root, the mutation edits.
#   suites_red   the suite(s) this defect is allowed to redden.
#   isolation    isolated - every suite must produce a verdict, no suite
#                           outside suites_red may fail.
#   why          the single sentence describing the mutation and its effect.
#   require_fail assertion texts (the ct_check/ct_check_eq_u32 `what` label,
#                with any ": got ..." tail stripped) that MUST appear in the
#                observed red set, and the ONLY texts that may -- run_host_
#                negctl.sh asserts the two sets are EQUAL.
# ---------------------------------------------------------------------------
# hd_lines - copy stdin to stdout with shell builtins only. defect_field's
# require_fail texts are here-documents; reading them through cat(1) was an
# exec per read, twice per defect in the self-test (rd vms-7a8e).
hd_lines() {
    while IFS= read -r _hl || [ -n "$_hl" ]; do
        printf '%s\n' "$_hl"
    done
}

defect_field() {
    _d="$1"; _f="$2"
    case "$_d" in

    dlm-f29f-deferred-grant-not-read)
        case "$_f" in
        facility)     echo "a master's cat-0x02 op-0x02 DEFERRED GRANT for a request of ours that it answered 0xfb QUEUED (vms_dlm_scs_fsm.c dlm_req_fsm_grant_notify_body, rd vms-f29f) completes that request on the GRANT cell an 82/01 grant uses";;
        targets)      echo "kernel-core/vms_dlm_scs_fsm.c";;
        suites_red)   echo "test_dlm_mixed_master";;
        isolation)    echo "isolated";;
        why)          echo "the entry parses the op-0x02 and finds our request, then answers NOLOCK instead of dispatching the grant -- what shipped before, when nothing read one. MEASURED COST 2026-11-02 (tests/lab/captures/vms-5fa-shared-volume-20261102): VAX1 granted OVMXE's queued EX on EVAC\$WORKLOAD (SDA: 'Master copy of lock 0100040F on system 00010003') and the OVMX process slept in \$ENQW for ever, its EX blocking every later requester.";;
        require_fail) hd_lines <<'EOF2'
*** the master's op-0x02 is TAKEN as the grant of a request of ours ***
*** and the $ENQW WAKES with SS$_NORMAL -- the lab's process slept for ever here ***
  with the handle it asked under
  $GETLKI: held at EX, the mode VAX1 granted
  and the resource still has ONE master: VAX1
the process releases its EX
*** the op-0x03 goes to VAX1 naming VAX1's OWN handle from the op-0x02 -- the release every later requester waited for ***
EOF2
                      ;;
        esac;;

    dlm-f29f-deferred-grant-declined-by-the-arm)
        case "$_f" in
        facility)     echo "the arm ROUTES a master's op-0x02 to the FSM's deferred-grant entry, from any member, above RULE C (vms_dlm_scs.c dlm_arm_handle_request, rd vms-f29f)";;
        targets)      echo "kernel-core/vms_dlm_scs.c";;
        suites_red)   echo "test_dlm_scs_arm";;
        isolation)    echo "isolated";;
        why)          echo "the op-0x02 branch never matches, so a real VAX master's deferred grant falls to RULE C and is declined (cn->dlm_declined) -- the lab's vms-5fa hang, with the FSM entry intact but unreachable.";;
        require_fail) hd_lines <<'EOF2'
*** a master's op-0x02 is routed to the FSM's deferred-grant entry ***
EOF2
                      ;;
        esac;;

    dlm-7649-f11b-lock-takes-the-mounters-identity)
        case "$_f" in
        facility)     echo "the Files-11 XQP's F11B\$v/F11B\$s locks are SYSTEM-WIDE KERNEL-MODE resources (UIC group 0, access mode 0), stated by the executive (vms_lock.c acp_f11b_enq, rd vms-7649) -- VAX1's SDA 'Kernel mode / System' and every captured F11B\$ frame";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_dlm_mixed_master";;
        isolation)    echo "isolated";;
        why)          echo "acp_f11b_enq passes no stated identity, so the XQP's locks take the MOUNTing process's (UIC group 1, user mode) -- what shipped before. MEASURED COST 2026-11-02 (tests/lab/captures/vms-5fa-shared-volume-20261102): OVMXE's F11B\$vEVAC5FA request hashed to VAX2 instead of VAX1, VAX2 said 'you master it', and OVMX mastered a second copy of the volume lock, so the two nodes' XQPs never serialized.";;
        require_fail) hd_lines <<'EOF2'
*** addressed to VAX1, the resource's directory -- not VAX2, where the lab's went ***
*** naming UIC group 0, system-wide -- not the mounter's group 1 ***
*** at access mode 0, kernel -- not the mounter's user mode ***
  with the proven hash of THAT identity
*** the F11B$s request names (group 0, kernel) too ***
EOF2
                      ;;
        esac;;

    quorum-form-set-ignores-peers)
        case "$_f" in
        facility)     echo "cluster COLD-FORMATION quorum: p. 7-6 step 1's proposed set is this system PLUS the systems it can see, and the votes weighed against quorum are their COMBINED votes (rd vms-6d3d)";;
        targets)      echo "kernel-core/vms_cnxman_quorum.c";;
        suites_red)   echo "test_cnxman_genesis";;
        isolation)    echo "isolated";;
        why)          echo "cnxman_quorum_form_set() sums only the LOCAL CSB's votes, so a peer whose PARAMS really arrived over a really-open circuit contributes nothing -- the pre-vms-6d3d rule that a node may found only a cluster its OWN votes already carry. Every refusal still refuses; what stops forming is the documented two-node VMScluster (VOTES=1/EXPECTED_VOTES=2 on both), which two real OpenVMS VAX V7.3 systems do form.";;
        require_fail) hd_lines <<'EOF'
VOTES=1/EV=2 + a seen VOTES=1/EV=2 peer: FOUNDS on 2 votes
a peer expecting 3 votes: quorum 2, and 2 votes meet it
VOTES=2 + a seen VOTES=1/EV=5 peer: 3 votes meet quorum 3
VOTES=1/EV=2 founds on the COMBINED two votes
... at generation 1, CSV slot 1
... and phase2 committed it a member
EXACTLY ONE of the two founds
... it stands down for the other candidate
... but now because that system takes precedence
... and it is named
... by its real sysid
EOF
                      ;;
        esac;;

    coord-genesis-refusal-uncounted)
        case "$_f" in
        facility)     echo "cluster GENESIS founding-refusal accounting (cnxman_coord_found(), the anti-LARP tripwire docs/design-cluster-genesis.md warns must never drift)";;
        targets)      echo "kernel-core/vms_cnxman_coord_fsm.c";;
        suites_red)   echo "test_cnxman_genesis_negctl";;
        isolation)    echo "isolated";;
        why)          echo "cnxman_coord_found()'s NO_QUORUM branch stops incrementing genesis_refused_noquorum. The refusal itself (rc, last_refusal, state, and the byte-for-byte CLUB) is untouched -- only the count of how many times the node refused to found goes silent, so a node that should show N counted refusals shows one fewer than it really performed.";;
        require_fail) hd_lines <<'EOF'
the refusal is COUNTED (the anti-LARP tripwire)
counted
every attempt was refused, and counted
EOF
                      ;;
        esac;;

    dlm-end-hash-ungrounded)
        case "$_f" in
        facility)     echo "the directory-hash cell of an end-of-records / held announcement (vms_dlm_rm_fsm.h rule 4, as amended by rd vms-5b7b: derived through vms_dlm_name_hash_proven when the engine holds none, withheld and counted when the identity is outside the proven coverage, never zero on the wire)";;
        targets)      echo "kernel-core/vms_dlm_rm_fsm.c";;
        suites_red)   echo "test_dlm_remaster_arm";;
        isolation)    echo "isolated";;
        why)          echo "rm_frame_hash()'s vms_dlm_name_hash_proven() fallback is disabled, so a frame built for an identity the engine holds no hash for never gets a grounded cell: the withholding sites go silent (hash_ungrounded stays 0, the op-0x13/0x14 is not sent) and the routing path leaves the zero id cell -- exactly the wire shape of ci6evac-021920, in which a zero cell in an end-of-records bugchecked a real VAX V7.3 with LOCKMGRERR.";;
        require_fail) hd_lines <<'EOF'
  the op-0x14 still goes out
  ONE frame goes out
  the op-0x13, to the new master
  nothing withheld: the identity is in coverage
EOF
                      ;;
        esac;;

    codec-vc-zero-incarnation-not-refused)
        case "$_f" in
        facility)     echo "the §4(i).B incarnation-echo INV-6 gate in vms_scs_seq_stamp() (test_codec_vc.c's E66 case: a zero incarnation is never an honest value to stamp)";;
        targets)      echo "kernel-core/vms_cluster_codec_vc.c";;
        suites_red)   echo "test_codec_vc";;
        isolation)    echo "isolated";;
        why)          echo "vms_scs_seq_stamp()'s 'incarnation == 0 -> VMS_CODEC_E_INVAL' refusal is disabled, so a zero incarnation -- which appears in 0 of 239,981 reference frames -- is stamped onto the wire like any other value instead of being refused.";;
        require_fail) hd_lines <<'EOF'
a zero incarnation is REFUSED, never written
and the refused frame's span was not touched at all
EOF
                      ;;
        esac;;

    codec-cm-short-body-not-refused)
        case "$_f" in
        facility)     echo "vms_cm_body_build()'s body_len length gate (the DLM-reply wrapper must never tail-pad a short caller buffer)";;
        targets)      echo "kernel-core/vms_cluster_codec_cm.c";;
        suites_red)   echo "test_codec_cm";;
        isolation)    echo "isolated";;
        why)          echo "vms_cm_body_build()'s 'body_len != VMS_CM_BODY_LEN -> VMS_CODEC_E_INVAL' refusal is disabled, so a body one byte short of the 132-byte SYSAP body is wrapped and sent anyway instead of being refused.";;
        require_fail) hd_lines <<'EOF'
  a short body is rejected rather than tail-padded with whatever the caller's buffer held
EOF
                      ;;
        esac;;

    codec-blk-no-trailer-not-honest)
        case "$_f" in
        facility)     echo "vms_blk_trailer_parse()'s 'no trailer' honesty rule (design's TRAP 1: frame_len == inner_frame_len means nothing was piggybacked, not an error)";;
        targets)      echo "kernel-core/vms_cluster_codec_blk.c";;
        suites_red)   echo "test_pe_block";;
        isolation)    echo "isolated";;
        why)          echo "vms_blk_trailer_parse()'s early 'frame_len <= inner_frame_len -> VMS_CODEC_OK, no trailer' return is disabled, so the exact-length case that legitimately carries no piggyback falls through to the length arithmetic below and is refused VMS_CODEC_E_SHORT instead of being answered as the common, honest, no-trailer case. (A real READ end message always carries at least the 28-byte header, so this path is only exercised by TRAP 1's own synthetic case -- a receiver bounding the frame at the message's OWN declared length, which never sees the trailer at all.)";;
        require_fail) hd_lines <<'EOF'
parsing with the DECLARED bound is not an error
EOF
                      ;;
        esac;;

    barrier-bit0-uncounted)
        case "$_f" in
        facility)     echo "the barrier's nodemap bit-0 instrumentation (book p. 7-25: CSV slot 0 is never used, so a set bit 0 is a width tell that must be COUNTED, never silently folded into the popcount)";;
        targets)      echo "kernel-core/vms_cnxman_barrier_fsm.c";;
        suites_red)   echo "test_cnxman_barrier";;
        isolation)    echo "isolated";;
        why)          echo "the barrier's 'b->bitmap_bit0++;' instrumentation, taken when an OPEN/ADD's nodemap byte has the impossible bit 0 set, is dropped. The bitmap is still read and processed identically -- only the counter that tells an operator the impossible bit fired goes silent.";;
        require_fail) hd_lines <<'EOF'
the impossible bit is counted
EOF
                      ;;
        esac;;

    phase2-count-mismatch-uncounted)
        case "$_f" in
        facility)     echo "the p. 7-42 Phase 2 commit's count-mismatch accounting (phase2_commit_count(): a disagreement between the committed CSB count and the wire's own popcount is the tell for a nodemap byte too narrow to read)";;
        targets)      echo "kernel-core/vms_cnxman_phase2.c";;
        suites_red)   echo "test_cnxman_barrier";;
        isolation)    echo "isolated";;
        why)          echo "phase2_commit_count()'s 'st->count_mismatch++;' is dropped from the branch that fires when the committed member count differs from the transition's own nodemap popcount. The count itself (and the %CNXMAN log line) is still computed and logged correctly -- only the counter an operator or a later test reads back goes silent.";;
        require_fail) hd_lines <<'EOF'
and the disagreement with the nodemap is COUNTED -- which is exactly the width tell
counted
EOF
                      ;;
        esac;;

    recnx-last-gasp-uncounted)
        case "$_f" in
        facility)     echo "the p. 7-29/7-49 last-gasp accounting (cnxman_recnx_shutdown(): the SHUTDOWN datagram this node emits to the peers it is leaving must be counted, not just sent)";;
        targets)      echo "kernel-core/vms_cnxman_recnx_fsm.c";;
        suites_red)   echo "test_cnxman_recnx";;
        isolation)    echo "isolated";;
        why)          echo "cnxman_recnx_shutdown()'s 'r->last_gasps++;' is dropped. The CLUB/CSB SHUTDOWN flags are still set and the last-gasp record is still emitted to the caller -- only the counter that tells an operator one was sent goes silent.";;
        require_fail) hd_lines <<'EOF'
counted once
EOF
                      ;;
        esac;;

    lock-interrupted-wait-ignored)
        case "$_f" in
        facility)     echo "THE INTERRUPTED WAIT (enq_wait_sync(), rd vms-f87): a signal to a process blocked in \$ENQW ends the ioctl with no status, so userspace re-enters the wait -- it NEVER loops in the kernel";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_lock_host";;
        isolation)    echo "isolated";;
        why)          echo "the backend's INTERRUPTED return is dropped again, exactly as it was before rd vms-f87. MEASURED in lab run ci6-evac-11: the Linux backend does not sleep while a signal is pending, so the loop re-tested a predicate that was still false and called straight back in -- a tight loop taking and dropping res->lock, a CPU that never left the kernel, and 'rcu: INFO: self-detected stall on CPU 0 (9931 ticks this GP)' growing to 98,763 ticks while the fork thread on the other CPU served the cluster normally. The host bed reproduces it through the backend's interrupt seam, and the suite's own ctest timeout is what catches the spin.";;
        require_fail) hd_lines <<'EOF'
  with -ERESTARTSYS
*** and returns -ERESTARTSYS ***
*** the interrupted $ENQW COMES BACK (it does not spin in the kernel: the lab's CPU 0 never did) ***
*** the interrupted $ENQW CONVERT comes back too -- the exact ioctl the lab's stuck CPU was in ***
*** writing NO status: $ENQW has no 'your wait was interrupted' condition value, so userspace re-enters the wait and no caller can observe this ***
  and no status written
*** and the lock is STILL HELD AT ITS OLD MODE: a failed convert never loses the lock (VMS semantics) ***
*** the interrupted volume-lock wait COMES BACK: it neither spins nor re-queues in the executive ***
  and it says so, so the ACP service returns -ERESTARTSYS
  handing back no lock
*** the waiter holds NO lock afterwards: its abandoned request was $DEQd, not left queued ***
EOF
                      ;;
        esac;;

    dlm-deferred-grant-not-sent)
        case "$_f" in
        facility)     echo "THE DEFERRED GRANT (dlm_arm_send_grant_notify(), rd vms-f87 + rd vms-a4d7): when a release advances this master's queue, the waiter is TOLD -- a cat-0x02 op-0x02 naming that lock's own handle pair and the mode this engine granted, read off the LKB at the moment of the send";;
        targets)      echo "kernel-core/vms_dlm_scs.c";;
        suites_red)   echo "test_dlm_scs_arm";;
        isolation)    echo "isolated";;
        why)          echo "the origination is removed and the flip goes back to being counted in silence, which is what shipped before. MEASURED COST, 2026-10-09 10:56Z on vaxlab-3: an OVMX master held EX on EVAC\$WORKLOAD, VAX1's \$ENQW EX queued at it correctly, OVMX released -- and VAX1 was never told. Its process sat in RWSCS indefinitely and could not even be STOPped. The engine HAD granted the lock; only the frame was missing. This is ci.6's last step.";;
        require_fail) hd_lines <<'EOF'
*** the RELEASE path really CALLS the origination -- not just defines it ***
EOF
                      ;;
        esac;;

    dlm-deferred-grant-as-an-answer)
        case "$_f" in
        facility)     echo "THE DEFERRED GRANT IS A cat-0x02 REQUEST, NOT AN ANSWER (vms_cluster_codec_dlm.c vms_dlm_grant_notify_build, rd vms-a4d7): a real master never answers an already-answered transaction a second time";;
        targets)      echo "kernel-core/vms_cluster_codec_dlm.c";;
        suites_red)   echo "test_codec_dlm";;
        isolation)    echo "isolated";;
        why)          echo "the category goes back to 0x82, which is the shape rd vms-f87 built and the corpus has no instance of: 0 of 111 real queued transactions were ever answered 0xfa on that transaction, and 0 of the 3,974 real 0xfa grants whose request their capture lacks name a handle pair the master had QUEUED (tools/cluster/dlm_late_grant_census.py). It is also unsendable -- vms_dlm_shape_fit_for_any_member rejects every cat-0x82 toward a system that has not proved it runs this implementation, which the lab read as 'send_failed=1' beside the CM's own 'refused=0'. Putting a minted shape in front of a real V7.3 lock manager is the class that bugchecked two lab VAXes.";;
        require_fail) hd_lines <<'EOF'
  body[8:10] = 02 02
*** and the codec calls it a NOTIFICATION: 0 of 387 real op-0x02 frames open a transaction and no node answers one ***
*** and FIT FOR A REAL VMS MEMBER: the gate that refused the cat-0x82 echo by construction admits this shape, which is why the grant can now leave at all ***
EOF
                      ;;
        esac;;

    dlm-deferred-grant-at-nl)
        case "$_f" in
        facility)     echo "THE GRANTED MODE A DEFERRED GRANT MAY ASSERT (vms_cluster_codec_dlm.c dlm_grant_notify_modes_ok, rd vms-a4d7): body[30] is a real lock mode in 387 of 387 real op-0x02 frames and NEVER NL";;
        targets)      echo "kernel-core/vms_cluster_codec_dlm.c";;
        suites_red)   echo "test_codec_dlm";;
        isolation)    echo "isolated";;
        why)          echo "the refusal is removed, so an engine reporting a grant at NL -- a mode no real deferred grant carries, because an NL request is granted at once and never queued -- is stated on the wire instead of being counted as a grant this node will not assert. An ungrounded value in a mode cell is what the vms-194 arm found OVMX writing into a release's body[30], in the one frame family that has already bugchecked two lab VAXes.";;
        require_fail) hd_lines <<'EOF'
*** a granted mode of NL: REFUSED. body[30] is a real lock mode in 387 of 387 and never NL -- an NL request is granted at once and never deferred ***
EOF
                      ;;
        esac;;

    dlm-deferred-grant-opens-a-transaction)
        case "$_f" in
        facility)     echo "THE DEFERRED GRANT IS A NOTIFICATION (vms_cluster_codec_dlm.c vms_dlm_body_is_notification, rd vms-a4d7): 0 of 387 real op-0x02 frames carry a transaction at body[4:8] and the corpus holds zero cat-0x82 op-0x02 answers anywhere";;
        targets)      echo "kernel-core/vms_cluster_codec_dlm.c";;
        suites_red)   echo "test_codec_dlm";;
        isolation)    echo "isolated to the codec's own suite; test_cnxman_coord asserts the same property on the composed frame, so that suite reddens too and the driver is not asked to score it";;
        why)          echo "the op-0x02 stops being classified as a notification, so cnxman_dlm_send takes the REQUEST branch and the connection manager mints a transaction token on the CSB for a message no peer will ever answer -- and leaves it open. That is the envelope-inconsistency class that produced CNXMGRERR on a real node (ovmx-never-crashes-a-peer, crash vector 1), and the identical defect rd vms-194 D1 measured on this node's own releases.";;
        require_fail) hd_lines <<'EOF'
*** and the codec calls it a NOTIFICATION: 0 of 387 real op-0x02 frames open a transaction and no node answers one ***
EOF
                      ;;
        esac;;

    dlm-pending-overflow-overwrites)
        case "$_f" in
        facility)     echo "THE UNANSWERED-REQUEST TABLE's bound (vms_dlm_pending_keep(), rd vms-f87): a full table REFUSES, so one waiter's frame is never overwritten by another's";;
        targets)      echo "kernel-core/vms_dlm_pending.c";;
        suites_red)   echo "test_dlm_pending";;
        isolation)    echo "isolated";;
        why)          echo "the full-table refusal is turned into an overwrite of slot 0. The frames in this table are what the deferred grants are BUILT from, so handing one waiter another waiter's frame would send a grant naming the wrong lock to the wrong node -- a fabricated completion of exactly the class INV-6 names, and the class that put a real VAX into a 65,000-frame storm (rd vms-b5b0). A full table has an honest answer already: refuse, count it, and let the requester's next ask be answered from the lock database.";;
        require_fail) hd_lines <<'EOF'
*** one more is REFUSED, not silently dropped on top of another waiter's frame ***
and counted
EOF
                      ;;
        esac;;

    join-promotion-records-nothing)
        case "$_f" in
        facility)     echo "THE PROMOTION'S RECORD (join_h_transition_done(), rd vms-b5b0 follow-on): when this node becomes a member off a completed transition, the fact is written where the rest of the executive reads it -- its own CSB's MEMBER/SELECTED flags, cl->state and the lock directory weight vector";;
        targets)      echo "kernel-core/vms_cnxman_join_fsm.c";;
        suites_red)   echo "test_cnxman_join";;
        isolation)    echo "isolated";;
        why)          echo "the promotion is put back to setting only the join FSM's own state. MEASURED TWICE on a real VAX cluster: a node's CSV slot climbs with every rejoin (p. 7-25), and at slots 8 and 10 -- past the eight slots this executive has grounded of the transition nodemap -- Phase 2 correctly leaves this node's membership undecided, so NOTHING else recorded it. The console said 'this node is now a VAXcluster member' while the node's own CSB said otherwise: its weight vector gave it no directory entry while both VAXes directed every lookup at it (a directory split), and cl->state never reached MEMBER, so SHOW CLUSTER and \$GETSYI disagreed with the console.";;
        require_fail) hd_lines <<'EOF'
  ... and SELECTED, which the member count and the weight vector are taken from (p. 7-49)
  and cl->state is MEMBER, so SHOW CLUSTER agrees with the console line
*** its OWN CSB carries MEMBER -- the fact the vector, the quorum readout and SHOW CLUSTER all read ***
*** the map could not express this slot, and the membership is recorded from the COMPLETION -- counted, not implied ***
EOF
                      ;;
        esac;;

    ldwv-drops-our-own-membership)
        case "$_f" in
        facility)     echo "THIS NODE'S OWN PLACE IN ITS OWN VECTOR (ldwv_csb_counts(), rd vms-b5b0 follow-on): a committed LOCAL member counts even when the transition nodemap could not express its CSV slot";;
        targets)      echo "kernel-core/vms_dlm_ldwv.c";;
        suites_red)   echo "test_dlm_ldwv";;
        isolation)    echo "isolated";;
        why)          echo "the member test is put back to SELECTED-only, which is what shipped before the 2026-10-09 ev7 lab run. On its NINTH rejoin of the same real VAX cluster in a day this node was assigned CSID 0x00010008 -- CSV slot 8, one past the eight slots this executive has grounded of the nodemap byte -- so nothing could set its SELECTED flag, and its own vector read '2 entries over 2 systems, 0 of them this node's' while BOTH VAXes directed every directory lookup at it. A DIRECTORY SPLIT in which the node had omitted ITSELF, the one member whose membership it does not need a bitmap to know. The slot climbs with every rejoin (p. 7-25), so this is a cliff any cluster walks off, not a corner case.";;
        require_fail) hd_lines <<'EOF'
*** all THREE systems are represented -- this node is no longer missing from its own vector ***
*** and the entry is OURS (an own entry reads 0) -- so every lookup the VAXes send here is answered by the node they sent it to ***
ONE entry: our LOCKDIRWT 1 against their 0 (p. 6-32), which is the '1 entries over 3 systems' line the earlier boot printed
and the directory-split watchdog is silent
the watchdog stays silent for a node that is not a member -- holding no entry is correct then
this node is the directory for every value, which is what both VAXes' own vectors say too
EOF
                      ;;
        esac;;

    ldwv-refusal-uncounted)
        case "$_f" in
        facility)     echo "the p. 6-33 Lock Directory Weight Vector's refusal accounting (cnxman_ldwv_rebuild(): a mixed-kind or foreign-member refusal must be counted, the rd vms-1ee split-brain teeth)";;
        targets)      echo "kernel-core/vms_dlm_ldwv.c";;
        suites_red)   echo "test_dlm_ldwv";;
        isolation)    echo "isolated";;
        why)          echo "cnxman_ldwv_rebuild()'s 'club->ldwv_build_refused++;' in the survey-verdict refusal branch (VMS_LDWV_E_WEIGHTS/VMS_LDWV_E_FOREIGN) is dropped -- range-anchored to that FIRST refusal site only, leaving the second (ldwv_fill_club's own VMS_LDWV_E_TOOBIG path) untouched. The refusal itself (no vector left behind, the %CNXMAN log line) still fires -- only the count goes silent.";;
        require_fail) hd_lines <<'EOF'
and counted in the CLUB
the refusal is counted
EOF
                      ;;
        esac;;

    dlm-learner-unbounded)
        case "$_f" in
        facility)     echo "the DLM directory-hash learner's bound (dir_hash_learn_room(), rd vms-4e9): a learned hash gets a NEW resource block only while the table is under VMS_DLM_LEARN_RES_CAP; a declined learn is counted";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_lock_dir";;
        isolation)    echo "isolated";;
        why)          echo "the learner's bound is disarmed, so every distinct root name a VMS member puts on the wire leaves a preserved resource block behind for good -- the unbounded growth of a long-lived mixed cluster the bound exists to stop.";;
        require_fail) hd_lines <<'EOF'
the learner keeps exactly its bound of new names
and counts every name it declined
EOF
                      ;;
        esac;;

    dlm-master-unserved-said-as-not-mastered)
        case "$_f" in
        facility)     echo "a resource this node DOES master and could not serve is counted and said as THAT (dlm_arm_dir_master_unserved(), rd vms-025), never as a resource it does not master";;
        targets)      echo "kernel-core/vms_dlm_scs.c";;
        suites_red)   echo "test_dlm_scs_arm";;
        isolation)    echo "isolated";;
        why)          echo "vms_dlm_scs.c is not host-linkable (it names exec_kbackend.h and the fork API), so its properties are proved by a source-scan of the SHIPPING file. The mutation puts the pre-rd-vms-025 text and counter back: a directory lookup for a resource the engine's own vms_lock_dlm_name_mastered_here() reads 1 for is counted as dir_self_held and printed as 'a resource this node itself holds locks on and does not master'. That line is the OPPOSITE of what the executive read, and a real-VAX lab spent a whole run chasing the fault it named.";;
        require_fail) hd_lines <<'EOF'
a resource this node DOES master and could not serve is counted apart from one it does not master
... and SAID as that, never as 'does not master'
EOF
                      ;;
        esac;;

    dlm-sublock-looked-up-in-the-directory)
        case "$_f" in
        facility)     echo "SUB-LOCK ROUTING (vms_lock.c vms_enq_core_ex, rd vms-b67a): a lock whose PARID names a parent goes to the PARENT'S MASTER, because only ROOT resources are in the lock directory (Davis p. 6-29) and a resource tree has one master";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_lock_proxy";;
        isolation)    echo "isolated";;
        why)          echo "the sub-resource stops inheriting its tree's master, so dlm_resolve_master falls through to the DIRECTORY path and the sub NAME is looked up as if it were a root -- exactly what shipped before. MEASURED COST at two real V7.3 VAXes 2026-10-21 (tests/lab/captures/vms-c2b-ovmx-holder-20261021): OVMX held the ROOT of a tree VAX1 mastered, then sent S0/S1/S2 to VAX2 (the directory) under each sub name's own derived hash, was answered 'no entry', and MASTERED THEM LOCALLY -- reporting lock ids 0100034B/4C/4D granted at CW that VAX1's SDA does not list. A grant no master gave, and one sub-resource name mastered on two nodes at once.";;
        require_fail) hd_lines <<'EOF'
the sub-lock's request was posted
*** and carrying the SUB's hash, off its parent's held value -- the value VAX1 finds its own F11B$s<12> RSB by, never the zero that made it grant a fresh RSB (vms-5fa r5) ***
*** and it carries the SUB's hash, off the root's value (rd vms-d63; the function is VAX2's own on S0 under RMT9, b67a frame 235 -- test_dlm_hash) ***
*** and it goes to the PARENT'S MASTER -- never to the directory, as 7 of 7 real sub-lock requests do ***
  ...and it is NOT a directory lookup
*** body[36:40] is OUR OWN handle for the parent, read off the parent LKB ***
*** body[40:44] is the handle THE PARENT'S MASTER gave it -- the pair that parent's own grant carried ***
the posted name is the sub-resource's own
body[30] is the sub-lock's own requested mode
its request was posted too
  and both handles
  exactly four posts: 2 $ENQ, 2 $DEQ
  naming its parent by the pair (own handle, master's handle)
  the file's lock is released FIRST, at its master
*** a PW $ENQ with LCK$M_VALBLK ***
*** a SUB-lock: addressed to the tree's MASTER, not the directory ***
*** and its release is MARKED as writing the value block ***
*** carrying (3,1): the header counter VAX1 will compare with the 2 it cached -- the rd vms-d63 fix ***
*** named 'F11B$s' + 0c 00 00 00, COUNTED: 10 bytes with their NULs ***
*** the caller holds the MASTER's value block (2,1) ***
the ACP's next block after a header write is (3,1)
the file's lock was posted
the master grants the file's lock, with its value block
two releases were posted
EOF
                      ;;
        esac;;

    dlm-sublock-parent-pair-zeroed)
        case "$_f" in
        facility)     echo "THE PARENT SPAN IS BOTH-OR-NEITHER (vms_cluster_codec_dlm.c vms_dlm_enq_request_build, rd vms-b67a): body[36:44] is (own parent handle, parent's master handle) and a half-filled pair never leaves";;
        targets)      echo "kernel-core/vms_cluster_codec_dlm.c";;
        suites_red)   echo "test_codec_dlm";;
        isolation)    echo "isolated";;
        why)          echo "the both-or-neither refusal is removed, so a sub-lock request can go out with body[40:44] = 0. ZERO THERE IS WHAT A ROOT MEANS -- every one of the corpus's 74,730 root requests carries it, and 7 of 7 real sub requests carry both halves non-zero -- so a master receiving one would read a sub-lock as a ROOT and create a SECOND root for the name. That is the same double-mastering rd vms-b67a measured, reached by a different door.";;
        require_fail) hd_lines <<'EOF'
*** a parent named with NO master handle: REFUSED. Zero at body[40:44] reads to the master as a ROOT and would create a second root for the name ***
  ...and a master handle with no parent of our own: refused too
EOF
                      ;;
        esac;;

    dlm-1e58-noqueue-not-read)
        case "$_f" in
        facility)     echo "the MASTER hearing a remote requester's LCK\$M_NOQUEUE (vms_dlm_master_req_flags(), vms_dlm_master_wire.h, rd vms-1e58 C4): body[28:30] bit 0x0004 of a received op-0x01 becomes the engine's LCK_M_NOQUEUE";;
        targets)      echo "kernel-core/vms_dlm_master_wire.h";;
        suites_red)   echo "test_dlm_mixed_master";;
        isolation)    echo "isolated";;
        why)          echo "The translation stops reading the NOQUEUE bit, which is exactly the shipped state the ci.6 lab fire caught: the arm never set the master request's flags, so a real VAX's captured EX/NOQUEUE (frame 7310) against an EX this node holds is QUEUED instead of DENIED, and the VAX's \$ENQW completes SS\$_NORMAL inside this node's hold. The same frame's parse is untouched (req_flags still reads 04 00), so only the translation and the outcome redden.";;
        require_fail) hd_lines <<'EOF'
*** and the arm's translation hands the master LCK_M_NOQUEUE ***
*** VAX2's captured EX/NOQUEUE is DENIED -- the lab got QUEUED ***
  and no lock id is asserted, because no lock exists
EOF
                      ;;
        esac;;

    dlm-1e58-deny-record-not-written)
        case "$_f" in
        facility)     echo "the master's DENY answer (vms_dlm_enq_response_build_notqueued(), rd vms-1e58 C4): the request echoed with the b8 09 fc record at body[32:36] that every real deny carries";;
        targets)      echo "kernel-core/vms_cluster_codec_dlm.c";;
        suites_red)   echo "test_dlm_mixed_master";;
        isolation)    echo "isolated";;
        why)          echo "The deny builder writes the QUEUED record (00 00 fb 00) where the NOTQUEUED one (b8 09 fc 00) goes -- the very bytes the lab saw OVMXE send in frame 7312. The engine's decision is untouched (the outcome is still DENIED), so only the answer's record and the requester-side reading of it redden: a VAX told 'queued' about a request it said may not be queued.";;
        require_fail) hd_lines <<'EOF'
*** body[32:36] = b8 09 fc 00, the record every real deny carries (0x09b8 = SS$_NOTQUEUED) -- not 00 00 fb 00 ***
*** and this node's own requester reads it as DENIED ***
EOF
                      ;;
        esac;;

    dlm-own-directory-not-consulted)
        case "$_f" in
        facility)     echo "the ENGINE's consultation of THIS NODE's own lock directory before it masters anything (dlm_route_own_directory(), rd vms-025): a name some other system already masters is routed THERE, never mastered a second time here";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_dlm_mixed_master";;
        isolation)    echo "isolated";;
        why)          echo "dlm_resolve_master()'s call to dlm_route_own_directory() is short-circuited, so the engine assumes mastery of every resource the vector directs HERE without ever asking the directory it holds -- and a resource a real VAX already masters (its lookup answered and recorded in this node's own directory, rd vms-8219) is mastered HERE as well. Two masters for one resource, which is a lock manager agreeing that two systems may both grant EX on the same file. It also takes the engine's own claim recording with it, which is the same hole from the other side (rd vms-db2a).";;
        require_fail) hd_lines <<'EOF'
*** and the resource's MASTER is the VAX -- this node did NOT master it a second time ***
  the engine does not claim mastery
exactly one frame left this node
*** addressed to the VAX the directory named ***
  as an op-0x01 request
*** carrying the hash the VAX ITSELF put on the wire for that name -- never a computed one ***
  and OUR OWN handle, the one this executive minted
*** and NOTHING is granted yet: the requester waits for the VAX's master, it does not grant itself ***
the VAX's grant reply is accepted by the shipping FSM
one frame left this node
  addressed to the master the registration named
*** carrying the value this executive COMPUTED for the identity -- never a zero where the hash goes ***
  and it did NOT become a second master
*** and the MASTER is the VAX -- an uncovered identity is NOT mastered a second time here ***
  addressed to the VAX
*** carrying the value THE VAX ITSELF put on the wire for it -- the one value this executive holds ***
  and the refusals to RECORD are counted, not hidden
*** and the mastery is RECORDED in this node's own directory -- which is what stops the next asker being told to master it ***
*** the directory answers THIS NODE MASTERS IT (p. 6-51), not 'you master it' ***
  nothing was answered 'you master it'
  and the identity that value is OF: group 1 (body[44:46])
  carrying the value VAX1 ITSELF put on the wire for that name -- the LEARNED one, never a recomputed one
  the engine claims no mastery
  user mode (body[46])
*** addressed to VAX1, the master its own frame told us about ***
*** and the resource's MASTER is VAX1 -- this node did NOT master it a second time ***
  an op-0x12
  and the CM sends it as a notification
  body[20:24]: the owning process's EPID, composed off its PCB + the live slot
  body[24:28]: THIS node's own lock id, off the LKB
  body[30:32]: held at CR, off the LKB
  the connection manager would send it to a real VAX, opening a transaction for the answer
*** an op-0x13 to VAX2: the holder role, no transaction, the tree's hash -- what the new master waits for (rule W2) ***
*** naming the handle VAX2 minted -- never the old master's, which bugchecked a real VAX with INVLOCKID (rd vms-3ac) ***
*** the release is sent to the NEW master ***
*** the resource's master here is now VAX2 ***
VAX2's answer is built
VAX2's answer is consumed
and the end-of-records follows
this node's $ENQ at CR goes to the VAX and is granted
while this node holds a lock, the directory answers THIS NODE MASTERS IT
*** and its own directory entry for the name is dropped ***
  answered: this node masters it
EOF
                      ;;
        esac;;

    dlm-dir-matched-by-name-alone)
        case "$_f" in
        facility)     echo "the lock directory's EXACT-IDENTITY match (dir_same(), rd vms-b5b0): an entry answers only for the resource it is an entry for -- the same NAME in another UIC group or at another access mode is a DIFFERENT resource";;
        targets)      echo "kernel-core/vms_dlm_dir.c";;
        suites_red)   echo "test_dlm_dir";;
        isolation)    echo "isolated";;
        why)          echo "dir_same()'s group/mode comparison is disarmed, so the table matches by NAME ALONE across resource domains -- which is what it did before rd vms-b5b0 gave the engine a full resource identity to key on. One system's QMAN$ in UIC group 0 and another's in group 1 then collapse into ONE entry: a lookup for either is answered with the OTHER's master, and the directory routes a lock request at a system that does not master that resource.";;
        require_fail) hd_lines <<'EOF'
*** the same NAME in another UIC group / access mode is NOT this entry: no cross-domain answer ***
*** and group 1's QMAN$ names VAX2 -- two resources, two masters, no coin toss ***
another resource domain of that name is a different resource: the asker masters it
the same name in another GROUP is another resource
the same name in another ACCESS MODE is another resource
a departure drops every entry its system mastered
EOF
                      ;;
        esac;;

    dlm-dir-remove-by-anyone)
        case "$_f" in
        facility)     echo "the lock directory's entry removal (vms_dlm_dir_remove(), rd vms-8219): only the system the entry names as master may remove it -- a removal from any other system is refused and counted";;
        targets)      echo "kernel-core/vms_dlm_dir.c";;
        suites_red)   echo "test_dlm_dir";;
        isolation)    echo "isolated";;
        why)          echo "vms_dlm_dir_remove()'s master check is disarmed, so a VMS system's op-0x04 removal deletes ANOTHER system's directory entry; the next lookup is answered 'you master it' and the resource has two masters -- the data-integrity failure the directory exists to prevent.";;
        require_fail) hd_lines <<'EOF'
a removal from a system that is not the master removes nothing
the master's removal does
EOF
                      ;;
        esac;;

    dlm-resource-name-keyed-by-c-string)
        case "$_f" in
        facility)     echo "the engine's COUNTED resource-name key (res_name_eq() + resource_hash_key(), rd vms-326): a VMS resource name is 1..31 counted bytes that MAY CONTAIN NULs, so two names that differ only after an embedded NUL are two resources";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_lock_proxy";;
        isolation)    echo "isolated";;
        why)          echo "the two places that KEY a resource by its name -- the hash bucket and the equality test -- are put back to the C-string spelling they had before rd vms-326: the bucket hashes up to the name's first NUL and the comparison is a strncmp. That is one property (the name is keyed by its COUNT) disarmed in the two places that implement it, and it reinstates a measured defect: VMS names an RMS file-access lock 'RMS\$' + 6 FID bytes + 0x02 + a 12-byte volume label + three NULs, so the SAME file id on two DIFFERENT volumes compares equal at its first NUL and becomes ONE cluster-wide resource -- node A writing one file then refuses node B's read of another (rd vms-acf3), and the 7-byte truncation is what goes on the wire, where it hashes to a value no real VAX ever sent (0 of 1,130, tools/cluster/dlm_rms_name_hash_check.py). The fourth reddened assertion is the EXECUTIVE's own file-access lock (vms_lock_rms_file_enq) meeting the same collision from the other side: the same file id on two volumes becomes one resource there too.";;
        require_fail) hd_lines <<'EOF'
*** ...and carries all 26 bytes, NULs included ***
*** and the two identities have DIFFERENT directory hashes: the truncation had one ***
*** the VAX1DATA name is granted at EX at the same time: two files, two resources ***
*** ...while the same file id on ANOTHER VOLUME is granted: the collision rd vms-acf3 measured is gone ***
EOF
                      ;;
        esac;;

    dlm-exec-enq-takes-the-callers-identity)
        case "$_f" in
        facility)     echo "the identity an EXECUTIVE-INTERNAL \$ENQ states for its own service's resource (enq_resource_identity()'s stated-identity arm, rd vms-326): the RMS file-access lock is (UIC group 0, access mode 1 = EXECUTIVE) because the executive takes it, not the user-mode process that asked";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_lock_proxy";;
        isolation)    echo "isolated";;
        why)          echo "enq_resource_identity() ignores the identity the executive STATED and falls through to the enqueuing process's own UIC group and access mode -- which is what a userspace RMS taking this lock for itself would produce. The access mode is part of the RESOURCE's identity (the directory hash is computed over it), and a real VAX's RMS file-access lock is (group 0, mode 1) on all 1,130 captured frames, so a lock taken at a user process's (group 20, mode 3) is a DIFFERENT RESOURCE from the VAX's: the two do not contend and both nodes can hold EX on one file -- the inverse of the collision rd vms-acf3 measured, and a worse one. Single-condition disarm of the stated-identity arm; the name, its count and the serialization are untouched, which is what makes the two reddened assertions exactly the identity.";;
        require_fail) hd_lines <<'EOF'
*** at UIC group 0 -- not the process's group 20 ***
*** and ACCESS MODE 1 (executive) -- not the process's mode 3 ***
EOF
                      ;;
        esac;;

    dlm-lkid-guard-disabled)
        case "$_f" in
        facility)     echo "dlm_lkid_pair_put()'s fc8540ae INVLOCKID guard (the 'no lock-id-bearing builder accepts a placeholder lock id' rule test_codec_dlm.c's own header names as THE HARD LESSON -- a placeholder lock id crashed a real VAX)";;
        targets)      echo "kernel-core/vms_cluster_codec_dlm.c";;
        suites_red)   echo "test_codec_dlm";;
        isolation)    echo "isolated";;
        why)          echo "dlm_lkid_pair_put()'s shared guard ('req_lkid == VMS_DLM_LKID_UNSET || master_lkid == VMS_DLM_LKID_UNSET -> VMS_CODEC_E_INVAL'), which vms_dlm_deq_build(), vms_dlm_blkast_build() and vms_dlm_grant_notify_build() all call before writing a single byte, is disarmed. A $DEQ, a BLKAST or a DEFERRED GRANT naming lock-id 0 -- the exact fc8540ae shape -- is built and sent instead of refused. That the deferred grant reddens here too is the point: it shares the guard rather than carrying its own copy of it (rd vms-a4d7).";;
        require_fail) hd_lines <<'EOF'
  master_lkid==0 REFUSED on $DEQ (0x03)
  req_lkid==0 REFUSED on $DEQ (0x03)
  both lock ids 0 REFUSED (they do not cancel out)
  master_lkid==0 REFUSED on BLKAST (0x05)
  req_lkid==0 REFUSED on BLKAST (0x05)
*** a refused build wrote NO byte at all ***
*** no master handle: REFUSED. A placeholder handle is what bugchecked VAX1 with INVLOCKID ***
*** no requester handle: REFUSED -- the grant would name nobody's lock ***
EOF
                      ;;
        esac;;

    dlm-requester-hash-refusal-uncounted)
        case "$_f" in
        facility)     echo "the DLM requester's directory-lookup refusal accounting (dq_route_check(): a lookup with no wire-learned hash must be COUNTED, the property that cures the grant storm)";;
        targets)      echo "kernel-core/vms_dlm_scs_fsm.c";;
        suites_red)   echo "test_dlm_requester";;
        isolation)    echo "isolated";;
        why)          echo "dq_route_check()'s 'f->hash_unknown_refused++;' in the to-directory/no-known-hash branch is dropped -- range-anchored to that FIRST site only, leaving the second (the redirect-resolve path's own copy) untouched. The refusal itself (DLM_REQ_E_NOHASH, nothing sent) still fires -- only the count goes silent. This route check is the SAME one both a fresh post AND every retransmit of an already-outstanding request run through, so both scenarios in the suite redden -- MEASURED, not merely the one the docstring first names.";;
        require_fail) hd_lines <<'EOF'
counted
every refused attempt was counted
EOF
                      ;;
        esac;;

    dlm-requester-drops-the-untransmitted-post)
        case "$_f" in
        facility)     echo "THE REQUESTER ARM's retention of a post whose frame did not go out (dq_post_not_sent(), rd vms-97c2): the engine is ASLEEP on a proxy LKB for that request, so the wire record must survive to be retried or failed";;
        targets)      echo "kernel-core/vms_dlm_scs_fsm.c";;
        suites_red)   echo "test_dlm_requester";;
        isolation)    echo "isolated";;
        why)          echo "the TRANSIENT arm stops retaining the block: a send the connection manager could not take frees the request instead of leaving it on the retransmit ladder. That is what shipped, and it is an UNBOUNDED SILENT HANG -- enq_proxy_request() has already allocated the proxy LKB and a synchronous \$ENQ is asleep in enq_wait_sync(), whose proxy wait only an answer about THIS request can end. With no block there is no ladder and no dq_fail(), so one momentarily-full SCS credit-wait pool wedges the calling process for ever, with nothing on the wire and nothing on the console. MEASURED on the public cluster demo (visitor-gate run 38760989407, V0.7-10, 7 of 8 CN=3 cases): the OVMX/VAX member's ACP volume-sync \$ENQ went quiet mid-STARTUP.COM and the node never offered Username: again in 39 minutes while its executive went on serving both peers.";;
        require_fail) hd_lines <<'EOF'
*** the request block SURVIVES -- the ladder owns it ***
*** the beat retransmits the deferred request ***
and ONE frame went out
*** the sleeping $ENQW was told, exactly once ***
*** the beat reaches it: it is NOT parked in ST_GRANTED ***
and the conversion really went out
EOF
                      ;;
        esac;;

    dlm-hash-empty-name-not-refused)
        case "$_f" in
        facility)     echo "vms_dlm_name_hash()'s honest refusal of a name the wire cannot carry (rd vms-66fe: a value nobody can compute is never invented, INV-6)";;
        targets)      echo "kernel-core/vms_dlm_hash.c";;
        suites_red)   echo "test_dlm_hash";;
        isolation)    echo "isolated";;
        why)          echo "the 'name_len == 0u' half of vms_dlm_name_hash()'s range check is dropped, so a ZERO-LENGTH resource name is hashed -- the identity block's own length byte says 1..31 -- and *out is written for an identity the caller never had. The hash itself is untouched: the 1216 captured-value rows stay green, which is the point. A hash that answers for an empty name is exactly the shape of defect that puts a confident number on the wire for a resource that does not exist, and the directory node then masters it to the sender (memory cluster-promotion-gap).";;
        require_fail) hd_lines <<'EOF'
a zero-length name is refused
a refusal writes nothing (INV-6)
a zero-length sub name is refused
EOF
                      ;;
        esac;;

    dlm-hash-coverage-claims-too-much)
        case "$_f" in
        facility)     echo "the PROVEN-COVERAGE masks in vms_dlm_hash.h (rd vms-b5b0): each one is exactly the set of values a real OpenVMS VAX has been WATCHED hashing, derived in the test from the corpus and the driven run -- never widened by hand";;
        targets)      echo "kernel-core/vms_dlm_hash.h";;
        suites_red)   echo "test_dlm_hash";;
        isolation)    echo "isolated";;
        why)          echo "VMS_DLM_HASH_LEN_PROVEN is widened by hand to every length 1..31, including the two (23 and 29) the driven run pre-registered and the VAX never put on the wire. The arithmetic is untouched -- all 1216 captured rows stay green, which is the point -- but the executive would now ROUTE on a value for an identity no VMS node has been observed producing one for, and a wrong value makes the directory node scan the wrong chain and install the sender as master of somebody else's resource (memory cluster-promotion-gap). The test derives the masks from the two proof artifacts, so a hand-widened constant has nowhere to hide.";;
        require_fail) hd_lines <<'EOF'
VMS_DLM_HASH_LEN_PROVEN is exactly the observed lengths
a 23-byte name is refused (never seen on the wire)
a 29-byte name is refused (never seen on the wire)
EOF
                      ;;
        esac;;

    dlm-engine-extrapolates-the-hash)
        case "$_f" in
        facility)     echo "the ENGINE's refusal to route a resource whose identity is outside the proven coverage (vms_lock.c dir_hash_compute, rd vms-b5b0): learned, or proven-computed, or SS\$_UNSUPPORTED -- never extrapolated";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_lock_dir";;
        isolation)    echo "isolated";;
        why)          echo "dir_hash_compute() is pointed at the UNGATED vms_dlm_name_hash() instead of vms_dlm_name_hash_proven(), so the engine computes -- and ROUTES, and puts on the wire -- a value for an identity no VMS node has been watched hashing (supervisor mode; a UIC group in the system range). The value is arithmetically well-defined and that is exactly the danger: it does not fail locally, it makes the receiving directory node scan the wrong chain, miss the name and install OVMX as the master of a resource somebody else already masters, at 35 frames a second (memory cluster-promotion-gap).";;
        require_fail) hd_lines <<'EOF'
*** and NOTHING was put on the wire (the anti-LARP clause) ***
the vector was not consulted: there was no value to index it with
*** and the local-only mastery is COUNTED, not silent ***
the readback reports NO directory rather than a guessed one (INV-6)
...and says plainly that THIS node masters it
and sends nothing
*** counted as an uncovered-identity local mastery ***
  with nothing sent
EOF
                      ;;
        esac;;

    dlm-grant-handles-swapped)
        case "$_f" in
        facility)     echo "THE TWO LOCK HANDLE SLOTS of a DLM request/grant (vms_cluster_codec_dlm.h, rd vms-b5b0): body[20:24] is the MASTER's handle and body[24:28] the REQUESTER's -- a grant that returns them the other way round cannot be correlated by the requester";;
        targets)      echo "kernel-core/vms_cluster_codec_dlm.h";;
        suites_red)   echo "test_codec_dlm";;
        isolation)    echo "isolated";;
        why)          echo "the two handle offsets are swapped back to the reading this codec shipped with. That reading cost a 65,356-frame request storm against a real VAX V7.3 node in 63.7 s (1026/s): VAX1 could not match OVMX's grant to its own lock, because its handle was nowhere in the frame, so it re-sent -- and OVMX answered 65,340 times. An operator stopped it. The byte-for-byte reproduction of a real master's grant (test_real_grant_is_reproduced, on a captured request/grant pair) is what now holds the slots in place. Since rd vms-85f the QUEUED answer reddens too: its admission check compares the engine's recorded requester handle against the one the request carries at body[24:28], so a swapped slot makes it refuse to answer at all.";;
        require_fail) hd_lines <<'EOF'
  body[20:24] == 0x080001cd, the MASTER's handle -- which is why a release names its lock here: the GRANT assigned this requester
  body[20:24] == 0x0a0003a4, the MASTER's handle
  body[20:24] == 0x0a0003af, the MASTER's handle for the resource
  body[20:24] == the MASTER's handle for the lock being converted (a convert names the lock on the master; slots per rd vms-b5b0)
  body[20:24] == the MASTER's handle, which the GRANT assigned (rd vms-b5b0 relabelled the slot)
  body[20:24] echoes the request's own master-slot placeholder UNCHANGED: a deny assigns no handle (slots per rd vms-b5b0)
  body[20:24] is THE MASTER's handle (rd vms-b5b0 relabelled it; the byte value is the ac4 one)
  body[20:24]: the master-handle slot, carrying the GROUNDED PID-form placeholder (no master handle yet)
  body[24:28] == 0x2b000489, the requester's own handle (rd vms-b5b0 relabelled the slot) -- the driving ENQ for 'OVMXLVB3' carried
  body[24:28] == 0x3a0004eb, the REQUESTER's own handle (rd vms-b5b0 relabelled the slot), the driving ENQ for 'OVMXDEQ1' carried
  body[24:28] == 0x570001b7, the requester's own handle for 'OVMXLV01', echoed by the grant
  body[24:28] == 0x590004e3, the holder's own handle (rd vms-b5b0 relabelled the slot) -- the EX holder's ENQ for 'OVMXBLK2' carried
  body[24:28] == the requester's own handle
  body[24:28] is THE REQUESTER's own handle
  body[24:28]: this composed specimen leaves the requester's own slot 0 (a real VAX puts its handle there -- see dlm-real-enq-request)
*** and carries the handle the MASTER assigned ***
*** body[20:24] is the MASTER's handle slot, carrying the PID-form placeholder on a fresh ENQ ***
*** body[24:28] is THE REQUESTER's own handle (0x090003cd -- a value no master ever sent it) ***
*** every byte of the real grant that this codec owns is reproduced exactly (128 of 132, the value block's sequence included) ***
*** the grant ECHOES the requester's handle -- which is the correlation OVMX was breaking ***
builds back from the typed struct
every CITED byte of the real specimen is byte-exact
  OVMX writes the commonest real form (0x14/0x00, 0x00) -- inside the measured envelope, and a deviation row
  and it reads both handles out of the real frame
  body[36:44] stays zero: a ROOT answer names no parent
  either half of body[36:44] makes it a sub-lock request
  the mode the requester asked for (EX) rides back, not cleared
*** a queued SUB-LOCK request is REFUSED, not answered with a minted S0 address ***
OVMX builds the queued answer for pair A
OVMX builds the queued answer for pair B
the built queued answer equals the real master's, byte for byte
  body[20:24] the master's handle (VAX1's grant, frame 1475)
  body[24:28] the releaser's own handle (frame 1474)
EOF
                      ;;
        esac;;

    dlm-grant-record-omitted)
        case "$_f" in
        facility)     echo "THE GRANT RECORD a real master's grant always carries (vms_cluster_codec_dlm.c, rd vms-b5b0): body[28]=0x10 and body[32:36]={01 00 fa 00}, whose body[34]=0xfa is the outcome byte every answer is read by";;
        targets)      echo "kernel-core/vms_cluster_codec_dlm.c";;
        suites_red)   echo "test_codec_dlm";;
        isolation)    echo "isolated";;
        why)          echo "the grant record is left out of a built grant, exactly as the lab build did. Without it body[34] -- the position a directory answer carries 0xf9/0xf8 in and a grant 0xfa -- reads 0x00, a value no real answer carries: the requester has no outcome to read. 38 of 38 real grants in the reference capture carry the record.";;
        # THE SET SHRANK ON PURPOSE (rd vms-380). It used to include the two
        # op-0x0f answers, because vms_dlm_op0f_ack_build wrote this same
        # record. The narrowed answer builder writes only body[34] (246 of 246
        # real answers rewrite nothing else), so this mutation CANNOT reach the
        # op-0x0f answers any more and naming them would be a lie about what it
        # does. Those two assertions still run, and they stay mutation-covered
        # by dlm-op0f-member-answers-as-new-master and by
        # dlm-rm-ack-rewrites-the-grant-record. The op-0x12 answer's half of
        # this one writer has its own control, dlm-rm-lock-answer-record-omitted.
        require_fail) hd_lines <<'EOF'
*** every byte of the real grant that this codec owns is reproduced exactly (128 of 132, the value block's sequence included) ***
EOF
                      ;;
        esac;;

    dlm-echo-guard-never-caps)
        case "$_f" in
        facility)     echo "THE ECHO GUARD (vms_dlm_echo_guard.c, rd vms-b5b0): this node stops answering a system that keeps re-sending one request it has already answered identically";;
        targets)      echo "kernel-core/vms_dlm_echo_guard.c";;
        suites_red)   echo "test_dlm_echo_guard";;
        isolation)    echo "isolated";;
        why)          echo "the guard is made to admit every answer, so a reply loop runs without end again. The guard is the TEETH that makes the measured storm class self-limiting whatever causes it next: 63.7 s of 1026-frames-per-second against a real VAX ended because a human noticed, not because either executive stopped. OVMX must never be the node that keeps feeding a peer a frame it cannot use (memory ovmx-never-crashes-a-peer).";;
        require_fail) hd_lines <<'EOF'
*** ...and the loud system is STILL capped after a crowd of quiet ones passed through: a peer cannot flush the guard by varying who asks ***
*** and the run is still capped: capping the compared length does not cost the guard its teeth ***
*** every one after that was WITHHELD: 63 s of storm becomes 8 frames ***
*** exactly VMS_DLM_ECHO_MAX_SAME identical answers went out of a thousand asked for ***
VAX1's loop is being withheld
and the console line is flagged exactly ONCE, however long the peer keeps asking (65,000 identical console lines is its own denial of service)
one conversation hit the bound
the guard's own counter agrees -- a real number for SHOW CLUSTER/diagnostics, not a log line
the loud system is capped
EOF
                      ;;
        esac;;

    dlm-deadlock-search-follows-remote-holders)
        case "$_f" in
        facility)     echo "the node-local DEADLOCK SEARCH (vms_lock.c check_deadlock, rd vms-ci.6 ev11): it does not walk through the cluster delivery process, which owns every remote system's lock";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_lock_host";;
        isolation)    echo "isolated";;
        why)          echo "the search follows the delivery process's other waiting locks as if they were the blocker's own wait-for edges: two VAXes contending for one resource become one owner blocking itself, and without the step budget the search re-pushes them forever with res->lock held -- the lab OVMX node spun CPU 0 into an RCU stall the moment a local CONVERT queued behind a VAX EX (2026-10-09 11:12Z).";;
        require_fail) hd_lines <<'EOF'
*** and it never needed the step budget: a remote holder's other waits are not this request's wait-for edges ***
EOF
                      ;;
        esac;;

    dlm-op0f-member-answers-as-new-master)
        case "$_f" in
        facility)     echo "the answer to a real VMS member's op-0x0f (vms_cluster_codec_dlm.c vms_dlm_op0f_ack_build, rd vms-cab/vms-50d): the request echoed as 82/15 with the 01 00 fa 00 record; body[28:32] cleared ONLY by the remaster's new master, kept by every other member (3299/3299 real pairs)";;
        targets)      echo "kernel-core/vms_cluster_codec_dlm.c";;
        suites_red)   echo "test_codec_dlm";;
        isolation)    echo "isolated";;
        why)          echo "a member that is NOT the new master answers in the new master's form -- what OVMX wrongly sent in run ci6-evac-16. Without any answer the sender's file system stalls after a departure (measured, ci6-evac-15).";;
        require_fail) cat <<'EOF'
*** a member's op-0x0f answer equals the real VAX's, body[28:32] KEPT ***
EOF
                      ;;
        esac;;

    dlm-queued-convert-answered-as-granted)
        case "$_f" in
        facility)     echo "the immediate answer to a CONVERT this master QUEUED (vms_cluster_codec_dlm.c vms_dlm_convert_response_build_queued, rd vms-cab): the request echoed with outcome 0xfb, exactly as a real VAX master answers";;
        targets)      echo "kernel-core/vms_cluster_codec_dlm.c";;
        suites_red)   echo "test_codec_dlm";;
        isolation)    echo "isolated";;
        why)          echo "the queued answer claims GRANTED (0xfa): the VAX would believe it holds a mode it does not -- two holders of one EX. Without any answer at all the VAX process waits in RWSCS for ever (measured, ci6-evac-13).";;
        require_fail) hd_lines <<'EOF'
*** the queued-CONVERT answer equals the real VAX master's, byte for byte after the envelope ***
  ... outcome byte 0xfb (queued)
EOF
                      ;;
        esac;;

    dlm-local-release-tells-nobody)
        case "$_f" in
        facility)     echo "THE LOCAL RELEASE's half of a deferred GRANT (vms_lock.c vms_deq_core -> dlm_flips_*, rd vms-28bd): a \$DEQ that flips a cross-node waiter to granted NOTIFIES the wire arm, so the peer whose lock it is gets told";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_dlm_deq_reachable";;
        isolation)    echo "isolated";;
        why)          echo "the \$DEQ path goes back to advancing the queue in silence, which is what shipped before. MEASURED COST, twice on real hardware: 2026-10-09 on vaxlab-3 and 2026-10-21 (tests/lab/captures/vms-3ac-promote-20261021). Both times this executive GRANTED the lock -- \$GETLKI reads the mode back -- and told nobody, and the real VAX's process sat in RWSCS where even STOP could not complete it. It is the ci.6 evacuation's own sequence: OVMX holds the workload lock, a real VAX queues behind it, OVMX's holder ends.";;
        require_fail) hd_lines <<'EOF'
*** the engine told the arm exactly once that it advanced a queue for another system ***
  and counted it as reported
  naming the SYSTEM and this node's own handle for its lock -- and nothing else
*** and that key produces a GRANT FRAME: the lock reads back as granted for that system, and the op-0x02 the corpus puts at that moment is built from what the read reported ***
  the four values are the lock database's, read at send time
  including the mode the engine really granted (EX)
  and the SECOND read, the mode that LKB asked for -- equal at a grant, and body[31] on the wire
*** and the frame the peer receives is a cat-0x02 op-0x02 naming its own handle and ours ***
*** with the mode $GETLKI independently says this engine granted, in BOTH mode cells -- 95 of 95 real deferred grants carry them equal ***
*** ...and the flip nobody could be told about is COUNTED, not dropped ***
*** and the key the GRANT path takes with is the key the arm RETAINED under -- the one thing section 12 could not disagree about ***
*** so the deferred grant is built from that read ***
  and it names the SECOND requester's handle and the SECOND LKB, so the cancelled request cannot be what the peer receives -- the engine's own read is the only source
  naming the peer and the SECOND LKB, not the cancelled one
the engine reports exactly one advanced queue -- what the lab read as `local advances=1`
the lock reads back as granted for that system at the moment of the send
EOF
                      ;;
        esac;;

    dlm-rundown-release-tells-nobody)
        case "$_f" in
        facility)     echo "THE RUNDOWN / \$DEQALL SWEEP's half of it (vms_lock.c lock_teardown_locked -> dlm_flips_append, rd vms-28bd): the sweep carries each resource's flips out to lock_sweep_run's blockable context and reports them there";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_dlm_deq_reachable";;
        isolation)    echo "isolated";;
        why)          echo "the sweep stops carrying its flips out, so an image RUNDOWN advances a cross-node queue in silence while an explicit \$DEQ still reports it. That is the door the evacuation actually uses -- the workload holder EXITS, it does not \$DEQ -- so a fix that covered only the \$DEQ path would read as fixed and hang in the demo.";;
        require_fail) hd_lines <<'EOF'
*** the RUNDOWN / $DEQALL SWEEP door reports the flip too -- reported from the sweep's own blockable context, not the $DEQ path ***
EOF
                      ;;
        esac;;

    dlm-grant-advance-uncounted)
        case "$_f" in
        facility)     echo "THE COUNT OF A FLIP NOBODY COULD BE TOLD ABOUT (vms_lock.c dlm_flips_report, rd vms-28bd): with no wire arm bound the grant still happened, and the fact that it could not be announced is published";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_dlm_deq_reachable";;
        isolation)    echo "isolated";;
        why)          echo "the counter bump goes, so a node that granted a lock it could never announce looks exactly like a node that had nothing to announce. That is the anti-LARP tripwire for this whole item: the DEFECT it replaces was silence, and silence that is not counted is indistinguishable from correctness (INV-6, and the same discipline as deferred_grants_owed).";;
        require_fail) hd_lines <<'EOF'
*** ...and the flip nobody could be told about is COUNTED, not dropped ***
*** ...and the grant nobody could be told about is COUNTED ***
EOF
                      ;;
        esac;;

    dlm-release-opens-a-transaction)
        case "$_f" in
        facility)     echo "THE RELEASE's ENVELOPE (vms_cluster_codec_dlm.c vms_dlm_body_is_notification, rd vms-194 D1): an op-0x03 is a NOTIFICATION, so the connection manager opens no transaction for it";;
        targets)      echo "kernel-core/vms_cluster_codec_dlm.c";;
        suites_red)   echo "test_cnxman_coord";;
        isolation)    echo "isolated";;
        why)          echo "the release goes back to being treated as a message somebody answers, so every one mints a transaction token on the CSB, assigns it to a message no peer will ever answer, and leaves it open. MEASURED (tools/cluster/dlm_deq_census.py over every committed pcap): 0 of 9,858 real releases carry a transaction at body[4:8] and the corpus holds ZERO cat-0x82 op-0x03 answers -- while OVMX opened one on 11 of 11 of its own. It is the envelope-inconsistency class the ovmx-never-crashes-a-peer memory names as crash vector 1 (the one that produced CNXMGRERR), in the one frame family that has already bugchecked two lab VAXes.";;
        require_fail) hd_lines <<'EOF'
*** the shipping predicate calls a release a NOTIFICATION: nobody answers one (0 answers in the 41,049 real releases' corpus) ***
*** and body[4:8] is ZERO: no token is minted on the CSB for a message no peer will ever answer ***
the shipping composer opens no transaction on it
a value-block release is still a notification: no transaction
EOF
                      ;;
        esac;;

    dlm-d63-sub-request-carries-no-hash)
        case "$_f" in
        facility)     echo "a SUB-resource carries its own hash, computed from its identity and its ROOT parent's held value (vms_lock.c enq_sub_take_tree_hash, vms_dlm_hash.c vms_dlm_sub_name_hash_proven, rd vms-d63)";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_lock_proxy";;
        isolation)    echo "isolated";;
        why)          echo "the sub request goes out with ZERO at body[128:132], the form of the vms-5fa r5 fire: the real VAX1 master found no RSB by that value and granted every one of 161 OVMX F11B\$s<12> requests on a fresh one, (0,0) vbseq 0, while its own F11B\$s<12> RSB 879D7380 never held OVMX's lock (SDA 0 of 600). Real sub requests carry the sub hash on 28,532 of 28,532.";;
        require_fail) hd_lines <<'EOF2'
*** and carrying the SUB's hash, off its parent's held value -- the value VAX1 finds its own F11B$s<12> RSB by, never the zero that made it grant a fresh RSB (vms-5fa r5) ***
*** and it carries the SUB's hash, off the root's value (rd vms-d63; the function is VAX2's own on S0 under RMT9, b67a frame 235 -- test_dlm_hash) ***
EOF2
                      ;;
        esac;;

    dlm-d63-xqp-lock-not-system)
        case "$_f" in
        facility)     echo "the XQP's F11B\$s request is a SYSTEM-wide lock (LCK\$M_SYSTEM, wire 0x0010 at body[28:30]) as every real XQP F11B\$ request is (vms_lock.c vms_lock_acp_file_ser, rd vms-d63)";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_dlm_mixed_master";;
        isolation)    echo "isolated";;
        why)          echo "the request goes out without SYSTEM, the form of the vms-5fa r4 fire: VAX1 granted every OVMX F11B\$s request an empty value block (vbseq 0), including the one right after OVMX's marked release, so VAX1's own system-wide F11B\$s<12> never saw OVMX's change. SYSTEM goes with the group-0 identity on 76,116 of 76,116 real requests.";;
        require_fail) hd_lines <<'EOF2'
*** and SYSTEM (0x0010), as VAX2's: the system-wide resource VAX1's own F11B$s lock is on (rd vms-d63 r4) ***
EOF2
                      ;;
        esac;;

    dlm-d63-release-queue-drops-the-value-block)
        case "$_f" in
        facility)     echo "the wire arm's RELEASE QUEUE keeps a written value block with the release it stages (vms_dlm_scs_fsm.c relq_record_from_post, rd vms-d63)";;
        targets)      echo "kernel-core/vms_dlm_scs_fsm.c";;
        suites_red)   echo "test_dlm_mixed_master";;
        isolation)    echo "isolated";;
        why)          echo "the staged snapshot keeps its four lock-id fields and drops the engine's write mark and block, so every F11B\$s release leaves unmarked and empty. MEASURED COST (vms-5fa r3, PR #2006 f11b-ser-trace.txt): 48 of 48 OVMX releases of F11B\$s locks unmarked and zero, and VAX1 overwrote OVMX's EVAC.DAT records again.";;
        require_fail) hd_lines <<'EOF2'
*** its body[30:36] is VAX2's own form for a written release (01 00 01 00 00 00): the WRITE MARK survived the release queue ***
*** and body[36:52] carries (3,1) -- VAX2's frame 26 carries its own block there the same way ***
EOF2
                      ;;
        esac;;

    dlm-d63-request-asks-for-no-value-block)
        case "$_f" in
        facility)     echo "an op-0x01 request carries LCK\$M_VALBLK at body[28] bit 0 (vms_cluster_codec_dlm.c vms_dlm_enq_request_build, rd vms-d63) -- a real master hands a value block only to a request that sets it";;
        targets)      echo "kernel-core/vms_cluster_codec_dlm.c";;
        suites_red)   echo "test_dlm_mixed_master";;
        isolation)    echo "isolated";;
        why)          echo "the request goes out with body[28:30] all zero -- what OVMX sent in the vms-5fa r3 fire, where VAX1 granted its F11B\$s requests with an empty value block (vbseq 0) 48 of 48 times while VAX2's, carrying 0x0239, got (1,1).";;
        require_fail) hd_lines <<'EOF2'
*** body[28:30] carries VALBLK (0x0001), as VAX2's F11B$s request (0x0239): the request asks the master for the value block ***
*** and SYSTEM (0x0010), as VAX2's: the system-wide resource VAX1's own F11B$s lock is on (rd vms-d63 r4) ***
  and SYNCSTS (0x0008), as VAX2's
EOF2
                      ;;
        esac;;

    dlm-d63-release-writes-no-value-block)
        case "$_f" in
        facility)     echo "a \$DEQ of a lock held at PW/EX with LCK\$M_VALBLK WRITES its value block to the master (vms_lock.c dlm_proxy_fill_post write_valblk on VMS_DLM_POST_DEQ, rd vms-d63) -- how OVMX's F11B\$s release tells a VAX the file header changed";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_lock_proxy";;
        isolation)    echo "isolated";;
        why)          echo "the release of the XQP's per-file serialization lock goes out unmarked and without its block -- what OVMX did before rd vms-d63. MEASURED COST 2026-11-02 (tests/lab/captures/vms-5fa-shared-volume-r2-20261102): OVMX appended seq 11..20 to EVAC.DAT and rewrote its header, VAX1's cached header never learned of it, and VAX1 wrote its own seq 11..20 over OVMX's records -- the final file held 1169 records, every one VAX1's.";;
        require_fail) hd_lines <<'EOF2'
*** and its release is MARKED as writing the value block ***
EOF2
                      ;;
        esac;;

    dlm-623-sublock-in-own-directory)
        case "$_f" in
        facility)     echo "a SUB-resource is never looked up in, or claimed into, this node's own lock directory: only ROOT resources are in a directory (Davis p. 6-29), and a sub of a tree mastered here is mastered here (vms_lock.c dlm_resolve_master, rd vms-623)";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_lock_proxy";;
        isolation)    echo "isolated";;
        why)          echo "the XQP's F11B\$s<fid> sub-lock (rd vms-d63) is claimed in the own directory under the substrate's placeholder CSID 1 while the node boots alone; once the cluster assigns its CSID the lookup reads that entry as another system's mastery and refuses the \$ENQ SS\$_UNSUPPORTED. MEASURED COST 2026-11-04 (V0.7-15 preflight on a30f53d81, openvmx-site run 41859451749): the cluster web demo's Node A failed IO\$_ACCESS of SYS0.DIR during its join, IMGACT reported %IMGACT-F-IMGNOTFND for DCL.EXE, PROVISION failed and the node powered down.";;
        require_fail) hd_lines <<'EOF2'
*** an access after the join takes F11B$s<11> too -- never SS$_UNSUPPORTED (the IMGNOTFND DCL.EXE of rd vms-623) ***
*** the lock directory is never asked about, or told of, the F11B$s SUB-resource: only roots are in a directory ***
  and nothing went on the wire: the tree is mastered here
EOF2
                      ;;
        esac;;

    dlm-d63-read-holder-writes-the-master-block)
        case "$_f" in
        facility)     echo "the MASTER stores a peer's released value block only for a lock it holds for that peer at PW/EX (vms_lock.c vms_lock_dlm_xnode_deq, rd vms-d63)";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_dlm_mixed_master";;
        isolation)    echo "isolated";;
        why)          echo "a peer's CR (or NL) lock, released with the write mark, overwrites the master's value block -- a block a read-mode holder was never entitled to set, which on an F11B\$s resource is another node's header counter rolled back or forged.";;
        require_fail) hd_lines <<'EOF2'
*** a CR holder's marked release writes nothing: only PW/EX may set the block ***
EOF2
                      ;;
        esac;;

    dlm-release-carries-the-lock-mode)
        case "$_f" in
        facility)     echo "body[30] OF A RELEASE (vms_cluster_codec_dlm.c vms_dlm_deq_build, rd vms-194 D2/D3): the MEASURED cell, written by the builder itself, never the lock mode the caller holds";;
        targets)      echo "kernel-core/vms_cluster_codec_dlm.c";;
        suites_red)   echo "test_codec_dlm";;
        isolation)    echo "isolated";;
        why)          echo "the builder goes back to putting the LKB's lock mode at body[30], which is how a release of an EX lock carried a 5. DRIVEN ON REAL HARDWARE (tests/lab/captures/vms-194-release-arm-20261021): nine releases on a real two-node V7.3 cluster, one variable each -- the held mode over all six of NL/CR/CW/PR/PW/EX, a non-NULL co-holder, and the roles swapped -- and body[30] reads 0 in every one, so it is NOT the mode. The corpus bounds it the same way: 41,049 real releases carry only 0 or 1. It is the minted-value class that has already bugchecked two lab VAXes (rd vms-239 r17/r19, rd vms-3ac), in the one frame family that did it.";;
        require_fail) hd_lines <<'EOF'
*** body[30] is the MEASURED cell, never the lock mode: the arm's nine releases all carry 0 ***
  ...and the caller's parse-only rel_cell is NOT echoed onto this node's wire
EOF
                      ;;
        esac;;

    dlm-local-convert-grants-nobody)
        case "$_f" in
        facility)     echo "THE LOCAL DOWN-CONVERT's grant pass (vms_lock.c vms_ioctl_convert's immediate branch, rd vms-9db): giving strength back runs try_grant_waiters, as it does at every other call site";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_lock_host";;
        isolation)    echo "isolated";;
        why)          echo "the branch goes back to setting granted_mode and unlocking, which is how it shipped: the ONLY one of the six try_grant_waiters call sites that ran no pass. A process holding EX that converts DOWN to CR then frees strength and grants NOBODY -- not a remote waiter and not a LOCAL one -- and the waiting request sits on res->waiting until some unrelated event on that resource runs the pass. MEASURED on two local processes against the real engine before the fix (test_lock_host.c: the waiter's own synchronous \$ENQW never returned).";;
        require_fail) hd_lines <<'EOF'
*** the DOWN-CONVERT GRANTED THE WAITER: freeing strength runs the grant pass, as it does at every other call site (rd vms-9db) ***
EOF
                      ;;
        esac;;

    dlm-local-convert-tells-nobody)
        case "$_f" in
        facility)     echo "THE LOCAL DOWN-CONVERT's notification (vms_lock.c vms_ioctl_convert, rd vms-9db + rd vms-28bd): a peer this convert granted is TOLD, from outside the resource lock";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_dlm_deq_reachable";;
        isolation)    echo "isolated";;
        why)          echo "the grant still happens and the peer is never told -- the rd vms-28bd silence by one more door. It is the evacuation's own shape: this node masters the workload's tree, a real VAX is queued for EX behind a local holder, and the holder DEMOTES rather than exiting (what a process that keeps the file open but drops write access does). The peer's process would sit in RWSCS on a lock this node's database already says it holds.";;
        require_fail) hd_lines <<'EOF'
*** ...and the peer is TOLD: a local convert is a release door like every other ***
  naming the peer and the handle this node granted it
*** ...and the grant nobody could be told about is COUNTED ***
EOF
                      ;;
        esac;;

    dlm-proxy-holder-not-in-compat)
        case "$_f" in
        facility)     echo "THE COMPATIBILITY CHECK SEES EVERY GRANTED LOCK, PROXY INCLUDED (vms_lock.c lock_compatible -> held_proxies_compatible, rd vms-5cd): a lock the CLUSTER granted this node, still carried as a proxy LKB, blocks an incompatible request on a resource this node masters";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_dlm_deq_reachable";;
        isolation)    echo "isolated";;
        why)          echo "the check goes back to walking res->granted alone, which is how it shipped -- and that is a DOUBLE GRANT, measured on real hardware twice in four minutes (2026-10-22, pod lab85f, tests/lab/captures/vms-5cd-doublegrant-20261022). A real VAX handed OVMX a lock tree while an OVMX process held its root at CR through a proxy; adopt_open made this node the master at once; the adoption never reached HELD (one op-0x13, not two), so the rd vms-3ac conversion never ran; and VAX2's \$ENQ for EX was answered body[34]=0xfa GRANTED, with VAX2's process in HIB believing it held EX while OVMX's own process still held CR. Two incompatible modes on one resource, the second of them a frame OVMX put on the wire.";;
        require_fail) hd_lines <<'EOF'
*** the peer's EX is QUEUED, not granted: a resource this node's own process holds at CR is not handed to another system at EX ***
*** and the engine COUNTED the withheld grant, so a fire can attribute the queue to this executive ***
  the peer's lock exists here and is granted at NL -- it is waiting, not holding
our converted lock is on the granted queue now
*** and the peer is still QUEUED: the two halves of the fix agree rather than one covering for the other ***
EOF
                      ;;
        esac;;

    dlm-proxy-compat-reads-the-asked-mode)
        case "$_f" in
        facility)     echo "...AT THE MODE THE MASTER GRANTED, NEVER THE MODE WE ASKED FOR (vms_lock.c held_proxies_compatible, rd vms-5cd): a proxy still PENDING at its master is a lock NOBODY has granted, and it blocks nothing";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_dlm_deq_reachable";;
        isolation)    echo "isolated";;
        why)          echo "the floor under the fix above is removed: EVERY proxy LKB counts as a holder, at the mode it REQUESTED, so an outstanding request of this node's own that no master has answered blocks another system. That is the mirror-image fabrication of the double grant -- queueing a peer behind a lock this executive does not hold -- and it is reachable in exactly the arrangement the fix exists for: a tree handed over while a request of ours is still outstanding.";;
        require_fail) hd_lines <<'EOF'
*** the peer's EX is GRANTED: nobody holds this resource, and an unanswered request of ours is not a lock ***
  and nothing was counted as withheld
EOF
                      ;;
        esac;;

    dlm-convert-tells-the-converter-only)
        case "$_f" in
        facility)     echo "THE INBOUND CONVERT's half of it (vms_lock.c vms_lock_dlm_xnode_convert, rd vms-28bd): a remote holder's DOWN-conversion frees strength, so a THIRD system's queued request is granted -- and the convert's own answer goes to the CONVERTER, with nowhere to carry that grant";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_dlm_deq_reachable";;
        isolation)    echo "isolated";;
        why)          echo "the door the code's OWN comment calls 'the whole point of the evacuation path' goes back to granting in silence. A real VAX demoting EX to CR on a resource OVMX masters -- which is what DISMOUNT does -- grants the other VAX's queued request, and that VAX is never told. The item's door list did not name this one; the test found it, and leaving one silent door while fixing three would read as fixed and hang in the demo.";;
        require_fail) hd_lines <<'EOF'
*** ...and peer B is TOLD -- the convert's own answer goes to peer A and has nowhere to carry peer B's grant ***
  naming peer B and the handle this node granted it, not the converter's
EOF
                      ;;
        esac;;

    dlm-queued-enq-not-answered)
        case "$_f" in
        facility)     echo "the immediate answer to a first ENQ this master QUEUED (vms_dlm_scs.c dlm_arm_reply_queued -> vms_dlm_enq_response_build_queued, rd vms-85f): a real master answers 0xfb at once, and the arm must CALL it";;
        targets)      echo "kernel-core/vms_dlm_scs.c";;
        suites_red)   echo "test_dlm_scs_arm";;
        isolation)    echo "isolated";;
        why)          echo "the queued branch goes back to saying nothing at all, which is what shipped before. MEASURED COST on real hardware 2026-10-21 20:48-20:52 UTC (tests/lab/captures/vms-3ac-promote-20261021): OVMX mastered RA7T and held its root at CR, VAX2's \$ENQW EX reached it as the master -- and OVMX sent NO DLM frame at all. VAX2's process sat in RWSCS and 'STOP HOLD2' could not complete it. The lock was really queued in OVMX's database; only the answer was missing.";;
        require_fail) hd_lines <<'EOF'
*** the QUEUED outcome really REACHES the answer -- the branch calls it, it does not merely define it ***
EOF
                      ;;
        esac;;

    dlm-queued-answer-read-as-granted)
        case "$_f" in
        facility)     echo "READING a master's 0xfb (vms_cluster_codec_dlm.c vms_dlm_enq_response_parse_body, rd vms-85f): the QUEUED outcome is resolved BEFORE the grant/deny shape test, because a queued answer has a non-zero mode byte and an echoed name and would otherwise read as a GRANT";;
        targets)      echo "kernel-core/vms_cluster_codec_dlm.c";;
        suites_red)   echo "test_codec_dlm";;
        isolation)    echo "isolated to the codec's own suite, which is where the anchor is asserted against a REAL master's captured answer; the same property is also asserted in test_dlm_deq_reachable (section 11) against this node's own emitted frame, so that suite reddens too and the driver is not asked to score it";;
        why)          echo "the queued branch is removed, so a real VAX master's 'I have QUEUED your request' is reported to this node's requester FSM as GRANTED -- and the waiting process is told it holds a lock no master gave it (INV-6). It is the mirror of the emit defect: OVMX would both fail to say 0xfb and mis-read one.";;
        require_fail) hd_lines <<'EOF'
*** the parser calls it QUEUED, not GRANTED: a 0xfb must never be reported as a lock this node holds ***
EOF
                      ;;
        esac;;

    dlm-queued-sublock-answered-anyway)
        case "$_f" in
        facility)     echo "the SUB-LOCK refusal in the queued answer (vms_cluster_codec_dlm.c dlm_req_names_parent, rd vms-85f): a request that names a parent is not answered at all, because all 93 real answers to one carry the master's own S0 address at body[40:44]";;
        targets)      echo "kernel-core/vms_cluster_codec_dlm.c";;
        suites_red)   echo "test_codec_dlm";;
        isolation)    echo "isolated";;
        why)          echo "the parent-span test always says 'no parent', so a queued SUB-LOCK request is answered with body[40:44] left as the REQUESTER's parent-master handle -- a cell this executive does not hold, in the one frame family that has already bugchecked two lab VAXes. The honest alternative exists and is counted (queued_unanswerable).";;
        require_fail) hd_lines <<'EOF'
*** a queued SUB-LOCK request is REFUSED, not answered with a minted S0 address ***
  either half of body[36:44] makes it a sub-lock request
EOF
                      ;;
        esac;;

    blk-port-op-not-stamped)
        case "$_f" in
        facility)     echo "the PORT OPCODE at abs 55 of a block-transfer frame (vms_pe_fsm.c blk_stamp_and_send, rd vms-1f64): 0x08 REQUEST DATA, 0x0c/0x0d its answer, 0x05 SEND DATA, 0x0f its acknowledgement -- measured on every real block frame";;
        targets)      echo "kernel-core/vms_pe_fsm.c";;
        suites_red)   echo "test_pe_block";;
        isolation)    echo "isolated";;
        why)          echo "every block frame leaves with the message opcode 0x02 the sequenced stamp writes, so a real VMS port reads a REQUEST DATA or SEND DATA as an SCS message with a garbage envelope -- a frame class no real node ever sent (1,217,539 of 1,217,539 opcode-0x02 frames carry the SCS format word).";;
        require_fail) cat <<'EOF'
*** a REQUEST DATA carries opcode 0x08 (2,759/2,759) ***
opcode 0x08 on the first send
*** every earlier one is 0x0c (39 + 2,758 real) ***
*** the last answer frame is 0x0d ***
  and it is 0x0d
*** with opcode 0x05 (257/257 real SEND DATA) ***
another SEND DATA went out
*** the port answers with a 0x0f ***
stream frames carry opcode 0x14 (108/108 real READ frames)
*** every stream frame is 0x14 (108/108 real) ***
*** the END + final chunk frame is 0x15 (23/23 real) ***
EOF
                      ;;
        esac;;

    blk-send-data-not-confirmed)
        case "$_f" in
        facility)     echo "the 8-byte 0x0f acknowledgement of a SEND DATA this port received (vms_pe_fsm.c blk_rx_by_op, rd vms-1f64): 257 of 257 real SEND DATA frames drew one";;
        targets)      echo "kernel-core/vms_pe_fsm.c";;
        suites_red)   echo "test_pe_block";;
        isolation)    echo "isolated";;
        why)          echo "the bytes of an inbound SEND DATA land but the port never acknowledges them, so the sending VMS node waits on a transfer that never completes.";;
        require_fail) cat <<'EOF'
*** the port answers with a 0x0f ***
  the acknowledgement is counted (blk_cnf_tx)
EOF
                      ;;
        esac;;

    rdev-dismount-absent-status-wrong)
        case "$_f" in
        facility)     echo "the status a member WITHOUT the device writes into a DISMOUNT/CLUSTER request record (vms_cluster_codec_cm.c vms_cm_rdev_status_absent, rd vms-1f64): SS\$_NOSUCHDEV, as real VAX3 wrote 2/2";;
        targets)      echo "kernel-core/vms_cluster_codec_cm.c";;
        suites_red)   echo "test_codec_cm";;
        isolation)    echo "isolated";;
        why)          echo "a device-less member writes 0x7c instead of SS\$_NOSUCHDEV: DISMOUNT/CLUSTER on the real VAX prints a secondary no real member without the device ever produced.";;
        require_fail) cat <<'EOF'
  a member without it answers SS$_NOSUCHDEV (VAX3, 2/2)
EOF
                      ;;
        esac;;

    rdev-answer-before-write-back)
        case "$_f" in
        facility)     echo "the ORDER of a kind-6 close (vms_cnxman_join_fsm.c join_h_close, rd vms-1f64): pull the record, write the answer back, THEN send the cat-0x86 -- a cat-0x86 first leaves the requester reading its own uninitialised buffer (runs ci6-evac-15/16: DEVOFFLINE/GPTFULL/ACCVIO)";;
        targets)      echo "kernel-core/vms_cnxman_join_fsm.c";;
        suites_red)   echo "test_cnxman_join";;
        isolation)    echo "isolated";;
        why)          echo "the kind-6 close is answered at once, before the write-back -- the pre-vms-1f64 order that made a real VAX's DISMOUNT/CLUSTER print garbage secondaries for the OVMX member.";;
        require_fail) cat <<'EOF'
*** NO cat-0x86 yet: the answer waits for the write-back ***
  still no cat-0x86
*** the peer's 0x0f releases the cat-0x86 answer ***
a stray second 0x0f answers nothing
  and answered the pre-vms-1f64 way
then the cat-0x86 goes
*** it is NOT withheld (the startup hang) ***
*** a kind-5 close is NOT withheld ***
EOF
                      ;;
        esac;;

    cm-close-state-volume-wrong)
        case "$_f" in
        facility)     echo "the cat-0x86 close answer to a MOUNT/DISMOUNT/CLUSTER close (vms_cluster_codec_cm vms_cm_close_state_for, rd vms-2ef): body[24] = 5, grounded 35/35 on real VAX V7.3 pairs";;
        targets)      echo "kernel-core/vms_cluster_codec_cm.c";;
        suites_red)   echo "test_codec_cm";;
        isolation)    echo "isolated";;
        why)          echo "the volume close is answered 4, the routine close's common value: a value no real member ever gave this close (35/35 answered 5). A wrong close state bugchecked a coordinator before (E85).";;
        require_fail) hd_lines <<'EOF'
*** a MOUNT/DISMOUNT/CLUSTER close (request kind 6) is answered with the state the real VAX answered: 5 ***
  with body[24] = 5
EOF
                      ;;
        esac;;

    dlm-unroutable-refuses-the-caller)
        case "$_f" in
        facility)     echo "the ENGINE's HONEST FALLBACK for a resource it cannot route (vms_lock.c dlm_resolve_master, rd vms-b5b0): it is mastered LOCALLY -- counted and announced -- and never refused to the caller, because the caller is the file system";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_lock_dir";;
        isolation)    echo "isolated";;
        why)          echo "the DLM_DIR_UNROUTABLE arm of dlm_resolve_master() is turned back into a refusal (SS\$_UNSUPPORTED to the caller) -- which is EXACTLY the measured PR #1578 lab regression: a booted node with a cluster stack bound failed 74 ACP/RMS file operations with 3658 and STARTUP.COM died on '%RMS-E-FNF, error opening SYS\$STARTUP:VMS\$VMS.DAT', looping until DCL was OOM-killed. Baron's ruling on rd vms-dc2 had already judged this answer -- option (B), refusing, is 'NEVER' -- and the resource is mastered locally instead. CI never boots a clustered node, which is why only the lab caught it; this defect is what makes the host bed catch it.";;
        require_fail) hd_lines <<'EOF'
*** all 124 (length, access mode) combinations LOCK -- a clustered node can still open its own files ***
*** the $ENQ is GRANTED -- a caller that cannot be refused (the ACP) keeps working ***
...and says plainly that THIS node masters it
*** and the local-only mastery is COUNTED, not silent ***
a UIC group with bit 14 set also LOCKS
and it LOCKS anyway
*** counted as an uncovered-identity local mastery ***
a resource touched with no committed vector LOCKS
*** counted as a no-vector local mastery ***
an unusable vector does not refuse the caller
  and this node masters it, honestly
  the no-vector local mastery is counted
EOF
                      ;;
        esac;;

    codec-mscp-gus-tail2-invented)
        case "$_f" in
        facility)     echo "vms_mscp_gus_end_build()'s INV-6 honesty rule for the undecoded GUS END tail (body[50:52] must stay the zero the initial put_zero left it, never an invented value)";;
        targets)      echo "kernel-core/vms_cluster_codec_mscp.c";;
        suites_red)   echo "test_codec_mscp";;
        isolation)    echo "isolated";;
        why)          echo "an extra vms_wire_put_le16() is inserted right after the OBSERVED body[48:50] tail write, stamping a fabricated 0xBEEF into body[50:52] -- the second half of the tail the header doc comment says must stay zero because it is undecoded, never invented.";;
        require_fail) hd_lines <<'EOF'
body[50:52] is left zero, never invented
EOF
                      ;;
        esac;;

    mscp-cl-glue-device-name-leaked)
        case "$_f" in
        facility)     echo "the FC-P7.1 class-driver glue's own negative-half discipline (test_mscp_cl.c's test_glue_source(): the glue must derive NO device name of its own -- the pure driver spells it, not vms_mscp_cl.c)";;
        targets)      echo "kernel-core/vms_mscp_cl.c";;
        suites_red)   echo "test_mscp_cl";;
        isolation)    echo "isolated";;
        why)          echo "vms_mscp_cl.c is not host-linkable (it names exec_kbackend.h), so its properties are proved by a source-scan of the SHIPPING file; a '$DUA' literal is inserted into the file, which is exactly the property test_glue_source()'s negative half exists to catch -- the glue spelling a device name instead of reading one the pure driver already derived.";;
        require_fail) hd_lines <<'EOF'
and it spells NO device name -- the pure driver derives it from values this file read out of the executive
EOF
                      ;;
        esac;;

    mscp-cl-conn-refusal-uncounted)
        case "$_f" in
        facility)     echo "the E64 connect-admission FSM's refusal accounting (h_present_sweep(): a connect the port declined must be COUNTED, and the leg backed off, not silently retried)";;
        targets)      echo "kernel-core/vms_mscp_cl_conn_fsm.c";;
        suites_red)   echo "test_mscp_cl_conn";;
        isolation)    echo "isolated";;
        why)          echo "h_present_sweep()'s 'c->connect_refusals++;' in the ops->connect()-returned-failure branch is dropped -- range-anchored to that SECOND site only, leaving the first (ops/ops->connect == NULL) untouched. The refusal itself (the leg goes back to IDLE, no conid is kept) still fires -- only the count an operator or a later retry-backoff check reads goes silent.";;
        require_fail) hd_lines <<'EOF'
the refusal is counted
the next beat does NOT retry a second later
EOF
                      ;;
        esac;;

    mscp-cl-fsm-unit-uncounted)
        case "$_f" in
        facility)     echo "the FC-P3.4 discovery FSM's unit-enumeration accounting (vms_mscp_cl_fsm_on_gus_end(): each GUS END walked must be COUNTED, matching src/vmsscs/scs_mscp.c's own observed enumeration)";;
        targets)      echo "kernel-core/vms_mscp_cl_fsm.c";;
        suites_red)   echo "test_mscp_cl_fsm";;
        isolation)    echo "isolated";;
        why)          echo "vms_mscp_cl_fsm_on_gus_end()'s 'f->units_found++;' is dropped. The walk cursor (f->next_unit, read from the peer's own answer) still advances correctly and the caller's unit struct is still filled in -- only the running count of units discovered goes silent, in EVERY test that walks more than one unit -- MEASURED: the suite's own multi-unit walk asserts the final tally by name, not merely the single-unit case the docstring first names.";;
        require_fail) hd_lines <<'EOF'
one unit counted
exactly the two AVAILABLE units were counted, not the OFFLINE terminator
EOF
                      ;;
        esac;;

    mscp-cl-io-empty-cell-uncounted)
        case "$_f" in
        facility)     echo "the class driver's dispatch-table empty-cell accounting (cl_dispatch(): an event a state has no edge for must be COUNTED, never silently dropped)";;
        targets)      echo "kernel-core/vms_mscp_cl_io_fsm.c";;
        suites_red)   echo "test_mscp_cl";;
        isolation)    echo "isolated";;
        why)          echo "cl_dispatch()'s 'f->ignored_events++;' in the empty-table-cell branch (a valid state/event pair with no handler) is dropped -- range-anchored to that site only, leaving the out-of-range guard's own copy above it untouched. The event is still discarded (no handler is invoked) -- only the count goes silent.";;
        require_fail) hd_lines <<'EOF'
and the empty cell was COUNTED
EOF
                      ;;
        esac;;

    mscp-srv-glue-end-message-leaked)
        case "$_f" in
        facility)     echo "the FC-P6.3 server glue's own negative-half discipline (test_mscp_srv.c's test_glue_source(): the glue must build NO end message of its own -- the pure server composes it, not vms_mscp_srv.c)";;
        targets)      echo "kernel-core/vms_mscp_srv.c";;
        suites_red)   echo "test_mscp_srv";;
        isolation)    echo "isolated";;
        why)          echo "vms_mscp_srv.c is not host-linkable (it names exec_kbackend.h), so its properties are proved by a source-scan of the SHIPPING file; an '_end_build' literal is inserted into the file, which is exactly the property test_glue_source()'s negative half exists to catch -- the glue composing an end message instead of handing the transfer to the pure server that does.";;
        require_fail) hd_lines <<'EOF'
and it builds NO end message
EOF
                      ;;
        esac;;

    mscp-srv-fsm-writeprotect-uncounted)
        case "$_f" in
        facility)     echo "the server's Table B-2 write-protect refusal accounting (srv_write_protect_status()'s caller: a WRITE refused for hardware or software protection must be COUNTED)";;
        targets)      echo "kernel-core/vms_mscp_srv_fsm.c";;
        suites_red)   echo "test_mscp_srv";;
        isolation)    echo "isolated";;
        why)          echo "the WRITE-opcode branch's 'f->write_protect_refusals++;' is dropped. The refusal itself (status 0x2006/WRITE_PROT, zero bytes claimed, no buffer named, nothing written) still fires exactly as Table B-2 requires -- only the count an operator reads back goes silent.";;
        require_fail) hd_lines <<'EOF'
the refusal is counted
EOF
                      ;;
        esac;;

    mscp-srv-io-worker-registers-handler)
        case "$_f" in
        facility)     echo "FC-P6.6's own negative-half discipline (test_mscp_srv.c's test_glue_source(): the WORKER TU must register NO fork-context handler, or it could become fork-context code and stall the HELLO cadence design SS3.2.6 forbids)";;
        targets)      echo "kernel-core/vms_mscp_srv_io.c";;
        suites_red)   echo "test_mscp_srv";;
        isolation)    echo "isolated";;
        why)          echo "vms_mscp_srv_io.c is not host-linkable (it names exec_kbackend.h), so its properties are proved by a source-scan of the SHIPPING file; a 'cf_set_work_handler' literal is inserted into the file, which is exactly the property test_glue_source()'s negative half exists to catch -- the worker TU registering a fork-context handler, which design SS3.2.6 forbids for anything that calls the blocking block seam.";;
        require_fail) hd_lines <<'EOF'
and the worker TU registers NO fork-context handler, so it cannot become fork-context code
EOF
                      ;;
        esac;;

    join-own-connect-not-suppressed)
        case "$_f" in
        facility)     echo "the sec 4(O.11) REJOIN topology in join_open_cm() (the drive must ride the VMS$VAXcluster connection the EXECUTIVE already holds for the pair -- book p. 7-23 -- instead of opening a redundant second one and moving its own op-0x02 onto it)";;
        targets)      echo "kernel-core/vms_cnxman_join_fsm.c";;
        suites_red)   echo "test_cnxman_join";;
        isolation)    echo "isolated";;
        why)          echo "join_open_cm()'s 'if (join_cm_take_held(j)) return;' -- the read of the target CSB's own cdt_conid before step 4 dials -- is disarmed, so this node opens its OWN VMS\$VAXcluster connect even when the executive already holds the pair's one. The glue binds cdt_conid the instant SCS mints an outbound Con.ID, so that second connect also re-binds the executive's record away from the live member-initiated CDT and the op-0x02 that starts admission never reaches it: exactly the sec 4(O.11) rejoin failure. The first-join arm is untouched (nothing is dialling an unknown system, so cdt_conid is 0 and both behaviours are identical).";;
        require_fail) hd_lines <<'EOF'
this node opens NO VMS$VAXcluster connect of its own when the executive already holds the pair's one
... its whole outbound census is the MSCP$DISK disk-client leg
... and the suppression is COUNTED, once
... and said on the console
the drive runs on the MEMBER-INITIATED Con.ID
... and the executive's own record was never re-bound away from it
admission started
three cat-0x01 originations on the member's connection
MODEL first (sec 4(o) row 1)
... then PARAMS (row 2)
... then op-0x02, the request that starts admission, on the MEMBER-INITIATED connection and not on one of this node's own
and nothing at all was put on a connection of ours: there is not one
EOF
                      ;;
        esac;;

    join-relay-unanswered)
        case "$_f" in
        facility)     echo "the sitting member's answer to the coordinator's cat-0x01 op-0x12 RELAY (the Rule of Total Connectivity, VAXcluster Principles p. 7-39; spec 4(O.31) -- the relay sits between op 0x02 and op 0x03 and is the commit gate for admitting a THIRD node)";;
        targets)      echo "kernel-core/vms_cnxman_join_fsm.c";;
        suites_red)   echo "test_cnxman_join";;
        isolation)    echo "isolated";;
        why)          echo "join_h_relay() still SEES the coordinator's relay and still counts it, but returns before building the answer, so the member emits nothing. That is the pre-vms-4f0 behaviour in one property: measured against a real OpenVMS VAX V7.3 an unanswered relay made the VAX log a third node's membership request ~30 times without ever proposing it, and then stop transmitting altogether. The response recipe, the allowlist row and the table cells are untouched -- only the answer.";;
        require_fail) hd_lines <<'EOF'
EXACTLY ONE frame went back -- the answer the coordinator's whole admission gates on
every body byte from [4] up is what the REAL OpenVMS VAX member put on the wire
  body[9]: the opcode, echoed
  body[20:24]: the epoch, LE u32
body[20:24] is OUR epoch, not the coordinator's
the relay is answered, on the member's new connection
*** the relay is answered, so the admission can go on ***
body[17] is the class this node drove, as a real VAX coordinator's answer carries
*** the founder answers the relay from [ADVERTISE] ***
EOF
                      ;;
        esac;;

    engine-dir-remove-never-posted)
        case "$_f" in
        facility)     echo "a master that frees a resource removes its entry at the remote directory node (rd vms-e09)";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_lock_proxy";;
        isolation)    echo "isolated";;
        why)          echo "dlm_dir_remove_fill() never fills a removal, so a freed mastered resource leaves its directory entry behind. That is lab DC1b: VAX1 kept naming OVMXA as master of F11B\$sOVMXSYS, sent OVMXB there with an 0xf8, and OVMXA had nothing to serve.";;
        require_fail) hd_lines <<'EOF'
*** freeing the mastered resource posts something ***
*** and tells the directory to drop B's entry ***
*** an entry told AFTER the transition is removed ***
EOF
                      ;;
        esac;;
    codec-dir-remove-no-hash)
        case "$_f" in
        facility)     echo "the directory-entry removal carries the directory hash the lookup carried (rd vms-e09, R1)";;
        targets)      echo "kernel-core/vms_cluster_codec_dlm.c";;
        suites_red)   echo "test_codec_dlm";;
        isolation)    echo "isolated";;
        why)          echo "vms_dlm_dir_remove_build() leaves body[128:132] zero, so the directory node is sent a removal for an entry it cannot find, and the real entry stays.";;
        require_fail) hd_lines <<'EOF'
*** every R1 byte equals the real removal's, every other byte is a zero OVMX wrote ***
EOF
                      ;;
        esac;;
    cnxman-db-pull-ignores-ready)
        case "$_f" in
        facility)     echo "the startup database pull waits for a member ready to serve (rd vms-f4e)";;
        targets)      echo "kernel-core/vms_cnxman.c";;
        suites_red)   echo "test_cnxman_glue";;
        isolation)    echo "isolated";;
        why)          echo "cnxman_lnm_db_maybe_pull() sends the 0b/05 to a member that said 0x2a. A real V7.3 sent one while still starting up took a fatal INVEXCEPTN (lab f4e2, the V0.7-9 demo gate).";;
        require_fail) hd_lines <<'EOF'
*** rd vms-f4e: no 0b/05 to a member not yet ready ***
... and the gate stands before the request
EOF
                      ;;
        esac;;
    join-db-ready-unlearned)
        case "$_f" in
        facility)     echo "a member's readiness to serve its database is learned from its PARAMS (rd vms-f4e)";;
        targets)      echo "kernel-core/vms_cnxman_join_fsm.c";;
        suites_red)   echo "test_cnxman_join";;
        isolation)    echo "isolated";;
        why)          echo "The join never records a member's PARAMS readiness, so a ready VAX is never pulled from until it sends a 0b/01, and a VAX that came up long before this node never will.";;
        require_fail) hd_lines <<'EOF'
*** a member saying 0x2b is ready ***
  and a later 0x2a does not take it back
EOF
                      ;;
        esac;;
    codec-params-ready-ignores-flag)
        case "$_f" in
        facility)     echo "PARAMS body[82] bit 0 decides readiness (rd vms-f4e)";;
        targets)      echo "kernel-core/vms_cluster_codec_cm.c";;
        suites_red)   echo "test_codec_cm";;
        isolation)    echo "isolated";;
        why)          echo "vms_cm_params_db_ready() ignores the flag bit, so a member saying 0x2a reads as ready: the INVEXCEPTN case.";;
        require_fail) hd_lines <<'EOF'
*** ...and saying 0x2a, it is NOT ready (the INVEXCEPTN case) ***
EOF
                      ;;
        esac;;

    dlm-request-not-held-in-transition)
        case "$_f" in
        facility)     echo "a cross-node lock request raised while a cluster state transition is running is HELD until it completes (rd vms-c55)";;
        targets)      echo "kernel-core/vms_dlm_scs_fsm.c";;
        suites_red)   echo "test_dlm_requester";;
        isolation)    echo "isolated";;
        why)          echo "dq_may_transmit() stops holding, so OVMX puts lock traffic into a peer's rebuild again -- the one thing that separates the three captures in which a real OpenVMS VAX V7.3 bugchecked LOCKMGRERR (a cat-0x02 request at barrier step 1, 3 of 3) from the eleven clean case-runs (0 of 11, 26 requests, all outside a transition). Real nodes put nothing but the op-0x0d rebuild record inside a transition.";;
        require_fail) hd_lines <<'EOF'
*** nothing went on the wire during the transition ***
the hold was counted where it was decided
still nothing on the wire
*** and the $ENQW was NOT failed: a transition makes lock activity wait, it does not fail it ***
  the request is still outstanding after 15 beats
*** the hold named itself on the console exactly ONCE, across sixteen held transmissions ***
*** the end of the transition releases the held request ***
one frame, now, went out
*** built from a FRESH read: the handle the LKB holds NOW, not the one it held when the post arrived ***
the release was counted
  and the release said so too -- one line each way, so a console shows the whole episode
EOF
                      ;;
        esac;;

    dlm-dir-remove-sent-in-transition)
        case "$_f" in
        facility)     echo "a directory-entry removal raised during a transition is DROPPED, counted, never sent into the rebuild (rd vms-c55)";;
        targets)      echo "kernel-core/vms_dlm_scs_fsm.c";;
        suites_red)   echo "test_dlm_requester";;
        isolation)    echo "isolated";;
        why)          echo "dlm_req_fsm_dir_remove() emits into a running transition again -- the exact frame (cat-0x02 op-0x04 for RMS\$4F.1.0 at barrier step 1) that precedes the op-0x19 and the LOCKMGRERR in every frame-level crash specimen. Phase 1 discards all directory information cluster-wide, so there is no fact left to assert.";;
        require_fail) hd_lines <<'EOF'
the removal is refused by the transition, and says so
*** no cat-0x02 op-0x04 reached the wire during the rebuild ***
and it is counted
none was sent
the wire stayed empty
  one frame
EOF
                      ;;
        esac;;

    dlm-transition-hold-spends-the-ladder)
        case "$_f" in
        facility)     echo "a transition HOLD costs a request no rung of the retransmit ladder: VMS makes lock activity wait, it does not fail it (rd vms-c55)";;
        targets)      echo "kernel-core/vms_dlm_scs_fsm.c";;
        suites_red)   echo "test_dlm_requester";;
        isolation)    echo "isolated";;
        why)          echo "dq_held() advances tries like a failed attempt, so a transition longer than five beats walks a perfectly routable request off the end of the ladder and FAILS a sleeping \$ENQW with a timeout status -- an error where a real VAX would simply have waited.";;
        require_fail) hd_lines <<'EOF'
*** and the $ENQW was NOT failed: a transition makes lock activity wait, it does not fail it ***
  the request is still outstanding after 15 beats
*** the end of the transition releases the held request ***
one frame, now, went out
it parses as a grounded op 0x01
*** built from a FRESH read: the handle the LKB holds NOW, not the one it held when the post arrived ***
the release was counted
  and it still names THIS node's own proxy handle
  at the mode the LKB really asks for
EOF
                      ;;
        esac;;

    dlm-transition-hold-is-silent)
        case "$_f" in
        facility)     echo "a node holding lock requests for a transition SAYS so on its console, once per episode (rd vms-c55)";;
        targets)      echo "kernel-core/vms_dlm_scs_fsm.c";;
        suites_red)   echo "test_dlm_requester";;
        isolation)    echo "isolated";;
        why)          echo "the hold stops naming itself, so a node stalled waiting for a rebuild looks identical to a node that lost the request -- which is exactly the ambiguity that cost a whole demo-gate fire to attribute when the OVMX/VAX node sat between the STARTUP.COM hand-off and the site-startup line.";;
        require_fail) hd_lines <<'EOF'
*** the hold named itself on the console exactly ONCE, across sixteen held transmissions ***
  and the release said so too -- one line each way, so a console shows the whole episode
EOF
                      ;;
        esac;;

    arm-transition-never-releases-the-hold)
        case "$_f" in
        facility)     echo "the end of a transition releases what the hold held, AFTER the new directory vector has been applied (rd vms-c55)";;
        targets)      echo "kernel-core/vms_dlm_scs.c";;
        suites_red)   echo "test_dlm_scs_arm";;
        isolation)    echo "isolated";;
        why)          echo "dlm_arm_transition_end() stops telling the requester FSM the hold has lifted, so every request the transition held waits out a full retry beat instead -- and nothing guarantees it is released under the vector the transition just rebuilt.";;
        require_fail) hd_lines <<'EOF'
*** a held request is released only AFTER the new directory vector has been applied ***
EOF
                      ;;
        esac;;
    dlm-rm-ack-rewrites-the-grant-record)
        case "$_f" in
        facility)     echo "the 82/15 answer to a remaster step is the request with body[8], body[9] and body[34] rewritten and NOTHING else (rd vms-380 rule 1; 246 of 246 real pairs)";;
        targets)      echo "kernel-core/vms_cluster_codec_dlm.c";;
        suites_red)   echo "test_codec_remaster";;
        isolation)    echo "isolated";;
        why)          echo "the answer also writes the 32-bit grant record at body[32:36], as the old op-0x0f-only builder did. On an op-0x0f that is invisible (70/70 real requests carry 01 00 .. 00 there); on an op-0x0e or op-0x10 it overwrites the sender's own body[32], [33] and [35], which take 21, 6 and 10 distinct values across the corpus -- OVMX asserting a value nobody sent, in an answer a real VAX echoes.";;
        require_fail) hd_lines <<'EOF'
*** the answer equals the real VAX's, byte for byte past the envelope ***
  body[32] is the REQUEST'S byte, not the grant's 0x01
  body[35] is the REQUEST'S byte too
EOF
                      ;;
        esac;;

    dlm-rm-lock-answer-echoes-the-handle)
        case "$_f" in
        facility)     echo "the 82/01 answer to an op-0x12 carries at body[20:24] the lock id THIS engine minted, read back off the LKB it created (rd vms-380 rule 2; SDA-matched in RA2, RA5 and RA6)";;
        targets)      echo "kernel-core/vms_cluster_codec_dlm.c";;
        suites_red)   echo "test_codec_remaster";;
        isolation)    echo "isolated";;
        why)          echo "the answer stops writing the handle the adoption minted, so body[20:24] stays the HOLDER's own EPID, echoed. The holder then records a master handle that names nothing on this node, and its next CONVERT or DEQ on that lock arrives for a lock id this master never issued -- the fc8540ae INVLOCKID shape, one step removed.";;
        require_fail) hd_lines <<'EOF'
*** the root grant equals the real VAX's everywhere but the cells rd vms-380 cannot name ***
*** the sub grant equals the real VAX's, byte for byte past the envelope ***
*** HELD OUT: the root grant equals the real VAX's everywhere but the cells rd vms-380 cannot name ***
*** PRE-REGISTERED, THIRD TOPOLOGY: the root grant equals the real VAX's everywhere but the cells rd vms-380 cannot name ***
EOF
                      ;;
        esac;;

    dlm-rm-lock-answer-invents-a-valblk)
        case "$_f" in
        facility)     echo "a value block rides an op-0x12 answer only when the RSB really holds one; sixteen zeros presented as a value block is the placeholder INV-6 forbids (rd vms-380 rule 2)";;
        targets)      echo "kernel-core/vms_cluster_codec_dlm.c";;
        suites_red)   echo "test_codec_remaster";;
        isolation)    echo "isolated";;
        why)          echo "the answer writes the caller's valblk span whatever valblk_present says, so a SUB-resource grant -- 408 of 408 of which carry zeros on the real wire -- hands the holder a value block for a resource that has none.";;
        require_fail) hd_lines <<'EOF'
valblk_present 0 writes NO value block and NO sequence, whatever the struct holds
EOF
                      ;;
        esac;;

    dlm-rm-14-leaks-the-caller-buffer)
        case "$_f" in
        facility)     echo "an op-0x14 asserts six fields and ZEROS every other byte (the rd vms-42de ruling: residue is emitted as zeros, never OVMX kernel memory)";;
        targets)      echo "kernel-core/vms_cluster_codec_dlm.c";;
        suites_red)   echo "test_codec_remaster";;
        isolation)    echo "isolated";;
        why)          echo "the builder stops blanking the body, so every span it does not fill is whatever the caller's frame buffer held -- which on a real executive is its own kernel memory. That is the exact value class that bugchecked two real lab VAXes (vms-239 r17/r19) and the thing the rd vms-42de ruling exists to forbid.";;
        require_fail) hd_lines <<'EOF'
*** every byte outside the six fields is ZERO -- the rd vms-42de ruling, not OVMX kernel memory ***
  body[12:16] is left for the CM's own DLM-sequence stamp
  body[40:44] = 0, the real frame's (68/68)
EOF
                      ;;
        esac;;

    dlm-rm-lock-answer-record-omitted)
        case "$_f" in
        facility)     echo "the 82/01 answer to an op-0x12 carries the GRANT RECORD -- body[28]=0x10, body[29]=0, body[32:36]=01 00 fa 00 (rd vms-380 rule 2; 416 of 416 real answers)";;
        targets)      echo "kernel-core/vms_cluster_codec_dlm.c";;
        suites_red)   echo "test_codec_remaster";;
        isolation)    echo "isolated";;
        why)          echo "the op-0x12 answer stops writing the grant record, so the holder gets an answer with no outcome byte at all -- the ev5 request-storm shape (rd vms-b5b0), here against a holder that is mid-remaster and has nothing else to go on. dlm-grant-record-omitted covers the same record on the ENQ/CONVERT grant path; this is the second consumer of the one writer.";;
        require_fail) hd_lines <<'EOF'
*** the root grant equals the real VAX's everywhere but the cells rd vms-380 cannot name ***
*** the sub grant equals the real VAX's, byte for byte past the envelope ***
*** HELD OUT: the root grant equals the real VAX's everywhere but the cells rd vms-380 cannot name ***
*** PRE-REGISTERED, THIRD TOPOLOGY: the root grant equals the real VAX's everywhere but the cells rd vms-380 cannot name ***
  body[28] = 0x10, the grant flag (420/420 real)
  body[34] = 0xfa, granted
EOF
                      ;;
        esac;;

    dlm-rm-14-pattern-overruns-a-field)
        case "$_f" in
        facility)     echo "RA7's second fixed pattern lands in the op-0x14's residue spans and nowhere else, so the two fires differ in exactly one variable (rd vms-6ad1)";;
        targets)      echo "kernel-core/vms_cluster_codec_dlm.c";;
        suites_red)   echo "test_codec_remaster";;
        isolation)    echo "isolated";;
        why)          echo "the residue span runs four bytes long and covers body[40:44], which 63 of 63 real op-0x14s carry as zero. The RA7 fire would then differ from its control in a NAMED field as well as the residue, and whatever the VAX did could not be attributed to either -- a proof that proves nothing, which is worse than no proof.";;
        require_fail) hd_lines <<'EOF'
*** not one named field moves when the pattern changes ***
  body[40:44] stays 0 under the pattern (68/68 real)
EOF
                      ;;
        esac;;

    cnxman-dir-remove-opens-txn)
        case "$_f" in
        facility)     echo "a directory-entry removal is a notification: its envelope opens no transaction (rd vms-e09, R3)";;
        targets)      echo "kernel-core/vms_cnxman.c";;
        suites_red)   echo "test_dlm_scs_arm";;
        isolation)    echo "isolated";;
        why)          echo "cnxman_dlm_send() originates a removal as a REQUEST, minting a transaction a real directory node never answers -- 8106 real removals carry body[4:8] = 0.";;
        require_fail) hd_lines <<'EOF'
a directory-entry removal opens no transaction
EOF
                      ;;
        esac;;

    guard-ignores-category-0b)
        case "$_f" in
        facility)     echo "the emit guard's view of what the peer has sent includes its category-0x0b messages (rd vms-cd8)";;
        targets)      echo "kernel-core/vms_cluster_emit_guard.c";;
        suites_red)   echo "test_pe_emit_guard";;
        isolation)    echo "isolated";;
        why)          echo "guard_category_is_cm() no longer counts category 0x0b, so after a peer's clusterwide logical-name messages this node's next frame acking them is refused as ack-unbacked. In lab94ag that refusal left a send-msg# hole and VAX1 took a fatal CNXMGRERR.";;
        require_fail) hd_lines <<'EOF'
*** acking the peer's 0x0b/0x06 (its send 4) goes out ***
  nothing refused
EOF
                      ;;
        esac;;

    refused-send-always-keeps-number)
        case "$_f" in
        facility)     echo "a CM send the port did not take hands its send-msg# back; only a frame the port HOLDS keeps it (rd vms-fb0)";;
        targets)      echo "kernel-core/vms_cnxman_csb.c";;
        suites_red)   echo "test_cnxman_csb";;
        isolation)    echo "isolated";;
        why)          echo "cnxman_csb_refused_send_keeps_number() answers the number stands for every SS-dollar-ABORT, so a send the port refused for want of credit keeps its send-msg#. Run 39072069037: three such sends left a 218 to 222 hole and the real VAX took a fatal CNXMGRERR.";;
        require_fail) hd_lines <<'EOF'
port NOCREDIT (window spent): the number is handed back
port RINGFULL: the number is handed back
port UNSAFE (wire-safety guard): the number is handed back
EOF
                      ;;
        esac;;

    dir-remove-unregistered-entry)
        case "$_f" in
        facility)     echo "a master tells a directory node to drop an entry only when that directory node holds one for the resource (rd vms-c55)";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_lock_proxy";;
        isolation)    echo "isolated";;
        why)          echo "dlm_dir_remove_fill() no longer requires that a directory answered the resource's lookup, so a resource mastered before the cluster committed a vector is removed from a directory that never held it. The real V7.3 answers cat-0x02 op-0x19 and bugchecks LOCKMGRERR (4 of 4 captured crashes).";;
        require_fail) hd_lines <<'EOF'
*** a resource mastered before any directory held an entry for it is NOT removed from the directory ***
*** a resource whose directory entry a transition discarded is NOT removed from that directory ***
EOF
                      ;;
        esac;;

    dir-told-survives-transition)
        case "$_f" in
        facility)     echo "a cluster state transition voids every record of which directory node holds this node's entry, because OVMX re-registers nothing in the rebuild (rd vms-8cb5)";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_lock_proxy";;
        isolation)    echo "isolated";;
        why)          echo "vms_lock_dlm_directory_discarded() no longer forgets dir_told_csid, so a resource whose directory entry a transition discarded is still removed from that directory afterwards. The real V7.3 answers cat-0x02 op-0x19 and bugchecks LOCKMGRERR (V0.7-15 visitor gate, c-first-legacy).";;
        require_fail) hd_lines <<'EOF'
the transition forgets the one directory this node told
*** a resource whose directory entry a transition discarded is NOT removed from that directory ***
EOF
                      ;;
        esac;;

    dirreg-not-sent-at-release-4)
        case "$_f" in
        facility)     echo "a master re-registers each root it masters with its directory node (cat-0x02 op-0x0d) after release 4 of every state transition (rd vms-fdeb)";;
        targets)      echo "kernel-core/vms_dlm_rm_fsm.c";;
        suites_red)   echo "test_dlm_dirreg";;
        isolation)    echo "isolated";;
        why)          echo "vms_dlm_rm_dr_barrier_released() treats release 4 like any other release, so OVMX re-registers nothing and after any transition a real directory holds no entry for a resource OVMX masters: the next requester is answered 0xf9 and becomes a second master.";;
        require_fail) hd_lines <<'EOF'
*** the re-registered entry is removed from the directory that answered ***
...and every one is recorded told
...not taken as held, and the window STOPS
MSCP$LOADBAL goes to the directory node the vector names
a refused send stops the window and holds nothing
a transition's start abandons the records in flight
an answer not stamped 0xf9 is ours...
both expire at RECNXINTERVAL
both hold the barrier until answered
each answer sends the next: all ten
one left
release 4: one op-0x0d per root mastered here whose directory is another member
still two out
the REAL 82/0d (frame 121) answers our MSCP$LOADBAL record
the barrier goes on; the window is stopped
the engine records that directory as told
the second record is on the wire
the window's worth go at once
two out
with the doors unbound nothing is sent and nothing held
EOF
                      ;;
        esac;;

    dirreg-answer-not-recorded)
        case "$_f" in
        facility)     echo "the directory's 82/0d answer to a re-registration records that directory as the one holding the entry, so only it is told to remove it (rd vms-fdeb, rd vms-c55)";;
        targets)      echo "kernel-core/vms_dlm_rm_fsm.c";;
        suites_red)   echo "test_dlm_dirreg";;
        isolation)    echo "isolated";;
        why)          echo "vms_dlm_rm_dr_answer() frees the slot without telling the engine, so an entry the directory confirmed is never removed when the resource goes: the directory keeps a stale entry naming OVMX as master.";;
        require_fail) hd_lines <<'EOF'
*** the re-registered entry is removed from the directory that answered ***
...and every one is recorded told
each answer sends the next: all ten
every record answered: the barrier goes on
one left
the engine records that directory as told
the same answer twice is not taken twice
EOF
                      ;;
        esac;;

    pe-blk-frame-unringed)
        case "$_f" in
        facility)     echo "a block-transfer frame that fits a ring slot is held for go-back-N (rd vms-c1d), so a lost REQUEST DATA is sent again instead of leaving a sequence hole";;
        targets)      echo "kernel-core/vms_pe_fsm.c";;
        suites_red)   echo "test_pe_block";;
        isolation)    echo "isolated";;
        why)          echo "blk_stamp_and_send() never takes a ring entry again, so every block frame goes out unringed: a REQUEST DATA lost on the wire (lab52dfb: sent to a VAX's old DECnet station address) leaves a hole the peer never moves past, and the circuit breaks on TIMVCFAIL.";;
        require_fail) hd_lines <<'EOF'
*** and it holds a ring entry ***
counted ringed
not unringed
*** it went out again ***
  marked as a retransmission (0x7b)
EOF
                      ;;
        esac;;

    join-k5-close-withheld)
        case "$_f" in
        facility)     echo "the kind-5 cat-0x06 close (rd vms-db1): its record pulled, nothing written back, answered 4 (3,069 of 3,313 real answers)";;
        targets)      echo "kernel-core/vms_cnxman_join_fsm.c";;
        suites_red)   echo "test_cnxman_join";;
        isolation)    echo "isolated";;
        why)          echo "join_h_close() no longer routes a kind-5 close into the block-transfer pull, so it falls to the immediate path, finds no grounded state and is withheld -- the second close that kept a real VAX's startup waiting on an OVMX member (lab labd52c db1-r1).";;
        require_fail) hd_lines <<'EOF'
*** a kind-5 close is NOT withheld ***
its record is pulled whole (456 bytes, the commonest size)
the cat-0x86 goes once it is read
  with state 4
  counted
  and the buffer name is released
  counted oversize
EOF
                      ;;
        esac;;

    join-k10-close-withheld)
        case "$_f" in
        facility)     echo "the kind-10 cat-0x06 close a booting real VAX sends every member during startup (rd vms-db1): pulled, written back with the measured answer, answered 5";;
        targets)      echo "kernel-core/vms_cnxman_join_fsm.c";;
        suites_red)   echo "test_cnxman_join";;
        isolation)    echo "isolated";;
        why)          echo "join_h_close() no longer routes a kind-10 close into the block-transfer write-back, so it falls to the immediate path, finds no grounded state and is withheld -- exactly the OVMX behaviour that left both real VAXes' STARTUP waiting with no Username: for 20+ minutes in lab labd52c run 3.";;
        require_fail) hd_lines <<'EOF'
*** it is NOT withheld (the startup hang) ***
a REQUEST DATA was issued for 136 bytes
*** written back byte-exact with the real member's answer past rec[0:8] ***
then the cat-0x86 goes
  with state 5, a settled member's answer
  counted
  counted refused
EOF
                      ;;
        esac;;

    join-lnm-db-not-applied)
        case "$_f" in
        facility)     echo "the startup database pull (rd vms-94a): every record a member pushes is applied to this node's executive before the push is answered";;
        targets)      echo "kernel-core/vms_cnxman_join_fsm.c";;
        suites_red)   echo "test_cnxman_join";;
        isolation)    echo "isolated";;
        why)          echo "join_lnm_db_pulled() stops handing the pushed records to the executive, so a late joiner answers the push, reports the database APPLIED and holds none of the cluster's logical names -- with nothing on the console or in the executive to say so.";;
        require_fail) hd_lines <<'EOF'
*** the last chunk applies all 10 records ***
  tables first, parents before children, then the names, in the member's order
EOF
                      ;;
        esac;;

    arm-dirrm-races-the-lookup)
        case "$_f" in
        facility)     echo "a request for a resource drops that resource's staged directory-entry removal, so this node never tells a directory to forget a resource and then asks it who masters that same resource (rd vms-c55)";;
        targets)      echo "kernel-core/vms_dlm_scs.c";;
        suites_red)   echo "test_dlm_scs_arm";;
        isolation)    echo "isolated";;
        why)          echo "dlm_arm_post() stops dropping the staged removal, so the pair that preceded a real OpenVMS VAX's LOCKMGRERR goes back on the wire: a cat-0x02 op-0x04 removal for a resource and, milliseconds later, a lookup for that same name and hash.";;
        require_fail) hd_lines <<'EOF'
*** a request for a resource drops that resource's staged directory removal, before the request is queued ***
EOF
                      ;;
        esac;;

    dlm-request-pid-cell-zeroed)
        case "$_f" in
        facility)     echo "a cross-node lock request carries the REQUESTING PROCESS's id at body[20:24] until a master names a handle, and never a zero (rd vms-c55)";;
        targets)      echo "kernel-core/vms_cluster_codec_dlm.c";;
        suites_red)   echo "test_dlm_requester";;
        isolation)    echo "isolated";;
        why)          echo "vms_dlm_enq_request_build() goes back to writing only the master handle at body[20:24], so a fresh request leaves it zero -- which is what a real OpenVMS VAX V7.3 directory answers body[34] = 0xfe to (12 of 12 zero-cell answers in the corpus, 0 of 19,370 nonzero ones), the last frame it sent before each captured LOCKMGRERR.";;
        require_fail) hd_lines <<'EOF'
body[20:24] == the LKB's master handle, or its requesting PID while there is none
...and body[20:24] is never zero
EOF
                      ;;
        esac;;

    dlm-request-pid-not-read-from-pcb)
        case "$_f" in
        facility)     echo "the requesting process's id on a cross-node request is READ OFF THAT PROCESS'S PCB at post time, not supplied from anywhere else (rd vms-c55, INV-6)";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_dlm_deq_reachable";;
        isolation)    echo "isolated";;
        why)          echo "dlm_proxy_fill_post() stops reading the owning PCB's process id, so the post carries neither a master handle nor a requester and the codec refuses the frame -- the lock request reaches no wire at all. The executive read is what makes the cell real rather than a value the wire arm invented.";;
        require_fail) hd_lines <<'EOF'
the lookup (op 0x01) went to the directory node
two frames total: the ENQ, and now the RELEASE
*** the second frame is a grounded op-0x03 $DEQ ***
  addressed to the MASTER, never a directory node
the frame parses as a grounded op-0x03
the ENQ, then the rundown RELEASE
*** rundown emitted a real op-0x03 $DEQ ***
  the codec REFUSED to build it -- the placeholder that bugchecked a real VAX cannot reach a wire
the lookup went to the directory node
EOF
                      ;;
        esac;;

    join-lnm-db-corrupt-unanswered)
        case "$_f" in
        facility)     echo "a clusterwide logical-name database this node cannot decode STILL closes the member's transaction (rd vms-94a ruling 2026-10-14)";;
        targets)      echo "kernel-core/vms_cnxman_join_fsm.c";;
        suites_red)   echo "test_cnxman_join";;
        isolation)    echo "isolated";;
        why)          echo "join_lnm_db_pulled() returns without answering when a record does not decode, which is what left the demo's real OpenVMS VAX V7.3 waiting on an open transaction: its startup never finished and it never offered Username:.";;
        require_fail) hd_lines <<'EOF'
*** the member's transaction IS closed: the 0x8b/0x04 goes even though the database did not decode ***
  0x8b/0x04, on the member's own connection
EOF
                      ;;
        esac;;

    join-lnm-db-corrupt-not-reported)
        case "$_f" in
        facility)     echo "a database pull this node could not take whole is REPORTED to the executive, which then refuses clusterwide translations (rd vms-94a ruling)";;
        targets)      echo "kernel-core/vms_cnxman_join_fsm.c";;
        suites_red)   echo "test_cnxman_join";;
        isolation)    echo "isolated";;
        why)          echo "join_lnm_db_pulled() answers the member but never tells the executive the pull failed, so this node goes on answering clusterwide translations out of a table that is missing the cluster's names -- the member is happy and every lookup here lies.";;
        require_fail) hd_lines <<'EOF'
the executive is told, exactly once
*** and told WHY: a record it cannot decode ***
EOF
                      ;;
        esac;;

    lnm-unsync-still-serves)
        case "$_f" in
        facility)     echo "an executive whose clusterwide tables are short refuses clusterwide creates and translations SS\$_UNSUPPORTED (rd vms-94a ruling)";;
        targets)      echo "kernel-core/vms_lnm.c";;
        suites_red)   echo "test_lnm_cluster";;
        isolation)    echo "isolated";;
        why)          echo "vms_ioctl_lnm_define() stops consulting vms_lnm_cluster_unsync(), so a node that could not take the cluster's logical-name database serves its own partial copy as if it were whole: a name the cluster has reads as absent here.";;
        require_fail) hd_lines <<'EOF'
*** a clusterwide DEFINE on an unsynchronized node is refused SS$_UNSUPPORTED, with no other member in sight ***
  and nothing was written
  a DEASSIGN on an unsynchronized node likewise
EOF
                      ;;
        esac;;

    join-lnm-answered-unapplied)
        case "$_f" in
        facility)     echo "the 0x8b/0x04 answer to a member's clusterwide logical-name operation (rd vms-94a): sent only after this node's executive applied it";;
        targets)      echo "kernel-core/vms_cnxman_join_fsm.c";;
        suites_red)   echo "test_cnxman_join";;
        isolation)    echo "isolated";;
        why)          echo "join_lnm_pulled() no longer checks the status the executive returned, so an operation the executive refused (no such table, arena full) is acknowledged anyway: the member is told this node holds a logical name it does not.";;
        require_fail) hd_lines <<'EOF'
*** an operation the executive refused is NOT answered ***
  counted refused
EOF
                      ;;
        esac;;

    coord-merge-waits-for-steps)
        case "$_f" in
        facility)     echo "a coordinator completes a MERGE-rebuild ADD at the GO and waits for no barrier step (rd vms-6e3)";;
        targets)      echo "kernel-core/vms_cnxman_coord_fsm.c";;
        suites_red)   echo "test_cnxman_coord";;
        isolation)    echo "isolated";;
        why)          echo "coord_try_go() loses its merge branch, so an OVMX coordinator of a zero-LOCKDIRWT joiner waits in BARRIER for a step 1 no real participant sends, holding the transition and the coordinator lock for good.";;
        require_fail) hd_lines <<'EOF2'
*** a merge is complete at the GO ***
  the coordinator lock is released
  counted as a merge
EOF2
                      ;;
        esac;;

    barrier-merge-runs-steps)
        case "$_f" in
        facility)     echo "a participant completes a MERGE-rebuild ADD (open body[24] = 1) at the GO and runs no barrier (rd vms-6e3)";;
        targets)      echo "kernel-core/vms_cnxman_barrier_fsm.c";;
        suites_red)   echo "test_cnxman_barrier";;
        isolation)    echo "isolated";;
        why)          echo "barrier_h_go() loses its merge branch, so a participant of a merge sends step 1 and waits for a release no real coordinator sends, with the transition still active. Lab e09a: OVMXE stayed in that transition and backed off every later membership request, and OVMXB was never admitted.";;
        require_fail) hd_lines <<'EOF2'
no op-0x0b is sent
nothing goes out at the GO
the transition is complete at the GO
*** and the transition is no longer active: the coordinator lock is free for the next joiner ***
counted as a merge
EOF2
                      ;;
        esac;;

    coord-0b05-read-as-record-ack)
        case "$_f" in
        facility)     echo "the coordinator takes only CONFIG (0x81) answers as transition acknowledgements (rd vms-6e3 residual)";;
        targets)      echo "kernel-core/vms_cnxman_coord_fsm.c";;
        suites_red)   echo "test_cnxman_coord";;
        isolation)    echo "isolated";;
        why)          echo "coord_event_of_response() stops checking the category, so a member's 0x8b/0x05 logical-name database answer reads as an 0x81/0x05 membership-record ack: logged 'no edge' when idle (lab r6e3a, 0.9 s after each OVMX admission) and counted as a record answer while the coordinator waits in RECORDS.";;
        require_fail) hd_lines <<'EOF2'
*** idle: handed on, not consumed ***
  and no 'no edge' event is counted
*** RECORDS: a 0x8b/0x05 is not counted as a record answer ***
EOF2
                      ;;
        esac;;

    advertise-relay-empty-cell)
        case "$_f" in
        facility)     echo "a founder whose join sits in ADVERTISE answers a coordinator's op-0x12 relay as a member (rd vms-6ec)";;
        targets)      echo "kernel-core/vms_cnxman_join_fsm.c";;
        suites_red)   echo "test_cnxman_join";;
        isolation)    echo "isolated";;
        why)          echo "The ADVERTISE row loses its RX_TR_RELAY cell, so the relay lands in an empty cell. That is the lab DC2 stall: real VAX2 asked OVMXB, OVMXB relayed it to the founder OVMXA, OVMXA answered nothing, and VAX2 was never admitted.";;
        require_fail) hd_lines <<'EOF'
*** the founder answers the relay from [ADVERTISE] ***
EOF
                      ;;
        esac;;

    coord-own-class-unrecorded)
        case "$_f" in
        facility)     echo "a coordinator records the class it drives as this node's own transition class, which its answer to another coordinator's op-0x12 relay reports (rd vms-6ec)";;
        targets)      echo "kernel-core/vms_cnxman_coord_fsm.c";;
        suites_red)   echo "test_cnxman_coord";;
        isolation)    echo "isolated";;
        why)          echo "coord_open_transition() no longer writes club.own_tr_class, so a founder that only ever coordinated holds no class and answers no relay: in lab DC2 real VAX2 asked OVMXB, OVMXB relayed it to the founder OVMXA, OVMXA answered nothing, and VAX2 was never admitted.";;
        require_fail) hd_lines <<'EOF'
*** driving an addition makes 0x02 this node's class ***
EOF
                      ;;
        esac;;

    csb-0b01-answer-ignores-join-order)
        case "$_f" in
        facility)     echo "the value of the 0x8b/0x01 answer to a booting member's cat-0x0b op-0x01 startup request (rd vms-52d): 1 only when the requester was admitted after this node";;
        targets)      echo "kernel-core/vms_cnxman_csb.c";;
        suites_red)   echo "test_cnxman_coord";;
        isolation)    echo "isolated";;
        why)          echo "cnxman_csb_0b01_answer() answers 1 to every member instead of reading the requester's admitted_after_local, so a member that was already a member when this node joined is told this node is the older one. 7 of 31 real answers carry 0, all from the newer member of the pair (tests/lab/captures/vms-52d-0b01-oracle-20261013).";;
        require_fail) hd_lines <<'EOF'
  with 0 at body[28]
  and 0 at body[36]
EOF
                      ;;
        esac;;

    join-reply-to-the-join-target)
        case "$_f" in
        facility)     echo "WHERE a VMS\$VAXcluster 0x81 response goes (spec 4(p): \"the dialogue rides ONE VC per peer -- answer on whichever the request arrived on\"; rd vms-e8b)";;
        targets)      echo "kernel-core/vms_cnxman_join_fsm.c";;
        suites_red)   echo "test_cnxman_join";;
        isolation)    echo "isolated";;
        why)          echo "join_emit_reply() transmits through the join's own jops->send_msg on j->cm_conid instead of ops->respond -- i.e. every answer leaves on the connection to the member THIS JOIN DRIVES THROUGH, whoever asked. That is the shipped behaviour before rd vms-e8b, and it is exactly what put a real VAX1's class-0x04 departure-commit response onto the OVMX<->VAX2 connection: VAX2 took a fatal CNXMGRERR 193 us later, twice out of two attempts (tests/lab/captures/vms-e8b-cnxmgrerr-removenode-20261008/). The envelope is still stamped from the arrival CSB, so this is a single-factor mutation of the DESTINATION alone. The same mutation reopens stall-rig arm DX-1 (rd vms-f297): a member whose connection closed during its admission and came back as a NEW Con.ID answers on the dead handle the join is still holding, is refused (no-open-vc), and the real VAX coordinator never proposes the next joiner.";;
        require_fail) hd_lines <<'EOF'
nothing goes out on the connection this join still holds ...
... the answer rides the connection it ARRIVED on (rd vms-e8b)
... stamped out of THAT connection's dialogue, at 1
... and the first message on it carries send-msg# 1
the answer goes to the member that ASKED
and NOT to the member this join drives through -- the frame that bugchecked VAX2 CNXMGRERR
... one 132-byte body, on that connection
... stamped out of THAT connection's dialogue
... acking what that peer really sent on it
the relay is answered, on the member's new connection
EOF
                      ;;
        esac;;

    coord-relay-epoch-advanced-early)
        case "$_f" in
        facility)     echo "WHEN the cluster epoch advances during an admission this node coordinates (spec 4(r) + rd vms-1ac: the op-0x12 RELAY carries the epoch the cluster IS at, the op-0x03 COMMIT one past it -- 133/133 real relay/commit pairs)";;
        targets)      echo "kernel-core/vms_cnxman_coord_fsm.c";;
        suites_red)   echo "test_cnxman_coord";;
        isolation)    echo "isolated";;
        why)          echo "coord_claim_club() advances the epoch again, as it did before rd vms-1ac, so the op-0x12 RELAY goes out at N+1 instead of N. Everything downstream still reads N+1 and still agrees with itself -- which is exactly why this went unnoticed against OVMX peers and only showed up when a real OpenVMS VAX answered the relay with ITS OWN epoch N and every answer was counted as an epoch_mismatch.";;
        require_fail) hd_lines <<'EOF'
op-0x12 RELAY carries the epoch the cluster is at
...and the CLUB has not moved yet either
EOF
                      ;;
        esac;;

    coord-membrec-epoch-zero)
        case "$_f" in
        facility)     echo "the epoch field of every op-0x05 MEMBERSHIP RECORD this node originates (rd vms-1ac; 791/791 real records carry their transition's epoch, and cm-membrec-oracle.spec is one of them)";;
        targets)      echo "kernel-core/vms_cnxman_coord_fsm.c";;
        suites_red)   echo "test_cnxman_coord";;
        isolation)    echo "isolated";;
        why)          echo "coord_send_membrec() stops filling rec.epoch, so every membership record goes out with body[12:16] zero -- the shipped behaviour before rd vms-1ac. The records are otherwise complete and correct, which is the point: a receiver cannot place them in any transition, and a real OpenVMS VAX V7.3 handed them took a fatal CNXMGRERR.";;
        require_fail) hd_lines <<'EOF'
EVERY op-0x05 record carries the transition's epoch -- the field OVMX used to leave at zero
EOF
                      ;;
        esac;;

    coord-admission-not-selected-disarmed)
        case "$_f" in
        facility)     echo "the receiver half of coordinator selection (spec 4(p): 'a NON-COORDINATOR peer SILENTLY DISCARDS op 0x02'), implemented as cnxman_coord_select()'s outranked-by-a-member gate";;
        targets)      echo "kernel-core/vms_cnxman_coord_fsm.c";;
        suites_red)   echo "test_cnxman_coord";;
        isolation)    echo "isolated";;
        why)          echo "cnxman_coord_select()'s coord_outranked_for_admission() call is disarmed with '0 &&', so this node takes EVERY op-0x02 it is handed and appoints itself transition coordinator even when another member outranks it. That is the shipped behaviour before rd vms-1ac, and on the lab rig it is how a sitting OVMX member came to drive a transition at a real OpenVMS VAX V7.3 that the VAX bugchecked on.";;
        require_fail) hd_lines <<'EOF'
NOT the selected coordinator: no relay
...and not one frame of any kind: the op-0x02 is DISCARDED, which is what a real non-coordinator does
the discard is COUNTED
...and named
SILENTLY: not one console line, because a joiner that retries would otherwise print one per retry
and no transition was opened
EOF
                      ;;
        esac;;

    pe-receive-hold-disarmed)
        case "$_f" in
        facility)     echo "the VC receive hold (rd vms-ec2): a sequenced frame that arrives ahead of the hole, inside the receive credit this circuit granted, is kept and delivered in order once the hole fills -- as a real V7.3 port does";;
        targets)      echo "kernel-core/vms_pe_fsm.c";;
        suites_red)   echo "test_pe_vc";;
        isolation)    echo "isolated";;
        why)          echo "vc_hold() refuses every frame, so OVMX is back to the window-1 receiver that discards a reordered frame and makes a real VAX wait ~3 s to re-send it -- 44 of 94 back-to-back pairs on the stall rig's jittered tap (tests/lab/captures/vms-ec2-vc-reorder-20261005).";;
        require_fail) hd_lines <<'EOF'
...and KEPT, inside the window it granted
6 filled the hole: OPEN circuit acknowledges 7 (highest contiguous)
6 filled the hole: and the WIRE carries 7
6 and the held 7 were both delivered
the held one through the hold
4 and 3 are KEPT
2 fills it: the frontier is 4
*** one cumulative ack of the highest -- 4, like the real VAX3's 17 ***
2, 3, 4 delivered, each exactly once
two of them from the hold
a frame beyond the receive credit this circuit granted is not held
and moves nothing
EOF
                      ;;
        esac;;

    csb-abandoned-connect-keeps-conid)
        case "$_f" in
        facility)     echo "h_connect_abandoned() (rd vms-04b): an initial connect that dies returns the block to NEW holding no Con.ID, so the joiner dials it again";;
        targets)      echo "kernel-core/vms_cnxman_csb.c";;
        suites_red)   echo "test_cnxman_csb";;
        isolation)    echo "isolated";;
        why)          echo "the block keeps the dead Con.ID at NEW, join_reach_ours() never dials it again, and a joiner stalled mid-connect waits forever for connectivity to a member -- stall-rig arms K-5/K-11.";;
        require_fail) hd_lines <<'EOF'
*** and it claims NO connection, so it is dialled again ***
EOF
                      ;;
        esac;;

    pe-reformation-stacks-before-it-starts)
        case "$_f" in
        facility)     echo "the ORDER of a re-formation's two 0x41 frames (rd vms-18a: the oracle's four frames are VAX1 START, VAX2 START, VAX1 STACK, VAX2 STACK, and a START sent AFTER the STACK is discarded)";;
        targets)      echo "kernel-core/vms_pe_fsm.c";;
        suites_red)   echo "test_pe_vc";;
        isolation)    echo "isolated";;
        why)          echo "h_vc_rx_start()'s own-START is disarmed, so a re-forming circuit whose channel was ALREADY back answers the peer's START with a STACK and nothing else -- h_vc_own_start() cannot help, because the CHANNEL_UP it needs was spent before the START arrived. MEASURED consequence, rig arm D-5: the real OpenVMS VAX V7.3 discarded the late START, re-STARTed every 5 s for the rest of the run, and 20 s later each side removed the other. The FIRST-formation case is untouched (the same verifies>1 guard).";;
        require_fail) hd_lines <<'EOF'
...and, because this is a RE-formation, answering it ALSO starts one from this side -- the frame the real VAX waits for and never got
and it answered with TWO 0x41 frames, not one
EOF
        ;;
        esac;;

    pe-peer-start-keeps-dead-echo)
        case "$_f" in
        facility)     echo "the SS4(i).B echo a formation the PEER starts stamps (rd vms-1f40: taken only at CHANNEL_UP, a re-formation whose START beat the b4 stamped the dead generation's number)";;
        targets)      echo "kernel-core/vms_pe_fsm.c";;
        suites_red)   echo "test_pe_vc";;
        isolation)    echo "isolated";;
        why)          echo "h_vc_rx_start() no longer takes the echo from its channel, so a circuit re-formed by the PEER'S START keeps stamping the number the previous generation was formed with. MEASURED consequence, rig arm M2-19: the real OpenVMS VAX V7.3 advertised 2, its START beat its b4 to the circuit, this node answered START+STACK stamped 1, and the VAX discarded both and re-STARTed every 5 s until each side removed the other. CHANNEL_UP's own take is untouched, which is why the b4-first order (arm M2-7) still passes.";;
        require_fail) hd_lines <<'EOF'
every 0x41 in answer carries 2, the number the peer advertises now -- never the dead generation's 1 the real VAX discarded for 20 s
and the circuit keeps stamping 2 on everything after
EOF
        ;;
        esac;;

    recnx-attempt-supersedes-in-flight)
        case "$_f" in
        facility)     echo "one reconnect attempt in flight per CSB (rd vms-1f40: the once-a-second beat superseded an attempt the peer was still answering)";;
        targets)      echo "kernel-core/vms_cnxman_recnx_fsm.c";;
        suites_red)   echo "test_cnxman_recnx";;
        isolation)    echo "isolated";;
        why)          echo "recnx_tick_one()'s in-flight guard is disarmed, so the beat issues a new VMS\$VAXcluster CONNECT_REQ every second whether or not the previous one is still being answered. MEASURED consequence, rig arm P-9: a node woken from a 20 s stall answered ~1 s late, every ACCEPT arrived after the block had been re-bound to a newer attempt, six CONNECT_REQs went out, the peer accepted five, the block owned none, and the window ran out with a member removed. Attempts that ENDED (failed, no path) still re-fire once a second -- only the held beat goes.";;
        require_fail) hd_lines <<'EOF'
t=2000: NO second CONNECT over the one being answered
t=3000: still none
one attempt, not three
and the two held beats are COUNTED, not silent
EOF
        ;;
        esac;;

    join-asks-the-last-discovered)
        case "$_f" in
        facility)     echo "the joiner's rank of whom to ask (rd vms-e88: trios A and A2 -- a real V7.3 joiner asks the highest-SCSSYSTEMID member, not the one it discovered last)";;
        targets)      echo "kernel-core/vms_cnxman_join_fsm.c";;
        suites_red)   echo "test_cnxman_join";;
        isolation)    echo "isolated";;
        why)          echo "join_outranks() answers yes to every later candidate, so the member asked is the last askable block in CLUB (discovery) order -- the p. 7-38 queue-tail rule this code ran before rd vms-e88. MEASURED consequence, rig arm S-1: the joining OVMX node discovered the other OVMX node 2 s before the real VAX, asked it -- an outranked member that discards the request by design -- and was never admitted.";;
        require_fail) hd_lines <<'EOF'
trio A/A2 order: the higher member is asked though the lower was discovered last (nearest the CLUB tail)
nobody has spoken: the drive starts toward the highest
a connected system that has said nothing moves nothing
its PARAMS says it is a member: the drive moves to it
... on that system
EOF
        ;;
        esac;;

    join-connectivity-gate-disarmed)
        case "$_f" in
        facility)     echo "the joiner's p. 7-37 connectivity gate (rd vms-e88: trio C3 -- a real V7.3 joiner that could reach one of two members asked nobody for five minutes)";;
        targets)      echo "kernel-core/vms_cnxman_join_fsm.c";;
        suites_red)   echo "test_cnxman_join";;
        isolation)    echo "isolated";;
        why)          echo "join_admission_held() no longer holds a request while the members advertise more members than this node has connectivity with, so the join asks the one member it can see. MEASURED consequence, rig arm S-1: that member was the outranked OVMX node, which discards the request by design (rd vms-1ac), and the joiner was never admitted.";;
        require_fail) hd_lines <<'EOF'
... a RETARGET, not a decline: nobody had been asked
... the third is op-0x02
MODEL, PARAMS, then the request, on ITS connection
and VMS's own console line names whom it asked
and said on the console
held for CONNECTIVITY
no op-0x02 while one of two members is out of reach -- thirty beats, as the real joiner waited five minutes
nobody was asked, so nobody was declined
the join moves to the higher member once it is in reach
... that system
and not again while that connect stands
held: the member counts two, this node reaches one
so it dials the OVMX system nobody had connected, once
EOF
        ;;
        esac;;

    join-unheard-gate-disarmed)
        case "$_f" in
        facility)     echo "no membership request before the member's own PARAMS (rd vms-e88: every real V7.3 joiner's op-0x02 followed the member's op-0x01)";;
        targets)      echo "kernel-core/vms_cnxman_join_fsm.c";;
        suites_red)   echo "test_cnxman_join";;
        isolation)    echo "isolated";;
        why)          echo "join_admission_held() no longer waits for the member being asked to send its own PARAMS; a member that has said nothing is treated as one that said 'no cluster'. MEASURED consequence, rig arm T-15: the join acted on the real VAX before the VAX had said a word on that connection, and the VAX never answered the request.";;
        require_fail) hd_lines <<'EOF'
... held as UNHEARD
a member that has sent no PARAMS is not asked
and said on the console
and still nothing was asked of anybody
held as UNHEARD
the silence window later it is given up on, like an unanswered member
... and the request acks exactly the one message it then really sent there
... but not yet a request: it has not said what it is (rd vms-e88)
the new member hears this node's identity on ITS OWN connection at once
EOF
        ;;
        esac;;

    join-same-breath-gate-disarmed)
        case "$_f" in
        facility)     echo "op-0x02 is never in the identity burst (spec sec 4(o): sending 0x02 inside the initial burst leaves the peer silent; every real V7.3 joiner's request came >= 0.7 s after its own PARAMS)";;
        targets)      echo "kernel-core/vms_cnxman_join_fsm.c";;
        suites_red)   echo "test_cnxman_join";;
        isolation)    echo "isolated";;
        why)          echo "join_admission_held() no longer waits one beat after this node's own MODEL/PARAMS, so MODEL, PARAMS and CONFIG leave in one burst. MEASURED consequence, rig arm T-15: exactly that three-frame burst went to the real VAX and the VAX never acknowledged the request.";;
        require_fail) hd_lines <<'EOF'
... and the re-offer counter does not move
... but NOT op-0x02 in the same breath (rd vms-e88; spec sec 4(o): 0x02 inside the identity burst leaves the peer silent)
... re-offered on that beat, once
MODEL and PARAMS, and not op-0x02 with them
and the identity records reached SCS this time
held as the same breath
op 0x02 is due, but never in the same breath as the identity records it follows (rd vms-e88)
EOF
        ;;
        esac;;

    join-follow-csb-conn-disarmed)
        case "$_f" in
        facility)     echo "the request rides the connection the executive records for the member (rd vms-e88: rig arm T-15 -- two crossed connects, the CSB kept the one the real VAX keeps, the join held the other)";;
        targets)      echo "kernel-core/vms_cnxman_join_fsm.c";;
        suites_red)   echo "test_cnxman_join";;
        isolation)    echo "isolated";;
        why)          echo "join_admission_held() no longer moves the join onto the CSB's own Con.ID, so after a crossing the join keeps the connection the real VAX abandons; its E77 gate then refuses to stamp there and no request reaches any connection.";;
        require_fail) hd_lines <<'EOF'
E77: the kept connection's dialogue opens at 1
on the kept connection, after this node's identity there
one request in the world
the join moves to the connection the executive records
EOF
        ;;
        esac;;

    join-member-count-to-foreign)
        case "$_f" in
        facility)     echo "a member's count goes to a foreign peer only WITH the grounded member state (rd vms-e88, rd vms-d52c; the rd vms-1ac rule -- a count beside zero member-only fields is a record in a shape no real node writes)";;
        targets)      echo "kernel-core/vms_cnxman_join_fsm.c";;
        suites_red)   echo "test_cnxman_join";;
        isolation)    echo "isolated";;
        why)          echo "join_members_for() drops the member-state test, so a foreign connection manager is sent a member-form count while this node holds no formation/transition/membership time to send beside it: a record in a shape no real node writes.";;
        require_fail) hd_lines <<'EOF'
a foreign connection manager hears 0 while this node holds no member state to send beside the count
and nothing new goes to the foreign one
EOF
        ;;
        esac;;

    join-asks-a-system-in-no-cluster)
        case "$_f" in
        facility)     echo "no membership request to a system whose own PARAMS say it belongs to no cluster (rd vms-e88: trio B -- a real V7.3 joiner never asked a system that was itself still joining)";;
        targets)      echo "kernel-core/vms_cnxman_join_fsm.c";;
        suites_red)   echo "test_cnxman_join";;
        isolation)    echo "isolated";;
        why)          echo "join_admission_held() asks the member it is driving through even when that member's PARAMS carried a member count of 0 -- a system that is joining too and cannot admit anybody. MEASURED consequence, rig arm E2-1 (the first build of this item): the joining OVMX node's first request went to the other OVMX node while it was still being admitted, went unanswered for five seconds, and admission waited for the re-issue.";;
        require_fail) hd_lines <<'EOF'
... and not one request went out
... as an exhausted round, the fact the founding election reads
... said on the console
every system in sight says no cluster: the attempt ends with nobody asked
no request to a system that is itself joining, while another in sight has not yet said what it is
once the other says it is a member, the request goes to it
held as NO_MEMBER
and with only a joining system left, the round ends
the join is back in IDLE to ask again, not parked
while nobody is a member, the start waits out RECNXINTERVAL
... counted as a back-off cut short
a member that stayed silent is waited out in full (E80's rate bound), though it says it is a member
the joining system is never asked
EOF
        ;;
        esac;;

    join-does-not-reach-ours)
        case "$_f" in
        facility)     echo "the joiner dials the systems of its own implementation nobody has connected (rd vms-e88: the Rule of Total Connectivity, Davis p. 7-39; trio C3 -- a real joiner dials each member it discovers)";;
        targets)      echo "kernel-core/vms_cnxman_join_fsm.c";;
        suites_red)   echo "test_cnxman_join";;
        isolation)    echo "isolated";;
        why)          echo "join_hold() no longer dials, so a join held for connectivity waits for a connection nobody will make: an OVMX member dials nobody its own join is not driving through, and the joiner is driving through the real VAX. MEASURED consequence, stall-rig arm M-8 of this item: OVMXB held 'waiting for connectivity to every cluster member' for the whole run, the VAX counting two members and OVMXB reaching one.";;
        require_fail) hd_lines <<'EOF'
... that system
and not again while that connect stands
so it dials the OVMX system nobody had connected, once
EOF
        ;;
        esac;;

    coord-genesis-ignores-says-member)
        case "$_f" in
        facility)     echo "a system whose own PARAMS say it belongs to a cluster bars founding (rd vms-e88; the peer-in-cluster clause of the founding election, SS8b (1))";;
        targets)      echo "kernel-core/vms_cnxman_coord_fsm.c";;
        suites_red)   echo "test_cnxman_genesis_negctl";;
        isolation)    echo "isolated";;
        why)          echo "coord_peer_in_cluster() no longer reads what the system advertised in its op-0x01 PARAMS, so only a CSID this node learned or a MEMBER flag bars founding. MEASURED consequence, stall-rig arm N-3 of this item: a voting OVMX node beside the real VAX -- which had said it was a member -- founded a cluster of its own with the other OVMX node, and the real VAX admitted that node into a second cluster.";;
        require_fail) hd_lines <<'EOF'
... because that system belongs to a cluster
EOF
        ;;
        esac;;

    join-no-member-backoff-not-cut)
        case "$_f" in
        facility)     echo "a joiner whose last round found no member asks the first member that appears, not RECNXINTERVAL later (rd vms-e88)";;
        targets)      echo "kernel-core/vms_cnxman_join_fsm.c";;
        suites_red)   echo "test_cnxman_join";;
        isolation)    echo "isolated";;
        why)          echo "join_backoff_pending() no longer ends a no-member back-off when a system says it is a member, so the joiner sits out the whole RECNXINTERVAL. MEASURED consequence, stall-rig arm N-3 of this item: the joiner found only the other joining OVMX node, backed off 20 s, and while it waited that node founded a cluster of its own.";;
        require_fail) hd_lines <<'EOF'
a member appearing: the next start runs, a second later, not twenty
... counted as a back-off cut short
EOF
        ;;
        esac;;

    join-drive-stays-on-a-joiner)
        case "$_f" in
        facility)     echo "a join driving toward a system that is not a member moves, before ADMIT, to a connected system that says it is one (rd vms-e88)";;
        targets)      echo "kernel-core/vms_cnxman_join_fsm.c";;
        suites_red)   echo "test_cnxman_join";;
        isolation)    echo "isolated";;
        why)          echo "join_drive_to_member() never moves the drive, so a join that started toward another joining system waits in VC CONNECT for a connect that system never accepts. MEASURED consequence, stall-rig arm P-2 of this item: the joiner drove toward the other OVMX node (the highest SCSSYSTEMID at CLUSTER_START) while it was being admitted, and sat in VC CONNECT for the rest of the run beside a real VAX that had dialled it and said it was a member.";;
        require_fail) hd_lines <<'EOF'
its PARAMS says it is a member: the drive moves to it
... that system
... straight to ADMIT, where every hold still applies
the request goes to the member, on its own connection
... after this node's own identity on that connection
once, and the joiner never got one
EOF
        ;;
        esac;;

    csb-phase1-named-not-carried)
        case "$_f" in
        facility)     echo "a system named in a transition this node answered at Phase 1 re-establishes with its dialogue carried (rd vms-eb3)";;
        targets)      echo "kernel-core/vms_cnxman_csb.c";;
        suites_red)   echo "test_cnxman_csb";;
        isolation)    echo "isolated";;
        why)          echo "csb_dialogue_may_continue() ignores cm_phase1_named, so before Phase 2 has set SELECTED a lost connection to the coordinator restarts its dialogue at 1/0. MEASURED consequence, stall-rig arm P-3: the joiner, frozen between its Phase-1 answer and the GO, re-sent MODEL/PARAMS at send-msg# 1 on the connection the real VAX was re-establishing as a member's, and the VAX bugchecked CNXMGRERR.";;
        require_fail) hd_lines <<'EOF'
and the send side
counted as CARRIED
not SELECTED yet, but in the answered transition: the re-established connection carries the ack (F5: 266)
EOF
        ;;
        esac;;

    barrier-phase1-not-marked)
        case "$_f" in
        facility)     echo "the participant's barrier names the transition's systems on their CSBs at Phase 1 (rd vms-eb3)";;
        targets)      echo "kernel-core/vms_cnxman_barrier_fsm.c";;
        suites_red)   echo "test_cnxman_barrier";;
        isolation)    echo "isolated";;
        why)          echo "barrier_h_open() no longer records the coordinator and the nodemap's systems on their CSBs, so nothing entitles a connection lost before the GO to carry its dialogue -- the P-3 CNXMGRERR shape.";;
        require_fail) hd_lines <<'EOF'
and the member the nodemap names
it stands through the GO and the barrier
the coordinator's block is named at Phase 1
and the new transition names who is in it
EOF
        ;;
        esac;;

    barrier-phase1-not-cleared)
        case "$_f" in
        facility)     echo "the Phase-1 record ends with the transition (rd vms-eb3)";;
        targets)      echo "kernel-core/vms_cnxman_barrier_fsm.c";;
        suites_red)   echo "test_cnxman_barrier";;
        isolation)    echo "isolated";;
        why)          echo "barrier_phase1_clear() clears nothing, so a system stays entitled to carry its dialogue after the transition that named it has ended -- a later, unrelated loss would carry a dialogue E77 says must restart.";;
        require_fail) hd_lines <<'EOF'
an abandoned transition un-names too
and ends with the transition
and so does one whose coordinator was lost for good
EOF
        ;;
        esac;;

    join-transition-loss-redriven)
        case "$_f" in
        facility)     echo "a connection lost inside a transition this node answered is held, not re-driven (rd vms-eb3)";;
        targets)      echo "kernel-core/vms_cnxman_join_fsm.c";;
        suites_red)   echo "test_cnxman_join";;
        isolation)    echo "isolated";;
        why)          echo "join_cm_connection_gone() no longer holds an ADMIT join whose transition is open, so the loss sends it to VC CONNECT and it re-drives MODEL/PARAMS and a second request. MEASURED consequence, stall-rig arm P-3: the real VAX, re-establishing the joiner as a member, bugchecked CNXMGRERR on the fresh identity burst.";;
        require_fail) hd_lines <<'EOF'
... and said on the console
... it is held, counted
no MODEL, no PARAMS and no second request on the re-established connection (F5/F6: none)
once the transition is abandoned, the ADMIT beat takes the not-yet-admitted path
the loss does NOT send the join back to VC CONNECT
EOF
        ;;
        esac;;

    join-transition-reoffers-burst)
        case "$_f" in
        facility)     echo "nothing is re-offered on a connection re-established inside an answered transition (rd vms-eb3)";;
        targets)      echo "kernel-core/vms_cnxman_join_fsm.c";;
        suites_red)   echo "test_cnxman_join";;
        isolation)    echo "isolated";;
        why)          echo "join_reoffer_burst() re-offers the identity burst and the membership request on a re-established connection while the transition runs, because the burst mask is per-Con.ID. A real V7.3 joiner re-offered nothing there (oracle F5/F6).";;
        require_fail) hd_lines <<'EOF'
no MODEL, no PARAMS and no second request on the re-established connection (F5/F6: none)
with exactly the one membership request it made
EOF
        ;;
        esac;;

    glue-close-abandons-held-transition)
        case "$_f" in
        facility)     echo "a path-loss close does not abandon the participant's transition; the end of the coordinator's window does (rd vms-eb3)";;
        targets)      echo "kernel-core/vms_cnxman.c";;
        suites_red)   echo "test_cnxman_glue";;
        isolation)    echo "isolated";;
        why)          echo "cnxman_transition_peer_lost() abandons the participant's barrier on every close again, so a joiner that loses its coordinator's connection across the GO drops the transition the coordinator is about to re-send -- the P-3 CNXMGRERR shape.";;
        require_fail) hd_lines <<'EOF'
vms-c06: the participant half fires only for the block the barrier is taking its transition FROM
EOF
        ;;
        esac;;

    csb-new-incarnation-carried)
        case "$_f" in
        facility)     echo "a system back as a new incarnation starts a new conversation (p. 7-24/7-25; rd vms-eb3)";;
        targets)      echo "kernel-core/vms_cnxman_csb.c";;
        suites_red)   echo "test_cnxman_csb";;
        isolation)    echo "isolated";;
        why)          echo "csb_dialogue_may_continue() ignores cm_new_incarnation, so a member re-establishes a re-incarnated system's connection as the old conversation, with the 'already introduced' mask. MEASURED consequence, stall-rig arm F-13: the joiner, removed after a 30 s stall and back after CLUEXIT, never heard the OVMX member's PARAMS and waited for connectivity for the rest of the run.";;
        require_fail) hd_lines <<'EOF'
a NEW incarnation is a new conversation: 1/0 (p. 7-25)
and nothing is recorded as already said to it -- this node introduces itself again
the fresh bind ends the record
EOF
        ;;
        esac;;

    barrier-stalled-refuses-new-transition)
        case "$_f" in
        facility)     echo "a new transition's open supersedes a committed, stalled barrier (rd vms-eb3, oracle F7)";;
        targets)      echo "kernel-core/vms_cnxman_barrier_fsm.c";;
        suites_red)   echo "test_cnxman_barrier";;
        isolation)    echo "isolated";;
        why)          echo "barrier_h_reopen() refuses a new epoch while a barrier is committed. MEASURED consequence, stall-rig arms F-13/H-13: an OVMX member stuck in the addition barrier of a joiner the real VAX had timed out refused the VAX's removal, and the VAX later timed the member out too.";;
        require_fail) hd_lines <<'EOF'
...and is now the transition
the removal supersedes the stalled barrier
EOF
        ;;
        esac;;

    barrier-stalled-ignores-new-go)
        case "$_f" in
        facility)     echo "a new transition's bare GO supersedes a committed, stalled barrier (rd vms-eb3)";;
        targets)      echo "kernel-core/vms_cnxman_barrier_fsm.c";;
        suites_red)   echo "test_cnxman_barrier";;
        isolation)    echo "isolated";;
        why)          echo "barrier_h_go_in_step() treats every GO in STEP as a repeat, so a class-0x03 removal that starts at op 0x0a never reaches a member whose barrier stalled.";;
        require_fail) hd_lines <<'EOF'
a bare removal GO supersedes it too, and its barrier starts
EOF
        ;;
        esac;;

    csb-conndata-count-ignored)
        case "$_f" in
        facility)     echo "csb_resume_from_conndata() (rd vms-ba4): the count a peer's CONNECT_REQ advertises it has taken resumes the dialogue on the accepted connection, before anyone speaks";;
        targets)      echo "kernel-core/vms_cnxman_csb.c";;
        suites_red)   echo "test_cnxman_csb";;
        isolation)    echo "isolated";;
        why)          echo "the resume from the connect data is disarmed, so a node that accepts a real VAX's re-establishing connect (cd[12:14] = 3) opens at send 1 / ack 0 -- the CNXMGRERR of stall-rig arm N2-4.";;
        require_fail) hd_lines <<'EOF'
the next origination is 4 -- what the VAX waits for
and it acks the 3 this node advertised, not 0
the next origination is 3 -- where the VAX continues
and it acks the 2 our CONNECT advertised
what this node said about itself stands on the new connection: nothing is re-introduced
the bind resumes from it too
EOF
                      ;;
        esac;;

    csb-continued-dialogue-not-followed)
        case "$_f" in
        facility)     echo "cnxman_csb_dialogue_adopt() (rd vms-ba4): a peer whose first envelope after this node reset the dialogue carries send-msg# > 1 is continuing it, and this node resumes from the peer's ack";;
        targets)      echo "kernel-core/vms_cnxman_csb.c";;
        suites_red)   echo "test_cnxman_csb";;
        isolation)    echo "isolated";;
        why)          echo "the adoption is disarmed, so a pre-admission joiner answers a real VAX that continued the dialogue (send 3, ack 2) with send 1, ack 0 -- the CNXMGRERR measured on stall-rig arms L-3 and L-9.";;
        require_fail) hd_lines <<'EOF'
the peer continued: this node resumes from its ack, so the next origination is 3, not the 1 that bugchecked it
the transaction id carries
counted
armed for ONE frame only
an unbind does not lose the frame it waits for
its ack of 2 makes this node's next send 3, not 1
EOF
                      ;;
        esac;;

    csb-dropped-spare-reads-as-loss)
        case "$_f" in
        facility)     echo "two VMS\$VAXcluster connections for one pair (rd vms-1f40: the peer disconnecting the redundant one of a crossing is not a loss of that system)";;
        targets)      echo "kernel-core/vms_cnxman_csb.c";;
        suites_red)   echo "test_cnxman_csb";;
        isolation)    echo "isolated";;
        why)          echo "cnxman_csb_second_closed() no longer recognises the pair's spare connection, so the peer disconnecting the redundant half of a crossing falls through to the ordinary remote-disconnect path: this node stops asking and the window ends in a removal while the connection the peer kept stands open. MEASURED consequence, rig arm Q-2: both ends re-dialled, both accepted, the real OpenVMS VAX V7.3 dropped the one it had initiated and kept this node's, and this node removed the VAX from its cluster.";;
        require_fail) hd_lines <<'EOF'
the peer closing the spare is NOT a loss of the system
the spare is gone
EOF
        ;;
        esac;;

    pe-start-refusal-silent)
        case "$_f" in
        facility)     echo "saying WHY a circuit refused to form (rd vms-18a: counted-but-silent made a refused formation indistinguishable on a real console from one that was never asked)";;
        targets)      echo "kernel-core/vms_pe_fsm.c";;
        suites_red)   echo "test_pe_vc";;
        isolation)    echo "isolated";;
        why)          echo "vc_log_start_refused() returns before saying anything, so vc_begin_formation() puts the circuit back in CLOSED with nothing on the console -- the state that looks exactly like a node that never rejoins ('%PEA0, channel verified' and then silence). The counters are untouched, so the INV-6 accounting is unaffected: only the line goes.";;
        require_fail) hd_lines <<'EOF'
and it is SAID on the console, not only counted
...naming WHICH read came back empty
EOF
        ;;
        esac;;


    codec-conndata-ack-cell-dropped)
        case "$_f" in
        facility)     echo "content[106:108] of the VMS\$VAXcluster connect data -- where this node's receive stream from the peer it is dialling stands (rd vms-8c54), and the [2]/[11] form that follows it";;
        targets)      echo "kernel-core/vms_cluster_codec_cm.c";;
        suites_red)   echo "test_codec_cm";;
        isolation)    echo "isolated";;
        why)          echo "vms_cm_conndata_build() writes 0 into content[106:108] instead of the caller's peer_ack_msg, so the two bytes that follow it collapse to the short form as well. The four rd vms-b87 rows are all ack-0 and stay green; only the rd vms-8c54 oracle rows -- two real OpenVMS VAX V7.3 members reconnecting, whose connects carry 14811 and 10249 -- go red. MEASURED consequence, rig arms N-6 and V-1: a zero there says 'I have taken nothing from you' to a peer that holds this node as a member, and the real VAX's connection manager bugchecked CNXMGRERR in the same millisecond as its own ACCEPT_RSP.";;
        require_fail) hd_lines <<'EOF'
VAX1 re-establishing: it carries the 14811 it had TAKEN from VAX2
VAX2 accepting it: its own 10249, not VAX1's number
VAX1 -> VAX3: 1798, NOT the 1799 VAX3 kept retransmitting unanswered
...and with ONE message taken: long form, and the 1 is little-endian at [12:14]
EOF
        ;;
        esac;;

    csb-resume-ignores-peer-position)
        case "$_f" in
        facility)     echo "a carried dialogue resuming from the PEER'S acknowledged position (rd vms-1f40: anything sent on the connection that died was never delivered, and continuing past it leaves a hole in a strictly-monotonic stream)";;
        targets)      echo "kernel-core/vms_cnxman_csb.c";;
        suites_red)   echo "test_cnxman_csb";;
        isolation)    echo "isolated";;
        why)          echo "cnxman_csb_dialogue_acked() takes the peer's position but never applies it, so a re-established connection resumes from this node's own last send. The arming, the one-frame scope and the never-forward rule are all untouched -- only the rewind itself goes. MEASURED consequence, rig arm M2-5: this node sent send=103 twice on the old Con.ID pair, the real OpenVMS VAX V7.3 re-established and acked 102 having never seen 103, this node's next frame carried 104, and the VAX bugchecked CNXMGRERR.";;
        require_fail) hd_lines <<'EOF'
...and this node resumes THERE, so its next origination is 103 -- the number the peer is waiting for, not the 104 that bugchecked the VAX
a LATER ack does not walk the counter back: the resume is armed for exactly one frame
an ack AHEAD of this node's own send is refused
and it really originates 103
two more sent, in flight
EOF
        ;;
        esac;;

    csb-reconnect-never-carries)
        case "$_f" in
        facility)     echo "p. 7-24's reconnect window as the SAME conversation (rd vms-8c54: a connection re-established to a system the cluster still holds keeps its send/ack dialogue)";;
        targets)      echo "kernel-core/vms_cnxman_csb.c";;
        suites_red)   echo "test_cnxman_csb";;
        isolation)    echo "isolated";;
        why)          echo "csb_dialogue_may_continue() is disarmed to return 0, so cnxman_csb_bind_reconnect() always falls through to the E77 reset and a re-established connection restarts at send-msg# 1 / ack 0. Every NOT-entitled case still resets, so nothing about E77 changes -- only the entitled one, which is the case both real OpenVMS VAX V7.3 members took when they continued 10249 -> 10250 and 14811 -> 14812 across a new Con.ID pair.";;
        require_fail) hd_lines <<'EOF'
...and this node resumes THERE, so its next origination is 103 -- the number the peer is waiting for, not the 104 that bugchecked the VAX
...which is the cell the connect data carries
a LATER ack does not walk the counter back: the resume is armed for exactly one frame
an ack AHEAD of this node's own send is refused
and NOT as a reset
and counts as no resume
and is not counted again
and it really originates 103
and so does the ack: this node really HAS taken 14811 from that system, and saying 0 to a peer that holds it as a member is the lie the VAX bugchecks on
and so does the correlation token -- restarting it at 1 offers the peer a correlation it never issued, and the VAX bugchecked on it (arm K-10)
and what this node told that system about itself moved with it: a re-established member does NOT re-introduce itself, and the VAX bugchecked when it did (arm F-4)
counted as CARRIED
counted as a reset
counted as a resume
the carry is intact across the rebind
the send side CONTINUES -- the next origination is 3, as VAX1's 10249 became 10250
the transaction id CARRIES: a re-established member does not renumber mid-conversation (oracle VAX1 ran txn 3 across it)
two more sent, in flight
and the dialogue is carried, never restarted
dialogue carried across the move
not SELECTED yet, but in the answered transition: the re-established connection carries the ack (F5: 266)
and the send side
the SAME incarnation re-established: carried
EOF
        ;;
        esac;;

    pe-station-filter-disarmed)
        case "$_f" in
        facility)     echo "the LAN adapter's address filter a real PEDRIVER sits behind: only this station's own address and the group multicast ever reach the port (rd vms-6b1)";;
        targets)      echo "kernel-core/vms_pe_fsm.c";;
        suites_red)   echo "test_pe_vc";;
        isolation)    echo "isolated";;
        why)          echo "pe_frame_reaches_port() accepts every Ethernet destination ('1 ||'), so a frame a flooding hub or a promiscuous adapter delivers -- VAX1 talking to ANOTHER node -- is bound to this node's circuit by its source address alone: the foreign START re-forms our OPEN circuit (SCS told it went down, a STACK sent back) and the foreign sequenced messages are taken as ours, which is exactly the in-browser L2 hub's flood (tools/cluster-web-demo/l2/hub.mjs) the item names.";;
        require_fail) hd_lines <<'EOF'
a START for another station does not re-form our circuit
a sequenced message for another station is not taken
and SCS is told nothing went down
and nothing is sent back: no STACK, no re-ack
each one is counted where an operator can see it
and the console says so
nor read as a gap
while our own next message is taken as usual
EOF
        ;;
        esac;;

    codec-remove-nodemap-unread)
        case "$_f" in
        facility)     echo "the op-0x08 REMOVE open's post-transition nodemap at body[55] (spec sec 4(p).R, rd vms-af4): nine real captured opens, five removals, three coordinators, removed slots 2/3/4";;
        targets)      echo "kernel-core/vms_cluster_codec_cm.c";;
        suites_red)   echo "test_codec_cm";;
        isolation)    echo "isolated";;
        why)          echo "vms_cm_open_carries_nodemap() answers yes for op 0x09 only, so the REMOVE open is read as carrying no nodemap -- the pre-af4 reading. A participant then commits a removal with membership untouched and keeps the removed system SELECTED: MEASURED on the rig, a member SIGKILLed and booted again stayed a MEMBER row on the surviving OVMX node with its old CSID for 300 s and the returning node was never readmitted.";;
        require_fail) hd_lines <<'EOF'
and it carries a nodemap
body[55] == the slots the removal keeps
its span is readable
EOF
        ;;
        esac;;

    csb-dead-found-by-sysid)
        case "$_f" in
        facility)     echo "p. 7-25: the SCSSYSTEMID belongs to the new incarnation's fresh block, never to the old incarnation's DEAD one (rd vms-af4)";;
        targets)      echo "kernel-core/vms_cnxman_csb.c";;
        suites_red)   echo "test_cnxman_csb";;
        isolation)    echo "isolated";;
        why)          echo "cnxman_club_find_sysid() matches a DEAD block, so every lookup by SCSSYSTEMID -- the accept path's csb_ensure(), the discovery sweep, the join -- lands on the old incarnation's block and the new incarnation is driven through a dead one: the REACCEPT-into-the-old-block failure the rig measured.";;
        require_fail) hd_lines <<'EOF'
and it is what the system is found as from now on
the SCSSYSTEMID no longer finds the old incarnation
EOF
        ;;
        esac;;

    pe-late-frame-revives-channel)
        case "$_f" in
        facility)     echo "SS4(M)'s listen timeout as a fact about ELAPSED TIME (rd vms-8c54: a stalled guest wakes with its clock AND its receive queue jumped together, and the queued frames are consumed before any beat runs)";;
        targets)      echo "kernel-core/vms_pe_fsm.c";;
        suites_red)   echo "test_pe_vc";;
        isolation)    echo "isolated";;
        why)          echo "pe_channel_expire_if_due() is disarmed at its first line, so a receive path refreshes a deadline that has ALREADY passed and the channel is never declared lost. The tick still finds it on the next beat, so nothing about an ordinary timeout changes -- only the stalled-guest case, where the frames were DEFERRED rather than destroyed and arrive before any beat. MEASURED consequence, rig arm N-1: the woken member wrote sequenced traffic on a circuit the real OpenVMS VAX V7.3 had closed 8.2 s earlier and answered its fresh START with a STACK from a circuit it still believed was OPEN; 20 s later each side removed the other.";;
        require_fail) hd_lines <<'EOF'
the deferred beat ran: the channel went, not the circuit's own TIMVCFAIL
and SCS was told the circuit is gone
the circuit is NOT still open on a channel that timed out
a late SEQUENCED message does not revive it either
SCS was told, once
EOF
        ;;
        esac;;

    pe-last-gasp-once-per-port)
        case "$_f" in
        facility)     echo "p. 7-29's departure announcement, once per INCARNATION (rd vms-8c54: CLUEXIT re-incarnates IN PLACE, so a guard scoped to the port lifecycle silences every announcement after the first)";;
        targets)      echo "kernel-core/vms_pe_fsm.c";;
        suites_red)   echo "test_pe_formation";;
        isolation)    echo "isolated";;
        why)          echo "pe_gasp_already_sent() is reverted to the once-per-PORT rule by returning 1 for any port that has ever gasped. A real node reboots between departures and so gets a fresh port each time; OVMX's CLUEXIT does not, so under this defect the SECOND and every later re-incarnation announces NOTHING and every peer keeps a CSB for a node that has already thrown its cluster state away -- the state the measured E81 CNXMGRERR family lives in. The last gasp is still built, still counted and still correct for the FIRST departure, so nothing but the per-incarnation property goes red.";;
        require_fail) hd_lines <<'EOF'
a re-incarnated node ANNOUNCES ITS DEPARTURE AGAIN
and it is the same b1 marker, not some other frame
both are counted
still two
EOF
        ;;
        esac;;

    coord-removal-open-gate-disarmed)
        case "$_f" in
        facility)     echo "the INV-6 refusal to originate a class-0x03 REMOVAL open toward a connection manager this executive cannot build one for (rd vms-0f9: a real op-0x08 carries 44 bytes OVMX has no derivation for)";;
        targets)      echo "kernel-core/vms_cnxman_coord_fsm.c";;
        suites_red)   echo "test_cnxman_coord";;
        isolation)    echo "isolated";;
        why)          echo "cnxman_coord_select()'s DEPARTURE branch has its coord_open_is_grounded_for() call disarmed with '0 &&', so a survivor opens a class-0x03 removal toward a system that has NOT proved it runs this implementation -- putting an op-0x08 with 44 zero bytes where a real coordinator writes two VMS absolute-time quadwords and four longwords. MEASURED consequence, jittered three-node rig arm V2-1: the real OpenVMS VAX V7.3 put its last-gasp datagram on the multicast in the SAME millisecond.";;
        require_fail) hd_lines <<'EOF'
the removal is REFUSED, not driven
...and named OPEN_UNGROUNDED
...and counted, so the gap is visible without a capture
NOTHING went on the wire -- above all no op 0x08 this node cannot build faithfully
and no transition was opened
EOF
        ;;
        esac;;

    coord-open-cells-not-attached)
        case "$_f" in
        facility)     echo "the Phase 1 cells of an ADD open (rd vms-f297): founder, formation time, slot counter, quorum, rebuild type, the subject's QDSKVOTES and op-0x02 count, the CSV block -- every one from executive state";;
        targets)      echo "kernel-core/vms_cnxman_coord_fsm.c";;
        suites_red)   echo "test_cnxman_coord";;
        isolation)    echo "isolated";;
        why)          echo "coord_send_open() never attaches the cells it filled, so the open a real VAX member would receive is the zero-celled one that bugchecked a real V7.3 (rd vms-1ac) -- and the send-time withhold then keeps it off the wire, so an admission a real VAX takes part in never completes.";;
        require_fail) hd_lines <<'EOF'
the foreign member got its op 0x09
[20:22] the slot after the joiner's (4 -> 5)
[22:24] quorum: (CEVOTES + 2) / 2 = (6 + 2) / 2
[24] directory rebuild: the joiner weighs 1
[26:28] the JOINER's QDSKVOTES
[32:40] the formation time held
[40:48] this node's clock
[49:51] the founder, not us
[87:89] the count the joiner's own op 0x02 carried
[96:98] CEVOTES: the joiner's EXPECTED_VOTES 6 beats four votes
[98:100] lowest slot
*** [92]/[100:102]/[102:104] the DLM rebuild sequence in force (rd vms-64b), not a slot ***
[104:106] highest slot
[106:114] the -900 s delta
the admission is proposed
[24] = 1, the merge rebuild
EOF
                      ;;
        esac;;

    coord-open-withhold-disarmed)
        case "$_f" in
        facility)     echo "the send-time withhold (rd vms-f297): an open whose cells cannot be filled is never sent to a cluster with a foreign member";;
        targets)      echo "kernel-core/vms_cnxman_coord_fsm.c";;
        suites_red)   echo "test_cnxman_coord";;
        isolation)    echo "isolated";;
        why)          echo "a fact lost between the gate and the send (the clock, here) no longer withholds the open: a real VAX member receives an op 0x09 with zeros where its own coordinator writes facts -- the frame after which a real V7.3 bugchecked CNXMGRERR (rd vms-1ac).";;
        require_fail) hd_lines <<'EOF'
the foreign member is sent no open at all
withheld from every participant alike, and counted
EOF
                      ;;
        esac;;

    club-open-facts-unlearned)
        case "$_f" in
        facility)     echo "a participant keeps the cluster facts a received open carries (rd vms-f297): founder, formation time, slot counter";;
        targets)      echo "kernel-core/vms_cnxman_barrier_fsm.c";;
        suites_red)   echo "test_cnxman_barrier";;
        isolation)    echo "isolated";;
        why)          echo "barrier_h_open() no longer records them, so an OVMX member admitted by a real VAX holds no founder or formation time and can never coordinate the next admission -- the vms-f297 stall (the VAX defers to the higher-numbered OVMX member, which refuses) comes back for good.";;
        require_fail) hd_lines <<'EOF'
the founder's SCSSYSTEMID is kept
and the formation time
and the slot counter
EOF
                      ;;
        esac;;

    coord-ignores-rejection)
        case "$_f" in
        facility)     echo "a 0x81 answer without the accepting 0x01 is a rejection, and the coordinator abandons the transition (book p. 7-41; rd vms-f297)";;
        targets)      echo "kernel-core/vms_cnxman_coord_fsm.c";;
        suites_red)   echo "test_cnxman_coord";;
        isolation)    echo "isolated";;
        why)          echo "a member's status-00 answer to a membership record is taken as an acknowledgement and the open follows it -- the exact sequence after which a real OpenVMS VAX V7.3 bugchecked CNXMGRERR on lab arms PF-3 and PK-1.";;
        require_fail) hd_lines <<'EOF'
no open goes out after a rejection
the rejection is counted
and the transition is abandoned
and said
EOF
                      ;;
        esac;;

    scs-accept-conndata-dropped)
        case "$_f" in
        facility)     echo "the initiating CDT keeps the peer's ACCEPT_REQ connect data for the SYSAP (rd vms-f297)";;
        targets)      echo "kernel-core/vms_scs_fsm.c";;
        suites_red)   echo "test_scs_fsm";;
        isolation)    echo "isolated";;
        why)          echo "h_rx_accept() drops the accept's connect data, so the VMS\$VAXcluster SYSAP cannot see that a real VAX accepting a re-dialled connection CONTINUED the conversation -- the CNXMGRERR of stall-rig arms GM-14, TG-3 and HM-11.";;
        require_fail) hd_lines <<'EOF'
A's CDT holds the ACCEPT's connect data
EOF
                      ;;
        esac;;

    csb-accept-resume-disarmed)
        case "$_f" in
        facility)     echo "a re-dialled conversation resumes from the count the peer's ACCEPT states (rd vms-f297)";;
        targets)      echo "kernel-core/vms_cnxman_csb.c";;
        suites_red)   echo "test_cnxman_csb";;
        isolation)    echo "isolated";;
        why)          echo "cnxman_csb_note_accept_conndata() ignores the ACCEPT's count: this node speaks at send 1 / ack 0 on a connection a real VAX has just re-established at send 3 -- CNXMGRERR (GM-14, TG-3, HM-11).";;
        require_fail) hd_lines <<'EOF'
the next origination is 3 -- where the VAX continues
and it acks the 2 our CONNECT advertised
what this node said about itself stands on the new connection: nothing is re-introduced
the bind resumes from it too
EOF
                      ;;
        esac;;

    csb-resume-reintroduces)
        case "$_f" in
        facility)     echo "a conversation resumed from the ACCEPT keeps what this node already said about itself (rd vms-f297)";;
        targets)      echo "kernel-core/vms_cnxman_csb.c";;
        suites_red)   echo "test_cnxman_csb";;
        isolation)    echo "isolated";;
        why)          echo "the resume leaves the advert mask on the dead connection, so this node re-introduces itself (MODEL/PARAMS) mid-stream on the continued conversation -- the frame a real VAX bugchecked on (rd vms-8c54 arm F-4).";;
        require_fail) hd_lines <<'EOF'
what this node said about itself stands on the new connection: nothing is re-introduced
EOF
                      ;;
        esac;;

    join-asks-before-telling-members)
        case "$_f" in
        facility)     echo "a joiner tells every connected member who it is before it asks for admission, as a real V7.3 joiner does (rd vms-f297)";;
        targets)      echo "kernel-core/vms_cnxman_join_fsm.c";;
        suites_red)   echo "test_cnxman_join";;
        isolation)    echo "isolated";;
        why)          echo "the request goes out while a connected member has not been sent this node's MODEL/PARAMS: on lab arm PK-1 the coordinator's record about OVMXB reached a real VAX holding no PARAMS for it, which answered status 00 and bugchecked CNXMGRERR on the open.";;
        require_fail) hd_lines <<'EOF'
the request is held while the other member is owed this node's identity
and the hold is counted
...which goes out to it at once
... and nothing was re-issued
every beat inside the window is counted, and none of them asks the cluster anything
five beats after the abort is not yet a decline
five beats of silence is not yet a decline
nor one second before it elapses
the back-off is not re-armed by a start that ran
the other member hears only who this node is, never a request
the other member is never asked: ONE op-0x02 per attempt, and it was answered -- it heard only who this node is
EOF
                      ;;
        esac;;

    coord-open-skips-records-wait)
        case "$_f" in
        facility)     echo "the coordinator's Phase 1 open waits for every op-0x05 membership record's 0x81/0x05 answer, as a real V7.3 coordinator's does (rd vms-f297)";;
        targets)      echo "kernel-core/vms_cnxman_coord_fsm.c";;
        suites_red)   echo "test_cnxman_coord";;
        isolation)    echo "isolated";;
        why)          echo "coord_enter_open() sends the open in the same instant as the records: a real OpenVMS VAX V7.3 member, sent op 05 and op 09 together by an OVMX coordinator, bugchecked CNXMGRERR (lab arm PF-3), where its own coordinator always sends op 05, takes the answer, then op 09 (lab run XF).";;
        require_fail) hd_lines <<'EOF'
and NO open yet: their answers come first
the coordinator waits in RECORDS
each 0x81/0x05 consumed and counted, none unrouted
no open goes out after a rejection
the rejection is counted
and the transition is abandoned
and said
  and the open still waits for the real answers
EOF
                      ;;
        esac;;

    coord-step-ack-unmarked)
        case "$_f" in
        facility)     echo "the coordinator's 0x81/0x0b step acknowledgement carries 10 <class> 01 at body[16:19], as every real one does (rd vms-f297)";;
        targets)      echo "kernel-core/vms_cluster_codec_cm.c";;
        suites_red)   echo "test_codec_cm";;
        isolation)    echo "isolated";;
        why)          echo "vms_cm_step_ack_build() drops the response marker at body[18]: the ack goes out 10 02 00, which OVMX's own participant never reads -- and a real OpenVMS VAX V7.3 member, sent such an ack by an OVMX coordinator, re-sent its step and bugchecked CNXMGRERR (lab arm PF-2).";;
        require_fail) hd_lines <<'EOF'
  byte-identical to the real ack after the stamp
  body[18] = the response marker
EOF
                      ;;
        esac;;

    join-swallows-step-reports)
        case "$_f" in
        facility)     echo "join_forward() hands a member's op-0x0b step report on to this node's coordinator (rd vms-f297)";;
        targets)      echo "kernel-core/vms_cnxman_join_fsm.c";;
        suites_red)   echo "test_cnxman_join";;
        isolation)    echo "isolated";;
        why)          echo "the join FSM swallows every op-0x0b in [MEMBER], so a node that was itself admitted and then coordinates never sees its participants' step reports: the real VAX member of lab arm PF-1 reported step 1 and was never released.";;
        require_fail) hd_lines <<'EOF'
a step REPORT is not the join's or the participant's: it is handed on
and is not counted as delivered to the participant
EOF
                      ;;
        esac;;

    removal-pair-not-rederived)
        case "$_f" in
        facility)     echo "a committed removal re-derives the last-reconfiguration (members, votes) pair every later open carries (rd vms-f297)";;
        targets)      echo "kernel-core/vms_cnxman_phase2.c";;
        suites_red)   echo "test_cnxman_barrier";;
        isolation)    echo "isolated";;
        why)          echo "cnxman_phase2_commit() skips cnxman_club_note_reconfig(), so after a removal this node's next ADD open still carries the pair from before it -- a different number from the one a real V7.3 member puts there (KR-1: 01 01 before the removal, 02 02 after).";;
        require_fail) hd_lines <<'EOF'
the pair is held
its members: the two the removal keeps
its votes: theirs, 2 + 1
EOF
                      ;;
        esac;;

    coord-admission-open-gate-disarmed)
        case "$_f" in
        facility)     echo "the INV-6 refusal to originate a class-0x02 transition open toward a connection manager while this executive lacks a fact the open carries (rd vms-1ac, vms-f297)";;
        targets)      echo "kernel-core/vms_cnxman_coord_fsm.c";;
        suites_red)   echo "test_cnxman_coord";;
        isolation)    echo "isolated";;
        why)          echo "coord_admit_foreign()'s gap test is disarmed with '1 ||', so this node opens a class-0x02 transition toward a system that does not run this implementation even when it holds no founder, formation time or clock -- the relay and commit go out, and only the send-time withhold stands between a real VAX and the zero-celled op 0x09 after which a real OpenVMS VAX V7.3 bugchecked CNXMGRERR 1.3 ms later.";;
        require_fail) hd_lines <<'EOF'
nothing is originated: no relay, no commit, and above all no op-0x09 this node cannot build faithfully
the refusal is COUNTED
...and named
...and SAID, because a stranded admission is a gap to close
  the refusal is counted
  and names the missing fact
and no transition was opened
EOF
                      ;;
        esac;;

    dlm-rm-held-before-the-last-end)
        case "$_f" in
        facility)     echo "rule W2 (rd vms-ed5): the new master sends NO op-0x14 until EVERY member owed an end-of-records has sent one -- 0 of 7 multi-op-0x13 remaster episodes in the corpus interleave";;
        targets)      echo "kernel-core/vms_dlm_rm_fsm.c";;
        suites_red)   echo "test_dlm_remaster_arm";;
        isolation)    echo "isolated";;
        why)          echo "rm_owed_complete() returns true as soon as ONE member has reported instead of all of them, so the FIRST op-0x13 closes the adoption and announces the tree. On a real cluster the old master's 0x13 can arrive BEFORE a holder's records (measured in the pre-registered RA8 arm), so this node would close the transaction and then REFUSE four locks a real VAX still believes it holds -- the holder waits forever on a lock its own database says it has.";;
        require_fail) hd_lines <<'EOF'
  *** one to each system that sent an op-0x13 ***
  *** the admitted sender gets its op-0x14 too ***
  *** the adoption is NOT closed: the holder has not reported (RA8's interleave) ***
  *** the tree does NOT close: the holder owes one ***
  *** two op-0x14s, after the last op-0x13 ***
  and both reporters are told
  and is really adopted
  and no further op-0x14 goes out
  and no op-0x14 has gone out
  both op-0x14s counted unsent
  it is struck
  nothing sent
  the DIRECTORY node has not reported
  the HOLDER's end-of-records closes it
  the directory node reports, holding nothing in the tree
  the directory node still owes one
  the holder still owes one
  the holder's record still lands
  the old master still owes one
  two op-0x14s now go out
  two op-0x14s, after the last 0x13
EOF
                      ;;
        esac;;

    dlm-rm-owed-set-is-the-whole-club)
        case "$_f" in
        facility)     echo "the owed-op-0x13 set is the ROLES, computed from executive state (rd vms-083's driven one-variable arm on two real VAX V7.3 nodes): the old master, the tree's directory node, and every member that really sent an op-0x12 -- never the whole club";;
        targets)      echo "kernel-core/vms_dlm_rm_fsm.c";;
        suites_red)   echo "test_dlm_remaster_arm";;
        isolation)    echo "isolated";;
        why)          echo "rm_owed_seed() snapshots the WHOLE CLUB into the owed set -- the pre-rd vms-083 behaviour, taken from a census of uncontrolled episodes. The driven arm moved one variable (which node the root name assigns as the tree's directory) and measured that when the directory IS the old master, the remaining member gets no op-0x0f, no op-0x11 and sends NOTHING for 180 s. Waiting for it leaves the tree un-HELD forever: no op-0x14 goes out, the adopted locks stay in proxy state, and a proxy LKB is not on the granted queue the compatibility check walks -- which is how OVMX granted EX on a resource its own process held at CR (rd vms-5cd, 2 of 2).";;
        require_fail) hd_lines <<'EOF'
  *** one to each system that sent an op-0x13 ***
  *** the admitted sender gets its op-0x14 too ***
  *** the adoption CLOSES on that one report ***
  *** the tree reaches HELD: no double grant ***
  and both reporters are told
  and no further op-0x14 goes out
  and the tree still completes
  counted as ADMITTED
  its 0x13 closes the tree
  one op-0x14
  the late end-of-records is refused
  the old master alone closes it
  to the one system that sent one
  two op-0x14s now go out
  two op-0x14s, after the last 0x13
  with one op-0x14
EOF
                      ;;
        esac;;

    dlm-rm-held-to-a-member-that-reported-nothing)
        case "$_f" in
        facility)     echo "rule W1 (rd vms-ed5): an op-0x14 goes to each system that sent an op-0x13 and to NOBODY else -- 61 of 61 remaster episodes, 0 of 68 frames to a system that reported nothing";;
        targets)      echo "kernel-core/vms_dlm_rm_fsm.c";;
        suites_red)   echo "test_dlm_remaster_arm";;
        isolation)    echo "isolated";;
        why)          echo "rm_send_held()'s 'if (!t->done[i]) continue;' is dropped, so the tree is announced to every member of the owed set rather than to the ones that reported. The frame reaches a system that was never part of this hand-over -- a shape no real new master has been watched to send to it, which is exactly what RULE C and ovmx-never-crashes-a-peer forbid, and after a departure it is addressed at a system that has LEFT.";;
        require_fail) hd_lines <<'EOF'
  *** and only the old master -- the one system that reported -- is told ***
EOF
                      ;;
        esac;;

    dlm-rm-open-answered-when-refused)
        case "$_f" in
        facility)     echo "an op-0x0e this node cannot adopt is NOT acknowledged (rd vms-ed5): the 82/15 is this node saying it will take the tree";;
        targets)      echo "kernel-core/vms_dlm_rm_fsm.c";;
        suites_red)   echo "test_dlm_remaster_arm";;
        isolation)    echo "isolated";;
        why)          echo "rm_h_open() stages the acknowledgement before testing whether the adoption engine opened anything, so a node with no delivery proc, no cluster identity of its own, or no free tree slot still tells the old master 'yes, I am your new master'. The old master then hands over a tree NOBODY holds: its holders' locks live on a node that has no record of them, and a departing master waits for an op-0x14 that can never come.";;
        require_fail) hd_lines <<'EOF'
  *** nothing is answered: the old master is not told this node will take a tree it cannot hold ***
  and it is counted
  the step is REFUSED
EOF
                      ;;
        esac;;

    dlm-rm-half-tree-left-adopted)
        case "$_f" in
        facility)     echo "a tree that cannot be adopted WHOLE is adopted NOT AT ALL (rd vms-ed5 / vms-14fd): a refused record gives the whole tree back to its old master";;
        targets)      echo "kernel-core/vms_dlm_rm_fsm.c";;
        suites_red)   echo "test_dlm_remaster_arm";;
        isolation)    echo "isolated";;
        why)          echo "rm_h_record() stops calling rm_abandon() when the engine refuses a record, so the tree stays open with the locks adopted SO FAR. This node then serves that tree as its master while missing locks a holder still believes it holds -- it will grant an incompatible mode over them, which is the one failure a lock manager must never have.";;
        require_fail) hd_lines <<'EOF'
  *** the WHOLE tree is given back to its old master ***
  no tree is open here any more
EOF
                      ;;
        esac;;

    dlm-rm-held-reported-though-unsent)
        case "$_f" in
        facility)     echo "a completion is reported only when its op-0x14s REALLY went out (rd vms-ed5): vms_lock_dlm_adopt_unreported() is the published gap";;
        targets)      echo "kernel-core/vms_dlm_rm_fsm.c";;
        suites_red)   echo "test_dlm_remaster_arm";;
        isolation)    echo "isolated";;
        why)          echo "rm_complete()'s 'if (sent != 0u)' guard on adopt_reported() is forced true, so a tree whose announcements ALL failed to transmit is still counted as reported. The executive then publishes a clean zero for the completions nobody was told about, and the one number a lab run reads to find a stranded old master goes silent.";;
        require_fail) hd_lines <<'EOF'
  *** and the completion is NOT reported: a frame that did not go out is not an announcement ***
  and reported as unreported
EOF
                      ;;
        esac;;

    dlm-0db-queue-read-from-modes)
        case "$_f" in
        facility)     echo "the holder record's QUEUE STATE (vms_dlm_rb_rec_modes, rd vms-0db): body[110] -- 01 granted, 00 converting, ff waiting -- is the ONLY cell that says which queue a lock is on; the modes never decide it (a granted, down-converted lock is (5,1) at 01)";;
        targets)      echo "kernel-core/vms_cluster_codec_dlm.c";;
        suites_red)   echo "test_dlm_rebuild";;
        isolation)    echo "isolated";;
        why)          echo "the decoder reads the queue off the modes instead of body[110] (equal modes => granted, else converting), so a real granted down-converted lock is read as converting and a real waiting record (5,0) as converting: the new master queues locks on the wrong queue.";;
        require_fail) hd_lines <<'EOF'
  and reads back WAITING, requested EX, granted 0
*** (5,1) at [110] 01 is GRANTED at CR: the modes never decide the queue ***
a body[110] naming no queue is REFUSED
a record whose body[110] names no queue is not taken
EOF
                      ;;
        esac;;

    dlm-0db-answer-ignores-body108)
        case "$_f" in
        facility)     echo "the 82/01 answer to a holder record (vms_dlm_rm_lock_answer_build, rd vms-0db): body[28] is 0x10 | the record's body[108] -- 0x14 for a converting or waiting record -- on all 5,694 real 0xfa answers";;
        targets)      echo "kernel-core/vms_cluster_codec_dlm.c";;
        suites_red)   echo "test_dlm_rebuild";;
        isolation)    echo "isolated";;
        why)          echo "the answer's body[28] is the grant record's constant 0x10 whatever the record's body[108] says, so a real VAX holder is answered 0x10 for a queued record it sent with 0x04.";;
        require_fail) hd_lines <<'EOF'
*** answered 0xfa, body[28] 0x14, its (body[30], body[31]) echoed ***
*** its answer: 0xfa, body[28] 0x14, body[30:32] echoed ***
EOF
                      ;;
        esac;;

    dlm-1b68-waiter-ended-at-departure)
        case "$_f" in
        facility)     echo "a WAITING or CONVERTING proxy the departed master ACKNOWLEDGED survives the departure for the rebuild (dlm_proxies_master_departed, rd vms-1b68)";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_dlm_rebuild";;
        isolation)    echo "isolated";;
        why)          echo "the departure sweep's survivor skip is disarmed, so a waiter the master queued is ended SS\$_UNSUPPORTED at the departure exactly as before rd vms-1b68, and the rebuild has nothing to re-send.";;
        require_fail) hd_lines <<'EOF'
  VAX3's 0xfa re-homes it, still converting
  one lock installed, on the waiting queue
  the tree is done and no waiter was ended
  the window's close grants nothing VAX3 masters
*** VAX1 left and the queued conversion is NOT ended ***
*** VAX1 left and the queued waiter is NOT ended ***
*** a survivor whose rebuild stopped ends SS$_UNSUPPORTED: no eternal wait ***
*** answered 0xfa, body[28] 0x14, its (body[30], body[31]) echoed ***
*** its record: (5,3), [110] 00, [108] 04, [28] CONVERT ***
*** our EX waiter is NOT granted before the survivors' records are in ***
*** still waiting, now at VAX3 ***
*** the window closes: our waiter, first in the queue, is GRANTED EX ***
*** then the waiter: op 0x08, (5,0), [110] ff, [108] 04 ***
VAX3's WAITING record is installed
this node masters RMT1 now; nothing is sent
  5d6: VAX3's 0xfa re-homes it, still waiting, nothing ended
  5d6: VAX3's WAITING record is installed in the regain window
  5d6: hung -- this node has not mastered RMT1 and its waiter is queued
  5d6: the regain window makes this node RMT1's master
*** 5d6: after regain it is re-sent CONVERTING: (5,3), [110] 00, [108] 04 ***
*** 5d6: our EX waiter is NOT granted before VAX3's record is in, though hung windows closed since the departure ***
*** 5d6: quorum lost -- the queued PR -> EX conversion is NOT ended and nothing is sent ***
*** 5d6: quorum lost at VAX1's departure -- the queued waiter is NOT ended (no SS$_UNSUPPORTED) ***
*** 5d6: the hang's beats and the transition's end leave it queued -- no out-of-window stop ***
*** 5d6: the regain window closes: our waiter, first in the queue, is GRANTED EX ***
*** 5d6: then the waiter is re-sent: op 0x08, (5,0), [110] ff, [108] 04 ***
EOF
                      ;;
        esac;;

    dlm-1b68-waiter-not-described)
        case "$_f" in
        facility)     echo "a waiter the master acknowledged is DESCRIBED in its holder's record (dlm_proxy_describable_locked, rd vms-0db: one record per LKB, granted, converting and waiting alike)";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_dlm_rebuild";;
        isolation)    echo "isolated";;
        why)          echo "a waiting proxy is never describable, so the hand-over and the rebuild skip it as before rd vms-0db: the new master never learns of it and it is ended when the rebuild ends.";;
        require_fail) hd_lines <<'EOF'
  VAX3's 0xfa re-homes it, still converting
  one lock installed, on the waiting queue
  the tree is done and no waiter was ended
  the window's close grants nothing VAX3 masters
*** answered 0xfa, body[28] 0x14, its (body[30], body[31]) echoed ***
*** its record: (5,3), [110] 00, [108] 04, [28] CONVERT ***
*** still waiting, now at VAX3 ***
*** the window closes: our waiter, first in the queue, is GRANTED EX ***
*** then the waiter: op 0x08, (5,0), [110] ff, [108] 04 ***
VAX3's WAITING record is installed
this node masters RMT1 now; nothing is sent
  5d6: VAX3's 0xfa re-homes it, still waiting, nothing ended
  5d6: VAX3's WAITING record is installed in the regain window
  5d6: the regain window makes this node RMT1's master
*** 5d6: after regain it is re-sent CONVERTING: (5,3), [110] 00, [108] 04 ***
*** 5d6: the regain window closes: our waiter, first in the queue, is GRANTED EX ***
*** 5d6: then the waiter is re-sent: op 0x08, (5,0), [110] ff, [108] 04 ***
EOF
                      ;;
        esac;;

    dlm-1b68-waiter-granted-before-settle)
        case "$_f" in
        facility)     echo "a waiter of ours promoted by a rebuild 0xf9 is decided only at the rebuild window's close, with every survivor's record in (dlm_promote_proxy_locked, rd vms-1b68)";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_dlm_rebuild";;
        isolation)    echo "isolated";;
        why)          echo "the promotion grants at once, before the other survivors' records are installed: a waiter can be granted over a lock a later record names.";;
        require_fail) hd_lines <<'EOF'
*** our EX waiter is NOT granted before the survivors' records are in ***
*** 5d6: our EX waiter is NOT granted before VAX3's record is in, though hung windows closed since the departure ***
EOF
                      ;;
        esac;;

    dlm-1b68-survivor-never-ended)
        case "$_f" in
        facility)     echo "no eternal wait (rm_rb_end_unsent, rd vms-1b68): a survivor whose rebuild record was not answered -- stopped, out of window, no rebuild possible -- is ended SS\$_UNSUPPORTED";;
        targets)      echo "kernel-core/vms_dlm_rm_fsm.c";;
        suites_red)   echo "test_dlm_rebuild";;
        isolation)    echo "isolated";;
        why)          echo "the rebuild's end never ends the survivors it did not carry: a waiter whose tree's rebuild stopped waits for ever on a master that left.";;
        require_fail) hd_lines <<'EOF'
  ...and so does one no rebuild can carry at all
*** a survivor whose rebuild stopped ends SS$_UNSUPPORTED: no eternal wait ***
EOF
                      ;;
        esac;;

    dlm-5d6-rebuild-runs-in-quorum-hang)
        case "$_f" in
        facility)     echo "while quorum is lost and no rebuild window is open the failover rebuild is not taken up, so a survivor's queued waiter/converter rides out the hang (vms_dlm_rm_rb_kick rb_quorum_hang, rd vms-5d6)";;
        targets)      echo "kernel-core/vms_dlm_rm_fsm.c";;
        suites_red)   echo "test_dlm_rebuild";;
        isolation)    echo "isolated";;
        why)          echo "the kick ignores the hang: the departure takes the tree up outside any window, stops it, and ends the queued \$ENQWs SS\$_UNSUPPORTED with no op-0x08 sent -- the lab1b68 failure.";;
        require_fail) hd_lines <<'EOF'
*** 5d6: quorum lost at VAX1's departure -- the queued waiter is NOT ended (no SS$_UNSUPPORTED) ***
  5d6: no tree is taken up while the hang lasts: nothing sent, nothing stopped
*** 5d6: the hang's beats and the transition's end leave it queued -- no out-of-window stop ***
  5d6: quorum regained; the regain transition's window sends the granted ROOT first
*** 5d6: then the waiter is re-sent: op 0x08, (5,0), [110] ff, [108] 04 ***
  5d6: VAX3's 0xfa re-homes it, still waiting, nothing ended
*** 5d6: quorum lost -- the queued PR -> EX conversion is NOT ended and nothing is sent ***
*** 5d6: after regain it is re-sent CONVERTING: (5,3), [110] 00, [108] 04 ***
  5d6: hung -- this node has not mastered RMT1 and its waiter is queued
*** 5d6: our EX waiter is NOT granted before VAX3's record is in, though hung windows closed since the departure ***
  5d6: VAX3's WAITING record is installed in the regain window
EOF
                      ;;
        esac;;

    dlm-5d6-hold-lifted-in-quorum-hang)
        case "$_f" in
        facility)     echo "a rebuild window that closes while quorum is lost keeps the rebuild hold, so a waiter this node masters only in the regain window is decided at that window's close (vms_lock_dlm_rebuild_settle, rd vms-5d6)";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_dlm_rebuild";;
        isolation)    echo "isolated";;
        why)          echo "a hung settle lifts the hold, so the regain window's promotion grants our waiter before the other survivors' records are installed.";;
        require_fail) hd_lines <<'EOF'
*** 5d6: our EX waiter is NOT granted before VAX3's record is in, though hung windows closed since the departure ***
EOF
                      ;;
        esac;;

    dlm-1b68-survivor-block-dropped)
        case "$_f" in
        facility)     echo "the requester FSM keeps a QUEUED request's block when its master leaves and the engine preserves the proxy (dq_survives, rd vms-1b68), so the next master's grant still finds it";;
        targets)      echo "kernel-core/vms_dlm_scs_fsm.c";;
        suites_red)   echo "test_dlm_requester";;
        isolation)    echo "isolated";;
        why)          echo "every request at a departed master is failed PATHLOST, survivors included: the engine keeps the proxy for the rebuild but its \$ENQW is ended under it.";;
        require_fail) hd_lines <<'EOF'
  ...at the new master
  an engine-ended survivor's block is dropped, once
  the new master's 0xfa re-points it
*** the survivor's block is KEPT and its waiter not failed ***
EOF
                      ;;
        esac;;

    dlm-b4d-adopted-tree-dir-untold)
        case "$_f" in
        facility)     echo "a tree this node mastered by REMASTER hand-over records the directory the vector names for it, so the op-0x04 removal goes there when its last lock goes (vms_lock.c dlm_adopt_note_directory, rd vms-b4d)";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_dlm_stale_directory";;
        isolation)    echo "isolated";;
        why)          echo "the adopted root's dir_told_csid is never set, so its release posts no removal: the directory keeps naming this node and redirects the old master's next \$ENQ here -- the lab1b68 wire-1610 two-master sequence.";;
        require_fail) hd_lines <<'EOF'
b4d: the last lock going posts exactly one directory removal
b4d: its removal goes to the old master, the directory it named
b4d: step 2, VAX2's directory no longer names OVMXE
b4d: step 3, VAX2 answers VAX1 you-master-it, not a redirect to OVMXE
EOF
                      ;;
        esac;;

    dlm-b4d-undirected-answers-you)
        case "$_f" in
        facility)     echo "a node the lock directory weight vector does NOT direct a name to never answers a request for it 'you master it' from no entry (vms_dlm_dir_lookup_directed, rd vms-b4d)";;
        targets)      echo "kernel-core/vms_dlm_dir.c";;
        suites_red)   echo "test_dlm_stale_directory";;
        isolation)    echo "isolated";;
        why)          echo "the vector's answer is ignored, so an op-0x01 redirected here by a stale directory entry is answered 0xf9 from an empty table and recorded: the requester becomes a second master.";;
        require_fail) hd_lines <<'EOF'
b4d: an undirected name with no entry is never answered you-master-it
b4d: an undirected name with no entry is not answered at all
b4d: nothing is recorded for an undirected name
b4d: the refusal is counted (undirected_refused)
b4d: answered_you stays 0 for the undirected request
b4d: an undirected entry naming the requester is not answered
b4d: step 3', a redirected op-0x01 at OVMXE is not answered you-master-it
EOF
                      ;;
        esac;;

    dlm-966e-at-requester-refused)
        case "$_f" in
        facility)     echo "a lookup the vector directs at the REQUESTER itself, for a name this node's table names the requester master of, is answered 0xf9 from the entry (vms_dlm_dir_lookup_directed VMS_DLM_DIR_AT_REQUESTER, rd vms-966e)";;
        targets)      echo "kernel-core/vms_dlm_dir.c";;
        suites_red)   echo "test_dlm_transition_enq";;
        isolation)    echo "isolated";;
        why)          echo "the shipped state the cluster demo caught: VAXC's op-0x01 at barrier step 0x0a, sent under the vector the running join replaced for a lock this node had told it 'you master it', is refused as undirected and never answered, and VAXC hangs in STARTUP before Username: (cap-966e r3 4821, r5 3859).";;
        require_fail) hd_lines <<'EOF'
*** r3 (A,B,C), OVMXB: VAXC's op-0x01 at step 0x0a is ANSWERED you-master-it from the entry naming it -- the demo got no answer ***
*** r5 (C,A,B), OVMXA: VAXC's op-0x01 at step 0x0a is ANSWERED you-master-it from the entry naming it -- the demo got no answer ***
*** r10 (C,A,B), OVMXA: VAXC's op-0x01 at step 0x0a, its directory now OVMXB, is ANSWERED you-master-it from the entry naming it -- the demo, on the PR #2023 fix, got no answer ***
it is counted as the requester's-own-directory answer
and not as a refusal
EOF
                      ;;
        esac;;

    dlm-966e-elsewhere-refused)
        case "$_f" in
        facility)     echo "a lookup the vector directs at a THIRD member, for a name this node's table names the requester master of, is answered 0xf9 from the entry (vms_dlm_dir_lookup_directed VMS_DLM_DIR_ELSEWHERE, rd vms-966e r10)";;
        targets)      echo "kernel-core/vms_dlm_dir.c";;
        suites_red)   echo "test_dlm_transition_enq";;
        isolation)    echo "isolated";;
        why)          echo "the state ae84d1fc6 shipped: the PR #2023 answer covered only a vector naming the requester; VAXC's step-0x0a re-send of a lookup in flight when its transition began, for a name the new vector directs at OVMXB, is refused and never answered, and VAXC hangs in STARTUP before Username: (cap-966e r10 4179).";;
        require_fail) hd_lines <<'EOF'
*** r10 (C,A,B), OVMXA: VAXC's op-0x01 at step 0x0a, its directory now OVMXB, is ANSWERED you-master-it from the entry naming it -- the demo, on the PR #2023 fix, got no answer ***
it is counted as the requester's-own-directory answer
and not as a refusal
EOF
                      ;;
        esac;;

    dlm-966e-elsewhere-refused-fuzz)
        case "$_f" in
        facility)     echo "the op-0x01 directory fuzz holds that an entry naming the requester answers 0xf9 whether the vector names the requester or a third member (fuzz_dlm_dir_directed, rd vms-966e r10)";;
        targets)      echo "kernel-core/vms_dlm_dir.c";;
        suites_red)   echo "fuzz_dlm_dir_directed";;
        isolation)    echo "isolated";;
        why)          echo "the same mutation as dlm-966e-elsewhere-refused, observed by the fuzz: a third-member lookup with an entry naming the requester is refused.";;
        require_fail) hd_lines <<'EOF'
fuzz-966e-r10: an entry naming the requester is answered you-master-it when the vector names a THIRD member
fuzz-966e: at the requester, you-master-it comes ONLY from an entry naming it
EOF
                      ;;
        esac;;

    dlm-b4d-undirected-answers-you-fuzz)
        case "$_f" in
        facility)     echo "the op-0x01 directory fuzz holds the undirected-never-0xf9 property over random bodies and table state (fuzz_dlm_dir_directed, rd vms-b4d)";;
        targets)      echo "kernel-core/vms_dlm_dir.c";;
        suites_red)   echo "fuzz_dlm_dir_directed";;
        isolation)    echo "isolated";;
        why)          echo "the same mutation as dlm-b4d-undirected-answers-you, observed by the fuzz: undirected names with no entry are answered 0xf9 and recorded.";;
        require_fail) hd_lines <<'EOF'
fuzz-b4d: an undirected name with no entry is never answered you-master-it
fuzz-b4d: an undirected lookup records nothing
fuzz-966e: at the requester, you-master-it comes ONLY from an entry naming it
fuzz-966e: an at-requester lookup records nothing
EOF
                      ;;
        esac;;

    dlm-rebuild-0xf9-not-adopted)
        case "$_f" in
        facility)     echo "the failover rebuild's 0xf9 (rd vms-874f): the directory told THIS node it now masters a tree whose master LEFT, and the table adopts it through the adoption engine -- whose close turns every proxy of ours in it into a local lock -- and records the authority under which survivors' records are then installed";;
        targets)      echo "kernel-core/vms_dlm_rm_fsm.c";;
        suites_red)   echo "test_dlm_rebuild";;
        isolation)    echo "isolated";;
        why)          echo "vms_dlm_rm_rb_answer()'s 0xf9 branch is disarmed, so a 0xf9 is read as a refused record: the tree stops, this node never becomes its master, its own locks stay proxies naming a master that has left, and the other survivor's records have nowhere to be installed. The tree is mastered nowhere: RA1b's RMT1 with OVMX as VAX2.";;
        require_fail) hd_lines <<'EOF'
  OVMXE now masters DEPT
  *** its 0xfa equals VAX2's real one: the echo, body[28]=0x10, the tail ***
  and nothing new installed
  body[20:24]: a handle THIS engine minted
  every proxy of ours in the tree is a LOCAL lock now -- nothing left naming VAX1
  the engine says so
*** THIS node now masters RMT1, through the adoption engine ***
*** an EX record over the PR this node holds is NOT installed: never a second incompatible grant ***
*** four of VAX3's locks exist here now, as master-side locks held for VAX3 ***
*** it equals VAX2's REAL 0xfa on every named cell: 82/01, VAX3's lkid echoed, body[28]=0x10, 0xfa, and RMLVB-0123456789 at sequence 1 read back off the RSB the record wrote ***
VAX3's real ROOT record is installed and answered
VAX3's real SUB record is installed under its root and answered
a ROOT from a system that is no member is REFUSED
a retransmitted ROOT is answered again...
*** a HIGHER sequence replaces the RSB's (3 of 3 real answers return the incoming pair then) ***
*** and the op-0x02 VAX2 receives carries it at body[36:52] with its sequence at body[52:56], as 41 of 42 real deferred grants carry the block their master's last grant did ***
*** its 0xfa returns the RSB's pair at 2, not the record's 1 (RA1b frame 7400: own 2, incoming 1, answer 2) ***
*** the 82/01 grant returns RMLVB-0123456789 at 1 ***
*** the grant reads RMLVB-0123456789 at sequence 1 off the RSB OVMXE adopted -- its own lock's pair, not the zero block at 0 VAX2's SDA showed (lab874f, rd vms-427) ***
VAX2's EX is now granted (lab874f D3)
VAX2's EX on DEPT waits while OVMXE holds CR (lab874f D2)
VAX2's PR on DEPT is granted at once beside OVMXE's CR
VAX2's real 0xf9 (frame 5324): OVMXE now masters DEPT
VAX3's real ROOT record (RMLVB at 1) is installed
a record carrying the same block at 2 is installed
the op-0x02 deferred grant builds
told 0xf9 with its own pair at 2
EOF
                      ;;
        esac;;

    dlm-rebuild-record-sent-as-op12)
        case "$_f" in
        facility)     echo "the failover rebuild record's OPCODE (rd vms-874f): a survivor describes its lock in a departed master's tree with op 0x08 (888 of 888 real records), never with the remaster hand-over's op 0x12";;
        targets)      echo "kernel-core/vms_dlm_rm_fsm.c";;
        suites_red)   echo "test_dlm_rebuild";;
        isolation)    echo "isolated";;
        why)          echo "rm_rb_pump() builds its record with the op-0x12 builder: every cell is right but the opcode, so a real VAX directory receives a remaster record for a hand-over nobody opened instead of the failover rebuild record, and the survivor's locks die with the master exactly as before rd vms-874f.";;
        require_fail) hd_lines <<'EOF'
  a SUB record, body[36:40] our own root lkid
  a cat-0x02 op-0x08
  a cat-0x02 op-0x08 ROOT for our DEPT lock, to the directory VAX2
*** EVERY NAMED CELL equals VAX2's real ROOT record: PID 0x20400217, own lkid, PR/PR, no parent, identity, tail, the tree hash ***
*** EVERY NAMED CELL equals VAX3's real ROOT record: PID 0x20600216, own lkid, CR/CR, no parent, the identity, body[110] and the tail, the tree hash ***
*** EVERY NAMED CELL equals VAX3's real SUB record (PID, CW/CW, the parent pair, identity, tail) ***
the ROOT goes to VAX2 carrying RMLVB-0123456789 at 1 (lab874f frame 5322)
*** then the waiter: op 0x08, (5,0), [110] ff, [108] 04 ***
*** 5d6: after regain it is re-sent CONVERTING: (5,3), [110] 00, [108] 04 ***
*** 5d6: then the waiter is re-sent: op 0x08, (5,0), [110] ff, [108] 04 ***
EOF
                      ;;
        esac;;

    dlm-rebuild-install-ignores-compat)
        case "$_f" in
        facility)     echo "the new master's install of a survivor's rebuild record (vms_lock_dlm_rebuild_lock(), rd vms-874f): a lock no longer COMPATIBLE with what the resource holds here is not installed and not answered";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_dlm_rebuild";;
        isolation)    echo "isolated";;
        why)          echo "the compatibility check is short-circuited, so a survivor's EX record is installed over the PR this node already holds and answered 0xfa: two incompatible grants on one resource, the rd vms-5cd double grant, reached through the rebuild.";;
        require_fail) hd_lines <<'EOF'
  nothing was installed by any of them
*** an EX record over the PR this node holds is NOT installed: never a second incompatible grant ***
EOF
                      ;;
        esac;;

    dlm-rebuild-sent-outside-the-step)
        case "$_f" in
        facility)     echo "the failover rebuild's PHASE (rd vms-bcb, vms-2fa): an op-0x08 record goes on the wire only while the rebuild window is open -- after the barrier release R and before this node's next barrier frame (1,965 of 1,965 real records); outside it the tree is stopped, counted";;
        targets)      echo "kernel-core/vms_dlm_rm_fsm.c";;
        suites_red)   echo "test_dlm_rebuild";;
        isolation)    echo "isolated";;
        why)          echo "rm_rb_in_window() always says open, so the survivor sends its ROOT record at the transition's end, after the barrier's twelfth release -- the frame (lab33a pcap 7801) on which a real OpenVMS VAX V7.3 bugchecked LOCKMGRERR -- and a SUB after a late answer, once the window has shut.";;
        require_fail) hd_lines <<'EOF'
*** NO op-0x08 goes to VAX2 after the barrier (the old sender's frame 7801 bugchecked it) ***
  nothing counted as sent
  the tree is stopped for the step it missed, counted
  in the stopped total
*** the directory-holder sends none outside the step either ***
  counted
*** the SUB it would release is NOT sent: the window is shut ***
  the tree stopped, counted
EOF
                      ;;
        esac;;

    dlm-rebuild-window-opens-early)
        case "$_f" in
        facility)     echo "the rebuild window's RELEASE (rd vms-2fa): R = 5 only when this node's own LOCKDIRWT is non-zero, else 6 (588 of 588 weight-0 records after release 6)";;
        targets)      echo "kernel-core/vms_dlm_rm_fsm.c";;
        suites_red)   echo "test_dlm_rebuild";;
        isolation)    echo "isolated";;
        why)          echo "vms_dlm_rb_release_step() answers 5 for every node, so a weight-0 survivor -- lab33a's OVMXE, arm 3b's VAX3 -- sends its op-0x08 after release 5, a step before any real weight-0 sender does.";;
        require_fail) hd_lines <<'EOF'
  and nothing was re-sent
  counted
  in the stopped total
  still one
  the tree stopped, counted
  the window is shut
*** at RECNXINTERVAL the tree is stopped ***
*** release 5: no record yet (an EARLY record is outside every real one) ***
*** the SUB it would release is NOT sent: the window is shut ***
R for a weight-0 node is 6 (588 of 588 real records)
release 6: one record out
release 6: the ROOT goes
the late 0xfa re-homes the root
EOF
                      ;;
        esac;;

    dlm-rebuild-records-wait-past-release)
        case "$_f" in
        facility)     echo "the records go out ON release R (rd vms-2fa): the barrier holds its next frame only on records already on the wire, so a record not sent at R is sent never -- or, as lab33a's was, after the barrier";;
        targets)      echo "kernel-core/vms_dlm_rm_fsm.c";;
        suites_red)   echo "test_dlm_rebuild";;
        isolation)    echo "isolated";;
        why)          echo "vms_dlm_rm_rb_barrier_released() opens the window and takes up no tree, so nothing is outstanding, the barrier does not hold, release R+1 shuts the window and the tree is stopped at the transition's end: the survivor's lock dies with the master, exactly lab33a's DEPT.";;
        require_fail) hd_lines <<'EOF'
  OVMXE now masters DEPT
  a cat-0x02 op-0x08 ROOT for our DEPT lock, to the directory VAX2
  and no tree was stopped for the step
  and nothing more went out through release 12
  and nothing was re-sent
  and release 6 is just another release to it
  counted
  in the stopped total
  nor at the transition's end
  still one
  the tree stopped, counted
*** ONE record unanswered: what the barrier holds step 7 on ***
*** at RECNXINTERVAL the tree is stopped ***
*** release 6: the ROOT goes out NOW (arm 3b frame 22), not at the transition's end (lab33a frame 7801) ***
*** the SUB it would release is NOT sent: the window is shut ***
*** weighted: the ROOT goes out on release 5 (arm 2, 796 of 796) ***
VAX2's 0xf9 (frame 23) is the answer
release 6: one record out
release 6: the ROOT goes
the late 0xfa re-homes the root
  5d6: VAX3's 0xfa re-homes it, still waiting, nothing ended
  5d6: VAX3's WAITING record is installed in the regain window
  5d6: quorum regained; the regain transition's window sends the granted ROOT first
  5d6: the regain window makes this node RMT1's master
*** 5d6: after regain it is re-sent CONVERTING: (5,3), [110] 00, [108] 04 ***
*** 5d6: then the waiter is re-sent: op 0x08, (5,0), [110] ff, [108] 04 ***
EOF
                      ;;
        esac;;

    barrier-step-not-held-for-own-rebuild)
        case "$_f" in
        facility)     echo "the participant's HELD step (rd vms-2fa): with its own op-0x08 records unanswered after release R, step report R+1 waits (arm 3b frames 21-24; 1,965 of 1,965 real records answered before the sender's next barrier frame)";;
        targets)      echo "kernel-core/vms_cnxman_barrier_fsm.c";;
        suites_red)   echo "test_cnxman_barrier";;
        isolation)    echo "isolated";;
        why)          echo "barrier_h_release() never holds: step R+1 goes out while this node's rebuild records are still on the wire, so the coordinator can release R+1 -- the step after which no real record is ever sent or answered.";;
        require_fail) hd_lines <<'EOF'
*** R=5: release 5, a record out -- step 6 is NOT sent ***
*** R=6: release 6, a record out -- step 7 is NOT sent ***
  the hold is counted
  step R+1 is held
  the watchdog does not send it while unanswered
  nor does a retry
  counted
three records out: step 7 held
EOF
                      ;;
        esac;;

    coord-release-not-held-for-own-rebuild)
        case "$_f" in
        facility)     echo "the coordinator's HELD release (rd vms-2fa): with its own op-0x08 records unanswered after release R, release R+1 waits even once every member reported R+1 (arm 1: VAX3 the coordinator, 281 records after release 6, then 7)";;
        targets)      echo "kernel-core/vms_cnxman_coord_fsm.c";;
        suites_red)   echo "test_cnxman_coord";;
        isolation)    echo "isolated";;
        why)          echo "coord_rebuild_outstanding() stops counting the lock manager's own records, so the coordinator releases R+1 to everybody while its records are still unanswered.";;
        require_fail) hd_lines <<'EOF'
*** R=5: everybody reported 6, but release 6 is HELD for our records ***
*** R=6: everybody reported 7, but release 7 is HELD for our records ***
  the hold is counted
  neither the beat nor a retry releases it while one is unanswered
EOF
                      ;;
        esac;;

    dlm-rebuild-record-drops-the-granted-valblk)
        case "$_f" in
        facility)     echo "a holder keeps the value block AND sequence its master last GRANTED a lock (rd vms-8159), so a survivor's op-0x08 failover record carries them at body[88:108] after that master leaves, as RA1b's VAX2 and VAX3 RMT1 records do (RMLVB-0123456789 at 1)";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_dlm_rebuild";;
        isolation)    echo "isolated";;
        why)          echo "dlm_xnode_grant_apply() stops recording the grant's sequence, so the proxy holds no pair and the ROOT record goes out with twenty zeros -- the pre-vms-8159 sender. A VAX new master then rebuilds the RSB with no value block although every survivor held a valid one.";;
        require_fail) hd_lines <<'EOF'
*** body[88:108] equals VAX3's real ROOT record: the block VAX1 last GRANTED this lock, RMLVB-0123456789, at its sequence 1 -- read off the proxy LKB after the master left (rd vms-8159) ***
*** body[88:108] equals VAX2's real ROOT record: RMLVB-0123456789 at 1, the pair VAX1 granted (rd vms-8159) ***
*** the record carries the GRANT's block and sequence ***
  a later grant is the master's word again
*** and the op-0x02 VAX2 receives carries it at body[36:52] with its sequence at body[52:56], as 41 of 42 real deferred grants carry the block their master's last grant did ***
*** its 0xfa returns the RSB's pair at 2, not the record's 1 (RA1b frame 7400: own 2, incoming 1, answer 2) ***
*** the 82/01 grant returns RMLVB-0123456789 at 1 ***
*** the grant reads RMLVB-0123456789 at sequence 1 off the RSB OVMXE adopted -- its own lock's pair, not the zero block at 0 VAX2's SDA showed (lab874f, rd vms-427) ***
the ROOT goes to VAX2 carrying RMLVB-0123456789 at 1 (lab874f frame 5322)
EOF
                      ;;
        esac;;

    dlm-f9-promotion-drops-the-valblk)
        case "$_f" in
        facility)     echo "a holder told 0xf9 for a tree whose master LEFT installs its own lock's value block and sequence (the pair its master last granted, rd vms-8159) onto the RSB it now masters, so the next grant to a remote requester carries it (rd vms-427; vms-2fa arm 1's SDA)";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_dlm_rebuild";;
        isolation)    echo "isolated";;
        why)          echo "dlm_adopt_promote_lkid() stops seeding the RSB from the promoted proxy's pair: the RSB keeps zeros, and VAX2's EX on DEPT is granted with a zero block at sequence 0 -- exactly what VAX2's SDA showed in lab874f. RA1b frame 7400's case reddens with it: with nothing of its own on the RSB, the 0xf9 holder answers with the survivor's older pair.";;
        require_fail) hd_lines <<'EOF'
*** the grant reads RMLVB-0123456789 at sequence 1 off the RSB OVMXE adopted -- its own lock's pair, not the zero block at 0 VAX2's SDA showed (lab874f, rd vms-427) ***
*** and the op-0x02 VAX2 receives carries it at body[36:52] with its sequence at body[52:56], as 41 of 42 real deferred grants carry the block their master's last grant did ***
*** the 82/01 grant returns RMLVB-0123456789 at 1 ***
*** its 0xfa returns the RSB's pair at 2, not the record's 1 (RA1b frame 7400: own 2, incoming 1, answer 2) ***
EOF
                      ;;
        esac;;

    dlm-rebuild-record-overwrites-a-later-pair)
        case "$_f" in
        facility)     echo "a survivor's op-0x08 record does not overwrite a LATER value-block pair already on the RSB the new master holds (rd vms-427; RA1b frame 7400: own seq 2, incoming 1, the 0xfa returns 2)";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_dlm_rebuild";;
        isolation)    echo "isolated";;
        why)          echo "dlm_rsb_take_rebuild_pair_locked() stops comparing sequences, so a survivor's OLDER pair replaces the 0xf9 holder's newer one and every later grant hands out a stale block.";;
        require_fail) hd_lines <<'EOF'
*** its 0xfa returns the RSB's pair at 2, not the record's 1 (RA1b frame 7400: own 2, incoming 1, answer 2) ***
EOF
                      ;;
        esac;;

    grant-notify-drops-the-valblk)
        case "$_f" in
        facility)     echo "the deferred grant (op 0x02) carries the master RSB's value block at body[36:52] and its sequence at body[52:56] (rd vms-427: 41 of 42 real deferred grants carry the block their master's last grant did, none zero where it had one)";;
        targets)      echo "kernel-core/vms_cluster_codec_dlm.c";;
        suites_red)   echo "test_codec_dlm";;
        isolation)    echo "isolated to the codec's own suite, where the cell is asserted byte-exact against a REAL master's deferred grant (fixture dlm-grant-notify-c); test_dlm_rebuild asserts the same property on this node's own lab874f grant, so that suite reddens too and the driver is not asked to score it";;
        why)          echo "vms_dlm_grant_notify_build() stops writing the block: VAX2's queued EX is granted by an op-0x02 with twenty zeros where a real master puts the resource's block, which is the zero block VAX2's SDA showed in lab874f.";;
        require_fail) hd_lines <<'EOF'
*** body[36:56], the resource's VALUE BLOCK and its SEQUENCE, byte-exact -- the zeros of a resource with none, or the block a real master carried (rd vms-427) ***
EOF
                      ;;
        esac;;

    dlm-rebuild-record-stale-seq-after-own-write)
        case "$_f" in
        facility)     echo "a holder's own value-block WRITE (an op-0x06 down-conversion) replaces the granted block, so the granted sequence stops describing it and the failover record carries no block (rd vms-8159; the sequence a write advances to is rd vms-85c1)";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_dlm_rebuild";;
        isolation)    echo "isolated";;
        why)          echo "convert_proxy_request() stops clearing the pair on a write, so the record relays this node's NEW bytes beside the master's OLD sequence -- a block the new master would install as if the master had granted it at that sequence.";;
        require_fail) hd_lines <<'EOF'
*** after this node's own WRITE the record carries NO block: the granted sequence no longer describes the bytes, and the sequence a write advances to is rd vms-85c1's -- never a stale sequence beside new bytes ***
EOF
                      ;;
        esac;;

    dlm-rm-role-claimed-without-an-adoption)
        case "$_f" in
        facility)     echo "the op-0x0f answer's NEW MASTER role is read off this node's own open adoption (rd vms-ed5 / vms-cab), never off the frame";;
        targets)      echo "kernel-core/vms_dlm_rm_fsm.c";;
        suites_red)   echo "test_dlm_remaster_arm";;
        isolation)    echo "isolated";;
        why)          echo "rm_h_role() answers as the NEW MASTER unconditionally, so a plain member clears body[28:32] in its 82/15. The remastering node is told a second system took the role its real new master has, which is the 3-node rule rd vms-cab's held-out captures established and the 2-node ones hid (memory heldout-proof-must-vary-topology).";;
        require_fail) hd_lines <<'EOF'
  *** body[28:32] is KEPT: this node is not the new master and does not claim to be ***
  no new-master role was asserted
  *** EVERY NAMED CELL equals VAX3's real ROOT record: PID, lock id, modes, no parent, identity, name, the value block RMLVB-0123456789 at sequence 1, the tree's hash ***
  *** EVERY NAMED CELL equals VAX3's real S2 record -- including body[40:44], the parent's NEW-master handle, which existed only once VAX2's answer came back ***
  *** and it is the op-0x13, to the new master ***
  *** it equals VAX3's real op-0x13 on every named cell: the identity, the name, the hash, the HOLDER role byte body[28]=0, body[40:44]=0, and no transaction ***
  *** nothing re-homed and NO op-0x13: telling the new master this node holds less than it does is the stale-handle crash (rd vms-3ac) ***
  *** the proxy's master handle is REPLACED with the one VAX2 minted (0x020004cc) ***
  *** to the NEW master the op-0x0f named, not to the old master that sent the op-0x11 ***
*** the NEW MASTER's real op-0x14 is answered ***
  *** byte-for-byte VAX3's real 82/15 outside the envelope body[0:4] ***
  *** the slot waits, ENDED, for the new master's op-0x14 (lab33a: freeing it here left VAX2's 0x14 unanswered) ***
  counted: 1 acked
  one 82/15 staged
  ...1 end-of-records
  ...2 answered and re-homed
  ...from VAX1's
  ...in the plain-member role: body[28:32] KEPT
  ONE frame goes out
  ONE record goes out
  VAX2's real 82/01 for S2 is consumed
  VAX2's real 82/01 for the root is consumed
  a non-grant answer to our record is consumed
  a refused send stops the hand-over, counted
  a repeated op-0x11 mid-hand-over sends nothing more
  after VAX1's op-0x0f armed it: HANDLED through the engine
  an answer the engine cannot apply stops the hand-over
  an op-0x0f naming a non-member new master does not arm
  and the end-of-records goes out
  and the new master's own parser reads it as a step
  and the next record goes out
  counted: 2 records
  from another member: REFUSED
  it is a cat-0x02 op-0x12
  it is a cat-0x02 op-0x13
  the engine was asked for locks still naming VAX1
  the hand-over is ARMED
  the new master left: the hand-over is dropped
  to the new master
  the op-0x13, to the new master
EOF
                      ;;
        esac;;

    dlm-adopt-parent-not-verified)
        case "$_f" in
        facility)     echo "the remaster adoption's refusal to let an op-0x12 record choose which lock its sub-resource hangs under (rd vms-14fd: body[40:44] names a handle THIS engine minted, so it is LOOKED UP and checked against the adoption and the holder, never trusted)";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_dlm_adopt";;
        isolation)    echo "isolated";;
        why)          echo "dlm_adopt_parent_res()'s two lineage checks -- 'plock->adopt_gen != gen' (the parent must be a lock THIS adoption installed) and 'plock->req_csid != r->holder_csid' (it must be held for the SAME holder) -- are disarmed, leaving only the proxy and null-resource checks. Any lock id in the database is then an acceptable parent: a record can hang its sub-resource under another holder's lock, or under a LOCAL lock of this node, and the tree the engine builds is not the tree the holder holds.";;
        require_fail) hd_lines <<'EOF'
N6 a sub naming ANOTHER holder's parent is refused
N7 a sub naming a LOCAL lock as its parent is refused
N8 installed two locks, not three
every refusal above was COUNTED
EOF
                      ;;
        esac;;

    dlm-adopt-abort-leaves-mastery)
        case "$_f" in
        facility)     echo "an abandoned adoption gives the tree's mastery BACK (rd vms-14fd): a node that has just released the locks it adopted may not go on claiming to master the tree";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_dlm_adopt";;
        isolation)    echo "isolated";;
        why)          echo "vms_lock_dlm_adopt_abort()'s 'root->master_csid = prev;' restore is dropped. The release half still runs -- every lock the adoption installed really goes -- but the root resource block keeps naming THIS node as the tree's master. The executive then asserts mastery of a tree it holds nothing in, which is exactly the fabricated-mastery shape that made a real VAX install OVMX as master of resources it did not master. Since rd vms-3ea an IDLE root forgets its master in resource_release anyway, so the defect shows only on a root still referenced after the undo (test_dlm_adopt 8b: a preserved sub-resource holds it).";;
        require_fail) hd_lines <<'EOF'
*** a still-referenced root's mastery went back where it was ***
*** and this node does not claim a tree it holds nothing in ***
EOF
                      ;;
        esac;;

    dlm-adopt-unreported-not-counted)
        case "$_f" in
        facility)     echo "the COUNT of adoptions this node completed but nobody was told about -- completed minus reported (rd vms-14fd, re-derived by rd vms-ed5: the gap is published as a number rather than left silent, whether it is the whole of \`completed\` or none of it)";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_dlm_adopt";;
        isolation)    echo "isolated";;
        why)          echo "vms_lock_dlm_adopt_unreported()'s 'completed minus reports' subtraction is replaced by a flat 0. Every adoption still completes and the wire arm still reports whatever it really reported -- only the tripwire that says how many completions NOBODY was told about goes silent, so an executive that adopted a hundred trees and announced none of them reports a clean zero. A gap nobody counts is a gap nobody closes.";;
        require_fail) hd_lines <<'EOF'
and ONE adoption went unreported to the old master -- body[20:24] and body[28:40] of the op-0x14 are not grounded, so no frame is sent
the gap is exactly 'all of them', stated as a number
an abandoned adoption owes the old master nothing
EOF
                      ;;
        esac;;

    dlm-adopt-lvb-zeroes-the-block)
        case "$_f" in
        facility)     echo "the value block an adopted resource already holds is LEFT ALONE by a record that carries none (rd vms-14fd / vms-a3d: sixteen zeros presented as an LVB is the placeholder INV-6 forbids)";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_dlm_adopt";;
        isolation)    echo "isolated";;
        why)          echo "dlm_adopt_link_lkb()'s 'if (r->valblk_present)' guard on the resource-block write is forced true, so EVERY adopted record writes its block -- and a record that carried none writes sixteen zeros over the real value another holder's record just installed. The locks are all still built and the tree is still held; only the data is destroyed.";;
        require_fail) hd_lines <<'EOF'
the resource still holds the real block
EOF
                      ;;
        esac;;

    dlm-convert-by-name)
        case "$_f" in
        facility)     echo "a cross-node CONVERT names a LOCK, not a NAME (rd vms-14fd): it is served against the lock the handle names, on that lock's own resource block, parent and all";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_dlm_adopt";;
        isolation)    echo "isolated";;
        why)          echo "dlm_master_op_to_xnode() collapses VMS_DLM_MREQ_CONVERT back onto VMS_DLM_OP_ENQ, the pre-vms-14fd behaviour, so an inbound op-0x07 runs the by-NAME enqueue path. For a SUB-RESOURCE lock -- which is what every remastered tree is full of -- that path resolves the name at the TOP of the tree, finds no such root resource, and mints a SECOND lock on a second, root-level resource of the sub's name: the holder ends up with two handles for one lock, its conversion never happens, and on a down-convert the system queued behind the real lock is never granted.";;
        require_fail) hd_lines <<'EOF'
the handle does not change
$GETLKI agrees: S2 is held at EX
NEGATIVE CONTROL: the convert created no root-level S2
a DOWN-convert really lowers the granted mode
and keeps the same handle
holder 1 takes EX
holder 2 is queued
and the master names the holder blocking it
EOF
                      ;;
        esac;;

    dlm-departed-holder-locks-kept)
        case "$_f" in
        facility)     echo "THE EVACUATION TAKEOVER (vms_lock.c vms_lock_dlm_member_departed, rd vms-4d3 / vms-1e58): when a member leaves, the locks this master holds FOR it are released through the real release path, which is what grants a survivor's waiter queued behind them";;
        targets)      echo "kernel-core/vms_lock.c";;
        suites_red)   echo "test_sim_rolling_evacuation";;
        isolation)    echo "isolated";;
        why)          echo "vms_lock_dlm_member_departed() keeps clearing directory answers and departed masters but no longer calls vms_lock_dlm_release_csid_locks(), so a departed system's EX lock stays GRANTED on the surviving master forever. The survivor's standby -- queued NL->EX behind it, exactly EVACWL's standby -- is never granted: the workload cannot be taken over, which is the ci.6 gate's whole point. The same mutation applied to the tree the genesis rig is built from turns its booted evac mode red at the takeover (tests/qemu/run_cluster_evac_ci.sh)";;
        require_fail) hd_lines <<'EOF'
*** takeover: OVMXA's queued standby is GRANTED EX once OVMXC leaves -- the workload runs on a survivor ***
takeover: no lock is left held for the departed OVMXC
EOF
                      ;;
        esac;;

    tt-oper-line-splices-write)
        case "$_f" in
        facility)     echo "an executive operator line never splits a write request going out on the terminal (vms_tt_oper.h vms_tt_oper_submit, rd vms-896d): it is held until the request ends, then written on a line of its own, CR LF after it, as VMS's terminal driver writes a message to a terminal";;
        targets)      echo "kernel-core/vms_tt_oper.h";;
        suites_red)   echo "test_tt_oper";;
        isolation)    echo "isolated";;
        why)          echo "vms_tt_oper_submit() stops holding a line while a write request is going out (if (writing) -> if (0 && writing)): the line is written the moment it arrives, between two pieces of the request -- the P0-proof console where OPCOM's operator-status record was cut at 'OPER9, OP' and its rest glued on as 'system OVMXBER10,', which the visitor gate read as NOT CN=3.";;
        require_fail) hd_lines <<'EOF'
OPCOM's whole record, then the executive line on a line of its own, CR LF after it
OPCOM's record is not split ('OPER9, OPER10,' intact)
cuts at which the console differs from record-then-line
nothing written while the request goes out
both lines follow the write, in arrival order, each on its own line
a piece ending is not the request ending
the hold is bounded
... and keeps the line held
EOF
                      ;;
        esac;;

    *)
        echo "host_defects.sh: unknown defect '$_d'" >&2
        return 1;;
    esac
}

# ---------------------------------------------------------------------------
# apply_edit <file> <defect>
#
# The mutation itself. One sed per defect, anchored to an exact source line.
# The replacement text carries a `/* NEGCTL <name> */` marker so a second
# apply against the same file finds no match -- cmd_apply's pristine-compare
# then reports BROKEN FIXTURE instead of silently re-applying nothing.
# ---------------------------------------------------------------------------
apply_edit() {
    _file="$1"; _d="$2"
    case "$_d" in
    tt-oper-line-splices-write)
        # `\tif (writing) {` is unique in vms_tt_oper.h.
        sed -i 's|^\tif (writing) {$|\tif (0 \&\& writing) { /* NEGCTL tt-oper-line-splices-write */|' "$_file";;

    dlm-f29f-deferred-grant-not-read)
        # The GRANT dispatch with that exact spelling is unique in the file.
        sed -i 's|\treturn dq_dispatch(f, r, DLM_REQ_EV_GRANT, \&e);|\treturn DLM_REQ_E_NOLOCK; /* NEGCTL dlm-f29f-deferred-grant-not-read */|' "$_file";;

    dlm-f29f-deferred-grant-declined-by-the-arm)
        # The opcode test is unique in vms_dlm_scs.c.
        sed -i 's|\t    req->opcode == (uint8_t)VMS_DLM_WIREOP_GRANT_NOTIFY) {|\t    req->opcode == (uint8_t)VMS_DLM_WIREOP_GRANT_NOTIFY \&\& 0) { /* NEGCTL dlm-f29f-deferred-grant-declined-by-the-arm */|' "$_file";;

    dlm-7649-f11b-lock-takes-the-mounters-identity)
        # The XQP's one $ENQ door; its stated-identity argument is unique.
        sed -i 's|    return vms_enq_core_ident(proc, a, NULL, \&vms_f11b_lock_ident);|    return vms_enq_core_ident(proc, a, NULL, NULL); /* NEGCTL dlm-7649-f11b-lock-takes-the-mounters-identity */|' "$_file";;

    quorum-form-set-ignores-peers)
        # The ONE unconditional add of a CSB's votes into the cold-formation
        # sum; making it conditional on the LOCAL flag is exactly the old
        # own-votes-only rule, with nothing else in the walk touched.
        sed -i 's|^\t\tout->sum_votes += (uint32_t)csb->votes;$|\t\tif ((csb->flags \& VMS_CSB_F_LOCAL) != 0u)  /* NEGCTL quorum-form-set-ignores-peers */\n\t\t\tout->sum_votes += (uint32_t)csb->votes;|' "$_file";;

    coord-genesis-refusal-uncounted)
        # c->genesis_refused_noquorum++; is unique in this file (grep -c is
        # 1) -- no line anchor needed. The refusal three lines below is left
        # completely alone.
        sed -i 's|c->genesis_refused_noquorum++;|/* NEGCTL coord-genesis-refusal-uncounted: the refusal is not counted */|' "$_file";;

    dlm-hash-coverage-claims-too-much)
        # The mask literal is unique in the header.
        sed -i 's|#define VMS_DLM_HASH_LEN_PROVEN    0xdf7ffffeu|#define VMS_DLM_HASH_LEN_PROVEN    0xfffffffeu /* NEGCTL dlm-hash-coverage-claims-too-much */|' "$_file";;

    dlm-end-hash-ungrounded)
        # rm_frame_hash()'s proven fallback; its opening line is unique in
        # the file. Disabling it reproduces ci6evac-021920's wire shape: no
        # grounded cell is ever derived for an identity the engine holds none
        # for -- the withholding sites go silent and the routing path leaves
        # the zero id cell.
        sed -i 's|if (vms_dlm_name_hash_proven(group, mode, (const uint8_t \*)nm,|if (0 \&\& vms_dlm_name_hash_proven(group, mode, (const uint8_t *)nm, /* NEGCTL dlm-end-hash-ungrounded */|' "$_file";;

    blk-port-op-not-stamped)
        sed -i 's|^\tif (op != 0u \&\&$|\tif (0 \&\& op != 0u \&\& /* NEGCTL blk-port-op-not-stamped */|' "$_file";;

    blk-send-data-not-confirmed)
        sed -i 's|^\t\tif (blk_rx_take(f, vc, \&view) == 2)$|\t\tif (blk_rx_take(f, vc, \&view) == 3) /* NEGCTL blk-send-data-not-confirmed */|' "$_file";;

    rdev-dismount-absent-status-wrong)
        sed -i 's|\tcase VMS_CM_RDEV_DISMOUNT: return VMS_CM_RDEV_STATUS_NOSUCHDEV;|\tcase VMS_CM_RDEV_DISMOUNT: return 0x7cu; /* NEGCTL rdev-dismount-absent-status-wrong */|' "$_file";;

    rdev-answer-before-write-back)
        sed -i 's|\t\t    join_rdev_start(j, e, \&d) == 0)|\t\t    join_rdev_start(j, e, \&d) == 0 \&\& 0) /* NEGCTL rdev-answer-before-write-back */|' "$_file";;

    cm-close-state-volume-wrong)
        sed -i 's|\t\treturn VMS_CM_CLOSE_STATE_VOLUME;|\t\treturn 4u; /* NEGCTL cm-close-state-volume-wrong */|' "$_file";;

    dlm-grant-handles-swapped)
        # The two #define lines are unique; swapping their values is the whole
        # defect. The replacement text differs from the original, so a second
        # apply cannot match it.
        sed -i 's|#define VMS_OFF_DLM_MASTER_LKID    92u|#define VMS_OFF_DLM_MASTER_LKID    96u /* NEGCTL dlm-grant-handles-swapped */|' "$_file"
        sed -i 's|#define VMS_OFF_DLM_REQ_LKID       96u|#define VMS_OFF_DLM_REQ_LKID       92u /* NEGCTL */|' "$_file";;

    dlm-grant-record-omitted)
        # The record is written in ONE place now (dlm_put_grant_record, rd
        # vms-380), used by the ENQ/CONVERT grant builder and by the op-0x12
        # answer builder. Removing the flag write removes the anchor, so a
        # second apply cannot match.
        sed -i 's|\tvms_wire_put_u8(w, VMS_OFF_DLM_GRANT_FLAG, VMS_DLM_GRANT_FLAG_VAL);|\t/* NEGCTL dlm-grant-record-omitted */|' "$_file"
        sed -i 's|\tvms_wire_put_le32(w, VMS_OFF_DLM_GRANT_REC, VMS_DLM_GRANT_REC_VAL);|\t/* NEGCTL */|' "$_file";;

    dlm-op0f-member-answers-as-new-master)
        # The role test guards the clearing write, in exactly one place -- now
        # the shared remaster-step answer builder (rd vms-380), which also
        # gates it on the opcode. Dropping the role half makes a plain member
        # answer in the new master's form; the opcode half stays, so only the
        # op-0x0f answer is corrupted and the defect is still one variable.
        sed -i 's|^\tif (new_master != 0 \&\& op == VMS_DLM_WIREOP_RM_0F)$|\tif (op == VMS_DLM_WIREOP_RM_0F) /* NEGCTL dlm-op0f-member-answers-as-new-master */|' "$_file";;

    dlm-local-release-tells-nobody)
        # vms_deq_core's snapshot is the only one taken into `flips`; zeroing
        # the set instead leaves the comparison and the report well-defined and
        # finding nothing, which is exactly the old silence.
        sed -i 's|^    dlm_flips_snapshot_locked(res, \&flips);$|    memset(\&flips, 0, sizeof(flips)); /* NEGCTL dlm-local-release-tells-nobody */|' "$_file";;

    dlm-rundown-release-tells-nobody)
        # The sweep's one carry-out line (the quorum resume appends to `all`,
        # not `f`, so this text is unique to lock_teardown_locked).
        sed -i 's|        dlm_flips_append(f, \&mine);|        /* NEGCTL dlm-rundown-release-tells-nobody */|' "$_file";;

    dlm-release-opens-a-transaction)
        # The release's own admission line, unique in this file.
        sed -i 's|^\tif (op == VMS_DLM_WIREOP_DEQ)$|\tif (0) /* NEGCTL dlm-release-opens-a-transaction */|' "$_file";;

    dlm-d63-release-queue-drops-the-value-block)
        # The release queue's copy of the write mark; the comment line ahead
        # of it is unique in vms_dlm_scs_fsm.c.
        perl -0pi -e 's|(/\* rd vms-d63: the written value block rides with the release\. \*/\n\tif \()p->write_valblk|${1}0 \&\& p->write_valblk /* NEGCTL dlm-d63-release-queue-drops-the-value-block */|' "$_file";;

    dlm-d63-request-asks-for-no-value-block)
        # The request-flag write; unique in vms_cluster_codec_dlm.c.
        sed -i 's|^\tif (opcode == VMS_DLM_WIREOP_ENQ \&\& req->req_flags != 0u)$|\tif (0 \&\& opcode == VMS_DLM_WIREOP_ENQ \&\& req->req_flags != 0u) /* NEGCTL dlm-d63-request-asks-for-no-value-block */|' "$_file";;

    dlm-d63-sub-request-carries-no-hash)
        # The one call that gives a sub-resource its hash; unique. Removing it
        # consumes the anchor, so a second apply cannot match.
        sed -i 's|^        enq_sub_take_tree_hash(res);$|        ; /* NEGCTL dlm-d63-sub-request-carries-no-hash */|' "$_file";;

    dlm-d63-xqp-lock-not-system)
        # The F11B$s request's flags in vms_lock_acp_file_ser; unique.
        sed -i 's|^    a.flags = LCK_M_SYNC \| LCK_M_VALBLK \| LCK_M_SYSTEM \| LCK_M_SYNCSTS;$|    a.flags = LCK_M_SYNC \| LCK_M_VALBLK \| LCK_M_SYNCSTS; /* NEGCTL dlm-d63-xqp-lock-not-system */|' "$_file";;

    dlm-623-sublock-in-own-directory)
        # The sub-resource guard on the own-directory consult is one line,
        # unique in this file; replacing it consumes the anchor.
        sed -i 's|    if (!inbound \&\& res->parent == NULL \&\&$|    if (!inbound \&\& /* NEGCTL dlm-623-sublock-in-own-directory */|' "$_file";;

    dlm-d63-release-writes-no-value-block)
        # The $DEQ arm of write_valblk; unique in vms_lock.c.
        sed -i 's|^                       (op == VMS_DLM_POST_DEQ \&\&$|                       (op == VMS_DLM_POST_DEQ \&\& 0 \&\& /* NEGCTL dlm-d63-release-writes-no-value-block */|' "$_file";;

    dlm-d63-read-holder-writes-the-master-block)
        # The mode guard on the master's store; unique in vms_lock.c.
        sed -i 's|^        lock->granted_mode >= LCK_K_PWMODE)$|        1) /* NEGCTL dlm-d63-read-holder-writes-the-master-block */|' "$_file";;

    dlm-release-carries-the-lock-mode)
        # The release builder's own measured-cell line, unique in this file.
        # (rd vms-d63 moved the no-write release's cell write into an else
        # branch, one tab deeper.)
        sed -i 's|^\t\tvms_wire_put_u8(&w, VMS_OFF_DLM_DEQ_REL_CELL, VMS_DLM_DEQ_REL_CELL);$|\t\tvms_wire_put_u8(\&w, VMS_OFF_DLM_DEQ_REL_CELL, d->rel_cell); /* NEGCTL dlm-release-carries-the-lock-mode */|' "$_file";;

    dlm-local-convert-grants-nobody)
        # The immediate convert branch's grant pass. Distinguished from the
        # other sites by the snapshot line that precedes it in the same
        # branch, so this defect and dlm-local-convert-tells-nobody cannot
        # mutate each other's line.
        perl -0pi -e 's|        dlm_flips_snapshot_locked\(res, &flips\);\n        try_grant_waiters\(res\);\n        dlm_flips_keep_granted_locked\(res, &flips\);\n\n        exec_unlock|        /* NEGCTL dlm-local-convert-grants-nobody */\n        memset(&flips, 0, sizeof(flips));\n\n        exec_unlock|' "$_file";;

    dlm-local-convert-tells-nobody)
        # The same branch's REPORT, left out while the grant pass stays.
        perl -0pi -e 's|        exec_unlock\(&res->lock\);\n        dlm_flips_report\(&flips\);\n\n        args\.lk_status|        exec_unlock(&res->lock);\n        /* NEGCTL dlm-local-convert-tells-nobody */\n\n        args.lk_status|' "$_file";;

    dlm-proxy-holder-not-in-compat)
        # The PROXY half of the compatibility answer, removed: lock_compatible
        # goes back to walking res->granted alone. Anchored on the call inside
        # lock_compatible (the only place held_proxies_compatible is reached
        # from), so the helper itself -- and the dlm-pending-proxy-counted-as-
        # holder defect's own anchor inside proxy_is_held -- are untouched.
        perl -0pi -e 's|    if \(!held_proxies_compatible\(res, requested, exclude\)\) \{\n        vms_dlm_proxy_compat_blocks_n\+\+;\n        return 0;\n    \}\n|    /* NEGCTL dlm-proxy-holder-not-in-compat */\n    (void)held_proxies_compatible;\n|' "$_file";;

    dlm-proxy-compat-reads-the-asked-mode)
        # "Granted by the cluster, at the granted mode" degraded to "is a
        # proxy at all, at the mode it asked for", so an outstanding request
        # of our own counts as a lock we hold. Anchored on the walk's two
        # lines inside held_proxies_compatible, which no other defect touches.
        # NOTE the {} delimiters: with s|...|...| perl hands the engine a BARE
        # pipe for an escaped one, so `\|\|` becomes an EMPTY ALTERNATION that
        # matches at offset 0 and prepends the replacement to the file (caught
        # by this manifest's own twice-apply check, 2026-10-22).
        perl -0pi -e 's{        if \(held == exclude \|\| !proxy_is_held\(held\)\)\n            continue;\n        if \(!compat\[requested\]\[held->granted_mode\]\)}{        if (held == exclude || !held->proxy) /* NEGCTL dlm-proxy-compat-reads-the-asked-mode */\n            continue;\n        if (!compat[requested][held->requested_mode])}' "$_file";;

    dlm-convert-tells-the-converter-only)
        # The INBOUND convert's snapshot. Three doors now call the same three
        # lines (vms_deq_core at 4-space indent, vms_ioctl_convert and this
        # one at 8), so indentation alone no longer picks one out: this is
        # anchored on the `req->queued = 0;` that follows it, which only the
        # inbound path has. Without the anchor this defect also mutated rd
        # vms-9db's local-convert door and reddened its assertions too.
        # ONLY the snapshot goes: try_grant_waiters stays, so the THIRD
        # system is still GRANTED and the defect is exactly "granted in
        # silence". `flips` is memset at entry, so the compare that follows
        # finds nothing to report -- which is the silence this control is
        # about, and keeping the grant is what stops it reddening the
        # database assertion as well.
        perl -0pi -e 's|        dlm_flips_snapshot_locked\(res, &flips\);\n        try_grant_waiters\(res\);\n        dlm_flips_keep_granted_locked\(res, &flips\);\n        req->queued = 0;|        /* NEGCTL dlm-convert-tells-the-converter-only */\n        try_grant_waiters(res);\n        dlm_flips_keep_granted_locked(res, &flips);\n        req->queued = 0;|' "$_file";;

    dlm-grant-advance-uncounted)
        # The one counter bump for a flip with no arm bound.
        sed -i 's|            vms_dlm_grant_flips_unreported_n++;|            /* NEGCTL dlm-grant-advance-uncounted */|' "$_file";;

    dlm-queued-enq-not-answered)
        # The one call that answers it. Removing it removes the anchor.
        sed -i 's|\t\treturn dlm_arm_reply_queued(d, in, \&res, wireop, reply);|\t\td->queued_no_reply++; return 0; /* NEGCTL dlm-queued-enq-not-answered */|' "$_file";;

    dlm-queued-answer-read-as-granted)
        # The parse's queued branch turns on one comparison, unique in this
        # file; making it never match removes the anchor.
        sed -i 's|\tif (vms_wire_get_u8(\&v, VMS_OFB_DLM_RESULT_STAMP) ==|\tif (0 \&\& vms_wire_get_u8(\&v, VMS_OFB_DLM_RESULT_STAMP) == /* NEGCTL dlm-queued-answer-read-as-granted */|' "$_file";;

    dlm-queued-sublock-answered-anyway)
        # The parent-span test's own call, unique in this file.
        sed -i 's|\tif (dlm_req_names_parent(v))|\tif (0) /* NEGCTL dlm-queued-sublock-answered-anyway */|' "$_file";;

    dlm-queued-convert-answered-as-granted)
        # The queued outcome is written in exactly one place.
        sed -i 's|\tvms_wire_put_u8(\&w, VMS_OFF_DLM_GRANT_REC + 2u, VMS_DLM_REPLY_QUEUED);|\tvms_wire_put_u8(\&w, VMS_OFF_DLM_GRANT_REC + 2u, VMS_DLM_REPLY_GRANTED); /* NEGCTL dlm-queued-convert-answered-as-granted */|' "$_file";;

    dlm-deadlock-search-follows-remote-holders)
        # The skip line is unique in vms_lock.c.
        sed -i 's|            if (delivery != NULL \&\& granted->proc == delivery)|            if (0) /* NEGCTL dlm-deadlock-search-follows-remote-holders */|' "$_file";;

    dlm-echo-guard-never-caps)
        # The one decision this TU makes. Replacing the bound test with an
        # always-admit removes the anchor.
        sed -i 's|\tif (s->run >= VMS_DLM_ECHO_MAX_SAME) {|\tif (0) { /* NEGCTL dlm-echo-guard-never-caps */|' "$_file";;

    dlm-unroutable-refuses-the-caller)
        # The fallback's own line is unique in vms_lock.c.
        # The call is unique in this file, and replacing it removes the
        # anchor -- a second apply cannot match (the selftest requires that).
        sed -i 's|        dlm_dir_note_unroutable(no_vector);|        return SS__UNSUPPORTED; /* NEGCTL dlm-unroutable-refuses-the-caller */|' "$_file";;

    dlm-engine-extrapolates-the-hash)
        # The gated call is unique in vms_lock.c.
        sed -i 's|if (vms_dlm_name_hash_proven(res->res_group, res->res_mode,|if (vms_dlm_name_hash(res->res_group, res->res_mode, /* NEGCTL dlm-engine-extrapolates-the-hash */|' "$_file";;

    dlm-hash-empty-name-not-refused)
        # `name_len == 0u || ` is unique in this file; dropping just that
        # disjunct leaves the upper bound armed, so the mutated build cannot
        # read past the test's name buffer -- the red set stays the two
        # assertions the manifest declares and nothing else.
        sed -i 's|if (name_len == 0u \|\| name_len > VMS_DLM_HASH_NAME_MAX)|if (name_len > VMS_DLM_HASH_NAME_MAX) /* NEGCTL dlm-hash-empty-name-not-refused */|' "$_file";;

    codec-vc-zero-incarnation-not-refused)
        # `if (incarnation == 0u)` is unique in this file (the credit-return
        # gate a few functions down reads `c->incarnation`, a different
        # literal) -- disarmed, not deleted, so the parameter stays used.
        sed -i 's|if (incarnation == 0u)|if (0 \&\& incarnation == 0u) /* NEGCTL codec-vc-zero-incarnation-not-refused */|' "$_file";;

    codec-cm-short-body-not-refused)
        # `if (body_len != VMS_CM_BODY_LEN)` is unique in this file.
        sed -i 's|if (body_len != VMS_CM_BODY_LEN)|if (0 \&\& body_len != VMS_CM_BODY_LEN) /* NEGCTL codec-cm-short-body-not-refused */|' "$_file";;

    codec-blk-no-trailer-not-honest)
        # `if (frame_len <= inner_frame_len)` is unique in this file.
        sed -i 's|if (frame_len <= inner_frame_len)|if (0 \&\& frame_len <= inner_frame_len) /* NEGCTL codec-blk-no-trailer-not-honest */|' "$_file";;

    barrier-bit0-uncounted)
        # `b->bitmap_bit0++;` is unique in this file, and it is the
        # braceless body of an `if (...)`. An empty COMPOUND statement
        # (`{ }`), not a bare `;` -- this library builds -Wall -Wextra
        # -Werror, and a lone `;` after `if` trips -Werror=empty-body. `{ }`
        # is a legal, warning-free empty statement.
        sed -i 's|b->bitmap_bit0++;|{ } /* NEGCTL barrier-bit0-uncounted: the impossible bit is not counted */|' "$_file";;

    phase2-count-mismatch-uncounted)
        # `st->count_mismatch++;` occurs ONCE in this file (the other
        # counters phase2_commit_count() bumps -- bitmap_short,
        # m_above_grounded -- have their own, differently-named lines), so no
        # range anchor is needed: grep -c is 1.
        sed -i 's|st->count_mismatch++;|/* NEGCTL phase2-count-mismatch-uncounted: the disagreement is not counted */|' "$_file";;

    recnx-last-gasp-uncounted)
        # `r->last_gasps++;` is unique in this file.
        sed -i 's|r->last_gasps++;|/* NEGCTL recnx-last-gasp-uncounted: the last gasp is not counted */|' "$_file";;

    dlm-learner-unbounded)
        # `vms_res_blocks < VMS_DLM_LEARN_RES_CAP;` is unique in this file.
        sed -i 's|vms_res_blocks < VMS_DLM_LEARN_RES_CAP;|1; /* NEGCTL dlm-learner-unbounded */|' "$_file";;

    dlm-sublock-looked-up-in-the-directory)
        # The one call that gives a sub-resource its tree's master. Replacing
        # the inheritance with a no-op restores the old routing and consumes
        # the anchor, so a second apply cannot match.
        sed -i 's|        uint32_t pst = enq_sub_adopt_tree_master(res, pfacts.master_csid);|        uint32_t pst = SS__NORMAL; /* NEGCTL dlm-sublock-looked-up-in-the-directory */|' "$_file";;

    dlm-sublock-parent-pair-zeroed)
        # The both-or-neither refusal is one expression, unique in this file.
        sed -i 's|\tif ((req->parent_own_lkid == 0u) != (req->parent_master_lkid == 0u))|\tif (0) /* NEGCTL dlm-sublock-parent-pair-zeroed */|' "$_file";;

    dlm-master-unserved-said-as-not-mastered)
        # Both anchors are unique in this file and both are CONSUMED by the
        # edit, so a second apply cannot match. The counter goes back to
        # dir_self_held and the message's middle literal back to the text that
        # asserts the opposite of the engine's own read.
        sed -i 's|\td->dir_master_unserved++;|\td->dir_self_held++; /* NEGCTL dlm-master-unserved-said-as-not-mastered */|' "$_file"
        sed -i 's|"resource this node MASTERS, and it could not be served as "|"resource this node itself holds locks on and does not "|' "$_file";;

    dlm-1e58-noqueue-not-read)
        # The NOQUEUE test is unique in the header.
        sed -i 's|\t    (e->req_flags \& VMS_DLM_REQ_FLAG_NOQUEUE) != 0u)|\t    (e->req_flags \& VMS_DLM_REQ_FLAG_NOQUEUE) != 0u \&\& 0) /* NEGCTL dlm-1e58-noqueue-not-read */|' "$_file";;

    dlm-1e58-deny-record-not-written)
        # The NOTQUEUED record's one write is unique in the codec.
        sed -i 's|vms_wire_put_le32(\&w, VMS_OFF_DLM_GRANT_REC, VMS_DLM_NOTQUEUED_REC_VAL);|vms_wire_put_le32(\&w, VMS_OFF_DLM_GRANT_REC, VMS_DLM_QUEUED_REC_VAL); /* NEGCTL dlm-1e58-deny-record-not-written */|' "$_file";;

    dlm-own-directory-not-consulted)
        # The own-directory consult's second line,
        # `        dlm_route_own_directory(res, route, dst_csid, &st))`, is unique
        # in this file (its first line carries rd vms-623's sub-resource guard).
        sed -i 's|^        dlm_route_own_directory(res, route, dst_csid, \&st))|        0 \&\& dlm_route_own_directory(res, route, dst_csid, \&st)) /* NEGCTL dlm-own-directory-not-consulted */|' "$_file";;

    dlm-dir-matched-by-name-alone)
        # `if (e->id.group != b->group || e->id.mode != b->mode)` is unique.
        sed -i 's|if (e->id.group != b->group \|\| e->id.mode != b->mode)|if (0) /* NEGCTL dlm-dir-matched-by-name-alone */|' "$_file";;

    dlm-dir-remove-by-anyone)
        # `if (i < 0 || d->slot[i].master != master) {` is unique in this file.
        sed -i 's#if (i < 0 || d->slot\[i\].master != master) {#if (i < 0 || (d->slot[i].master != master \&\& 0)) { /* NEGCTL dlm-dir-remove-by-anyone */#' "$_file";;

    lock-interrupted-wait-ignored)
        # The interrupted arm's own test: `if (exec_cv_wait_timeout(...` is
        # unique in this file. Turning the condition into a constant 0 makes the
        # facility ignore the return exactly as it used to, and removes the
        # anchor, so a second apply cannot match.
        # Two lines, because the condition spans two: the call must still
        # HAPPEN (the pre-fix code called it and dropped the result -- a
        # short-circuited `if (0 && ...)` would instead remove the sleep and
        # spin the suite's own CPU, which is unmeasurable). Both anchors are
        # unique and both are consumed, so a second apply cannot match.
        sed -i 's|        if (exec_cv_wait_timeout(&lock->wait_wq, \&res->lock,|        (void)exec_cv_wait_timeout(\&lock->wait_wq, \&res->lock, /* NEGCTL lock-interrupted-wait-ignored */|' "$_file"
        sed -i 's|                                 VMS_DEADLOCK_WAIT_MS, &timed_out)) {|                             VMS_DEADLOCK_WAIT_MS, \&timed_out);\n        if (0) {|' "$_file";;

    dlm-deferred-grant-not-sent)
        # The one call that originates it (rd vms-a4d7 renamed it when the
        # frame stopped being an echo). Removing it removes the anchor.
        sed -i 's|\t\tdlm_arm_grant_from_result(d, \&res);|\t\td->deferred_grants_no_wire_op++; /* NEGCTL dlm-deferred-grant-not-sent */|' "$_file";;

    dlm-deferred-grant-as-an-answer)
        # The flag write is the first line after the lock-id pair; prepending a
        # category overwrite there makes the frame the cat-0x82 echo again. The
        # anchor is consumed, so a second apply cannot match.
        sed -i 's|\tvms_wire_put_u8(\&w, VMS_OFF_DLM_GRANT_NOTIFY_FLAG,|\tvms_wire_put_u8(\&w, VMS_OFF_DLM_CAT, 0x82u);\n\tvms_wire_put_u8(\&w, VMS_OFF_DLM_GRANT_NOTIFY_FLAG /* NEGCTL dlm-deferred-grant-as-an-answer */,|' "$_file";;

    dlm-deferred-grant-at-nl)
        # The mode predicate is one expression, unique in this file.
        sed -i 's|\treturn g->granted_mode != (uint8_t)VMS_LCK_NL \&\&|\treturn /* NEGCTL dlm-deferred-grant-at-nl */|' "$_file";;

    dlm-deferred-grant-opens-a-transaction)
        # The notification classifier's own verdict line, unique in this file
        # (shape_fit's copy of the same test ends in `&&`, not `;`). Making it
        # never true drops the op out of the notification class and consumes
        # the anchor, so a second apply cannot match.
        sed -i 's|\t\t       flag == VMS_DLM_GRANT_NOTIFY_FLAG_VAL;|\t\t       flag != flag; /* NEGCTL dlm-deferred-grant-opens-a-transaction */|' "$_file";;

    dlm-pending-overflow-overwrites)
        # The full-table arm's own two lines (both unique in this file, and
        # both consumed, so a second apply cannot match): the refusal becomes
        # an OVERWRITE of slot 0 -- one waiter's frame handed out as another's,
        # which is a grant naming the wrong lock to the wrong node.
        sed -i 's|\t\t\tp->overflow++;|\t\t\t/* NEGCTL dlm-pending-overflow-overwrites */|' "$_file"
        sed -i 's|\t\t\treturn 0;|\t\t\ts = \&p->slot[0];|' "$_file";;

    join-promotion-records-nothing)
        # The one call the promotion makes. Removing it removes the anchor.
        sed -i 's|\tcnxman_phase2_local_committed(j->cl, j->ops);|\t/* NEGCTL join-promotion-records-nothing */|' "$_file";;

    ldwv-drops-our-own-membership)
        # The local-membership arm of the member test. Removing its two lines
        # removes the anchor, so a second apply cannot match.
        sed -i 's|\tif ((csb->flags \& VMS_CSB_F_LOCAL) != 0u)|\tif (0) { /* NEGCTL ldwv-drops-our-own-membership */ }\n\tif (0)|' "$_file";;

    ldwv-refusal-uncounted)
        # `club->ldwv_build_refused++;` occurs TWICE in this file (the
        # survey-verdict refusal this defect targets, and ldwv_fill_club's
        # own VMS_LDWV_E_TOOBIG refusal a few lines later) -- IDENTICAL text,
        # so a plain sed would mutate both and trip two properties at once.
        # Range-anchored (facility_defects.sh's devtab-owner-not-recorded
        # precedent), NOT `0,/re/` first-match: the range starts at
        # `ldwv_survey_club(club, &s);` (unique, immediately precedes the
        # verdict call) and ends at the FIRST `return st;` after it, which is
        # the closing statement of the block this defect targets and stops
        # short of the second occurrence entirely. Also idempotency-safe: a
        # second apply finds the range's own `club->ldwv_build_refused++;`
        # already gone, so cmd_apply's pristine-compare reports BROKEN
        # FIXTURE rather than silently moving on to the second occurrence.
        sed -i '/^\tldwv_survey_club(club, &s);$/,/^\t\treturn st;$/ s|club->ldwv_build_refused++;|/* NEGCTL ldwv-refusal-uncounted: the refusal is not counted */|' "$_file";;

    dlm-resource-name-keyed-by-c-string)
        # The two lines that KEY a resource by its name, back to their
        # pre-rd-vms-326 C-string spelling: the comparison becomes a strncmp
        # (which stops at the first NUL in either name) and the hash bucket is
        # taken over the name's strnlen. BOTH are needed and neither alone
        # changes any behaviour -- the counted hash puts two same-prefix names
        # in different buckets, so the strncmp is never even reached, and the
        # counted comparison keeps them apart inside one bucket, so a strnlen
        # hash is harmless on its own. Together they are the defect that was
        # measured against real hardware.
        sed -i 's|    return memcmp(res->name, k->name, k->name_len) == 0;|    return strncmp(res->name, k->name, 32) == 0; /* NEGCTL dlm-resource-name-keyed-by-c-string */|' "$_file"
        sed -i 's|    size_t i, n = name_len;|    size_t i, n = strnlen(name, 32); /* NEGCTL dlm-resource-name-keyed-by-c-string */\n\n    (void)name_len;|' "$_file";;

    dlm-exec-enq-takes-the-callers-identity)
        # The stated-identity arm of enq_resource_identity(): disarmed, so an
        # executive-internal $ENQ falls through to the enqueuing process's own
        # UIC group and access mode. `if (id != NULL) {` is unique in the file.
        sed -i 's|    if (id != NULL) {|    if (0) { /* NEGCTL dlm-exec-enq-takes-the-callers-identity */|' "$_file";;

    dlm-lkid-guard-disabled)
        # dlm_lkid_pair_put()'s guard is split across two source lines
        # (`if (req_lkid == ... ||` then `master_lkid == ...)` on the next),
        # so absorbing the FIRST line's `||` into a `0 &&` disarms the WHOLE
        # two-line condition with a single-line sed -- the second line then
        # reads as `0 && master_lkid == VMS_DLM_LKID_UNSET)`, always false,
        # with no edit needed there at all. The sibling guard in
        # vms_dlm_enq_response_build_grant_valblk folds both lock ids onto
        # ONE line (`... || master_lkid == ...)` with no line break), so this
        # exact multi-token line (ending in `||` with nothing after) cannot
        # match it -- it is unique in the file.
        sed -i 's@^\tif (req_lkid == VMS_DLM_LKID_UNSET ||$@\tif (0 \&\& /* NEGCTL dlm-lkid-guard-disabled: the fc8540ae guard no longer refuses */@' "$_file";;

    dlm-requester-drops-the-untransmitted-post)
        # dq_untransmitted() is called from exactly one place (the TRANSIENT
        # arm of dq_post_not_sent), so the call line is its own anchor. The
        # block is freed right after it, which is exactly what shipped: the
        # bookkeeping happens and then the wire record -- the only thing that
        # could still answer the sleeping $ENQW -- is thrown away. The
        # PERMANENT arm below is untouched: only the retention goes.
        sed -i 's|^\t\tdq_untransmitted(f, e->r);$|\t\tdq_untransmitted(f, e->r); dq_free(e->r); /* NEGCTL dlm-requester-drops-the-untransmitted-post */|' "$_file";;

    dlm-requester-hash-refusal-uncounted)
        # `f->hash_unknown_refused++;` occurs TWICE in this file (this
        # to-directory route-check refusal, and the redirect-resolve path's
        # own copy) -- IDENTICAL text, so range-anchored (facility_defects.sh
        # devtab-owner-not-recorded precedent) to the unique guard line that
        # immediately precedes THIS occurrence. The range END is the
        # `return DLM_REQ_E_NOHASH;` two lines below the target (NOT the
        # target text itself, ldwv's own precedent): idempotency-safe,
        # because a second apply's range still resolves to this same narrow
        # window but finds no `f->hash_unknown_refused++;` left inside it to
        # replace.
        sed -i '/if (to_directory && !p->dir_hash_known) {/,/return DLM_REQ_E_NOHASH;/ s|f->hash_unknown_refused++;|/* NEGCTL dlm-requester-hash-refusal-uncounted: the refusal is not counted */|' "$_file";;

    codec-mscp-gus-tail2-invented)
        # The OBSERVED body[48:50] tail write is unique in this file (and the
        # $-anchored, whole-line pattern) -- appending an EXTRA statement on
        # the SAME line fabricates the "undecoded, never invented" half two
        # bytes further in, instead of leaving it at the zero the function's
        # own initial put_zero() left there. Idempotency-safe: the anchor is
        # itself consumed by the edit (the line no longer ends where the `$`
        # anchor requires), so a second apply matches nothing.
        sed -i 's@^\tvms_wire_put_le16(&w, VMS_OFF_MSCP_GUS_E_TAIL, VMS_MSCP_GUS_TAIL_OBSERVED);$@\tvms_wire_put_le16(\&w, VMS_OFF_MSCP_GUS_E_TAIL, VMS_MSCP_GUS_TAIL_OBSERVED); vms_wire_put_le16(\&w, VMS_OFF_MSCP_GUS_E_TAIL + 2, 0xBEEFu); /* NEGCTL codec-mscp-gus-tail2-invented: the undecoded tail half is invented, not left zero */@' "$_file";;

    mscp-cl-glue-device-name-leaked)
        # vms_mscp_cl.c is not host-linkable (exec_kbackend.h) -- its own
        # suite (test_mscp_cl.c) proves its properties by SOURCE-SCANNING the
        # shipping file, including the negative half "the glue spells NO
        # `$DUA` device name". Nothing here is compiled for the host suite,
        # so extending the file's own unique trailing #include line with a
        # trailing comment carrying the forbidden literal is the minimal
        # single-property injection. Idempotency-safe: the $-anchored,
        # whole-line pattern is consumed by the edit, so a second apply
        # matches nothing.
        sed -i 's@^#include "vms_mscp_cl.h"$@#include "vms_mscp_cl.h"  /* NEGCTL mscp-cl-glue-device-name-leaked: this file must never spell a $DUA device name */@' "$_file";;

    mscp-cl-conn-refusal-uncounted)
        # `c->connect_refusals++;` occurs THREE times in this file (the
        # ops/ops->connect==NULL branch, the ops->connect()-failed branch
        # this defect targets, and a third site in a different handler) --
        # range-anchored to the unique guard line immediately preceding the
        # SECOND occurrence. The range END is the `conn_goto(...)` line right
        # after the target (NOT the target text itself, ldwv's own
        # precedent): idempotency-safe, because a second apply's range still
        # resolves to this same narrow window but finds nothing left inside
        # it to replace.
        sed -i '/if (c->ops->connect(c->ops->ctx, p->sysid, &conid) != 0 ||/,/conn_goto(c, p, MSCP_CL_CONN_IDLE, now);/ s|c->connect_refusals++;|/* NEGCTL mscp-cl-conn-refusal-uncounted: the refusal is not counted */|' "$_file";;

    mscp-cl-fsm-unit-uncounted)
        # `f->units_found++;` is unique in this file.
        sed -i 's|f->units_found++;|/* NEGCTL mscp-cl-fsm-unit-uncounted: the unit is not counted */|' "$_file";;

    mscp-cl-io-empty-cell-uncounted)
        # `f->ignored_events++;` occurs TWICE in this file (the out-of-range
        # state/event guard, and the empty-table-cell branch this defect
        # targets) -- range-anchored to the unique `h == (cl_handler_t)0`
        # guard line immediately preceding the SECOND occurrence, so the
        # first (out-of-range) is untouched.
        sed -i '/if (h == (cl_handler_t)0) {/,/f->ignored_events++;/ s|f->ignored_events++;|/* NEGCTL mscp-cl-io-empty-cell-uncounted: the empty cell is not counted */|' "$_file";;

    mscp-srv-glue-end-message-leaked)
        # vms_mscp_srv.c is not host-linkable (exec_kbackend.h) -- its own
        # suite (test_mscp_srv.c) source-scans the shipping file, including
        # the negative half "the glue builds NO end message (`_end_build`)".
        # Extending the file's own unique trailing #include line with a
        # trailing comment carrying the forbidden literal is the minimal
        # single-property injection. Idempotency-safe: the $-anchored,
        # whole-line pattern is consumed by the edit, so a second apply
        # matches nothing.
        sed -i 's@^#include "vms_mscp_srv.h"$@#include "vms_mscp_srv.h"  /* NEGCTL mscp-srv-glue-end-message-leaked: this file must never call an _end_build composer */@' "$_file";;

    mscp-srv-fsm-writeprotect-uncounted)
        # `f->write_protect_refusals++;` is unique in this file.
        sed -i 's|f->write_protect_refusals++;|/* NEGCTL mscp-srv-fsm-writeprotect-uncounted: the refusal is not counted */|' "$_file";;

    mscp-srv-io-worker-registers-handler)
        # vms_mscp_srv_io.c is not host-linkable (exec_kbackend.h) -- its own
        # suite (test_mscp_srv.c) source-scans the shipping file, including
        # the negative half "the worker TU registers NO fork-context handler
        # (`cf_set_work_handler`/`cf_set_rx_handler`)". Extending the file's
        # own unique #include "vms_mscp_srv_fsm.h" line (ASCII-only, unlike
        # the neighboring exec_kbackend.h include's UTF-8 section-mark
        # comment) with a trailing comment carrying the forbidden literal is
        # the minimal single-property injection. Idempotency-safe: the
        # $-anchored, whole-line pattern is consumed by the edit, so a second
        # apply matches nothing.
        sed -i 's@^#include "vms_mscp_srv_fsm.h"  /\* MSCP_SRV_BLOCK_SIZE, enum mscp_srv_io_op    \*/$@#include "vms_mscp_srv_fsm.h"  /* MSCP_SRV_BLOCK_SIZE, enum mscp_srv_io_op    */  /* NEGCTL mscp-srv-io-worker-registers-handler: this file must never call cf_set_work_handler */@' "$_file";;

    join-own-connect-not-suppressed)
        # `if (join_cm_take_held(j))` is unique in this file (the function's
        # own definition a few lines above is `static int
        # join_cm_take_held(struct cnxman_join *j)`, a different literal).
        # Disarmed with `0 &&` rather than deleted, so the helper stays
        # referenced and the file still builds -Wall -Wextra -Werror.
        # Idempotency-safe: the edit consumes the pattern, so a second apply
        # matches nothing and cmd_apply reports BROKEN FIXTURE.
        sed -i 's|if (join_cm_take_held(j))|if (0 \&\& join_cm_take_held(j)) /* NEGCTL join-own-connect-not-suppressed: this node dials even when the executive already holds the connection */|' "$_file";;

    join-relay-unanswered)
        # `j->relays_seen++;` is unique in this file (grep -c is 1):
        # join_h_relay()'s own accounting line. An early return is INSERTED
        # after it, so the handler still runs, still counts, and still takes
        # its argument -- the file builds -Wall -Wextra -Werror and only the
        # ANSWER disappears. Idempotency-safe: the guard the edit inserts
        # carries the NEGCTL marker, and a second apply would insert a
        # second copy AFTER the first return, changing nothing -- which
        # cmd_apply's pristine-compare reports as BROKEN FIXTURE only if the
        # file is unchanged, so the marker is matched instead.
        if grep -q 'NEGCTL join-relay-unanswered' "$_file"; then
            return 0    # already injected: leave it byte-identical so
        fi              # cmd_apply's pristine-compare reports BROKEN FIXTURE
        sed -i 's|\tj->relays_seen++;|\tj->relays_seen++;\n\tif (j != (struct cnxman_join *)0)\n\t\treturn CNXMAN_JOIN_RX_CONSUMED; /* NEGCTL join-relay-unanswered: the member answers the coordinator nothing */|' "$_file";;

    coord-relay-epoch-advanced-early)
        # coord_claim_club()'s two lines, replaced with the pre-vms-1ac pair.
        # `c->epoch_advanced = 1u` keeps coord_advance_epoch() idempotent, so
        # the transition still runs -- only WHEN the epoch moved changes.
        sed -i 's|\tc->epoch = club->epoch;|\tc->epoch = club->epoch + 1u; club->epoch = c->epoch; /* NEGCTL coord-relay-epoch-advanced-early */|' "$_file"
        sed -i 's|\tc->epoch_advanced = 0u;|\tc->epoch_advanced = 1u;|' "$_file";;

    coord-membrec-epoch-zero)
        # `rec.epoch   = c->epoch;` is unique in this file.
        sed -i 's|rec.epoch   = c->epoch;.*|/* NEGCTL coord-membrec-epoch-zero: the record names no transition */|' "$_file";;

    coord-admission-not-selected-disarmed)
        sed -i 's|if (coord_outranked_for_admission(c, subject_csb)) {|if (0 \&\& coord_outranked_for_admission(c, subject_csb)) { /* NEGCTL coord-admission-not-selected-disarmed */|' "$_file";;

    coord-admission-open-gate-disarmed)
        # `if (gap == CNXMAN_OPEN_GAP_NONE)` is unique: coord_admit_foreign().
        sed -i 's|if (gap == CNXMAN_OPEN_GAP_NONE)$|if (1 \|\| gap == CNXMAN_OPEN_GAP_NONE) /* NEGCTL coord-admission-open-gate-disarmed */|' "$_file";;

    coord-open-cells-not-attached)
        sed -i 's|^\t\tcp = \&cells;$|\t\tcp = NULL; /* NEGCTL coord-open-cells-not-attached */|' "$_file";;

    coord-open-withhold-disarmed)
        sed -i 's|if (cp == NULL \&\& c->tr_class == VMS_CM_CLASS_ADD \&\&|if (0 \&\& cp == NULL \&\& c->tr_class == VMS_CM_CLASS_ADD \&\& /* NEGCTL coord-open-withhold-disarmed */|' "$_file";;

    club-open-facts-unlearned)
        sed -i 's|^\tcnxman_club_learn_open(\&b->cl->club,$|\tif (0) /* NEGCTL club-open-facts-unlearned */ cnxman_club_learn_open(\&b->cl->club,|' "$_file";;

    coord-ignores-rejection)
        sed -i 's|^\tif (vms_cm_response_accepted(m->body, m->len))$|\tif (1 \|\| vms_cm_response_accepted(m->body, m->len)) /* NEGCTL coord-ignores-rejection */|' "$_file";;

    scs-accept-conndata-dropped)
        sed -i 's|^\tcdt->peer_accept_conndata_valid = 1u;$|\tcdt->peer_accept_conndata_valid = 0u; /* NEGCTL scs-accept-conndata-dropped */|' "$_file";;

    csb-accept-resume-disarmed)
        sed -i 's|^\tif (csb == NULL \|\| peer_taken == 0u)$|\tif (1 \|\| csb == NULL \|\| peer_taken == 0u) /* NEGCTL csb-accept-resume-disarmed */|' "$_file";;

    csb-resume-reintroduces)
        sed -i 's|^\tif (csb->cm_resume_carries_advert)$|\tif (0 \&\& csb->cm_resume_carries_advert) /* NEGCTL csb-resume-reintroduces */|' "$_file";;

    join-asks-before-telling-members)
        sed -i 's|^\tif (join_peer_ident_owed(j))$|\tif (0 \&\& join_peer_ident_owed(j)) /* NEGCTL join-asks-before-telling-members */|' "$_file";;

    coord-open-skips-records-wait)
        sed -i 's|^\tif (coord_records_outstanding(c) != 0u) {$|\tif (0 \&\& coord_records_outstanding(c) != 0u) { /* NEGCTL coord-open-skips-records-wait */|' "$_file";;

    coord-step-ack-unmarked)
        sed -i 's|^\tvms_wire_put_u8(\&w, VMS_OFF_CM_RESP_MARK - VMS_OFF_SYSAP_BODY, 0x01u);$|\t/* NEGCTL coord-step-ack-unmarked */|' "$_file";;

    join-swallows-step-reports)
        sed -i 's|^\t    CNXMAN_BARRIER_RX_NOT_MINE)$|\t    CNXMAN_BARRIER_RX_NOT_MINE \&\& 0) /* NEGCTL join-swallows-step-reports */|' "$_file";;

    removal-pair-not-rederived)
        sed -i 's|^\tif (in->reconfig)$|\tif (0 \&\& in->reconfig) /* NEGCTL removal-pair-not-rederived */|' "$_file";;

    pe-receive-hold-disarmed)
        # `if (rx->frame == NULL || rx->len > PE_VC_FRAME_MAX ||` is unique.
        sed -i 's/if (rx->frame == NULL || rx->len > PE_VC_FRAME_MAX ||/if (1 || rx->frame == NULL || rx->len > PE_VC_FRAME_MAX || \/\* NEGCTL pe-receive-hold-disarmed \*\//' "$_file";;

    csb-abandoned-connect-keeps-conid)
        # The bind that follows the comment ending `with no connect in flight.`
        sed -i '/with no connect in flight\./{n;n;s|cnxman_csb_bind_connection(csb, 0u);|/* NEGCTL csb-abandoned-connect-keeps-conid */|}' "$_file";;

    pe-reformation-stacks-before-it-starts)
        # `if (ch != NULL && ch->verifies > 1u)` is unique in this file.
        sed -i 's|if (!vc->own_start_sent \&\& vc_is_reformation(f, vc))|if ((void)vc_is_reformation, 0) /* NEGCTL pe-reformation-stacks-before-it-starts */|' "$_file";;

    pe-peer-start-keeps-dead-echo)
        # vc_take_echo() is called at three formation sites; the range pins the
        # one in h_vc_rx_start (`vc->starts_rx++;` is unique in this file), and
        # the call VANISHES when replaced, so the mutation is not repeatable.
        sed -i '/vc->starts_rx++;/,/vc_learn_peer(f, vc, rx);/ s|vc_take_echo(f, vc);|(void)vc_take_echo; /* NEGCTL pe-peer-start-keeps-dead-echo */|' "$_file";;

    recnx-attempt-supersedes-in-flight)
        # `    csb->attempt_in_flight) {` is unique in this file.
        sed -i 's|    csb->attempt_in_flight) {|    0 \&\& csb->attempt_in_flight) { /* NEGCTL recnx-attempt-supersedes-in-flight */|' "$_file";;

    join-asks-the-last-discovered)
        # rd vms-e88: the edited line is unique in vms_cnxman_join_fsm.c and the
        # replacement no longer matches the pattern, so it is not repeatable.
        sed -i 's|	return a->sysid > b->sysid;|	return 1; /* NEGCTL join-asks-the-last-discovered: the last askable block wins, the old queue-tail rule */|' "$_file";;

    join-connectivity-gate-disarmed)
        # rd vms-e88: the edited line is unique in vms_cnxman_join_fsm.c and the
        # replacement no longer matches the pattern, so it is not repeatable.
        sed -i 's|	if ((uint32_t)v.max_advertised > v.members_connected)|	if (0 \&\& (uint32_t)v.max_advertised > v.members_connected) /* NEGCTL join-connectivity-gate-disarmed */|' "$_file";;

    join-unheard-gate-disarmed)
        # rd vms-e88: the edited line is unique in vms_cnxman_join_fsm.c and the
        # replacement no longer matches the pattern, so it is not repeatable.
        sed -i 's|	if (csb == NULL \|\| !csb->adv_valid)|	if (csb == NULL) /* NEGCTL join-unheard-gate-disarmed */|' "$_file";;

    join-same-breath-gate-disarmed)
        # rd vms-e88: the edited line is unique in vms_cnxman_join_fsm.c and the
        # replacement no longer matches the pattern, so it is not repeatable.
        sed -i 's|	if (join_ident_fresh(j))|	if (0 \&\& join_ident_fresh(j)) /* NEGCTL join-same-breath-gate-disarmed */|' "$_file";;

    join-follow-csb-conn-disarmed)
        # rd vms-e88: the edited line is unique in vms_cnxman_join_fsm.c and the
        # replacement no longer matches the pattern, so it is not repeatable.
        sed -i 's|	if (csb != NULL \&\& join_follow_csb_conn(j, csb))|	if (0 \&\& csb != NULL \&\& join_follow_csb_conn(j, csb)) /* NEGCTL join-follow-csb-conn-disarmed */|' "$_file";;

    join-member-count-to-foreign)
        # rd vms-e88: the edited line is unique in vms_cnxman_join_fsm.c and the
        # replacement no longer matches the pattern, so it is not repeatable.
        sed -i 's|	if (!csb->peer_is_ours \&\& !join_member_state(j, \&ms))|	if (0 \&\& !csb->peer_is_ours \&\& !join_member_state(j, \&ms)) /* NEGCTL join-member-count-to-foreign */|' "$_file";;

    join-asks-a-system-in-no-cluster)
        # rd vms-e88: the edited line is unique in vms_cnxman_join_fsm.c and the
        # replacement no longer matches the pattern, so it is not repeatable.
        sed -i 's|	if (csb->adv_valid \&\& !join_says_member(csb))|	if (0 \&\& csb->adv_valid \&\& !join_says_member(csb)) /* NEGCTL join-asks-a-system-in-no-cluster */|' "$_file";;

    join-does-not-reach-ours)
        # rd vms-e88: the call is unique in vms_cnxman_join_fsm.c and VANISHES
        # when replaced, so the mutation is not repeatable.
        sed -i 's|		join_reach_ours(j);|		(void)join_reach_ours; /* NEGCTL join-does-not-reach-ours */|' "$_file";;

    coord-genesis-ignores-says-member)
        # rd vms-e88: the edited line is unique in vms_cnxman_coord_fsm.c and the
        # replacement no longer matches the pattern, so it is not repeatable.
        sed -i 's|	       coord_peer_says_member(csb);|	       (0 \&\& coord_peer_says_member(csb)); /* NEGCTL coord-genesis-ignores-says-member */|' "$_file";;

    join-no-member-backoff-not-cut)
        # rd vms-e88: the guard is unique in vms_cnxman_join_fsm.c and the
        # replacement no longer matches the pattern, so it is not repeatable.
        sed -i 's|	if (j->backoff_no_member \&\& j->cl != NULL \&\& join_member_in_sight(j)) {|	if (0 \&\& j->backoff_no_member \&\& j->cl != NULL \&\& join_member_in_sight(j)) { /* NEGCTL join-no-member-backoff-not-cut */|' "$_file";;

    join-drive-stays-on-a-joiner)
        # rd vms-e88: the guard is unique in vms_cnxman_join_fsm.c and the
        # replacement no longer matches the pattern, so it is not repeatable.
        sed -i 's|	if (v.best == NULL \|\| v.best_slot == j->target_csb \|\||	if (1 \|\| v.best == NULL \|\| v.best_slot == j->target_csb \|\| /* NEGCTL join-drive-stays-on-a-joiner */|' "$_file";;

    csb-phase1-named-not-carried)
        # rd vms-eb3: the matched text is unique in its file and the replacement
        # no longer matches, so the mutation is not repeatable.
        sed -i 's|	if ((csb->flags \& VMS_CSB_F_SELECTED) == 0u \&\& !csb->cm_phase1_named)|	if ((csb->flags \& VMS_CSB_F_SELECTED) == 0u) /* NEGCTL csb-phase1-named-not-carried */|' "$_file";;

    barrier-phase1-not-marked)
        # rd vms-eb3: the matched text is unique in its file and the replacement
        # no longer matches, so the mutation is not repeatable.
        sed -i 's|^	barrier_phase1_mark(b);$|	(void)barrier_phase1_mark; /* NEGCTL barrier-phase1-not-marked */|' "$_file";;

    barrier-phase1-not-cleared)
        # rd vms-eb3: the matched text is unique in its file and the replacement
        # no longer matches, so the mutation is not repeatable.
        sed -i 's|	cnxman_club_phase1_clear(\&b->cl->club);|	(void)b; /* NEGCTL barrier-phase1-not-cleared */|' "$_file";;

    join-transition-loss-redriven)
        # rd vms-eb3: the matched text is unique in its file and the replacement
        # no longer matches, so the mutation is not repeatable.
        sed -i '/^static void join_cm_connection_gone/,/^}/ s|	if (join_transition_in_progress(j)) {|	if (0 \&\& join_transition_in_progress(j)) { /* NEGCTL join-transition-loss-redriven */|' "$_file";;

    join-transition-reoffers-burst)
        # rd vms-eb3: the matched text is unique in its file and the replacement
        # no longer matches, so the mutation is not repeatable.
        sed -i '/^static void join_reoffer_burst/,/^}/ s|	if (join_transition_in_progress(j))$|	if (0 \&\& join_transition_in_progress(j)) /* NEGCTL join-transition-reoffers-burst */|' "$_file";;

    glue-close-abandons-held-transition)
        # rd vms-eb3: the matched text is unique in its file and the replacement
        # no longer matches, so the mutation is not repeatable.
        sed -i 's|	if (window_over \&\& cn->barrier.coordinator_csb == idx)|	if (cn->barrier.coordinator_csb == idx) /* NEGCTL glue-close-abandons-held-transition */|' "$_file";;

    csb-new-incarnation-carried)
        # rd vms-eb3: the matched text is unique in its file and the replacement
        # no longer matches, so the mutation is not repeatable.
        sed -i 's|	if (csb->cm_new_incarnation)|	if (0 \&\& csb->cm_new_incarnation) /* NEGCTL csb-new-incarnation-carried */|' "$_file";;

    barrier-stalled-refuses-new-transition)
        # rd vms-eb3: the matched text is unique in its file and the replacement
        # no longer matches, so the mutation is not repeatable.
        sed -i 's|		barrier_supersede_committed(b);\n|X|; s|^		barrier_h_open(b, m);$|		barrier_h_open(b, m);|; /^	if (b->state == (uint8_t)CNXMAN_BARRIER_STEP) {$/,/^	}$/ s|^		barrier_supersede_committed(b);$|		barrier_respond_echo(b, m); return; /* NEGCTL barrier-stalled-refuses-new-transition */|' "$_file";;

    barrier-stalled-ignores-new-go)
        # rd vms-eb3: the matched text is unique in its file and the replacement
        # no longer matches, so the mutation is not repeatable.
        sed -i 's|	    go.role != VMS_CM_ROLE_GO \|\| go.epoch == b->epoch) {|	    1) { /* NEGCTL barrier-stalled-ignores-new-go */|' "$_file";;

    csb-conndata-count-ignored)
        # `	csb->cm_send_msg = taken;` is unique in this file.
        sed -i 's|^\tcsb->cm_send_msg = taken;|\treturn; /* NEGCTL csb-conndata-count-ignored */|' "$_file";;

    csb-continued-dialogue-not-followed)
        # `csb->cm_send_msg = peer_ack_msg;` occurs TWICE in this file; the
        # adoption's is the one followed by `csb->cm_txn = csb->cm_prev_txn;`.
        sed -i '/^\tcsb->cm_send_msg = peer_ack_msg;$/{N;s|^\tcsb->cm_send_msg = peer_ack_msg;\n\tcsb->cm_txn = csb->cm_prev_txn;|\treturn; /* NEGCTL csb-continued-dialogue-not-followed */\n\tcsb->cm_txn = csb->cm_prev_txn;|}' "$_file";;

    csb-dropped-spare-reads-as-loss)
        # `	if (csb->alt_conid == conid) {` is unique in this file.
        sed -i 's|	if (csb->alt_conid == conid) {|	if (0 \&\& csb->alt_conid == conid) { /* NEGCTL csb-dropped-spare-reads-as-loss */|' "$_file";;

    pe-start-refusal-silent)
        # The CALL is unique and VANISHES when replaced, so the mutation is not
        # repeatable; the function stays referenced so nothing goes unused.
        sed -i 's|vc_log_start_refused(f, vc);|(void)vc_log_start_refused; /* NEGCTL pe-start-refusal-silent */|' "$_file";;


    codec-conndata-ack-cell-dropped)
        # `out[12] = (uint8_t)(in->peer_ack_msg & 0xffu);` is unique here;
        # zeroing the low byte is enough to break the cell AND the form,
        # because out[2]/out[11] are derived from the same input.
        sed -i 's|out\[2\] = (uint8_t)(in->peer_ack_msg != 0u ? 0x02u : 0x01u);|out[2] = 0x01u; /* NEGCTL codec-conndata-ack-cell-dropped */|' "$_file"
        sed -i 's|out\[11\] = (uint8_t)(in->peer_ack_msg != 0u ? 0x0au : 0x08u);|out[11] = 0x08u;|' "$_file"
        sed -i 's|out\[12\] = (uint8_t)(in->peer_ack_msg \& 0xffu);|out[12] = 0u;|' "$_file"
        sed -i 's|out\[13\] = (uint8_t)((in->peer_ack_msg >> 8) \& 0xffu);|out[13] = 0u;|' "$_file";;

    csb-resume-ignores-peer-position)
        # `csb->cm_send_msg = peer_ack_msg;` occurs twice since rd vms-ba4;
        # the resume's is the one indented two tabs.
        sed -i 's|^\t\tcsb->cm_send_msg = peer_ack_msg;|\t\t/* NEGCTL csb-resume-ignores-peer-position: the position is not taken */|' "$_file";;

    csb-reconnect-never-carries)
        # `if (csb->cm_dialogue_conid == 0u)` is unique in this file.
        sed -i 's|if (csb->cm_dialogue_conid == 0u)|if (1) /* NEGCTL csb-reconnect-never-carries: never entitled */|' "$_file";;

    pe-station-filter-disarmed)
        # `if (pe_station_accepts(f, hdr.eth_dst))` is unique in this file.
        sed -i 's|if (pe_station_accepts(f, hdr.eth_dst))|if (1 \|\| pe_station_accepts(f, hdr.eth_dst)) /* NEGCTL pe-station-filter-disarmed */|' "$_file";;

    codec-remove-nodemap-unread)
        sed -i 's#return opcode == VMS_CM_OP_XITION_ADD || opcode == VMS_CM_OP_XITION_REM;#return opcode == VMS_CM_OP_XITION_ADD; /* NEGCTL codec-remove-nodemap-unread */#' "$_file";;

    csb-dead-found-by-sysid)
        sed -i 's#\t\tif (club->csb\[i\].state == (uint8_t)VMS_CNXMAN_CSB_DEAD)#\t\tif (0 \&\& club->csb[i].state == (uint8_t)VMS_CNXMAN_CSB_DEAD) /* NEGCTL csb-dead-found-by-sysid */#' "$_file";;

    pe-late-frame-revives-channel)
        # `if (ch->deadline_ms == 0u)` is unique in this file.
        sed -i 's|if (ch->deadline_ms == 0u)|if (1) /* NEGCTL pe-late-frame-revives-channel: a late frame refreshes the deadline */|' "$_file";;

    pe-last-gasp-once-per-port)
        # The `return f->last_gasp_incarnation == f->id.incarnation_time;`
        # line is unique in this file: grep -c is 1.
        sed -i 's|return f->last_gasp_incarnation == f->id.incarnation_time;|return 1; /* NEGCTL pe-last-gasp-once-per-port: once per PORT, as before */|' "$_file";;

    engine-dir-remove-never-posted)
        # `if (dir == 0 || dir == vms_local_csid)` is unique in this file.
        sed -i 's/^    if (dir == 0 || dir == vms_local_csid)$/    if (1 || dir == 0 || dir == vms_local_csid) \/\* NEGCTL engine-dir-remove-never-posted \*\//' "$_file";;
    codec-dir-remove-no-hash)
        # `vms_wire_put_le32(&w, VMS_OFF_DLM_DIR_HASH, id->hash);` is unique in this file.
        sed -i 's|^	vms_wire_put_le32(&w, VMS_OFF_DLM_DIR_HASH, id->hash);$|	(void)id->hash; /* NEGCTL codec-dir-remove-no-hash */|' "$_file";;
    cnxman-db-pull-ignores-ready)
        # `	if (!best->db_ready) {` is unique in this file.
        sed -i 's/^	if (!best->db_ready) {$/	if (0) { \/\* NEGCTL cnxman-db-pull-ignores-ready \*\//' "$_file";;
    join-db-ready-unlearned)
        # `		csb->db_ready = 1u;` is unique in this file.
        sed -i 's/^		csb->db_ready = 1u;$/		(void)csb; \/\* NEGCTL join-db-ready-unlearned \*\//' "$_file";;
    codec-params-ready-ignores-flag)
        # the READY test is unique in this file.
        sed -i 's/(p->flags \& VMS_CM_PFLAGS_READY) != 0u \&\& p->members != 0u;/p->members != 0u; \/\* NEGCTL codec-params-ready-ignores-flag \*\//' "$_file";;

    dlm-request-not-held-in-transition)
        # The ONE hold in dq_may_transmit. Short-circuited rather than deleted
        # so both predicates stay REFERENCED (-Werror=unused-function). The
        # edit consumes its anchor.
        sed -i 's|^\tif (dq_op_waits_for_rebuild(wireop) \&\& dq_transition_active(f)) {$|\tif (0 \&\& dq_op_waits_for_rebuild(wireop) \&\& dq_transition_active(f)) { /* NEGCTL dlm-request-not-held-in-transition */|' "$_file";;

    dlm-dir-remove-sent-in-transition)
        # The ONE bare `if (dq_transition_active(f)) {` -- dlm_req_fsm_dir_
        # remove's. The compound one in dq_may_transmit does not match.
        sed -i 's|^\tif (dq_transition_active(f)) {$|\tif (0 \&\& dq_transition_active(f)) { /* NEGCTL dlm-dir-remove-sent-in-transition */|' "$_file";;

    dlm-transition-hold-spends-the-ladder)
        # dq_held's one comment line, which is there to be this anchor.
        sed -i 's|^\t/\* tries is deliberately untouched -- see the note above. \*/$|\tif (r->tries < 0xffu) r->tries++; /* NEGCTL dlm-transition-hold-spends-the-ladder */|' "$_file";;

    dlm-transition-hold-is-silent)
        # The one call that names the hold. Short-circuited rather than
        # deleted so dq_say_held stays REFERENCED (-Werror=unused-function).
        sed -i 's|^\t\tdq_say_held(f);$|\t\tif (0) dq_say_held(f); /* NEGCTL dlm-transition-hold-is-silent */|' "$_file";;

    arm-transition-never-releases-the-hold)
        # The one release call, at the end of dlm_arm_transition_end().
        sed -i 's|^\t(void)dlm_req_fsm_transition_ended(\&d->req);$|\t/* NEGCTL arm-transition-never-releases-the-hold */|' "$_file";;
    dlm-rm-ack-rewrites-the-grant-record)
        # The outcome-byte write in vms_dlm_rm_ack_build is unique in this file;
        # the injection appends the grant-record write the old op-0x0f-only
        # builder did, so a second apply cannot match (the anchor is consumed).
        sed -i 's|^\tvms_wire_put_u8(\&w, VMS_OFF_DLM_RESULT_STAMP, VMS_DLM_REPLY_GRANTED);$|\tvms_wire_put_le32(\&w, VMS_OFF_DLM_GRANT_REC, VMS_DLM_GRANT_REC_VAL); /* NEGCTL dlm-rm-ack-rewrites-the-grant-record */|' "$_file";;

    dlm-rm-lock-answer-echoes-the-handle)
        # The one write of the minted handle, in vms_dlm_rm_lock_answer_build.
        sed -i 's|^\tvms_wire_put_le32(\&w, VMS_OFF_DLM_MASTER_LKID, a->master_lkid);$|\t/* NEGCTL dlm-rm-lock-answer-echoes-the-handle */|' "$_file";;

    dlm-rm-lock-answer-invents-a-valblk)
        # The opt-in that keeps a value block off a resource that has none.
        sed -i 's|a->valblk_present ? a->valblk\[i\] : 0u);|a->valblk[i]); /* NEGCTL dlm-rm-lock-answer-invents-a-valblk */|' "$_file";;

    dlm-rm-14-leaks-the-caller-buffer)
        # The one call that blanks an op-0x14's body before it is filled.
        sed -i 's|^\tdlm_rm14_blank_body(\&w);$|\tif (0) dlm_rm14_blank_body(\&w); /* NEGCTL dlm-rm-14-leaks-the-caller-buffer */|' "$_file";;

    dlm-rm-lock-answer-record-omitted)
        # The one call that writes the grant record in the op-0x12 answer
        # builder (the ENQ/CONVERT grant builder has its own call site, which
        # dlm-grant-record-omitted covers through the shared writer).
        # The comment above it is unique in this file, so `n` steps onto
        # exactly the one call site and nothing else matches on a re-apply.
        sed -i '\|420/420 real 0x12 answers|{n;s|.*|\t/* NEGCTL dlm-rm-lock-answer-record-omitted */|}' "$_file";;

    dlm-rm-14-pattern-overruns-a-field)
        # The residue span's own length, declared once.
        sed -i 's|^#define VMS_DLM_RM14_RESIDUE_B_LEN   24u$|#define VMS_DLM_RM14_RESIDUE_B_LEN   28u /* NEGCTL dlm-rm-14-pattern-overruns-a-field */|' "$_file";;

    cnxman-dir-remove-opens-txn)
        # `cnxman_envelope_originate(csb, cn->dlm_tx, CNXMAN_ENV_NOTIFY);` is unique in this file.
        sed -i 's|^		cnxman_envelope_originate(csb, cn->dlm_tx, CNXMAN_ENV_NOTIFY);$|		cnxman_envelope_originate(csb, cn->dlm_tx, CNXMAN_ENV_REQUEST); /* NEGCTL cnxman-dir-remove-opens-txn */|' "$_file";;

    guard-ignores-category-0b)
        # `	case 0x0bu:` is unique in this file.
        sed -i 's|^	case 0x0bu:$|	case 0x7fu: /* NEGCTL guard-ignores-category-0b */|' "$_file";;

    refused-send-always-keeps-number)
        # `	return port_rc == held_rc;` is unique in this file.
        sed -i 's#^	return port_rc == held_rc;$#	return (port_rc == held_rc) || 1; /* NEGCTL refused-send-always-keeps-number */#' "$_file";;

    dir-remove-unregistered-entry)
        # `if (res->dir_told_csid == 0u || res->dir_told_csid != dir)` is unique in this file.
        sed -i 's#if (res->dir_told_csid == 0u || res->dir_told_csid != dir)#if (0 \&\& res->dir_told_csid != dir) /* NEGCTL dir-remove-unregistered-entry */#' "$_file";;

    dir-told-survives-transition)
        # `if (res->dir_told_csid != 0u) {` is unique in this file.
        sed -i 's#if (res->dir_told_csid != 0u) {#if (0 \&\& res->dir_told_csid != 0u) { /* NEGCTL dir-told-survives-transition */#' "$_file";;

    dirreg-not-sent-at-release-4)
        # `if (step != VMS_DLM_DR_REL_STEP) {` is unique in this file.
        sed -i 's#if (step != VMS_DLM_DR_REL_STEP) {#if (1 || step != VMS_DLM_DR_REL_STEP) { /* NEGCTL dirreg-not-sent-at-release-4 */#' "$_file";;

    dirreg-answer-not-recorded)
        # `if (f->ops->dr_told(f->ops->ctx, &s->id, s->dst))` is unique in this file.
        sed -i 's#if (f->ops->dr_told(f->ops->ctx, &s->id, s->dst))#if (0 \&\& f->ops->dr_told(f->ops->ctx, \&s->id, s->dst)) /* NEGCTL dirreg-answer-not-recorded */#' "$_file";;

    pe-blk-frame-unringed)
        # `if (op != 0u && total <= PE_VC_FRAME_MAX)` is unique in this file.
        sed -i 's|if (op != 0u \&\& total <= PE_VC_FRAME_MAX)|if (0 \&\& op != 0u \&\& total <= PE_VC_FRAME_MAX) /* NEGCTL pe-blk-frame-unringed */|' "$_file";;

    join-k5-close-withheld)
        # `d.kind == (uint8_t)VMS_CM_CLOSE_KIND_K5) &&` is unique in the file.
        sed -i 's|d.kind == (uint8_t)VMS_CM_CLOSE_KIND_K5) \&\&|0) \&\& /* NEGCTL join-k5-close-withheld */|' "$_file";;

    join-k10-close-withheld)
        # `(d.kind == (uint8_t)VMS_CM_CLOSE_KIND_K10 &&` is unique in the file.
        sed -i 's|(d.kind == (uint8_t)VMS_CM_CLOSE_KIND_K10 \&\&|(0 \&\& /* NEGCTL join-k10-close-withheld */|' "$_file";;

    join-reply-to-the-join-target)
        # The ONE response transmit in this file (grep -c for
        # `j->ops->respond(` is 1): replaced with the pre-vms-e8b target send.
        # The envelope stamp above it is untouched, so the mutation changes the
        # DESTINATION and nothing else. Idempotency-safe: the edit consumes the
        # pattern, so a second apply matches nothing and cmd_apply reports
        # BROKEN FIXTURE.
        sed -i 's|\trc = j->ops->respond(j->ops->ctx, j->scratch, VMS_CM_BODY_LEN);|\trc = j->jops->send_msg(j->jops->ctx, j->cm_conid, j->scratch,\n\t\t\t       VMS_CM_BODY_LEN); /* NEGCTL join-reply-to-the-join-target: every answer leaves on the join target'"'"'s connection, whoever asked */|' "$_file";;

    join-lnm-db-not-applied)
        # The database walk's apply call -- the TAB-TAB indented one, unique in
        # this file (the per-operation path's is indented once).
        sed -i 's|		st = j->jops->lnm_apply(j->jops->ctx, \&j->lnm_op);|		st = 1u; /* NEGCTL join-lnm-db-not-applied */|' "$_file";;

    arm-dirrm-races-the-lookup)
        # The one call on the post path. The edit consumes its anchor.
        sed -i 's|^\tdlm_arm_dirrm_drop_for(d, p);|\t/* NEGCTL arm-dirrm-races-the-lookup */|' "$_file";;

    dlm-request-pid-cell-zeroed)
        # The ternary's PID arm, in the one builder that writes body[20:24] on
        # a request. The edit CONSUMES its anchor.
        sed -i 's|: req->req_pid);|: 0u);  /* NEGCTL dlm-request-pid-cell-zeroed */|' "$_file";;

    dlm-request-pid-not-read-from-pcb)
        # The one executive read of the owning PCB's EPID local half on the
        # post path -- re-anchored by rd vms-97c9 onto the composed form (the
        # vms_epid_compose call IS the PCB read now; the pre-97c9 anchor was
        # the bare vms_pid assignment). The edit CONSUMES its anchor: the
        # composed cell degenerates to the codec's zero refusal, exactly the
        # observable the pre-97c9 mutation had.
        sed -i 's|^        ? vms_epid_compose(vms_local_csid & 0xffffu, lock->proc->epid_local)$|        ? 0u /* NEGCTL dlm-request-pid-not-read-from-pcb */|' "$_file";;

    join-lnm-db-corrupt-unanswered)
        # The one answer call at the end of join_lnm_db_pulled(). The edit
        # CONSUMES its anchor (the call is no longer alone on its line), so a
        # second apply matches nothing and cmd_apply reports BROKEN FIXTURE.
        sed -i 's|^\t(void)join_lnm_db_answer(j);|\tif (outcome == (uint8_t)CNXMAN_LNM_DB_APPLIED) (void)join_lnm_db_answer(j); /* NEGCTL join-lnm-db-corrupt-unanswered */|' "$_file";;

    join-lnm-db-corrupt-not-reported)
        # The one call through the outcome op is unique in this file.
        sed -i 's|		j->jops->lnm_db_outcome(j->jops->ctx, outcome);|		{ } /* NEGCTL join-lnm-db-corrupt-not-reported */;|' "$_file";;

    lnm-unsync-still-serves)
        # The ONE place the rule lives (lnm_cluster_change_refused), so this
        # control covers the define and the delete path at once. The edit
        # consumes its anchor.
        sed -i 's%^           vms_lnm_cluster_unsync() != 0u;%           0; /* NEGCTL lnm-unsync-still-serves */%' "$_file";;

    join-lnm-answered-unapplied)
        # `if ((st & 1u) == 0u) {` is unique in this file.
        sed -i 's|if ((st \& 1u) == 0u) {|if (0 \&\& (st \& 1u) == 0u) { /* NEGCTL join-lnm-answered-unapplied */|' "$_file";;

    coord-0b05-read-as-record-ack)
        # The category gate in coord_event_of_response() is unique in this file.
        sed -i 's|	if (m->env.category != vms_wire_response_category(VMS_CM_CAT_CONFIG))|	if (0 \&\& m->env.category != vms_wire_response_category(VMS_CM_CAT_CONFIG)) /* NEGCTL coord-0b05-read-as-record-ack */|' "$_file";;

    advertise-relay-empty-cell)
        # Inside join_h_relay_if_member() only: its member gate always refuses,
        # which is the empty cell's behaviour with the handler still referenced.
        sed -i '/^static enum cnxman_join_rx join_h_relay_if_member(/,/^}/ s|if (!join_node_already_member(j)) {|if (1) { /* NEGCTL advertise-relay-empty-cell */|' "$_file";;

    coord-merge-waits-for-steps)
        # `if (coord_is_merge(c)) {` is unique in this file.
        sed -i 's|	if (coord_is_merge(c)) {|	if (0 \&\& coord_is_merge(c)) { /* NEGCTL coord-merge-waits-for-steps */|' "$_file";;

    barrier-merge-runs-steps)
        # The merge test in barrier_h_go() is unique in this file.
        sed -i 's|	if (b->open_seen \&\& b->open_rebuild == VMS_CM_REBUILD_MERGE) {|	if (0) { /* NEGCTL barrier-merge-runs-steps */|' "$_file";;

    coord-own-class-unrecorded)
        # `c->cl->club.own_tr_class = tr_class;` is unique in this file.
        sed -i 's|^	c->cl->club.own_tr_class = tr_class;$|	(void)tr_class; /* NEGCTL coord-own-class-unrecorded */|' "$_file";;

    csb-0b01-answer-ignores-join-order)
        # `requester->admitted_after_local != 0u,` is unique in this file.
        sed -i 's|requester->admitted_after_local != 0u,|1 /* NEGCTL csb-0b01-answer-ignores-join-order */,|' "$_file";;

    coord-removal-open-gate-disarmed)
        sed -i 's|if (!coord_open_is_grounded_for(c, subject_csb, 0)) {|if (0 \&\& !coord_open_is_grounded_for(c, subject_csb, 0)) { /* NEGCTL coord-removal-open-gate-disarmed */|' "$_file";;

    dlm-rm-owed-set-is-the-whole-club)
        # The pre-rd vms-083 seed, restored: every member of the club is
        # waited for, including one with no role in the tree at all.
        sed -i 's@^\tif (rm_club(f, csids) == 0u)$@\t{ uint32_t _i, _n = rm_club(f, csids); if (_n == 0u) return -1; for (_i = 0u; _i < _n; _i++) (void)rm_owed_add(f, t, csids[_i]); } /* NEGCTL dlm-rm-owed-set-is-the-whole-club */\n\tif (0)@' "$_file";;

    dlm-rm-held-before-the-last-end)
        # `t->n_done == t->n_owed` occurs once (rm_owed_complete).
        sed -i 's@^\treturn t->n_owed != 0u \&\& t->n_done == t->n_owed;$@\treturn t->n_done != 0u; /* NEGCTL dlm-rm-held-before-the-last-end */@' "$_file";;

    dlm-rm-held-to-a-member-that-reported-nothing)
        # rm_send_held's rule-W1 filter, the only test of `done[i]` against
        # REPORTED. Disarmed, the tree is announced to every member of the
        # owed set -- including one that has LEFT the cluster.
        sed -i 's@^\t\tif (t->done\[i\] != VMS_DLM_RM_OWED_REPORTED)$@\t\tif (0) /* NEGCTL dlm-rm-held-to-a-member-that-reported-nothing */@' "$_file";;

    dlm-rm-open-answered-when-refused)
        # rm_h_open's engine test: the call still happens and its answer is
        # thrown away, so the acknowledgement is staged whatever it said.
        sed -i 's@^\tif (!f->ops->adopt_open(f->ops->ctx, \&slot->tree)) {$@\t(void)f->ops->adopt_open(f->ops->ctx, \&slot->tree); if (0) { /* NEGCTL dlm-rm-open-answered-when-refused */@' "$_file";;

    dlm-rm-half-tree-left-adopted)
        # rm_abandon's body is made a no-op at its first statement (its
        # `undone` declaration, unique in this file), so the CALL SITE still
        # references it and the mutated tree builds clean under -Werror.
        sed -i 's@^\tuint32_t undone = 0u;$@\tuint32_t undone = 0u; if (1) { (void)undone; return; } /* NEGCTL dlm-rm-half-tree-left-adopted */@' "$_file";;

    dlm-rm-held-reported-though-unsent)
        # rm_complete's guard on the report. A comma expression, not a
        # self-comparison: `sent` stays read and -Wtautological-compare has
        # nothing to say.
        sed -i 's@^\tif (sent != 0u)$@\tif (((void)sent, 1)) /* NEGCTL dlm-rm-held-reported-though-unsent */@' "$_file";;

    dlm-0db-queue-read-from-modes)
        sed -i 's|^\tswitch (c->c110) {$|\tswitch (c->c30 == c->c31 ? 0x01u : 0x00u) { /* NEGCTL dlm-0db-queue-read-from-modes */|' "$_file";;

    dlm-0db-answer-ignores-body108)
        sed -i 's@^\tif (c108 != 0u)$@\tif (0 \&\& c108 != 0u) /* NEGCTL dlm-0db-answer-ignores-body108 */@' "$_file";;

    dlm-1b68-waiter-ended-at-departure)
        sed -i 's|^        if (dlm_proxy_survives_locked(p)) {$|        if (0 \&\& dlm_proxy_survives_locked(p)) { /* NEGCTL dlm-1b68-waiter-ended-at-departure */|' "$_file";;

    dlm-1b68-waiter-not-described)
        sed -i 's|^    return l->waiting ? dlm_proxy_survives_locked(l)$|    return l->waiting ? 0 /* NEGCTL dlm-1b68-waiter-not-described */|' "$_file";;

    dlm-1b68-waiter-granted-before-settle)
        sed -i 's|^    if (!vms_dlm_rebuild_hold)$|    if (1) /* NEGCTL dlm-1b68-waiter-granted-before-settle */|' "$_file";;

    dlm-1b68-survivor-never-ended)
        sed -i 's|^\tif (f->ops->rb_unsent != (uint32_t (\*)(void \*,$|\tif (0 \&\& f->ops->rb_unsent != (uint32_t (*)(void *, /* NEGCTL dlm-1b68-survivor-never-ended */|' "$_file";;

    dlm-5d6-rebuild-runs-in-quorum-hang)
        sed -i 's|^\tif (!f->rb_window_open \&\&$|\tif (0 \&\& !f->rb_window_open \&\& /* NEGCTL dlm-5d6-rebuild-runs-in-quorum-hang */|' "$_file";;

    dlm-5d6-hold-lifted-in-quorum-hang)
        sed -i 's|^    vms_dlm_rebuild_hold = hang ? 1 : 0;$|    vms_dlm_rebuild_hold = 0; (void)hang; /* NEGCTL dlm-5d6-hold-lifted-in-quorum-hang */|' "$_file";;

    dlm-1b68-survivor-block-dropped)
        sed -i 's|^\treturn r->settled \&\&$|\treturn 0 \&\& r->settled \&\& /* NEGCTL dlm-1b68-survivor-block-dropped */|' "$_file";;

    dlm-b4d-adopted-tree-dir-untold)
        # `        root->dir_told_csid = dir;` is unique (dlm_adopt_note_directory).
        sed -i 's|^        root->dir_told_csid = dir;$|        (void)0; /* NEGCTL dlm-b4d-adopted-tree-dir-untold */|' "$_file";;

    dlm-b4d-undirected-answers-you)
        # `\tif (directed_here)` is unique (vms_dlm_dir_lookup_directed).
        sed -i 's|^\tif (directed_here)$|\tif (1 \|\| directed_here) /* NEGCTL dlm-b4d-undirected-answers-you */|' "$_file";;

    dlm-966e-at-requester-refused)
        # The at-requester entry test is the only line of this shape.
        sed -i 's|^\t\t\t    e->master == requester) {$|\t\t\t    e->master == requester \&\& 0) { /* NEGCTL dlm-966e-at-requester-refused */|' "$_file";;

    dlm-966e-elsewhere-refused|dlm-966e-elsewhere-refused-fuzz)
        # ae84d1fc6's table: only a vector naming the requester answers from the entry.
        sed -i 's|^\t\t\t    e->master == requester) {$|\t\t\t    e->master == requester \&\& directed_here != VMS_DLM_DIR_ELSEWHERE) { /* NEGCTL dlm-966e-elsewhere-refused */|' "$_file";;

    dlm-b4d-undirected-answers-you-fuzz)
        sed -i 's|^\tif (directed_here)$|\tif (1 \|\| directed_here) /* NEGCTL dlm-b4d-undirected-answers-you-fuzz */|' "$_file";;

    dlm-rebuild-0xf9-not-adopted)
        # `if (g.outcome == (uint8_t)VMS_DLM_DIR_YOU_MASTER && t->await_root &&` is unique.
        sed -i 's|if (g.outcome == (uint8_t)VMS_DLM_DIR_YOU_MASTER \&\& t->await_root \&\&|if (0 \&\& g.outcome == (uint8_t)VMS_DLM_DIR_YOU_MASTER \&\& t->await_root \&\& /* NEGCTL dlm-rebuild-0xf9-not-adopted */|' "$_file";;

    dlm-rebuild-record-sent-as-op12)
        # `if (vms_dlm_rb_rec_build(&w, (r.hash_known` is unique.
        sed -i 's|if (vms_dlm_rb_rec_build(\&w, (r.hash_known|if (vms_dlm_rm_lock_rec_build(\&w, (r.hash_known|' "$_file";;

    dlm-rebuild-install-ignores-compat)
        # `ok = dup != NULL ||` is unique.
        sed -i 's#    ok = dup != NULL ||#    ok = 1 || dup != NULL || /* NEGCTL dlm-rebuild-install-ignores-compat */#' "$_file";;

    dlm-rebuild-sent-outside-the-step)
        # rm_rb_in_window()'s tab-indented if (f->rb_window_open) line is unique.
        sed -i 's|^\tif (f->rb_window_open)$|\tif (1) /* NEGCTL dlm-rebuild-sent-outside-the-step */|' "$_file";;

    dlm-rebuild-window-opens-early)
        # vms_dlm_rb_release_step()'s one return: every node takes the
        # WEIGHTED release. The edit consumes its anchor.
        sed -i 's|return own_lockdirwt != 0u ? VMS_DLM_RB_REL_WEIGHTED|return (own_lockdirwt + 1u) != 0u ? VMS_DLM_RB_REL_WEIGHTED /* NEGCTL dlm-rebuild-window-opens-early */|' "$_file";;

    dlm-rebuild-records-wait-past-release)
        # vms_dlm_rm_rb_barrier_released()'s kick, the TAB-indented one
        # directly after the "THE RECORDS GO NOW" comment: the window opens
        # and nothing is taken up in it. The edit consumes its anchor.
        sed -i '/THE RECORDS GO NOW/,/vms_dlm_rm_rb_kick(f);/ s|^\tvms_dlm_rm_rb_kick(f);$|\t/* NEGCTL dlm-rebuild-records-wait-past-release */|' "$_file";;

    barrier-step-not-held-for-own-rebuild)
        # barrier_h_release()'s hold: never taken. The edit consumes it.
        sed -i 's|\tif (barrier_rebuild_released(b, rel.step) != 0u) {|\tif (barrier_rebuild_released(b, rel.step) != 0u \&\& 0) { /* NEGCTL barrier-step-not-held-for-own-rebuild */|' "$_file";;

    coord-release-not-held-for-own-rebuild)
        # coord_rebuild_outstanding()'s own-records term: never counted.
        sed -i 's|\tif (c->dlm != NULL \&\& c->dlm->rebuild_outstanding != NULL)|\tif (0 \&\& c->dlm != NULL) /* NEGCTL coord-release-not-held-for-own-rebuild */|' "$_file";;

    dlm-rebuild-record-drops-the-granted-valblk)
        # `        if (seq_how == DLM_GRANT_SEQ_SET)` is unique.
        sed -i 's|^        if (seq_how == DLM_GRANT_SEQ_SET)$|        if (0 \&\& seq_how == DLM_GRANT_SEQ_SET) /* NEGCTL dlm-rebuild-record-drops-the-granted-valblk */|' "$_file";;

    dlm-f9-promotion-drops-the-valblk)
        # The promotion's seeding call is the only line that opens with it
        # and names lock->valblk.
        sed -i 's|^            dlm_rsb_take_rebuild_pair_locked(res, lock->valblk,$|            if (0) /* NEGCTL dlm-f9-promotion-drops-the-valblk */ dlm_rsb_take_rebuild_pair_locked(res, lock->valblk,|' "$_file";;

    dlm-rebuild-record-overwrites-a-later-pair)
        # The sequence guard in dlm_rsb_take_rebuild_pair_locked() is unique.
        sed -i 's|^    if (res->valblk_seq != 0u \&\& seq <= res->valblk_seq)$|    if (0 \&\& res->valblk_seq != 0u \&\& seq <= res->valblk_seq) /* NEGCTL dlm-rebuild-record-overwrites-a-later-pair */|' "$_file";;

    grant-notify-drops-the-valblk)
        # `	if (g->valblk_present) {` is unique in the codec.
        sed -i 's|^\tif (g->valblk_present) {$|\tif (0 \&\& g->valblk_present) { /* NEGCTL grant-notify-drops-the-valblk */|' "$_file";;

    dlm-rebuild-record-stale-seq-after-own-write)
        # `    if (post.write_valblk)` is unique.
        sed -i 's|^    if (post.write_valblk)$|    if (0 \&\& post.write_valblk) /* NEGCTL dlm-rebuild-record-stale-seq-after-own-write */|' "$_file";;

    dlm-rm-role-claimed-without-an-adoption)
        # rm_h_role's role read: the second arm of the only ternary here.
        sed -i 's@ST_OPEN) ? 1 : 0;$@ST_OPEN) ? 1 : 1; /* NEGCTL dlm-rm-role-claimed-without-an-adoption */@' "$_file";;

    dlm-adopt-parent-not-verified)
        # dlm_adopt_parent_res()'s condition spans two lines. Absorbing the
        # FIRST line's trailing `||` into `0 &&` disarms BOTH lineage checks
        # with one single-line sed: the second line then reads
        # `0 && plock->req_csid != ... || plock->resource == NULL) {`, and `&&`
        # binds tighter than `||`, so only the null-resource check survives.
        # `0 * gen` keeps `gen` used, so the mutated tree still builds clean.
        # This exact line (ending in `||` with nothing after) is unique.
        sed -i 's@^    if (plock->proxy || plock->adopt_gen != gen ||$@    if (plock->proxy || 0 * gen || /* NEGCTL dlm-adopt-parent-not-verified */ 0 \&\&@' "$_file";;

    dlm-adopt-abort-leaves-mastery)
        # `root->master_csid = prev;` is unique in this file (it sits inside
        # vms_lock_dlm_adopt_abort's emptiness test, at eight spaces). The
        # emptiness test itself is untouched -- only the restore it guards goes
        # away -- and `(void)prev;` keeps the mutated tree building clean.
        sed -i 's@^        root->master_csid = prev;$@        (void)prev; /* NEGCTL dlm-adopt-abort-leaves-mastery */@' "$_file";;

    dlm-adopt-unreported-not-counted)
        # Re-anchored by rd vms-ed5: the gap is no longer a counter of its own
        # but `completed` minus `reports`, so the way to silence it is to make
        # the READ answer zero. The subtraction occurs once.
        sed -i 's@^    return completed - reported;$@    (void)completed; (void)reported; return 0u; /* NEGCTL dlm-adopt-unreported-not-counted */@' "$_file";;

    dlm-adopt-lvb-zeroes-the-block)
        # `if (r->valblk_present)` appears twice (dlm_adopt_alloc_lkb's LKB
        # copy and dlm_adopt_link_lkb's RESOURCE write), so the edit is RANGE
        # anchored to dlm_adopt_link_lkb's body. A second apply finds no
        # `if (r->valblk_present)` left in the range and lands nothing, which
        # cmd_apply reports as a BROKEN FIXTURE.
        sed -i '/^static void dlm_adopt_link_lkb(/,/^}/ s@if (r->valblk_present)@if (1) /* NEGCTL dlm-adopt-lvb-zeroes-the-block */@' "$_file";;

    dlm-convert-by-name)
        # `return VMS_DLM_OP_CONVERT;` is unique (the dispatch's own mention
        # is a `case` label, not a return).
        sed -i 's@^        return VMS_DLM_OP_CONVERT;$@        return VMS_DLM_OP_ENQ; /* NEGCTL dlm-convert-by-name */@' "$_file";;

    dlm-departed-holder-locks-kept)
        # The sweep's one call into the release path is unique in the file
        # (vms_lock_dlm_release_csid_locks' other callers pass a counter).
        sed -i 's@^    (void)vms_lock_dlm_release_csid_locks(departed_csid, NULL);$@    (void)departed_csid; /* NEGCTL dlm-departed-holder-locks-kept */@' "$_file";;

    *)
        echo "host_defects.sh: unknown defect '$_d'" >&2
        return 1;;
    esac
}

cmd_list() { echo "$DEFECTS"; }

cmd_field() {
    [ $# -eq 2 ] || { echo "usage: host_defects.sh field <defect> <field>" >&2; return 2; }
    defect_field "$1" "$2"
}

# ---------------------------------------------------------------------------
# cmd_apply <defect> <src-root>...
#
# Applies the defect to every copy of every target file that exists under the
# given src roots, and PROVES the edit landed by comparing each file against a
# pristine copy taken immediately before the edit. An anchor that no longer
# matches is a BROKEN FIXTURE: the build must fail loudly rather than produce
# an unmutated binary that then "proves" the gate caught nothing.
# (Same shape as tests/qemu/facility_defects.sh's cmd_apply.)
# ---------------------------------------------------------------------------
cmd_apply() {
    [ $# -ge 2 ] || { echo "usage: host_defects.sh apply <defect> <src-root>..." >&2; return 2; }
    _d="$1"; shift

    # One read of the field, into a scratch file and back with the `read`
    # builtin: a $(...) per read costs a fork, and the self-test calls this
    # twice for every defect (rd vms-8c59).
    [ -n "${_hd_scratch:-}" ] || _hd_scratch=$(mktemp) || return 2
    defect_field "$_d" targets >"$_hd_scratch" || return 2
    _targets=""
    read -r _targets <"$_hd_scratch" || :

    command -v cmp >/dev/null 2>&1 || {
        echo "FATAL: cmp(1) unavailable -- cannot verify the injection landed" >&2
        return 3
    }

    _touched=0
    for _root in "$@"; do
        [ -d "$_root" ] || continue
        for _t in $_targets; do
            _f="$_root/$_t"
            [ -f "$_f" ] || continue
            cp "$_f" "$_f.negctl-pristine" || return 3
            apply_edit "$_f" "$_d" || return 3
            if cmp -s "$_f" "$_f.negctl-pristine"; then
                echo "FATAL: BROKEN FIXTURE (not a broken gate)." >&2
                echo "  defect '$_d' did not change $_f -- its sed anchor no longer matches." >&2
                echo "  The source moved; re-anchor the mutation in tests/cluster/host/host_defects.sh." >&2
                rm -f "$_f.negctl-pristine"
                return 3
            fi
            rm -f "$_f.negctl-pristine"
            echo "  injected '$_d' into $_f"
            _touched=$((_touched + 1))
        done
    done

    if [ "$_touched" -eq 0 ]; then
        echo "FATAL: BROKEN FIXTURE (not a broken gate)." >&2
        echo "  defect '$_d' names target(s) [$_targets] but none exist under: $*" >&2
        return 3
    fi
    return 0
}

# ---------------------------------------------------------------------------
# cmd_coverage (vms-181)
#
# "Every cluster-family TU this R1 host ladder OWNS (HOST_OWNED_UNITS,
# above) has a host-native negative control" -- the same translation-unit
# coverage idea as tests/qemu/facility_defects.sh's cmd_coverage section 1,
# but scoped to just the 31 TUs this ladder claims: THAT script floors
# "every executive facility"; this one only has to floor "the domain I said
# I owned". CAN-FAIL, hard-RED: HOST_OWNED_UNITS is compared against
# DEFECTS' own `targets` fields, not declared once and trusted, so adding an
# entry above with no matching defect turns this red immediately. See
# cmd_selftest's negative-control meta-check (INV-6) for the proof this can
# actually go red.
# ---------------------------------------------------------------------------
cmd_coverage() {
    _cov_all_targets=""
    for _cov_d in $DEFECTS; do
        _cov_all_targets="$_cov_all_targets $(defect_field "$_cov_d" targets)"
    done

    _cov_missing=""
    for _cov_u in $HOST_OWNED_UNITS; do
        case " $_cov_all_targets " in
            *" $_cov_u "*) ;;
            *) _cov_missing="$_cov_missing $_cov_u";;
        esac
    done

    if [ -n "$_cov_missing" ]; then
        echo "FAIL: HOST_OWNED_UNITS translation unit(s) with NO host-native negative control:$_cov_missing"
        return 1
    fi
    echo "PASS: every HOST_OWNED_UNITS translation unit is named by some defect's targets declaration"
    return 0
}

# ---------------------------------------------------------------------------
# cmd_selftest <repo-root>
#
# STATIC, like facility_defects.sh's own selftest: proves the sed anchor
# still matches the current tree (a real sed(1) run against a throwaway
# copy, then diffed) and that re-applying to the same copy is refused as a
# BROKEN FIXTURE rather than silently landing nothing. Does NOT compile or
# run anything -- that claim belongs to run_host_negctl.sh alone.
# ---------------------------------------------------------------------------
cmd_selftest() {
    [ $# -eq 1 ] || [ $# -eq 2 ] ||
        { echo "usage: host_defects.sh selftest <repo-root> [K/N|table]" >&2; return 2; }
    # rd vms-278: `K/N` runs only the per-defect injection checks of every
    # N-th defect starting at the K-th; `table` runs only the checks that read
    # the whole table (require_fail texts, the coverage negative control). So
    # ctest runs the ~1700-exec walk as N+1 parallel tests of ~1/N the work
    # each, which keeps every one inside its TIMEOUT on a loaded host however
    # many defects this file grows to. No argument: everything, as before.
    _st_k=1; _st_n=1; _st_do_defects=1; _st_do_table=1
    case "${2:-}" in
        "") ;;
        table) _st_do_defects=0;;
        [1-9]/[1-9]|[1-9]/[1-9][0-9]|[1-9][0-9]/[1-9][0-9])
            _st_k="${2%/*}"; _st_n="${2#*/}"; _st_do_table=0
            [ "$_st_k" -le "$_st_n" ] || { echo "selftest: shard $2: K > N" >&2; return 2; };;
        *) echo "selftest: bad selection '$2' (want K/N or table)" >&2; return 2;;
    esac
    _st_repo="$1"
    _st_root="$_st_repo/src"
    _st_tests="$_st_repo/tests/cluster/host"
    _st_tmp=$(mktemp -d) || return 2
    _st_rc=0

    _st_i=0
    for _st_d in $DEFECTS; do
        [ "$_st_do_defects" -eq 1 ] || break
        _st_i=$((_st_i + 1))
        [ $(( (_st_i - 1) % _st_n )) -eq $((_st_k - 1)) ] || continue
        # Field reads go through a scratch file and the `read` builtin, not a
        # $(...) each: six forks per defect were most of this loop's cost on a
        # loaded host (rd vms-8c59).
        for _st_fld in facility targets suites_red isolation why require_fail; do
            defect_field "$_st_d" "$_st_fld" >"$_st_tmp/field"
            _st_line=""
            IFS= read -r _st_line <"$_st_tmp/field" || :
            if [ -z "$_st_line" ]; then
                echo "FAIL: $_st_d: metadata field '$_st_fld' is empty"
                _st_rc=1
            fi
        done

        # rd vms-f297: the tree is copied ONCE (below the loop's first pass)
        # and each defect gets back pristine copies of exactly the files it
        # edits -- every target is a kernel-core file. Re-copying the whole of
        # kernel-core per defect made this self-test run ~20 s against its
        # 30 s ctest TIMEOUT and time out under a parallel ctest.
        if [ ! -d "$_st_tmp/tree/kernel-core" ]; then
            mkdir -p "$_st_tmp/tree"
            if ! cp -a "$_st_root/kernel-core" "$_st_tmp/tree/" 2>/dev/null; then
                echo "FAIL: cannot copy $_st_root/kernel-core for the self-test"
                rm -rf "$_st_tmp"
                return 2
            fi
        fi
        defect_field "$_st_d" targets >"$_st_tmp/field"
        _st_targets=""
        read -r _st_targets <"$_st_tmp/field" || :
        for _st_t in $_st_targets; do
            cp -p "$_st_root/$_st_t" "$_st_tmp/tree/$_st_t" 2>/dev/null || {
                echo "FAIL: $_st_d: target $_st_t is not a file under $_st_root"
                _st_rc=1
            }
        done

        if cmd_apply "$_st_d" "$_st_tmp/tree" >/dev/null 2>&1; then
            echo "  ok: $_st_d injects into the current tree"
        else
            echo "FAIL: $_st_d: its sed anchor no longer matches the source tree."
            echo "      The mutation would inject NOTHING and run_host_negctl.sh would then"
            echo "      certify a defect that was never applied. Re-anchor it."
            _st_rc=1
            continue
        fi

        # The re-apply's output goes to a scratch file and is matched with
        # shell builtins: a $(...) capture plus an echo|grep was a fork and
        # an exec per defect (rd vms-7a8e).
        if cmd_apply "$_st_d" "$_st_tmp/tree" >"$_st_tmp/reapply" 2>&1; then
            echo "FAIL: $_st_d: applying it TWICE succeeded. Either the mutation is repeatable"
            echo "      (so it is not the single minimal edit it claims to be) or the"
            echo "      injection-landed check never fires -- in which case a dead anchor"
            echo "      would be reported as a caught defect."
            _st_rc=1
        elif _st_out=""; IFS= read -r -d '' _st_out <"$_st_tmp/reapply" || :
             case "$_st_out" in *'BROKEN FIXTURE'*) true;; *) false;; esac; then
            echo "  ok: $_st_d: a no-op re-apply is reported as BROKEN FIXTURE (the check has teeth)"
        else
            echo "FAIL: $_st_d: re-apply failed, but not with BROKEN FIXTURE: $_st_out"
            _st_rc=1
        fi
    done


    # Every require_fail text has to EXIST literally in the suite source, or
    # the driver can never observe it and the manifest entry is a typo, not a
    # property. Loose normalisation (quotes/backslashes stripped, whitespace
    # collapsed) for the same reason facility_defects.sh's selftest does it:
    # this catches a typo, not a C parse. The (suite, defect, text) triples
    # are gathered with shell builtins and checked by ONE awk, instead of a
    # printf|tr|tr pipeline per text (rd vms-8c59).
    if [ "$_st_do_table" -eq 0 ]; then
        rm -rf "$_st_tmp"
        [ "$_st_rc" -eq 0 ] &&
            echo "PASS: shard $_st_k/$_st_n: every defect in it injects into the current tree and its re-apply is refused"
        return $_st_rc
    fi

    : >"$_st_tmp/needles"
    for _st_d in $DEFECTS; do
        defect_field "$_st_d" suites_red >"$_st_tmp/field"
        _st_suites=""
        read -r _st_suites <"$_st_tmp/field" || :
        defect_field "$_st_d" require_fail >"$_st_tmp/rf"
        for _st_suite_glob in $_st_suites; do
            _st_src="$_st_tests/$_st_suite_glob.c"
            # A tests/cluster/sim scenario target (test_sim_<x>) has its
            # source at tests/cluster/sim/scenarios/<x>.c (rd vms-1e58).
            case "$_st_suite_glob" in
            test_sim_*)
                [ -f "$_st_src" ] ||
                    _st_src="$_st_tests/../sim/scenarios/${_st_suite_glob#test_sim_}.c";;
            esac
            [ -f "$_st_src" ] || { echo "FAIL: $_st_d: suites_red names '$_st_suite_glob' but $_st_src does not exist"; _st_rc=1; continue; }
            while IFS= read -r _st_txt; do
                [ -n "$_st_txt" ] || continue
                printf '%s\t%s\t%s\n' "$_st_src" "$_st_d" "$_st_txt"
            done <"$_st_tmp/rf" >>"$_st_tmp/needles"
        done
    done
    awk -F '\t' '
        function norm(x) { gsub(/["\\]/, "", x); gsub(/ +/, " ", x); return x }
        {
            src = $1
            if (!(src in flat)) {
                body = ""
                while ((getline ln < src) > 0) body = body ln " "
                close(src)
                gsub(/\t/, " ", body)
                flat[src] = norm(body)
            }
            if (index(flat[src], norm($3)) == 0) {
                printf "FAIL: %s: require_fail text absent from %s: [%s]\n", $2, src, $3
                miss = 1
            }
        }
        END { exit miss }' "$_st_tmp/needles" || _st_rc=1

    rm -rf "$_st_tmp"

    # -----------------------------------------------------------------------
    # Negative control for cmd_coverage itself (vms-181, INV-6): a coverage
    # gate that has never been shown able to go red is exactly the
    # "tautology with printf calls" problem this file's own header opens
    # with. Run cmd_coverage's logic once with HOST_OWNED_UNITS augmented by
    # a path no defect could ever cover, and assert it (a) fails and
    # (b) names that exact path. Run inside a subshell so the augmented list
    # never leaks into the real HOST_OWNED_UNITS anything else here reads.
    # -----------------------------------------------------------------------
    _st_bogus="kernel-core/__negctl_bogus__.c"
    _st_cov_out=$( (HOST_OWNED_UNITS="$HOST_OWNED_UNITS
$_st_bogus"; cmd_coverage) 2>&1 )
    _st_cov_rc=$?
    if [ "$_st_cov_rc" -eq 0 ]; then
        echo "FAIL: cmd_coverage did not go red when HOST_OWNED_UNITS was augmented with a"
        echo "      path no defect could ever cover ($_st_bogus) -- the coverage check has no teeth."
        _st_rc=1
    elif ! printf '%s' "$_st_cov_out" | grep -qF "$_st_bogus"; then
        echo "FAIL: cmd_coverage went red under the augmented HOST_OWNED_UNITS, but its"
        echo "      output did not name $_st_bogus -- it failed for the wrong reason."
        _st_rc=1
    else
        echo "  ok: cmd_coverage's own negative control fires (a bogus owned unit reddens it, named)"
    fi

    if [ "$_st_rc" -eq 0 ]; then
        echo "PASS: every defect's sed mutation injects into the current tree (executed,"
        echo "      real sed, before/after bytes compared, on a throwaway copy), its injection-landed check"
        echo "      demonstrably fires on a no-op re-apply, every require_fail text"
        echo "      appears literally in its suite's source (a text search, not a run --"
        echo "      only run_host_negctl.sh actually builds and runs anything), and"
        echo "      cmd_coverage's own negative control (vms-181) is proven able to fire."
    fi
    return $_st_rc
}

case "${1:-}" in
    list)     shift; cmd_list "$@";;
    field)    shift; cmd_field "$@";;
    apply)    shift; cmd_apply "$@";;
    owned)    shift; cmd_owned "$@";;
    coverage) shift; cmd_coverage "$@";;
    selftest) shift; cmd_selftest "$@";;
    *)  echo "usage: host_defects.sh {list|field|apply|owned|coverage|selftest} ..." >&2; exit 2;;
esac
