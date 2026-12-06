# ci6 evacuation fire, 2026-12-06 (vaxlab-3) — evidence for rd vms-5b7b / vms-1e58

Two `ci6_evac.sh` fires on pod **vaxlab-3** (real OpenVMS VAX V7.3 ×2 + OVMX),
the R1e58 re-fire of the evacuation ladder after #2019 (vms-5fa) and the
#2034 quorum proof landed.

## Runs

| dir | verdict |
|---|---|
| `ci6evac-021344/` | first attempt, aborted early — timeline only, kept for the record |
| `ci6evac-021920/` | **the fire**: S1–S5 all correct, then VAX2 (real V7.3) bugchecks `LOCKMGRERR` at 02:27:48, ~20 µs after the second owed-set end-of-records frame reached it. Graded FAIL: C1–C4 ungradable (fire aborted at STEP 6), C5 unambiguous. |

## What `ci6evac-021920/` holds

- `timeline.txt` — the fire's own step log (S1 standby→EX in 5 s, S4 handoff +
  seq-137 takeover, S5 `%SYSTEM-W-NOTQUEUED` probe correct, clocks aligned).
- `clock.txt`, `grade.txt` — clock alignment and the grader's verdict output.
- `vax1.log`, `vax2.log`, `ovmxe.log` — console tails. `vax2.log` carries the
  bugcheck; `ovmxe.log` shows the op-0x11 notifications (VAX1's four resources:
  `SYS$_$2$DUA0:`, `VCC$vSYSDSK1`, `F11B$aSYSDSK1`, `F11B$bSYSDSK1`) and the
  correct downstream quorum-lost freeze (2 votes < 3 after VAX1 left + VAX2 died).
- `wire/wire.pcap.gz` — the full wire capture, 280105 frames, gzipped.
  Uncompressed sha256:
  `444774a68af182c391ec8fd4910deb22368a0fb06507049c0cef5e4b293e6fd2`.
  MACs: OVMXE `52:54:00:00:e5:01`, VAX1 `aa:00:04:00:01:04`,
  VAX2 `aa:00:04:00:02:04`.
- `wire/crash-window.hex.txt` — the decoded crash window (the two zero-cell
  op-0x13s OVMXE sent as the LOCKDIRWT=1 directory node holding nothing;
  VAX2's death 20–22 µs after the second).
- `wire/decode.py` — the frame decoder used for it.

## Finding (rd vms-5b7b)

The hash cell `body[128:132]` of OVMXE's end-of-records frames was **zero**.
Every real end carries the derived directory hash (63 of 63 captured ends;
VAX3's `rm-13-notif` cell `0xc54eeae` corroborated on the wire and in its SDA).
Fix: PR #2094 — derive through `vms_dlm_name_hash_proven()`, withhold (and
count) only when the identity is outside the proven coverage. Re-fire to follow
the fix's landing.

## Disclosure

The fire's staging used two LOCAL, uncommitted patches to
`tests/lab/tools/vput.py` and `ci6_evac.sh` (FTP credential rotation, rd
vms-9676 — the hardcoded `SYSTEM/'system'` pair broke staging with 530).
They are deliberately NOT part of this evidence commit; the residue credential
file `/lab/run-ci6evac/.pw` was left in pod vaxlab-3 and is noted in vms-9676.