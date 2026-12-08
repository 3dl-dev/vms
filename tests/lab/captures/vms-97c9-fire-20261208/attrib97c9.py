import sys, struct, collections
sys.path.insert(0, '/home/baron/projects/vms/.worktrees/vms-2f1/tools/cluster')
import dlm_pid_cell_census as c
OVMX_SRC = bytes.fromhex('52540000e501')
def cls(f):
    s, d = f[6:12], f[0:6]
    if s == OVMX_SRC: return 'OVMXF0'
    if d == OVMX_SRC: return '->OVMXF0'
    if s[:3] in c.REAL_OUI or d[:3] in c.REAL_OUI: return 'VAX/DEC'
    return 'other:%s' % s.hex()
stats = collections.Counter(); cells = collections.Counter(); statuses = collections.Counter()
total = 0
for port, f in c.pcap_frames(sys.argv[1]):
    if len(f) != c.FRAME_LEN or f[12:14] != c.ETH_SCA: continue
    total += 1
    k = cls(f); op = f[c.OFF_OP]; cell = struct.unpack('<I', f[c.OFF_CELL:c.OFF_CELL+4])[0]
    stats[(k, op)] += 1
    if k == 'OVMXF0':
        form = 'zero' if cell == 0 else ('pid-shaped' if (cell & 0xff000000) == 0x20000000 else 'other:%08x' % cell)
        cells[(op, form)] += 1
    if k == '->OVMXF0':
        statuses[(op, f[c.OFF_STATUS], 'cell=%08x' % cell)] += 1
print('total DLM frames:', total)
for (k, op), n in sorted(stats.items()): print('%-10s op=0x%02x %d' % (k, op, n))
print('--- OVMXF0-sent cells:')
for (op, form), n in sorted(cells.items()): print('op=0x%02x %-14s %d' % (op, form, n))
print('--- answers TO OVMXF0 (op, body[34], echoed cell):')
for (op, st, cell), n in sorted(statuses.items()): print('op=0x%02x status=0x%02x %s x%d' % (op, st, cell, n))
