/* Minimal fast PDF text extractor in C (for GCC).
 * Handles classic xref and xref streams, object streams, FlateDecode (+PNG predictors),
 * page trees, fonts with ToUnicode CMaps, Encoding Differences and WinAnsi fallback,
 * content stream text operators with a simple layout heuristic.
 */
#define _POSIX_C_SOURCE 200809L
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* --- temporary stage profiler; active only when PDFTEXT_PROF is set --- */
static int g_prof = -1;
static double prof_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
}
static double P_read, P_xref, P_crypt, P_tree, P_fonts, P_decode, P_parse, P_ostm, P_norm, P_total;
static long C_decode, C_do, C_show, C_str, C_fontbuild, C_bytes, C_pval, C_arr, C_name, C_ops;
static double T_op, T_pv, T_show; /* unused; inner timers removed (clock overhead skewed P_parse) */
#define PROF_ON() (g_prof > 0)

#include "zlib.h"
#include "pipeline.h"
#include "mupdf/fitz/crypt.h"

/* ------------------------------------------------------------------ arena */

typedef struct Block {
    struct Block *next;
    size_t used, cap;
    uint8_t data[];
} Block;

typedef struct {
    Block *head;
} Arena;

static void *arena_alloc(Arena *a, size_t n) {
    n = (n + 7) & ~(size_t)7;
    Block *b = a->head;
    if (!b || b->used + n > b->cap) {
        size_t cap = n > (1u << 18) ? n : (1u << 18);
        b = (Block *)malloc(sizeof(Block) + cap);
        if (!b) abort();
        b->next = a->head;
        b->used = 0;
        b->cap = cap;
        a->head = b;
    }
    void *p = b->data + b->used;
    b->used += n;
    memset(p, 0, n);
    return p;
}

static void arena_free(Arena *a) {
    Block *b = a->head;
    while (b) {
        Block *nx = b->next;
        free(b);
        b = nx;
    }
    a->head = NULL;
}

/* ------------------------------------------------------------------ value */

typedef enum { V_NULL, V_BOOL, V_INT, V_REAL, V_NAME, V_STR, V_ARR, V_DICT, V_REF, V_STREAM } VType;
typedef struct Val Val;
typedef struct {
    Val **items;
    int n;
} VArr;
typedef struct {
    Val **keys;
    Val **vals;
    int n;
} VDict;
typedef struct {
    Val *dict;
    size_t off, len;
    int len_ref; /* /Length was an indirect reference that could not be resolved during xref parsing */
    int num, gen; /* owning indirect object, for stream decryption */
} VStream;

struct Val {
    VType t;
    union {
        int b;
        int64_t i;
        double r;
        struct {
            const uint8_t *p;
            uint32_t n;
        } s;
        VArr a;
        VDict d;
        struct {
            int num, gen;
        } ref;
        VStream st;
    } u;
};

/* ------------------------------------------------------------------ doc */

typedef struct {
    int type; /* -1 unknown, 0 free, 1 normal, 2 compressed in objstm */
    int64_t a;
    int b;
} XEntry;

typedef struct {
    int num;
    int loaded;
    Val **objs;
    int n;
} ObjStmCache;

typedef struct Crypt {
    int on;               /* 1 = Standard security handler active */
    int ver;              /* /V value (1, 2 or 4) */
    int keylen;           /* n = Length/8 bytes of the file key */
    uint8_t file_key[16];
    int enc_obj;          /* objnum of the /Encrypt dict; never decrypt it */
    int meta_obj;         /* catalog /Metadata objnum when EncryptMetadata false, else -1 */
    int stm_cfm, str_cfm; /* 1 = RC4, 2 = AES-128 (AESV2) */
} Crypt;

typedef struct {
    int num;        /* form stream object number (key) */
    uint8_t *data;  /* decoded bytes (cache owns; freed by form_cache_free) */
    size_t len;
} FormEntry;

typedef struct Doc {
    const uint8_t *buf;
    size_t len;
    Arena arena;
    XEntry *xref;
    int xref_n;
    Val **cache;
    int cache_n;
    Val *trailer;
    ObjStmCache *ostm;
    int ostm_n, ostm_cap;
    Val **fc_keys; /* font cache: resolved font-dict Val* */
    void **fc_vals; /* font cache: Font* */
    int fc_n, fc_cap;
    FormEntry *forms; /* opt E: decoded Form XObject cache, keyed by stream objnum */
    int forms_n, forms_cap;
    Crypt crypt;
} Doc;

/* ------------------------------------------------------------------ lexer */

/* opt 6: char-class lookup table (bit0 ws, bit1 delim) instead of comparison chains.
 * The token loop runs is_ws/is_delim per content byte (23 MB on ecma816):
 * 12.5 M is_ws + 3.0 M is_delim calls, now one table load each. parse stage
 * neutral-to-slightly-better under load ~16; MD5 gates unchanged */
static const uint8_t CH_CLS[256] = {
    1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 0, 1, 1, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    1, 0, 0, 0, 0, 2, 0, 0, 2, 2, 0, 0, 0, 0, 0, 2,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 2, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 2, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 2, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};
static inline int is_ws(uint8_t c) { return (CH_CLS[c] & 1) != 0; }
static inline int is_delim(uint8_t c) { return (CH_CLS[c] & 2) != 0; }

static void skip_ws(Doc *d, size_t *pos) {
    const uint8_t *b = d->buf;
    size_t n = d->len;
    size_t i = *pos;
    while (i < n) {
        uint8_t c = b[i];
        if (is_ws(c)) {
            i++;
        } else if (c == '%') {
            while (i < n && b[i] != '\n' && b[i] != '\r') i++;
        } else {
            break;
        }
    }
    *pos = i;
}

static Val *parse_val(Doc *d, size_t *pos, int depth);
static Val *doc_get(Doc *d, int num);

static Val *new_val(Doc *d, VType t) {
    Val *v = (Val *)arena_alloc(&d->arena, sizeof(Val));
    v->t = t;
    return v;
}

