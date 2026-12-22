/* Unit tests and benchmark for the C PDF text pipeline (port of Rust pdf.rs). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "pipeline.h"

static int failures = 0;

static void expect_str(const char *name, Buf *b, const char *want) {
    size_t wl = strlen(want);
    if (b->len != wl || (wl && memcmp(b->p, want, wl) != 0)) {
        printf("FAIL %s\n  got : [%.*s]\n  want: [%s]\n", name, (int)b->len, b->p ? (char *)b->p : "", want);
        failures++;
    } else {
        printf("ok   %s\n", name);
    }
}

static void expect_has(const char *name, Buf *b, const char *want) {
    size_t wl = strlen(want);
    int found = 0;
    for (size_t i = 0; i + wl <= b->len; i++)
        if (memcmp(b->p + i, want, wl) == 0) {
            found = 1;
            break;
        }
    if (!found) {
        printf("FAIL %s (missing [%s]) got [%.*s]\n", name, want, (int)b->len, b->p ? (char *)b->p : "");
        failures++;
    } else {
        printf("ok   %s\n", name);
    }
}

static void expect_not_has(const char *name, Buf *b, const char *bad) {
    size_t bl = strlen(bad);
    int found = 0;
    for (size_t i = 0; i + bl <= b->len; i++)
        if (memcmp(b->p + i, bad, bl) == 0) {
            found = 1;
            break;
        }
    if (found) {
        printf("FAIL %s (unexpected [%s])\n", name, bad);
        failures++;
    } else {
        printf("ok   %s\n", name);
    }
}

static void run_stage(const char *name, void (*fn)(const uint8_t *, size_t, Buf *), const char *in,
                      const char *want) {
    Buf o = {0};
    fn((const uint8_t *)in, strlen(in), &o);
    expect_str(name, &o, want);
    buf_free(&o);
}

static void run_stage_has(const char *name, void (*fn)(const uint8_t *, size_t, Buf *), const char *in,
                          const char *want) {
    Buf o = {0};
    fn((const uint8_t *)in, strlen(in), &o);
    expect_has(name, &o, want);
    buf_free(&o);
}

static void run_stage_not(const char *name, void (*fn)(const uint8_t *, size_t, Buf *), const char *in,
                          const char *bad) {
    Buf o = {0};
    fn((const uint8_t *)in, strlen(in), &o);
    expect_not_has(name, &o, bad);
    buf_free(&o);
}

int run_unit_tests(void) {
    failures = 0;
    /* UTF-8 literals from the Rust tests */
    run_stage("dedup_math collapses doubles", dedup_math, "\xF0\x9D\x91\xA5" "\xF0\x9D\x91\xA5" "1",
              "\xF0\x9D\x91\xA5" "1");
    run_stage("dedup_math collapses r", dedup_math, "\xF0\x9D\x91\x9F\xF0\x9D\x91\x9F\xCC\x87",
              "\xF0\x9D\x91\x9F\xCC\x87");

    run_stage_has("add_headings first line h1", add_headings, "Some Title\n\nBody text.", "# Some Title");
    run_stage_has("add_headings after page marker h1", add_headings,
                  "--- page 1 ---\nMatlab assignment 3 - ball and beam control system\n\nBody.",
                  "\n# Matlab assignment 3");
    run_stage_not("add_headings after page marker not h2", add_headings,
                  "--- page 1 ---\nMatlab assignment 3 - ball and beam control system\n\nBody.", "## Matlab");
    run_stage_not("add_headings rejects table rows", add_headings, "\n| Force | Mass | Accel |", "# |");

    run_stage("math_to_latex x=r", math_to_latex, "\xF0\x9D\x91\xA5=\xF0\x9D\x91\x9F", "x=r");
    run_stage("math_to_latex mR", math_to_latex, "\xF0\x9D\x91\x9A\xF0\x9D\x91\x85", "mR");
    run_stage("math_to_latex theta math", math_to_latex, "\xF0\x9D\x9C\x83", "\\theta");
    run_stage("math_to_latex theta plain", math_to_latex, "\xCE\xB8", "\\theta");
    run_stage("math_to_latex theta x", math_to_latex, "\xCE\xB8x", "\\theta x");
    run_stage("math_to_latex plain", math_to_latex, "plain text", "plain text");

    run_stage_has("wrap_equations wraps", wrap_equations, "\xF0\x9D\x9C\x83 = 5 + 3", "$$");
    run_stage_has("wrap_equations theta", wrap_equations, "\xF0\x9D\x9C\x83 = 5 + 3", "\\theta = 5 + 3");
    run_stage("wrap_equations prose", wrap_equations, "prose line without equals", "prose line without equals");

    run_stage("extract_equation_lines mixed", extract_equation_lines,
              "# Title\n$$ Y(s) = G(s)U(s) = $$\nBody\n$$ x = 1 $$\n",
              "$$ Y(s) = G(s)U(s) = $$\n$$ x = 1 $$");
    run_stage("extract_equation_lines none", extract_equation_lines, "# Title\nBody text\n", "");
    run_stage("extract_equation_lines indented", extract_equation_lines, " \t $$ x = 1 $$ \t", "$$ x = 1 $$");
    run_stage("extract_equation_lines rejects unclosed", extract_equation_lines, "$$ x = 1\n", "");

    {
        Buf t = {0}, o = {0};
        const char *in =
            "\xF0\x9D\x91\x9A\xF0\x9D\x91\x9A  2.5  9.81\n\xF0\x9D\x91\x9A\xF0\x9D\x91\x9A  3.0  9.81";
        dedup_math((const uint8_t *)in, strlen(in), &t);
        math_to_latex(t.p, t.len, &o);
        Buf r = {0};
        table_rows(o.p, o.len, &r);
        expect_has("math_to_latex converts table cells", &r, "| m | 2.5 | 9.81 |");
        expect_has("table second row", &r, "| m | 3.0 | 9.81 |");
        buf_free(&t);
        buf_free(&o);
        buf_free(&r);
    }

    run_stage("table_rows converts runs", table_rows, "Force  Mass  Accel\nWeight  Gravity  Speed",
              "| Force | Mass | Accel |\n|---|---|---|\n| Weight | Gravity | Speed |");
    run_stage("table_rows leaves single row", table_rows, "Force  Mass  Accel", "Force  Mass  Accel");

    {
        const char *q = "What equilibrium ratio gives x = y";
        run_stage("wrap_equations rejects prose", wrap_equations, q, q);
        run_stage("wrap_equations integral", wrap_equations, "V = \xE2\x88\xAB (x + u)dt",
                  "$$ V = \xE2\x88\xAB (x + u)dt $$");
    }

    run_stage("merge_paragraphs joins list block", merge_paragraphs, "b) text\nmore text.", "b) text more text.");
    run_stage("merge_paragraphs joins wrapped", merge_paragraphs, "This is a wrapped\nline of text.",
              "This is a wrapped line of text.");
    run_stage("merge_paragraphs keeps list items", merge_paragraphs, "a) first\nb) second", "a) first\nb) second");

    printf("%s: %d failures\n", failures ? "FAILED" : "PASSED", failures);
    return failures;
}

