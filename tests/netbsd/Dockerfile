# Dockerfile for the OVMX/NetBSD amd64 harness (rd vms-7f7, epic vms-8e8).
#
# Carries qemu-system-x86_64 + anita + the NetBSD serial-console tooling, so the
# whole "boot NetBSD/amd64 and assert uname" proof runs inside one container --
# nothing is installed on the host. This is the NetBSD-substrate sibling of
# tests/qemu/Dockerfile (which does the same for the Linux vms.ko executive).
#
# This is BUILD/TEST TOOLING, not a runtime (CLAUDE.md Rule 9 /
# docs/runtime-target.md): it boots a real NetBSD guest in QEMU to TEST it,
# exactly as tests/qemu/ boots a real Linux guest. NetBSD-as-a-real-runtime is
# the product goal of epic vms-8e8; a QEMU harness that boots it for testing is
# tooling.
#
# Usage:
#   docker build -f tests/netbsd/Dockerfile -t ovmx-netbsd-ktest .
#   docker run --rm -v "$PWD/.netbsd-cache:/cache" \
#              --device /dev/kvm ovmx-netbsd-ktest      # --device optional
#
# Exit 0 = NetBSD booted and `uname -srm` asserted; nonzero = failure/timeout.

FROM ubuntu:24.04

ENV DEBIAN_FRONTEND=noninteractive

# qemu-system-x86  : the amd64 emulator anita drives
# qemu-utils       : qemu-img (disk image handling)
# python3/pip      : anita is a Python program
# python3-pexpect  : anita "screen scrapes" the serial console via pexpect
# genisoimage      : anita builds the install-sets ISO with mkisofs/genisoimage
# curl/ca-certs    : anita downloads the pinned release from archive.netbsd.org
# gzip, cpio       : anita unpacks release media
RUN n=0; until [ "$n" -ge 3 ]; do \
    apt-get update -o Acquire::Retries=5 -o Acquire::http::Timeout=25 -o Acquire::https::Timeout=25 && apt-get install -o Acquire::Retries=5 -o Acquire::http::Timeout=25 -o Acquire::https::Timeout=25 -y --no-install-recommends \
        qemu-system-x86 \
        qemu-utils \
        python3 \
        python3-pip \
        python3-pexpect \
        genisoimage \
        curl \
        ca-certificates \
        gzip \
        cpio \
        gcc \
        libc6-dev \
    && break; \
    n=$((n + 1)); echo "apt-get update+install failed (attempt $n/3); retrying after backoff" >&2; sleep $((n * 5)); \
