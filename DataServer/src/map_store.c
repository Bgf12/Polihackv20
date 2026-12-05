/**
 * @file    map_store.c
 * @brief   Double-buffered floor-plan SVG store. See map_store.h.
 */
#include "map_store.h"

#include "debug_log.h"

#include <string.h>

/* Built-in placeholder: 800 x 600 floor with a corridor and six rooms. */
static const char DEFAULT_SVG[] =
"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
"<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 800 600\" width=\"800\" height=\"600\">\n"
"<title>Default floor plan (no map uploaded)</title>\n"
"<rect x=\"0\" y=\"0\" width=\"800\" height=\"600\" fill=\"#f6f8fa\"/>\n"
"<g fill=\"#ffffff\" stroke=\"#57606a\" stroke-width=\"4\">\n"
"<rect x=\"20\" y=\"20\" width=\"760\" height=\"560\" fill=\"none\"/>\n"
"<rect x=\"20\" y=\"20\" width=\"250\" height=\"230\"/>\n"
"<rect x=\"270\" y=\"20\" width=\"260\" height=\"230\"/>\n"
"<rect x=\"530\" y=\"20\" width=\"250\" height=\"230\"/>\n"
"<rect x=\"20\" y=\"350\" width=\"250\" height=\"230\"/>\n"
"<rect x=\"270\" y=\"350\" width=\"260\" height=\"230\"/>\n"
"<rect x=\"530\" y=\"350\" width=\"250\" height=\"230\"/>\n"
"</g>\n"
"<g fill=\"#f6f8fa\">\n"
"<rect x=\"120\" y=\"246\" width=\"50\" height=\"8\"/><rect x=\"375\" y=\"246\" width=\"50\" height=\"8\"/>\n"
"<rect x=\"630\" y=\"246\" width=\"50\" height=\"8\"/><rect x=\"120\" y=\"346\" width=\"50\" height=\"8\"/>\n"
"<rect x=\"375\" y=\"346\" width=\"50\" height=\"8\"/><rect x=\"630\" y=\"346\" width=\"50\" height=\"8\"/>\n"
"<rect x=\"16\" y=\"275\" width=\"8\" height=\"50\"/><rect x=\"776\" y=\"275\" width=\"8\" height=\"50\"/>\n"
"</g>\n"
"<g font-family=\"sans-serif\" fill=\"#8c959f\" text-anchor=\"middle\">\n"
"<text x=\"400\" y=\"305\" font-size=\"18\">CORRIDOR</text>\n"
"<text x=\"400\" y=\"330\" font-size=\"13\">Default plan - upload your SVG with POST /api/map</text>\n"
"<text x=\"20\" y=\"300\" font-size=\"11\" text-anchor=\"start\" dx=\"10\">EXIT</text>\n"
"<text x=\"780\" y=\"300\" font-size=\"11\" text-anchor=\"end\" dx=\"-10\">EXIT</text>\n"
"</g>\n"
"</svg>\n";

static char     s_buf[2][MAP_SVG_MAX_BYTES] __attribute__((aligned(32)));
static size_t   s_len[2];
static uint32_t s_crc[2];
static int      s_refs[2];
static int      s_active = -1;      /* -1 = DEFAULT_SVG */
static uint32_t s_default_crc;
static uint32_t s_generation;

static int      s_up_idx = -1;      /* buffer receiving an upload, -1 = none */
static size_t   s_up_expected;
static size_t   s_up_got;

/* ------------------------------------------------------------------------- */

uint32_t crc32_update(uint32_t crc, const void *data, size_t len)
{
    static uint32_t table[16];
    static bool     ready;
    const uint8_t  *p = (const uint8_t *)data;

    if (!ready) { /* 4-bit table: 64 bytes, fast enough for <= 48 KB */
        for (uint32_t i = 0; i < 16; i++) {
            uint32_t c = i;
            for (int k = 0; k < 4; k++) {
                c = (c & 1u) ? (c >> 1) ^ 0xEDB88320u : c >> 1;
            }
            table[i] = c;
        }
        ready = true;
    }
    crc = ~crc;
    while (len--) {
        crc ^= *p++;
        crc = (crc >> 4) ^ table[crc & 0x0Fu];
        crc = (crc >> 4) ^ table[crc & 0x0Fu];
    }
    return ~crc;
}

static int inactive_index(void)
{
    return s_active == 0 ? 1 : 0;
}

/* Cheap sanity check: optional BOM / XML prolog / comments, then an <svg
 * root element somewhere, a closing '>' at the end, and no NUL bytes. Full
 * XML validation is the app's job; this catches wrong files (PNG, JSON...). */