static int hexval(uint8_t c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* opt 8: reusable scratch for the string/name parsers. parse_lit_string,
 * parse_hex_string and parse_name each malloc+freed a Buf per call (200k pairs
 * per ecma816 run: 40182 litstr + 160435 name). The three parsers never nest
 * (they only scan raw bytes), so one file-static buffer is safe; cap/p are
 * written back at the end so the allocation survives for reuse.
 * measured: ecma816 sum-of-12 3822->3694 ms, bench108 unchanged (load ~17) */
static Buf g_str_scratch = {0, 0, 0};

/* Read literal string (...) into arena. */
static Val *parse_lit_string(Doc *d, size_t *pos) {
    if (PROF_ON()) C_str++;
    const uint8_t *b = d->buf;
    size_t n = d->len;
    size_t i = *pos + 1; /* skip ( */
    Buf out = g_str_scratch;
    out.len = 0;
    int depth = 1;
    while (i < n) {
        uint8_t c = b[i++];
        if (c == '\\') {
            if (i >= n) break;
            uint8_t e = b[i++];
            switch (e) {
                case 'n': buf_put(&out, '\n'); break;
                case 'r': buf_put(&out, '\r'); break;
                case 't': buf_put(&out, '\t'); break;
                case 'b': buf_put(&out, '\b'); break;
                case 'f': buf_put(&out, '\f'); break;
                case '(': buf_put(&out, '('); break;
                case ')': buf_put(&out, ')'); break;
                case '\\': buf_put(&out, '\\'); break;
                case '\n': break;
                case '\r':
                    if (i < n && b[i] == '\n') i++;
                    break;
                default:
                    if (e >= '0' && e <= '7') {
                        int v = e - '0';
                        for (int k = 0; k < 2 && i < n && b[i] >= '0' && b[i] <= '7'; k++) v = v * 8 + (b[i++] - '0');
                        buf_put(&out, (uint8_t)v);
                    } else {
                        buf_put(&out, e);
                    }
            }
        } else if (c == '(') {
            depth++;
            buf_put(&out, c);
        } else if (c == ')') {
            depth--;
            if (depth == 0) break;
            buf_put(&out, c);
        } else {
            buf_put(&out, c);
        }
    }
    *pos = i;
    Val *v = new_val(d, V_STR);
    /* copy to arena (out stays capped; trim) */
    uint8_t *p = (uint8_t *)arena_alloc(&d->arena, out.len + 1);
    if (out.len) memcpy(p, out.p, out.len);
    v->u.s.p = p;
    v->u.s.n = (uint32_t)out.len;
    g_str_scratch.p = out.p;
    g_str_scratch.cap = out.cap;
    return v;
}

static Val *parse_hex_string(Doc *d, size_t *pos) {
    const uint8_t *b = d->buf;
    size_t n = d->len;
    size_t i = *pos + 1;
    Buf out = g_str_scratch; /* opt 8 */
    out.len = 0;
    int hi = -1;
    while (i < n) {
        uint8_t c = b[i++];
        if (c == '>') break;
        int h = hexval(c);
        if (h < 0) continue;
        if (hi < 0) {
            hi = h;
        } else {
            buf_put(&out, (uint8_t)((hi << 4) | h));
            hi = -1;
        }
    }
    if (hi >= 0) buf_put(&out, (uint8_t)(hi << 4));
    *pos = i;
    Val *v = new_val(d, V_STR);
    uint8_t *p = (uint8_t *)arena_alloc(&d->arena, out.len + 1);
    if (out.len) memcpy(p, out.p, out.len);
    v->u.s.p = p;
    v->u.s.n = (uint32_t)out.len;
    g_str_scratch.p = out.p;
    g_str_scratch.cap = out.cap;
    return v;
}

static Val *parse_name(Doc *d, size_t *pos) {
    if (PROF_ON()) C_name++;
    const uint8_t *b = d->buf;
    size_t n = d->len;
    size_t i = *pos + 1;
    Buf out = g_str_scratch; /* opt 8 */
    out.len = 0;
    while (i < n && !is_ws(b[i]) && !is_delim(b[i])) {
        if (b[i] == '#' && i + 2 < n) {
            int h1 = hexval(b[i + 1]), h2 = hexval(b[i + 2]);
            if (h1 >= 0 && h2 >= 0) {
                buf_put(&out, (uint8_t)((h1 << 4) | h2));
                i += 3;
                continue;
            }
        }
        buf_put(&out, b[i++]);
    }
    *pos = i;
    Val *v = new_val(d, V_NAME);
    uint8_t *p = (uint8_t *)arena_alloc(&d->arena, out.len + 1);
    if (out.len) memcpy(p, out.p, out.len);
    v->u.s.p = p;
    v->u.s.n = (uint32_t)out.len;
    g_str_scratch.p = out.p;
    g_str_scratch.cap = out.cap;
    return v;
}

static int read_number_token(Doc *d, size_t *pos, int64_t *ival, double *rval, int *is_real) {
    const uint8_t *b = d->buf;
    size_t n = d->len;
    size_t i = *pos;
    int neg = 0;
    if (i < n && (b[i] == '+' || b[i] == '-')) {
        neg = b[i] == '-';
        i++;
    }
    int64_t iv = 0;
    double rv = 0;
    int digits = 0;
    int real = 0;
    double scale = 0.1;
    while (i < n) {
        uint8_t c = b[i];
        if (c >= '0' && c <= '9') {
            iv = iv * 10 + (c - '0');
            if (!real)
                rv = rv * 10 + (c - '0');
            else {
                rv += (c - '0') * scale;
                scale *= 0.1;
            }
            digits++;
            i++;
        } else if (c == '.' && !real) {
            real = 1;
            i++;
        } else {
            break;
        }
    }
    if (!digits) return 0;
    *ival = neg ? -iv : iv;
    *rval = neg ? -rv : rv;
    *is_real = real;
    *pos = i;
    return 1;
}

static inline int token_is(const uint8_t *b, size_t n, size_t i, const char *kw) {
    size_t k = strlen(kw);
    if (i + k > n) return 0;
    if (memcmp(b + i, kw, k) != 0) return 0;
    if (i + k < n && !is_ws(b[i + k]) && !is_delim(b[i + k])) return 0;
    return 1;
}

static Val *parse_dict_body(Doc *d, size_t *pos, int depth) {
    size_t i = *pos + 2; /* skip << */
    Val *v = new_val(d, V_DICT);
    int cap = 4;
    Val **keys = (Val **)malloc(sizeof(Val *) * cap);
    Val **vals = (Val **)malloc(sizeof(Val *) * cap);
    int n = 0;
    for (;;) {
        skip_ws(d, &i);
        if (i + 1 < d->len && d->buf[i] == '>' && d->buf[i + 1] == '>') {
            i += 2;
            break;
        }
        if (i >= d->len) break;
        *pos = i;
        Val *k = parse_val(d, pos, depth + 1);
        if (!k || k->t != V_NAME) {
            /* malformed; skip a byte to make progress */
            i = *pos;
            if (i < d->len && d->buf[i] == '>') {
                i++;
                continue;
            }
            if (i >= d->len) break;
            i++;
            continue;
        }
        skip_ws(d, pos);
        Val *vv = parse_val(d, pos, depth + 1);
        if (!vv) break;
        i = *pos;
        if (n == cap) {
            cap *= 2;
            keys = (Val **)realloc(keys, sizeof(Val *) * cap);
            vals = (Val **)realloc(vals, sizeof(Val *) * cap);
        }
        keys[n] = k;
        vals[n] = vv;
        n++;
    }
    v->u.d.keys = (Val **)arena_alloc(&d->arena, sizeof(Val *) * (n ? n : 1));
    v->u.d.vals = (Val **)arena_alloc(&d->arena, sizeof(Val *) * (n ? n : 1));
    if (n) {
        memcpy(v->u.d.keys, keys, sizeof(Val *) * n);
        memcpy(v->u.d.vals, vals, sizeof(Val *) * n);
    }
    v->u.d.n = n;
    free(keys);
    free(vals);
    *pos = i;
    return v;
}

static Val *parse_array_body(Doc *d, size_t *pos, int depth) {
    if (PROF_ON()) C_arr++;
    size_t i = *pos + 1;
    int cap = 4, n = 0;
    Val **items = (Val **)malloc(sizeof(Val *) * cap);
    for (;;) {
        skip_ws(d, &i);
        if (i >= d->len) break;
        if (d->buf[i] == ']') {
            i++;
            break;
        }
        *pos = i;
        Val *v = parse_val(d, pos, depth + 1);
        if (!v) break;
        i = *pos;
        if (n == cap) {
            cap *= 2;
            items = (Val **)realloc(items, sizeof(Val *) * cap);
        }
        items[n++] = v;
    }
    Val *v = new_val(d, V_ARR);
    v->u.a.items = (Val **)arena_alloc(&d->arena, sizeof(Val *) * (n ? n : 1));
    if (n) memcpy(v->u.a.items, items, sizeof(Val *) * n);
    v->u.a.n = n;
    free(items);
    *pos = i;
    return v;
}

static Val *parse_val(Doc *d, size_t *pos, int depth) {
    if (PROF_ON()) C_pval++;
    if (depth > 64) return NULL;
    skip_ws(d, pos);
    if (*pos >= d->len) return NULL;
    uint8_t c = d->buf[*pos];
    if (c == '/') return parse_name(d, pos);
    if (c == '(') return parse_lit_string(d, pos);
    if (c == '<') {
        if (*pos + 1 < d->len && d->buf[*pos + 1] == '<') return parse_dict_body(d, pos, depth);
        return parse_hex_string(d, pos);
    }
    if (c == '[') return parse_array_body(d, pos, depth);
    if (c == ']' || c == '>' || c == ')' || c == '}') return NULL;
    if ((c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.') {
        size_t save = *pos;
        int64_t iv;
        double rv;
        int is_real;
        if (!read_number_token(d, pos, &iv, &rv, &is_real)) return NULL;
        /* check for "G R" reference (only for integer tokens) */
        if (!is_real) {
            size_t p2 = *pos;
            skip_ws(d, &p2);
            if (p2 > save && p2 < d->len && d->buf[p2] >= '0' && d->buf[p2] <= '9') {
                size_t p3 = p2;
                int64_t g;
                double gr;
                int gr_real;
                if (read_number_token(d, &p3, &g, &gr, &gr_real) && !gr_real) {
                    size_t p4 = p3;
                    skip_ws(d, &p4);
                    if (p4 < d->len && d->buf[p4] == 'R' &&
                        (p4 + 1 >= d->len || is_ws(d->buf[p4 + 1]) || is_delim(d->buf[p4 + 1]))) {
                        *pos = p4 + 1;
                        Val *ref = new_val(d, V_REF);
                        ref->u.ref.num = (int)iv;
                        ref->u.ref.gen = (int)g;
                        return ref;
                    }
                }
            }
        }
        Val *v = new_val(d, is_real ? V_REAL : V_INT);
        if (is_real)
            v->u.r = rv;
        else
            v->u.i = iv;
        return v;
    }
    if (token_is(d->buf, d->len, *pos, "true")) {
        *pos += 4;
        Val *v = new_val(d, V_BOOL);
        v->u.b = 1;
        return v;
    }
    if (token_is(d->buf, d->len, *pos, "false")) {
        *pos += 5;
        Val *v = new_val(d, V_BOOL);
        v->u.b = 0;
        return v;
    }
    if (token_is(d->buf, d->len, *pos, "null")) {
        *pos += 4;
        return new_val(d, V_NULL);
    }
    /* unknown token: consume word */
    while (*pos < d->len && !is_ws(d->buf[*pos]) && !is_delim(d->buf[*pos])) (*pos)++;
    return NULL;
}

/* ------------------------------------------------------------ dict helpers */

static Val *dict_get(Val *dict, const char *key) {
    if (!dict || dict->t != V_DICT) return NULL;
    size_t kl = strlen(key);
    for (int i = 0; i < dict->u.d.n; i++) {
        Val *k = dict->u.d.keys[i];
        if (k && k->u.s.n == kl && memcmp(k->u.s.p, key, kl) == 0) return dict->u.d.vals[i];
    }
    return NULL;
}

static const char *name_of(Val *v) {
    if (!v || v->t != V_NAME) return NULL;
    return (const char *)v->u.s.p;
}

static int name_eq(Val *v, const char *s) {
    if (!v || v->t != V_NAME) return 0;
    size_t n = strlen(s);
    return v->u.s.n == n && memcmp(v->u.s.p, s, n) == 0;
}

static int64_t as_int(Val *v, int64_t dflt) {
    if (!v) return dflt;
    if (v->t == V_INT) return v->u.i;
    if (v->t == V_REAL) return (int64_t)v->u.r;
    return dflt;
}

static double as_real(Val *v, double dflt) {
    if (!v) return dflt;
    if (v->t == V_REAL) return v->u.r;
    if (v->t == V_INT) return (double)v->u.i;
    return dflt;
}

static Val *deref(Doc *d, Val *v) {
    int guard = 0;
    while (v && v->t == V_REF && guard++ < 16) v = doc_get(d, v->u.ref.num);
    return v;
}

/* ------------------------------------------------------------- zlib inflate */

static uint8_t *zlib_inflate_all(const uint8_t *src, size_t slen, size_t *outlen) {
    /* opt 2: keep one inflate state alive and inflateReset() it per stream instead of
     * inflateInit/inflateEnd per stream (saves the per-call window alloc/free;
     * ecma816 has 5084 streams, mostly tiny ToUnicode CMaps). measured: see FIXES.md */
    static z_stream strm;
    static int strm_ready = 0;
    if (!strm_ready) {
        memset(&strm, 0, sizeof(strm));
        if (inflateInit(&strm) != Z_OK) return NULL;
        strm_ready = 1;
    } else if (inflateReset(&strm) != Z_OK) {
        return NULL;
    }
    size_t cap = slen * 3 + 1024;
    uint8_t *out = (uint8_t *)malloc(cap);
    if (!out) return NULL; /* shared state stays valid; next call inflates again */
    strm.next_in = (Bytef *)src;
    strm.avail_in = (uInt)slen;
    size_t produced = 0;
    int ok = 0;
    for (;;) {
        if (produced == cap) {
            cap *= 2;
            uint8_t *np = (uint8_t *)realloc(out, cap);
            if (!np) break;
            out = np;
        }
        strm.next_out = out + produced;
        size_t room = cap - produced;
        if (room > 0x40000000u) room = 0x40000000u;
        strm.avail_out = (uInt)room;
        int r = inflate(&strm, Z_NO_FLUSH);
        produced = cap - strm.avail_out;
        if (r == Z_STREAM_END) {
            ok = 1;
            break;
        }
        if (r == Z_OK) {
            if (strm.avail_in == 0 && strm.avail_out != 0) break;
            continue;
        }
        break;
    }
    /* state is reused; no inflateEnd here */
    if (!ok) {
        free(out);
        return NULL;
    }
    *outlen = produced;
    return out;
}

/* PNG predictor undo (Predictor 10..15). */
static uint8_t *png_predictor(const uint8_t *src, size_t slen, int predictor, int columns, int colors,
                              int bpc, size_t *outlen) {
    int bpp = (colors * bpc + 7) / 8;
    if (bpp < 1) bpp = 1;
    size_t rowlen = (size_t)((columns * colors * bpc + 7) / 8);
    if (rowlen == 0) return NULL;
    size_t rows = slen / (rowlen + 1);
    if (rows == 0) return NULL;
    uint8_t *out = (uint8_t *)malloc(rows * rowlen + 1);
    if (!out) return NULL;
    for (size_t r = 0; r < rows; r++) {
        const uint8_t *row = src + r * (rowlen + 1);
        uint8_t ft = row[0];
        const uint8_t *in = row + 1;
        uint8_t *o = out + r * rowlen;
        const uint8_t *prev = r ? out + (r - 1) * rowlen : NULL;
        for (size_t i = 0; i < rowlen; i++) {
            int a = i >= (size_t)bpp ? o[i - bpp] : 0;
            int b = prev ? prev[i] : 0;
            int c = (prev && i >= (size_t)bpp) ? prev[i - bpp] : 0;
            int x = in[i];
            switch (ft) {
                case 0: o[i] = (uint8_t)x; break;
                case 1: o[i] = (uint8_t)(x + a); break;
                case 2: o[i] = (uint8_t)(x + b); break;
                case 3: o[i] = (uint8_t)(x + ((a + b) >> 1)); break;
                case 4: {
                    int p = a + b - c;
                    int pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
                    int pr = (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
                    o[i] = (uint8_t)(x + pr);
                    break;
                }
                default: o[i] = (uint8_t)x; break;
            }
        }
    }
    *outlen = rows * rowlen;
    return out;
}

static uint8_t *ascii_hex_decode(const uint8_t *src, size_t slen, size_t *outlen) {
    uint8_t *out = (uint8_t *)malloc(slen / 2 + 1);
    if (!out) return NULL;
    size_t n = 0;
    int hi = -1;
    for (size_t i = 0; i < slen; i++) {
        uint8_t c = src[i];
        if (c == '>') break;
        int h = hexval(c);
        if (h < 0) continue;
        if (hi < 0)
            hi = h;
        else {
            out[n++] = (uint8_t)((hi << 4) | h);
            hi = -1;
        }
    }
    if (hi >= 0) out[n++] = (uint8_t)(hi << 4);
    *outlen = n;
    return out;
}

/* Apply one filter by name to a malloc'ed buffer (returns new buffer). */
static uint8_t *apply_filter(const char *fname, const uint8_t *src, size_t slen, size_t *outlen, Val *parms,
                             int *recognized) {
    *recognized = 1;
    if (strcmp(fname, "FlateDecode") == 0 || strcmp(fname, "Fl") == 0) {
        size_t dl = 0;
        uint8_t *dec = zlib_inflate_all(src, slen, &dl);
        if (!dec) return NULL;
        if (parms && parms->t == V_DICT) {
            int pred = (int)as_int(dict_get(parms, "Predictor"), 1);
            if (pred >= 10) {
                int cols = (int)as_int(dict_get(parms, "Columns"), 1);
                int colors = (int)as_int(dict_get(parms, "Colors"), 1);
                int bpc = (int)as_int(dict_get(parms, "BitsPerComponent"), 8);
                size_t pl = 0;
                uint8_t *pd = png_predictor(dec, dl, pred, cols, colors, bpc, &pl);
                free(dec);
                if (!pd) return NULL;
                *outlen = pl;
                return pd;
            }
        }
        *outlen = dl;
        return dec;
    }
    if (strcmp(fname, "ASCIIHexDecode") == 0 || strcmp(fname, "AHx") == 0) {
        size_t nl = 0;
        uint8_t *dec = ascii_hex_decode(src, slen, &nl);
        *outlen = nl;
        return dec;
    }
    if (strcmp(fname, "ASCII85Decode") == 0 || strcmp(fname, "A85") == 0) {
        Buf out = {0};
        uint32_t tuple = 0;
        int count = 0;
        for (size_t i = 0; i < slen; i++) {
            uint8_t c = src[i];
            if (c == '~') break;
            if (is_ws(c)) continue;
            if (c == 'z' && count == 0) {
                for (int k = 0; k < 4; k++) buf_put(&out, 0);
                continue;
            }
            if (c < '!' || c > 'u') continue;
            tuple = tuple * 85 + (uint32_t)(c - '!');
            if (++count == 5) {
                buf_put(&out, (uint8_t)(tuple >> 24));
                buf_put(&out, (uint8_t)(tuple >> 16));
                buf_put(&out, (uint8_t)(tuple >> 8));
                buf_put(&out, (uint8_t)tuple);
                tuple = 0;
                count = 0;
            }
        }
        if (count > 1) {
            for (int k = count; k < 5; k++) tuple = tuple * 85 + 84;
            for (int k = 0; k < count - 1; k++) buf_put(&out, (uint8_t)(tuple >> (24 - 8 * k)));
        }
        uint8_t *p = out.p;
        *outlen = out.len;
        return p;
    }
    *recognized = 0;
    return NULL;
}

/* ------------------------------------------------------------ encryption */

static const uint8_t crypt_padding[32] = {
    0x28, 0xbf, 0x4e, 0x5e, 0x4e, 0x75, 0x8a, 0x41,
    0x64, 0x00, 0x4e, 0x56, 0xff, 0xfa, 0x01, 0x08,
    0x2e, 0x2e, 0x00, 0xb6, 0xd0, 0x68, 0x3e, 0x80,
    0x2f, 0x0c, 0xa9, 0xfe, 0x64, 0x53, 0x69, 0x7a
};

static void crypt_md5(const uint8_t *data, size_t len, uint8_t out[16]) {
    fz_md5 st;
    fz_md5_init(&st);
    fz_md5_update(&st, data, len);
    fz_md5_final(&st, out);
}

/* Crypt filter mode for streams ("StmF") or strings ("StrF"): 1 = RC4, 2 = AES-128. */
static int crypt_cfm_of(Doc *d, Val *enc, const char *which) {
    Val *cf = deref(d, dict_get(enc, "CF"));
    Val *e = NULL;
    if (cf && cf->t == V_DICT) {
        const char *pick = name_of(deref(d, dict_get(enc, which)));
        if (pick) {
            char nm[64];
            size_t n = strlen(pick);
            if (n < sizeof(nm)) {
                memcpy(nm, pick, n);
                nm[n] = 0;
                e = dict_get(cf, nm);
            }
        }
        if (!e) e = dict_get(cf, "StdCF");
        if (!e) e = dict_get(cf, "Default");
    }
    if (!e) return 1;
    e = deref(d, e);
    if (name_eq(dict_get(e, "CFM"), "AESV2")) return 2;
    return 1;
}

/* Load the /Encrypt dict and compute the file key (PDF 1.7 Algorithm 2, empty user password). */
static void crypt_init(Doc *d) {
    memset(&d->crypt, 0, sizeof(d->crypt));
    d->crypt.enc_obj = -1;
    d->crypt.meta_obj = -1;
    if (!d->trailer || d->trailer->t != V_DICT) return;
    Val *eref = dict_get(d->trailer, "Encrypt");
    Val *enc = deref(d, eref);
    if (!enc || enc->t != V_DICT) return;
    if (!name_eq(deref(d, dict_get(enc, "Filter")), "Standard")) return;
    int v = (int)as_int(deref(d, dict_get(enc, "V")), 0);
    int r = (int)as_int(deref(d, dict_get(enc, "R")), 0);
    if ((v != 1 && v != 2 && v != 4) || r < 2) return; /* V5/V6 (AES-256) unsupported */
    int len = (int)as_int(deref(d, dict_get(enc, "Length")), v == 1 ? 40 : 128);
    Val *ov = deref(d, dict_get(enc, "O"));
    if (!ov || ov->t != V_STR || ov->u.s.n < 32) return;
    Val *idv = dict_get(d->trailer, "ID");
    if (!idv || idv->t != V_ARR || idv->u.a.n < 1) return;
    Val *id0 = deref(d, idv->u.a.items[0]);
    if (!id0 || id0->t != V_STR) return;
    int n = len / 8;
    if (n < 5) n = 5;
    if (n > 16) n = 16;
    Val *emv = dict_get(enc, "EncryptMetadata");
    int em = 1;
    if (emv && emv->t == V_BOOL) em = emv->u.b;
    d->crypt.ver = v;
    d->crypt.keylen = n;
    d->crypt.stm_cfm = crypt_cfm_of(d, enc, "StmF");
    d->crypt.str_cfm = crypt_cfm_of(d, enc, "StrF");
    if (eref && eref->t == V_REF) d->crypt.enc_obj = eref->u.ref.num;
    uint8_t buf[32], h[16];
    memcpy(buf, crypt_padding, 32);
    uint32_t p = (uint32_t)(int32_t)as_int(deref(d, dict_get(enc, "P")), 0);
    fz_md5 st;
    fz_md5_init(&st);
    fz_md5_update(&st, buf, 32);
    fz_md5_update(&st, ov->u.s.p, 32);
    buf[0] = (uint8_t)(p & 0xff);
    buf[1] = (uint8_t)((p >> 8) & 0xff);
    buf[2] = (uint8_t)((p >> 16) & 0xff);
    buf[3] = (uint8_t)((p >> 24) & 0xff);
    fz_md5_update(&st, buf, 4);
    fz_md5_update(&st, id0->u.s.p, id0->u.s.n);
    if (r >= 4 && !em) {
        buf[0] = buf[1] = buf[2] = buf[3] = 0xff;
        fz_md5_update(&st, buf, 4);
    }
    fz_md5_final(&st, h);
    if (r >= 3) {
        for (int i = 0; i < 50; i++) crypt_md5(h, (size_t)n, h);
    }
    memcpy(d->crypt.file_key, h, (size_t)n);
    d->crypt.on = 1;
    if (!em) {
        Val *root = deref(d, dict_get(d->trailer, "Root"));
        Val *mv = root ? dict_get(root, "Metadata") : NULL;
        if (mv && mv->t == V_REF) d->crypt.meta_obj = mv->u.ref.num;
    }
}

/* Algorithm 1: per-object encryption key. Returns the key length in bytes. */
static int crypt_obj_key(Doc *d, int num, int gen, int cfm, uint8_t out[16]) {
    int n = d->crypt.keylen;
    if (d->crypt.ver == 1) {
        memcpy(out, d->crypt.file_key, (size_t)n);
        return n;
    }
    uint8_t msg[25], h[16];
    memcpy(msg, d->crypt.file_key, (size_t)n);
    msg[n] = (uint8_t)(num & 0xff);
    msg[n + 1] = (uint8_t)((num >> 8) & 0xff);
    msg[n + 2] = (uint8_t)((num >> 16) & 0xff);
    msg[n + 3] = (uint8_t)(gen & 0xff);
    msg[n + 4] = (uint8_t)((gen >> 8) & 0xff);
    size_t m = (size_t)n + 5;
    if (cfm == 2) {
        memcpy(msg + m, "sAlT", 4);
        m += 4;
    }
    crypt_md5(msg, m, h);
    int kl = n + 5;
    if (kl > 16) kl = 16;
    memcpy(out, h, (size_t)kl);
    return kl;
}

/* Decrypt a mutable buffer in place. Returns 1 on success and sets *outlen. */
static int crypt_decrypt_buf(Doc *d, int num, int gen, int cfm, uint8_t *data, size_t len, size_t *outlen) {
    uint8_t key[16];
    int kl = crypt_obj_key(d, num, gen, cfm, key);
    if (cfm == 2) {
        if (len < 32 || ((len - 16) % 16) != 0) return 0;
        fz_aes aes;
        if (fz_aes_setkey_dec(&aes, key, kl * 8)) return 0;
        uint8_t iv[16];
        memcpy(iv, data, 16);
        fz_aes_crypt_cbc(&aes, FZ_AES_DECRYPT, len - 16, iv, data + 16, data + 16);
        uint8_t pad = data[len - 1];
        if (pad < 1 || pad > 16 || (size_t)pad > len - 16) return 0;
        *outlen = len - 16 - (size_t)pad;
        memmove(data, data + 16, *outlen); /* drop the 16-byte IV prefix */
        return 1;
    }
    fz_arc4 arc4;
    fz_arc4_init(&arc4, key, (size_t)kl);
    fz_arc4_encrypt(&arc4, data, data, len);
    *outlen = len;
    return 1;
}

/* Decode a stream value (malloc'd result, caller frees). NULL on failure. */
static uint8_t *decode_stream(Doc *d, Val *stream, size_t *outlen) {
    if (!stream || stream->t != V_STREAM) return NULL;
    if (PROF_ON()) C_decode++;
    Val *dict = stream->u.st.dict;
    Val *filt = deref(d, dict_get(dict, "Filter"));
    Val *parms = deref(d, dict_get(dict, "DecodeParms"));
    uint8_t *data = (uint8_t *)malloc(stream->u.st.len + 1);
    if (!data) return NULL;
    memcpy(data, d->buf + stream->u.st.off, stream->u.st.len);
    size_t len = stream->u.st.len;
    if (d->crypt.on && stream->u.st.num >= 0 && stream->u.st.num != d->crypt.enc_obj &&
        stream->u.st.num != d->crypt.meta_obj && !name_eq(dict_get(dict, "Type"), "XRef")) {
        size_t nl = 0;
        if (!crypt_decrypt_buf(d, stream->u.st.num, stream->u.st.gen, d->crypt.stm_cfm, data, len, &nl)) {
            free(data);
            return NULL;
        }
        len = nl;
    }
    if (!filt) {
        *outlen = len;
        return data;
    }
    if (filt->t == V_NAME) {
        int rec = 0;
        uint8_t *r = apply_filter(name_of(filt), data, len, &len, parms, &rec);
        free(data);
        if (!rec) return NULL;
        if (!r) return NULL;
        *outlen = len;
        return r;
    }
    if (filt->t == V_ARR) {
        for (int i = 0; i < filt->u.a.n; i++) {
            Val *f = deref(d, filt->u.a.items[i]);
            const char *fn = name_of(f);
            if (!fn) {
                free(data);
                return NULL;
            }
            Val *pi = NULL;
            if (parms && parms->t == V_ARR && i < parms->u.a.n) pi = deref(d, parms->u.a.items[i]);
            else if (parms && parms->t == V_DICT) pi = parms;
            int rec = 0;
            uint8_t *r = apply_filter(fn, data, len, &len, pi, &rec);
            free(data);
            if (!rec || !r) return NULL;
            data = r;
        }
        *outlen = len;
        return data;
    }
    free(data);
    return NULL;
}

/* -------------------------------------------------------------- objects */

static Val *parse_obj_at(Doc *d, size_t off) {
    size_t pos = off;
    skip_ws(d, &pos);
    int64_t num, gen;
    double r, gr;
    int is_real, g_real;
    if (!read_number_token(d, &pos, &num, &r, &is_real) || is_real) return NULL;
    skip_ws(d, &pos);
    if (!read_number_token(d, &pos, &gen, &gr, &g_real) || g_real) return NULL;
    skip_ws(d, &pos);
    if (!token_is(d->buf, d->len, pos, "obj")) return NULL;
    pos += 3;
    Val *v = parse_val(d, &pos, 0);
    if (!v) return NULL;
    if (v->t == V_DICT) {
        size_t p2 = pos;
        skip_ws(d, &p2);
        if (token_is(d->buf, d->len, p2, "stream")) {
            p2 += 6;
            if (p2 < d->len && d->buf[p2] == '\r') {
                p2++;
                if (p2 < d->len && d->buf[p2] == '\n') p2++;
            } else if (p2 < d->len && d->buf[p2] == '\n') {
                p2++;
            }
            size_t start = p2;
            Val *lv = dict_get(v, "Length");
            int64_t slen = -1;
            if (lv && lv->t == V_INT) slen = lv->u.i;
            if (slen < 0 || start + (size_t)slen > d->len) {
                const uint8_t *p = d->buf + start;
                size_t left = d->len - start;
                const uint8_t *end = NULL;
                while (left >= 9) {
                    const uint8_t *hit = (const uint8_t *)memchr(p, 'e', left - 8);
                    if (!hit) break;
                    if (memcmp(hit, "endstream", 9) == 0) {
                        end = hit;
                        break;
                    }
                    left -= (size_t)(hit - p) + 1;
                    p = hit + 1;
                }
                if (!end) return NULL;
                slen = (int64_t)(end - (d->buf + start));
                while (slen > 0 && (d->buf[start + slen - 1] == '\n' || d->buf[start + slen - 1] == '\r')) slen--;
            }
            Val *sv = new_val(d, V_STREAM);
            sv->u.st.dict = v;
            sv->u.st.num = (int)num;
            sv->u.st.gen = (int)gen;
            sv->u.st.off = start;
            sv->u.st.len = (size_t)slen;
            return sv;
        }
    }
    return v;
}

/* --------------------------------------------------------------- xref */

static void xref_ensure(Doc *d, int num) {
    if (num < d->xref_n) return;
    int nn = d->xref_n ? d->xref_n : 64;
    while (nn <= num) nn *= 2;
    XEntry *ne = (XEntry *)realloc(d->xref, sizeof(XEntry) * nn);
    if (!ne) abort();
    for (int i = d->xref_n; i < nn; i++) ne[i].type = -1;
    d->xref = ne;
    d->xref_n = nn;
}

static void xref_set(Doc *d, int num, int type, int64_t a, int b) {
    if (num < 0) return;
    xref_ensure(d, num);
    if (d->xref[num].type != -1) return; /* newest wins */
    d->xref[num].type = type;
    d->xref[num].a = a;
    d->xref[num].b = b;
}

static void trailer_merge(Doc *d, Val *tr) {
    if (!d->trailer) {
        d->trailer = tr;
        return;
    }
    /* fill missing keys in existing trailer */
    for (int i = 0; i < tr->u.d.n; i++) {
        Val *k = tr->u.d.keys[i];
        int found = 0;
        for (int j = 0; j < d->trailer->u.d.n; j++)
            if (d->trailer->u.d.keys[j]->u.s.n == k->u.s.n &&
                memcmp(d->trailer->u.d.keys[j]->u.s.p, k->u.s.p, k->u.s.n) == 0) {
                found = 1;
                break;
            }
        if (!found) {
            /* append (allocate new arrays in arena) */
            int n = d->trailer->u.d.n;
            Val **nk = (Val **)arena_alloc(&d->arena, sizeof(Val *) * (n + 1));
            Val **nv = (Val **)arena_alloc(&d->arena, sizeof(Val *) * (n + 1));
            memcpy(nk, d->trailer->u.d.keys, sizeof(Val *) * n);
            memcpy(nv, d->trailer->u.d.vals, sizeof(Val *) * n);
            nk[n] = k;
            nv[n] = tr->u.d.vals[i];
            d->trailer->u.d.keys = nk;
            d->trailer->u.d.vals = nv;
            d->trailer->u.d.n = n + 1;
        }
    }
}

static int load_xref_section(Doc *d, size_t off, int depth);

static int load_xref_stream(Doc *d, size_t off, int depth) {
    Val *st = parse_obj_at(d, off);
    if (!st || st->t != V_STREAM) return 0;
    Val *dict = st->u.st.dict;
    if (!name_eq(dict_get(dict, "Type"), "XRef") && !dict_get(dict, "W")) return 0;
    size_t dl = 0;
    uint8_t *data = decode_stream(d, st, &dl);
    if (!data) return 0;
    Val *w = dict_get(dict, "W");
    if (!w || w->t != V_ARR || w->u.a.n < 3) {
        free(data);
        return 0;
    }
    int w0 = (int)as_int(deref(d, w->u.a.items[0]), 1);
    int w1 = (int)as_int(deref(d, w->u.a.items[1]), 0);
    int w2 = (int)as_int(deref(d, w->u.a.items[2]), 0);
    int width = w0 + w1 + w2;
    if (width <= 0) {
        free(data);
        return 0;
    }
    Val *sizev = dict_get(dict, "Size");
    int size = (int)as_int(deref(d, sizev), 0);
    Val *idx = dict_get(dict, "Index");
    Val *idxarr[64];
    int nidx = 0;
    if (idx && idx->t == V_ARR) {
        for (int i = 0; i < idx->u.a.n && nidx < 64; i++) idxarr[nidx++] = idx->u.a.items[i];
    } else {
        /* single range [0 Size] represented by two pseudo items below */
    }
    size_t pos = 0;
    int first = 1;
    int start = 0, count = size;
    for (int seg = 0;; seg++) {
        if (idx && idx->t == V_ARR) {
            if (seg * 2 + 1 >= nidx) break;
            start = (int)as_int(deref(d, idx->u.a.items[seg * 2]), 0);
            count = (int)as_int(deref(d, idx->u.a.items[seg * 2 + 1]), 0);
        } else if (!first) {
            break;
        }
        first = 0;
        for (int k = 0; k < count; k++) {
            if (pos + (size_t)width > dl) break;
            uint64_t f[3] = {0, 0, 0};
            int widths[3] = {w0, w1, w2};
            for (int q = 0; q < 3; q++) {
                uint64_t v = 0;
                for (int b = 0; b < widths[q]; b++) v = (v << 8) | data[pos++];
                f[q] = v;
            }
            int type = w0 ? (int)f[0] : 1;
            int objnum = start + k;
            if (type == 0)
                xref_set(d, objnum, 0, 0, 0);
            else if (type == 1)
                xref_set(d, objnum, 1, (int64_t)f[1], (int)f[2]);
            else if (type == 2)
                xref_set(d, objnum, 2, (int64_t)f[1], (int)f[2]);
        }
    }
    free(data);
    trailer_merge(d, dict);
    Val *prev = dict_get(dict, "Prev");
    if (prev && prev->t == V_INT && depth < 32) load_xref_section(d, (size_t)prev->u.i, depth + 1);
    return 1;
}

static int load_xref_section(Doc *d, size_t off, int depth) {
    if (off >= d->len || depth > 32) return 0;
    size_t pos = off;
    skip_ws(d, &pos);
    if (token_is(d->buf, d->len, pos, "xref")) {
        pos += 4;
        for (;;) {
            skip_ws(d, &pos);
            if (token_is(d->buf, d->len, pos, "trailer")) {
                pos += 7;
                break;
            }
            if (pos >= d->len) return 0;
            int64_t start, count;
            double r1, r2;
            int ir1, ir2;
            if (!read_number_token(d, &pos, &start, &r1, &ir1) || ir1) return 0;
            skip_ws(d, &pos);
            if (!read_number_token(d, &pos, &count, &r2, &ir2) || ir2) return 0;
            for (int64_t k = 0; k < count; k++) {
                skip_ws(d, &pos);
                int64_t o, g;
                double ro, rg;
                int iro, irg;
                if (!read_number_token(d, &pos, &o, &ro, &iro)) return 0;
                skip_ws(d, &pos);
                if (!read_number_token(d, &pos, &g, &rg, &irg)) return 0;
                skip_ws(d, &pos);
                char flag = pos < d->len ? (char)d->buf[pos] : 0;
                if (flag) pos++;
                int objnum = (int)(start + k);
                if (flag == 'n')
                    xref_set(d, objnum, 1, o, (int)g);
                else
                    xref_set(d, objnum, 0, 0, 0);
            }
        }
        Val *tr = parse_val(d, &pos, 0);
        if (!tr || tr->t != V_DICT) return 0;
        trailer_merge(d, tr);
        Val *xstm = dict_get(tr, "XRefStm");
        if (xstm && xstm->t == V_INT) load_xref_stream(d, (size_t)xstm->u.i, depth + 1);
        Val *prev = dict_get(tr, "Prev");
        if (prev && prev->t == V_INT) load_xref_section(d, (size_t)prev->u.i, depth + 1);
        return 1;
    }
    return load_xref_stream(d, off, depth);
}

static void xref_fallback_scan(Doc *d) {
    const uint8_t *b = d->buf;
    size_t n = d->len;
    /* opt 1: memchr ('o') instead of a byte-at-a-time loop; same hits, same order.
     * measured: bench108 xref 6.2->1.6 ms, com5a3203 12.9->2.9 ms, ecma816 2.5->1.0 ms */
    size_t i = 0;
    while (i + 3 <= n) {
        const uint8_t *o = (const uint8_t *)memchr(b + i, 'o', n - i - 2);
        if (!o) break;
        i = (size_t)(o - b);
        if (b[i + 1] != 'b' || b[i + 2] != 'j') {
            i++;
            continue;
        }
        /* scan backwards for "num gen" */
        if (i > 0 && !is_ws(b[i - 1])) {
            i++;
            continue;
        }
        if (i + 3 < n && !is_ws(b[i + 3]) && !is_delim(b[i + 3])) {
            i++;
            continue;
        }
        size_t k = i;
        while (k > 0 && is_ws(b[k - 1])) k--;
        /* gen digits */
        size_t ge = k;
        while (k > 0 && b[k - 1] >= '0' && b[k - 1] <= '9') k--;
        if (k == ge) {
            i++;
            continue;
        }
        while (k > 0 && is_ws(b[k - 1])) k--;
        size_t ne = k;
        while (k > 0 && b[k - 1] >= '0' && b[k - 1] <= '9') k--;
        if (k == ne) {
            i++;
            continue;
        }
        int num = 0;
        for (size_t q = k; q < ne; q++) num = num * 10 + (b[q] - '0');
        if (num >= 0 && num < 10000000) {
            /* only fill gaps */
            xref_ensure(d, num);
            if (d->xref[num].type == -1) {
                d->xref[num].type = 1;
                d->xref[num].a = (int64_t)k;
                d->xref[num].b = 0;
            }
        }
        i += 3; /* original code did i += 2 inside the loop body plus the loop increment */
    }
}

/* -------------------------------------------------------------- doc_get */


typedef struct {
    int stmnum;
    int n;
    int *nums;
    Val **vals;
} OstmEntry;

static OstmEntry *g_ostm;
static int g_ostm_n = 0;
static int g_ostm_cap = 0;

static void ostm_free_all(void) {
    for (int i = 0; i < g_ostm_n; i++) {
        free(g_ostm[i].nums);
        free(g_ostm[i].vals);
    }
    free(g_ostm);
    g_ostm = NULL;
    g_ostm_n = 0;
    g_ostm_cap = 0;
}

static OstmEntry *ostm_load(Doc *d, int stmnum) {
    for (int i = 0; i < g_ostm_n; i++)
        if (g_ostm[i].stmnum == stmnum) return &g_ostm[i];
    double t_ostm0 = PROF_ON() ? prof_ms() : 0;
    if (g_ostm_n == g_ostm_cap) {
        int nn = g_ostm_cap ? g_ostm_cap * 2 : 64;
        OstmEntry *ne = (OstmEntry *)realloc(g_ostm, sizeof(OstmEntry) * (size_t)nn);
        if (!ne) abort();
        g_ostm = ne;
        g_ostm_cap = nn;
    }
    OstmEntry *e = &g_ostm[g_ostm_n++];
    e->stmnum = stmnum;
    e->n = 0;
    e->nums = NULL;
    e->vals = NULL;
    if (stmnum < 0 || stmnum >= d->xref_n || d->xref[stmnum].type != 1) return e;
    Val *st = parse_obj_at(d, (size_t)d->xref[stmnum].a);
    if (!st || st->t != V_STREAM) return e;
    Val *dict = st->u.st.dict;
    int N = (int)as_int(deref(d, dict_get(dict, "N")), 0);
    int First = (int)as_int(deref(d, dict_get(dict, "First")), 0);
    if (N <= 0) return e;
    size_t dl = 0;
    uint8_t *data = decode_stream(d, st, &dl);
    if (!data) return e;
    e->nums = (int *)malloc(sizeof(int) * N);
    e->vals = (Val **)calloc((size_t)N, sizeof(Val *));
    size_t p = 0;
    int count = 0;
    for (int i = 0; i < N; i++) {
        while (p < dl && is_ws(data[p])) p++;
        int v = 0;
        while (p < dl && data[p] >= '0' && data[p] <= '9') v = v * 10 + (data[p++] - '0');
        while (p < dl && is_ws(data[p])) p++;
        int off = 0;
        while (p < dl && data[p] >= '0' && data[p] <= '9') off = off * 10 + (data[p++] - '0');
        e->nums[count] = v;
        size_t op = (size_t)First + (size_t)off;
        Val *val = NULL;
        if (op < dl) {
            /* parse directly from data buffer; copies go into doc arena */
            Doc sub = *d;
            sub.buf = data;
            sub.len = dl;
            size_t q = op;
            val = parse_val(&sub, &q, 0);
        }
        e->vals[count] = val;
        count++;
    }
    e->n = count;
    free(data);
    if (PROF_ON()) P_ostm += prof_ms() - t_ostm0;
    return e;
}

static Val *doc_get(Doc *d, int num) {
    if (num < 0 || num >= d->xref_n) return NULL;
    if (num < d->cache_n && d->cache[num]) return d->cache[num];
    int type = d->xref[num].type;
    if (type == 1) {
        Val *v = parse_obj_at(d, (size_t)d->xref[num].a);
        if (v && v->t == V_STR && d->crypt.on && num != d->crypt.enc_obj && num != d->crypt.meta_obj) {
            size_t nl = 0;
            if (!crypt_decrypt_buf(d, num, d->xref[num].b, d->crypt.str_cfm,
                                   (uint8_t *)v->u.s.p, v->u.s.n, &nl))
                v->u.s.n = 0;
            else
                v->u.s.n = (uint32_t)nl;
        }
        if (num >= d->cache_n) {
            int nn = d->cache_n ? d->cache_n : 64;
            while (nn <= num) nn *= 2;
            d->cache = (Val **)realloc(d->cache, sizeof(Val *) * nn);
            for (int i = d->cache_n; i < nn; i++) d->cache[i] = NULL;
            d->cache_n = nn;
        }
        d->cache[num] = v;
        return v;
    }
    if (type == 2) {
        OstmEntry *e = ostm_load(d, (int)d->xref[num].a);
        if (!e) return NULL;
        if (num >= d->cache_n) {
            int nn = d->cache_n ? d->cache_n : 64;
            while (nn <= num) nn *= 2;
            d->cache = (Val **)realloc(d->cache, sizeof(Val *) * nn);
            for (int i = d->cache_n; i < nn; i++) d->cache[i] = NULL;
            d->cache_n = nn;
        }
        for (int i = 0; i < e->n; i++) {
            if (e->nums[i] == num) {
                d->cache[num] = e->vals[i];
                return e->vals[i];
            }
        }
        int idx = d->xref[num].b;
        if (idx >= 0 && idx < e->n) {
            d->cache[num] = e->vals[idx];
            return e->vals[idx];
        }
    }
    return NULL;
}

/* --------------------------------------------------------------- fonts */

typedef struct {
    uint8_t out[8];
    uint8_t outlen;
} CMapOut;

typedef struct {
    uint32_t code;
    CMapOut o;
} CMapSingle;

static int cmp_single(const void *a, const void *b) {
    uint32_t x = ((const CMapSingle *)a)->code, y = ((const CMapSingle *)b)->code;
    return x < y ? -1 : x > y ? 1 : 0;
}

static int utf16be_to_utf8(const uint8_t *b, int n, uint8_t out[8]) {
    int w = 0;
    int i = 0;
    while (i + 1 < n) {
        uint32_t cp = ((uint32_t)b[i] << 8) | b[i + 1];
        i += 2;
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < n) {
            uint32_t lo = ((uint32_t)b[i] << 8) | b[i + 1];
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                i += 2;
            }
        }
        if (cp == 0) continue;
        if (cp == 0xFFFD) {
            /* Preserve word boundaries when a font mapping fails. */
            if (w < 8) out[w++] = ' ';
            continue;
        }
        uint8_t tmp[4];
        int k = utf8_encode(cp, tmp);
        if (w + k > 8) break;
        memcpy(out + w, tmp, (size_t)k);
        w += k;
    }
    return w;
}

/* Parse a UTF-16BE hex code token into a codepoint if single code unit/pair */
static int hex_to_cp(const uint8_t *hexbytes, int n, uint32_t *cp) {
    if (n == 2) {
        *cp = ((uint32_t)hexbytes[0] << 8) | hexbytes[1];
        return 1;
    }
    if (n == 4) {
        uint32_t hi = ((uint32_t)hexbytes[0] << 8) | hexbytes[1];
        uint32_t lo = ((uint32_t)hexbytes[2] << 8) | hexbytes[3];
        if (hi >= 0xD800 && hi <= 0xDBFF && lo >= 0xDC00 && lo <= 0xDFFF) {
            *cp = 0x10000 + ((hi - 0xD800) << 10) + (lo - 0xDC00);
            return 1;
        }
    }
    return 0;
}

/* Scanner for CMap streams */
typedef struct {
    const uint8_t *p;
    size_t n, i;
} CScan;

static void cs_skip(CScan *s) {
    while (s->i < s->n) {
        uint8_t c = s->p[s->i];
        if (is_ws(c))
            s->i++;
        else if (c == '%') {
            while (s->i < s->n && s->p[s->i] != '\n') s->i++;
        } else
            break;
    }
}

/* next token: returns type 1=hexstring, 2=word, 3=number, 4=[ , 5=] ; hex bytes in hexb */
static int cs_next(CScan *s, uint8_t *hexb, int *hexlen, char *word, int *numv) {
    cs_skip(s);
    if (s->i >= s->n) return 0;
    uint8_t c = s->p[s->i];
    if (c == '<') {
        s->i++;
        int n = 0;
        int hi = -1;
        while (s->i < s->n && s->p[s->i] != '>') {
            int h = hexval(s->p[s->i++]);
            if (h < 0) continue;
            if (hi < 0)
                hi = h;
            else {
                if (n < 16) hexb[n++] = (uint8_t)((hi << 4) | h);
                hi = -1;
            }
        }
        if (s->i < s->n) s->i++;
        if (hi >= 0 && n < 16) hexb[n++] = (uint8_t)(hi << 4);
        *hexlen = n;
        return 1;
    }
    if (c == '[') {
        s->i++;
        return 4;
    }
    if (c == ']') {
        s->i++;
        return 5;
    }
    if (c >= '0' && c <= '9') {
        int v = 0;
        while (s->i < s->n && s->p[s->i] >= '0' && s->p[s->i] <= '9') v = v * 10 + (s->p[s->i++] - '0');
        *numv = v;
        return 3;
    }
    int w = 0;
    while (s->i < s->n && !is_ws(s->p[s->i]) && !is_delim(s->p[s->i])) {
        if (w < 31) word[w++] = (char)s->p[s->i];
        s->i++;
    }
    if (w == 0 && s->i < s->n) s->i++; /* stray delimiter: always make progress */
    word[w] = 0;
    return 2;
}

typedef struct {
    uint32_t lo, hi;
    CMapOut base;
    uint32_t base_cp;
    int incr;
} CMapRange2;

typedef struct {
    CMapSingle *sing;
    int nsing, capsing;
    CMapRange2 *rng;
    int nrng, caprng;
    int code_len;
} CMap2;

static void cmap2_add_single(CMap2 *c, uint32_t code, const uint8_t *out, int outlen) {
    if (c->nsing == c->capsing) {
        c->capsing = c->capsing ? c->capsing * 2 : 32;
        c->sing = (CMapSingle *)realloc(c->sing, sizeof(CMapSingle) * c->capsing);
    }
    CMapSingle *s = &c->sing[c->nsing++];
    s->code = code;
    s->o.outlen = (uint8_t)(outlen > 8 ? 8 : outlen);
    memcpy(s->o.out, out, s->o.outlen);
}

static int cmp_range2(const void *a, const void *b) {
    const CMapRange2 *x = (const CMapRange2 *)a, *y = (const CMapRange2 *)b;
    if (x->lo != y->lo) return x->lo < y->lo ? -1 : 1;
    return x->hi < y->hi ? -1 : x->hi > y->hi ? 1 : 0;
}

static CMap2 *parse_cmap2(const uint8_t *data, size_t len) {
    CMap2 *c = (CMap2 *)calloc(1, sizeof(CMap2));
    CScan s = {data, len, 0};
    uint8_t hb[16];
    int hl;
    char word[32];
    int numv;
    int mode = 0;
    uint32_t pcode = 0;
    int have_pending = 0;
    uint32_t rlo = 0, rhi = 0;
    int rstate = 0;
    for (;;) {
        int t = cs_next(&s, hb, &hl, word, &numv);
        if (!t) break;
        if (t == 2) {
            if (strcmp(word, "begincodespacerange") == 0) {
                mode = 3;
            } else if (strcmp(word, "endcodespacerange") == 0) {
                mode = 0;
            } else if (strcmp(word, "beginbfchar") == 0) {
                mode = 1;
                have_pending = 0;
            } else if (strcmp(word, "beginbfrange") == 0) {
                mode = 2;
                rstate = 0;
            } else if (strcmp(word, "endbfchar") == 0) {
                mode = 0;
                have_pending = 0;
            } else if (strcmp(word, "endbfrange") == 0) {
                mode = 0;
                rstate = 0;
            }
            continue;
        }
        if (mode == 3) {
            if (t == 1 && c->code_len == 0) c->code_len = hl;
        } else if (mode == 1) {
            if (t == 1) {
                if (!have_pending) {
                    uint32_t code = 0;
                    for (int k = 0; k < hl; k++) code = (code << 8) | hb[k];
                    pcode = code;
                    have_pending = 1;
                } else {
                    uint8_t out[8];
                    int ol = utf16be_to_utf8(hb, hl, out);
                    cmap2_add_single(c, pcode, out, ol);
                    have_pending = 0;
                }
            }
        } else if (mode == 2) {
            if (t == 1) {
                if (rstate == 0) {
                    rlo = 0;
                    for (int k = 0; k < hl; k++) rlo = (rlo << 8) | hb[k];
                    rstate = 1;
                } else if (rstate == 1) {
                    rhi = 0;
                    for (int k = 0; k < hl; k++) rhi = (rhi << 8) | hb[k];
                    rstate = 2;
                } else {
                    uint8_t out[8];
                    int ol = utf16be_to_utf8(hb, hl, out);
                    uint32_t cp = 0;
                    int single_cp = hex_to_cp(hb, hl, &cp);
                    if (c->nrng == c->caprng) {
                        c->caprng = c->caprng ? c->caprng * 2 : 16;
                        c->rng = (CMapRange2 *)realloc(c->rng, sizeof(CMapRange2) * c->caprng);
                    }
                    CMapRange2 *r = &c->rng[c->nrng++];
                    r->lo = rlo;
                    r->hi = rhi;
                    r->incr = single_cp;
                    r->base_cp = cp;
                    r->base.outlen = (uint8_t)ol;
                    memcpy(r->base.out, out, (size_t)ol);
                    rstate = 0;
                }
            } else if (t == 4) {
                uint32_t code = rlo;
                uint32_t hi = rhi;
                for (;;) {
                    int tt = cs_next(&s, hb, &hl, word, &numv);
                    if (tt != 1) break;
                    if (code <= hi) {
                        uint8_t out[8];
                        int ol = utf16be_to_utf8(hb, hl, out);
                        cmap2_add_single(c, code, out, ol);
                    }
                    code++;
                }
                rstate = 0;
            } else if (t == 5) {
                rstate = 0;
            }
        }
    }
    if (c->nsing > 1) qsort(c->sing, (size_t)c->nsing, sizeof(CMapSingle), cmp_single);
    if (c->nrng > 1) qsort(c->rng, (size_t)c->nrng, sizeof(CMapRange2), cmp_range2);
    return c;
}

static int cmap2_lookup(CMap2 *c, uint32_t code, uint8_t out[8]) {
    if (!c) return 0;
    int lo = 0, hi = c->nsing - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        uint32_t mc = c->sing[mid].code;
        if (mc == code) {
            int l = c->sing[mid].o.outlen;
            memcpy(out, c->sing[mid].o.out, (size_t)l);
            return l;
        }
        if (mc < code)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    lo = 0;
    hi = c->nrng - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        CMapRange2 *r = &c->rng[mid];
        if (code < r->lo)
            hi = mid - 1;
        else if (code > r->hi)
            lo = mid + 1;
        else {
            if (r->incr) {
                uint32_t cp = r->base_cp + (code - r->lo);
                return utf8_encode(cp, out);
            }
            memcpy(out, r->base.out, r->base.outlen);
            return r->base.outlen;
        }
    }
    return 0;
}

