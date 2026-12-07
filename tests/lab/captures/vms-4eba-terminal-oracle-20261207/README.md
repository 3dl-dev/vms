# vms-4eba: the executive terminal driver vs the real-VAX keystroke oracle -- resolved on current main

Epic question (rd vms-4eba, Baron 2026-10-08): typed characters echoed
immediately while waiting for the `$` after login -- Linux behaviour, not
VMS (VMS holds type-ahead unechoed until a read consumes it). Root then:
no executive-resident terminal driver; interactive UX unmeasured.

## Method

- Tree: main `eb3555092` (branch `oracle-keystroke-20261207`).
- Runtime: `ovmx-boot:latest`, built from `distro/Dockerfile.bootable` at
  `d9178c38d`. Provenance note: between `d9178c38d` and `eb3555092` nothing
  in the terminal driver, the oracle, the cases or the goldens changed (the
  range is the `--host-parity` lane + captures), so the measurement reflects
  current main.
- Run: `tests/qemu/test_keystroke_oracle.sh` plays all 45 case scripts
  (371 steps, incl. the TA.* type-ahead family) into OPA0: with the same
  timing the scripts were played into real OpenVMS VAX V7.3 / Alpha V8.4
  consoles, then `ksdiff.py --report` diffs every step against the goldens
  through the known-diff ratchet (unlisted difference fails; listed entry
  that now matches also fails).

## Verdict (`ks-oracle.log`, raw run)

`== keystroke oracle: 371 steps -- 367 match, 4 differ, 0 missing ==`
`ksdiff: 4/371 steps differ from real OpenVMS, 4 known; gate OK`

- **TA.WAIT and TA.WAIT.CR -- the type-ahead-while-waiting legs that are
  the epic's observation itself -- MATCH every step** against the VAX V7.3
  goldens.
- The vms-bd71 lineage (LOGIN.BANNER U/N/P, LOGOUT L/R/X, TA.USERNAME U)
  MATCHes; its known-diff entries were deleted by #1903 (`0bbe88bf3`) and
  stay deleted.
- The 4 residual differences are all known, ratcheted, and attributed:
  `EDT.KEYPAD3-TW` + `Q.EDTNUM2-T1` (vms-c37: a VAX EDT uninitialised-read
  bug -- reproducing it would be reproducing a defect, clean-room call) and
  `HLP.NAV-H` + `HLP.NAV-S` (vms-f9e: the help TEXT is OVMX's own, per the
  clean-room invariant; the framing matches).

The executive terminal driver (src/kernel-core/vms_tt.h,
src/kernel/vms_tt_linux.c, src/kernel-netbsd/vms_tt_netbsd.c -- built out
over #1579/#1603/#1604/#1639/#1659/#1903) replaces the substrate line
discipline: canonical mode, ECHO, ICANON and ISIG are no longer the
substrate's to toggle; the executive owns echo, type-ahead and line
editing, and the keystroke oracle measures it against real-hardware
goldens on every run.

Closed rd vms-4eba citing this run.