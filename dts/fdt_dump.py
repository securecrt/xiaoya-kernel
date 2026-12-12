#!/usr/bin/env python3
"""Minimal FDT (DTB) decompiler: vendor.dtb -> vendor.dts (dtc unavailable).
Preserves all properties; values rendered as strings / cells / bytes heuristic.
Phandles shown as raw cells (vendor phandle values kept in output)."""
import struct, sys, re

data = open(sys.argv[1], 'rb').read()
magic, total, off_struct, off_str, off_rsv, ver, compat_ver, boot_cpu, size_str, size_struct = struct.unpack_from('>10I', data, 0)
assert magic == 0xd00dfeed, hex(magic)
strings = data[off_str:off_str+size_str]
def getstr(o):
    e = strings.index(b'\0', o); return strings[o:e].decode()
rsv = []
o = off_rsv
while True:
    a, s = struct.unpack_from('>QQ', data, o); o += 16
    if a == 0 and s == 0: break
    rsv.append((a, s))

def fmt_val(v):
    if len(v) == 0:
        return None
    # string list?
    if v.endswith(b'\0') and all(32 <= b < 127 or b == 0 for b in v):
        parts = v[:-1].split(b'\0')
        if all(len(p) > 0 for p in parts):
            return ', '.join('"%s"' % p.decode().replace('\\','\\\\').replace('"','\\"') for p in parts)
    if len(v) % 4 == 0:
        cells = struct.unpack('>%dI' % (len(v)//4), v)
        return '<' + ' '.join('0x%x' % c if c > 9 else str(c) for c in cells) + '>'
    return '[' + ' '.join('%02x' % b for b in v) + ']'

out = ['/dts-v1/;', '']
for a, s in rsv:
    out.append('/memreserve/ 0x%x 0x%x;' % (a, s))
out.append('')
pos = off_struct
depth = 0
END = off_struct + size_struct
while pos < END:
    tok, = struct.unpack_from('>I', data, pos); pos += 4
    if tok == 1:  # BEGIN_NODE
        e = data.index(b'\0', pos); name = data[pos:e].decode() or '/'
        pos = (e + 4) & ~3
        out.append('\t'*depth + name + ' {'); depth += 1
    elif tok == 2:  # END_NODE
        depth -= 1; out.append('\t'*depth + '};')
    elif tok == 3:  # PROP
        ln, nameoff = struct.unpack_from('>II', data, pos); pos += 8
        v = data[pos:pos+ln]; pos = (pos + ln + 3) & ~3
        fv = fmt_val(v)
        out.append('\t'*depth + getstr(nameoff) + ((' = ' + fv) if fv is not None else '') + ';')
    elif tok == 4:  # NOP
        pass
    elif tok == 9:  # END
        break
    else:
        raise ValueError('bad token %d at %d' % (tok, pos))
print('\n'.join(out))