/* cp1252 / WinAnsi table */
static const uint16_t CP1252_HIGH[32] = {
    0x20AC, 0,      0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039,
    0x0152, 0,      0x017D, 0,      0,      0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
    0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0,      0x017E, 0x0178};

static uint32_t cp1252_to_uni(int code) {
    if (code >= 0x80 && code <= 0x9F) return CP1252_HIGH[code - 0x80];
    return (uint32_t)code;
}

/* glyph names (subset) */
typedef struct {
    const char *name;
    uint32_t cp;
} GlyphName;

static const GlyphName GLYPHS[] = {
    {"space", ' '}, {"exclam", '!'}, {"quotedbl", '"'}, {"numbersign", '#'}, {"dollar", '$'},
    {"percent", '%'}, {"ampersand", '&'}, {"quotesingle", '\''}, {"parenleft", '('}, {"parenright", ')'},
    {"asterisk", '*'}, {"plus", '+'}, {"comma", ','}, {"hyphen", '-'}, {"period", '.'}, {"slash", '/'},
    {"zero", '0'}, {"one", '1'}, {"two", '2'}, {"three", '3'}, {"four", '4'}, {"five", '5'}, {"six", '6'},
    {"seven", '7'}, {"eight", '8'}, {"nine", '9'}, {"colon", ':'}, {"semicolon", ';'}, {"less", '<'},
    {"equal", '='}, {"greater", '>'}, {"question", '?'}, {"at", '@'}, {"bracketleft", '['},
    {"backslash", '\\'}, {"bracketright", ']'}, {"asciicircum", '^'}, {"underscore", '_'}, {"grave", '`'},
    {"braceleft", '{'}, {"bar", '|'}, {"braceright", '}'}, {"asciitilde", '~'}, {"bullet", 0x2022},
    {"endash", 0x2013}, {"emdash", 0x2014}, {"quoteleft", 0x2018}, {"quoteright", 0x2019},
    {"quotedblleft", 0x201C}, {"quotedblright", 0x201D}, {"ellipsis", 0x2026}, {"degree", 0x00B0},
    {"plusminus", 0x00B1}, {"multiply", 0x00D7}, {"divide", 0x00F7}, {"mu", 0x03BC}, {"alpha", 0x03B1},
    {"beta", 0x03B2}, {"gamma", 0x03B3}, {"delta", 0x03B4}, {"epsilon", 0x03B5}, {"zeta", 0x03B6},
    {"eta", 0x03B7}, {"theta", 0x03B8}, {"lambda", 0x03BB}, {"nu", 0x03BD}, {"xi", 0x03BE},
    {"pi", 0x03C0}, {"rho", 0x03C1}, {"sigma", 0x03C3}, {"tau", 0x03C4}, {"phi", 0x03C6},
    {"chi", 0x03C7}, {"psi", 0x03C8}, {"omega", 0x03C9}, {"Delta", 0x0394}, {"Theta", 0x0398},
    {"Phi", 0x03A6}, {"Omega", 0x03A9}, {"fi", 0xFB01}, {"fl", 0xFB02}, {"ff", 0xFB00},
    {"dagger", 0x2020}, {"section", 0x00A7}, {"paragraph", 0x00B6}, {"copyright", 0x00A9},
    {"registered", 0x00AE}, {"trademark", 0x2122}, {"minus", 0x2212}, {"fraction", 0x2044},
    {"periodcentered", 0x00B7}, {"nbspace", 0x00A0}, {"arrowright", 0x2192}, {"element", 0x2208},
    {"infinity", 0x221E}, {"lessequal", 0x2264}, {"greaterequal", 0x2265}, {"notequal", 0x2260},
    {"approxequal", 0x2248}, {"summation", 0x2211}, {"integral", 0x222B}, {"radical", 0x221A},
    {"partialdiff", 0x2202}, {"gradient", 0x2207}, {"product", 0x220F}, {"dotmath", 0x22C5},
    {"quotesinglbase", 0x201A}, {"quotedblbase", 0x201E}, {"guilsinglleft", 0x2039},
    {"guilsinglright", 0x203A}, {"florin", 0x0192}, {"circumflex", 0x02C6}, {"tilde", 0x02DC},
    {"perthousand", 0x2030}, {"Scaron", 0x0160}, {"scaron", 0x0161}, {"Zcaron", 0x017D},
    {"zcaron", 0x017E}, {"OE", 0x0152}, {"oe", 0x0153}, {"Ydieresis", 0x0178},
};

