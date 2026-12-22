#!/usr/bin/env python3
import re
import sys
import zlib
from pathlib import Path


def obj_at(data, off):
    m = re.match(rb"\s*(\d+)\s+(\d+)\s+obj\s*", data[off:])
    if not m:
        return None
    end = data.find(b"endobj", off + m.end())
    return off + m.start(), int(m.group(1)), data[off + m.end():end]


def main():
    data = Path(sys.argv[1]).read_bytes()
    starts = [int(x) for x in re.findall(rb"startxref\s+(\d+)", data)]
    print("size", len(data), "startxref", starts)
    seen = set()
    queue = list(reversed(starts))
    while queue:
        off = queue.pop(0)
        if off in seen:
            continue
        seen.add(off)
        found = obj_at(data, off)
        print("xref offset", off, "object", found[:2] if found else None)
        if not found:
            print(repr(data[off:off + 100]))
            continue
        obj = found[2]
        head = obj[:obj.find(b"stream")]
        print(head[:1000].decode("latin1", "replace"))
        sm = re.search(rb"stream\r?\n", obj)
        if not sm:
            continue
        raw = obj[sm.end():obj.rfind(b"endstream")]
        try:
            decoded = zlib.decompress(raw)
        except Exception as exc:
            print("inflate", exc)
            continue
        print("decoded", len(decoded), decoded[:80].hex())
        wm = re.search(rb"/W\s*\[([^]]+)\]", head)
        widths = [int(x) for x in wm.group(1).split()]
        width = sum(widths)
        im = re.search(rb"/Index\s*\[([^]]+)\]", head)
        index = [int(x) for x in im.group(1).split()] if im else [0, int(re.search(rb"/Size\s+(\d+)", head).group(1))]
        pos = 0
        for start, count in zip(index[::2], index[1::2]):
            for k in range(count):
                fields = []
                for w in widths:
                    fields.append(int.from_bytes(decoded[pos:pos+w], "big") if w else 1)
                    pos += w
                typ = fields[0] if widths[0] else 1
                if typ in (1, 2) and (k < 3 or k + 1 == count or start+k in (31256, 31257, 31258, 31259)):
                    print("entry", start+k, "type", typ, "a", fields[1], "b", fields[2])
        pm = re.search(rb"/Prev\s+(\d+)", head)
        if pm:
            queue.append(int(pm.group(1)))
    print("visited", sorted(seen))


if __name__ == "__main__":
    main()
