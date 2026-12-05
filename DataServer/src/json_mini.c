/**
 * @file    json_mini.c
 * @brief   Minimal allocation-free JSON reader (see json_mini.h).
 */
#include "json_mini.h"

#include <string.h>

#define JM_MAX_DEPTH 8

static const char *skip_ws(const char *p, const char *end)
{
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) {
        p++;
    }
    return p;
}

/* Skip a JSON string starting at the opening quote; returns pointer after the
 * closing quote, or NULL if unterminated. */
static const char *skip_string(const char *p, const char *end)
{
    p++; /* opening quote */
    while (p < end) {
        if (*p == '\\') {
            p += 2;
            continue;
        }
        if (*p == '"') {
            return p + 1;
        }
        p++;
    }
    return NULL;
}

int jm_for_each_leaf_object(const char *buf, size_t len, jm_object_cb_t cb, void *ctx)
{
    const char *p   = buf;
    const char *end = buf + len;
    const char *obj_start[JM_MAX_DEPTH];
    bool        has_child[JM_MAX_DEPTH];
    char        kind[JM_MAX_DEPTH];
    int         depth = 0;
    int         count = 0;

    while (p < end) {
        char c = *p;
        if (c == '"') {
            p = skip_string(p, end);
            if (p == NULL) {
                return -1;
            }
            continue;
        }
        if (c == '{' || c == '[') {
            if (depth >= JM_MAX_DEPTH) {
                return -1;
            }
            /* Any container inside an object makes it a non-leaf (arrays of
             * scalars are fine though, so only '{' marks the parent). */
            if (c == '{') {
                for (int d = 0; d < depth; d++) {
                    if (kind[d] == '{') {
                        has_child[d] = true;
                    }
                }
            }
            obj_start[depth] = p;
            has_child[depth] = false;
            kind[depth]      = c;
            depth++;
        } else if (c == '}' || c == ']') {
            if (depth == 0 || kind[depth - 1] != (c == '}' ? '{' : '[')) {
                return -1;
            }
            depth--;
            if (c == '}' && !has_child[depth]) {
                count++;
                if (cb != NULL && !cb(obj_start[depth], (size_t)(p + 1 - obj_start[depth]), ctx)) {
                    return count;
                }
            }
        }
        p++;
    }
    return depth == 0 ? count : -1;
}

bool jm_obj_begin(jm_iter_t *it, const char *obj, size_t len)
{
    it->p     = obj;
    it->end   = obj + len;
    it->error = false;
    it->p     = skip_ws(it->p, it->end);
    if (it->p >= it->end || *it->p != '{') {
        it->error = true;
        return false;
    }
    it->p++;
    return true;
}

