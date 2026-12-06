/**
 * @file    map_store.c
 * @brief   Floor registry + per-floor SVG store (buffer pool). See map_store.h.
 */
#include "map_store.h"

#include "debug_log.h"
#include "event_log.h"

#include <stdio.h>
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

/* In D2 SRAM (cacheable, CPU only) to keep AXI SRAM free; see linker script. */
static char         s_buf[MAP_POOL_BUFFERS][MAP_FLOOR_SVG_MAX_BYTES] __attribute__((section(".d2_bss"), aligned(32)));
static int          s_refs[MAP_POOL_BUFFERS];
static floor_info_t s_floors[MAX_FLOORS];
static uint32_t     s_default_crc;
static uint32_t     s_generation;

static int          s_up_buf = -1;   /* buffer receiving an upload, -1 = none */
static int          s_up_floor;
static bool         s_up_has_name;
static char         s_up_name[FLOOR_NAME_MAX + 1];
static size_t       s_up_expected;
static size_t       s_up_got;

static int          s_restore_buf = -1; /* boot only: nothing allocates between buffer + commit */

static char         s_scratch[1536];  /* fallback rendering for len/crc */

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


static bool buf_assigned(int b)
{
    for (int i = 0; i < MAX_FLOORS; i++) {
        if (s_floors[i].active && s_floors[i].buf == b) return true;
    }
    return false;
}

/* A pool buffer nobody uses or reads. */
static int free_buffer(void)
{
    for (int b = 0; b < MAP_POOL_BUFFERS; b++) {
        if (s_refs[b] == 0 && b != s_up_buf && !buf_assigned(b)) {
            return b;
        }
    }
    return -1;
}

/* Copy a UTF-8 display name: control characters -> ' ', cut at a code-point
 * boundary, leading/trailing blanks removed. */
static void copy_floor_name(char *dst, const char *src)
{
    while (*src == ' ') src++;
    size_t n = strlen(src);
    if (n > FLOOR_NAME_MAX) {
        n = FLOOR_NAME_MAX;
        while (n > 0 && ((unsigned char)src[n] & 0xC0u) == 0x80u) n--;
    }
    while (n > 0 && src[n - 1] == ' ') n--;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)src[i];
        dst[i] = (c < 0x20u || c == 0x7Fu) ? ' ' : (char)c;
    }
    dst[n] = '\0';
}

void map_store_default_name(int number, char *out, size_t cap)
{
    if (number == 0) {
        snprintf(out, cap, "Ground Floor");
    } else if (number < 0) {
        snprintf(out, cap, "Basement %d", -number);
    } else {
        snprintf(out, cap, "Floor %d", number);
    }
}

/* Append s to buf with XML escaping. */
static size_t xml_text(char *buf, size_t pos, size_t cap, const char *s)
{
    for (; *s != '\0'; s++) {
        const char *rep = NULL;
        switch (*s) {
        case '&':  rep = "&amp;";  break;
        case '<':  rep = "&lt;";   break;
        case '>':  rep = "&gt;";   break;
        case '"':  rep = "&quot;"; break;
        case '\'': rep = "&#39;";  break;
        default: break;
        }
        size_t n = rep ? strlen(rep) : 1u;
        if (pos + n >= cap) return cap;
        if (rep) memcpy(buf + pos, rep, n); else buf[pos] = *s;
        pos += n;
    }
    buf[pos] = '\0';
    return pos;
}

int map_store_fallback_svg(int number, const char *name, char *buf, size_t cap)
{
    char   label[12];
    size_t n;
    int    k;

    if (number < 0) snprintf(label, sizeof label, "B%d", -number);
    else            snprintf(label, sizeof label, "%d", number);

    k = snprintf(buf, cap,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 800 600\" width=\"800\" height=\"600\">\n"
        "<title>Floor %d (no map uploaded)</title>\n"
        "<rect x=\"0\" y=\"0\" width=\"800\" height=\"600\" fill=\"#f6f8fa\"/>\n"
        "<rect x=\"20\" y=\"20\" width=\"760\" height=\"560\" fill=\"#ffffff\" stroke=\"#57606a\" "
        "stroke-width=\"4\" stroke-dasharray=\"16 10\"/>\n"
        "<g font-family=\"sans-serif\" fill=\"#8c959f\" text-anchor=\"middle\">\n"
        "<text x=\"400\" y=\"260\" font-size=\"120\" font-weight=\"700\">%s</text>\n"
        "<text x=\"400\" y=\"320\" font-size=\"26\">",
        number, label);
    if (k < 0 || (size_t)k >= cap) return -1;
    n = xml_text(buf, (size_t)k, cap, name);
    if (n >= cap) return -1;
    k = snprintf(buf + n, cap - n,
        "</text>\n"
        "<text x=\"400\" y=\"360\" font-size=\"14\">No floor plan yet - upload one with "
        "POST /api/map?floor=%d</text>\n"
        "</g>\n"
        "</svg>\n", number);
    if (k < 0 || (size_t)k >= cap - n) return -1;
    return (int)(n + (size_t)k);
}

