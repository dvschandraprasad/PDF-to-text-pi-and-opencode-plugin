# bench/ (corpus not shipped)

The benchmark PDFs and the `pdftotext` ground truth are third-party documents
(ECMA-262, a 43 MB ABB manual, lecture slides). They are not part of this
repository. The scripts expect files at these paths:

| File | Pages | Size | Note |
| --- | ---: | ---: | --- |
| `bench/edp51.pdf` | 51 | 2.7 MB | slide deck, no ground truth |
| `bench/bench108.pdf` | 108 | 20.6 MB | 3 documents joined with `pdfunite` |
| `bench/com5a3203.pdf` | 470 | 43 MB | AES-encrypted manual, empty user password |
| `bench/ecma816.pdf` | 816 | 4.8 MB | ECMA-262 15th edition, linearized |

Ground truth files: `bench/<name>.pdftotext.txt`, produced with the system
`pdftotext` (poppler):

    pdftotext bench/ecma816.pdf bench/ecma816.pdftotext.txt

## Recreate a local corpus

    mkdir -p bench
    cp your.pdf bench/bench108.pdf
    pdftotext bench/bench108.pdf bench/bench108.pdftotext.txt

Then run:

    sh tools/bench.sh 3          # timing, best + median per PDF
    python3 tools/compare.py     # recall / precision gate vs ground truth
    python3 tools/score.py out.txt bench/bench108.pdftotext.txt

`tools/regress.sh` skips any bench or `$HOME/Downloads` PDF that is absent.
`tools/score.py` and `tools/diff_words.py` work on any two text files.
