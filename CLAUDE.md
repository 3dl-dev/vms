# OpenVMX

An independent, open-source re-implementation of a DEC-style operating environment (DCL, RMS, VMS
system services, a kernel executive) running above the Linux or NetBSD kernel, built clean-room from
public documentation and observed behavior. See `docs/product-vision.md` and `docs/architecture.md`.

Userland goal: programs, services and runtime libraries work only through VMS-authentic APIs, with no
host C library or host dynamic loader (IMGACT activates images, not `ld.so`). Not yet met: DECC$SHR is
built on musl and DCL and some services still call host libc (`docs/RELEASE-NOTES-0.7-15.md`). The
per-file DCL count is ratcheted down by `tests/dcl/libc_io_baseline.txt`; never add a new use.

## Build and test

Don't install project dependencies on a shared host.

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTS=ON -DBUILD_TOOLS=ON && cmake --build build -j$(nproc)
cd build && ctest --output-on-failure
cmake -B build-static -DCMAKE_C_COMPILER=musl-gcc -DOVMX_STATIC=ON -DBUILD_TOOLS=ON   # bootable initramfs
make -C src/kernel        # vms.ko, the executive (carries the Files-11 ODS-2 ACP)
tests/qemu/run_tests.sh
tools/ci/fast.sh          # local loop
```

Before pushing a change under `src/` or `tests/`, run
`tools/ci/fast.sh --host-parity --no-fixtures --no-qemu`: it uses ubuntu:26.04 like CI, whose gcc
errors on warning classes the host toolchain may not see. Boot steps: `docs/building.md`.

## Invariants

- **Clean-room (Rule 8).** Formats and protocols come only from public OpenVMS documentation and
  observed behavior of real systems. Never disassemble, decompile or copy VSI/HPE source or binaries,
  or paste leaked VMS source. Where public docs give no byte layout, define an OVMX one and label it
  as OVMX's own.
- **One runtime (Rule 9).** Only the real-kernel/QEMU path, with `vms.ko` reached through `/dev/vms`.
  Docker/podman are build and test tooling only. Without the executive, fail honestly; never add a
  userspace fake for an executive facility.
- **No facades (INV-6).** A service that can't do the real thing returns an honest VMS error, never a
  success that shares no real state.
- **Single-source records.** Roadmap, release history and compatibility surface each have one source;
  never hand-edit a generated file.
- **VMS compatibility first** over implementation ease, or hide the difference honestly.
- **Third-party software:** don't vendor a Linux program and adapt it. Where a VMS port exists, build
  OVMX's compatibility surface up until that port compiles unchanged; a hacked Linux artifact is at
  best a labelled temporary bootstrap.
- VMS status codes (odd = success) from `ssdef.h`; `src/libvmssys/` is freestanding
  (`-ffreestanding -fno-builtin`, no glibc); VMS naming (`sys$`, `lib$`, `str$`, `mth$`, `ots$`).
- Tests are mandatory: no skipped, failing or absent test in any layer you touch; don't weaken one.

## Landing changes

- Work is tracked in GitHub Issues; changes go in by PR through the merge queue:
  `gh pr merge <pr> --squash --auto`. Never `gh pr merge` without `--auto`.
- Don't queue a PR stacked on an unmerged PR; land the base, then
  `git rebase --onto origin/main <old-base>`.
- Don't use `workflow_dispatch` as a pre-merge check; the PR gates and queue are the check.
- Each gating workflow ends in a `gate` job needing all other jobs
  (`tools/ci/check_merge_gates.py` enforces it).
- Fix a red main first, through the queue; never map around it. The red-main bot bisects and reverts;
  fix forward only if the revert is wrong. `tools/ci/safe_merge.sh` is emergency-only.
- Append-only lists are directories so PRs don't conflict: a new LIBVMSSYS$SHR universal is a file in
  `src/vmslink/libvmssys_shr.d/`, never a line in `libvmssys_shr.vec` (the released vector, changed
  only by `tools/vmslink/vec_release_cut.sh`); known diffs go in `docs/oracle/*/known-diff.d/`;
  facility negative controls in `tests/qemu/defects.d/<name>.defect`. VMS-ordinal vectors
  (`src/vmslink/vms_vectors/`) stay pinned to VMS offsets.

## Lab consoles

Use only `tests/lab/tools/lab-console.sh send|ctrl|read|stamp <pod> <node> ...`, one command per call,
for emulator consoles in the `ovmx-lab` namespace; no hand-written FIFO writes or `kubectl exec`.
Layout: `tests/lab/README.md`.

## Where truth lives

`docs/architecture.md`, `docs/building.md`, `docs/release-roadmap-to-1.0.md` (generated),
`docs/compat/*.yaml` (rendered to `docs/compatibility-surface.md`).
