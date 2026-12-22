#include "pipeline.h"

#include <stdlib.h>
#include <string.h>
#if defined(__SSE2__)
#include <emmintrin.h>
#endif

/* ------------------------------------------------------------------ buf */

void buf_free(Buf *b) {
    free(b->p);
    b->p = NULL;
    b->len = b->cap = 0;
}

void buf_reserve(Buf *b, size_t extra) {
    if (b->len + extra <= b->cap) return;
    size_t nc = b->cap ? b->cap : 256;
    while (nc < b->len + extra) nc += nc >> 1;
    if (nc < b->len + extra) nc = b->len + extra;
    uint8_t *np = (uint8_t *)realloc(b->p, nc);
    if (!np) abort();
    b->p = np;
    b->cap = nc;
}

void buf_put(Buf *b, uint8_t c) {
    if (b->len == b->cap) buf_reserve(b, 1);
    b->p[b->len++] = c;
}

void buf_putn(Buf *b, const void *p, size_t n) {
    if (!n) return;
    buf_reserve(b, n);
    memcpy(b->p + b->len, p, n);
    b->len += n;
}

void buf_puts(Buf *b, const char *s) { buf_putn(b, s, strlen(s)); }

/* ----------------------------------------------------------------- utf8 */

uint32_t utf8_decode(const uint8_t *s, size_t len, int *adv) {
    if (len == 0) {
        *adv = 0;
        return 0;
    }
    uint8_t c = s[0];
    if (c < 0x80) {
        *adv = 1;
        return c;
    }
    if ((c & 0xE0) == 0xC0 && len >= 2 && (s[1] & 0xC0) == 0x80) {
        *adv = 2;
        return ((uint32_t)(c & 0x1F) << 6) | (s[1] & 0x3F);
    }
    if ((c & 0xF0) == 0xE0 && len >= 3 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) {
        *adv = 3;
        return ((uint32_t)(c & 0x0F) << 12) | ((uint32_t)(s[1] & 0x3F) << 6) | (s[2] & 0x3F);
    }
    if ((c & 0xF8) == 0xF0 && len >= 4 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80 &&
        (s[3] & 0xC0) == 0x80) {
        *adv = 4;
        return ((uint32_t)(c & 0x07) << 18) | ((uint32_t)(s[1] & 0x3F) << 12) |
               ((uint32_t)(s[2] & 0x3F) << 6) | (s[3] & 0x3F);
    }
    *adv = 1;
    return 0xFFFD;
}