/* --------------------------------------------------------------- bench */

static const char *SAMPLE =
    "--- page 1 ---\n"
    "# Matlab assignment 3 - ball and beam control system\n"
    "\n"
    "In this assignment you will model and simulate an unstable system. Considering the ball and "
    "beam system which is shown in Appendix A, the purpose of the design is to control the position "
    "of the ball along the beam by manipulating the torque of the DC-motor.\n"
    "\n"
    "## Modelling of the ball and beam system\n"
    "\n"
    "a) What is the equilibrium point of the system (x1= r, x2= r\xCC\x87, x3= \xCE\xB8, x4= \xCE\xB8\xCC\x87)?\n"
    "\n"
    "\xF0\x9D\x91\x9F\xCC\x87\xF0\x9D\x91\x9F\xCC\x87 = 6.98 \xCE\xB8  cr = 0.1544  J = 0.002  g = 9.8\n"
    "Force  Mass  Accel\n"
    "Weight  Gravity  Speed\n"
    "\n"
    "b) The movement of this system can be expressed by how many independent variables?\n"
    "After selecting a coordinate system, specify these variables.\n";

static double now_ms(void) {
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
}

int bench_pipeline(size_t target_chars, int iters) {
    Buf in = {0};
    while (in.len < target_chars) buf_putn(&in, SAMPLE, strlen(SAMPLE));
    in.len = target_chars;
    Buf out = {0};
    /* warmup */
    pipeline_run(in.p, in.len, &out, 1);
    printf("bench: input %zu bytes -> output %zu bytes, %d iters\n", in.len, out.len, iters);
    {
        Buf a = {0}, b = {0};
        int n = 200;
        double t[6];
        for (int phase = 0; phase < 2; phase++) { /* 0 = warmup, 1 = measure */
            a.len = 0; b.len = 0;
            dedup_latex_fused(in.p, in.len, &a);
            table_rows(a.p, a.len, &b);
            /* re-run each stage n times on its fixed input */
            Buf a0 = {0}, b0 = {0};
            buf_putn(&a0, a.p, a.len);
            buf_putn(&b0, b.p, b.len);
            int iters = phase ? n : 1;
            double s0 = now_ms();
            for (int i = 0; i < iters; i++) { a.len = 0; dedup_latex_fused(in.p, in.len, &a); }
            double s1 = now_ms();
            for (int i = 0; i < iters; i++) { b.len = 0; table_rows(a.p, a.len, &b); }
            double s2 = now_ms();
            for (int i = 0; i < iters; i++) { a.len = 0; wrap_equations(b.p, b.len, &a); }
            double s3 = now_ms();
            for (int i = 0; i < iters; i++) { b.len = 0; merge_paragraphs(a.p, a.len, &b); }
            double s4 = now_ms();
            for (int i = 0; i < iters; i++) { a.len = 0; add_headings(b.p, b.len, &a); }
            double s5 = now_ms();
            if (phase) {
                t[0] = (s1 - s0) / n; t[1] = (s2 - s1) / n; t[2] = (s3 - s2) / n; t[3] = (s4 - s3) / n; t[4] = (s5 - s4) / n;
                printf("stages: latex %.3f  table %.3f  wrap %.3f  merge %.3f  headings %.3f (ms each)\n",
                       t[0], t[1], t[2], t[3], t[4]);
                printf("stages sum %.3f ms\n", t[0] + t[1] + t[2] + t[3] + t[4]);
            }
            buf_free(&a0);
            buf_free(&b0);
            (void)0;
        }
        buf_free(&a);
        buf_free(&b);
    }
    double best = 1e9, total = 0;
    for (int i = 0; i < iters; i++) {
        out.len = 0;
        double t0 = now_ms();
        pipeline_run(in.p, in.len, &out, 1);
        double dt = now_ms() - t0;
        total += dt;
        if (dt < best) best = dt;
    }
    printf("pipeline: best %.3f ms, mean %.3f ms for %zu chars (%.1f MB/s at best)\n", best, total / iters,
           in.len, (double)in.len / (best * 1e-3) / 1e6);
    printf("target 2.000 ms: %s\n", best <= 2.0 ? "MET" : "NOT MET");
    buf_free(&in);
    buf_free(&out);
    return 0;
}
