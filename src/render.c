/* PDF page rendering to PNG using MuPDF (linked into pdftext.exe). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <mupdf/fitz.h>

/* Parse "1-3,7" into 0-based indexes. Returns count or -1 on error. */
static int parse_spec(const char *spec, int total, int *idx, int maxn, char *err, size_t errlen) {
    int n = 0;
    const char *p = spec;
    while (*p) {
        while (*p == ',' || *p == ' ') p++;
        if (!*p) break;
        char *end = NULL;
        long a = strtol(p, &end, 10);
        if (end == p) {
            snprintf(err, errlen, "bad pages spec: %s", spec);
            return -1;
        }
        long b = a;
        p = end;
        while (*p == ' ') p++;
        if (*p == '-') {
            p++;
            while (*p == ' ') p++;
            b = strtol(p, &end, 10);
            if (end == p) {
                snprintf(err, errlen, "bad pages spec: %s", spec);
                return -1;
            }
            p = end;
            if (a > b) {
                snprintf(err, errlen, "bad pages spec: %s", spec);
                return -1;
            }
        }
        for (long k = a; k <= b; k++) {
            if (k < 1 || k > total) {
                snprintf(err, errlen, "page %ld out of range (document has %d pages)", k, total);
                return -1;
            }
            if (n < maxn) idx[n++] = (int)k - 1;
        }
        while (*p == ' ') p++;
        if (*p == ',') p++;
        else if (*p) {
            snprintf(err, errlen, "bad pages spec: %s", spec);
            return -1;
        }
    }
    if (n == 0) {
        snprintf(err, errlen, "bad pages spec: %s", spec);
        return -1;
    }
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++)
            if (idx[j] < idx[i]) {
                int t = idx[i];
                idx[i] = idx[j];
                idx[j] = t;
            }
    int w = 0;
    for (int i = 0; i < n; i++)
        if (i == 0 || idx[i] != idx[i - 1]) idx[w++] = idx[i];
    return w;
}

/* Render pages (pages_spec NULL = all, max 8) to PNG buffers.
 * Returns count or -1; outs[i] malloc'd PNG, out_pages[i] 1-based page number. */
int render_pages_png(const char *path, const char *pages_spec, double scale, unsigned char ***outs,
                     size_t **out_lens, int **out_pages, int *out_n, char *err, size_t errlen) {
    *outs = NULL;
    *out_lens = NULL;
    *out_pages = NULL;
    *out_n = 0;
    if (scale < 0.25) scale = 0.25;
    if (scale > 4.0) scale = 4.0;
    fz_context *ctx = fz_new_context(NULL, NULL, FZ_STORE_DEFAULT);
    if (!ctx) {
        snprintf(err, errlen, "render error: no context");
        return -1;
    }
    fz_document *doc = NULL;
    int pages[8];
    int npages = 0;
    unsigned char **res = NULL;
    size_t *lens = NULL;
    int *pn = NULL;
    int ret = -1;
    fz_var(doc);
    fz_var(res);
    fz_var(lens);
    fz_var(pn);
    fz_try(ctx) {
        fz_register_document_handlers(ctx);
        doc = fz_open_document(ctx, path);
        int total = fz_count_pages(ctx, doc);
        if (total <= 0) fz_throw(ctx, FZ_ERROR_FORMAT, "no pages found in pdf");
        if (!pages_spec) {
            if (total > 8) fz_throw(ctx, FZ_ERROR_FORMAT, "too many pages to render: %d (max 8)", total);
            for (int i = 0; i < total; i++) pages[npages++] = i;
        } else {
            int n = parse_spec(pages_spec, total, pages, 8, err, errlen);
            if (n < 0) fz_throw(ctx, FZ_ERROR_FORMAT, "bad pages");
            if (n > 8) {
                snprintf(err, errlen, "too many pages to render: %d (max 8)", n);
                fz_throw(ctx, FZ_ERROR_FORMAT, "too many pages");
            }
            npages = n;
        }
        res = (unsigned char **)calloc((size_t)npages, sizeof(unsigned char *));
        lens = (size_t *)calloc((size_t)npages, sizeof(size_t));
        pn = (int *)calloc((size_t)npages, sizeof(int));
        for (int i = 0; i < npages; i++) {
            int pno = pages[i];
            fz_page *page = fz_load_page(ctx, doc, pno);
            fz_pixmap *pix = NULL;
            fz_buffer *buf = NULL;
            fz_var(pix);
            fz_var(buf);
            fz_try(ctx) {
                fz_matrix ctm = fz_scale((float)scale, (float)scale);
                pix = fz_new_pixmap_from_page(ctx, page, ctm, fz_device_rgb(ctx), 0);
                buf = fz_new_buffer_from_pixmap_as_png(ctx, pix, fz_default_color_params);
                unsigned char *data = NULL;
                size_t len = fz_buffer_storage(ctx, buf, &data);
                res[i] = (unsigned char *)malloc(len ? len : 1);
                memcpy(res[i], data, len);
                lens[i] = len;
                pn[i] = pno + 1;
            }
            fz_always(ctx) {
                fz_drop_buffer(ctx, buf);
                fz_drop_pixmap(ctx, pix);
            }
            fz_catch(ctx) { fz_rethrow(ctx); }
            fz_drop_page(ctx, page);
        }
        ret = npages;
    }
    fz_catch(ctx) {
        if (ret < 0 && err[0] == 0) snprintf(err, errlen, "render error: %s", fz_caught_message(ctx));
        if (ret < 0) {
            if (res)
                for (int i = 0; i < npages; i++) free(res[i]);
            free(res);
            free(lens);
            free(pn);
            res = NULL;
            lens = NULL;
            pn = NULL;
        }
    }
    if (doc) fz_drop_document(ctx, doc);
    fz_drop_context(ctx);
    if (ret < 0) return -1;
    *outs = res;
    *out_lens = lens;
    *out_pages = pn;
    *out_n = ret;
    return ret;
}
