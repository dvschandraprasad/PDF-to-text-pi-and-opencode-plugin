#!/bin/bash
# Build, run the unit checks, score the bench corpus, and smoke-test local PDFs.
# Any corpus file that is absent is skipped (see bench/README.md).
set -u
cd "$(dirname "$0")/.."
fail=0
if [ -f vendor/mupdf-src/build/release/libmupdf.a ]; then
    sh build.sh || exit 1
elif [ ! -x bin/pdftext ]; then
    printf 'FAIL no bin/pdftext and no MuPDF libs; run: sh scripts/fetch_mupdf.sh\n'
    exit 1
else
    printf 'NOTE using existing bin/pdftext (MuPDF libs absent, build skipped)\n'
fi
selftest=$(bin/pdftext --selftest | tail -1)
if [ "$selftest" != "PASSED: 0 failures" ]; then
    printf 'FAIL selftest: %s\n' "$selftest"
    exit 1
fi
printf 'PASS selftest: %s\n' "$selftest"
score_gate() {
    pdf=$1; min_recall=$2; min_precision=$3
    truth=${pdf%.pdf}.pdftotext.txt
    if [ ! -f "$pdf" ] || [ ! -f "$truth" ]; then
        printf 'SKIP score %s: corpus file absent\n' "$pdf"
        return
    fi
    out=$(mktemp); metrics=$(mktemp)
    if ! bin/pdftext "$pdf" >"$out" 2>/dev/null; then
        printf 'FAIL score %s: extraction failed\n' "$pdf"; fail=1
    else
        python3 tools/score.py "$out" "$truth" | tee "$metrics"
        if ! awk -v minr="$min_recall" -v minp="$min_precision" '
            { for (i=1; i<=NF; i++) {
                if ($i ~ /^recall=/) { r=$i; sub(/^recall=/, "", r); gsub(/%/, "", r) }
                if ($i ~ /^precision=/) { p=$i; sub(/^precision=/, "", p); gsub(/%/, "", p) }
            } }
            END { exit (r+0 >= minr && p+0 >= minp) ? 0 : 1 }
        ' "$metrics"; then
            printf 'FAIL score %s: below recall=%s precision=%s\n' "$pdf" "$min_recall" "$min_precision"; fail=1
        else
            printf 'PASS score %s\n' "$pdf"
        fi
    fi
    rm -f "$out" "$metrics"
}
score_gate bench/ecma816.pdf 99.712364 99.515331
score_gate bench/bench108.pdf 99.578784 99.715934
score_gate bench/com5a3203.pdf 99.877440 99.853159
regression_pdf() {
    name=$1; pdf=$2; expect_error=$3
    if [ ! -f "$pdf" ]; then
        printf 'SKIP %s: %s absent\n' "$name" "$pdf"
        return
    fi
    out=$(mktemp); err=$(mktemp)
    bin/pdftext "$pdf" >"$out" 2>"$err"; rc=$?
    if [ "$expect_error" = 1 ]; then
        if [ "$rc" -ne 0 ] && [ ! -s "$out" ] && grep -Fxq 'pdf error: no text found in pdf' "$err"; then
            printf 'PASS %s: expected error rc=%s bytes=%s\n' "$name" "$rc" "$(wc -c <"$out")"
        else
            printf 'FAIL %s: expected clean no-text error rc=%s\n' "$name" "$rc"; fail=1
        fi
    elif [ "$rc" -eq 0 ] && [ -s "$out" ]; then
        printf 'PASS %s: rc=0 bytes=%s\n' "$name" "$(wc -c <"$out")"
    else
        printf 'FAIL %s: rc=%s bytes=%s\n' "$name" "$rc" "$(wc -c <"$out")"; fail=1
    fi
    rm -f "$out" "$err"
}
regression_pdf com5a3203 bench/com5a3203.pdf 0
regression_pdf edp "$HOME/Downloads/VBG/04_research/EDP lecture Final (1).pdf" 0
regression_pdf legion "$HOME/Downloads/Legion_Pro_7_16IAX10H_Spec.pdf" 0
regression_pdf sar "$HOME/Downloads/SAR_SCUNet_Project_Chandra_Poornima_Group12.pdf" 0
regression_pdf com5a3203_dl "$HOME/Downloads/VBG/05_manuals/COM5A3203__en__04885.pdf" 0
exit "$fail"
