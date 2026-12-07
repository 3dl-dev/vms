# vms-194 (e): the release fire -- PROVEN on the wire (fire-5), with the full trail

Question (rd vms-194 done-condition (e), split out of vms-3ac): a lab fire in
which OVMX releases a lock a real VAX masters, at a mode other than CR, with
no bugcheck and no CNXMGRERR on any console. Predictions were pre-registered
in PLAN.md (committed 4844ac557, BEFORE any pod was touched).

## Method

- Cluster: vaxlab-3 pod (StatefulSet), two real OpenVMS VAX V7.3 nodes
  (VAX1, VAX2) + one booted OVMX node (OVMXE), the general configuration with
  OVMX LOCKDIRWT=0 (the fire env passes it through; without it OVMXE boots at
  the default weight and WINS every new-tree election -- see fire-1).
- Artifacts: build-boot run 47827349296, SOURCE_COMMIT 30826b900
  (branch lab/vms-194-e-fire: RMPDEQ.C + mk_rmpdeq_native.sh + the
  Dockerfile.bootable staging), ovmx_fire.sh gates (frame conformance for
  dlm_deq + cluster group 1) green on every launch.
- OVMX-side driver: RMPDEQ (tests/lab/ci6/RMPDEQ.C) -- ENQ at the held mode,
  the executive's own GETLKI read-back as the console record, a deliberate
  10-second quiet gap, then the one sys$deq frame.
- VAX-side holder for the final fire: the arm's DLMENQ (committed source,
  re-staged by FTP + MACRO + LINK) at NL, held via a telnet session
  (vaxholder2.py, response-logged).
- Capture: the fire's own tcpdump on the pod's br0, ethertype 0x6007
  (fire5-wire.pcap.gz); census by tools/cluster/dlm_deq_census.py
  (census-v194e5.txt).

## Fires

1. **fire-1** (attempt with default weight): VAX1's ENQ for a fresh name went
   TO OVMX, and OVMX ANSWERED the grant (cat-0x82 op-0x01 at 13:36:45) -- at
   the default director weight OVMX won the tree election and became master,
   so its own release was local. Honest null; the decode of those three frames
   is what pointed at the weight variable.
2. **fire-3b** (LOCKDIRWT=0, OVMX first enquirer): OVMX's ENQ crossed to VAX1,
   which answered cat-0x82 op-0x01 with **body[34] = 0xf9** (the directory
   answer marker) and body[24:28] == the lkid the console reported granted --
   OVMX mastered the fresh tree on VAX's 0xf9 and released it as the
   e09-shaped directory REMOVAL (cat-0x02 op-0x04, name-bearing, body[4:8]=0,
   body[30]=body[32]=0). Not a defect: e09 PREDICTION §(b)/E1 grounds exactly
   this shape ("a resource this node mastered on an 0xf9 from a remote
   directory node is deleted -> send that node the R1 removal; one removal per
   mastery; VAX1 takes them silently, does not bugcheck"). But it is NOT the
   op-03 DEQ the done-condition's proxy scenario needs.
3. **fire-4** (VAX1 pre-enquires, then releases; OVMX enqueues): OVMX again
   self-mastered (the empty tree did not persist for it) -- census "OVMX 0".
4. **fire-5** (THE fire): the VAX-side holder acquired the name BEFORE OVMXE
   booted; OVMXE's boot-time lock rebuild exchanged the name's information
   with VAX1 on the wire at 16:18:09 (both directions, name-bearing); OVMX
   then enqueued (name-bearing ENQ frame at 16:21:40.680), held through the
   10-second quiet gap, and released -- and the release crossed the wire as
   the real thing:

## Fire-5 verdicts (pre-registered predictions)

- census: `cat-0x02 op-0x03 releases: REAL 26, OVMX 1` -- **the op-03 DEQ
  from OVMX is on the wire**, addressed to VAX1 (aa:00:04:00:01:04).
- **P-A: body[30] (abs 102) const 00 (1/1), body[32] (abs 104) const 00
  (1/1)** -- the measured REL_CELL and its mirror, on a real wire DEQ. The
  held mode this run was NL; the mode-independence of the emitted cell is
  proven by the nine-arm driven census (ARM.md, P1: constant 0 across every
  mode) and the builder writes the constant regardless.
- **P-B: body[4:8] = 00 00 00 00 (1/1 each)** -- the release opens no
  transaction (the D1/#1852 fix, on the wire).
- **P-C: all three consoles clean** -- 150-line windows on VAX1, VAX2, OVMXE:
  zero bugcheck / CNXMGRERR / %CLUSTER / LOCKMGRERR / quorum-lost lines.
- **P-D: the cluster held** -- SHOW CLUSTER after the release: CN=3, VAX1,
  VAX2, OVMXE all MEMBER.
- The census's "never seen" section flags ONLY body[0:4] -- the CM-stamped
  send/ack message numbers, which differ per dialog by design (the builder
  does not produce them; pcap_to_conformance's header documents the same for
  wire frames). Not a fidelity violation.

## Lab findings recorded along the way (not chased here)

- The batch route is broken in this lab image: SUBMIT jobs die at
  `%LOGIN-F-CMDINPUT, error reading command input` (no entry survives, no
  HOLD.LOG) -- the telnet holder was the working substitute. DLMENQ itself is
  silent on ENQW failure (its MAR's BRW 90$ path), so holder verification
  has to go through the wire, not SHOW SYSTEM.
- The pod->VAX network went down mid-session (ICMP loss, telnet ENETUNREACH)
  with VAX1's OS alive; the pod restart recovered it. Incidental; recorded.
- dlm_deq_census counts op-03 releases only and reported "OVMX 0" through
  fires 3b/4 while OVMX was emitting e09-faithful op-04 removals -- the
  census-blindness defect tracked in rd vms-1d0 (it nearly caused a phantom
  regression chase; the extension to count removal frames separately stands).
- OVMX's granted-read-back after fire-5's ENQ printed
  `$GETLKIW failed, status %X00000014` (fires 3b/4 read back clean) -- a
  proxy-state read-back anomaly, recorded, impact none on the wire result.

## Evidence files

- PLAN.md -- the pre-registration (committed before the pod was touched).
- census-v194e5.txt -- the full census run over fire-5's capture.
- fire5-wire.pcap.gz -- fire-5's br0 capture (THE fire: boot rebuild exchange,
  the ENQ, and the op-03 DEQ with its zero cells).
- fire3b4-wire.pcap.gz -- fires 3b/4's capture (the 0xf9 exchange, the
  op-04 removals, and fire-4's null -- the contrast that fixed the diagnosis).

Closed rd vms-194 citing this capture and the run above.