# vms-97c9 increment 3 -- the EPID wire proof (fire-97c9, 2026-12-08)

The executive mints an EPID (census-pinned form, `src/kernel-core/vms_dlm_epid.h`,
#2102/`ad6a2ce20`); both substrates carry `epid_local` and the engine composes
it into body[20:24] at both writers (#2103/`6afdfc576`). This is the evidence
that the composed EPID crosses to real OpenVMS VAX V7.3 nodes and is answered
as a legible request-cell -- no `0xfe` refusal, no LOCKMGRERR, no bugcheck.

## Configuration

- Pod `vaxlab-3`: VAX1 (csid 00010001, sysid 1025) + VAX2 (csid 00010002,
  sysid 1026), both real OpenVMS VAX V7.3; cluster group 1.
- OVMX node `OVMXF0`, SCSSYSTEMID 1986, MAC 52:54:00:00:e5:01, tap3,
  `LOCKDIRWT=0` (mandatory -- fire-1 of vms-194-e: default weight makes OVMX
  win the tree election and its requests stay local), `OVMX_FIRE_GROUP=1`.
- Boot artifacts: `build-boot-artifacts` from `fire-vms-97c9` HEAD
  `f2fd797caac4c547c7a981d911ac33fc3006212a` (= main `6afdfc576` + the
  LAB-ONLY RMPDEQ default-spec patch), SOURCE_COMMIT-pinned, SHA256-verified.
  Gates green: frame conformance over {cm_model, cm_ack, cm_commit,
  scs_conreq_mscp, dlm_dir_reg, dlm_enq_req, dlm_enq_ans_queued,
  dlm_enq_ans_notqueued, dlm_deq, dlm_deq_vb, dlm_grant_notify} + group 1
  read out of the initramfs that booted.

## Evidence files

- `fire97c9-wire.pcap.gz` -- the pod's br0 capture (`ether proto 0x6007`,
  tcpdump -U, started by the first node of the tag), covering OVMXF0's boot,
  cluster join, startup lock-rebuild exchange, and its operational traffic.
  Pulled with `kubectl -n ovmx-lab cp vaxlab-3:/lab/run-fire/fire97c9/wire.pcap`.
- `census-v97c9.txt` -- `tools/cluster/dlm_pid_cell_census.py census` +
  `answers` over that capture.
- `attrib97c9.py` -- the per-node attribution + EPID decode (reuses the
  census tool's constants: OFF_CAT/OP 80/81, OFF_CELL 92, OFF_STATUS 106,
  FRAME_LEN 204, ETH_SCA 0x6007; OVMXF0's frames by src MAC).

## Findings (all off-lab, from the capture above)

1. 3530 DLM frames total. OVMXF0 sent 917; the VAXes sent the rest.
2. **OVMXF0's op-0x01 request cells: 259 pid-shaped**, decoded exactly:
   - slot 1 (high half 0x2020): epid_local 00000206, 0000020b, 00000211,
     00000213 (x124), 0000021c -- 130 cells;
   - slot 2 (high half 0x2040): epid_local 0000020e, 00000210, 00000212
     (x124), 00000218 -- 129 cells.
   Every value inside the measured corpus envelope (21,269 pid-shaped cells,
   2026-12-07 re-measurement, zero violations): top byte 0x20, slot bits
   22..21, local halves within 0x0202..0x07cd.
3. The repeated x124 pair (0x20200213 / 0x20400212) reads as the PROXY writer
   (`dlm_proxy_fill_post` relaying VAX1/VAX2 request cells riding OVMXF0's
   path); OVMXF0's own request cells are the direct writer's (`req_pid`).
   Both writers of body[20:24] are proven live on one wire.
4. **Every directory answer to OVMXF0 carries a valid result** -- statuses
   0x00/0x20/0x43/0x72/0xbc/0xf9 across the capture; **zero body[34]=0xfe
   refusals anywhere**. The census `answers` leg agrees corpus-wide (423
   valid answered cells).
5. Attribution cross-check: OVMXF0's op-0x05 node-info frames carry
   000007c2 = 1986 = its own SCSSYSTEMID (VAX1 0x401=1025 and VAX2
   0x402=1026 appear in the same family).
6. One op-0x01 ZERO cell from OVMXF0: the boot window, before the executive
   had the club-synced live CSID to compose a grounded slot from -- the
   wiring's documented honest refusal (no half / ungrounded slot -> zero,
   never a modulo wrap). It is the refusal policy visible on the wire.

## The lab incident (recorded honestly)

Mid-cycle the lab went down: VAX2 crashed (TCPIP$FTP_1 process dump ->
orderly SYSTEM SHUTDOWN -> halt; every subsequent boot attempt ends at the
crash-dump register screen) and VAX1 rebooted (cause unknown) into a stuck
%LOGIN-F-CMDINPUT display. Both failures fall inside the OVMX activity
window. Baron's ruling (2026-12-08): PARK -- no console poking, crash dumps
preserved as evidence; if the dumps implicate OVMX traffic a new rd item is
filed from them; the golden-disk restore is his call, not ours. OVMX nodes
were unaffected (OVMXF0 was a healthy MEMBER on both VAXes before the
incident; OVMXH0 booted during it, join unconfirmed). Consequence for this
item: the deliberate-ENQ demonstration (RMPDEQ: EX enq -> GETLKI read-back
-> 10s quiet -> one DEQ) has NOT run -- `rerun97c9.sh` (host-side runbook,
guards + full sequence) executes it the moment the lab is confirmed healthy.
The wire proof above does not depend on it: the composed cells and the
directory's valid answers are already on the record.

## Verdict

PROVEN on the wire, off-lab: a real VMS V7.3 cluster answered the wired
build's composed EPID requests as legible cells (259/259 valid-formed, zero
refusals), with the honest boot-window refusal visible exactly where the
policy says. The RMPDEQ demo fire completes the demo gate when the lab
returns; this record ships with the fire evidence either way.

## Pointers

- Form + allocator + refusal policy: `src/kernel-core/vms_dlm_epid.h`
  (#2102, `ad6a2ce20`); wiring + twins + fixtures (#2103, `6afdfc576`).
- Cell grounding row: `tests/cluster/conformance/frame-grounding.tsv`
  (`dlm_enq_req`, offset 92) -- updated with the 2026-12-07 re-measurement
  and this fire in the same PR.
- Census correction that started it: slot bits are 22..21 (not the October
  note's 21..20); 21,269 pid-shaped cells, zero violations.