#!/usr/bin/env python3
import re
import sys
from collections import Counter
from pathlib import Path


def words(text):
    return re.findall(r"[a-z0-9]+", text.lower())


def comparison_words(text):
    text = re.sub(r"(?m)^--- page \d+ ---[ \t]*\r?\n?", "", text)
    return words(text)


def pages(text):
    parts = re.split(r"(?m)^--- page (\d+) ---[ \t]*\r?\n?", text)
    if len(parts) > 1:
        return {int(parts[i]): parts[i + 1] for i in range(1, len(parts), 2)}
    return {i + 1: p for i, p in enumerate(text.split("\f")) if p.strip()}


def main():
    if len(sys.argv) not in (3, 4) or (len(sys.argv) == 4 and sys.argv[3] != "pages"):
        print("usage: diff_words.py GOT TRUTH [pages]", file=sys.stderr)
        return 2
    got = Path(sys.argv[1]).read_text(encoding="utf-8", errors="replace")
    want = Path(sys.argv[2]).read_text(encoding="utf-8", errors="replace")
    if len(sys.argv) == 4:
        gp, wp = pages(got), pages(want)
        for n in sorted(set(gp) | set(wp)):
            g, w = words(gp.get(n, "")), words(wp.get(n, ""))
            overlap = sum((Counter(g) & Counter(w)).values())
            recall = 100 * overlap / max(1, len(w))
            precision = 100 * overlap / max(1, len(g))
            if recall < 99 or precision < 99:
                print(n, len(g), len(w), f"recall={recall:.2f} precision={precision:.2f}")
        return 0
    cg = Counter(comparison_words(got))
    cw = Counter(comparison_words(want))
    print("missing", (cw - cg).most_common(20))
    print("extra", (cg - cw).most_common(20))
    return 0


if __name__ == "__main__":
    sys.exit(main())