/* Recompute what a floor without an uploaded map serves. */
static void update_fallback(floor_info_t *f)
{
    if (f->number == 0) {
        f->fb_len = sizeof DEFAULT_SVG - 1;
        f->fb_crc = s_default_crc;
        return;
    }
    int n = map_store_fallback_svg(f->number, f->name, s_scratch, sizeof s_scratch);
    f->fb_len = n > 0 ? (uint32_t)n : 0u;
    f->fb_crc = n > 0 ? crc32_update(0, s_scratch, (size_t)n) : 0u;
}

static floor_info_t *floor_by_number(int number)
{
    for (int i = 0; i < MAX_FLOORS; i++) {
        if (s_floors[i].active && s_floors[i].number == number) return &s_floors[i];
    }
    return NULL;
}

/* ------------------------------------------------------------------------- */

void map_store_init(void)
{
    memset(s_floors, 0, sizeof s_floors);
    memset(s_refs, 0, sizeof s_refs);
    s_up_buf      = -1;
    s_restore_buf = -1;
    s_default_crc = crc32_update(0, DEFAULT_SVG, sizeof DEFAULT_SVG - 1);
    for (int i = 0; i < MAX_FLOORS; i++) {
        floor_info_t *f = &s_floors[i];
        f->number = (int8_t)i;               /* default numbering 0, 1, 2 ... */
        f->buf    = -1;
        map_store_default_name(i, f->name, sizeof f->name);
    }
    s_floors[0].active = true;               /* ground floor always exists at boot */
    update_fallback(&s_floors[0]);
    s_generation++;
}

bool map_store_floor_number_ok(int number)
{
    return number >= FLOOR_NUMBER_MIN && number <= FLOOR_NUMBER_MAX;
}

int map_store_floor_find(int number)
{
    floor_info_t *f = floor_by_number(number);
    return f ? (int)(f - s_floors) : -1;
}

int map_store_floor_ensure(int number, map_err_t *err)
{
    int slot = map_store_floor_find(number);
    if (slot >= 0) return slot;
    if (!map_store_floor_number_ok(number)) {
        if (err) *err = MAP_ERR_BAD_FLOOR;
        return -1;
    }
    /* Prefer the slot whose default number matches (keeps slot == floor for
     * the common 0..MAX_FLOORS-1 case), else any inactive slot. */
    int pick = -1;
    for (int i = 0; i < MAX_FLOORS; i++) {
        if (!s_floors[i].active) {
            if (i == number) { pick = i; break; }
            if (pick < 0) pick = i;
        }
    }
    if (pick < 0) {
        if (err) *err = MAP_ERR_NO_SLOT;
        return -1;
    }
    floor_info_t *f = &s_floors[pick];
    memset(f, 0, sizeof *f);
    f->active = true;
    f->number = (int8_t)number;
    f->buf    = -1;
    map_store_default_name(number, f->name, sizeof f->name);
    update_fallback(f);
    s_generation++;
    log_printf("[map] floor %d \"%s\" registered (slot %d)\r\n", number, f->name, pick);
    event_log_add(EV_INFO, "floor", EV_NO_ROOM, number, "Floor %d \"%s\" added", number, f->name);
    return pick;
}

const floor_info_t *map_store_floor_at(int slot)
{
    return (slot >= 0 && slot < MAX_FLOORS) ? &s_floors[slot] : NULL;
}

const floor_info_t *map_store_floor(int number)
{
    return floor_by_number(number);
}

int map_store_floor_count(void)
{
    int n = 0;
    for (int i = 0; i < MAX_FLOORS; i++) n += s_floors[i].active ? 1 : 0;
    return n;
}