int utf8_encode(uint32_t cp, uint8_t out[4]) {
    if (cp < 0x80) {
        out[0] = (uint8_t)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (uint8_t)(0xC0 | (cp >> 6));
        out[1] = (uint8_t)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (uint8_t)(0xE0 | (cp >> 12));
        out[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (uint8_t)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (uint8_t)(0xF0 | (cp >> 18));
    out[1] = (uint8_t)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (uint8_t)(0x80 | (cp & 0x3F));
    return 4;
}

/* ------------------------------------------------------------- whitespace */

static inline int is_ws_cp(uint32_t cp) {
    if (cp < 0x80) return cp == 0x20 || (cp >= 9 && cp <= 13);
    return cp == 0x85 || cp == 0xA0 || cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200A) ||
           cp == 0x2028 || cp == 0x2029 || cp == 0x202F || cp == 0x205F || cp == 0x3000;
}

size_t slice_trim_left(const uint8_t *s, size_t len) {
    size_t i = 0;
    while (i < len) {
        uint8_t c = s[i];
        if (c == ' ' || (c >= 9 && c <= 13)) {
            i++;
            continue;
        }
        if (c < 0x80) break;
        int adv;
        uint32_t cp = utf8_decode(s + i, len - i, &adv);
        if (!is_ws_cp(cp)) break;
        i += (size_t)adv;
    }
    return i;
}

size_t slice_trim_right(const uint8_t *s, size_t len) {
    while (len > 0) {
        uint8_t c = s[len - 1];
        if (c == ' ' || (c >= 9 && c <= 13)) {
            len--;
            continue;
        }
        if (c < 0x80) break;
        size_t st = len - 1;
        while (st > 0 && (s[st] & 0xC0) == 0x80 && len - st < 4) st--;
        int adv;
        uint32_t cp = utf8_decode(s + st, len - st, &adv);
        if (!is_ws_cp(cp) || st + (size_t)adv != len) break;
        len = st;
    }
    return len;
}

/* ------------------------------------------------------------- normalize */

void normalize_page(const char *in, size_t len, Buf *out) {
    const uint8_t *s = (const uint8_t *)in;
    buf_reserve(out, len + 16);
    size_t i = 0;
    int first_line = 1;
    for (;;) {
        size_t st = i;
        while (i < len && s[i] != '\n') i++;
        size_t e = slice_trim_right(s + st, i - st);
        if (!first_line) buf_put(out, '\n');
        first_line = 0;
        buf_putn(out, s + st, e);
        if (i >= len) break;
        i++;
        if (i == len) {
            buf_put(out, '\n');
            break;
        }
    }
    /* Collapse runs of 3+ newlines to 2. */
    size_t r = 0, w = 0;
    int run = 0;
    uint8_t *p = out->p;
    size_t n = out->len;
    for (; r < n; r++) {
        if (p[r] == '\n') {
            run++;
            if (run <= 2) p[w++] = '\n';
        } else {
            run = 0;
            p[w++] = p[r];
        }
    }
    out->len = w;
    size_t l = slice_trim_left(out->p, out->len);
    size_t rr = slice_trim_right(out->p + l, out->len - l);
    if (l) memmove(out->p, out->p + l, rr);
    out->len = rr;
}

/* ------------------------------------------------------------ math tables */

int is_math_cp(uint32_t cp) { return cp >= 0x1D400 && cp <= 0x1D7FF; }

static inline int math_base(uint32_t cp, uint8_t *out) {
    if (cp >= 0x1D400 && cp <= 0x1D6A3) {
        uint32_t i = (cp - 0x1D400) % 52;
        *out = (uint8_t)(i < 26 ? 'A' + i : 'a' + (i - 26));
        return 1;
    }
    if (cp >= 0x1D7CE && cp <= 0x1D7FF) {
        *out = (uint8_t)('0' + ((cp - 0x1D7CE) % 10));
        return 1;
    }
    if (cp == 0x1D6A4) {
        *out = 'i';
        return 1;
    }
    if (cp == 0x1D6A5) {
        *out = 'j';
        return 1;
    }
    return 0;
}

static const char *greek_cmd(uint32_t cp) {
    switch (cp) {
        case 0x03B1: return "\\alpha";
        case 0x03B2: return "\\beta";
        case 0x03B3: return "\\gamma";
        case 0x03B4: return "\\delta";
        case 0x03B5: return "\\varepsilon";
        case 0x03B6: return "\\zeta";
        case 0x03B7: return "\\eta";
        case 0x03B8: return "\\theta";
        case 0x03BB: return "\\lambda";
        case 0x03BC: return "\\mu";
        case 0x03BD: return "\\nu";
        case 0x03BE: return "\\xi";
        case 0x03C0: return "\\pi";
        case 0x03C1: return "\\rho";
        case 0x03C3: return "\\sigma";
        case 0x03C4: return "\\tau";
        case 0x03C6: return "\\varphi";
        case 0x03C7: return "\\chi";
        case 0x03C8: return "\\psi";
        case 0x03C9: return "\\omega";
        case 0x0398: return "\\Theta";
        case 0x0394: return "\\Delta";
        case 0x03A6: return "\\Phi";
        case 0x03A9: return "\\Omega";
        default: return NULL;
    }
}

static const char *math_greek_cmd(uint32_t cp) {
    if (cp < 0x1D6A8 || cp > 0x1D7C9) return NULL;
    uint32_t off = (cp - 0x1D6A8) % 58;
    if (off < 26) {
        switch (off) {
            case 3: return "\\Delta";
            case 7: return "\\Theta";
            case 21: return "\\Phi";
            case 24: return "\\Omega";
            default: return NULL;
        }
    }
    switch (off - 26) {
        case 0: return "\\alpha";
        case 1: return "\\beta";
        case 2: return "\\gamma";
        case 3: return "\\delta";
        case 4: return "\\varepsilon";
        case 5: return "\\zeta";
        case 6: return "\\eta";
        case 7: return "\\theta";
        case 10: return "\\lambda";
        case 11: return "\\mu";
        case 12: return "\\nu";
        case 13: return "\\xi";
        case 15: return "\\pi";
        case 16: return "\\rho";
        case 18: return "\\sigma";
        case 19: return "\\tau";
        case 21: return "\\varphi";
        case 22: return "\\chi";
        case 23: return "\\psi";
        case 24: return "\\omega";
        default: return NULL;
    }
}

static inline int cp_is_alnum(uint32_t cp) {
    if (cp < 0x80) return (cp >= '0' && cp <= '9') || (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z');
    if (cp < 0x2000) {
        if (cp == 0xAA || cp == 0xB5 || cp == 0xBA) return 1;
        if (cp >= 0xC0 && cp <= 0x24F && cp != 0xD7 && cp != 0xF7) return 1;
        return cp >= 0x370 && cp <= 0x1FFF;
    }
    return cp >= 0x1D400 && cp <= 0x1D7FF;
}

/* ---------------------------------------------------- dedup + math_to_latex */

void dedup_math(const uint8_t *s, size_t len, Buf *out) {
    size_t i = 0;
    uint32_t prev = 0;
    int have_prev = 0;
    while (i < len) {
        int adv;
        uint32_t cp = utf8_decode(s + i, len - i, &adv);
        if (have_prev && cp == prev && is_math_cp(cp)) {
            i += (size_t)adv;
            continue;
        }
        buf_putn(out, s + i, (size_t)adv);
        prev = cp;
        have_prev = 1;
        i += (size_t)adv;
    }
}

void math_to_latex(const uint8_t *s, size_t len, Buf *out) {
    size_t i = 0;
    buf_reserve(out, len + 64);
    while (i < len) {
        uint8_t c = s[i];
        if (c < 0x80) {
            size_t j = i;
            while (j + 8 <= len) {
                uint64_t w;
                memcpy(&w, s + j, 8);
                if (w & 0x8080808080808080ULL) break;
                j += 8;
            }
            while (j < len && s[j] < 0x80) j++;
            buf_putn(out, s + i, j - i);
            i = j;
            continue;
        }
        int adv;
        uint32_t cp = utf8_decode(s + i, len - i, &adv);
        uint8_t b;
        const char *cmd;
        if (math_base(cp, &b)) {
            buf_reserve(out, 24);
            out->p[out->len++] = b;
        } else if ((cmd = greek_cmd(cp)) || (cmd = math_greek_cmd(cp))) {
            buf_reserve(out, 24);
            size_t cl = strlen(cmd);
            memcpy(out->p + out->len, cmd, cl);
            out->len += cl;
            if (i + (size_t)adv < len) {
                int adv2;
                uint32_t nx = utf8_decode(s + i + adv, len - i - adv, &adv2);
                if (cp_is_alnum(nx)) out->p[out->len++] = ' ';
            }
        } else {
            buf_putn(out, s + i, (size_t)adv);
        }
        i += (size_t)adv;
    }
}

/* Fused dedup_math + math_to_latex (same result as running both in order). */
void dedup_latex_fused(const uint8_t *s, size_t len, Buf *out) {
    size_t i = 0;
    uint32_t prev = 0;
    int have_prev = 0;
    buf_reserve(out, len + len / 2 + 64);
    while (i < len) {
        uint8_t c = s[i];
        if (c < 0x80) {
            size_t j = i;
            while (j + 8 <= len) {
                uint64_t w;
                memcpy(&w, s + j, 8);
                if (w & 0x8080808080808080ULL) break;
                j += 8;
            }
            while (j < len && s[j] < 0x80) j++;
            buf_reserve(out, (j - i) + 64);
            memcpy(out->p + out->len, s + i, j - i);
            out->len += j - i;
            prev = s[j - 1];
            have_prev = 1;
            i = j;
            continue;
        }
        int adv;
        uint32_t cp = utf8_decode(s + i, len - i, &adv);
        if (have_prev && cp == prev && is_math_cp(cp)) {
            i += (size_t)adv;
            continue;
        }
        prev = cp;
        have_prev = 1;
        uint8_t b;
        const char *cmd;
        if (math_base(cp, &b)) {
            buf_reserve(out, 24);
            out->p[out->len++] = b;
        } else if ((cmd = greek_cmd(cp)) || (cmd = math_greek_cmd(cp))) {
            buf_reserve(out, 24);
            size_t cl = strlen(cmd);
            memcpy(out->p + out->len, cmd, cl);
            out->len += cl;
            if (i + (size_t)adv < len) {
                int adv2;
                uint32_t nx = utf8_decode(s + i + adv, len - i - adv, &adv2);
                if (cp_is_alnum(nx)) out->p[out->len++] = ' ';
            }
        } else {
            buf_putn(out, s + i, (size_t)adv);
        }
        i += (size_t)adv;
    }
}

/* --------------------------------------------------------------- lines */

typedef struct {
    const uint8_t *in;
    size_t len, pos;
    int done;
} LineIter;

typedef struct {
    const uint8_t *p;
    size_t len;
} Line;

static inline void li_init(LineIter *it, const uint8_t *in, size_t len) {
    it->in = in;
    it->len = len;
    it->pos = 0;
    it->done = 0;
}

static inline int li_next(LineIter *it, Line *out) {
    if (it->done) return 0;
    size_t st = it->pos, i = st;
    const uint8_t *in = it->in;
    size_t n = it->len;
    const uint8_t *nl = (const uint8_t *)memchr(in + st, '\n', n - st);
    i = nl ? (size_t)(nl - in) : n;
    out->p = in + st;
    out->len = i - st;
    if (i >= n)
        it->done = 1;
    else
        it->pos = i + 1;
    return 1;
}

typedef struct {
    const uint8_t *p;
    size_t len;
} Trim;

static inline Trim trim_line(const Line *L) {
    size_t l = slice_trim_left(L->p, L->len);
    size_t r = slice_trim_right(L->p + l, L->len - l);
    Trim t = {L->p + l, r};
    return t;
}

static inline int starts_with(const uint8_t *t, size_t len, const char *pfx) {
    size_t n = strlen(pfx);
    return len >= n && memcmp(t, pfx, n) == 0;
}

/* ------------------------------------------------------------- list marker */

int is_list_marker(const uint8_t *t, size_t len) {
    if (len == 0) return 0;
    if (t[0] == ')') return 1;
    if (t[0] == '-' && (len == 1 || t[1] == ' ')) return 1;
    if (len >= 2 && ((t[0] >= 'A' && t[0] <= 'Z') || (t[0] >= 'a' && t[0] <= 'z')) && t[1] == ')')
        return 1;
    if (len >= 3 && t[0] == '(' &&
        ((t[1] >= 'A' && t[1] <= 'Z') || (t[1] >= 'a' && t[1] <= 'z')) && t[2] == ')')
        return 1;
    if (t[0] == 0xE2 && len >= 3 && t[1] == 0x80 && t[2] == 0xA2) return 1; /* U+2022 bullet */
    size_t i = 0;
    while (i < len) {
        uint8_t c = t[i];
        if ((c >= '0' && c <= '9') || c == 'i' || c == 'I' || c == 'v' || c == 'V' || c == 'x' ||
            c == 'X' || c == 'l' || c == 'L' || c == 'c' || c == 'C' || c == 'm' || c == 'M')
            i++;
        else
            break;
    }
    return i >= 1 && i < len && t[i] == '.' && (i + 1 == len || t[i + 1] == ' ');
}

/* ------------------------------------------------------------- tables */

static inline void field_stats(const uint8_t *t, size_t len, int *nfields, int *runs) {
    size_t i = 0;
    int nf = 0, nr = 0, have = 0;
    while (i < len) {
        if (t[i] == ' ') {
            size_t st = i;
            while (i < len && t[i] == ' ') i++;
            if (i - st >= 2) {
                nr++;
                if (have) {
                    nf++;
                    have = 0;
                }
            } else {
                have = 1;
            }
        } else {
            have = 1;
            i++;
        }
    }
    if (have) nf++;
    *nfields = nf;
    *runs = nr;
}

/* Find a run of two or more spaces; returns 1 if found. */
static inline int has_double_space(const uint8_t *t, size_t len) {
    size_t i = 0;
#if defined(__SSE2__)
    if (len >= 17) {
        const __m128i sp = _mm_set1_epi8(' ');
        size_t lim = len - 17;
        for (;;) {
            __m128i a = _mm_loadu_si128((const __m128i *)(t + i));
            __m128i b = _mm_loadu_si128((const __m128i *)(t + i + 1));
            __m128i m = _mm_and_si128(_mm_cmpeq_epi8(a, sp), _mm_cmpeq_epi8(b, sp));
            if (_mm_movemask_epi8(m)) return 1;
            if (i >= lim) break;
            i += 16;
        }
    }
#endif
    for (; i + 1 < len; i++)
        if (t[i] == ' ' && t[i + 1] == ' ') return 1;
    return 0;
}

static inline int is_table_row_t(const uint8_t *t, size_t len) {
    if (len < 4) return 0;
    if (t[0] == '#' || t[0] == '|' || t[0] == '$') return 0;
    if (starts_with(t, len, "--- page")) return 0;
    /* A table row needs at least one run of 2+ spaces between fields. */
    if (!has_double_space(t, len)) return 0;
    int nf, nr;
    field_stats(t, len, &nf, &nr);
    return nr >= 2 && nf >= 2;
}

/* Append "| f1 | f2 |" for trimmed line t. */
static void emit_md_row(const uint8_t *t, size_t len, Buf *out) {
    buf_reserve(out, len * 2 + 32);
    uint8_t *w = out->p + out->len;
    *w++ = '|';
    *w++ = ' ';
    size_t idx = 0;
    int first = 1;
    while (idx <= len) {
        size_t fs = idx;
        while (idx < len) {
            if (t[idx] == ' ') {
                size_t st = idx;
                while (idx < len && t[idx] == ' ') idx++;
                if (idx - st >= 2) break;
            } else {
                idx++;
            }
        }
        size_t fe = idx;
        while (fe > fs && t[fe - 1] == ' ') fe--;
        size_t fss = fs;
        while (fss < fe && t[fss] == ' ') fss++;
        if (fe > fss) {
            if (!first) {
                *w++ = '|';
                *w++ = ' ';
            }
            first = 0;
            size_t n = fe - fss;
            memcpy(w, t + fss, n);
            w += n;
            *w++ = ' ';
        }
        if (idx >= len) break;
    }
    *w++ = '|';
    out->len = (size_t)(w - out->p);
}

void table_rows(const uint8_t *in, size_t len, Buf *out) {
    LineIter it;
    li_init(&it, in, len);
    Line cur;
    int first_out = 1;
    int have_cur = li_next(&it, &cur);
    while (have_cur) {
        Trim tc = trim_line(&cur);
        if (!is_table_row_t(tc.p, tc.len)) {
            if (!first_out) buf_put(out, '\n');
            buf_putn(out, cur.p, cur.len);
            first_out = 0;
            have_cur = li_next(&it, &cur);
            continue;
        }
        /* Peek next line to see if this starts a run of 2+ table rows. */
        Line nxt;
        int have_next = li_next(&it, &nxt);
        Trim tn = {NULL, 0};
        if (have_next) tn = trim_line(&nxt);
        if (!have_next || !is_table_row_t(tn.p, tn.len)) {
            if (!first_out) buf_put(out, '\n');
            buf_putn(out, cur.p, cur.len);
            first_out = 0;
            cur = nxt;
            have_cur = have_next;
            continue;
        }
        /* Run of table rows starting at cur. Emit rows after we know max cols. */
        Buf rows = {0}, hdr = {0};
        int cols = 2;
        int nf, nr;
        field_stats(tc.p, tc.len, &nf, &nr);
        if (nf > cols) cols = nf;
        emit_md_row(tc.p, tc.len, &hdr);
        /* second row */
        Trim t2 = tn;
        field_stats(t2.p, t2.len, &nf, &nr);
        if (nf > cols) cols = nf;
        emit_md_row(t2.p, t2.len, &rows);
        buf_put(&rows, '\n');
        Line after = nxt;
        int have_after = have_next;
        /* remaining rows */
        for (;;) {
            Line peek;
            if (!li_next(&it, &peek)) {
                have_after = 0;
                break;
            }
            Trim tp = trim_line(&peek);
            if (!is_table_row_t(tp.p, tp.len)) {
                after = peek;
                have_after = 1;
                break;
            }
            field_stats(tp.p, tp.len, &nf, &nr);
            if (nf > cols) cols = nf;
            emit_md_row(tp.p, tp.len, &rows);
            buf_put(&rows, '\n');
        }
        if (!first_out) buf_put(out, '\n');
        buf_putn(out, hdr.p, hdr.len);
        buf_put(out, '\n');
        buf_put(out, '|');
        for (int c = 0; c < cols; c++) buf_puts(out, "---|");
        buf_put(out, '\n');
        /* rows buffer ends with a newline: drop it (join semantics) */
        if (rows.len && rows.p[rows.len - 1] == '\n') rows.len--;
        buf_putn(out, rows.p, rows.len);
        first_out = 0;
        buf_free(&rows);
        buf_free(&hdr);
        cur = after;
        have_cur = have_after;
    }
}

/* ------------------------------------------------------------- equations */

void extract_equation_lines(const uint8_t *in, size_t len, Buf *out) {
    if (len == 0) return;
    LineIter it;
    Line L;
    int have_output = out->len != 0;
    li_init(&it, in, len);
    while (li_next(&it, &L)) {
        Trim t = trim_line(&L);
        if (t.len < 4 || !starts_with(t.p, t.len, "$$") || t.p[t.len - 2] != '$' || t.p[t.len - 1] != '$')
            continue;
        if (have_output) buf_put(out, '\n');
        buf_putn(out, t.p, t.len);
        have_output = 1;
    }
}

static int is_equation_line(const uint8_t *t, size_t len) {
    if (len < 2) return 0;
    if (t[0] == '#' || t[0] == '|') return 0;
    if (len >= 2 && t[0] == '$' && t[1] == '$') return 0;
    if (starts_with(t, len, "--- page")) return 0;
    if (!memchr(t, '=', len)) return 0;
    if (memchr(t, '?', len)) return 0;
    if (is_list_marker(t, len)) return 0;
    /* char count (UTF-8 continuation bytes do not count) */
    size_t chars = 0;
    for (size_t i = 0; i < len; i++)
        if ((t[i] & 0xC0) != 0x80) chars++;
    if (chars > 120) return 0;
    /* reject any whitespace-separated word with byte length >= 4 and all ASCII alpha */
    size_t i = 0;
    while (i < len) {
        while (i < len) {
            uint8_t c = t[i];
            if (c == ' ' || (c >= 9 && c <= 13)) {
                i++;
                continue;
            }
            if (c < 0x80) break;
            int adv;
            uint32_t cp = utf8_decode(t + i, len - i, &adv);
            if (!is_ws_cp(cp)) break;
            i += (size_t)adv;
        }
        size_t st = i;
        while (i < len) {
            uint8_t c = t[i];
            if (c == ' ' || (c >= 9 && c <= 13)) break;
            if (c < 0x80) {
                i++;
                continue;
            }
            int adv;
            uint32_t cp = utf8_decode(t + i, len - i, &adv);
            if (is_ws_cp(cp)) break;
            i += (size_t)adv;
        }
        size_t wn = i - st;
        if (wn >= 4) {
            int all_alpha = 1;
            for (size_t k = st; k < i; k++)
                if (!((t[k] >= 'A' && t[k] <= 'Z') || (t[k] >= 'a' && t[k] <= 'z'))) {
                    all_alpha = 0;
                    break;
                }
            if (all_alpha) return 0;
        }
    }
    return 1;
}

void wrap_equations(const uint8_t *in, size_t len, Buf *out) {
    LineIter it;
    li_init(&it, in, len);
    Line L;
    int first_out = 1;
    while (li_next(&it, &L)) {
        Trim t = trim_line(&L);
        if (!first_out) buf_put(out, '\n');
        first_out = 0;
        if (is_equation_line(t.p, t.len)) {
            buf_puts(out, "$$ ");
            math_to_latex(t.p, t.len, out);
            buf_puts(out, " $$");
        } else {
            buf_putn(out, L.p, L.len);
        }
    }
}

/* ---------------------------------------------------------- paragraphs */

static void collapse_spaces_buf(const uint8_t *p, size_t n, Buf *out) {
    buf_reserve(out, n + 1);
    uint8_t *w = out->p + out->len;
    const uint8_t *e = p + n;
    int in_space = 0;
    while (p < e) {
        uint8_t c = *p++;
        if (c == ' ') {
            if (!in_space) *w++ = ' ';
            in_space = 1;
        } else {
            in_space = 0;
            *w++ = c;
        }
    }
    out->len = (size_t)(w - out->p);
}

static void flush_para(Buf *out, Buf *para, int *count, int *has_para) {
    if (!*has_para) return;
    if (*count) buf_put(out, '\n');
    collapse_spaces_buf(para->p, para->len, out);
    (*count)++;
    para->len = 0;
    *has_para = 0;
}

void merge_paragraphs(const uint8_t *in, size_t len, Buf *out) {
    LineIter it;
    li_init(&it, in, len);
    Line L;
    Buf para = {0};
    int count = 0;
    int has_para = 0;
    while (li_next(&it, &L)) {
        Trim t = trim_line(&L);
        int ends_block = (t.len == 0) || t.p[0] == '#' || t.p[0] == '|' ||
                         (t.len >= 2 && t.p[0] == '$' && t.p[1] == '$') ||
                         starts_with(t.p, t.len, "--- page");
        if (ends_block) {
            flush_para(out, &para, &count, &has_para);
            if (count) buf_put(out, '\n');
            buf_putn(out, t.p, t.len);
            count++;
        } else if (is_list_marker(t.p, t.len)) {
            flush_para(out, &para, &count, &has_para);
            para.len = 0;
            buf_putn(&para, t.p, t.len);
            has_para = 1;
        } else {
            int dehyphen = has_para && para.len > 0 && para.p[para.len - 1] == '-' && t.len > 0 &&
                           ((t.p[0] >= 'a' && t.p[0] <= 'z') ||
                            (t.p[0] >= 'A' && t.p[0] <= 'Z'));
            if (dehyphen) para.len--;
            else if (has_para) buf_put(&para, ' ');
            buf_putn(&para, t.p, t.len);
            has_para = 1;
        }
    }
    flush_para(out, &para, &count, &has_para);
    buf_free(&para);
}

/* --------------------------------------------------------------- headings */

static inline int has_math_char(const uint8_t *t, size_t len) {
    /* Math block is 4-byte UTF-8 starting F0 9D 9x/9F... quick byte scan. */
    for (size_t i = 0; i + 3 < len; i++) {
        if (t[i] == 0xF0 && t[i + 1] == 0x9D) {
            int adv;
            uint32_t cp = utf8_decode(t + i, len - i, &adv);
            if (is_math_cp(cp)) return 1;
        }
    }
    return 0;
}

void add_headings(const uint8_t *in, size_t len, Buf *out) {
    LineIter it;
    li_init(&it, in, len);
    Line L;
    int prev_empty = 1;
    int seen_content = 0;
    int first_out = 1;
    while (li_next(&it, &L)) {
        Trim t = trim_line(&L);
        if (starts_with(t.p, t.len, "--- page ")) {
            if (!first_out) buf_put(out, '\n');
            first_out = 0;
            buf_putn(out, L.p, L.len);
            continue;
        }
        int heading = t.len >= 3 && t.len <= 70;
        if (heading) {
            uint8_t last = t.p[t.len - 1];
            if (last == '.' || last == ':' || last == ';' || last == ',' || last == ')') heading = 0;
        }
        if (heading && (t.p[0] == '|' || (t.len >= 2 && t.p[0] == '$' && t.p[1] == '$'))) heading = 0;
        if (heading) {
            if (has_double_space(t.p, t.len)) heading = 0;
        }
        if (heading && has_math_char(t.p, t.len)) heading = 0;
        if (heading && !prev_empty) heading = 0;
        if (!first_out) buf_put(out, '\n');
        first_out = 0;
        if (heading) buf_puts(out, seen_content ? "## " : "# ");
        buf_putn(out, L.p, L.len);
        prev_empty = (t.len == 0);
        if (!prev_empty) seen_content = 1;
    }
}

/* --------------------------------------------------------------- pipeline */

typedef struct {
    Line *v;
    int n, cap;
} LineArr;

static void la_push(LineArr *a, Line l) {
    if (a->n == a->cap) {
        a->cap = a->cap ? a->cap * 2 : 64;
        a->v = (Line *)realloc(a->v, (size_t)a->cap * sizeof(Line));
        if (!a->v) abort();
    }
    a->v[a->n++] = l;
}

typedef struct {
    Buf para, eq, collap, rowtmp;
    int para_has;
    int h_first;
    int h_prev_empty;
    int h_seen;
    Buf *out;
} Chain;

static void head_feed(Chain *c, const uint8_t *p, size_t len) {
    size_t l = slice_trim_left(p, len);
    size_t tl = slice_trim_right(p + l, len - l);
    const uint8_t *t = p + l;
    if (starts_with(t, tl, "--- page ")) {
        if (!c->h_first) buf_put(c->out, '\n');
        c->h_first = 0;
        buf_putn(c->out, p, len);
        return;
    }
    int heading = tl >= 3 && tl <= 70;
    if (heading) {
        uint8_t last = t[tl - 1];
        if (last == '.' || last == ':' || last == ';' || last == ',' || last == ')') heading = 0;
    }
    if (heading && (t[0] == '|' || (tl >= 2 && t[0] == '$' && t[1] == '$'))) heading = 0;
    if (heading && has_double_space(t, tl)) heading = 0;
    if (heading && has_math_char(t, tl)) heading = 0;
    if (heading && !c->h_prev_empty) heading = 0;
    if (!c->h_first) buf_put(c->out, '\n');
    c->h_first = 0;
    if (heading) buf_puts(c->out, c->h_seen ? "## " : "# ");
    buf_putn(c->out, p, len);
    c->h_prev_empty = (tl == 0);
    if (tl != 0) c->h_seen = 1;
}

static void merge_flush(Chain *c) {
    if (!c->para_has) return;
    c->collap.len = 0;
    collapse_spaces_buf(c->para.p, c->para.len, &c->collap);
    c->para.len = 0;
    c->para_has = 0;
    head_feed(c, c->collap.p, c->collap.len);
}

static void merge_feed(Chain *c, const uint8_t *p, size_t len) {
    size_t l = slice_trim_left(p, len);
    size_t tl = slice_trim_right(p + l, len - l);
    const uint8_t *t = p + l;
    int ends = (tl == 0) || t[0] == '#' || t[0] == '|' ||
               (tl >= 2 && t[0] == '$' && t[1] == '$') || starts_with(t, tl, "--- page");
    if (ends) {
        merge_flush(c);
        head_feed(c, t, tl);
    } else if (is_list_marker(t, tl)) {
        merge_flush(c);
        c->para.len = 0;
        buf_putn(&c->para, t, tl);
        c->para_has = 1;
    } else {
        int dehyphen = c->para_has && c->para.len > 0 && c->para.p[c->para.len - 1] == '-' && tl > 0 &&
                       ((t[0] >= 'a' && t[0] <= 'z') ||
                        (t[0] >= 'A' && t[0] <= 'Z'));
        if (dehyphen) c->para.len--;
        else if (c->para_has) buf_put(&c->para, ' ');
        buf_putn(&c->para, t, tl);
        c->para_has = 1;
    }
}

static void wrap_feed(Chain *c, const uint8_t *p, size_t len) {
    size_t l = slice_trim_left(p, len);
    size_t tl = slice_trim_right(p + l, len - l);
    const uint8_t *t = p + l;
    if (is_equation_line(t, tl)) {
        c->eq.len = 0;
        buf_puts(&c->eq, "$$ ");
        math_to_latex(t, tl, &c->eq);
        buf_puts(&c->eq, " $$");
        merge_feed(c, c->eq.p, c->eq.len);
    } else {
        merge_feed(c, p, len);
    }
}

void line_pipeline(const uint8_t *in, size_t len, Buf *out) {
    Chain c;
    memset(&c, 0, sizeof(c));
    c.h_first = 1;
    c.h_prev_empty = 1;
    c.out = out;
    LineIter it;
    li_init(&it, in, len);
    Line cur;
    int have = li_next(&it, &cur);
    LineArr run = {0};
    while (have) {
        Trim tc = trim_line(&cur);
        if (!is_table_row_t(tc.p, tc.len)) {
            wrap_feed(&c, cur.p, cur.len);
            have = li_next(&it, &cur);
            continue;
        }
        Line nxt;
        int have_next = li_next(&it, &nxt);
        Trim tn = {NULL, 0};
        if (have_next) tn = trim_line(&nxt);
        if (!have_next || !is_table_row_t(tn.p, tn.len)) {
            wrap_feed(&c, cur.p, cur.len);
            cur = nxt;
            have = have_next;
            continue;
        }
        run.n = 0;
        la_push(&run, cur);
        la_push(&run, nxt);
        for (;;) {
            Line pk;
            if (!li_next(&it, &pk)) {
                have = 0;
                break;
            }
            Trim tp = trim_line(&pk);
            if (!is_table_row_t(tp.p, tp.len)) {
                cur = pk;
                have = 1;
                break;
            }
            la_push(&run, pk);
        }
        int cols = 2;
        for (int k = 0; k < run.n; k++) {
            Trim tr = trim_line(&run.v[k]);
            int nf, nr;
            field_stats(tr.p, tr.len, &nf, &nr);
            if (nf > cols) cols = nf;
        }
        for (int k = 0; k < run.n; k++) {
            Trim tr = trim_line(&run.v[k]);
            c.rowtmp.len = 0;
            emit_md_row(tr.p, tr.len, &c.rowtmp);
            wrap_feed(&c, c.rowtmp.p, c.rowtmp.len);
            if (k == 0) {
                c.rowtmp.len = 0;
                buf_put(&c.rowtmp, '|');
                for (int q = 0; q < cols; q++) buf_puts(&c.rowtmp, "---|");
                wrap_feed(&c, c.rowtmp.p, c.rowtmp.len);
            }
        }
    }
    merge_flush(&c);
    buf_free(&c.para);
    buf_free(&c.eq);
    buf_free(&c.collap);
    buf_free(&c.rowtmp);
    free(run.v);
}

void pipeline_run(const uint8_t *in, size_t len, Buf *out, int add_garbled_note) {
    static Buf latex;
    latex.len = 0;
    dedup_latex_fused(in, len, &latex);
    out->len = 0;
    buf_reserve(out, latex.len * 2 + 128);
    line_pipeline(latex.p, latex.len, out);

    if (add_garbled_note) {
        size_t bad = 0, chars = 0;
        const uint8_t *p = out->p;
        size_t n = out->len;
        /* chars = bytes that are not UTF-8 continuation bytes (0x80..0xBF) */
        size_t k = 0;
#if defined(__SSE2__)
        {
            const __m128i lim = _mm_set1_epi8(-65); /* 0xBF signed = -65 */
            for (; k + 16 <= n; k += 16) {
                __m128i v = _mm_loadu_si128((const __m128i *)(p + k));
                unsigned mask = (unsigned)_mm_movemask_epi8(_mm_cmpgt_epi8(v, lim));
                chars += (size_t)__builtin_popcount(mask);
            }
        }
#endif
        for (; k < n; k++) chars += (p[k] & 0xC0) != 0x80;
        /* bad code points: U+FFFD (EF BF BD) or private use U+E000..U+F8FF (EE 80 80 .. EF A3 BF) */
        size_t pos = 0;
        while (pos < n) {
            const uint8_t *hit = (const uint8_t *)memchr(p + pos, 0xEF, n - pos);
            const uint8_t *hit2 = (const uint8_t *)memchr(p + pos, 0xEE, n - pos);
            const uint8_t *h = hit;
            if (!h || (hit2 && hit2 < h)) h = hit2;
            if (!h) break;
            size_t hi = (size_t)(h - p);
            if (n - hi >= 3) {
                int adv;
                uint32_t cp = utf8_decode(p + hi, n - hi, &adv);
                if (cp == 0xFFFD || (cp >= 0xE000 && cp <= 0xF8FF)) bad++;
            }
            pos = hi + 1;
        }
        if (chars > 0 && (double)bad / (double)chars > 0.02) {
            buf_puts(out,
                     "\n\n[note: text may be garbled; use firecrawl_parse for LaTeX equations and figure labels]");
        }
    }
}
