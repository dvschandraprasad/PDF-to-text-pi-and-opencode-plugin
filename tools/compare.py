#!/usr/bin/env python3
"""Compare C extraction output against reference markdown and the bench corpus.

Section 1: ref/*.md comparisons (source PDFs may be absent on this machine;
missing sources print SKIP lines, as before).
Section 2: bench corpus scoring -- bin/pdftext output vs bench/*.pdftotext.txt,
using the same word-overlap logic as tools/score.py (case-insensitive words,
page markers stripped from the extraction).

Exit 0 unless a score gate genuinely fails: extraction error, empty output, or
recall/precision below the thresholds (default 95.0/95.0, override with
--min-recall / --min-precision).

Usage: compare.py [refkey] [--min-recall N] [--min-precision N]
  refkey (a2|a3|a4|some): also dump the extraction to build/<refkey>_got.md.
"""
import os
import re
import subprocess
import sys
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
EXE = Path(os.environ.get("PDFTEXT_BIN", str(ROOT / "bin" / "pdftext")))
PDFS = {
    "a3": r"C:/rtf_600/matlab assignment 3/Matlab assignment 3.pdf",
    "a4": r"C:/rtf_600/matlab assignment 4/Matlab assignment 4.pdf",
    "some": r"C:/rtf_600/matlab assignment 3/someOutput_lab3.pdf",
    "a2": r"C:/rtf_600/matlab_assignment 2/Matlab assignment 2.pdf",
}


def words(t):
    # Same logic as tools/score.py: case-insensitive alphanumeric words.
    return re.findall(r"[a-z0-9]+", t.lower())


def extraction_words(text):
    # Page markers are extractor framing, not extracted document text.
    text = re.sub(r"(?m)^--- page \d+ ---\n?", "", text)
    return words(text)


def overlap_pct(ref_words, got_words):
    inter = sum((Counter(ref_words) & Counter(got_words)).values())
    recall = 100.0 * inter / max(1, len(ref_words))
    precision = 100.0 * inter / max(1, len(got_words))
    return recall, precision


def compare_ref(dump_key):
    print("== ref comparison ==")
    if not EXE.is_file():
        print(f"SKIP all: extractor not found: {EXE}")
        return 0
    for k, pdf in PDFS.items():
        source = Path(pdf)
        if not source.is_file():
            print(f"SKIP {k}: no source PDF")
            continue
        ref_path = ROOT / "ref" / f"{k}.md"
        if not ref_path.is_file():
            print(f"SKIP {k}: no reference")
            continue
        ref = ref_path.read_text(encoding="utf-8")
        r = subprocess.run([str(EXE), str(source)], capture_output=True)
        if r.returncode != 0:
            print(f"SKIP {k}: extractor failed")
            continue
        got = r.stdout.decode("utf-8", "replace")
        rw, gw = words(ref), words(got)
        recall, precision = overlap_pct(rw, gw)
        print(f"{k:5s} ref {len(ref):6d} chars / {len(rw):5d} words | got {len(got):6d} chars / {len(gw):5d} words | "
              f"recall {recall:5.1f}% precision {precision:5.1f}%")
        if dump_key == k:
            (ROOT / "build" / f"{k}_got.md").write_text(got, encoding="utf-8")
            print("--- got head ---")
            print(got[:800])
    return 0


def score_bench(min_recall, min_precision):
    print("== bench corpus ==")
    if not EXE.is_file():
        print(f"FAIL bench: extractor not found: {EXE}")
        return 1
    fails = scored = 0
    for pdf in sorted((ROOT / "bench").glob("*.pdf")):
        name = pdf.name
        gt = pdf.with_name(pdf.name[:-4] + ".pdftotext.txt")
        if not gt.is_file():
            print(f"SKIP {name}: no ground truth")
            continue
        if not pdf.is_file():
            print(f"SKIP {name}: no source PDF")
            continue
        r = subprocess.run([str(EXE), str(pdf)], capture_output=True)
        if r.returncode != 0:
            err = r.stderr.decode("utf-8", "replace").strip().splitlines()
            print(f"FAIL {name}: extraction failed: {err[-1] if err else 'no stderr'}")
            fails += 1
            continue
        got = r.stdout.decode("utf-8", "replace")
        gw = extraction_words(got)
        tw = words(gt.read_text(encoding="utf-8", errors="replace"))
        scored += 1
        if not gw:
            print(f"FAIL {name}: empty extraction (truth {len(tw)} words)")
            fails += 1
            continue
        recall, precision = overlap_pct(tw, gw)
        ok = recall >= min_recall and precision >= min_precision
        print(f"{name:16s} truth {len(tw):6d} words | got {len(gw):6d} words | "
              f"recall {recall:7.3f}% precision {precision:7.3f}% "
              f"[{'PASS' if ok else 'FAIL'} gate {min_recall}/{min_precision}]")
        if not ok:
            fails += 1
    return fails


def main(argv):
    min_recall, min_precision = 95.0, 95.0
    dump_key = None
    i = 0
    while i < len(argv):
        a = argv[i]
        if a == "--min-recall":
            min_recall = float(argv[i + 1]); i += 2
        elif a == "--min-precision":
            min_precision = float(argv[i + 1]); i += 2
        elif a.startswith("--"):
            print(f"unknown flag: {a}", file=sys.stderr)
            return 2
        else:
            dump_key = a; i += 1
    compare_ref(dump_key)
    fails = score_bench(min_recall, min_precision)
    if fails:
        print(f"GATE FAIL: {fails} bench file(s) failed")
        return 1
    print("GATE PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