static uint32_t glyph_to_uni(const uint8_t *name, size_t n) {
    if (n == 1) {
        char c = (char)name[0];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) return (uint32_t)c;
    }
    if (n >= 2 && name[0] == 'u' && n <= 7) {
        uint32_t v = 0;
        int ok = 1;
        for (size_t i = 1; i < n; i++) {
            int h = hexval(name[i]);
            if (h < 0) {
                ok = 0;
                break;
            }
            v = v * 16 + (uint32_t)h;
        }
        if (ok) return v;
    }
    for (size_t i = 0; i < sizeof(GLYPHS) / sizeof(GLYPHS[0]); i++) {
        if (strlen(GLYPHS[i].name) == n && memcmp(GLYPHS[i].name, name, n) == 0) return GLYPHS[i].cp;
    }
    return 0;
}

typedef struct {
    uint32_t lo, hi;
    double w;
} WSeg;

typedef struct {
    int is_type0;
    uint32_t simple[256];
    CMap2 *cmap;
    double *widths;
    int first_char, nwidths;
    double missing;
    WSeg *segs;
    int nsegs, capsegs;
    double dw;
} Font;

static void seg_push(Font *f, uint32_t lo, uint32_t hi, double w) {
    if (f->nsegs == f->capsegs) {
        f->capsegs = f->capsegs ? f->capsegs * 2 : 32;
        f->segs = (WSeg *)realloc(f->segs, sizeof(WSeg) * (size_t)f->capsegs);
    }
    WSeg *sg = &f->segs[f->nsegs++];
    sg->lo = lo;
    sg->hi = hi;
    sg->w = w;
}

