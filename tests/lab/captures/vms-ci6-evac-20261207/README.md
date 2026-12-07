# ci6 evacuation re-fire, 2026-12-07 (vaxlab-3) — PASS evidence for the vms-5b7b fix

`ci6evac-052655` is the post-fix re-fire of the ci.6 rolling-evacuation ladder
(rd vms-1e58), run after the zero-hash-cell fix (#2094, 0bc1d2795) landed on
main. The previous fire (`ci6evac-021920`, evidence in
`tests/lab/captures/vms-ci6-evac-20261206/`, PR #2095) bugchecked the real
VAX V7.3 (VAX2, LOCKMGRERR) the instant OVMXE's directory-node
end-of-records carried a zero hash cell. This fire: **VERDICT PASS, C1–C5,
0 bugchecks** -- the transition that killed VAX2 ran clean.

## Contents

- `ci6evac-052655/` — timeline, clock alignment (every node within 0.30 s of
  the pod clock), grade (the C1..C5 PASS lines + VERDICT), and the three
  console tails (vax1/vax2/ovmxe). The run: VAX1 wrote the workload seq
  1..136, was removed (`SHUTDOWN REMOVE_NODE`), the OVMXE standby continued
  the shared `VAX1DATA` volume at seq 137..228 **contiguous**, VAX2's
  EX/NOQUEUE probe was answered `%SYSTEM-W-NOTQUEUED`, and quorum was never
  lost (VAX2 Q=2 V=3, 0 bugcheck/quorum lines).
- `boot-r2.log` — the OVMXE boot + gate transcript: the frame-conformance
  gate over all 29 grounding-table types (every negative control "refused
  the corrupted frame, as it must"), cluster group 1 read out of the
  initramfs that boots, artifacts from CI run 47748624056 with
  SOURCE_COMMIT == the lab branch head (`931fa349f` = main `0bc1d2795` +
  two LAB-ONLY commits).
- `fire-r2.log` — the full fire transcript: PRECHECK (Q=3 V=4 N=3; survivors
  quorate 3>=3), clock align, the step ladder, and the grading output.

OVMXE ran the fix: its end-of-records hash cells are derived through
`vms_dlm_name_hash_proven` (or withheld and counted) -- never zero.

## Disclosures

Staging used the rd vms-9676 cred dance: LAB-ONLY patches to `vput.py` and
`ci6_evac.sh` on the unmerged lab branch (`lab/vms-1e58-refire`), FTP
password staged as `.pw` inside vaxlab-3's `/lab/run-ci6evac/` (residue
there; the local temp file was deleted after the fire). The EVACWL staging
and the cred patches are LAB-ONLY and never merge.