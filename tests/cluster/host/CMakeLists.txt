# tests/cluster/host - the R1 host rung for the executive-resident VMScluster
# stack. Everything here builds with a plain host C compiler against
# src/kernel-core ALONE (no src/kernel, no src/kernel-netbsd, no kernel
# headers), so R1 is a sub-second host loop rather than a QEMU boot
# (design docs/design-faithful-cluster-executive.md sec 3.9 test-ladder rung 1).
# `ctest -R cluster_host` selects every test in this directory.
#
# Two groups, from FC-P0.1 (the seam/interface contract) and FC-P0.6 (the codec):
#   - the codec host tests (FC-P0.6): vms_cluster_codec.c + fixture loader.
#   - the pure-header host-includability proof (FC-P0.1): each inter-layer header
#     compiled alone, plus an aggregate smoke.

# ---- FC-P0.6: the wire codec, built with NO kernel headers (plain stdint.h) ----
# FC-P0.7 (HELLO/SOLICIT) adds its OWN vms_cluster_codec_<family>.c TU rather
# than growing the shared vms_cluster_codec.c -- every later harvest item
# (P1.1 VC, P2.1 SCS, P3.1 CM, P4.5 DLM, P6.2 MSCP) does the same, so they can
# land in parallel with only a one-line addition here, never a shared-file
# merge conflict.
add_library(cluster_host_codec STATIC
    ${CMAKE_SOURCE_DIR}/src/kernel-core/vms_cluster_codec.c
    ${CMAKE_SOURCE_DIR}/src/kernel-core/vms_cluster_codec_hello.c
    ${CMAKE_SOURCE_DIR}/src/kernel-core/vms_cluster_codec_vc.c
    ${CMAKE_SOURCE_DIR}/src/kernel-core/vms_cluster_codec_dlm.c
    # rd vms-66fe: the DLM resource-name hash, determined black-box from the
    # values real VMS puts on the wire (Baron's ruling on rd vms-dc2). Pure
    # arithmetic over fields a caller has already parsed -- no wire offsets, no
    # seam, no allocation -- so it builds on exactly the codec TUs' terms.
    ${CMAKE_SOURCE_DIR}/src/kernel-core/vms_dlm_hash.c
    ${CMAKE_SOURCE_DIR}/src/kernel-core/vms_cluster_codec_scs.c
    ${CMAKE_SOURCE_DIR}/src/kernel-core/vms_cluster_codec_cm.c
    ${CMAKE_SOURCE_DIR}/src/kernel-core/vms_cluster_codec_mscp.c
    # FC-P6.1: the SCA block-data-transfer header -- the PORT's third service,
    # not an SCS class and not a SYSAP body, so it gets its own family TU on
    # exactly the terms every sibling harvest file got.
    ${CMAKE_SOURCE_DIR}/src/kernel-core/vms_cluster_codec_blk.c
    # FC-P3.4: the MSCP disk-client discovery FSM is PURE (no seam call, no
    # kernel headers -- see vms_mscp_cl_fsm.h), so it builds on exactly the
    # same terms as the codec TUs above rather than needing its own
    # -DOVMX_CLUSTER_HOST library.
    ${CMAKE_SOURCE_DIR}/src/kernel-core/vms_mscp_cl_fsm.c
)
target_include_directories(cluster_host_codec PUBLIC
    ${CMAKE_SOURCE_DIR}/src/kernel-core
)
# No kernel headers, no OVMX_KBACKEND_* define: the plain stdint.h path in
# vms_cluster_codec.h sec "Fixed-width integer vocabulary".