static double font_width(const Font *f, uint32_t code) {
    if (!f) return 500;
    if (!f->is_type0) {
        if (f->widths && code >= (uint32_t)f->first_char && code < (uint32_t)(f->first_char + f->nwidths)) {
            double w = f->widths[code - (uint32_t)f->first_char];
            if (w > 0) return w;
        }
        return f->missing > 0 ? f->missing : 500;
    }
    for (int i = 0; i < f->nsegs; i++)
        if (code >= f->segs[i].lo && code <= f->segs[i].hi) return f->segs[i].w;
    return f->dw > 0 ? f->dw : 1000;
}

/* opt A: font cache. build_font is deterministic given the resolved font dict and
 * pages re-reference the same font objects, so cache Font* keyed on the font-dict
 * Val*. Fonts are read-only after build, so sharing across pages is safe. */
static Font *font_cache_get(Doc *d, Val *fd) {
    for (int i = 0; i < d->fc_n; i++)
        if (d->fc_keys[i] == fd) return (Font *)d->fc_vals[i];
    return NULL;
}
static void font_cache_put(Doc *d, Val *fd, Font *f) {
    if (d->fc_n == d->fc_cap) {
        int nn = d->fc_cap ? d->fc_cap * 2 : 32;
        d->fc_keys = (Val **)realloc(d->fc_keys, sizeof(Val *) * (size_t)nn);
        d->fc_vals = (void **)realloc(d->fc_vals, sizeof(void *) * (size_t)nn);
        d->fc_cap = nn;
    }
    d->fc_keys[d->fc_n] = fd;
    d->fc_vals[d->fc_n] = (void *)f;
    d->fc_n++;
}
static void font_cache_free(Doc *d) {
    for (int i = 0; i < d->fc_n; i++) {
        Font *f = (Font *)d->fc_vals[i];
        if (f) {
            if (f->cmap) {
                free(f->cmap->sing);
                free(f->cmap->rng);
                free(f->cmap);
            }
            free(f->widths);
            free(f->segs);
            free(f);
        }
    }
    free(d->fc_keys);
    free(d->fc_vals);
    d->fc_keys = NULL;
    d->fc_vals = NULL;
    d->fc_n = d->fc_cap = 0;
}

