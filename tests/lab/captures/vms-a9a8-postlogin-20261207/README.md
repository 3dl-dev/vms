# vms-a9a8: post-login DCL `$` re-derived on current main -- GONE

Question (rd vms-a9a8, residual fragment of vms-f4e's 2026-10-14 note,
V0.7-9 visitor-gate demo run 38483472460): "OVMXA reaches Username: but
never shows a DCL $ after login." The demo gate itself expects OVMX nodes
at a logged-in DCL `$` (tools/cluster-web-demo/visitor-gate.mjs).

## Method

- Tree: main at `d9178c38d` (V0.7-15+), branch `work/vms-a9a8-postlogin`.
- Image: `docker build -f distro/Dockerfile.bootable -t ovmx-boot .` from
  that tree (self-contained: QEMU + kernel + initramfs + distribution disk).
- Run: `docker run --rm -v
  tests/qemu/test_boot_scsnode_hostname_e2e.sh:/test.sh:ro --entrypoint
  bash ovmx-boot /test.sh` -- the standing boot e2e whose every scenario
  exercises the full login leg on a real boot: `Username:` -> SYSTEM ->
  `Welcome to OpenVMX` -> DCL `$` (waitfor `'$ '`, 90 s) -> DCL command
  round-trip (F$GETSYI).

## Verdict

`ovmx-boot-scsnode-e2e.log` (raw run): **30/30 checks passed, 0 failed** --
"ALL SCSNODE/HOSTNAME BOOT CHECKS PASSED -- REAL BOOT, REAL PARAMETER
FILE, NOT A MOCK". Both boots of the positive case and the negative case
reach the login prompt, SYSTEM logs in, and the DCL `$` appears and accepts
commands. The V0.7-9-era symptom does not reproduce on current main; the
e2e that proves it is already a standing CI gate
(.github/workflows/ci-changes.yml, ci-release-e2e.yml), so the post-login
prompt stays covered.

Closed rd vms-a9a8 citing this run.