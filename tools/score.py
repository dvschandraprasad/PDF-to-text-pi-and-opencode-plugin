#!/usr/bin/env python3
"""Case-insensitive word-multiset recall and precision against ground truth."""
import re
import sys
from collections import Counter
from pathlib import Path


def words(text):
    return re.findall(r"[a-z0-9]+", text.lower())


def extraction_words(text):
    # Page markers are extractor framing, not extracted document text.
    text = re.sub(r"(?m)^--- page \d+ ---\n?", "", text)
    return words(text)


def main():
    if len(sys.argv) != 3:
        print("usage: score.py <our-output.txt> <ground-truth.txt>", file=sys.stderr)
        return 2
    got = extraction_words(Path(sys.argv[1]).read_text(encoding="utf-8", errors="replace"))
    want = words(Path(sys.argv[2]).read_text(encoding="utf-8", errors="replace"))
    overlap = sum((Counter(got) & Counter(want)).values())
    recall = 100.0 * overlap / max(1, len(want))
    precision = 100.0 * overlap / max(1, len(got))
    print(f"words got={len(got)} truth={len(want)} overlap={overlap}")
    print(f"recall={recall:.6f}% precision={precision:.6f}%")
    return 0


if __name__ == "__main__":
    sys.exit(main())