static map_err_t validate_svg(const char *s, size_t len)
{
    size_t b = 0, e = len;
    if (len >= 3 && (uint8_t)s[0] == 0xEF && (uint8_t)s[1] == 0xBB && (uint8_t)s[2] == 0xBF) {
        b = 3;
    }
    while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) b++;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) e--;
    if (b == e) {
        return MAP_ERR_EMPTY;
    }
    if (s[b] != '<' || s[e - 1] != '>' || memchr(s, '\0', len) != NULL) {
        return MAP_ERR_NOT_SVG;
    }
    for (size_t i = b; i + 4 < e; i++) {
        if (s[i] == '<' && memcmp(s + i + 1, "svg", 3) == 0 &&
            (s[i + 4] == ' ' || s[i + 4] == '>' || s[i + 4] == '\n' ||
             s[i + 4] == '\r' || s[i + 4] == '\t' || s[i + 4] == '/')) {
            return MAP_OK;
        }
    }
    return MAP_ERR_NOT_SVG;
}

/* ------------------------------------------------------------------------- */

void map_store_init(void)
{
    s_active      = -1;
    s_up_idx      = -1;
    s_refs[0]     = s_refs[1] = 0;
    s_default_crc = crc32_update(0, DEFAULT_SVG, sizeof DEFAULT_SVG - 1);
    s_generation  = 1;
}

void map_store_acquire(map_view_t *v)
{
    v->ref = s_active;
    if (s_active < 0) {
        v->data = DEFAULT_SVG;
        v->len  = sizeof DEFAULT_SVG - 1;
    } else {
        v->data = s_buf[s_active];
        v->len  = s_len[s_active];
        s_refs[s_active]++;
    }
}

void map_store_release(map_view_t *v)
{
    if (v->ref >= 0 && s_refs[v->ref] > 0) {
        s_refs[v->ref]--;
    }
    v->ref  = -1;
    v->data = NULL;
    v->len  = 0;
}

map_err_t map_store_upload_begin(size_t len)
{
    if (len == 0) {
        return MAP_ERR_EMPTY;
    }
    if (len > MAP_SVG_MAX_BYTES) {
        return MAP_ERR_TOO_LARGE;
    }
    int idx = inactive_index();
    if (s_up_idx >= 0 || s_refs[idx] > 0) {
        return MAP_ERR_BUSY;
    }
    s_up_idx      = idx;
    s_up_expected = len;
    s_up_got      = 0;
    return MAP_OK;
}

char *map_store_upload_ptr(size_t *space)
{
    if (s_up_idx < 0) {
        *space = 0;
        return NULL;
    }
    *space = s_up_expected - s_up_got;
    return s_buf[s_up_idx] + s_up_got;
}

void map_store_upload_advance(size_t n)
{
    if (s_up_idx >= 0) {
        s_up_got += n;
        if (s_up_got > s_up_expected) s_up_got = s_up_expected;
    }
}

bool map_store_upload_active(void)
{
    return s_up_idx >= 0;
}

void map_store_upload_abort(void)
{
    s_up_idx = -1;
}

map_err_t map_store_upload_finish(void)
{
    if (s_up_idx < 0 || s_up_got != s_up_expected) {
        return MAP_ERR_NO_UPLOAD;
    }
    int idx  = s_up_idx;
    s_up_idx = -1;
    map_err_t e = validate_svg(s_buf[idx], s_up_got);
    if (e != MAP_OK) {
        return e;
    }
    s_len[idx] = s_up_got;
    s_crc[idx] = crc32_update(0, s_buf[idx], s_up_got);
    s_active   = idx;
    s_generation++;
    log_printf("[map] new floor plan: %lu bytes, crc %08lx\r\n",
               (unsigned long)s_len[idx], (unsigned long)s_crc[idx]);
    return MAP_OK;
}

void map_store_reset_default(void)
{
    if (s_active >= 0) {
        s_active = -1;
        s_generation++;
        log_printf("[map] reverted to the built-in floor plan\r\n");
    }
}

char *map_store_restore_buffer(void)
{
    return s_buf[0];
}

bool map_store_restore_commit(size_t len, uint32_t crc)
{
    if (len == 0 || len > MAP_SVG_MAX_BYTES || validate_svg(s_buf[0], len) != MAP_OK ||
        crc32_update(0, s_buf[0], len) != crc) {
        return false;
    }
    s_len[0] = len;
    s_crc[0] = crc;
    s_active = 0;
    s_generation++;
    return true;
}

bool     map_store_is_custom(void)     { return s_active >= 0; }
size_t   map_store_bytes(void)         { return s_active < 0 ? sizeof DEFAULT_SVG - 1 : s_len[s_active]; }
uint32_t map_store_crc(void)           { return s_active < 0 ? s_default_crc : s_crc[s_active]; }
uint32_t map_store_generation(void)    { return s_generation; }

const char *map_store_err_str(map_err_t e)
{
    switch (e) {
    case MAP_OK:            return "ok";
    case MAP_ERR_BUSY:      return "map store busy, retry in a few seconds";
    case MAP_ERR_TOO_LARGE: return "SVG too large";
    case MAP_ERR_EMPTY:     return "empty body";
    case MAP_ERR_NOT_SVG:   return "body is not an SVG document";
    case MAP_ERR_NO_UPLOAD: return "incomplete upload";
    }
    return "?";
}