done; [ "$n" -lt 3 ] && \
    rm -rf /var/lib/apt/lists/*

# anita is pinned (see tests/netbsd/netbsd_version.env). It is NOT the unrelated
# PyPI package named "anita"; the real tool ships as a tarball from gson.org, so
# we download that, verify its SHA256, and pip-install it. Ubuntu 24.04 marks the
# system Python environment externally-managed; this is a throwaway test image
# with no other Python software to disturb, so installing into it is fine.
ARG ANITA_VERSION=2.18
ARG ANITA_SHA256=fa5ac3a8b3e30a3a35df9254bbee213b28210a396544592c3e604a1e53a294ce
RUN curl -sSL -o /tmp/anita.tar.gz \
        "https://www.gson.org/netbsd/anita/download/anita-${ANITA_VERSION}.tar.gz" \
    && echo "${ANITA_SHA256}  /tmp/anita.tar.gz" | sha256sum -c - \
    && pip3 install --no-cache-dir --break-system-packages /tmp/anita.tar.gz \
    && rm -f /tmp/anita.tar.gz \
    && anita --version

COPY tests/netbsd/netbsd_version.env tests/netbsd/drive_netbsd.py tests/netbsd/run_tests.sh /netbsd/
# The deterministic console driver (rd vms-2d9), imported by ALL three harnesses
# (drive_netbsd.py, drive_netbsd_p2b.py, drive_netbsd_p2c.py). It sits in /netbsd
# next to the drivers, so `import netbsd_console' resolves via the script dir.
COPY tests/netbsd/netbsd_console.py /netbsd/netbsd_console.py
COPY tests/netbsd/netbsd_download.py /netbsd/netbsd_download.py

# P2b (rd vms-bfe) + P2c (rd vms-4b4): the OVMX/NetBSD `vms' pseudo-device, the
# transport seam leaf, and the userspace probes -- staged for the in-guest build.
# The drivers bundle /netbsd/guest-src into an ISO, attach it to the boot, and
# build inside the NetBSD guest. Selected at run time by overriding the
# entrypoint (/netbsd/run_p2b.sh or /netbsd/run_p2c.sh) on the same image.
#
# THE MODULE NOW COMPILES THE SHARED EXECUTIVE CORE. Since P2c, the `vms' module
# builds src/kernel-core/vms_eflag.c (the SAME event-flag facility source the
# Linux vms.ko builds) with the NetBSD backend. So the guest source tree carries
# THREE dirs: kmod/ (the NetBSD backend glue + headers), kernel-core/ (the shared
# facility + shim contracts), and probe/ (the userspace tools + transport). The
# Makefile in kmod/ reaches ../kernel-core for the shared source. P2b builds the
# same module (it just exercises only PING); both drivers stage kernel-core.
#
# --- kmod/: the NetBSD backend glue + its headers ---
COPY src/kernel-netbsd/vms_netbsd.c src/kernel-netbsd/Makefile src/kernel-netbsd/vms_ping.h src/kernel-netbsd/vms_eflag_nb.h src/kernel-netbsd/vms_internal.h src/kernel-netbsd/exec_kbackend_netbsd.h src/kernel-netbsd/exec_list_netbsd.h src/kernel-netbsd/exec_list_netbsd.c /netbsd/guest-src/kmod/
# P4-A (rd vms-f8a): the LAST FOUR facilities' wire-contract headers + the
# hash/rbtree backends src/kernel-netbsd/Makefile's SRCS (and
# tests/netbsd/crosscompile.sh, the per-PR build-only gate) already require --
# vms_internal.h #includes all four, and vms_netbsd.c dispatches their ioctls,
# but the in-guest QEMU build never staged them, so the P2c-era harness could
# only ever build the event-flag facility in-guest. This closes that gap: the
# SAME set crosscompile.sh cross-compiles per PR now also builds+boots+links
# in the QEMU harness.
COPY src/kernel-netbsd/vms_ast_nb.h src/kernel-netbsd/vms_access_nb.h src/kernel-netbsd/vms_mbx_nb.h src/kernel-netbsd/vms_acp_nb.h src/kernel-netbsd/vms_proctab_nb.h src/kernel-netbsd/vms_lock_nb.h src/kernel-netbsd/exec_hash_netbsd.h src/kernel-netbsd/exec_hash_netbsd.c src/kernel-netbsd/exec_rbtree_netbsd.h src/kernel-netbsd/exec_rbtree_netbsd.c /netbsd/guest-src/kmod/
# Logical-name facility (rd vms-72da): the wire-contract twin vms_internal.h
# #includes, and the uvm arena/mmap glue TU src/kernel-netbsd/Makefile's SRCS
# lists. Without these the in-guest `make' fails at `vms_lnm_nb.h: No such file'
# (vms_internal.h:81) and cannot link vms_lnm_{init,cleanup}/vms_ioctl_lnm_*/vms_mmap.
COPY src/kernel-netbsd/vms_lnm_nb.h src/kernel-netbsd/vms_lnm_arena_netbsd.c src/kernel-netbsd/vms_acct_rss_netbsd.c src/kernel-netbsd/vms_sysmem_netbsd.c src/kernel-netbsd/vms_native_p0_netbsd.c /netbsd/guest-src/kmod/
# --- kernel-core/: the shared, substrate-agnostic facility + shim contracts ---
COPY src/kernel-core/vms_eflag.c src/kernel-core/exec_kbackend.h src/kernel-core/exec_list.h /netbsd/guest-src/kernel-core/
# P4-A: the remaining five shared facility sources (rd vms-f8a) -- SAME sources
# the Linux vms.ko and the per-PR crosscompile.sh gate build; no NetBSD copy of
# any facility's logic exists.
COPY src/kernel-core/vms_ast.c src/kernel-core/vms_access.c src/kernel-core/vms_systime.c src/kernel-core/vms_mbx.c src/kernel-core/vms_prot.h src/kernel-core/vms_proctab.c src/kernel-core/vms_lock.c /netbsd/guest-src/kernel-core/
# Logical-name facility source (rd vms-72da) -- the SAME shared source the Linux
# vms.ko and the per-PR crosscompile.sh gate build; listed in the Makefile SRCS.
COPY src/kernel-core/vms_lnm.c /netbsd/guest-src/kernel-core/vms_lnm.c
# Device-table facility source (rd vms-618) -- the executive-resident device
# table behind $ALLOC/$DALLOC/$ASSIGN/$DASSGN/$GETDVI/$DEVICE_SCAN, the SAME
# shared source the Linux vms.ko builds; listed in the Makefile SRCS, so the
# in-guest module build needs it staged (the four-enumeration rule).
COPY src/kernel-core/vms_devtab.c /netbsd/guest-src/kernel-core/vms_devtab.c
COPY src/kernel-core/vms_devtab_fullnam.h /netbsd/guest-src/kernel-core/vms_devtab_fullnam.h
COPY src/kernel-netbsd/vms_devtab_nb.h /netbsd/guest-src/kmod/vms_devtab_nb.h
COPY src/kernel-core/vms_tt.c /netbsd/guest-src/kernel-core/vms_tt.c
COPY src/kernel-core/vms_tt.h /netbsd/guest-src/kernel-core/vms_tt.h
COPY src/kernel-core/vms_tt_oper.h /netbsd/guest-src/kernel-core/vms_tt_oper.h
COPY src/kernel-netbsd/vms_tt_nb.h /netbsd/guest-src/kmod/vms_tt_nb.h
COPY src/kernel-netbsd/vms_tt_netbsd.c /netbsd/guest-src/kmod/vms_tt_netbsd.c
COPY src/kernel-core/exec_hash.h src/kernel-core/exec_rbtree.h /netbsd/guest-src/kernel-core/
# --- Files-11 ODS-2 ACP (vms-d5d): the ACP handlers + the NetBSD block-device
# seam + the genuine ODS-2 codec (ods2_reader/edit, built under -DOVMX_ODS2_KERNEL).
# These joined the module SRCS (src/kernel-netbsd/Makefile) with the ACP flip, so
# the in-guest module build needs them staged. ods2_reader.c/ods2_edit.c live in
# src/vmsfs/ods2 (Makefile .PATH ../vmsfs/ods2) and include "ods2_kcompat.h" +
# "vmsfs/ods2.h" (-I../vmsfs/include). ---
COPY src/kernel-core/vmsfs_acp.c /netbsd/guest-src/kernel-core/vmsfs_acp.c
# rd vms-943: the ACP block cache vmsfs_acp.c includes
COPY src/kernel-core/vms_acp_cache.h /netbsd/guest-src/kernel-core/vms_acp_cache.h
COPY src/kernel-netbsd/vms_blockdev_netbsd.c src/kernel-netbsd/vms_socket_netbsd.c /netbsd/guest-src/kmod/
# rd vms-9394: the executive L2 datalink -- the substrate-neutral facility, its
# NetBSD contract header, and the ONE ABI definition it includes from src/kernel
# (the Makefile reaches guest-src/kernel with -idirafter ${.CURDIR}/../kernel).
COPY src/kernel-core/vms_l2.c src/kernel-core/vms_l2_ring.h /netbsd/guest-src/kernel-core/
COPY src/kernel-netbsd/vms_l2_nb.h /netbsd/guest-src/kmod/vms_l2_nb.h
COPY src/kernel/vms_l2.h src/kernel/vms_l2_station.h /netbsd/guest-src/kernel/
COPY src/vmsfs/ods2/ods2_reader.c src/vmsfs/ods2/ods2_edit.c src/vmsfs/ods2/ods2_kcompat.h src/vmsfs/ods2/ods2_block.h /netbsd/guest-src/vmsfs/ods2/
COPY src/vmsfs/include/vmsfs/ods2.h /netbsd/guest-src/vmsfs/include/vmsfs/ods2.h
# --- FC-P0.1: the executive-resident VMScluster stack's LAN port layer + the
# NetBSD half of the cluster seam (exec_kbackend.h families SS14..SS18). vms_pe.c
# is in src/kernel-netbsd/Makefile's SRCS from its first commit, so the in-guest
# module build needs it and its kernel-core headers staged. ---
COPY src/kernel-core/vms_pe.c src/kernel-core/vms_pe.h src/kernel-core/vms_scs.h src/kernel-core/vms_cnxman.h src/kernel-core/vms_dlm_scs.h src/kernel-core/vms_dlm_quorum.h src/kernel-core/vms_dlm_proxy.h src/kernel-core/vms_rms_lockname.h src/kernel-core/vms_f11b_ser.h src/kernel-core/vms_cluster.h src/kernel-core/vms_cluster_snapshot.h /netbsd/guest-src/kernel-core/
# --- FC-P3.6: the CLUB/CSB model + the CSB ten-state ladder, and the
# RECNXINTERVAL/TIMVCFAIL reconnect loop. Both are in SRCS from their first
# commit for the same reason vms_pe.c is, so the in-guest module build needs
# them staged. ---
COPY src/kernel-core/vms_cnxman_csb.c src/kernel-core/vms_cnxman_csb.h src/kernel-core/vms_cnxman_recnx_fsm.c src/kernel-core/vms_cnxman_recnx_fsm.h /netbsd/guest-src/kernel-core/
# --- FC-P3.7: quorum arithmetic (tracking only) + the $GETSYI cluster
# item-code projection. Same reason as FC-P3.6 above: both are in SRCS from
# their first commit, so the in-guest module build needs them staged. ---
COPY src/kernel-core/vms_cnxman_quorum.c src/kernel-core/vms_cnxman_quorum.h src/kernel-core/vms_cluster_api.c src/kernel-core/vms_cluster_api.h /netbsd/guest-src/kernel-core/
# --- FC-P0.10: cluster SYSGEN parameters loaded into struct vms_cluster.
# In SRCS from this commit (vms_cluster_sysgen.c), so the in-guest module
# build needs it staged. ---
COPY src/kernel-core/vms_cluster_sysgen.c src/kernel-core/vms_cluster_sysgen.h /netbsd/guest-src/kernel-core/
# --- FC-P0.8: the NISCA channel state machine and the codec it builds every
# frame through (FC-P0.6 shared + FC-P0.7 HELLO/SOLICIT). All three are in SRCS
# from this commit for the same reason vms_pe.c is, so the in-guest module build
# needs them staged. ---
COPY src/kernel-core/vms_pe_fsm.c src/kernel-core/vms_pe_fsm.h src/kernel-core/vms_wire_types.h src/kernel-core/vms_cluster_codec.c src/kernel-core/vms_cluster_codec.h src/kernel-core/vms_cluster_codec_hello.c src/kernel-core/vms_cluster_codec_hello.h /netbsd/guest-src/kernel-core/
# --- FC-P3.1 / FC-P3.5 / FC-P3.12: the VMS$VAXcluster SYSAP codec, the
# state-transition barrier's PARTICIPANT side, the p. 7-42 Phase 2 commit both
# halves share, and the COORDINATOR side. All are already in the NetBSD
# module's SRCS (src/kernel-netbsd/Makefile) -- the codec and the barrier were
# listed there without being staged here, which tests/netbsd/check_guest_payload.sh
# reports; these lines close that and keep the new pair from repeating it. ---
COPY src/kernel-core/vms_cluster_codec_cm.c src/kernel-core/vms_cluster_codec_cm.h src/kernel-core/vms_cnxman_phase2.c src/kernel-core/vms_cnxman_phase2.h src/kernel-core/vms_dlm_ldwv.c src/kernel-core/vms_dlm_ldwv.h src/kernel-core/vms_dlm_dir.c src/kernel-core/vms_dlm_dir.h src/kernel-core/vms_dlm_echo_guard.c src/kernel-core/vms_dlm_echo_guard.h src/kernel-core/vms_dlm_pending.c src/kernel-core/vms_dlm_pending.h src/kernel-core/vms_dlm_hash.c src/kernel-core/vms_dlm_hash.h src/kernel-core/vms_cnxman_barrier_fsm.c src/kernel-core/vms_cnxman_barrier_fsm.h src/kernel-core/vms_cnxman_coord_fsm.c src/kernel-core/vms_cnxman_coord_fsm.h src/kernel-core/vms_cluster_codec_vc.c src/kernel-core/vms_cluster_codec_vc.h src/kernel-core/vms_cluster_codec_blk.c src/kernel-core/vms_cluster_codec_blk.h src/kernel-core/vms_cluster_codec_scs.h /netbsd/guest-src/kernel-core/
# --- FC-P2.4: SCS becomes an in-module layer. vms_scs_fsm.c (the SB/CDT
# ladder, the Con.ID allocator, the credit ledger), vms_scs_dir.c (the
# SCS$DIRECTORY / SCS$DIR_LOOKUP SYSAPs), the FC-P2.1 SCS codec they build and
# parse every frame through, and vms_scs.c (the executive glue that binds them
# to the port) all joined src/kernel-netbsd/Makefile's SRCS with this item, so
# the in-guest module build needs them staged. ---
COPY src/kernel-core/vms_cluster_codec_scs.c src/kernel-core/vms_scs_fsm.c src/kernel-core/vms_scs_fsm.h src/kernel-core/vms_scs_dir.c src/kernel-core/vms_scs_dir.h src/kernel-core/vms_scs.c /netbsd/guest-src/kernel-core/
# --- FC-P3.8: the connection manager's GLUE (vms_cnxman.c), the FIRST
# in-module consumer of the join FSM (FC-P3.3) -- which brings its own two
# not-yet-staged dependencies along (FC-P3.4's disk-client discovery walk and
# FC-P6.2's MSCP command codec, E4). All four joined src/kernel-netbsd/
# Makefile's SRCS with this item, so the in-guest module build needs them
# staged. ---
COPY src/kernel-core/vms_cluster_codec_mscp.c src/kernel-core/vms_cluster_codec_mscp.h src/kernel-core/vms_mscp_cl_fsm.c src/kernel-core/vms_mscp_cl_fsm.h src/kernel-core/vms_cnxman_join_fsm.c src/kernel-core/vms_cnxman_join_fsm.h src/kernel-core/vms_cnxman_diag.c src/kernel-core/vms_cnxman_diag.h src/kernel-core/vms_cnxman.c /netbsd/guest-src/kernel-core/
# --- E82: the runtime cluster-emit safety guard (pe_vc_send_frame drops frames
# that violate the measured crash-safe envelope). It joined src/kernel-netbsd/
# Makefile's SRCS with E82 but was not staged here, which
# tests/netbsd/check_guest_payload.sh reports; these lines close that. ---
COPY src/kernel-core/vms_cluster_emit_guard.c src/kernel-core/vms_cluster_emit_guard.h /netbsd/guest-src/kernel-core/
# --- rd vms-c56: which executive operator lines are OPA0: lines. Included by
# exec_kbackend_netbsd.h (exec_console_printf) and vms_cnxman.c. ---
COPY src/kernel-core/vms_cluster_opa0.h /netbsd/guest-src/kernel-core/
# --- FC-P6.3: the MSCP disk SERVER. vms_mscp_srv_fsm.c is the pure server
# (UQB/HQB/HRB + the [state][event] table) and vms_mscp_srv.c is its executive
# glue; both joined src/kernel-netbsd/Makefile's SRCS with this item, so the
# in-guest module build needs them and their headers staged. vms_acp_serve.h is
# the ODS-2 ACP's served-volume projection the glue reads units through. ---
COPY src/kernel-core/vms_mscp_srv_fsm.c src/kernel-core/vms_mscp_srv_fsm.h src/kernel-core/vms_mscp_srv.c src/kernel-core/vms_mscp_srv.h /netbsd/guest-src/kernel-core/
# FC-P6.6: the SERVED-I/O WORKER half -- the ONE cluster TU allowed to call the
# block seam, so the fork thread never stalls on a served disk.
COPY src/kernel-core/vms_mscp_srv_io.c src/kernel-core/vms_mscp_srv_io.h src/kernel-core/vms_acp_serve.h /netbsd/guest-src/kernel-core/
# --- FC-P7.1: the MSCP disk CLASS DRIVER. vms_mscp_cl_io_fsm.c is the pure
# driver (CDDB/UCB/CDRP + the [state][event] table) and vms_mscp_cl.c is its
# executive glue; both joined src/kernel-netbsd/Makefile's SRCS with this item,
# so the in-guest module build needs them and their headers staged. ---
COPY src/kernel-core/vms_mscp_cl_io_fsm.c src/kernel-core/vms_mscp_cl_io_fsm.h /netbsd/guest-src/kernel-core/
# E64: WHEN the class driver may connect (lookup-before-connect; the join
# drives alone). A pure TU, so it builds identically in both kmods.
COPY src/kernel-core/vms_mscp_cl_conn_fsm.c src/kernel-core/vms_mscp_cl_conn_fsm.h src/kernel-core/vms_mscp_cl.c src/kernel-core/vms_mscp_cl.h /netbsd/guest-src/kernel-core/
# rd vms-1ee: the lock manager's WIRE ARM -- the binding that joins the lock
# engine's requester/master seams to the connection manager's cat-0x02 traffic.
COPY src/kernel-core/vms_cluster_codec_dlm.c src/kernel-core/vms_cluster_codec_dlm.h src/kernel-core/vms_dlm_scs_fsm.c src/kernel-core/vms_dlm_scs_fsm.h src/kernel-core/vms_dlm_rm_fsm.c src/kernel-core/vms_dlm_rm_fsm.h src/kernel-core/vms_dlm_scs.c src/kernel-core/vms_dlm_master.h src/kernel-core/vms_dlm_master_wire.h src/kernel-core/vms_dlm_adopt.h src/kernel-core/vms_dlm_epid.h /netbsd/guest-src/kernel-core/
COPY src/kernel-netbsd/vms_lan_netbsd.c /netbsd/guest-src/kmod/vms_lan_netbsd.c
# FC-P0.4: cluster_seam.c (the R3 substrate-contract self-test for the cluster
# seam, called from vms_netbsd.c's MODULE_CMD_INIT) lives under
# tests/netbsd/guest/ in the repo but is staged INTO kmod/ (not probe/) here,
# alongside the Makefile it builds with -- check_guest_payload.sh's resolve()
# only checks kernel-netbsd/ and kernel-core/ (the src/vmsfs/ods2 precedent,
# docs memory netbsd-module-srcs-four-places), so this staging line is NOT
# gate-verified and must be kept in sync by hand.
COPY tests/netbsd/guest/cluster_seam.c /netbsd/guest-src/kmod/cluster_seam.c
# --- FC-P0.5: the cluster FORK CONTEXT. vms_cluster_fork.c is the pure queue/
# dispatch half (no substrate type at all) and vms_cluster_fork_bind.c binds its
# ops to exec_kthread_*/exec_timer_*/exec_mutex_*; both are in the NetBSD
# module's SRCS from their first commit, so the in-guest build needs them. ---
COPY src/kernel-core/vms_cluster_fork.c src/kernel-core/vms_cluster_fork.h src/kernel-core/vms_cluster_fork_bind.c /netbsd/guest-src/kernel-core/
# --- probe/: the userspace tools + the NetBSD transport seam ---
COPY tests/netbsd/guest/vmsprobe.c tests/netbsd/guest/vmseflag.c src/libvmssys/kif_transport_netbsd.c src/libvmssys/kif_transport.h src/kernel-netbsd/vms_ping.h src/kernel-netbsd/vms_eflag_nb.h /netbsd/guest-src/probe/
# P4-A (rd vms-f8a): the cross-process test tools for the remaining five
# facilities (proctab, mbx, lock, access, ast) + the wire-contract headers they
# #include.
COPY tests/netbsd/guest/vmsproctab.c tests/netbsd/guest/vmsexitcompl.c tests/netbsd/guest/vmsmbx.c tests/netbsd/guest/vmslock.c tests/netbsd/guest/vmsaccess.c tests/netbsd/guest/vmscreator.c src/kernel-netbsd/vms_proctab_nb.h src/kernel-netbsd/vms_mbx_nb.h src/kernel-netbsd/vms_lock_nb.h src/kernel-netbsd/vms_ast_nb.h src/kernel-netbsd/vms_access_nb.h /netbsd/guest-src/probe/
COPY tests/netbsd/drive_netbsd_p2b.py tests/netbsd/run_p2b.sh tests/netbsd/drive_netbsd_p2c.py tests/netbsd/run_p2c.sh tests/netbsd/drive_netbsd_p4a.py tests/netbsd/run_p4a.sh /netbsd/