static Font *build_font(Doc *d, Val *fval) {
    if (PROF_ON()) C_fontbuild++;
    Val *fd = deref(d, fval);
    if (!fd || fd->t != V_DICT) return NULL;
    Font *cached = font_cache_get(d, fd);
    if (cached) return cached;
    Font *f = (Font *)calloc(1, sizeof(Font));
    f->missing = 500;
    f->dw = 1000;
    Val *sub = deref(d, dict_get(fd, "Subtype"));
    if (name_eq(sub, "Type0")) f->is_type0 = 1;
    for (int i = 0; i < 256; i++) {
        uint32_t cp = cp1252_to_uni(i);
        f->simple[i] = cp;
    }
    Val *enc = deref(d, dict_get(fd, "Encoding"));
    if (enc && enc->t == V_DICT) {
        Val *diff = deref(d, dict_get(enc, "Differences"));
        if (diff && diff->t == V_ARR) {
            int code = 0;
            for (int i = 0; i < diff->u.a.n; i++) {
                Val *it = deref(d, diff->u.a.items[i]);
                if (!it) continue;
                if (it->t == V_INT) {
                    code = (int)it->u.i;
                } else if (it->t == V_NAME) {
                    if (code >= 0 && code < 256) {
                        uint32_t cp = glyph_to_uni(it->u.s.p, it->u.s.n);
                        if (cp) f->simple[code] = cp;
                    }
                    code++;
                }
            }
        }
    }
    if (f->is_type0) {
        Val *df = deref(d, dict_get(fd, "DescendantFonts"));
        Val *cid = NULL;
        if (df && df->t == V_ARR && df->u.a.n > 0) cid = deref(d, df->u.a.items[0]);
        if (cid && cid->t == V_DICT) {
            f->dw = as_real(deref(d, dict_get(cid, "DW")), 1000);
            Val *warr = deref(d, dict_get(cid, "W"));
            if (warr && warr->t == V_ARR) {
                int i = 0;
                while (i < warr->u.a.n) {
                    Val *first = deref(d, warr->u.a.items[i]);
                    if (!first || (first->t != V_INT && first->t != V_REAL)) {
                        i++;
                        continue;
                    }
                    uint32_t c0 = (uint32_t)as_int(first, 0);
                    if (i + 1 >= warr->u.a.n) break;
                    Val *second = deref(d, warr->u.a.items[i + 1]);
                    if (second && second->t == V_ARR) {
                        for (int k = 0; k < second->u.a.n && k < 65536; k++) {
                            double w = as_real(deref(d, second->u.a.items[k]), 0);
                            if (w > 0) seg_push(f, c0 + (uint32_t)k, c0 + (uint32_t)k, w);
                        }
                        i += 2;
                    } else if (second && (second->t == V_INT || second->t == V_REAL) && i + 2 < warr->u.a.n) {
                        uint32_t c1 = (uint32_t)as_int(second, 0);
                        double w = as_real(deref(d, warr->u.a.items[i + 2]), 0);
                        if (c1 >= c0) seg_push(f, c0, c1, w > 0 ? w : 1000);
                        i += 3;
                    } else {
                        i++;
                    }
                }
            }
        }
    } else {
        Val *fc = deref(d, dict_get(fd, "FirstChar"));
        Val *wv = deref(d, dict_get(fd, "Widths"));
        if (fc && wv && wv->t == V_ARR) {
            f->first_char = (int)as_int(fc, 0);
            f->nwidths = wv->u.a.n;
            f->widths = (double *)malloc(sizeof(double) * (size_t)(f->nwidths ? f->nwidths : 1));
            for (int i = 0; i < f->nwidths; i++) f->widths[i] = as_real(deref(d, wv->u.a.items[i]), 0);
        }
        Val *fdesc = deref(d, dict_get(fd, "FontDescriptor"));
        if (fdesc && fdesc->t == V_DICT) {
            double mw = as_real(deref(d, dict_get(fdesc, "MissingWidth")), 0);
            if (mw > 0) f->missing = mw;
        }
    }
    Val *tu = deref(d, dict_get(fd, "ToUnicode"));
    if (tu && tu->t == V_STREAM) {
        size_t dl = 0;
        uint8_t *data = decode_stream(d, tu, &dl);
        if (data) {
            f->cmap = parse_cmap2(data, dl);
            free(data);
        }
    }
    font_cache_put(d, fd, f);
    return f;
}

/* ------------------------------------------------------------ page text */

typedef struct {
    Buf text;
    int has_any;
    double last_y;
    double last_x;
    double last_size;
    int at_line_start;
} PageBuf;

static void pb_newline(PageBuf *pb, int extra_blank) {
    if (!pb->has_any) return;
    buf_put(&pb->text, '\n');
    if (extra_blank) buf_put(&pb->text, '\n');
    pb->at_line_start = 1;
}

static void pb_emit(PageBuf *pb, const uint8_t *s, size_t n, double x, double y, double size) {
    if (!n) return;
    if (size <= 0) size = 10.0;
    if (!pb->has_any) {
        pb->has_any = 1;
        pb->last_y = y;
        pb->last_x = x;
        pb->last_size = size;
        pb->at_line_start = 0;
        buf_putn(&pb->text, s, n);
        return;
    }
    double dy = y - pb->last_y;
    double tol = (size > pb->last_size ? size : pb->last_size) * 0.5;
    if (dy > tol || dy < -tol) {
        /* line change */
        double line_gap = fabs(dy);
        int blank = line_gap > 1.7 * size;
        pb_newline(pb, blank);
        pb->last_y = y;
        pb->last_x = x;
        pb->last_size = size;
        pb->at_line_start = 0;
        buf_putn(&pb->text, s, n);
        return;
    }
    /* same line: gap check */
    double dx = x - pb->last_x;
    if (!pb->at_line_start && dx > 0.15 * size) {
        uint8_t lastc = pb->text.len ? pb->text.p[pb->text.len - 1] : ' ';
        if (lastc != ' ' && lastc != '\n') buf_put(&pb->text, ' ');
    }
    pb->last_x = x;
    pb->last_size = size;
    pb->at_line_start = 0;
    buf_putn(&pb->text, s, n);
}

/* Affine matrix in PDF order: x' = a*x + c*y + e, y' = b*x + d*y + f. */
typedef struct {
    double a, b, c, d, e, f;
} Matrix;

static Matrix mat_identity(void) {
    Matrix m = {1, 0, 0, 1, 0, 0};
    return m;
}

static Matrix mat_mul(Matrix left, Matrix right) {
    Matrix m;
    m.a = left.a * right.a + left.c * right.b;
    m.b = left.b * right.a + left.d * right.b;
    m.c = left.a * right.c + left.c * right.d;
    m.d = left.b * right.c + left.d * right.d;
    m.e = left.a * right.e + left.c * right.f + left.e;
    m.f = left.b * right.e + left.d * right.f + left.f;
    return m;
}

/* Content parsing context */
typedef struct {
    Doc *doc;
    Val *resources;
    PageBuf *pb;
    Font **fonts;
    const uint8_t **fnames;
    uint32_t *fnamelens;
    int nfonts;
    int depth;
    Matrix ctm;
} CCtx;

static Font *ctx_font(CCtx *c, const uint8_t *name, size_t nlen) {
    for (int i = 0; i < c->nfonts; i++)
        if (c->fnamelens[i] == nlen && memcmp(c->fnames[i], name, nlen) == 0) return c->fonts[i];
    return NULL;
}

static void ctx_init_fonts(CCtx *c) {
    c->fonts = NULL;
    c->fnames = NULL;
    c->fnamelens = NULL;
    c->nfonts = 0;
    Val *resd = deref(c->doc, c->resources);
    if (!resd || resd->t != V_DICT) return;
    Val *fdict = deref(c->doc, dict_get(resd, "Font"));
    if (!fdict || fdict->t != V_DICT) return;
    int nf = fdict->u.d.n;
    c->nfonts = nf;
    c->fonts = (Font **)calloc((size_t)(nf ? nf : 1), sizeof(Font *));
    c->fnames = (const uint8_t **)calloc((size_t)(nf ? nf : 1), sizeof(uint8_t *));
    c->fnamelens = (uint32_t *)calloc((size_t)(nf ? nf : 1), sizeof(uint32_t));
    for (int k = 0; k < nf; k++) {
        Val *kn = fdict->u.d.keys[k];
        c->fnames[k] = kn->u.s.p;
        c->fnamelens[k] = kn->u.s.n;
        c->fonts[k] = build_font(c->doc, fdict->u.d.vals[k]);
    }
}

static void ctx_free_fonts(CCtx *c) {
    /* opt A: Font objects are owned by the doc-level font cache (freed by
     * font_cache_free), so only free the per-context name/pointer arrays here. */
    free(c->fonts);
    free(c->fnames);
    free(c->fnamelens);
    c->fonts = NULL;
    c->fnames = NULL;
    c->fnamelens = NULL;
    c->nfonts = 0;
}

static double decode_measure(Font *f, const uint8_t *s, size_t n, Buf *out) {
    uint8_t uo[8];
    double w = 0;
    if (!f) {
        for (size_t i = 0; i < n; i++) {
            uint8_t ch = s[i];
            if (ch >= 0x20 && ch < 0x7F) buf_put(out, ch);
        }
        return (double)n * 0.5;
    }
    if (f->is_type0) {
        int code_len = f->cmap && f->cmap->code_len == 1 ? 1 : 2;
        for (size_t i = 0; i + (size_t)code_len <= n; i += (size_t)code_len) {
            uint32_t code = code_len == 1 ? s[i] : ((uint32_t)s[i] << 8) | s[i + 1];
            w += font_width(f, code);
            int l = cmap2_lookup(f->cmap, code, uo);
            if (l > 0) buf_putn(out, uo, (size_t)l);
        }
        return w / 1000.0;
    }
    for (size_t i = 0; i < n; i++) {
        uint32_t code = s[i];
        w += font_width(f, code);
        int l = cmap2_lookup(f->cmap, code, uo);
        if (l > 0) {
            buf_putn(out, uo, (size_t)l);
            continue;
        }
        uint32_t cp = f->simple[code];
        if (!cp) continue;
        int k = utf8_encode(cp, uo);
        buf_putn(out, uo, (size_t)k);
    }
    return w / 1000.0;
}

typedef struct {
    double a, b, c, d, e, f; /* text matrix */
    double la, lb, lc, ld, le, lf; /* line matrix */
    double leading;
    Font *font;
    double tf_size;
    Matrix ctm;
    Matrix ctm_stack[32];
    int ctm_depth;
    /* q/Q save/restore the whole graphics state, including the text state
     * (Tf font, Tfs size, TL leading). Prince draws headings and code spans
     * after q...Tf...Q blocks; without restore the font leaks. */
    Font *font_stack[32];
    double tf_size_stack[32];
    double leading_stack[32];
    Buf scratch; /* opt C: reusable decode buffer for show_string (one malloc per page) */
} TState;

static void st_tm(TState *t, double a, double b, double c, double d, double e, double f) {
    t->a = a; t->b = b; t->c = c; t->d = d; t->e = e; t->f = f;
    t->la = a; t->lb = b; t->lc = c; t->ld = d; t->le = e; t->lf = f;
}

static void st_td(TState *t, double tx, double ty) {
    t->le = t->la * tx + t->lc * ty + t->le;
    t->lf = t->lb * tx + t->ld * ty + t->lf;
    t->e = t->le; t->f = t->lf;
    t->a = t->la; t->b = t->lb; t->c = t->lc; t->d = t->ld;
}