int map_store_floor_order(int8_t *out)
{
    int n = 0;
    for (int i = 0; i < MAX_FLOORS; i++) {
        if (!s_floors[i].active) continue;
        int j = n++;
        while (j > 0 && s_floors[out[j - 1]].number > s_floors[i].number) {
            out[j] = out[j - 1];
            j--;
        }
        out[j] = (int8_t)i;
    }
    return n;
}

int map_store_default_floor(void)
{
    if (floor_by_number(0) != NULL) return 0;
    int8_t order[MAX_FLOORS];
    int    n = map_store_floor_order(order);
    return n > 0 ? s_floors[order[0]].number : 0;
}

map_err_t map_store_floor_rename(int number, const char *name)
{
    floor_info_t *f = floor_by_number(number);
    if (f == NULL) return MAP_ERR_UNKNOWN_FLOOR;
    char tmp[FLOOR_NAME_MAX + 1];
    copy_floor_name(tmp, name);
    if (tmp[0] == '\0') map_store_default_name(number, tmp, sizeof tmp);
    if (strcmp(tmp, f->name) != 0) {
        event_log_add(EV_INFO, "floor", EV_NO_ROOM, number, "Floor %d renamed from \"%s\" to \"%s\"",
                      number, f->name, tmp);
        memcpy(f->name, tmp, sizeof f->name);
        update_fallback(f);
        s_generation++;
    }
    return MAP_OK;
}

map_err_t map_store_floor_remove(int number)
{
    floor_info_t *f = floor_by_number(number);
    if (f == NULL) return MAP_ERR_UNKNOWN_FLOOR;
    if (map_store_floor_count() <= 1) return MAP_ERR_LAST_FLOOR;
    f->active = false;                     /* its buffer is freed once unreferenced */
    f->buf    = -1;
    f->has_custom_map = false;
    s_generation++;
    log_printf("[map] floor %d removed\r\n", number);
    event_log_add(EV_WARN, "floor", EV_NO_ROOM, number, "Floor %d \"%s\" deleted", number, f->name);
    return MAP_OK;
}

/* ---- SVG access ---------------------------------------------------------- */

bool map_store_acquire(int number, map_view_t *v)
{
    floor_info_t *f = floor_by_number(number);
    v->ref  = -1;
    v->data = NULL;
    v->len  = 0;
    if (f == NULL) return false;
    if (f->has_custom_map && f->buf >= 0) {
        v->ref  = f->buf;
        v->data = s_buf[f->buf];
        v->len  = f->svg_len;
        s_refs[f->buf]++;
    } else if (f->number == 0) {
        v->data = DEFAULT_SVG;
        v->len  = sizeof DEFAULT_SVG - 1;
    }
    return true;
}

void map_store_release(map_view_t *v)
{
    if (v->ref >= 0 && v->ref < MAP_POOL_BUFFERS && s_refs[v->ref] > 0) {
        s_refs[v->ref]--;
    }
    v->ref  = -1;
    v->data = NULL;
    v->len  = 0;
}

size_t map_store_bytes(int number)
{
    const floor_info_t *f = floor_by_number(number);
    if (f == NULL) return 0;
    return f->has_custom_map ? f->svg_len : f->fb_len;
}

uint32_t map_store_crc(int number)
{
    const floor_info_t *f = floor_by_number(number);
    if (f == NULL) return 0;
    return f->has_custom_map ? f->svg_crc : f->fb_crc;
}

/* ---- uploads ------------------------------------------------------------- */

map_err_t map_store_upload_begin(int number, const char *name, size_t len)
{
    if (!map_store_floor_number_ok(number)) return MAP_ERR_BAD_FLOOR;
    if (len == 0) return MAP_ERR_EMPTY;
    if (len > MAP_FLOOR_SVG_MAX_BYTES) return MAP_ERR_TOO_LARGE;
    if (floor_by_number(number) == NULL && map_store_floor_count() >= MAX_FLOORS) {
        return MAP_ERR_NO_SLOT;
    }
    if (s_up_buf >= 0) return MAP_ERR_BUSY;
    int b = free_buffer();
    if (b < 0) return MAP_ERR_BUSY;
    s_up_buf      = b;
    s_up_floor    = number;
    s_up_has_name = name != NULL;
    if (name != NULL) copy_floor_name(s_up_name, name);
    s_up_expected = len;
    s_up_got      = 0;
    return MAP_OK;
}