static void utf8_put(char *dst, size_t cap, size_t *n, bool *trunc, uint32_t cp)
{
    char   tmp[3];
    size_t k;
    if (cp < 0x80u) {
        tmp[0] = (char)cp;
        k      = 1;
    } else if (cp < 0x800u) {
        tmp[0] = (char)(0xC0u | (cp >> 6));
        tmp[1] = (char)(0x80u | (cp & 0x3Fu));
        k      = 2;
    } else {
        tmp[0] = (char)(0xE0u | (cp >> 12));
        tmp[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        tmp[2] = (char)(0x80u | (cp & 0x3Fu));
        k      = 3;
    }
    if (*n + k >= cap) { /* keep room for NUL; never split a UTF-8 sequence */
        *trunc = true;
        return;
    }
    memcpy(dst + *n, tmp, k);
    *n += k;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Decode a JSON string at p (opening quote). Returns pointer after closing quote. */
static const char *decode_string(const char *p, const char *end, char *dst, size_t cap,
                                 size_t *out_len, bool *trunc)
{
    size_t n = 0;
    *trunc   = false;
    p++;
    while (p < end && *p != '"') {
        unsigned char c = (unsigned char)*p;
        if (c == '\\') {
            if (p + 1 >= end) {
                return NULL;
            }
            char e = p[1];
            p += 2;
            uint32_t cp;
            switch (e) {
            case '"':  cp = '"';  break;
            case '\\': cp = '\\'; break;
            case '/':  cp = '/';  break;
            case 'b':  cp = '\b'; break;
            case 'f':  cp = '\f'; break;
            case 'n':  cp = '\n'; break;
            case 'r':  cp = '\r'; break;
            case 't':  cp = '\t'; break;
            case 'u': {
                if (end - p < 4) {
                    return NULL;
                }
                cp = 0;
                for (int i = 0; i < 4; i++) {
                    int h = hexval(p[i]);
                    if (h < 0) {
                        return NULL;
                    }
                    cp = (cp << 4) | (uint32_t)h;
                }
                p += 4;
                if (cp >= 0xD800u && cp <= 0xDFFFu) {
                    cp = '?'; /* surrogate pairs (emoji) are not needed here */
                }
                break;
            }
            default:
                return NULL;
            }
            if (dst != NULL) {
                utf8_put(dst, cap, &n, trunc, cp);
            }
            continue;
        }
        if (dst != NULL) {
            if (n + 1 < cap) {
                dst[n++] = (char)c;
            } else {
                *trunc = true;
            }
        }
        p++;
    }
    if (p >= end) {
        return NULL;
    }
    if (dst != NULL && cap > 0) {
        /* Don't leave a dangling partial UTF-8 sequence after raw truncation. */
        if (*trunc) {
            size_t k = n;
            while (k > 0 && ((unsigned char)dst[k - 1] & 0xC0u) == 0x80u) {
                k--;
            }
            if (k > 0 && ((unsigned char)dst[k - 1] & 0x80u) != 0u) {
                unsigned char lead = (unsigned char)dst[k - 1];
                size_t need = (lead >= 0xF0u) ? 4u : (lead >= 0xE0u) ? 3u : 2u;
                if (n - (k - 1) < need) {
                    n = k - 1;
                }
            }
        }
        dst[n] = '\0';
    }
    *out_len = n;
    return p + 1;
}

static const char *skip_value(const char *p, const char *end)
{
    if (p >= end) {
        return NULL;
    }
    if (*p == '"') {
        return skip_string(p, end);
    }
    if (*p == '[' || *p == '{') {
        int depth = 0;
        while (p < end) {
            if (*p == '"') {
                p = skip_string(p, end);
                if (p == NULL) {
                    return NULL;
                }
                continue;
            }
            if (*p == '[' || *p == '{') {
                depth++;
            } else if (*p == ']' || *p == '}') {
                depth--;
                if (depth == 0) {
                    return p + 1;
                }
            }
            p++;
        }
        return NULL;
    }
    /* scalar: number / true / false / null */
    while (p < end && *p != ',' && *p != '}' && *p != ']' &&
           *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
        p++;
    }
    return p;
}

static bool parse_int(const char *p, size_t len, int64_t *out)
{
    size_t  i   = 0;
    bool    neg = false;
    int64_t v   = 0;
    if (len == 0) {
        return false;
    }
    if (p[0] == '-' || p[0] == '+') {
        neg = (p[0] == '-');
        i   = 1;
    }
    if (i >= len || p[i] < '0' || p[i] > '9') {
        return false;
    }
    for (; i < len && p[i] >= '0' && p[i] <= '9'; i++) {
        if (v > 100000000000LL) { /* clamp absurd values instead of overflowing */
            break;
        }
        v = v * 10 + (p[i] - '0');
    }
    /* Allow a fractional/exponent tail (e.g. 3.0); it is truncated. */
    *out = neg ? -v : v;
    return true;
}

/* Full JSON number -> double without strtod() (newlib's strtod allocates).
 * Precision is ~15 significant digits, plenty for map coordinates. */
static bool parse_double(const char *p, size_t len, double *out)
{
    size_t i   = 0;
    bool   neg = false;
    double v   = 0.0;
    int    exp10 = 0;
    bool   digits = false;

    if (i < len && (p[i] == '-' || p[i] == '+')) {
        neg = (p[i] == '-');
        i++;
    }
    for (; i < len && p[i] >= '0' && p[i] <= '9'; i++) {
        if (v < 1e17) {
            v = v * 10.0 + (p[i] - '0');
        } else {
            exp10++;
        }
        digits = true;
    }
    if (i < len && p[i] == '.') {
        for (i++; i < len && p[i] >= '0' && p[i] <= '9'; i++) {
            if (v < 1e17) {
                v = v * 10.0 + (p[i] - '0');
                exp10--;
            }
            digits = true;
        }
    }
    if (!digits) {
        return false;
    }
    if (i < len && (p[i] == 'e' || p[i] == 'E')) {
        bool eneg = false;
        int  e    = 0;
        i++;
        if (i < len && (p[i] == '-' || p[i] == '+')) {
            eneg = (p[i] == '-');
            i++;
        }
        if (i >= len || p[i] < '0' || p[i] > '9') {
            return false;
        }
        for (; i < len && p[i] >= '0' && p[i] <= '9'; i++) {
            if (e < 10000) e = e * 10 + (p[i] - '0');
        }
        exp10 += eneg ? -e : e;
    }
    if (i != len) {
        return false;
    }
    if (exp10 > 308) {
        v = (v == 0.0) ? 0.0 : 1e308;
    } else {
        for (; exp10 > 0; exp10--) v *= 10.0;
        for (; exp10 < 0 && v != 0.0; exp10++) v /= 10.0;
    }
    *out = neg ? -v : v;
    return true;
}

bool jm_obj_next(jm_iter_t *it, char *key, size_t key_cap,
                 jm_value_t *val, char *strbuf, size_t str_cap)
{
    const char *p   = skip_ws(it->p, it->end);
    const char *end = it->end;
    size_t      klen;
    bool        ktrunc;

    if (p < end && *p == ',') {
        p = skip_ws(p + 1, end);
    }
    if (p >= end) {
        it->error = true;
        return false;
    }
    if (*p == '}') {
        it->p = p + 1;
        return false;
    }
    if (*p != '"') {
        it->error = true;
        return false;
    }
    p = decode_string(p, end, key, key_cap, &klen, &ktrunc);
    if (p == NULL) {
        it->error = true;
        return false;
    }
    p = skip_ws(p, end);
    if (p >= end || *p != ':') {
        it->error = true;
        return false;
    }
    p = skip_ws(p + 1, end);
    if (p >= end) {
        it->error = true;
        return false;
    }

    memset(val, 0, sizeof *val);
    val->raw = p;

    if (*p == '"') {
        val->type = JM_STRING;
        const char *q = decode_string(p, end, strbuf, str_cap, &val->str_len, &val->str_truncated);
        if (q == NULL) {
            it->error = true;
            return false;
        }
        val->raw_len = (size_t)(q - p);
        it->p        = q;
        return true;
    }

    const char *q = skip_value(p, end);
    if (q == NULL || q == p) {
        it->error = true;
        return false;
    }
    val->raw_len = (size_t)(q - p);
    if (strbuf != NULL && str_cap > 0) {
        strbuf[0] = '\0';
    }

    if (*p == '[' || *p == '{') {
        val->type = JM_OTHER;
    } else if (val->raw_len == 4 && memcmp(p, "true", 4) == 0) {
        val->type = JM_TRUE;
    } else if (val->raw_len == 5 && memcmp(p, "false", 5) == 0) {
        val->type = JM_FALSE;
    } else if (val->raw_len == 4 && memcmp(p, "null", 4) == 0) {
        val->type = JM_NULL;
    } else {
        val->type   = JM_NUMBER;
        val->num_ok = parse_int(p, val->raw_len, &val->num) &&
                      parse_double(p, val->raw_len, &val->numf);
        if (!val->num_ok) {
            it->error = true;
            return false;
        }
    }
    it->p = q;
    return true;
}