static double st_eff_size(TState *t) {
    double x = t->ctm.a * t->a + t->ctm.c * t->b;
    double y = t->ctm.b * t->a + t->ctm.d * t->b;
    /* opt 7: sqrt(x*x+y*y) instead of hypot(x,y); hypot was called 505218x per
     * ecma816 run (2x per show_string), now 252609. parse stage ~20 ms faster
     * under load ~16 (noisy A/B); MD5 gates unchanged */
    double sz = sqrt(x * x + y * y);
    if (sz <= 0) sz = 1.0;
    double s = sz * (t->tf_size > 0 ? t->tf_size : 1.0);
    return s > 0 ? s : 10.0;
}

static void st_device(const TState *t, double *x, double *y) {
    *x = t->ctm.a * t->e + t->ctm.c * t->f + t->ctm.e;
    *y = t->ctm.b * t->e + t->ctm.d * t->f + t->ctm.f;
}

static void st_sync_pb_size(CCtx *c, TState *t, double size) {
    double x, y;
    st_device(t, &x, &y);
    c->pb->last_x = x;
    c->pb->last_y = y;
    c->pb->last_size = size;
}

static void advance_x(TState *t, double tx_textspace) {
    t->e += t->a * tx_textspace;
    t->f += t->b * tx_textspace;
}

static void show_string(CCtx *c, TState *t, const uint8_t *s, size_t n) {
    if (PROF_ON()) C_show++;
    /* opt C: reuse a per-parse_content scratch buffer instead of a fresh Buf per call
     * (252609 show_string calls on ecma816 each did a malloc+free). pb_emit copies. */
    Buf *out = &t->scratch;
    out->len = 0;
    double w_em = decode_measure(t->font, s, n, out);
    double x, y;
    st_device(t, &x, &y);
    /* opt 7: advance_x only touches e/f, so eff size is identical before and after;
     * compute it once instead of twice per show_string (was 505218 hypot calls). */
    double esz = st_eff_size(t);
    if (out->len) pb_emit(c->pb, out->p, out->len, x, y, esz);
    double tx = w_em * (t->tf_size > 0 ? t->tf_size : 1.0);
    advance_x(t, tx);
    st_sync_pb_size(c, t, esz);
}

static void parse_content(CCtx *c, const uint8_t *data, size_t len);

/* temp: track distinct Form XObject stream nums to test cross-page sharing */
static int *g_form_seen;
static int g_form_seen_n;
static long C_form_do, C_form_distinct;

/* opt E: decoded Form XObject cache. ecma816 draws ONE shared form 814 times;
 * without this the same stream is re-inflated on every Do. Keyed by stream objnum
 * (unique per object). Bounded by FORM_CACHE_MAX entries; beyond that, fall back to
 * decode-and-free so memory stays bounded on pathological inputs. */
#define FORM_CACHE_MAX 1024
static uint8_t *form_cache_get(Doc *d, int num, size_t *len) {
    for (int i = 0; i < d->forms_n; i++)
        if (d->forms[i].num == num) {
            *len = d->forms[i].len;
            return d->forms[i].data;
        }
    return NULL;
}
static void form_cache_put(Doc *d, int num, uint8_t *data, size_t len) {
    if (d->forms_n == d->forms_cap) {
        int nn = d->forms_cap ? d->forms_cap * 2 : 16;
        d->forms = (FormEntry *)realloc(d->forms, sizeof(FormEntry) * (size_t)nn);
        d->forms_cap = nn;
    }
    d->forms[d->forms_n].num = num;
    d->forms[d->forms_n].data = data;
    d->forms[d->forms_n].len = len;
    d->forms_n++;
}
static void form_cache_free(Doc *d) {
    for (int i = 0; i < d->forms_n; i++) free(d->forms[i].data);
    free(d->forms);
    d->forms = NULL;
    d->forms_n = d->forms_cap = 0;
}

static void handle_xobject(CCtx *c, const uint8_t *name, size_t nlen, Matrix ctm) {
    if (c->depth > 6) return;
    Val *res = deref(c->doc, c->resources);
    if (!res || res->t != V_DICT) return;
    Val *xobjs = deref(c->doc, dict_get(res, "XObject"));
    if (!xobjs || xobjs->t != V_DICT) return;
    Val *xo = NULL;
    for (int i = 0; i < xobjs->u.d.n; i++) {
        Val *k = xobjs->u.d.keys[i];
        if (k && k->u.s.n == nlen && memcmp(k->u.s.p, name, nlen) == 0) {
            xo = deref(c->doc, xobjs->u.d.vals[i]);
            break;
        }
    }
    if (!xo || xo->t != V_STREAM) return;
    Val *dict = xo->u.st.dict;
    if (!name_eq(deref(c->doc, dict_get(dict, "Subtype")), "Form")) return;
    if (PROF_ON()) {
        C_form_do++;
        int seen = 0;
        for (int i = 0; i < g_form_seen_n; i++)
            if (g_form_seen[i] == xo->u.st.num) {
                seen = 1;
                break;
            }
        if (!seen) {
            g_form_seen = (int *)realloc(g_form_seen, sizeof(int) * (size_t)(g_form_seen_n + 1));
            g_form_seen[g_form_seen_n++] = xo->u.st.num;
            C_form_distinct++;
        }
    }
    size_t dl = 0;
    int fnum = xo->u.st.num;
    uint8_t *d2 = fnum >= 0 ? form_cache_get(c->doc, fnum, &dl) : NULL;
    int free_after = 0;
    if (!d2) {
        d2 = decode_stream(c->doc, xo, &dl);
        if (!d2) return;
        if (fnum >= 0 && c->doc->forms_n < FORM_CACHE_MAX) form_cache_put(c->doc, fnum, d2, dl);
        else free_after = 1;
    }
    CCtx sub = *c;
    Matrix fm = mat_identity();
    Val *mv = deref(c->doc, dict_get(dict, "Matrix"));
    if (mv && mv->t == V_ARR && mv->u.a.n >= 6) {
        fm.a = as_real(mv->u.a.items[0], 1);
        fm.b = as_real(mv->u.a.items[1], 0);
        fm.c = as_real(mv->u.a.items[2], 0);
        fm.d = as_real(mv->u.a.items[3], 1);
        fm.e = as_real(mv->u.a.items[4], 0);
        fm.f = as_real(mv->u.a.items[5], 0);
    }
    sub.ctm = mat_mul(ctm, fm);
    Val *rs = deref(c->doc, dict_get(dict, "Resources"));
    int own_fonts = rs && rs->t == V_DICT;
    if (own_fonts) {
        sub.resources = rs;
        ctx_init_fonts(&sub);
    }
    sub.depth = c->depth + 1;
    parse_content(&sub, d2, dl);
    if (own_fonts) ctx_free_fonts(&sub);
    if (free_after) free(d2); /* cache-owned entries are freed by form_cache_free */
}

static void content_op(CCtx *c, const char *op, Val **stack, int nstack, TState *t) {
    /* opt B: O(1) dispatch on the operator's first two bytes instead of a strcmp chain.
     * Each arm still requires the full string to match (o1/op[2] checks), so behaviour
     * is identical to the previous if/strcmp chain. */
    char o0 = op[0];
    char o1 = op[1];
    switch (o0) {
    case 'q':
        if (o1 == 0) {
            if (t->ctm_depth < 32) {
                t->font_stack[t->ctm_depth] = t->font;
                t->tf_size_stack[t->ctm_depth] = t->tf_size;
                t->leading_stack[t->ctm_depth] = t->leading;
                t->ctm_stack[t->ctm_depth++] = t->ctm;
            }
        }
        break;
    case 'Q':
        if (o1 == 0) {
            if (t->ctm_depth > 0) {
                t->ctm_depth--;
                t->ctm = t->ctm_stack[t->ctm_depth];
                t->font = t->font_stack[t->ctm_depth];
                t->tf_size = t->tf_size_stack[t->ctm_depth];
                t->leading = t->leading_stack[t->ctm_depth];
            }
        }
        break;
    case 'c':
        if (o1 == 'm' && op[2] == 0) {
            if (nstack >= 6) {
                Matrix m;
                m.a = as_real(stack[0], 1);
                m.b = as_real(stack[1], 0);
                m.c = as_real(stack[2], 0);
                m.d = as_real(stack[3], 1);
                m.e = as_real(stack[4], 0);
                m.f = as_real(stack[5], 0);
                t->ctm = mat_mul(t->ctm, m);
            }
        }
        break;
    case 'B':
        if (o1 == 'T' && op[2] == 0) {
            st_tm(t, 1, 0, 0, 1, 0, 0);
        }
        break;
    case 'T':
        switch (o1) {
        case 'f':
            if (op[2] == 0) {
                if (nstack >= 2 && stack[0]->t == V_NAME) {
                    t->font = ctx_font(c, stack[0]->u.s.p, stack[0]->u.s.n);
                    t->tf_size = as_real(stack[1], 1.0);
                }
            }
            break;
        case 'L':
            if (op[2] == 0) {
                if (nstack >= 1) t->leading = as_real(stack[0], 0);
            }
            break;
        case 'd':
            if (op[2] == 0) {
                if (nstack >= 2) st_td(t, as_real(stack[0], 0), as_real(stack[1], 0));
            }
            break;
        case 'D':
            if (op[2] == 0) {
                if (nstack >= 2) {
                    double ty = as_real(stack[1], 0);
                    st_td(t, as_real(stack[0], 0), ty);
                    t->leading = -ty;
                }
            }
            break;
        case 'm':
            if (op[2] == 0) {
                if (nstack >= 6)
                    st_tm(t, as_real(stack[0], 1), as_real(stack[1], 0), as_real(stack[2], 0), as_real(stack[3], 1),
                          as_real(stack[4], 0), as_real(stack[5], 0));
            }
            break;
        case '*':
            if (op[2] == 0) {
                st_td(t, 0, -t->leading);
            }
            break;
        case 'j':
            if (op[2] == 0) {
                if (nstack >= 1 && stack[0]->t == V_STR) show_string(c, t, stack[0]->u.s.p, stack[0]->u.s.n);
            }
            break;
        case 'J':
            if (op[2] == 0) {
                if (nstack >= 1 && stack[0]->t == V_ARR) {
                    double fs = t->tf_size > 0 ? t->tf_size : 1.0;
                    for (int i = 0; i < stack[0]->u.a.n; i++) {
                        Val *el = stack[0]->u.a.items[i];
                        if (!el) continue;
                        if (el->t == V_STR) {
                            show_string(c, t, el->u.s.p, el->u.s.n);
                        } else if (el->t == V_INT || el->t == V_REAL) {
                            double v = as_real(el, 0);
                            advance_x(t, -(v / 1000.0) * fs);
                        }
                    }
                }
            }
            break;
        }
        break;
    case '\'':
        if (o1 == 0) {
            st_td(t, 0, -t->leading);
            if (nstack >= 1 && stack[0]->t == V_STR) show_string(c, t, stack[0]->u.s.p, stack[0]->u.s.n);
        }
        break;
    case '"':
        if (o1 == 0) {
            st_td(t, 0, -t->leading);
            if (nstack >= 3 && stack[2]->t == V_STR) show_string(c, t, stack[2]->u.s.p, stack[2]->u.s.n);
        }
        break;
    case 'D':
        if (o1 == 'o' && op[2] == 0) {
            if (PROF_ON()) C_do++;
            if (nstack >= 1 && stack[0]->t == V_NAME) handle_xobject(c, stack[0]->u.s.p, stack[0]->u.s.n, t->ctm);
        }
        break;
    default:
        break;
    }
}

static void parse_content(CCtx *c, const uint8_t *data, size_t len) {
    if (PROF_ON()) C_bytes += (long)len;
    Doc sub = *c->doc;
    sub.buf = data;
    sub.len = len;
    size_t pos = 0;
    Val *stack[32];
    int nstack = 0;
    TState t;
    memset(&t, 0, sizeof(t));
    t.ctm = c->ctm;
    st_tm(&t, 1, 0, 0, 1, 0, 0);
    while (pos < len) {
        skip_ws(&sub, &pos);
        if (pos >= len) break;
        uint8_t ch = data[pos];
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == '"' || ch == '\'') {
            char op[32];
            int k = 0;
            while (pos < len && !is_ws(data[pos]) && !is_delim(data[pos])) {
                if (k < 31) op[k++] = (char)data[pos];
                pos++;
            }
            op[k] = 0;
            if (PROF_ON()) C_ops++;
            content_op(c, op, stack, nstack, &t);
            nstack = 0;
            continue;
        }
        if (ch == ']' || ch == '>' || ch == ')') {
            pos++;
            continue;
        }
        if ((ch >= '0' && ch <= '9') || ch == '+' || ch == '-' || ch == '.') {
            /* opt 4: numeric fast path - scan the number inline with the same "G R"
             * reference lookahead as parse_val, but without the call, depth check,
             * leading skip_ws and dispatch chain. parse_val calls 2.24M->515K on
             * ecma816; parse stage ~215->~200 ms under load ~16 (noisy); MD5 ok */
            size_t save = pos;
            int64_t iv;
            double rv;
            int is_real;
            if (!read_number_token(&sub, &pos, &iv, &rv, &is_real)) {
                pos++;
                continue;
            }
            Val *v;
            if (!is_real) {
                size_t p2 = pos;
                skip_ws(&sub, &p2);
                if (p2 > save && p2 < len && data[p2] >= '0' && data[p2] <= '9') {
                    size_t p3 = p2;
                    int64_t g;
                    double gr;
                    int gr_real;
                    if (read_number_token(&sub, &p3, &g, &gr, &gr_real) && !gr_real) {
                        size_t p4 = p3;
                        skip_ws(&sub, &p4);
                        if (p4 < len && data[p4] == 'R' &&
                            (p4 + 1 >= len || is_ws(data[p4 + 1]) || is_delim(data[p4 + 1]))) {
                            pos = p4 + 1;
                            v = new_val(&sub, V_REF);
                            v->u.ref.num = (int)iv;
                            v->u.ref.gen = (int)g;
                            if (nstack < 32) stack[nstack++] = v;
                            continue;
                        }
                    }
                }
            }
            v = new_val(&sub, is_real ? V_REAL : V_INT);
            if (is_real)
                v->u.r = rv;
            else
                v->u.i = iv;
            if (nstack < 32) stack[nstack++] = v;
            continue;
        }
        Val *v = parse_val(&sub, &pos, 0);
        if (!v) {
            if (pos < len) pos++;
            continue;
        }
        if (nstack < 32) stack[nstack++] = v;
    }
    buf_free(&t.scratch);
}