# P4-VFS V4 (rd vms-308) — RETIRED by vms-165. This was the OVMX/NetBSD ODS-2
# vnode/VFS-backend mount+read proof: it staged the NetBSD ODS-2 vnode backend
# (vmsfs_vfsops.c), the shared substrate-neutral ODS-2 core, vmsfs_ondisk.h and
# an in-guest mount(2) helper, plus a host-mastered ODS-2 volume, and mounted it
# in-guest. The whole vmsfs VFS driver (NetBSD vmsfs.kmod + Linux vmsfs.ko + the
# shared kernel-core/vmsfs core + their host helpers guest-vmsfs/, vmsfs-master/,
# run_vmsfs.sh, drive_netbsd_vmsfs.py, mkimage_vmsfs) was deleted -- the runtime
# reads SYS$DISK over the executive Files-11 ACP, never a vmsfs mount.

RUN chmod +x /netbsd/run_tests.sh /netbsd/drive_netbsd.py \
             /netbsd/run_p2b.sh /netbsd/drive_netbsd_p2b.py \
             /netbsd/run_p2c.sh /netbsd/drive_netbsd_p2c.py \
             /netbsd/run_p4a.sh /netbsd/drive_netbsd_p4a.py

# The installed NetBSD image + download mirror live under /cache so they persist
# across runs when a cache volume is mounted there (the cold-install cost is
# paid once). Nothing here bakes the multi-hundred-MB image into a layer.
VOLUME ["/cache"]

ENTRYPOINT ["/netbsd/run_tests.sh"]
