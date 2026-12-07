# vms-194 (e): the release fire -- PRE-REGISTERED before any pod is touched

**Registered 2026-12-07, before the lab is rebooted, before the fire branch
exists, before any capture.** rd vms-194's done-condition (e): a lab fire in
which OVMX releases a lock a real VAX masters, at a mode other than CR, with
no bugcheck and no CNXMGRERR on any console. Predictions below are fixed
NOW so the reading cannot be fitted afterwards.

## What is already ground (not re-measured here)

- body[30] is CONSTANT 0 across every held mode (ARM.md P1, 9 arms,
  vms-194-release-arm-20261021); body[32] mirrors body[30] (P3, 41,049/41,049).
- A release opens NO transaction: body[4:8] == 0 (D1, #1852; 0 of 9,858 real).
- The builder now writes VMS_DLM_DEQ_REL_CELL (0) at body[30] AND body[32],
  and the inbound rel_cell is parse-only on main.
- The frame family this fire exercises is the one that bugchecked a real VAX
  twice (vms-3ac INVLOCKID; CNXMGRERR envelope class) -- the fire is the
  release-path innocence proof the census could not give alone.

## Environment and topology

- Pod: vaxlab-3 (restarted this session: vax1 was found HALTED post-shutdown;
  a pod restart restores all nodes through the known-good provisioning path).
- Two real OpenVMS VAX V7.3 nodes (VAX1, VAX2) + one booted OVMX node, the
  general configuration: OVMX LOCKDIRWT 0, both VAXes LOCKDIRWT 1.
- OVMX artifacts: build-boot-artifacts run on a fire branch cut from
  origin/main 2341b89df, carrying ONLY the staged drivers (lab-only commits,
  the December-2026 pattern); ovmx_fire.sh pins SOURCE_COMMIT == the branch
  head and refuses a dirty tree.

## Drivers (one variable: the emitted release frame; single mode, single name)

- VAX1 side: the arm's RMDEQ.MAR pattern (MACRO -- the VAX oracle has MACRO +
  LINK, no C compiler): ENQ the named resource, HOLD it. VAX1 thereby masters
  the tree and is the recorded master of every grant in it.
- OVMX side: a new minimal native driver (RMHOLD.C pattern: cc -> LINK.EXE ->
  VMS-native ET_DYN, IMGACT, symbol-vector-index externals; DECC$SHR +
  LIBVMS$SHR as the only two producers): ENQ the same name at **EX**, read the
  grant back through sys$getlkiw (mode + master CSID printed to the console as
  the fire's record), then sys$deq. No file I/O, no loop.
- DCL has no ENQ/DEQ verbs on OVMX (verified: src/vmsdcl knows only
  ENQUEUE_LIMIT), which is why the drivers are native.

## Sequence

1. Cluster up: VAX1 + VAX2, SHOW CLUSTER on both, CN >= 2.
2. VAX1 drives its ENQ-and-HOLD (tree mastered on VAX1).
3. Boot OVMXE into the cluster (ovmx_fire.sh; frame-conformance gate over the
   shipped senders as the fire requires).
4. OVMX enqueues the name at EX; the read-back must show VAX1's CSID as the
   master (OVMX is a proxy holder -- that is the whole point).
5. OVMX dequeues; the DEQ crosses to VAX1, the true master.
6. tcpdump on the pod's br0 for the window; census over the new capture.

## Pre-registered predictions

- P-A: the emitted cat-0x02 op-0x03 carries body[30] == 0 AND body[32] == 0
  -- NOT 5 (the EX lock mode the old builder wrote), NOT 1.
- P-B: body[4:8] == 0 (no transaction on a notification).
- P-C: VAX1 accepts the release: no bugcheck, no CNXMGRERR, no %ERROR on any
  of the three consoles; VAX2 likewise.
- P-D: the cluster holds: CN >= 2 after the release; the tree's master is
  unchanged (VAX1); no state-transition churn beyond the release itself.
- P-E: census (tools/cluster/dlm_deq_census.py + the frame-conformance gate):
  every OVMX DEQ cell in-envelope; zero deviations.

## Failure criteria

Any bugcheck on any console; any CNXMGRERR; P-A or P-B violated on the wire;
the cluster degraded after the release. Any of these closes the fire RED and
the item stays open with the capture as evidence.

## Honest-pivot clause

If the OVMX sys$enqw/sys$deq seams misbehave on the real cluster in ways the
host tests did not predict, the fire records it and pivots to the converter
path or files the gap -- it never fakes a pass and never edits a prediction
after the fact.

## Evidence to commit

PLAN.md (this file, committed BEFORE the fire), FIRE.md (run log), the three
console logs, the pcap window, the census output, absence.txt (bugcheck +
CNXMGRERR greps over the consoles, expected zero), and the timing file.