/* ------------------------------------------------------------ page tree */

typedef struct {
    Val *dict;
    Val *resources;
} PageRef;

static void collect_pages(Doc *d, Val *node, Val *inherited_res, PageRef **pages, int *n, int *cap, int depth) {
    if (!node || depth > 32) return;
    Val *nd = deref(d, node);
    if (!nd || nd->t != V_DICT) return;
    Val *res = deref(d, dict_get(nd, "Resources"));
    if (!res || res->t != V_DICT) res = inherited_res;
    Val *type = deref(d, dict_get(nd, "Type"));
    if (name_eq(type, "Page")) {
        if (*n == *cap) {
            *cap = *cap ? *cap * 2 : 16;
            *pages = (PageRef *)realloc(*pages, sizeof(PageRef) * (size_t)*cap);
        }
        (*pages)[*n].dict = nd;
        (*pages)[*n].resources = res;
        (*n)++;
        return;
    }
    Val *kids = deref(d, dict_get(nd, "Kids"));
    if (kids && kids->t == V_ARR) {
        for (int i = 0; i < kids->u.a.n; i++)
            collect_pages(d, kids->u.a.items[i], res, pages, n, cap, depth + 1);
    } else if (name_eq(type, "Pages")) {
        return;
    }
}

/* ------------------------------------------------------- extract pipeline */

typedef struct {
    char *data;
    size_t len;
} PageText;

static int extract_pages(Doc *d, Buf **out_pages, int *out_n) {
    Val *root = NULL;
    if (d->trailer && d->trailer->t == V_DICT) root = deref(d, dict_get(d->trailer, "Root"));
    if (!root || root->t != V_DICT) {
        /* fallback: find an object with /Type /Catalog via xref */
        for (int i = 0; i < d->xref_n; i++) {
            if (d->xref[i].type == -1 || d->xref[i].type == 0) continue;
            Val *v = doc_get(d, i);
            if (v && v->t == V_DICT && name_eq(deref(d, dict_get(v, "Type")), "Catalog")) {
                root = v;
                break;
            }
        }
    }
    if (!root) return 0;
    PageRef *pages = NULL;
    int np = 0, cap = 0;
    Val *pages_root = dict_get(root, "Pages");
    double t_tree0 = PROF_ON() ? prof_ms() : 0;
    collect_pages(d, pages_root, NULL, &pages, &np, &cap, 0);
    if (PROF_ON()) P_tree += prof_ms() - t_tree0;
    if (np == 0) return 0;
    Buf *texts = (Buf *)calloc((size_t)np, sizeof(Buf));
    for (int i = 0; i < np; i++) {
        Val *page = pages[i].dict;
        /* fonts for this page */
        CCtx c;
        memset(&c, 0, sizeof(c));
        c.doc = d;
        c.ctm = mat_identity();
        c.resources = pages[i].resources;
        c.depth = 0;
        double t_f0 = PROF_ON() ? prof_ms() : 0;
        ctx_init_fonts(&c);
        if (PROF_ON()) P_fonts += prof_ms() - t_f0;
        PageBuf pb;
        memset(&pb, 0, sizeof(pb));
        c.pb = &pb;
        Val *contents = deref(d, dict_get(page, "Contents"));
        double t_d0 = PROF_ON() ? prof_ms() : 0;
        if (contents && contents->t == V_ARR) {
            Buf joined = {0};
            for (int k = 0; k < contents->u.a.n; k++) {
                Val *cs = deref(d, contents->u.a.items[k]);
                if (!cs || cs->t != V_STREAM) continue;
                size_t dl = 0;
                uint8_t *data = decode_stream(d, cs, &dl);
                if (!data) continue;
                if (joined.len) buf_put(&joined, '\n');
                buf_putn(&joined, data, dl);
                free(data);
            }
            if (PROF_ON()) P_decode += prof_ms() - t_d0;
            double t_p0 = PROF_ON() ? prof_ms() : 0;
            parse_content(&c, joined.p, joined.len);
            if (PROF_ON()) P_parse += prof_ms() - t_p0;
            buf_free(&joined);
        } else if (contents && contents->t == V_STREAM) {
            size_t dl = 0;
            uint8_t *data = decode_stream(d, contents, &dl);
            if (PROF_ON()) P_decode += prof_ms() - t_d0;
            if (data) {
                double t_p0 = PROF_ON() ? prof_ms() : 0;
                parse_content(&c, data, dl);
                if (PROF_ON()) P_parse += prof_ms() - t_p0;
                free(data);
            }
        }
        texts[i] = pb.text;
        ctx_free_fonts(&c);
    }
    *out_pages = texts;
    *out_n = np;
    free(pages);
    return 1;
}

static const uint8_t *find_bytes(const uint8_t *hay, size_t n, const char *needle, size_t nl) {
    if (nl == 0 || n < nl) return NULL;
    for (size_t i = 0; i + nl <= n; i++)
        if (hay[i] == (uint8_t)needle[0] && memcmp(hay + i, needle, nl) == 0) return hay + i;
    return NULL;
}

/* ------------------------------------------------------------ public API */

int pdf_parse_pages(const char *path, const char *pages_spec, Buf *out, char *err, size_t errlen);

/* parse page spec like "1-3,5" into sorted 0-based indices */
static int parse_pages_spec(const char *spec, int total, int *idx, int max_idx, int *out_n, char *err, size_t errlen) {
    int n = 0;
    const char *p = spec;
    while (*p) {
        while (*p == ',' || *p == ' ') p++;
        if (!*p) break;
        char *end = NULL;
        long a = strtol(p, &end, 10);
        if (end == p) {
            snprintf(err, errlen, "bad pages spec: %s", spec);
            return 0;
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
                return 0;
            }
            p = end;
            if (a > b) {
                snprintf(err, errlen, "bad pages spec: %s", spec);
                return 0;
            }
        }
        for (long k = a; k <= b; k++) {
            if (k < 1 || k > total) {
                snprintf(err, errlen, "page %ld out of range (document has %d pages)", k, total);
                return 0;
            }
            if (n < max_idx) idx[n++] = (int)k - 1;
        }
        while (*p == ' ') p++;
        if (*p == ',') p++;
        else if (*p) {
            snprintf(err, errlen, "bad pages spec: %s", spec);
            return 0;
        }
    }
    if (n == 0) {
        snprintf(err, errlen, "bad pages spec: %s", spec);
        return 0;
    }
    /* sort + dedupe */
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
    *out_n = w;
    return 1;
}

int pdf_extract_text(const char *path, const char *pages_spec, Buf *out, char *err, size_t errlen) {
    if (g_prof < 0) g_prof = getenv("PDFTEXT_PROF") ? 1 : 0;
    double t_total0 = PROF_ON() ? prof_ms() : 0;
    double t_read0 = PROF_ON() ? prof_ms() : 0;
    FILE *f = fopen(path, "rb");
    if (!f) {
        snprintf(err, errlen, "file not found: %s", path);
        return 0;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) {
        fclose(f);
        snprintf(err, errlen, "pdf error: empty file");
        return 0;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) {
        fclose(f);
        snprintf(err, errlen, "out of memory");
        return 0;
    }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (PROF_ON()) P_read += prof_ms() - t_read0;
    if (rd < 5 || memcmp(buf, "%PDF-", 5) != 0) {
        free(buf);
        snprintf(err, errlen, "pdf error: not a PDF file");
        return 0;
    }
    Doc doc;
    memset(&doc, 0, sizeof(doc));
    doc.buf = buf;
    doc.len = rd;
    /* locate startxref */
    size_t sx = 0;
    int found = 0;
    size_t scan_from = rd > 4096 ? rd - 4096 : 0;
    for (size_t i = rd; i >= scan_from + 9; i--) {
        if (memcmp(buf + i - 9, "startxref", 9) == 0) {
            size_t p = i;
            while (p < rd && !(buf[p] >= '0' && buf[p] <= '9')) p++;
            long v = 0;
            while (p < rd && buf[p] >= '0' && buf[p] <= '9') v = v * 10 + (buf[p++] - '0');
            sx = (size_t)v;
            found = 1;
            break;
        }
    }
    double t_xref0 = PROF_ON() ? prof_ms() : 0;
    /* opt 5: only run the full-file "obj" scan when the xref failed to load;
     * the scan just filled gaps the xref already covers. measured (load ~16):
     * xref stage bench108 2.7->0.3 ms, com5a3203 2.9->0.4 ms, ecma816 2.5->1.6 ms.
     * (opt4+opt5 together: wall A/B bench108 24->22 ms, com5a3203 100->96 ms) */
    int xok = 0;
    if (found) xok = load_xref_section(&doc, sx, 0);
    if (!xok) xref_fallback_scan(&doc);
    if (!doc.trailer) {
        /* look for trailer keyword or Catalog object */
        const uint8_t *hit = find_bytes(buf, rd, "trailer", 7);
        if (hit) {
            size_t p = (size_t)(hit - buf) + 7;
            Val *tr = parse_val(&doc, &p, 0);
            if (tr && tr->t == V_DICT) doc.trailer = tr;
        }
    }
    if (PROF_ON()) P_xref += prof_ms() - t_xref0;
    double t_crypt0 = PROF_ON() ? prof_ms() : 0;
    crypt_init(&doc);
    if (PROF_ON()) P_crypt += prof_ms() - t_crypt0;
    Buf *pages = NULL;
    int np = 0;
    int ok = extract_pages(&doc, &pages, &np);
    if (!ok || np == 0) {
        arena_free(&doc.arena);
        free(doc.xref);
        free(doc.cache);
        free(doc.ostm);
        ostm_free_all();
        font_cache_free(&doc);
        form_cache_free(&doc);
        free(buf);
        snprintf(err, errlen, "pdf error: no text found in pdf");
        return 0;
    }
    int idxbuf_stack[4096];
    int *idx = idxbuf_stack;
    int nidx = 0;
    double t_norm0 = PROF_ON() ? prof_ms() : 0;
    if (pages_spec && pages_spec[0]) {
        int maxidx = np;
        int *heap = NULL;
        if (maxidx > 4096) {
            heap = (int *)malloc(sizeof(int) * (size_t)maxidx);
            idx = heap;
        }
        if (!parse_pages_spec(pages_spec, np, idx, maxidx, &nidx, err, errlen)) {
            free(heap);
            for (int i = 0; i < np; i++) buf_free(&pages[i]);
            free(pages);
            arena_free(&doc.arena);
            free(doc.xref);
            free(doc.cache);
            free(doc.ostm);
            ostm_free_all();
            font_cache_free(&doc);
            form_cache_free(&doc);
            free(buf);
            return 0;
        }
        for (int k = 0; k < nidx; k++) {
            int pi = idx[k];
            if (k) buf_puts(out, "\n\n");
            char mk[32];
            int ml = snprintf(mk, sizeof(mk), "--- page %d ---\n", pi + 1);
            buf_putn(out, mk, (size_t)ml);
            Buf norm = {0};
            normalize_page((const char *)pages[pi].p, pages[pi].len, &norm);
            buf_putn(out, norm.p, norm.len);
            buf_free(&norm);
        }
        free(heap);
    } else {
        for (int k = 0; k < np; k++) {
            if (k) buf_puts(out, "\n\n");
            char mk[32];
            int ml = snprintf(mk, sizeof(mk), "--- page %d ---\n", k + 1);
            buf_putn(out, mk, (size_t)ml);
            Buf norm = {0};
            normalize_page((const char *)pages[k].p, pages[k].len, &norm);
            buf_putn(out, norm.p, norm.len);
            buf_free(&norm);
        }
    }
    if (PROF_ON()) P_norm = prof_ms() - t_norm0;
    for (int i = 0; i < np; i++) buf_free(&pages[i]);
    free(pages);
    arena_free(&doc.arena);
    free(doc.xref);
    free(doc.cache);
    free(doc.ostm);
    ostm_free_all();
    font_cache_free(&doc);
    form_cache_free(&doc);
    free(buf);
    if (PROF_ON()) {
        P_total = prof_ms() - t_total0;
        fprintf(stderr,
                "prof: total %.2f ms | read %.2f xref %.2f crypt %.2f tree %.2f fonts %.2f decode %.2f "
                "parse %.2f ostm %.2f emit %.2f | decode_stream %ld Do %ld show %ld litstr %ld fontbuild %ld "
                "bytes %ld pval %ld arr %ld name %ld ops %ld formdo %ld formdist %ld\n",
                P_total, P_read, P_xref, P_crypt, P_tree, P_fonts, P_decode, P_parse, P_ostm, P_norm, C_decode,
                C_do, C_show, C_str, C_fontbuild, C_bytes, C_pval, C_arr, C_name, C_ops, C_form_do, C_form_distinct);
    }
    return 1;
}