char *map_store_upload_ptr(size_t *space)
{
    if (s_up_buf < 0) {
        *space = 0;
        return NULL;
    }
    *space = s_up_expected - s_up_got;
    return s_buf[s_up_buf] + s_up_got;
}

void map_store_upload_advance(size_t n)
{
    if (s_up_buf >= 0) {
        s_up_got += n;
        if (s_up_got > s_up_expected) s_up_got = s_up_expected;
    }
}

bool map_store_upload_active(void)
{
    return s_up_buf >= 0;
}

void map_store_upload_abort(void)
{
    s_up_buf = -1;
}

map_err_t map_store_upload_finish(int *number_out)
{
    if (s_up_buf < 0 || s_up_got != s_up_expected) {
        return MAP_ERR_NO_UPLOAD;
    }
    int b    = s_up_buf;
    s_up_buf = -1;
    if (number_out) *number_out = s_up_floor;
    map_err_t e = validate_svg(s_buf[b], s_up_got);
    if (e != MAP_OK) return e;
    int slot = map_store_floor_ensure(s_up_floor, &e);
    if (slot < 0) return e;
    floor_info_t *f = &s_floors[slot];
    if (s_up_has_name && s_up_name[0] != '\0') {
        memcpy(f->name, s_up_name, sizeof f->name);
        update_fallback(f);
    }
    f->buf            = (int8_t)b;          /* old buffer is free once unreferenced */
    f->svg_len        = (uint32_t)s_up_got;
    f->svg_crc        = crc32_update(0, s_buf[b], s_up_got);
    f->has_custom_map = true;
    s_generation++;
    event_log_add(EV_INFO, "map", EV_NO_ROOM, f->number, "New floor plan for \"%s\" (%lu bytes)",
                  f->name, (unsigned long)f->svg_len);
    log_printf("[map] floor %d \"%s\": new floor plan, %lu bytes, crc %08lx\r\n", f->number,
               f->name, (unsigned long)f->svg_len, (unsigned long)f->svg_crc);
    return MAP_OK;
}

map_err_t map_store_reset_default(int number)
{
    floor_info_t *f = floor_by_number(number);
    if (f == NULL) return MAP_ERR_UNKNOWN_FLOOR;
    if (f->has_custom_map) {
        f->has_custom_map = false;
        f->buf            = -1;
        f->svg_len        = 0;
        f->svg_crc        = 0;
        s_generation++;
        log_printf("[map] floor %d: reverted to the placeholder plan\r\n", number);
        event_log_add(EV_INFO, "map", EV_NO_ROOM, number, "Floor plan of \"%s\" removed (placeholder shown)", f->name);
    }
    return MAP_OK;
}

/* ---- boot-time restore --------------------------------------------------- */

char *map_store_restore_buffer(void)
{
    s_restore_buf = -1;
    int b = free_buffer();
    if (b < 0) return NULL;
    s_restore_buf = b;
    return s_buf[b];
}

bool map_store_restore_commit(int number, size_t len, uint32_t crc)
{
    int b = s_restore_buf;
    s_restore_buf = -1;
    floor_info_t *f = floor_by_number(number);
    if (b < 0 || f == NULL || len == 0 || len > MAP_FLOOR_SVG_MAX_BYTES ||
        validate_svg(s_buf[b], len) != MAP_OK || crc32_update(0, s_buf[b], len) != crc) {
        return false;
    }
    f->buf            = (int8_t)b;
    f->svg_len        = (uint32_t)len;
    f->svg_crc        = crc;
    f->has_custom_map = true;
    s_generation++;
    return true;
}

uint32_t map_store_generation(void) { return s_generation; }

const char *map_store_err_str(map_err_t e)
{
    switch (e) {
    case MAP_OK:                return "ok";
    case MAP_ERR_BUSY:          return "map store busy, retry in a few seconds";
    case MAP_ERR_TOO_LARGE:     return "SVG too large";
    case MAP_ERR_EMPTY:         return "empty body";
    case MAP_ERR_NOT_SVG:       return "body is not an SVG document";
    case MAP_ERR_NO_UPLOAD:     return "incomplete upload";
    case MAP_ERR_BAD_FLOOR:     return "floor number out of range";
    case MAP_ERR_NO_SLOT:       return "all floor slots in use (MAX_FLOORS)";
    case MAP_ERR_UNKNOWN_FLOOR: return "unknown floor";
    case MAP_ERR_LAST_FLOOR:    return "the last floor cannot be removed";
    }
    return "?";
}
