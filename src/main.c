/* pdftext: fast PDF to text (C, GCC). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "pipeline.h"

int pdf_extract_text(const char *path, const char *pages_spec, Buf *out, char *err, size_t errlen);
int run_unit_tests(void);
int bench_pipeline(size_t target_chars, int iters);
int render_pages_png(const char *path, const char *pages_spec, double scale, unsigned char ***outs,
                     size_t **out_lens, int **out_pages, int *out_n, char *err, size_t errlen);

static void print_b64(const unsigned char *data, size_t len) {
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char outbuf[4096];
    size_t o = 0;
    size_t i = 0;
    while (i + 3 <= len) {
        unsigned v = ((unsigned)data[i] << 16) | ((unsigned)data[i + 1] << 8) | data[i + 2];
        outbuf[o++] = tbl[(v >> 18) & 63];
        outbuf[o++] = tbl[(v >> 12) & 63];
        outbuf[o++] = tbl[(v >> 6) & 63];
        outbuf[o++] = tbl[v & 63];
        i += 3;
        if (o >= sizeof(outbuf) - 4) {
            fwrite(outbuf, 1, o, stdout);
            o = 0;
        }
    }
    if (i < len) {
        unsigned v = (unsigned)data[i] << 16;
        if (i + 1 < len) v |= (unsigned)data[i + 1] << 8;
        outbuf[o++] = tbl[(v >> 18) & 63];
        outbuf[o++] = tbl[(v >> 12) & 63];
        outbuf[o++] = i + 1 < len ? tbl[(v >> 6) & 63] : '=';
        outbuf[o++] = '=';
    }
    if (o) fwrite(outbuf, 1, o, stdout);
}

static double now_ms(void) {
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
}

static void bench_buf(const uint8_t *src, size_t slen, int iters) {
    size_t target = 1000000;
    Buf in = {0};
    while (in.len < target) {
        size_t n = target - in.len;
        if (n > slen) n = slen;
        buf_putn(&in, src, n);
    }
    Buf out = {0};
    pipeline_run(in.p, in.len, &out, 1);
    double best = 1e9, total = 0;
    for (int i = 0; i < iters; i++) {
        out.len = 0;
        double t0 = now_ms();
        pipeline_run(in.p, in.len, &out, 1);
        double dt = now_ms() - t0;
        total += dt;
        if (dt < best) best = dt;
    }
    fprintf(stderr, "pipeline: input %zu chars -> output %zu chars, %d iters\n", in.len, out.len, iters);
    fprintf(stderr, "pipeline: best %.3f ms, mean %.3f ms (%.1f MB/s at best); target 2.000 ms: %s\n", best,
            total / iters, (double)in.len / (best * 1e-3) / 1e6, best <= 2.0 ? "MET" : "NOT MET");
    buf_free(&in);
    buf_free(&out);
}

int main(int argc, char **argv) {
    const char *path = NULL;
    const char *pages = NULL;
    const char *images = NULL;
    double scale = 1.5;
    int raw = 0;
    int equations = 0;
    int bench = 0;
    int bench_iters = 200;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--raw") == 0) {
            raw = 1;
        } else if (strcmp(argv[i], "--equations") == 0) {
            equations = 1;
        } else if (strcmp(argv[i], "--images") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "--images needs a page spec like 1 or 1-3,5\n");
                return 2;
            }
            images = argv[++i];
        } else if (strcmp(argv[i], "--scale") == 0 && i + 1 < argc) {
            scale = atof(argv[++i]);
        } else if (strcmp(argv[i], "--selftest") == 0) {
            return run_unit_tests();
        } else if (strcmp(argv[i], "--pages") == 0 && i + 1 < argc) {
            pages = argv[++i];
        } else if (strcmp(argv[i], "--bench") == 0) {
            bench = 1;
            if (i + 1 < argc && argv[i + 1][0] >= '0' && argv[i + 1][0] <= '9') bench_iters = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--version") == 0) {
            printf("pdftext-c 1.0\n");
            return 0;
        } else if (argv[i][0] == '-' && argv[i][1] == '-') {
            fprintf(stderr, "unknown option: %s\n", argv[i]);
            return 2;
        } else {
            path = argv[i];
        }
    }
    if (!path) {
        fprintf(stderr,
                "usage: pdftext <file.pdf> [--pages 1-3,5] [--raw] [--equations] [--images 1-3,5] [--scale 1.5] [--bench [N]] [--selftest]\n");
        return 2;
    }
    /* TEMP measurement harness: in-process extraction loop (PDFTEXT_LOOPS=N). Removed before final build. */
    {
        const char *loops_env = getenv("PDFTEXT_LOOPS");
        if (loops_env) {
            int loops = atoi(loops_env);
            if (loops < 1) loops = 1;
            double best = 1e18, sum = 0;
            double *times = (double *)malloc(sizeof(double) * (size_t)loops);
            for (int i = 0; i < loops; i++) {
                char lerr[256] = {0};
                Buf out = {0};
                double a = now_ms();
                int ok = pdf_extract_text(path, pages, &out, lerr, sizeof(lerr));
                double b = now_ms();
                if (!ok) fprintf(stderr, "loop %d failed: %s\n", i, lerr);
                buf_free(&out);
                times[i] = b - a;
                sum += b - a;
                if (b - a < best) best = b - a;
            }
            for (int i = 0; i < loops; i++)
                for (int j = i + 1; j < loops; j++)
                    if (times[j] < times[i]) {
                        double tt = times[i];
                        times[i] = times[j];
                        times[j] = tt;
                    }
            fprintf(stderr, "loops=%d best=%.3f median=%.3f mean=%.3f ms\n", loops, best, times[loops / 2],
                    sum / loops);
            free(times);
            return 0;
        }
    }
    if (images) {
        char ierr[256] = {0};
        unsigned char **outs = NULL;
        size_t *lens = NULL;
        int *pnums = NULL;
        int n = 0;
        if (render_pages_png(path, images, scale, &outs, &lens, &pnums, &n, ierr, sizeof(ierr)) < 0) {
            fprintf(stderr, "%s\n", ierr[0] ? ierr : "render failed");
            return 1;
        }
        for (int i = 0; i < n; i++) {
            fprintf(stdout, "IMAGE %d %zu ", pnums[i], lens[i]);
            print_b64(outs[i], lens[i]);
            fputc('\n', stdout);
            free(outs[i]);
        }
        free(outs);
        free(lens);
        free(pnums);
        return 0;
    }
    char err[256] = {0};
    Buf rawtext = {0};
    double t0 = now_ms();
    if (!pdf_extract_text(path, pages, &rawtext, err, sizeof(err))) {
        fprintf(stderr, "%s\n", err);
        return 1;
    }
    double t1 = now_ms();
    if (raw) {
        fwrite(rawtext.p, 1, rawtext.len, stdout);
        fputc('\n', stdout);
        fprintf(stderr, "extract: %.1f ms, %zu chars\n", t1 - t0, rawtext.len);
        buf_free(&rawtext);
        return 0;
    }
    Buf out = {0};
    double t2 = now_ms();
    pipeline_run(rawtext.p, rawtext.len, &out, 1);
    double t3 = now_ms();
    if (equations) {
        Buf eqs = {0};
        extract_equation_lines(out.p, out.len, &eqs);
        if (eqs.len) {
            fwrite(eqs.p, 1, eqs.len, stdout);
            fputc('\n', stdout);
        }
        buf_free(&eqs);
    } else {
        fwrite(out.p, 1, out.len, stdout);
        fputc('\n', stdout);
        fprintf(stderr, "extract: %.1f ms (%zu chars), pipeline: %.3f ms (%zu chars), total %.1f ms\n", t1 - t0,
                rawtext.len, t3 - t2, out.len, t3 - t0);
    }
    if (bench) bench_buf(rawtext.p, rawtext.len, bench_iters);
    buf_free(&out);
    buf_free(&rawtext);
    return 0;
}