add_library(cluster_host_fixture STATIC
    cluster_fixture.c
    cluster_sha256.c
)
target_include_directories(cluster_host_fixture PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

# Absolute paths baked in at configure time -- host tests only, never shipped.
set(OVMX_CLUSTER_FIXTURE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
set(OVMX_CLUSTER_CLEANROOM_MANIFEST
    "${CMAKE_SOURCE_DIR}/docs/clean-room/reference-captures.sha256")
# rd vms-9c95: the DLM name-hash corpus is a TSV of real-VAX wire values and
# lives with the other cluster fixtures one level up, not in this directory's
# frame-specimen set.
set(OVMX_DLM_HASH_DIR "${CMAKE_SOURCE_DIR}/tests/cluster/fixtures")
# rd vms-c6e leg 2: the driven run's PREDICTION file. Not a fixture of captured
# values -- it is what this tree says the VAX will do, and this build checks it
# against the C function so the lab is scored against the product, not a
# Python lookalike.
set(OVMX_C6E_RUN_DIR
    "${CMAKE_SOURCE_DIR}/tests/lab/captures/vms-c6e-heldout-20261008")

function(cluster_host_test name)
    add_executable(${name} ${ARGN})
    target_link_libraries(${name} PRIVATE
        cluster_host_codec
        cluster_host_fixture
    )
    target_compile_definitions(${name} PRIVATE
        OVMX_FIXTURE_DIR="${OVMX_CLUSTER_FIXTURE_DIR}"
        OVMX_CLEANROOM_MANIFEST="${OVMX_CLUSTER_CLEANROOM_MANIFEST}"
        OVMX_DLM_HASH_DIR="${OVMX_DLM_HASH_DIR}"
        OVMX_C6E_RUN_DIR="${OVMX_C6E_RUN_DIR}"
    )
    add_test(NAME cluster_host_${name} COMMAND ${name})
    set_tests_properties(cluster_host_${name} PROPERTIES
        LABELS "unit;cluster;codec"
        TIMEOUT 30
    )
endfunction()

cluster_host_test(test_codec_wire       test_codec_wire.c)
cluster_host_test(test_codec_classify   test_codec_classify.c)
cluster_host_test(test_codec_allowlist  test_codec_allowlist.c)
cluster_host_test(test_fixture_loader   test_fixture_loader.c)
cluster_host_test(test_codec_roundtrip  test_codec_roundtrip.c)
cluster_host_test(fuzz_codec_seed       fuzz_codec_seed.c)
cluster_host_test(test_codec_hello      test_codec_hello.c)
cluster_host_test(test_codec_vc         test_codec_vc.c)
cluster_host_test(test_codec_dlm        test_codec_dlm.c)
# rd vms-380: lock-tree remastering on the wire (0e/0f/10/11/12/13/14), every
# positive assertion byte-exact against a real VAX V7.3 frame, plus a held-out
# topology and one negative control per cell the codec decides.
cluster_host_test(test_codec_remaster   test_codec_remaster.c)
# rd vms-20c: the op-0x0d record decoded and REBUILT against every real record
# in four uncompressed captures (1592 records, 2- and 3-node, VAX and OVMX
# receivers): the cited span byte-identical, zero elsewhere, and the hash at
# body[128:132] equal to the product's vms_dlm_name_hash of the identity.
cluster_host_test(test_codec_dirreg     test_codec_dirreg.c)
target_compile_definitions(test_codec_dirreg PRIVATE
    OVMX_CAPTURE_DIR="${CMAKE_SOURCE_DIR}/tests/lab/captures")
# rd vms-380 RA8 / rd vms-6ad1 RA7: score a FRESH remaster capture with the
# SHIPPING builders, so a held-out proof tests the codec and not a script that
# re-implements it. Reads `remaster_census.py --pairs` on stdin. Not a ctest --
# it needs a capture -- but it is built with the suite so it cannot rot.
add_executable(score_remaster score_remaster.c)
target_include_directories(score_remaster PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(score_remaster PRIVATE cluster_host_codec)
# rd vms-66fe / vms-c6e: the derived resource-name hash against 1216 values
# real OpenVMS VAX nodes put on the wire -- derivation split AND the held-out
# split frozen before the derivation began.
cluster_host_test(test_dlm_hash         test_dlm_hash.c)
# rd vms-326: the RMS FILE-ACCESS lock's name, built from a file id and a volume
# label and checked BYTE-FOR-BYTE against eight real VAX frames (named by
# capture and frame number), plus the properties that make it a cluster-wide
# file identity -- two volumes are two resources, a C string of the name is
# SEVEN bytes of twenty-six -- and the refusals: no label, no name (INV-6: the
# executive invents no volume).
cluster_host_test(test_rms_lockname     test_rms_lockname.c)
# rd vms-97c9: the cluster-visible EPID at body[20:24] -- the census-pinned
# form (re-measured 2026-12-07: 21,269 pid-form op-0x01 cells, zero invariant
# violations), the allocator policy, and the refusal cells: an inexpressible
# slot is never truncated by modulo, an unobserved low word is never minted,
# and every minted id passes the census tool's own pid-shaped predicate.
cluster_host_test(test_dlm_epid         test_dlm_epid.c)
cluster_host_test(test_dlm_epid_negctl  test_dlm_epid_negctl.c)

# rd vms-5339: never-crash-a-peer fuzz of the DLM (+ CM PARAMS) wire decoders.
# To catch an over-read INSIDE the codec, the codec itself must be sanitizer-
# instrumented, so this builds a TWIN of the codec sources WITH
# -fsanitize=address,undefined (guarded -- a musl/freestanding cross may lack
# the runtime) and links the fuzz against that twin, leaving the shared
# cluster_host_codec (used by every other test) untouched. Where the sanitizer
# is unavailable the fuzz still runs against the plain codec (exact-sized malloc
# still bounds each input); the sanitizer turns an over-read into a HARD failure.
include(CheckCSourceCompiles)
set(_dlmfz_save "${CMAKE_REQUIRED_FLAGS}")
set(CMAKE_REQUIRED_FLAGS "-fsanitize=address,undefined")
check_c_source_compiles("int main(void){return 0;}" OVMX_CLUSTER_FUZZ_SANITIZE_OK)
set(CMAKE_REQUIRED_FLAGS "${_dlmfz_save}")

add_executable(fuzz_codec_dlm fuzz_codec_dlm.c)
target_include_directories(fuzz_codec_dlm PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
if(OVMX_CLUSTER_FUZZ_SANITIZE_OK)
    add_library(cluster_host_codec_fuzzsan STATIC
        ${CMAKE_SOURCE_DIR}/src/kernel-core/vms_cluster_codec.c
        ${CMAKE_SOURCE_DIR}/src/kernel-core/vms_cluster_codec_hello.c
        ${CMAKE_SOURCE_DIR}/src/kernel-core/vms_cluster_codec_vc.c
        ${CMAKE_SOURCE_DIR}/src/kernel-core/vms_cluster_codec_dlm.c
        ${CMAKE_SOURCE_DIR}/src/kernel-core/vms_cluster_codec_scs.c
        ${CMAKE_SOURCE_DIR}/src/kernel-core/vms_cluster_codec_cm.c
        ${CMAKE_SOURCE_DIR}/src/kernel-core/vms_cluster_codec_mscp.c
        ${CMAKE_SOURCE_DIR}/src/kernel-core/vms_cluster_codec_blk.c
        ${CMAKE_SOURCE_DIR}/src/kernel-core/vms_mscp_cl_fsm.c
    )
    target_include_directories(cluster_host_codec_fuzzsan PUBLIC
        ${CMAKE_SOURCE_DIR}/src/kernel-core)
    target_compile_options(cluster_host_codec_fuzzsan PRIVATE -fsanitize=address,undefined)
    target_compile_options(fuzz_codec_dlm PRIVATE -fsanitize=address,undefined)
    target_link_options(fuzz_codec_dlm PRIVATE -fsanitize=address,undefined)
    target_link_libraries(fuzz_codec_dlm PRIVATE cluster_host_codec_fuzzsan)
else()
    target_link_libraries(fuzz_codec_dlm PRIVATE cluster_host_codec)
endif()
add_test(NAME cluster_host_fuzz_codec_dlm COMMAND fuzz_codec_dlm)
set_tests_properties(cluster_host_fuzz_codec_dlm PROPERTIES
    LABELS "unit;cluster;codec;fuzz" TIMEOUT 180)

# rd vms-5339 (cont.): the REST of the untrusted peer-receive decode surface
# (hello / scs / cm / vc / blk), each an independent never-crash-a-peer gate
# linking the SAME sanitizer twin defined above (or the plain codec where the
# sanitizer runtime is unavailable). Shared helpers: fuzz_common.h.
function(cluster_host_fuzz name)
    add_executable(${name} ${name}.c)
    target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    # cluster_host_fixture provides the valid-frame corpus the frame+fi fuzzers
    # seed from (fz_fixture_frame_fuzz); the defs point it at the fixture dir +
    # clean-room manifest, exactly as cluster_host_test does.
    target_link_libraries(${name} PRIVATE cluster_host_fixture)
    target_compile_definitions(${name} PRIVATE
        OVMX_FIXTURE_DIR="${OVMX_CLUSTER_FIXTURE_DIR}"
        OVMX_CLEANROOM_MANIFEST="${OVMX_CLUSTER_CLEANROOM_MANIFEST}")
    if(OVMX_CLUSTER_FUZZ_SANITIZE_OK)
        target_compile_options(${name} PRIVATE -fsanitize=address,undefined)
        target_link_options(${name} PRIVATE -fsanitize=address,undefined)
        target_link_libraries(${name} PRIVATE cluster_host_codec_fuzzsan)
    else()
        target_link_libraries(${name} PRIVATE cluster_host_codec)
    endif()
    add_test(NAME cluster_host_${name} COMMAND ${name})
    set_tests_properties(cluster_host_${name} PROPERTIES
        LABELS "unit;cluster;codec;fuzz" TIMEOUT 180)
endfunction()

cluster_host_fuzz(fuzz_codec_hello)
cluster_host_fuzz(fuzz_codec_scs)
cluster_host_fuzz(fuzz_codec_cm)
cluster_host_fuzz(fuzz_codec_vc)
cluster_host_fuzz(fuzz_codec_blk)

# rd vms-b4d: the directory half of the op-0x01 RECEIVE path -- identity
# parse, the shipping directory table asked WITH the vector's answer, and the
# answer builder -- fuzzed with random bodies, table state and directed-ness.
# The table TU is compiled into the fuzz itself so the sanitizer covers it.
# The table TU is its OWN object library rather than a source of the fuzz
# target: cluster_host_fuzz's quoted -DOVMX_FIXTURE_DIR="..." would otherwise
# land in vms_dlm_dir.c's compile command as a backslash escape, which the
# product-TU census (kif_caller_census) refuses to word-split.
add_library(cluster_host_dlm_dir_fuzz OBJECT
    ${CMAKE_SOURCE_DIR}/src/kernel-core/vms_dlm_dir.c)
target_include_directories(cluster_host_dlm_dir_fuzz PRIVATE
    ${CMAKE_SOURCE_DIR}/src/kernel-core)
target_compile_definitions(cluster_host_dlm_dir_fuzz PRIVATE OVMX_CLUSTER_HOST)
if(OVMX_CLUSTER_FUZZ_SANITIZE_OK)
    target_compile_options(cluster_host_dlm_dir_fuzz PRIVATE
        -fsanitize=address,undefined)
endif()
cluster_host_fuzz(fuzz_dlm_dir_directed)
target_sources(fuzz_dlm_dir_directed PRIVATE
    $<TARGET_OBJECTS:cluster_host_dlm_dir_fuzz>)
target_include_directories(fuzz_dlm_dir_directed PRIVATE
    ${CMAKE_SOURCE_DIR}/src/kernel-core)
target_compile_definitions(fuzz_dlm_dir_directed PRIVATE OVMX_CLUSTER_HOST)
set_tests_properties(cluster_host_fuzz_dlm_dir_directed PROPERTIES
    LABELS "unit;cluster;codec;fuzz;dlm" TIMEOUT 180)

# rd vms-fdeb: the RECEIVE side of a master's directory re-registration -- what
# a peer's 82/0d (or any body that reaches vms_dlm_rm_dr_answer) does to the
# shipping remaster table, which is compiled into the fuzz with the sanitizers
# (its own object library, for the same reason as cluster_host_dlm_dir_fuzz).
add_library(cluster_host_dlm_rm_fuzz OBJECT
    ${CMAKE_SOURCE_DIR}/src/kernel-core/vms_dlm_rm_fsm.c
    # rd vms-5b7b: the rm table's frames carry the PROVEN hash cell
    # (vms_dlm_name_hash_proven) -- a pure TU, sanitized with the table.
    ${CMAKE_SOURCE_DIR}/src/kernel-core/vms_dlm_hash.c)
target_include_directories(cluster_host_dlm_rm_fuzz PRIVATE
    ${CMAKE_SOURCE_DIR}/src/kernel-core)
target_compile_definitions(cluster_host_dlm_rm_fuzz PRIVATE OVMX_CLUSTER_HOST)
if(OVMX_CLUSTER_FUZZ_SANITIZE_OK)
    target_compile_options(cluster_host_dlm_rm_fuzz PRIVATE
        -fsanitize=address,undefined)
endif()
cluster_host_fuzz(fuzz_dlm_dirreg_answer)
target_sources(fuzz_dlm_dirreg_answer PRIVATE
    $<TARGET_OBJECTS:cluster_host_dlm_rm_fuzz>)
target_include_directories(fuzz_dlm_dirreg_answer PRIVATE
    ${CMAKE_SOURCE_DIR}/src/kernel-core)
target_compile_definitions(fuzz_dlm_dirreg_answer PRIVATE OVMX_CLUSTER_HOST)
set_tests_properties(cluster_host_fuzz_dlm_dirreg_answer PROPERTIES
    LABELS "unit;cluster;codec;fuzz;dlm" TIMEOUT 180)

# ---- FC-P3.6: the CLUB/CSB model, the ten-state ladder, the reconnect FSM ----
# Built from src/kernel-core with -DOVMX_CLUSTER_HOST -- the SAME sources both
# kmods compile, with no kernel headers and no seam. That is the whole point of
# the pure-TU rule (design sec 3.9): a twenty-second RECNXINTERVAL window is
# exercised here in microseconds on an injected clock, instead of only against a
# live VAX at rung 5.
set(OVMX_CLUSTER_CORE_DIR ${CMAKE_SOURCE_DIR}/src/kernel-core)

# FC-P3.5 joins on the same terms and adds one dependency: the barrier FSM
# reads and builds its frames ONLY through the FC-P3.1 CM codec (design sec 3.9
# rule 2 -- no raw wire offset outside a codec TU), so this library links
# cluster_host_codec. The codec TUs take their fixed-width types from
# vms_wire_types.h, whose host branch is plain <stdint.h>, so mixing them with
# the -DOVMX_CLUSTER_HOST layer sources is a link, not a compatibility problem.
add_library(cluster_host_cnxman STATIC
    ${OVMX_CLUSTER_CORE_DIR}/vms_cnxman_csb.c
    ${OVMX_CLUSTER_CORE_DIR}/vms_cnxman_recnx_fsm.c
    ${OVMX_CLUSTER_CORE_DIR}/vms_cnxman_quorum.c   # FC-P3.7
    ${OVMX_CLUSTER_CORE_DIR}/vms_cluster_api.c      # FC-P3.7
    ${OVMX_CLUSTER_CORE_DIR}/vms_cluster_sysgen.c   # FC-P0.10
    ${OVMX_CLUSTER_CORE_DIR}/vms_cnxman_phase2.c    # FC-P3.5 + FC-P3.12
    ${OVMX_CLUSTER_CORE_DIR}/vms_cnxman_barrier_fsm.c
    ${OVMX_CLUSTER_CORE_DIR}/vms_cnxman_coord_fsm.c # FC-P3.12
    # FC-P3.3: the join. It drives FC-P3.4's MSCP discovery FSM, which lives
    # in cluster_host_codec (it is a pure codec-level TU), and hands off to
    # FC-P3.5's barrier, which is already in this library.
    ${OVMX_CLUSTER_CORE_DIR}/vms_cnxman_join_fsm.c  # FC-P3.3
    # E69: the join's transition ring. A pure TU on the same terms (no seam,
    # no allocation, no clock) that the join records into and the
    # CLUSTER_DIAG_JOIN ioctl reads back; it joins THIS library because the
    # join FSM references it directly.
    ${OVMX_CLUSTER_CORE_DIR}/vms_cnxman_diag.c      # E69
    # FC-P4.3: the Lock Directory Weight Vector. A pure TU on exactly the
    # same terms (no seam call, no allocation, no clock), and it joins THIS
    # library rather than getting its own because Phase 2's commit and both
    # transition FSMs call it -- the vector is connection-manager state.
    ${OVMX_CLUSTER_CORE_DIR}/vms_dlm_ldwv.c        # FC-P4.3
    # rd vms-8219: the lock directory's ENTRIES, the vector's companion. Pure
    # on the same terms (no seam, no allocation, no clock).
    ${OVMX_CLUSTER_CORE_DIR}/vms_dlm_dir.c         # rd vms-8219
    # rd vms-b5b0: the ECHO GUARD -- "this node will not answer the same
    # request from the same system the same way without end". Pure on the same
    # terms (no seam, no allocation, no clock), which is what lets the REAL
    # 65,000-frame storm drive it in a host test.
    ${OVMX_CLUSTER_CORE_DIR}/vms_dlm_echo_guard.c  # rd vms-b5b0
    # rd vms-f87: THE REQUESTS THIS MASTER OWES AN ANSWER -- kept so the
    # deferred grant can be the requester's OWN frame echoed back. Pure on the
    # same terms (no seam, no allocation, no clock).
    ${OVMX_CLUSTER_CORE_DIR}/vms_dlm_pending.c     # rd vms-f87
)
target_include_directories(cluster_host_cnxman PUBLIC ${OVMX_CLUSTER_CORE_DIR})
target_compile_definitions(cluster_host_cnxman PUBLIC OVMX_CLUSTER_HOST)
target_link_libraries(cluster_host_cnxman PUBLIC cluster_host_codec)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(cluster_host_cnxman PRIVATE -Wall -Wextra -Werror)
endif()

function(cluster_host_cnxman_test name)
    add_executable(${name} ${ARGN})
    # rd vms-4f0: the fixture loader too, so an FSM test can assert what it
    # emits against a REAL captured frame (with the loader's own chain-of-
    # custody check against docs/clean-room/reference-captures.sha256) rather
    # than against a composed expectation it wrote itself.
    target_link_libraries(${name} PRIVATE cluster_host_cnxman
                                          cluster_host_fixture)
    target_compile_definitions(${name} PRIVATE
        OVMX_FIXTURE_DIR="${OVMX_CLUSTER_FIXTURE_DIR}"
        OVMX_CLEANROOM_MANIFEST="${OVMX_CLUSTER_CLEANROOM_MANIFEST}"
    )
    target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${name} PRIVATE -Wall -Wextra -Werror)
    endif()
    add_test(NAME cluster_host_${name} COMMAND ${name})
    set_tests_properties(cluster_host_${name} PROPERTIES
        LABELS "unit;cluster;cluster_host;cnxman"
        TIMEOUT 30
    )
endfunction()

cluster_host_cnxman_test(test_cnxman_csb     test_cnxman_csb.c)
cluster_host_cnxman_test(test_cnxman_recnx   test_cnxman_recnx.c)
# vms_frame_compose.c is the FC-P3.15-demoted test-only full-frame composer
# (design sec 3.2.4): no production TU includes it, so it is a per-test
# source here, never a kernel-core object.
cluster_host_cnxman_test(test_cnxman_barrier test_cnxman_barrier.c vms_frame_compose.c)  # FC-P3.5
cluster_host_cnxman_test(test_cnxman_coord   test_cnxman_coord.c vms_frame_compose.c)    # FC-P3.12
# rd vms-c06: the two halves of a transition CLOSED ON EACH OTHER -- the real
# coordinator FSM and the real participant barrier FSM exchanging only bodies
# they originated themselves. No composed frames, so no vms_frame_compose.c.
cluster_host_cnxman_test(test_cnxman_barrier_loop test_cnxman_barrier_loop.c)   # vms-c06
# FC-P3.3: the join. Same terms; it also needs the MSCP end-message builders
# (already in cluster_host_codec, which cluster_host_cnxman links).
cluster_host_cnxman_test(test_cnxman_join    test_cnxman_join.c vms_frame_compose.c)     # FC-P3.3

# E69: the join's transition ring, and the two copies of its name tables. The
# test includes the USERLAND dumper's own table header (tools/cnxtrace_names.h)
# alongside the executive's renderers and compares them ordinal by ordinal, so
# the one thing nothing else can catch -- a name that drifted between the
# executive and the image that prints it -- is a red host test.
cluster_host_cnxman_test(test_cnxman_diag    test_cnxman_diag.c)                          # E69
target_include_directories(test_cnxman_diag PRIVATE ${CMAKE_SOURCE_DIR}/tools)

# FC-P4.3's R1: the Lock Directory Weight Vector against the published worked
# example (Davis p. 6-33), the all-zero-weight rule, own-entries-0, CSV-index
# order over real CSBs, the `hash16 mod n` index rule, and the two refusals
# (mixed/unknown weights, capacity). Pure, so it runs in milliseconds.
cluster_host_cnxman_test(test_dlm_ldwv test_dlm_ldwv.c)

# rd vms-8219: the lock directory's entries and the directory-role codec (the
# identity a lookup/removal/registration carries, and the 0xf9/0xf8 answer),
# against REAL frames from a private V7.3 cluster whose directory node was VAX1.
cluster_host_cnxman_test(test_dlm_dir test_dlm_dir.c)

# rd vms-b5b0: the ECHO GUARD, driven by the REAL 65,356-frame request storm
# (the two captured frames ride as fixtures, so the test runs on the bytes that
# caused it and not on a retelling of them).
cluster_host_cnxman_test(test_dlm_echo_guard test_dlm_echo_guard.c)

# rd vms-f87: the unanswered-request table the deferred grant is built from.
cluster_host_cnxman_test(test_dlm_pending test_dlm_pending.c)

# rd vms-1ee: the DLM's WIRE ARM (vms_dlm_scs.c). The arm itself is not
# host-linkable (exec_kbackend.h + the fork API, test_cnxman_glue.c's own
# precedent), so this is the two-proof shape: the TRUST ANCHOR the split-brain
# gate reads, driven against the real vms_cnxman_csb.c derivation, and the
# WIRING + ITS ORDER read out of the three shipping files that carry it.
# rd vms-966e: the real VAX's op-0x01 at barrier step 0x0a -- sent under the
# vector the running join replaced, for a lock this node told it "you master
# it" -- is answered from the entry (the shipping CLUB, Phase 2 vector,
# directory table and codec, on the committed demo frames).
cluster_host_cnxman_test(test_dlm_transition_enq test_dlm_transition_enq.c)
set_tests_properties(cluster_host_test_dlm_transition_enq PROPERTIES
    LABELS "unit;cluster;cluster_host;cnxman;lock;dlm")

cluster_host_cnxman_test(test_dlm_scs_arm test_dlm_scs_arm.c)
target_compile_definitions(test_dlm_scs_arm PRIVATE
    OVMX_KCORE_DIR="${OVMX_CLUSTER_CORE_DIR}"
    # The TWO hand-maintained copies of the diagnostic row ABI (rd vms-025 put
    # a field in its pad byte): the Linux rind's src/kernel/vms_ioctl.h and the
    # NetBSD-vax rind's src/kernel-netbsd/vms_lock_nb.h. Neither leg's compiler
    # sees the other, so their agreement is scanned here.
    OVMX_KLINUX_DIR="${CMAKE_SOURCE_DIR}/src/kernel"
    OVMX_KNETBSD_DIR="${CMAKE_SOURCE_DIR}/src/kernel-netbsd"
)

# FC-P3.15's own done-condition: prove NO CNXMAN TU writes below body offset 0
# (design sec 3.2.4 ruling E1). OVMX_KCORE_DIR lets the test open the real
# src/kernel-core/*.c sources for the source-level scan (proof 2/3) -- a real
# gate against the SHIPPING translation units, not a copy.
cluster_host_cnxman_test(test_cnxman_body_level test_cnxman_body_level.c)
target_compile_definitions(test_cnxman_body_level PRIVATE
    OVMX_KCORE_DIR="${OVMX_CLUSTER_CORE_DIR}"
)

# FC-P3.8: the connection manager's GLUE (vms_cnxman.c). Not host-linkable
# (it names exec_kbackend.h and the FC-P0.5 fork API, test_scs_glue_conn.c's
# own precedent) -- this drives the pure layers it wires together plus a
# byte-for-byte reproduction of its own small algorithm (E3's preload, the
# membership diff), then source-scans the shipped file for the bindings.
cluster_host_cnxman_test(test_cnxman_glue test_cnxman_glue.c vms_frame_compose.c)
target_compile_definitions(test_cnxman_glue PRIVATE
    OVMX_KCORE_DIR="${OVMX_CLUSTER_CORE_DIR}"
)

# FC-P3.9's own R1 (boot integration + the E35/E36 wiring). Same two-proof
# shape as test_cnxman_glue above -- the algorithm against the real CLUB/CSB
# objects, then the WIRING read out of the four shipping files that carry it.
# It reads more than kernel-core, because the boot integration is a chain that
# crosses three layers: the connection-manager glue and the ioctl handler
# (kernel-core), STARTUP.EXE's own step ordering (ovmx_init), and SHOW
# CLUSTER (DCL). Reading only one end would let the other end drift.
cluster_host_cnxman_test(test_cnxman_boot test_cnxman_boot.c)
target_compile_definitions(test_cnxman_boot PRIVATE
    OVMX_KCORE_DIR="${OVMX_CLUSTER_CORE_DIR}"
    OVMX_INIT_DIR="${CMAKE_SOURCE_DIR}/src/ovmx_init"
    OVMX_DCL_DIR="${CMAKE_SOURCE_DIR}/src/vmsdcl"
)

cluster_host_test(test_codec_scs        test_codec_scs.c)
cluster_host_test(test_codec_cm         test_codec_cm.c vms_frame_compose.c)
cluster_host_test(test_codec_mscp       test_codec_mscp.c)
cluster_host_test(test_mscp_cl_fsm      test_mscp_cl_fsm.c)  # FC-P3.4

# ---- FC-P6.3: the MSCP disk SERVER's pure core ----
# vms_mscp_srv_fsm.c is PURE (design sec 3.9 rule 4: no seam call, no
# allocation, no clock but ops->now_ms), so it builds on exactly the terms
# cluster_host_pe / cluster_host_scs do -- -DOVMX_CLUSTER_HOST, linked against
# the FC-P6.2 codec it builds and parses every message through. Its GLUE
# (vms_mscp_srv.c) is not host-linkable (it names exec_kbackend.h and the
# FC-P0.5 fork API), so the test source-scans the SHIPPED file for its
# bindings -- the two-proof shape test_cnxman_glue.c established.
add_library(cluster_host_mscp_srv STATIC
    ${OVMX_CLUSTER_CORE_DIR}/vms_mscp_srv_fsm.c
)
# ...and the R4-lite leg drives FC-P3.4's REAL class-driver discovery FSM
# against it, which already lives in cluster_host_codec below.
target_include_directories(cluster_host_mscp_srv PUBLIC ${OVMX_CLUSTER_CORE_DIR})
target_compile_definitions(cluster_host_mscp_srv PUBLIC OVMX_CLUSTER_HOST)
target_link_libraries(cluster_host_mscp_srv PUBLIC cluster_host_codec)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(cluster_host_mscp_srv PRIVATE -Wall -Wextra -Werror)
endif()

add_executable(test_mscp_srv test_mscp_srv.c)
target_link_libraries(test_mscp_srv PRIVATE cluster_host_mscp_srv)
target_include_directories(test_mscp_srv PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(test_mscp_srv PRIVATE
    OVMX_KCORE_DIR="${OVMX_CLUSTER_CORE_DIR}"
)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_mscp_srv PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME cluster_host_test_mscp_srv COMMAND test_mscp_srv)
set_tests_properties(cluster_host_test_mscp_srv PROPERTIES
    LABELS "unit;cluster;cluster_host;mscp"
    TIMEOUT 30
)
# FC-P2.1b (E18): the classify-table widen that grants VMS_FCAP_CONID to the
# 58-content SCS shorts and the 94-content op-10 application-message shape.
cluster_host_test(test_codec_p2_1b_route test_codec_p2_1b_route.c)

# FC-P2.7 (E48, design sec 3.2.7): the RECEIVE twin of P2.1b -- the
# length-generic VMS_FCLS_SCS_APPLMSG class that grants VMS_FCAP_CONID to
# the four MSCP END lengths (86/90/102/110) length-keying left unrouted.
cluster_host_test(test_codec_applmsg test_codec_applmsg.c)

# ---- FC-P3.7: quorum arithmetic (tracking only) + the $GETSYI cluster
# item-code projection. Same host-pure discipline as FC-P3.6 above: both new
# TUs build with -DOVMX_CLUSTER_HOST and no kernel headers, so they join the
# same cluster_host_cnxman library.
cluster_host_cnxman_test(test_cnxman_quorum      test_cnxman_quorum.c)
cluster_host_cnxman_test(test_cluster_api_getsyi test_cluster_api_getsyi.c)

# ---- Cluster GENESIS (docs/design-cluster-genesis.md): the founding path and,
# more importantly, its refusals. Both join the SAME cluster_host_cnxman anchor
# every sibling connection-manager test uses -- no allowlist, no per-test
# exemption: the founding predicate and the coordinator's founding entry are
# pure kernel-core (vms_cnxman_quorum.c, vms_cnxman_coord_fsm.c), so the whole
# decision is provable here in milliseconds against the SHIPPING TUs.
# The negctl is the INV-6 teeth: a node that may not found mints nothing, and
# the CLUB is compared byte-for-byte before and after every refusal.
cluster_host_cnxman_test(test_cnxman_genesis        test_cnxman_genesis.c)
cluster_host_cnxman_test(test_cnxman_genesis_negctl test_cnxman_genesis_negctl.c)

# host_defects.sh selftest (vms-8e7): the STATIC anchor-drift check for the
# host-native mutation manifest that pairs with test_cnxman_genesis_negctl
# above -- a real sed(1) injection into a throwaway copy of src/kernel-core,
# proving the anchor still matches and that re-applying it is refused as a
# BROKEN FIXTURE rather than silently landing nothing. Fast (no compile, no
# run of the suite itself): that claim belongs ONLY to
# tests/cluster/host/run_host_negctl.sh, which rebuilds and runs the real
# target and is therefore NOT wired to a bare `ctest` invocation (see its own
# header; it runs as its own CI step in the Build & Test job).
# rd vms-278: the walk over every defect runs as four shards (selftest K/4)
# plus the whole-table checks (selftest table), five parallel tests. As one
# test it took ~60 s wall under a loaded `ctest -j16` against this TIMEOUT.
foreach(_hd_sel 1/4 2/4 3/4 4/4 table)
    string(REPLACE "/4" "" _hd_suffix "${_hd_sel}")
    if(_hd_sel STREQUAL "table")
        set(_hd_name cluster_host_defects_selftest)
    else()
        set(_hd_name cluster_host_defects_selftest_${_hd_suffix})
    endif()
    add_test(
        NAME ${_hd_name}
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/host_defects.sh selftest ${CMAKE_SOURCE_DIR} ${_hd_sel}
    )
    set_tests_properties(${_hd_name} PROPERTIES
        LABELS "unit;cluster;cluster_host;negctl"
        TIMEOUT 30
    )
endforeach()

# ---- FC-P0.10: cluster SYSGEN parameters loaded into struct vms_cluster ----
# Same host-pure discipline: vms_cluster_sysgen.c takes no kernel header and no
# SS$_ vocabulary, so its negctl (VAXCLUSTER >= 1 with no SCSNODE -> refused,
# struct vms_cluster.params left unchanged) is proved here in milliseconds; the
# booted-node R4 readback (SYSGEN SHOW, CLUSTER_DIAG) is deferred to the lab.
cluster_host_cnxman_test(test_cluster_sysgen_load test_cluster_sysgen_load.c)

# ---- rd vms-c56: which executive operator lines go on OPA0: ----
# The ONE routing decision both substrates' exec_console_printf() make, and the
# VMS console form of the connection manager's events
# (src/kernel-core/vms_cluster_opa0.h, pure). Grounded against real VMS
# consoles in tests/lab/captures and against the FSMs' own source text, so it
# reads the tree: OVMX_SOURCE_DIR.
add_executable(test_cluster_opa0 test_cluster_opa0.c)
target_include_directories(test_cluster_opa0 PRIVATE
    ${CMAKE_SOURCE_DIR}/src/kernel-core
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_compile_definitions(test_cluster_opa0 PRIVATE
    OVMX_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
add_test(NAME cluster_host_test_cluster_opa0 COMMAND test_cluster_opa0)
set_tests_properties(cluster_host_test_cluster_opa0 PROPERTIES
    LABELS "unit;cluster;cluster_host"
    TIMEOUT 30
)

# ---- rd vms-896d: an executive operator line never splits a write request ----
# (src/kernel-core/vms_tt_oper.h, pure). OPCOM's real operator-status message
# with "%CNXMAN,  now a VAXcluster member" arriving at every byte of it; plus
# source checks that vms_tt.c and the NetBSD console path drive it that way.
add_executable(test_tt_oper test_tt_oper.c)
target_include_directories(test_tt_oper PRIVATE
    ${CMAKE_SOURCE_DIR}/src/kernel-core
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_compile_definitions(test_tt_oper PRIVATE
    OVMX_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
add_test(NAME cluster_host_test_tt_oper COMMAND test_tt_oper)
set_tests_properties(cluster_host_test_tt_oper PROPERTIES
    LABELS "unit;cluster;cluster_host"
    TIMEOUT 30
)

# ---- FC-P0.11: the VAXCLUSTER boot-path gate (port up) ----
# The ONE function (src/libvms/include/cluster_boot_gate.h) ovmx_init.c's
# start_cluster_port() calls before issuing VMS_IOCTL_CLUSTER_START, compiled
# here standalone (freestanding <stdint.h> only -- no cluster_host_cnxman/
# codec dependency, unlike the tests above) so this rung proves the exact
# arithmetic the boot path runs. The R4 booted-node leg
# (tests/qemu/test_cluster_start_negctl.sh) is the honest end-to-end proof
# that VAXCLUSTER=0 really yields no PEA0:/HELLO on a live kmod.
add_executable(test_cluster_boot_gate test_cluster_boot_gate.c)
target_include_directories(test_cluster_boot_gate PRIVATE
    ${CMAKE_SOURCE_DIR}/src/libvms/include
)
add_test(NAME cluster_host_test_cluster_boot_gate COMMAND test_cluster_boot_gate)
set_tests_properties(cluster_host_test_cluster_boot_gate PROPERTIES
    LABELS "unit;cluster;cluster_host"
    TIMEOUT 30
)

# ---- FC-P0.5: the cluster fork context, built with NO kernel headers ----
# The SHIPPING translation unit (src/kernel-core/vms_cluster_fork.c), not a copy
# and not a variant: the queue/dispatch logic is pure by construction, so the
# host rung exercises exactly the code the executive runs. Its substrate half
# (vms_cluster_fork_bind.c) is deliberately absent here -- that is rung R3's job
# on each substrate.
add_library(cluster_host_fork STATIC
    ${CMAKE_SOURCE_DIR}/src/kernel-core/vms_cluster_fork.c
)
target_include_directories(cluster_host_fork PUBLIC
    ${CMAKE_SOURCE_DIR}/src/kernel-core
)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(cluster_host_fork PRIVATE -Wall -Wextra)
endif()

function(cluster_fork_test name)
    add_executable(${name} ${ARGN})
    target_link_libraries(${name} PRIVATE cluster_host_fork)
    target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME cluster_host_${name} COMMAND ${name})
    set_tests_properties(cluster_host_${name} PROPERTIES
        LABELS "unit;cluster;cluster_host"
        TIMEOUT 120
    )
endfunction()

cluster_fork_test(test_cluster_fork test_cluster_fork.c)

# The concurrency half needs real threads: one consumer inside cf_run(),
# producers, a receive source and a timer source. A lost wakeup shows up as a
# stall, which the test's own watchdog turns into a loud failure.
find_package(Threads REQUIRED)
cluster_fork_test(test_cluster_fork_threads test_cluster_fork_threads.c)
target_link_libraries(test_cluster_fork_threads PRIVATE Threads::Threads)
target_compile_definitions(test_cluster_fork_threads PRIVATE _DEFAULT_SOURCE)

# ---- FC-P0.8: the NISCA channel FSM (vms_pe_fsm.c) ----
# The SAME pure TU both kmods compile, built here with -DOVMX_CLUSTER_HOST and
# linked against the FC-P0.6/FC-P0.7 codec it emits every frame through. The
# tests drive an injected clock, so a 20 s listen timeout and a four-rung 6 s
# packet-size ladder run in microseconds instead of only against a live VAX.
add_library(cluster_host_pe STATIC
    ${OVMX_CLUSTER_CORE_DIR}/vms_pe_fsm.c
    # E82: the emit-time wire-safety guard. A pure TU on exactly the terms the
    # port is (no seam call, no allocation, no clock -- the caller passes its
    # own injected now_ms), and it joins THIS library rather than getting its
    # own because the port is its only caller: the guard is a gate ON the send
    # path, not a service anything else consumes.
    ${OVMX_CLUSTER_CORE_DIR}/vms_cluster_emit_guard.c
)
target_include_directories(cluster_host_pe PUBLIC ${OVMX_CLUSTER_CORE_DIR})
target_compile_definitions(cluster_host_pe PUBLIC OVMX_CLUSTER_HOST)
target_link_libraries(cluster_host_pe PUBLIC cluster_host_codec)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(cluster_host_pe PRIVATE -Wall -Wextra -Werror)
endif()

function(cluster_host_pe_test name)
    add_executable(${name} ${ARGN})
    target_link_libraries(${name} PRIVATE cluster_host_pe cluster_host_fixture)
    target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_definitions(${name} PRIVATE
        OVMX_FIXTURE_DIR="${OVMX_CLUSTER_FIXTURE_DIR}"
        OVMX_CLEANROOM_MANIFEST="${OVMX_CLUSTER_CLEANROOM_MANIFEST}"
    )
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${name} PRIVATE -Wall -Wextra -Werror)
    endif()
    add_test(NAME cluster_host_${name} COMMAND ${name})
    set_tests_properties(cluster_host_${name} PROPERTIES
        LABELS "unit;cluster;cluster_host;pe"
        TIMEOUT 30
    )
endfunction()

cluster_host_pe_test(test_pe_channel   test_pe_channel.c)

# rd vms-b34: the cluster GROUP NUMBER -- which IS the HELLO multicast address
# -- is REPORTED rather than silently defaulted. The mapping and the view run
# against the real codec and the real ABI struct; the bindings are read out of
# the shipping glue (vms_pe.c is not host-linkable -- exec_kbackend.h + the
# fork API), the same shape test_cnxman_glue.c established.
cluster_host_pe_test(test_pe_glue_group test_pe_glue_group.c)
target_compile_definitions(test_pe_glue_group PRIVATE
    OVMX_KCORE_DIR="${OVMX_CLUSTER_CORE_DIR}"
)

# E60: the receive-buffer credit ledger (vms_pe_fsm.h SS4b) as arithmetic --
# the invariant "the sum of everything this port promised never exceeds the
# buffers it owns", which is what makes the abs-95 byte test_pe_vc.c asserts on
# a promise this node can actually keep.
# rd vms-0f8: the port driven by a REAL OpenVMS VAX V5.5-2H4 node's own 128
# bytes -- the second discovery revision. Receive (badclass -> 0, peer identity
# out of the real frame), learn (the revision, per channel and port-wide),
# transmit (the peer's revision carrying OUR identity), and the never-crash
# corpus. Needs the fixture loader, which cluster_host_pe_test already links.
cluster_host_pe_test(test_pe_rev_c3    test_pe_rev_c3.c)

# rd vms-b34: abs 22 is LE16(this node's cluster group), not the constant
# 0x0001 three builders baked. The port must put its OWN configured number on
# every frame (HELLO, channel verify, VC START/STACK) and must ignore anybody
# else's -- the defect that had a real group-257 OpenVMS V7.3 member discard
# 273 OVMX VC STACKs while the channel stayed verified.
cluster_host_pe_test(test_pe_group_on_wire test_pe_group_on_wire.c)

cluster_host_pe_test(test_pe_credit    test_pe_credit.c)
cluster_host_pe_test(test_pe_formation test_pe_formation.c)

# FC-P1.2: the VIRTUAL-CIRCUIT half of the same pure TU -- formation with the
# spec 4(i).B incarnation echo, one contiguous send_seq, cumulative recv_ack,
# the unacked ring, retransmit-reusing-the-seq, the credit window, TIMVCFAIL,
# teardown and re-formation. Same library, same injected clock: a 16-second
# TIMVCFAIL and a full loss/retransmit/reorder scenario run in microseconds.
cluster_host_pe_test(test_pe_vc        test_pe_vc.c)

# FC-P1.3: the port's body-level send services (pe_vc_send_msg/pe_vc_send_dg,
# vms_pe_fsm.h SS8c) -- the E9 bridge between SCS's "body" and P1.2's
# pe_vc_send_frame "frame", against a fake upper layer.
cluster_host_pe_test(test_pe_send      test_pe_send.c)

# FC-P6.1: the port's THIRD service -- named buffers, the 28-byte block header
# built through the codec, READ streaming with the final chunk piggybacked on
# the end message, and WRITE's two-frame form. The byte-exact anchor is the
# vms291 lab-2 serving capture as it is RECORDED IN THE TREE
# (docs/design-mscp-direction.md); the pcap itself is host-only and absent here
# -- see the test's own header comment and
# docs/cluster-integration-notes.md E14.
cluster_host_pe_test(test_pe_block     test_pe_block.c)

# FC-P0.9: pe_fsm_view_project(), the pure half of the port-wide diagnostics
# view the glue (vms_pe.c, not host-testable -- it names exec_kbackend.h)
# assembles CLUSTER_DIAG_PORT's top-level row from.
cluster_host_pe_test(test_pe_view      test_pe_view.c)

# E82: the EMIT-TIME WIRE-SAFETY GUARD, driven through the real port on a real
# open circuit. Two halves that matter equally: a golden CM dialogue produces
# ZERO refusals (the guard never blocks correct output), and every measured
# crash class -- including the two that really bugchecked reference VAXes, E76
# CNXMGRERR and E78 INVEXCEPTN -- is DROPPED before it reaches the interface.
# It also includes tools/cnxtrace_names.h, so a vector name that drifts between
# the executive and the image that prints its ring records is a RED host test
# (the same drift proof test_cnxman_diag.c makes for the ring's other tables).
cluster_host_pe_test(test_pe_emit_guard test_pe_emit_guard.c)
target_include_directories(test_pe_emit_guard PRIVATE ${CMAKE_SOURCE_DIR}/tools)
set_tests_properties(cluster_host_test_pe_emit_guard PROPERTIES
    LABELS "unit;cluster;cluster_host;pe;crash-safety"
)

# ---- FC-P2.2: the SCS FSM (vms_scs_fsm.c) ----
# The SB set, the CDL/CDT ladder, the Con.ID allocator, the credit ledger and
# the MTYPE dispatch, built from the SAME pure TU both kmods will compile once
# FC-P2.4's glue gives it an in-module consumer. Linked against the FC-P2.1 SCS
# codec it builds and parses every frame through -- there is no second path.
# FC-P2.3 adds vms_scs_dir.c to the SAME library, because the SCS Directory
# Service is not a layer above SCS -- *VAXcluster Principles* p. 2-51 puts both
# SYSAPs inside SYS$SCS ("Technically these are SYSAPs. But they are considered
# to be responsibilities of the SCS layer"), and it is the SYSAP registry the
# same TU owns that a directory answer reads.
add_library(cluster_host_scs STATIC
    ${OVMX_CLUSTER_CORE_DIR}/vms_scs_fsm.c
    ${OVMX_CLUSTER_CORE_DIR}/vms_scs_dir.c
)
target_include_directories(cluster_host_scs PUBLIC ${OVMX_CLUSTER_CORE_DIR})
target_compile_definitions(cluster_host_scs PUBLIC OVMX_CLUSTER_HOST)
target_link_libraries(cluster_host_scs PUBLIC cluster_host_codec)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(cluster_host_scs PRIVATE -Wall -Wextra -Werror)
endif()

function(cluster_host_scs_test name)
    add_executable(${name} ${ARGN})
    target_link_libraries(${name} PRIVATE cluster_host_scs)
    target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${name} PRIVATE -Wall -Wextra -Werror)
    endif()
    add_test(NAME cluster_host_${name} COMMAND ${name})
    set_tests_properties(cluster_host_${name} PROPERTIES
        LABELS "unit;cluster;cluster_host;scs"
        TIMEOUT 30
    )
endfunction()

# The plan row's four test groups: every ladder transition; the credit
# conservation property; the 8-before-DISCONNECT invariant; the vc_down
# contract of design sec 3.2.5.
cluster_host_scs_test(test_scs_fsm     test_scs_fsm.c)
cluster_host_scs_test(test_scs_fsm_credit  test_scs_fsm_credit.c)
cluster_host_scs_test(test_scs_fsm_vcdown  test_scs_fsm_vcdown.c)

# rd vms-abd: the CLEAN CLUSTER DEPARTURE. The ALGORITHM (the grounded 8->9->6
# a departure emits, the dead-peer guard that still lands the op 6 and still
# closes, and the dispatch-table idempotence the enumeration relies on) against
# the real scs_fsm through the FC-P2.2 harness; the WIRING -- that the departure
# has a caller at all, in the right order, with the fork mutex released while it
# drains -- source-scanned out of the shipping vms_cnxman.c / vms_devtab.c /
# ovmx_init.c, the two-proof shape test_cnxman_glue.c established. It reads the
# boot path as well as kernel-core for test_cnxman_boot.c's own reason: the
# chain crosses both, and reading one end would let the other drift.
cluster_host_scs_test(test_scs_fsm_depart  test_scs_fsm_depart.c)
target_compile_definitions(test_scs_fsm_depart PRIVATE
    OVMX_KCORE_DIR="${OVMX_CLUSTER_CORE_DIR}"
    OVMX_INIT_DIR="${CMAKE_SOURCE_DIR}/src/ovmx_init"
)
# The KILL SWITCH lives in vms_cluster_sysgen.c (cluster_sysgen_clean_depart),
# so the test drives the REAL decision function the departure asks instead of
# reproducing the `if' and proving nothing. It comes in by LINKING the library
# that already carries that TU, rather than by adding the source to this target:
# this target has quoted -D defines (OVMX_KCORE_DIR above), and a kernel-core
# PRODUCT source compiled under them lands in compile_commands.json with a
# backslash escape, which kif_caller_census refuses to parse (it fails loudly
# rather than mis-splitting the command). Linking sidesteps it entirely.
target_link_libraries(test_scs_fsm_depart PRIVATE cluster_host_cnxman)

# E78: the connection manager's own half of the p. 2-43 ledger. The MECHANISM
# runs against the real scs_fsm through the FC-P2.2 harness (an unpaid ledger
# silences the peer after exactly the grant -- the live E77 stall); the
# BINDINGS are source-scanned out of the shipping vms_cnxman.c /
# vms_mscp_srv.c, which are not host-linkable, in the two-proof shape
# test_cnxman_glue.c established. OVMX_KCORE_DIR is what lets it read them.
cluster_host_scs_test(test_cnxman_credit_return test_cnxman_credit_return.c)
target_compile_definitions(test_cnxman_credit_return PRIVATE
    OVMX_KCORE_DIR="${OVMX_CLUSTER_CORE_DIR}"
)

# E79: the other side of the same ledger. E78 returned too little and the
# coordinator went mute; E79 emitted too much -- a cat-0x04 per op-0x06, 254
# frames in 31.6 ms -- and the coordinator BUGCHECKED. Same harness, same
# source-scan shape: a burst must return its credit in O(N/grant) frames.
cluster_host_scs_test(test_cnxman_op06_flood test_cnxman_op06_flood.c)
target_compile_definitions(test_cnxman_op06_flood PRIVATE
    OVMX_KCORE_DIR="${OVMX_CLUSTER_CORE_DIR}"
)

# ---- FC-P2.3: the SYSAP registry read + the SCS$DIRECTORY/SCS$DIR_LOOKUP
# SYSAPs. test_scs_directory is the plan row's "R1 against the dir specimens"
# (HIT / NOT PRESENT HERE / client round-trip / transient teardown);
# test_scs_dir_join REPLAYS the established-join server-half sequence of wire
# spec sec 4(L) frame for frame. (Named test_scs_directory, not test_scs_dir:
# the retired userspace strawman's tests/vmsscs/ already owns that target.)
cluster_host_scs_test(test_scs_directory test_scs_directory.c)
cluster_host_scs_test(test_scs_dir_join  test_scs_dir_join.c)

# ---- FC-P2.4: the CLUSTER_DIAG_CONN projection + the glue's bindings ----
# The R1 rung under an R4 done-condition: the CDT rows vms_scs.c projects
# (column for column against the SDA SHOW CONNECTIONS decoder ring), the
# VC-break teardown seen through them, and a source-level read of the SHIPPING
# src/kernel-core/vms_scs.c proving its four bindings are the one-line
# dereferences integration notes E1/E10 specify. OVMX_KCORE_DIR is what lets
# the test open that real source, the same mechanism test_cnxman_body_level.c
# uses.
cluster_host_scs_test(test_scs_glue_conn test_scs_glue_conn.c)
target_compile_definitions(test_scs_glue_conn PRIVATE
    OVMX_KCORE_DIR="${OVMX_CLUSTER_CORE_DIR}"
)

# ---- FC-P4.6: the DLM REQUESTER arm (vms_dlm_scs_fsm.c) ----
# Pure on exactly the terms cluster_host_pe / cluster_host_scs are: built with
# -DOVMX_CLUSTER_HOST from the SHIPPING kernel-core TU, no seam call, no
# allocation, no clock but ops->now_ms, and every cat-0x02 byte through the
# FC-P4.5 codec it links. It reaches the lock ENGINE only through the injected
# ops of vms_dlm_scs_fsm.h, so it needs no vms_lock.o and no kernel headers --
# which is what makes the R1 rung a sub-second host loop.
add_library(cluster_host_dlm STATIC
    ${OVMX_CLUSTER_CORE_DIR}/vms_dlm_scs_fsm.c
    ${OVMX_CLUSTER_CORE_DIR}/vms_dlm_rm_fsm.c   # rd vms-ed5: the remaster table
)
target_include_directories(cluster_host_dlm PUBLIC ${OVMX_CLUSTER_CORE_DIR})
target_compile_definitions(cluster_host_dlm PUBLIC OVMX_CLUSTER_HOST)
target_link_libraries(cluster_host_dlm PUBLIC cluster_host_codec)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(cluster_host_dlm PRIVATE -Wall -Wextra -Werror)
endif()

# FC-P4.6's R1: every transition of the requester table against a FAKE engine
# and a FAKE connection manager, plus the assertion the plan row is actually
# about -- that EVERY field on every outbound frame traces to a proxy-LKB read.
# It is proved the only way it can be: the fake engine's LKB is MUTATED between
# frames and the wire has to follow, so a requester that cached any field goes
# red here. vms_frame_compose.c is the test-only full-frame composer (FC-P3.15,
# design sec 3.2.4) -- it supplies the abs[0,72) link a captured body has to be
# spliced under before the codec will classify it.
add_executable(test_dlm_requester test_dlm_requester.c vms_frame_compose.c)
target_link_libraries(test_dlm_requester PRIVATE cluster_host_dlm)
target_include_directories(test_dlm_requester PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_dlm_requester PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME cluster_host_test_dlm_requester COMMAND test_dlm_requester)
set_tests_properties(cluster_host_test_dlm_requester PROPERTIES
    LABELS "unit;cluster;cluster_host;lock;dlm"
    TIMEOUT 30
)

# ---- rd vms-ed5: the NEW MASTER's remaster table (vms_dlm_rm_fsm.c) ----
# Every inbound frame is a clean-room specimen of ONE real remaster episode
# (rm5-remaster.pcap's RMT5), replayed into the table in capture order against
# a FAKE adoption engine whose minted handle is MUTATED between frames -- so a
# table that cached one, echoed the holder's, or derived one from a counter goes
# red. It also pins rules W1/W2 (who gets an op-0x14, and when) as behaviour;
# tools/cluster/remaster_census.py --selftest pins them on the corpus.
add_executable(test_dlm_remaster_arm test_dlm_remaster_arm.c)
target_link_libraries(test_dlm_remaster_arm PRIVATE
    cluster_host_dlm
    cluster_host_fixture
)
target_include_directories(test_dlm_remaster_arm PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(test_dlm_remaster_arm PRIVATE
    OVMX_FIXTURE_DIR="${OVMX_CLUSTER_FIXTURE_DIR}"
    OVMX_CLEANROOM_MANIFEST="${OVMX_CLUSTER_CLEANROOM_MANIFEST}"
)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_dlm_remaster_arm PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME cluster_host_test_dlm_remaster_arm COMMAND test_dlm_remaster_arm)
set_tests_properties(cluster_host_test_dlm_remaster_arm PROPERTIES
    LABELS "unit;cluster;cluster_host;lock;dlm"
    TIMEOUT 30
)

# ---- FC-P0.1: the pure inter-layer headers must be host-includable ----
# Everything below builds with -DOVMX_CLUSTER_HOST, which routes vms_cluster.h
# to <stdint.h> instead of vms_internal.h. (OVMX_CLUSTER_CORE_DIR is set above.)

# One object per pure header, compiled ALONE (see hdr_alone_*.c's own comment):
# each proves that header needs nothing but the six of them plus
# <stdint.h>/<stddef.h>. OBJECT libraries, not executables -- there is nothing
# to run, only to compile.
add_library(cluster_host_hdr_alone OBJECT
    hdr_alone_vms_cluster.c
    hdr_alone_vms_cluster_snapshot.c
    hdr_alone_vms_pe.c
    hdr_alone_vms_scs.c
    hdr_alone_vms_cnxman.c
    hdr_alone_vms_dlm_scs.c
    hdr_alone_vms_dlm_ldwv.c          # FC-P4.3
    hdr_alone_vms_dlm_dir.c           # rd vms-8219
    hdr_alone_vms_dlm_echo_guard.c    # rd vms-b5b0
    hdr_alone_vms_dlm_pending.c       # rd vms-f87
    hdr_alone_vms_dlm_adopt.c         # rd vms-14fd
    hdr_alone_vms_dlm_hash.c          # rd vms-66fe
    hdr_alone_vms_cnxman_csb.c        # FC-P3.6
    hdr_alone_vms_cnxman_recnx_fsm.c  # FC-P3.6
    hdr_alone_vms_cluster_fork.c
    hdr_alone_vms_cnxman_quorum.c     # FC-P3.7
    hdr_alone_vms_cluster_api.c       # FC-P3.7
    hdr_alone_vms_cnxman_phase2.c     # FC-P3.5 + FC-P3.12
    hdr_alone_vms_cnxman_barrier_fsm.c # FC-P3.5
    hdr_alone_vms_cnxman_coord_fsm.c  # FC-P3.12
    hdr_alone_vms_cnxman_join_fsm.c   # FC-P3.3
    hdr_alone_vms_cnxman_diag.c       # E69
    hdr_alone_vms_pe_fsm.c            # FC-P0.8
    hdr_alone_vms_scs_fsm.c           # FC-P2.2
    hdr_alone_vms_scs_dir.c           # FC-P2.3
    hdr_alone_vms_mscp_srv_fsm.c      # FC-P6.3
    hdr_alone_vms_mscp_cl_io_fsm.c    # FC-P7.1
    hdr_alone_vms_mscp_cl_conn_fsm.c  # FC-P7.1 (E64 connect admission)
    hdr_alone_vms_dlm_scs_fsm.c       # FC-P4.6
    hdr_alone_vms_dlm_rm_fsm.c        # rd vms-ed5
    hdr_alone_vms_cluster_emit_guard.c # E82
    hdr_alone_vms_cluster_opa0.c      # rd vms-c56
    hdr_alone_vms_tt_oper.c           # rd vms-896d
)
target_include_directories(cluster_host_hdr_alone PRIVATE ${OVMX_CLUSTER_CORE_DIR})
target_compile_definitions(cluster_host_hdr_alone PRIVATE OVMX_CLUSTER_HOST)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(cluster_host_hdr_alone PRIVATE -Wall -Wextra)
endif()

# ---- rd vms-5cd: the OTHER substrate's ioctl mirror, compiled ----------------
# src/kernel-netbsd/vms_lock_nb.h pins every CLUSTER_DIAG args struct with a
# _Static_assert, and nothing in the host build compiled it -- so on 2026-10-22
# its vms_cluster_diag_dlm_args assert was found 16 bytes stale while the row it
# mirrors had moved. An assert that is never compiled is not a tripwire. Its own
# object library because src/kernel-netbsd and src/kernel both carry a
# vms_internal.h: the two include paths must not meet in one target.
add_library(cluster_host_hdr_alone_nb OBJECT
    hdr_alone_vms_lock_nb.c           # rd vms-5cd
)
target_include_directories(cluster_host_hdr_alone_nb PRIVATE
    "${CMAKE_SOURCE_DIR}/src/kernel-netbsd")
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(cluster_host_hdr_alone_nb PRIVATE -Wall -Wextra)
endif()

add_test(NAME cluster_host_headers_alone_netbsd
    COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR}
            --target cluster_host_hdr_alone_nb --config $<CONFIG>
)
set_tests_properties(cluster_host_headers_alone_netbsd PROPERTIES
    LABELS "unit;cluster;cluster_host;abi"
    TIMEOUT 60
)

# A "did it compile" gate for an OBJECT library: `cmake --build --target <name>`,
# which ctest invokes directly. This is the host-includability proof, registered
# UNCONDITIONALLY: a build failure here must be a RED ctest result.
add_test(NAME cluster_host_headers_alone
    COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR}
            --target cluster_host_hdr_alone --config $<CONFIG>
)
set_tests_properties(cluster_host_headers_alone PROPERTIES
    LABELS "unit;cluster;cluster_host"
    TIMEOUT 60
)

# The aggregate integration smoke: all six headers together, in the order a real
# consumer (vms_pe.c) uses, plus a sizeof/enum touch per header.
add_executable(test_headers_host test_headers_host.c)
target_include_directories(test_headers_host PRIVATE ${OVMX_CLUSTER_CORE_DIR})
target_compile_definitions(test_headers_host PRIVATE OVMX_CLUSTER_HOST)
add_dependencies(test_headers_host cluster_host_hdr_alone)

add_test(NAME cluster_host_headers COMMAND test_headers_host)
set_tests_properties(cluster_host_headers PROPERTIES
    LABELS "unit;cluster;cluster_host"
    TIMEOUT 30
)

# ---- FC-P4.9: the HOST backend for vms_lock.c (the real DLM/lock engine) ----
# vms_lock.c compiles UNCHANGED against exec_kbackend.h/exec_list.h/
# exec_hash.h/exec_rbtree.h -- the frozen seam headers are never touched.
# lock_shim/ holds tiny (one #include line) files named EXACTLY what those
# frozen headers' own quoted #includes already ask for
# (exec_kbackend_linux.h, exec_list_linux.h, exec_hash_linux.h,
# exec_rbtree_linux.h, vms_internal.h); putting lock_shim/ FIRST on this
# target's include path redirects those names to the real content
# (exec_*_host.h / lock_host_internal.h, pthreads + malloc + a hand-rolled
# intrusive list/hash/rbtree) without adding src/kernel or src/kernel-netbsd
# to the path at all -- see lock_shim/exec_kbackend_linux.h for the full
# mechanism explanation. src/kernel is still needed, AFTER lock_shim/, for
# the genuinely portable src/kernel/vms_ioctl.h (ioctl arg structs +
# LCK_*/VMS_DLM_*/PSL_C_* constants -- already used from plain userspace by
# every tests/qemu/test_syssvc_*.c program).
find_package(Threads REQUIRED)

add_library(cluster_host_lock STATIC
    ${CMAKE_SOURCE_DIR}/src/kernel-core/vms_lock.c
    # rd vms-f87: the host backend's interrupt seam (one shared object, see
    # exec_kbackend_host.h) -- what makes an INTERRUPTED wait testable here.
    exec_kbackend_host.c
    # rd vms-b5b0: the engine computes a resource's directory hash for an
    # identity no frame has named yet (vms_lock.c dir_resolve ->
    # vms_dlm_name_hash_proven). Pure arithmetic, no seam, no kernel header --
    # so it links into the host lock build on exactly the engine's own terms.
    ${CMAKE_SOURCE_DIR}/src/kernel-core/vms_dlm_hash.c
)
target_include_directories(cluster_host_lock PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/lock_shim
    ${OVMX_CLUSTER_CORE_DIR}
    ${CMAKE_SOURCE_DIR}/src/kernel
)
target_link_libraries(cluster_host_lock PUBLIC Threads::Threads)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(cluster_host_lock PRIVATE -Wall -Wextra)
endif()

add_executable(test_lock_host test_lock_host.c)
target_include_directories(test_lock_host PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/lock_shim
    ${OVMX_CLUSTER_CORE_DIR}
    ${CMAKE_SOURCE_DIR}/src/kernel
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(test_lock_host PRIVATE cluster_host_lock Threads::Threads)

add_test(NAME cluster_host_test_lock_host COMMAND test_lock_host)
set_tests_properties(cluster_host_test_lock_host PROPERTIES
    LABELS "unit;cluster;cluster_host;lock"
    TIMEOUT 30
)

# ---- rd vms-14fd: THE ENGINE ADOPTS A REMASTERED TREE, on the same real
# engine + host backend as test_lock_host (lock_shim/ FIRST on the include
# path). Drives src/kernel-core/vms_dlm_adopt.h's door and then the shipping
# master seam over the locks it installed.
add_executable(test_dlm_adopt test_dlm_adopt.c)
target_include_directories(test_dlm_adopt PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/lock_shim
    ${OVMX_CLUSTER_CORE_DIR}
    ${CMAKE_SOURCE_DIR}/src/kernel
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(test_dlm_adopt PRIVATE cluster_host_lock Threads::Threads)

add_test(NAME cluster_host_test_dlm_adopt COMMAND test_dlm_adopt)
set_tests_properties(cluster_host_test_dlm_adopt PROPERTIES
    LABELS "unit;cluster;cluster_host;lock;dlm"
    TIMEOUT 30
)

# ---- FC-P4.4: the PROXY LKB, on the same real engine + host backend ----
# Drives vms_lock.c's requester role with a fake MASTER injected through
# src/kernel-core/vms_dlm_proxy.h -- no kernel, no wire. Same include recipe as
# test_lock_host above (lock_shim FIRST, then kernel-core, then src/kernel for
# the portable vms_ioctl.h).
add_executable(test_lock_proxy test_lock_proxy.c)
target_include_directories(test_lock_proxy PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/lock_shim
    ${OVMX_CLUSTER_CORE_DIR}
    ${CMAKE_SOURCE_DIR}/src/kernel
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(test_lock_proxy PRIVATE cluster_host_lock Threads::Threads)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_lock_proxy PRIVATE -Wall -Wextra)
endif()

add_test(NAME cluster_host_test_lock_proxy COMMAND test_lock_proxy)
set_tests_properties(cluster_host_test_lock_proxy PROPERTIES
    LABELS "unit;cluster;cluster_host;lock"
    TIMEOUT 60
)

# ---- FC-P4.3: the DIRECTORY, on the same real engine + host backend ----
# The engine half of dir_resolve: the hash is LEARNED from the wire and never
# computed, a resource with no learned hash is refused SS$_UNSUPPORTED and
# nothing is posted, a cached resolution dies with the vector's generation, and
# a node with no cluster still locks. Same include recipe as the two above.
add_executable(test_lock_dir test_lock_dir.c)
target_include_directories(test_lock_dir PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/lock_shim
    ${OVMX_CLUSTER_CORE_DIR}
    ${CMAKE_SOURCE_DIR}/src/kernel
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(test_lock_dir PRIVATE cluster_host_lock Threads::Threads)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_lock_dir PRIVATE -Wall -Wextra)
endif()

add_test(NAME cluster_host_test_lock_dir COMMAND test_lock_dir)
set_tests_properties(cluster_host_test_lock_dir PROPERTIES
    LABELS "unit;cluster;cluster_host;lock"
    TIMEOUT 60
)

# ---- FC-P8.1 (rd vms-b6d): THE QUORUM HANG, engine + CLUB on one path ----
# The rung that can see this item at all: to make the engine stall, the test has
# to make a REAL struct vms_club genuinely lose its votes, and the engine has to
# ask for that fact through the REAL gate (vms_dlm_quorum.h). So it links BOTH
# recipes -- cluster_host_lock (the engine; lock_shim/ FIRST on the include
# path) and cluster_host_cnxman (the quorum arithmetic + the CSB table, built
# -DOVMX_CLUSTER_HOST) -- which meet only in this test's own TU, exactly as
# test_dlm_deq_reachable below does it.
add_executable(test_lock_quorum_hang test_lock_quorum_hang.c)
target_include_directories(test_lock_quorum_hang PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/lock_shim
    ${OVMX_CLUSTER_CORE_DIR}
    ${CMAKE_SOURCE_DIR}/src/kernel
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_compile_definitions(test_lock_quorum_hang PRIVATE OVMX_CLUSTER_HOST)
target_link_libraries(test_lock_quorum_hang PRIVATE
    cluster_host_lock cluster_host_cnxman Threads::Threads)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_lock_quorum_hang PRIVATE -Wall -Wextra)
endif()

add_test(NAME cluster_host_test_lock_quorum_hang COMMAND test_lock_quorum_hang)
set_tests_properties(cluster_host_test_lock_quorum_hang PROPERTIES
    LABELS "unit;cluster;cluster_host;lock;cnxman"
    TIMEOUT 60
)

# ---- rd vms-49f8: the op-0x03 $DEQ has a REACHABLE caller ----
# The ONE host test that puts the REAL lock engine, the REAL release queue, the
# REAL requester FSM and the REAL codec on one path: a real $ENQ makes a proxy
# LKB, a real grant lands the master's handle on it, a real $DEQ destroys it,
# and the frame that leaves has to be the image of what the lock database held
# an instant earlier. It is the only rung that can see the bug this item fixed
# -- the emit was proven by test_dlm_requester and had no production caller.
#
# It therefore links BOTH library recipes: cluster_host_lock (the engine, whose
# lock_shim/ redirection must come FIRST on the include path) and
# cluster_host_dlm (the FSM + codec, built -DOVMX_CLUSTER_HOST). The two meet
# only in this test's own TU, which names vms_internal.h and vms_dlm_scs_fsm.h
# together -- possible since the codec's opcodes were renamed WIREOP (vms-fa7).
# rd vms-28bd adds vms_dlm_pending.c to its own sources (it lives in
# cluster_host_cnxman, which this test deliberately does not link): the
# deferred grant a LOCAL release owes is built from the requester's OWN
# retained frame, so proving that end to end needs the real table.
add_executable(test_dlm_deq_reachable test_dlm_deq_reachable.c vms_frame_compose.c
    ${OVMX_CLUSTER_CORE_DIR}/vms_dlm_pending.c)
target_include_directories(test_dlm_deq_reachable PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/lock_shim
    ${OVMX_CLUSTER_CORE_DIR}
    ${CMAKE_SOURCE_DIR}/src/kernel
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_compile_definitions(test_dlm_deq_reachable PRIVATE OVMX_CLUSTER_HOST)
target_link_libraries(test_dlm_deq_reachable PRIVATE
    cluster_host_lock cluster_host_dlm Threads::Threads)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_dlm_deq_reachable PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME cluster_host_test_dlm_deq_reachable COMMAND test_dlm_deq_reachable)
set_tests_properties(cluster_host_test_dlm_deq_reachable PROPERTIES
    LABELS "unit;cluster;cluster_host;lock;dlm"
    TIMEOUT 60
)

# ---- rd vms-97c9 increment 2: the WIRING the mint feeds -- the real engine
# composes the census-pinned EPID at the post for body[20:24] from the process's
# own local half and the LIVE CSID slot (RA6's SDA-matched 0x20400217 byte-
# exact), follows the slot when the cluster moves it, and wires the refusals
# (no half, ungrounded slot) through as the codec's zero -- never an alias.
add_executable(test_dlm_epid_wiring test_dlm_epid_wiring.c)
target_include_directories(test_dlm_epid_wiring PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/lock_shim
    ${OVMX_CLUSTER_CORE_DIR}
    ${CMAKE_SOURCE_DIR}/src/kernel
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_compile_definitions(test_dlm_epid_wiring PRIVATE OVMX_CLUSTER_HOST)
target_link_libraries(test_dlm_epid_wiring PRIVATE
    cluster_host_lock cluster_host_dlm Threads::Threads)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_dlm_epid_wiring PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME cluster_host_test_dlm_epid_wiring COMMAND test_dlm_epid_wiring)
set_tests_properties(cluster_host_test_dlm_epid_wiring PROPERTIES
    LABELS "unit;cluster;cluster_host;lock;dlm"
    TIMEOUT 60
)

# ---- rd vms-26e: RA7 fire A on the REAL engine. A tree adopted from a real
# VAX keeps the value block the old master's op-0x1a carried, and the new
# master's grant puts it -- and its sequence -- on the wire. The four frames
# are capture fixtures (manifest-gated loader); a control replays the same
# sequence without the op-0x1a and must reproduce the captured defect.
add_executable(test_dlm_adopt_valblk test_dlm_adopt_valblk.c)
target_include_directories(test_dlm_adopt_valblk PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/lock_shim
    ${OVMX_CLUSTER_CORE_DIR}
    ${CMAKE_SOURCE_DIR}/src/kernel
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_compile_definitions(test_dlm_adopt_valblk PRIVATE
    OVMX_CLUSTER_HOST
    OVMX_FIXTURE_DIR="${OVMX_CLUSTER_FIXTURE_DIR}"
    OVMX_CLEANROOM_MANIFEST="${OVMX_CLUSTER_CLEANROOM_MANIFEST}"
)
target_link_libraries(test_dlm_adopt_valblk PRIVATE
    cluster_host_lock cluster_host_dlm cluster_host_fixture Threads::Threads)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_dlm_adopt_valblk PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME cluster_host_test_dlm_adopt_valblk COMMAND test_dlm_adopt_valblk)
set_tests_properties(cluster_host_test_dlm_adopt_valblk PROPERTIES
    LABELS "unit;cluster;cluster_host;lock;dlm"
    TIMEOUT 60
)

# ---- rd vms-33a: the HOLDER's half of a remaster, on the real lock engine ----
# A proxy root and a proxy sub-lock made by the shipping $ENQ/grant doors are
# described root-first, re-homed onto the new master's handles, and the release
# that follows goes to the NEW master naming ITS handle (rd vms-3ac).
add_executable(test_dlm_handover test_dlm_handover.c)
target_include_directories(test_dlm_handover PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/lock_shim
    ${OVMX_CLUSTER_CORE_DIR}
    ${CMAKE_SOURCE_DIR}/src/kernel
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_compile_definitions(test_dlm_handover PRIVATE OVMX_CLUSTER_HOST)
target_link_libraries(test_dlm_handover PRIVATE
    cluster_host_lock cluster_host_dlm Threads::Threads)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_dlm_handover PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME cluster_host_test_dlm_handover COMMAND test_dlm_handover)
set_tests_properties(cluster_host_test_dlm_handover PROPERTIES
    LABELS "unit;cluster;cluster_host;lock;dlm"
    TIMEOUT 60
)

# ---- rd vms-fdeb: a MASTER's directory re-registration (op-0x0d) ----
# After release 4 of a transition, one record per root this node masters whose
# directory is another member; the barrier held until each is answered. Driven
# on the real engine against a REAL V7.3 record and its real 82/0d answer.
add_executable(test_dlm_dirreg test_dlm_dirreg.c)
target_include_directories(test_dlm_dirreg PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/lock_shim
    ${OVMX_CLUSTER_CORE_DIR}
    ${CMAKE_SOURCE_DIR}/src/kernel
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_compile_definitions(test_dlm_dirreg PRIVATE OVMX_CLUSTER_HOST)
target_link_libraries(test_dlm_dirreg PRIVATE
    cluster_host_lock cluster_host_cnxman cluster_host_dlm Threads::Threads)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_dlm_dirreg PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME cluster_host_test_dlm_dirreg COMMAND test_dlm_dirreg)
set_tests_properties(cluster_host_test_dlm_dirreg PROPERTIES
    LABELS "unit;cluster;cluster_host;lock;dlm"
    TIMEOUT 60
)

# ---- rd vms-874f: the FAILOVER REBUILD, on the real engine + table + codec ----
# A tree's master LEFT: this node, a surviving holder, re-describes its locks
# (op-0x08 records, root first, subs carrying the new master's handle), or is
# told 0xf9 and masters the tree -- and, as the new master, installs a
# survivor's records. Driven with RA1b's REAL records and answers.
add_executable(test_dlm_rebuild test_dlm_rebuild.c)
target_include_directories(test_dlm_rebuild PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/lock_shim
    ${OVMX_CLUSTER_CORE_DIR}
    ${CMAKE_SOURCE_DIR}/src/kernel
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_compile_definitions(test_dlm_rebuild PRIVATE OVMX_CLUSTER_HOST)
target_link_libraries(test_dlm_rebuild PRIVATE
    cluster_host_lock cluster_host_cnxman cluster_host_dlm Threads::Threads)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_dlm_rebuild PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME cluster_host_test_dlm_rebuild COMMAND test_dlm_rebuild)
set_tests_properties(cluster_host_test_dlm_rebuild PROPERTIES
    LABELS "unit;cluster;cluster_host;lock;dlm"
    TIMEOUT 60
)

# ---- rd vms-c72: the op-0x03/op-0x04 RECEIVE half really moves lock state ----
# The mirror of test_dlm_deq_reachable above, on the same two library recipes
# and for the same reason: the emit was proven and the RECEIVE was declined
# unparsed on the live rig. It drives the SHIPPING engine doors the arm's
# dispatch calls -- vms_lock_dlm_master_serve() for an inbound $DEQ and
# dlm_req_fsm_blkast_body() for an inbound BLKAST -- with frames the SHIPPING
# codec built, and asserts the lock database moved (a released master copy, a
# real user-mode AST on a real holder), which no parse-level test can see.
add_executable(test_dlm_recv_arm test_dlm_recv_arm.c)
target_include_directories(test_dlm_recv_arm PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/lock_shim
    ${OVMX_CLUSTER_CORE_DIR}
    ${CMAKE_SOURCE_DIR}/src/kernel
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_compile_definitions(test_dlm_recv_arm PRIVATE OVMX_CLUSTER_HOST)
target_link_libraries(test_dlm_recv_arm PRIVATE
    cluster_host_lock cluster_host_dlm Threads::Threads)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_dlm_recv_arm PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME cluster_host_test_dlm_recv_arm COMMAND test_dlm_recv_arm)
set_tests_properties(cluster_host_test_dlm_recv_arm PROPERTIES
    LABELS "unit;cluster;cluster_host;lock;dlm"
    TIMEOUT 60
)

# ---- rd vms-025 / vms-db2a / vms-c27(3): ONE MASTER PER RESOURCE, MIXED -----
# The widest R1 in this directory, and it has to be: the two-master hole can
# only be seen where the ENGINE, the CLUB's real weight vector, the real
# DIRECTORY TABLE, the real requester FSM and the real CODEC are all on one
# path. So it links all three library recipes -- cluster_host_lock (the engine;
# lock_shim/ FIRST on the include path), cluster_host_cnxman (the LDWV + the
# directory table, built -DOVMX_CLUSTER_HOST) and cluster_host_dlm (the
# requester FSM) -- which meet only in this test's own TU, exactly as
# test_lock_quorum_hang and test_dlm_deq_reachable each do for two of them.
add_executable(test_dlm_mixed_master test_dlm_mixed_master.c)
target_include_directories(test_dlm_mixed_master PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/lock_shim
    ${OVMX_CLUSTER_CORE_DIR}
    ${CMAKE_SOURCE_DIR}/src/kernel
    ${CMAKE_CURRENT_SOURCE_DIR}
)
# OVMX_FIXTURE_DIR / OVMX_CLEANROOM_MANIFEST: rd vms-025's section 1b drives the
# REAL captured frame (fixtures/dlm-evac-workload-enq-from-vax1.spec, record 3907
# of the 2026-10-09 lab pcap) through the shipping parsers, the shipping
# directory role and the shipping master-side door.
target_compile_definitions(test_dlm_mixed_master PRIVATE OVMX_CLUSTER_HOST
    OVMX_FIXTURE_DIR="${OVMX_CLUSTER_FIXTURE_DIR}"
    OVMX_CLEANROOM_MANIFEST="${OVMX_CLUSTER_CLEANROOM_MANIFEST}")
target_link_libraries(test_dlm_mixed_master PRIVATE
    cluster_host_lock cluster_host_cnxman cluster_host_dlm
    cluster_host_fixture Threads::Threads)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_dlm_mixed_master PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME cluster_host_test_dlm_mixed_master COMMAND test_dlm_mixed_master)
set_tests_properties(cluster_host_test_dlm_mixed_master PROPERTIES
    LABELS "unit;cluster;cluster_host;lock;dlm;cnxman"
    TIMEOUT 60
)

# ---- rd vms-b4d: NO STALE DIRECTORY AFTER A REMASTER, NO UNDIRECTED 0xf9 ----
# The engine (an adopted tree's release posts the op-0x04 to the directory the
# real vector names), the CLUB's real three-member vector, and the shipping
# directory table (an undirected op-0x01 with no entry is never "you master
# it") -- the lab1b68 two-master sequence end to end.
add_executable(test_dlm_stale_directory test_dlm_stale_directory.c)
target_include_directories(test_dlm_stale_directory PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/lock_shim
    ${OVMX_CLUSTER_CORE_DIR}
    ${CMAKE_SOURCE_DIR}/src/kernel
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_compile_definitions(test_dlm_stale_directory PRIVATE OVMX_CLUSTER_HOST)
target_link_libraries(test_dlm_stale_directory PRIVATE
    cluster_host_lock cluster_host_cnxman Threads::Threads)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_dlm_stale_directory PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME cluster_host_test_dlm_stale_directory COMMAND test_dlm_stale_directory)
set_tests_properties(cluster_host_test_dlm_stale_directory PROPERTIES
    LABELS "unit;cluster;cluster_host;lock;dlm;cnxman"
    TIMEOUT 60
)

# ---- FC-P7.1: the MSCP disk CLASS DRIVER, against the REAL FC-P6.3 server ----
# Three real, shipping objects in one host process: FC-P7.1's class driver
# (vms_mscp_cl_io_fsm.c, driving FC-P3.4's real discovery FSM), FC-P6.3's real
# server, and the client's own REAL port (cluster_host_pe -- so the named
# buffers, the block-transfer receive path and TRAP 1's piggyback arm are the
# shipping ones, not a stand-in). Its GLUE (vms_mscp_cl.c) names exec_kbackend.h
# and so is source-scanned, the two-proof shape test_cnxman_glue.c established.
add_library(cluster_host_mscp_cl STATIC
    ${OVMX_CLUSTER_CORE_DIR}/vms_mscp_cl_io_fsm.c
    ${OVMX_CLUSTER_CORE_DIR}/vms_mscp_cl_conn_fsm.c
)
target_include_directories(cluster_host_mscp_cl PUBLIC ${OVMX_CLUSTER_CORE_DIR})
target_compile_definitions(cluster_host_mscp_cl PUBLIC OVMX_CLUSTER_HOST)
target_link_libraries(cluster_host_mscp_cl PUBLIC cluster_host_codec)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(cluster_host_mscp_cl PRIVATE -Wall -Wextra -Werror)
endif()

add_executable(test_mscp_cl test_mscp_cl.c)
target_link_libraries(test_mscp_cl PRIVATE
    cluster_host_mscp_cl
    cluster_host_mscp_srv
    cluster_host_pe
    cluster_host_fixture
)
target_include_directories(test_mscp_cl PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(test_mscp_cl PRIVATE
    OVMX_KCORE_DIR="${OVMX_CLUSTER_CORE_DIR}"
    OVMX_FIXTURE_DIR="${OVMX_CLUSTER_FIXTURE_DIR}"
    OVMX_CLEANROOM_MANIFEST="${OVMX_CLUSTER_CLEANROOM_MANIFEST}"
)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_mscp_cl PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME cluster_host_test_mscp_cl COMMAND test_mscp_cl)
set_tests_properties(cluster_host_test_mscp_cl PROPERTIES
    LABELS "unit;cluster;cluster_host;mscp"
    TIMEOUT 30
)

# ---- E64: the class driver's CONNECT-ADMISSION FSM ----
# WHEN this driver may connect and to whom -- lookup-before-connect, and the
# join drives alone. A pure TU, driven off an injected clock, so a thirty-second
# retry window runs in microseconds. A regression to the premature/unresolved
# `MSCP$DISK` connect E64 measured on the live VAX cluster reds HERE.
add_executable(test_mscp_cl_conn test_mscp_cl_conn.c)
target_link_libraries(test_mscp_cl_conn PRIVATE cluster_host_mscp_cl)
target_include_directories(test_mscp_cl_conn PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_mscp_cl_conn PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME cluster_host_test_mscp_cl_conn COMMAND test_mscp_cl_conn)
set_tests_properties(cluster_host_test_mscp_cl_conn PROPERTIES
    LABELS "unit;cluster;cluster_host;mscp"
    TIMEOUT 30
)

# ---- Crash-safety: the OVMX cluster wire-output safety gate ----
# Rung 1 for tools/cluster/cm_wire_safety_audit.py. The checker's --self-test
# synthesizes a clean CM dialogue that must produce ZERO findings, plus one
# single-factor violation fixture per crash-vector that must each be detected.
# That negative control is the point: this gate exists because we found two
# peer-crashing vectors by crashing real VAXes, and a gate that can no longer
# fail would let the third through silently. Pure Python + stdlib, no capture
# corpus and no lab needed, so it runs everywhere ctest does.
# rd vms-ci.6: the FRAME-CONFORMANCE GATE. Drives OVMX's real MSCP class-driver,
# join-walk and SCS CONNECT senders, and fails on any emitted byte that the
# grounding table (tests/cluster/conformance/frame-grounding.tsv) does not
# cover or whose value leaves its real-capture envelope; a negative control
# proves the checker refuses a corrupted field. Lab fires that send these frame
# types refuse to start unless this passes (tests/lab/tools/fire_gate.sh).
add_test(NAME cluster_frame_conformance_gate
    COMMAND bash "${CMAKE_SOURCE_DIR}/tests/cluster/conformance/run_gate.sh"
        "${CMAKE_BINARY_DIR}/bin" mscp_cmd scs_conreq_mscp cm_commit cm_model
        dlm_dir_remove dlm_dir_ans_you dlm_dir_ans_redir cm_dlm_op0d_echo
        dlm_enq_req cm_ack
        # rd vms-b67a: the SAME request when it names a PARENT. Its own type
        # because two spans differ from the root form -- the parent pair at
        # body[36:44] and the hash cell this node writes zero -- and a row
        # cannot be both forms at once.
        dlm_enq_req_sub
        # rd vms-85f: the QUEUED answer. A frame type OVMX had never emitted,
        # required here so the never-crash rule's own condition holds -- no new
        # frame type reaches a real VAX before the gate can see every byte.
        dlm_enq_ans_queued
        # rd vms-1e58 C4: the master's NOTQUEUED answer. Another frame type
        # OVMX had never emitted (its old deny was composed from zeros and
        # unreachable), required here for the same never-crash reason.
        dlm_enq_ans_notqueued
        # rd vms-a4d7: the DEFERRED GRANT (cat-0x02 op-0x02). Also a frame type
        # OVMX has never emitted, and the one that replaced an invented echo --
        # required here so no byte of it reaches a real lock manager ungrounded.
        dlm_grant_notify
        # rd vms-380: the remaster shapes. dlm_rm_14 and dlm_rm_14_ra7 are the
        # two forms rd vms-6ad1 (RA7) fires, and they are required HERE so the
        # gate refuses to let either ship ungrounded.
        dlm_rm_ack dlm_rm_ack_nm dlm_rm_lock_ans dlm_rm_14 dlm_rm_14_ra7
        # rd vms-33a: the HOLDER's records and its end-of-records, emitted by
        # test_dlm_remaster_arm driving the real table through RA5's RMT5.
        dlm_rm_12 dlm_rm_13
        # rd vms-874f: the survivor's failover-rebuild records and, as the
        # tree's new master, its 0xfa answers -- emitted by test_dlm_rebuild
        # replaying RA1b's RMT1 tree on the real engine.
        dlm_rm_08 dlm_rm_08_ans
        # rd vms-d63: the release that WRITES its value block -- the cell 1
        # and the F11B$s block at body[36:52] -- emitted by test_cnxman_coord.
        dlm_deq_vb
        # rd vms-fdeb: the master's op-0x0d directory re-registration, a frame
        # type OVMX had never sent -- required here so no byte of it reaches a
        # real directory node ungrounded (test_cnxman_coord composes it).
        dlm_dir_reg
)
set_tests_properties(cluster_frame_conformance_gate PROPERTIES
    LABELS "unit;cluster;cluster_host;crash-safety"
    TIMEOUT 120
)

# ---- The LOCK BLOCK's three twins must declare the same fields (rd vms-b67a).
# struct vms_lock_entry is declared once per substrate plus once for the host
# bed, by hand. Only the HOST twin's omission is caught by a compiler here, so a
# field added on Linux and forgotten on NetBSD builds clean and fails far from
# the change. Pure Python over this repo's own headers; the checker's own header
# records the omission that made it exist.
add_test(NAME cluster_host_lkb_twins
    COMMAND ${CMAKE_COMMAND} -E env
        python3 "${CMAKE_SOURCE_DIR}/tools/ci/check_lkb_twins.py"
        "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(cluster_host_lkb_twins PROPERTIES
    LABELS "unit;cluster;cluster_host;abi"
    TIMEOUT 30
)

add_test(NAME cluster_host_wire_safety_audit
    COMMAND ${CMAKE_COMMAND} -E env
        "${CMAKE_SOURCE_DIR}/tools/ci/cluster_wire_safety_gate.sh"
)
set_tests_properties(cluster_host_wire_safety_audit PROPERTIES
    LABELS "unit;cluster;cluster_host;crash-safety"
    TIMEOUT 60
)

# ---- The join-timeline reader, judged against the CN=3 baseline capture ----
# tools/cluster/scs_join_timeline.py is the instrument that separates "OVMX was
# flow-controlled" from "OVMX stopped talking" -- the distinction vms-f3ec's
# credit-return COUNT could not make. Its --selftest re-derives, from the
# in-tree cn3-achieved-20260905.pcap, the three figures the vms-d7e commit
# published (the unaddressed op-5 at 16.315, the circuit reformation it
# provoked at 18.289, and that the whole admission ran after that reformation).
# If the reader ever stops finding them, it is the reader that is broken, and
# this says so before anyone reads a join off it.
add_test(NAME cluster_host_scs_join_timeline
    COMMAND python3
        "${CMAKE_SOURCE_DIR}/tools/cluster/scs_join_timeline.py" --selftest
)
set_tests_properties(cluster_host_scs_join_timeline PROPERTIES
    LABELS "unit;cluster;cluster_host;scs"
    TIMEOUT 60
)

# ---- rd vms-c55: what real VMS puts in the DLM request's body[20:24] -------
# The cell is the MASTER's lock id once one exists and the REQUESTING PROCESS's
# id until then, and it is never zero -- which matters because a real OpenVMS
# directory answers a zero cell body[34] = 0xfe, and a 0xfe was the last DLM
# frame a real VAX V7.3 sent before each captured LOCKMGRERR. The codec header
# and tests/lab/captures/vms-c55-lockmgrerr-20261015 both quote these figures;
# --selftest re-derives every one of them from the committed corpus, so a
# number in a comment cannot drift away from the bytes it came from.
add_test(NAME cluster_host_dlm_pid_cell_census
    COMMAND python3
        "${CMAKE_SOURCE_DIR}/tools/cluster/dlm_pid_cell_census.py" --selftest
)
set_tests_properties(cluster_host_dlm_pid_cell_census PROPERTIES
    LABELS "unit;cluster;cluster_host;dlm;crash-safety"
    TIMEOUT 120
)

# ---- rd vms-380: the LOCK-TREE REMASTERING census. Every figure the codec's
# "LOCK-TREE REMASTERING ON THE WIRE" block and the dlm_rm_* grounding rows
# quote -- 262 of 262 answers rewriting only body[8], [9] and [34]; 420 of 420
# op-0x12 answers carrying the grant record; the 23/26/18 split that classifies
# the op-0x14's body[20:40] as residue -- re-derived from the committed pcaps,
# so a number in a comment cannot drift away from the bytes it came from.
add_test(NAME cluster_host_remaster_census
    COMMAND python3
        "${CMAKE_SOURCE_DIR}/tools/cluster/remaster_census.py" --selftest
        "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(cluster_host_remaster_census PROPERTIES
    LABELS "unit;cluster;cluster_host;dlm;crash-safety"
    TIMEOUT 180
)

# ---- rd vms-20c: what a real op-0x0d record carries. Re-derives, from every
# committed capture, the field map the codec's "THE op-0x0d RECORD'S FIELD MAP"
# block quotes: 16800 of 16800 records carry the hash of their own identity,
# and between two uses of one sender buffer nothing outside the identity, the
# hash and the envelope changes (16147 of 16406) -- op-0x0d is a directory
# registration, not a lock-state record.
add_test(NAME cluster_host_dlm_dirreg_census
    COMMAND python3
        "${CMAKE_SOURCE_DIR}/tools/cluster/dlm_dirreg_census.py" --selftest
        "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(cluster_host_dlm_dirreg_census PROPERTIES
    LABELS "unit;cluster;cluster_host;dlm;crash-safety"
    TIMEOUT 180
)

# ---- rd vms-33a: what a HOLDER's op-0x12 record carries. The other half of the
# remaster census: remaster_census.py measures the new master's ANSWER (which
# OVMX builds today), this one measures the RECORD a real holder SENDS -- which
# OVMX must build before a real new master stops waiting forever for its
# op-0x13. Pins the 420/9/411 split, the cells every real record agrees on, and
# the parent-pair rule that tells a ROOT record from a SUB one.
add_test(NAME cluster_host_rec12_holder_census
    COMMAND python3
        "${CMAKE_SOURCE_DIR}/tools/cluster/rec12_holder_census.py" --selftest
        "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(cluster_host_rec12_holder_census PROPERTIES
    LABELS "unit;cluster;cluster_host;dlm;crash-safety"
    TIMEOUT 180
)

# ---- rd vms-874f: what a SURVIVING HOLDER sends when a lock tree's master
# leaves. Each lock it holds in that tree goes to the new master as a cat-0x02
# op-0x08 rebuild record -- ROOT first, then each SUB carrying the parent's
# lkid on the new master, the 82/01 answer saying 0xf9 (the requester masters
# the tree) or 0xfa (a master exists and granted). OVMX sends none, which is why
# its locks die with a departed master. Pins the 1590/376 ROOT/SUB split, the
# parent-pair rule (376 of 376), the answer kinds (409/1178/376), RA1b's RMT1
# tree against SDA, and that the rd vms-629 SYS$SYS_ID lookup is the same
# message -- so the sender and answerer are built from figures that cannot
# drift from the bytes.
add_test(NAME cluster_host_dlm_rebuild08_census
    COMMAND python3
        "${CMAKE_SOURCE_DIR}/tools/cluster/dlm_rebuild08_census.py" --selftest
        "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(cluster_host_dlm_rebuild08_census PROPERTIES
    LABELS "unit;cluster;cluster_host;dlm;crash-safety"
    TIMEOUT 180
)

# ---- rd vms-2fa: WHEN a survivor sends its op-0x08 records. OVMX's one record
# after barrier release 12 bugchecked a real VAX LOCKMGRERR (rd vms-bcb). Every
# real record (1,965 with their barrier in a capture) follows the release of
# step 5 if the SENDER's own LOCKDIRWT is non-zero, of step 6 if it is zero, and
# is answered before the sender's next step report or release. The vms-2fa arms
# flip only VAX3's weight in one lab and move its records from 6 to 5. The
# selftest reddens on any constant release (5, 6 or 12).
add_test(NAME cluster_host_dlm_rebuild_step
    COMMAND python3
        "${CMAKE_SOURCE_DIR}/tests/lab/captures/vms-2fa-rebuild-step-20261102/rebuild_step.py"
        --selftest "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(cluster_host_dlm_rebuild_step PROPERTIES
    LABELS "unit;cluster;cluster_host;dlm;crash-safety"
    TIMEOUT 180
)

# ---- rd vms-3ac (d): what a REAL cat-0x02 op-0x03 RELEASE carries, and where
# OVMX's own release differs. This is the frame that bugchecked a real V7.3 node
# with INVLOCKID, and the census is what bounds the values OVMX may put in it:
# 9,858 real releases, 0 of them opening a transaction, 0 answers to a release
# anywhere in the corpus, body[30] only ever 0 or 1, and body[32] == body[30]
# on every one. The selftest pins those, because the three deviations they
# measure (rd vms-194) are quoted in the item and in the grounding rows.
add_test(NAME cluster_host_dlm_deq_census
    COMMAND python3
        "${CMAKE_SOURCE_DIR}/tools/cluster/dlm_deq_census.py" --selftest
        "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(cluster_host_dlm_deq_census PROPERTIES
    LABELS "unit;cluster;cluster_host;dlm;crash-safety"
    TIMEOUT 180
)

# ---- rd vms-28bd: HOW A REAL MASTER DELIVERS A GRANT IT COULD NOT GIVE AT
# ONCE. The rd vms-5cd fix fire measured the door an owed deferred grant is
# refused at (`send_failed=1`, the SHAPE gate in cnxman_dlm_peer_proven), and
# this census is why widening that gate would be the WRONG fix: over the whole
# corpus, 111 real->real op-0x01 transactions were answered 0xfb QUEUED and
# ZERO of them were later answered 0xfa on the same transaction -- so the frame
# rd vms-f87 built has no real instance at all. It also pins what DOES occupy
# that moment (a cat-0x02 op-0x02 notification this codec has no name for, 387
# real frames, 0 ever emitted by OVMX) WITHOUT claiming what it means.
add_test(NAME cluster_host_dlm_late_grant_census
    COMMAND python3
        "${CMAKE_SOURCE_DIR}/tools/cluster/dlm_late_grant_census.py" --selftest
        "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(cluster_host_dlm_late_grant_census PROPERTIES
    LABELS "unit;cluster;cluster_host;dlm;crash-safety"
    TIMEOUT 300
)

# ---- rd vms-b67a: how a REAL node asks for a SUB-LOCK. The item is that OVMX
# looks a sub-resource up in the lock DIRECTORY under its own hash and then
# masters it locally -- a grant no master gave, and one name mastered twice.
# This census is the measured rule the fix is built from: all 7 real sub-lock
# requests in the corpus, from two senders at two modes, are addressed to the
# PARENT'S MASTER and carry the pair (own parent lkid, parent's master lkid) at
# body[36:44]. The selftest pins it because the item quotes it.
# ---- rd vms-326: WHAT A REAL VAX CALLS AN RMS FILE-ACCESS LOCK, and the one
# reason OVMX cannot say it yet. Classifies every RMS$ name in the corpus by who
# ORIGINATED it (an answer echoes the requester's name, so the sender is the
# wrong attribution): every real-originated name is the 26-byte binary form, and
# every short text-form name is OVMX's own -- which real VAXes have ANSWERED, so
# OVMX's form reached a real cluster's behaviour and not just its wire. Pins the
# per-byte map, the (group, access mode) identity that routes it, and the
# BLOCKER: all 64 real names contain a NUL, so the C-string resource name this
# executive carries truncates them at byte 4, 7 or 8 -- one of them to 'RMS$'
# alone, which every such file on every volume would then share.
add_test(NAME cluster_host_dlm_rms_name_census
    COMMAND python3
        "${CMAKE_SOURCE_DIR}/tools/cluster/dlm_rms_name_census.py" --selftest
        "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(cluster_host_dlm_rms_name_census PROPERTIES
    LABELS "unit;cluster;cluster_host;dlm;rms"
    TIMEOUT 180
)

add_test(NAME cluster_host_dlm_sublock_census
    COMMAND python3
        "${CMAKE_SOURCE_DIR}/tools/cluster/dlm_sublock_census.py" --selftest
        "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(cluster_host_dlm_sublock_census PROPERTIES
    LABELS "unit;cluster;cluster_host;dlm;crash-safety"
    TIMEOUT 180
)

# ---- rd vms-326: DOES THE PROVEN HASH FUNCTION ANSWER FOR A BINARY NAME, and
# is its answer the one the real VAX put on the wire? The counted-name change
# makes the executive hash a resource's 26 counted bytes instead of the 7-byte
# prefix its first NUL ended, and routing a lookup by a WRONG value is the grant
# storm. So the value is checked against the real thing: every real cat-0x02
# frame in the corpus naming an RMS file-access lock, computed value vs
# body[128:132]. A black-box (input, output) check against values VMS broadcast
# in the clear -- the same evidence class the function was determined from
# (Baron's rd vms-dc2 ruling). The name FORM itself is pinned separately by
# cluster_host_dlm_rms_name_census.
add_test(NAME cluster_host_dlm_rms_name_hash
    COMMAND python3
        "${CMAKE_SOURCE_DIR}/tools/cluster/dlm_rms_name_hash_check.py"
        --selftest "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(cluster_host_dlm_rms_name_hash PROPERTIES
    LABELS "unit;cluster;cluster_host;dlm;rms"
    TIMEOUT 300
)

# ---- rd vms-f4c0: what a real VAX's FILES-11 XQP locks are named, measured
# before OVMX emits any of them. OVMX serializes every on-disk-structure write
# behind ONE resource per VOLUME ("F11B$s" + the label, 18 bytes, a ROOT lock);
# a real VAX takes a 10-byte PER-FILE SUB-lock, so on a SHARED volume the two
# nodes take DIFFERENTLY NAMED locks and do not serialize against each other at
# all -- both can be inside the read-modify-write of one file header. This
# census pins the three things that were NOT grounded: the 4-byte field is a
# little-endian file number whose high bytes are zero throughout (so the corpus
# cannot discriminate the FID nmx extension, and says so rather than resolving
# it by assertion); the PARENT of every resolvable sub-lock is the per-VOLUME
# root "F11B$v" + the 12-byte space-padded label, 26,030 of 26,030 with no
# ambiguous handle; and the two families OVMX takes none of (F11B$c, whose
# selector is NOT KNOWN and is not guessed, and the 22-byte F11B$a, which the
# measurement corrects from "volume allocation" to PER-FILE). It also pins the
# identity both halves need to move together: every real F11B$ request is
# (group 0, mode 0 = KERNEL) and every OVMX one is the enqueuing process's
# (group 1, mode 3 = USER).
add_test(NAME cluster_host_f11b_lock_census
    COMMAND python3
        "${CMAKE_SOURCE_DIR}/tools/cluster/f11b_lock_census.py" --selftest
        "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(cluster_host_f11b_lock_census PROPERTIES
    LABELS "unit;cluster;cluster_host;dlm;files11"
    TIMEOUT 180
)

# ---- rd vms-d63: what the XQP's per-file serialization lock (F11B$s) carries
# in its VALUE BLOCK and how a real release WRITES it, measured over every
# capture: two counters (the HEADER counter and the DATA counter, read off the
# one capture whose MSCP writes and XQP locks share a wire), bytes 8..15 zero;
# a real $DEQ carries the lock's block at body[36:52], and the master stores it
# when the release is marked 1 at body[30] (>= 98%) and not when marked 0
# (<= 5%). Grounds src/kernel-core/vms_f11b_ser.h and the op-0x03 builder's
# value-block form (vms_cluster_codec_dlm.h struct vms_dlm_deq).
add_test(NAME cluster_host_f11b_ser_valblk_census
    COMMAND python3
        "${CMAKE_SOURCE_DIR}/tools/cluster/f11b_ser_valblk_census.py" --selftest
        "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(cluster_host_f11b_ser_valblk_census PROPERTIES
    LABELS "unit;cluster;cluster_host;dlm;files11"
    TIMEOUT 180
)

# ---- rd vms-d63 (vms-5fa r5): the value a SUB-lock request carries at
# body[128:132] -- ((fold(sub identity) ^ (parent value >> 16)) * MULT), the
# value the tree's master finds the sub-RSB by. Pins it on every real sub
# request whose parent request is in the corpus, on the op-0x12/0x08 SUB
# records, and on the r5 frames themselves. Grounds
# vms_dlm_sub_name_hash_proven() (src/kernel-core/vms_dlm_hash.h).
add_test(NAME cluster_host_dlm_sub_hash_census
    COMMAND python3
        "${CMAKE_SOURCE_DIR}/tools/cluster/dlm_sub_hash_census.py" --selftest
        "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(cluster_host_dlm_sub_hash_census PROPERTIES
    LABELS "unit;cluster;cluster_host;dlm;files11"
    TIMEOUT 180
)

# ---- rd vms-85f: what a REAL master answers to an op-0x01 IT QUEUED. OVMX
# answered nothing at all, so a real VAX's $ENQW on a resource OVMX masters and
# holds at a conflicting mode sat in RWSCS and STOP could not complete it
# (measured on hardware, tests/lab/captures/vms-3ac-promote-20261021). The
# census is what makes the answer buildable without a guess: 110 real->real
# queued pairs, 17 of them for a ROOT request, and those 17 rewrite exactly 15
# body offsets -- NONE of which is a cell this executive cannot hold. The 93
# SUB-LOCK answers do carry one (an S0 address at body[40:44]), which is why a
# queued sub-lock request stays silent and counted. The selftest pins every
# figure quoted in the codec header and in the dlm_enq_ans_queued rows.
add_test(NAME cluster_host_dlm_queued_answer_census
    COMMAND python3
        "${CMAKE_SOURCE_DIR}/tools/cluster/dlm_queued_answer_census.py"
        --selftest "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(cluster_host_dlm_queued_answer_census PROPERTIES
    LABELS "unit;cluster;cluster_host;dlm;crash-safety"
    TIMEOUT 600
)

# ---- rd vms-1e58 C4: what a real master answers a NOQUEUE request it cannot
# grant, and which request bit says NOQUEUE. Every real deny (0xfc) answers a
# request with body[28:30] bit 0x0004 set and every real queue (0xfb) one with
# it clear, op 0x01 and 0x07 alike; every deny carries b8 09 fc (SS$_NOTQUEUED)
# at body[32:35]. Pins the figures in the codec header and the
# dlm_enq_ans_notqueued rows.
add_test(NAME cluster_host_dlm_notqueued_answer_census
    COMMAND python3
        "${CMAKE_SOURCE_DIR}/tools/cluster/dlm_notqueued_answer_census.py"
        --selftest "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(cluster_host_dlm_notqueued_answer_census PROPERTIES
    LABELS "unit;cluster;cluster_host;dlm;crash-safety"
    TIMEOUT 600
)

# ---- rd vms-c55: what a node puts on the lock connection DURING a transition
# The transition hold in vms_dlm_scs_fsm.c is justified by a census, not by a
# reading of the book: over every committed pcap, no real VMS node put a
# non-0x0d lock message on the wire at barrier steps 1-5, the one capture that
# holds a whole 12-step barrier carries exactly 307 op-0x0d records and 307
# echoes inside it and nothing else, and both frame-level LOCKMGRERR specimens
# have OVMX originating a removal at step 1 and a lookup at step 2. --selftest
# re-derives all of it from the committed captures, so the figures in the
# header comment and in the fix's own grounding cannot drift from the bytes.
add_test(NAME cluster_host_transition_dlm_census
    COMMAND python3
        "${CMAKE_SOURCE_DIR}/tools/cluster/transition_dlm_census.py" --selftest
)
set_tests_properties(cluster_host_transition_dlm_census PROPERTIES
    LABELS "unit;cluster;cluster_host;dlm;crash-safety"
    TIMEOUT 300
)

# ---- rd vms-ac4f: the frame-conformance gate asked of a BOOTED node --------
# cluster_frame_conformance_gate above asks "do the senders ctest can drive
# emit grounded bytes?". This asks the question a bugcheck asks: of everything
# an OVMX node really put in front of a real VAX's executive, in every capture
# this repo has committed, which frames does the table describe and do the
# described ones hold? Plus the RATCHET -- an undescribed shape must be named
# in capture-shape-ratchet.tsv, and a row there for a shape now covered is
# stale, so the list only shrinks and the end state is empty. The --selftest
# proves the gate can fail on each of those three rules; a gate that cannot
# fail would let the next ungrounded shape through silently.
add_test(NAME cluster_capture_conformance_gate
    COMMAND python3
        "${CMAKE_SOURCE_DIR}/tests/cluster/conformance/run_capture_gate.py"
)
set_tests_properties(cluster_capture_conformance_gate PROPERTIES
    LABELS "unit;cluster;cluster_host;crash-safety"
    TIMEOUT 180
)

add_test(NAME cluster_capture_conformance_gate_selftest
    COMMAND python3
        "${CMAKE_SOURCE_DIR}/tests/cluster/conformance/run_capture_gate.py"
        --selftest
)
set_tests_properties(cluster_capture_conformance_gate_selftest PROPERTIES
    LABELS "unit;cluster;cluster_host;crash-safety;negctl"
    TIMEOUT 120
)

# ---- rd vms-6e6: body[28:30] of a DLM lock request is a FIELD, not residue --
# OVMX's builder writes zero there. For most spans that is right -- a real
# request leaves residue and rd vms-42de says this node sends zeros rather than
# its own kernel memory -- but a real request is zero at body[28:30] only 36
# times in 21,496, because the value is decided by the RESOURCE FAMILY, which a
# stale buffer cannot do. --selftest pins that table against the committed
# corpus so the item's numbers cannot drift from the bytes they came from. It
# says only what the bytes ARE: which bit means which $ENQ option is unpublished
# and may only be assigned by a driven one-variable capture.
add_test(NAME cluster_host_dlm_request_flags_census
    COMMAND python3
        "${CMAKE_SOURCE_DIR}/tools/cluster/dlm_request_flags_census.py" --selftest
)
set_tests_properties(cluster_host_dlm_request_flags_census PROPERTIES
    LABELS "unit;cluster;cluster_host;dlm;crash-safety"
    TIMEOUT 120
)

# ---- rd vms-94a: the executive's CLUSTERWIDE logical-name tables -----------
# src/kernel-core/vms_lnm.c compiled UNCHANGED on the host, the way vms_lock.c
# is above: lnm_shim/ FIRST redirects its "vms_internal.h" to
# lnm_host_internal.h and its backend to exec_kbackend_host.h; src/kernel
# supplies the portable vms_ioctl.h / vms_lnm.h.
add_executable(test_lnm_cluster test_lnm_cluster.c
    ${CMAKE_SOURCE_DIR}/src/kernel-core/vms_lnm.c
    exec_kbackend_host.c)
target_include_directories(test_lnm_cluster PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/lnm_shim
    ${OVMX_CLUSTER_CORE_DIR}
    ${CMAKE_SOURCE_DIR}/src/kernel
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(test_lnm_cluster PRIVATE Threads::Threads)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_lnm_cluster PRIVATE -Wall -Wextra)
endif()
add_test(NAME cluster_host_test_lnm_cluster COMMAND test_lnm_cluster)
set_tests_properties(cluster_host_test_lnm_cluster PROPERTIES
    LABELS "unit;cluster;cluster_host;lnm"
    TIMEOUT 30
)

# ---- rd vms-0db: a HOLDER's WAITING and CONVERTING locks in op-0x12 and
# op-0x08. A real holder sends one record per LKB it owns in the tree, granted,
# converting and waiting alike: body[30] the requested mode, body[31] the
# granted mode (0 if never granted), body[110] the queue state (01 granted,
# 00 converting, ff waiting), in queue order per resource. Every cell of the
# vms-0db arms is checked against SDA, and the corpus rule (answer body[28] ==
# 0x10 | record body[108]) is pinned.
add_test(NAME cluster_host_dlm_waiting_record_census
    COMMAND python3
        "${CMAKE_SOURCE_DIR}/tools/cluster/dlm_waiting_record_census.py"
        --selftest "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(cluster_host_dlm_waiting_record_census PROPERTIES
    LABELS "unit;cluster;cluster_host;dlm;crash-safety"
    TIMEOUT 180
)
