#!/usr/bin/env python3
"""Decode crash-window op-0x0D records from the pcap directly; diff vs fdeb safe trace."""
import gzip, json, struct

def decode_body(b, label):
    if len(b) < 132:
        print(f"{label}: SHORT body {len(b)}"); return
    send, ack, txn, tok = struct.unpack_from("<HHHH", b, 0)
    cat, op = b[8], b[9]
    seq = struct.unpack_from("<H", b, 14)[0]
    namelen = b[47]
    name = b[48:48+namelen]
    print(f"{label}: cat=0x{cat:02x} op=0x{op:02x} send={send} ack={ack} txn={txn} tok={tok} "
          f"b12_14={struct.unpack_from('<H',b,12)[0]:#06x} seq={seq:#06x} stamp=0x{b[34]:02x} "
          f"namelen={namelen} name={name!r} b16={b[16]} b46={b[46]}")
    for off in range(0, 132, 16):
        chunk = b[off:off+16]
        hexs = " ".join(f"{x:02x}" for x in chunk)
        ascs = "".join(chr(x) if 32 <= x < 127 else "." for x in chunk)
        print(f"  [{off:3d}] {hexs:<47}  |{ascs}|")

# ---- 1. minimal pcap reader over the fire capture ----
WANT = {27353: "VAX1->VAX2 op0x0A #1", 27360: "VAX2->VAX1 82/0x0F ack",
        27364: "OVMXE->VAX2 op0x0D #1", 27368: "OVMXE->VAX1 f41",
        27369: "VAX1->VAX2 op0x0A", 27372: "OVMXE->VAX2 op0x0D #2",
        27373: "VAX2 LAST-GASP"}
with open("/tmp/opencode/r1e58b/wire.pcap", "rb") as f:
    gh = f.read(24)
    magic = struct.unpack("<I", gh[:4])[0]
    assert magic in (0xa1b2c3d4, 0xa1b23c4d), hex(magic)
    idx, n = 0, 0
    while True:
        ph = f.read(16)
        if len(ph) < 16:
            break
        _, _, incl, _ = struct.unpack("<IIII", ph)
        data = f.read(incl)
        if idx in WANT:
            raw = data
            if len(raw) < 204:
                print(f"\n==[{idx}] {WANT[idx]}: len {len(raw)} (not a 204B CM frame)==")
                if idx == 27373:
                    print("   (the gasp is the HELLO-class last-gasp datagram -- expected short)")
                continue
            print(f"\n==[{idx}] {WANT[idx]} src={raw[6:12].hex(':')} dst={raw[0:6].hex(':')} len={len(raw)}==")
            decode_body(raw[72:204], WANT[idx])
        idx += 1
print(f"\n(total records scanned: {idx})")

# ---- 2. fdeb safe trace (join-class; real V7.3 answered) ----
print("\n===== FDEB r1 SAFE TRACE =====")
path = ("/home/baron/projects/vms/.worktrees/roadmap-20261205/tests/lab/captures/"
        "vms-fdeb-reregister-20261103/c-first-legacy-r1-frames.jsonl.gz")
reqs = resps = 0
with gzip.open(path, "rt") as f:
    for lineno, line in enumerate(f, 1):
        try:
            fr = json.loads(line)
        except Exception:
            continue
        raw = bytes.fromhex(fr.get("hex", ""))
        if len(raw) != 204:
            continue
        b = raw[72:204]
        if b[9] != 0x0D:
            continue
        if b[8] == 0x02 and reqs < 3:
            reqs += 1
            print(f"\n-- line {lineno} port={fr.get('port')} REQUEST --")
            decode_body(b, f"fdeb-req-line{lineno}")
        elif b[8] == 0x82 and resps < 3:
            resps += 1
            print(f"\n-- line {lineno} port={fr.get('port')} RESPONSE --")
            decode_body(b, f"fdeb-resp-line{lineno}")
        if reqs >= 3 and resps >= 3:
            break
print(f"\n(first 3 requests + 3 responses shown)")