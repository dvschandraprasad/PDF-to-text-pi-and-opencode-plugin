#!/bin/bash
# Benchmark bench/*.pdf with the extractor.
# Usage: bench.sh [iterations]        (default 3)
# Env:   PDFTEXT_BIN                  (default bin/pdftext)
# Output per PDF: "<name> pages=N chars=N ms=BEST" (unchanged format, other
# scripts parse it) followed by "<name> med_ms=MEDIAN".
set -u
cd "$(dirname "$0")/.."
ITERS=${1:-3}
case "$ITERS" in
    ''|*[!0-9]*) printf 'usage: bench.sh [iterations]\n' >&2; exit 2 ;;
esac
if (( ITERS < 1 )); then printf 'iterations must be >= 1\n' >&2; exit 2; fi
BIN=${PDFTEXT_BIN:-bin/pdftext}
if [ ! -x "$BIN" ]; then printf 'bench: extractor not executable: %s\n' "$BIN" >&2; exit 1; fi
printf 'loadavg(1m): %s  bin=%s  iterations=%s\n' "$(awk '{print $1}' /proc/loadavg)" "$BIN" "$ITERS"
for pdf in bench/*.pdf; do
    name=${pdf##*/}
    pages=$(pdfinfo "$pdf" 2>/dev/null | awk '/^Pages:/ {print $2}')
    best=999999999
    failed=0
    chars=0
    times=()
    for run in $(seq 1 "$ITERS"); do
        err=$(mktemp)
        out=$(mktemp)
        start=$(date +%s%3N)
        if "$BIN" "$pdf" >"$out" 2>"$err"; then
            elapsed=$(( $(date +%s%3N) - start ))
            (( elapsed < best )) && best=$elapsed
            chars=$(wc -c <"$out")
            times+=("$elapsed")
        else
            failed=1
            IFS= read -r line <"$err" || line="exit failed"
            printf 'FAIL %s %s\n' "$name" "$line"
        fi
        rm -f "$err" "$out"
    done
    if (( failed == 0 )) && (( ${#times[@]} > 0 )); then
        sorted=$(printf '%s\n' "${times[@]}" | sort -n)
        n=${#times[@]}
        if (( n % 2 == 1 )); then
            med=$(printf '%s\n' "$sorted" | sed -n "$(( (n + 1) / 2 ))p")
        else
            a=$(printf '%s\n' "$sorted" | sed -n "$(( n / 2 ))p")
            b=$(printf '%s\n' "$sorted" | sed -n "$(( n / 2 + 1 ))p")
            med=$(( (a + b + 1) / 2 ))
        fi
        printf '%s pages=%s chars=%s ms=%s\n' "$name" "$pages" "$chars" "$best"
        printf '%s med_ms=%s\n' "$name" "$med"
    fi
done
