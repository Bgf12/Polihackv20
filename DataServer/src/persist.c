/**
 * @file    persist.c
 * @brief   Flash persistence of floors, per-floor SVGs + room layout. See persist.h.
 *
 * STM32H753 flash notes:
 *  - Programming unit is a 256-bit (32-byte) flash word, written once after
 *    erase (HAL_FLASH_Program(FLASH_TYPEPROGRAM_FLASHWORD, ...)).
 *  - The persistence sectors are in bank 2; the firmware runs from bank 1
 *    (the linker script stops FLASH at 1536 KB), so erasing/programming never
 *    stalls instruction fetch and interrupts can stay enabled.
 *  - The data cache may hold stale lines of the sector after erase/program:
 *    they are invalidated before reading back.
 *  - A word whose programming was cut by a power loss can hold a double ECC
 *    error, and reading it raises a bus fault. Boot-time reads of the
 *    sectors therefore run with FAULTMASK + CCR.BFHFNMIGN and check the
 *    DBECCERR flag instead of faulting (otherwise: reset loop).
 *
 * Format history:
 *  - v1 ("RGW1", firmware 1.0 single-map): one SVG + 48-byte layout records,
 *    one image per sector in bank 2 sectors 6 / 7. Read once at boot and
 *    migrated (map -> floor 0, every room -> floor 0), then rewritten as v2.
 *  - v2 ("RGW2"): see persist.h.
 */
#include "persist.h"

#include "app_config.h"
#include "debug_log.h"
#include "event_log.h"
#include "map_store.h"
#include "room_state.h"

#include "stm32h7xx_hal.h"

#include <stdio.h>
#include <string.h>

#if ENABLE_FLASH_PERSIST

#define PERSIST_MAGIC        0x32574752u   /* "RGW2" */
#define PERSIST_VERSION      2u
#define WORD                 32u           /* flash word */
#define OFF_FLOORS           0x0020u
#define OFF_LAYOUT           0x0200u
#define OFF_SVG              0x1000u
#define IMAGE_SIZE           ((uint32_t)PERSIST_SECTORS_PER_IMAGE * FLASH_SECTOR_SIZE)
#define WORDS_PER_POLL       16u           /* ~1-2 ms of programming per call */
#define RETRY_AFTER_ERROR_MS 30000u

#define ROUND_WORD(n)        (((uint32_t)(n) + WORD - 1u) & ~(WORD - 1u))

/* v1 (migration only) */
#define V1_MAGIC             0x31574752u   /* "RGW1" */
#define V1_OFF_LAYOUT        0x0020u
#define V1_OFF_SVG           0x0800u
#define V1_SVG_MAX           (48u * 1024u)
#define V1_SECTOR_A          6
#define V1_SECTOR_B          7

#define FLOOR_F_CUSTOM       0x01u

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint8_t  floor_count;
    uint8_t  layout_count;
    uint32_t seq;
    uint32_t floors_crc;
    uint32_t layout_crc;
    uint32_t svg_end;     /* end offset of the SVG area (image bytes used) */
    uint32_t reserved;
    uint32_t hdr_crc;     /* CRC32 of the 28 bytes above */
} persist_hdr_t;

typedef struct {
    int8_t   number;
    uint8_t  flags;       /* FLOOR_F_* */
    uint8_t  reserved[2];
    uint32_t svg_off;     /* from the image start */
    uint32_t svg_len;     /* 0 = placeholder */
    uint32_t svg_crc;
    char     name[24];
    uint8_t  reserved2[8];
} floor_rec_t;

typedef struct {          /* v1 header */
    uint32_t magic;
    uint16_t version;
    uint16_t layout_count;
    uint32_t seq;
    uint32_t svg_len;
    uint32_t svg_crc;
    uint32_t layout_crc;
    uint32_t reserved;
    uint32_t hdr_crc;
} v1_hdr_t;

typedef struct {          /* v1 layout record */
    uint32_t room_id;
    float    x, y;
    uint8_t  flags;
    char     name[33];
    uint8_t  reserved[2];
} v1_layout_rec_t;

_Static_assert(sizeof(persist_hdr_t) == WORD, "header must be one flash word");
_Static_assert(sizeof(v1_hdr_t) == WORD, "v1 header is one flash word");
_Static_assert(sizeof(floor_rec_t) == 48, "floor_rec_t is a flash format");
_Static_assert(sizeof(v1_layout_rec_t) == 48, "v1 layout record is 48 bytes");
_Static_assert(FLOOR_NAME_MAX + 1 <= 24, "floor name does not fit the flash record");
_Static_assert(OFF_FLOORS + MAX_FLOORS * sizeof(floor_rec_t) <= OFF_LAYOUT, "floor table too large");
_Static_assert(OFF_LAYOUT + ROOM_MAX_ROOMS * sizeof(room_layout_rec_t) <= OFF_SVG,
               "room layout does not fit before the SVG area");
_Static_assert(ROOM_MAX_ROOMS <= 255, "layout_count is 8 bits");
_Static_assert(OFF_SVG + MAX_FLOORS * ROUND_WORD(MAP_FLOOR_SVG_MAX_BYTES) <= IMAGE_SIZE,
               "MAX_FLOORS x MAP_FLOOR_SVG_MAX_BYTES does not fit in one flash image");
_Static_assert(PERSIST_SECTORS_PER_IMAGE >= 1 &&
               PERSIST_SECTOR_A + PERSIST_SECTORS_PER_IMAGE <= 8 &&
               PERSIST_SECTOR_B + PERSIST_SECTORS_PER_IMAGE <= 8 &&
               (PERSIST_SECTOR_A + PERSIST_SECTORS_PER_IMAGE <= PERSIST_SECTOR_B ||
                PERSIST_SECTOR_B + PERSIST_SECTORS_PER_IMAGE <= PERSIST_SECTOR_A),
               "bad / overlapping persistence sectors");

typedef enum {
    PS_IDLE,
    PS_ERASING,
    PS_PROGRAM,
    PS_DRAIN,   /* save aborted during erase: wait for the hardware, then idle */
} pstate_t;

static const int   s_first_sector[2] = {PERSIST_SECTOR_A, PERSIST_SECTOR_B};

static pstate_t    s_state;
static int         s_cur = -1;         /* image (0 = A, 1 = B) holding the newest data */
static int         s_target;
static int         s_erase_next;       /* sectors of the target image erased so far */
static uint32_t    s_seq;
static uint32_t    s_saves, s_errors;
static const char *s_last_error = "";
static uint32_t    s_retry_at;
static bool        s_force_save;       /* migrated from v1: rewrite as v2 */

/* change tracking */
static uint32_t    s_seen_layout, s_seen_map;
static uint32_t    s_saved_layout, s_saved_map;
static uint32_t    s_snap_layout, s_snap_map;
static uint32_t    s_last_change;

/* image being written (or read at boot) */
static persist_hdr_t     s_hdr;
static floor_rec_t       s_floors[MAX_FLOORS];
static room_layout_rec_t s_layout[ROOM_MAX_ROOMS];
static map_view_t        s_views[MAX_FLOORS];
static uint32_t          s_off;
static uint32_t          s_wbuf[WORD / 4] __attribute__((aligned(32)));

static inline uint32_t image_addr(int img)
{
    return FLASH_BANK2_BASE + (uint32_t)s_first_sector[img] * FLASH_SECTOR_SIZE;
}

static inline uint32_t sector_addr(int sector)
{
    return FLASH_BANK2_BASE + (uint32_t)sector * FLASH_SECTOR_SIZE;
}

static uint32_t floors_bytes(void) { return (uint32_t)s_hdr.floor_count * sizeof(floor_rec_t); }
static uint32_t layout_bytes(void) { return (uint32_t)s_hdr.layout_count * sizeof(room_layout_rec_t); }

static void release_views(void)
{
    for (int i = 0; i < MAX_FLOORS; i++) {
        map_store_release(&s_views[i]);
    }
}

/* ---- Fault-tolerant read (see file header) ------------------------------ */

#define ECC_FLAGS_BANK2 (FLASH_FLAG_SNECCERR_BANK2 | FLASH_FLAG_DBECCERR_BANK2)

static bool flash_safe_read(void *dst, uint32_t addr, size_t len)
{
    uint32_t ccr = SCB->CCR;

    SCB_InvalidateDCache_by_Addr((void *)(addr & ~31u), (int32_t)(ROUND_WORD(len) + 32u));
    __HAL_FLASH_CLEAR_FLAG_BANK2(ECC_FLAGS_BANK2);
    __set_FAULTMASK(1);
    SCB->CCR = ccr | SCB_CCR_BFHFNMIGN_Msk;
    __DSB();
    __ISB();
    const volatile uint8_t *src = (const volatile uint8_t *)addr;
    uint8_t                *d   = (uint8_t *)dst;
    for (size_t i = 0; i < len; i++) {
        d[i] = src[i];
    }
    __DSB();
    SCB->CCR = ccr;
    __DSB();
    __ISB();
    __set_FAULTMASK(0);
    bool bad = __HAL_FLASH_GET_FLAG_BANK2(FLASH_FLAG_DBECCERR_BANK2);
    __HAL_FLASH_CLEAR_FLAG_BANK2(ECC_FLAGS_BANK2);
    return !bad;
}

static bool header_valid(const persist_hdr_t *h)
{
    return h->magic == PERSIST_MAGIC && h->version == PERSIST_VERSION &&
           h->hdr_crc == crc32_update(0, h, offsetof(persist_hdr_t, hdr_crc)) &&
           h->floor_count >= 1 && h->floor_count <= MAX_FLOORS &&
           h->layout_count <= ROOM_MAX_ROOMS && h->svg_end >= OFF_SVG && h->svg_end <= IMAGE_SIZE;
}

/* Attach the floors of s_floors[] to map_store, reading SVGs from base. */
static bool restore_floors(uint32_t base, int count)
{
    bool have_ground = false;
    for (int i = 0; i < count; i++) {
        have_ground |= s_floors[i].number == 0;
    }
    for (int i = 0; i < count; i++) {
        const floor_rec_t *f = &s_floors[i];
        char name[sizeof f->name];
        memcpy(name, f->name, sizeof name);
        name[sizeof name - 1] = '\0';
        if (map_store_floor_ensure(f->number, NULL) < 0) {
            return false;
        }
        if (i == 0 && !have_ground) {
            map_store_floor_remove(0);   /* the user had deleted the ground floor */
        }
        map_store_floor_rename(f->number, name);
        if (f->flags & FLOOR_F_CUSTOM) {
            char *dst = map_store_restore_buffer();
            if (dst == NULL || f->svg_len == 0 || f->svg_len > MAP_FLOOR_SVG_MAX_BYTES ||
                f->svg_off < OFF_SVG || f->svg_off + f->svg_len > IMAGE_SIZE ||
                !flash_safe_read(dst, base + f->svg_off, f->svg_len) ||
                !map_store_restore_commit(f->number, f->svg_len, f->svg_crc)) {
                return false;
            }
        }
    }
    return true;
}

/* Load one v2 image completely; false (and map_store reset) if anything
 * does not check out. */
static bool load_image(int img, const persist_hdr_t *h, uint32_t now_ms)
{
    uint32_t base = image_addr(img);
    size_t   fb   = (size_t)h->floor_count * sizeof(floor_rec_t);
    size_t   lb   = (size_t)h->layout_count * sizeof(room_layout_rec_t);

    if (!flash_safe_read(s_floors, base + OFF_FLOORS, fb) ||
        crc32_update(0, s_floors, fb) != h->floors_crc ||
        !flash_safe_read(s_layout, base + OFF_LAYOUT, lb) ||
        crc32_update(0, s_layout, lb) != h->layout_crc) {
        return false;
    }
    if (!restore_floors(base, h->floor_count)) {
        map_store_init();
        return false;
    }
    room_state_import_layout(s_layout, h->layout_count, now_ms);
    return true;
}

/* Firmware 1.0 image: one map + rooms, all on floor 0. */
static bool migrate_v1(uint32_t now_ms)
{
    const int sectors[2] = {V1_SECTOR_A, V1_SECTOR_B};
    v1_hdr_t  h[2];
    bool      ok[2];

    for (int i = 0; i < 2; i++) {
        ok[i] = flash_safe_read(&h[i], sector_addr(sectors[i]), sizeof h[i]) &&
                h[i].magic == V1_MAGIC && h[i].version == 1u &&
                h[i].hdr_crc == crc32_update(0, &h[i], offsetof(v1_hdr_t, hdr_crc)) &&
                h[i].svg_len <= V1_SVG_MAX && h[i].layout_count <= ROOM_MAX_ROOMS;
    }
    int order[2] = {0, 1};
    if (ok[0] && ok[1] && (int32_t)(h[1].seq - h[0].seq) > 0) {
        order[0] = 1;
        order[1] = 0;
    }
    for (int k = 0; k < 2; k++) {
        int i = order[k];
        if (!ok[i]) continue;
        uint32_t        base = sector_addr(sectors[i]);
        v1_layout_rec_t old;
        uint32_t        crc  = 0;
        bool            good = true;

        for (uint16_t r = 0; r < h[i].layout_count && good; r++) {
            good = flash_safe_read(&old, base + V1_OFF_LAYOUT + r * sizeof old, sizeof old);
            crc  = crc32_update(crc, &old, sizeof old);
            room_layout_rec_t *n = &s_layout[r];
            memset(n, 0, sizeof *n);
            n->room_id = old.room_id;
            n->x       = old.x;
            n->y       = old.y;
            n->flags   = old.flags & (ROOM_LAYOUT_F_COORDS | ROOM_LAYOUT_F_NAME);
            memcpy(n->name, old.name, sizeof n->name);
        }
        if (!good || crc != h[i].layout_crc) {
            continue;
        }
        if (h[i].svg_len > 0) {
            char *dst = map_store_restore_buffer();
            if (h[i].svg_len > MAP_FLOOR_SVG_MAX_BYTES || dst == NULL ||
                !flash_safe_read(dst, base + V1_OFF_SVG, h[i].svg_len) ||
                !map_store_restore_commit(0, h[i].svg_len, h[i].svg_crc)) {
                log_printf("[persist] v1 map (%lu B) could not be migrated (per-floor limit %lu B)\r\n",
                           (unsigned long)h[i].svg_len, (unsigned long)MAP_FLOOR_SVG_MAX_BYTES);
            }
        }
        room_state_import_layout(s_layout, h[i].layout_count, now_ms);
        log_printf("[persist] migrated v1 image #%lu (sector %d) to floor 0: %u placed rooms\r\n",
                   (unsigned long)h[i].seq, sectors[i], (unsigned)h[i].layout_count);
        return true;
    }
    return false;
}

void persist_init(uint32_t now_ms)
{
    persist_hdr_t h[2];
    bool          ok[2];

    for (int i = 0; i < MAX_FLOORS; i++) s_views[i].ref = -1;
    event_log_mute(true);   /* restoring is not a series of user changes */
    for (int i = 0; i < 2; i++) {
        ok[i] = flash_safe_read(&h[i], image_addr(i), sizeof h[i]) && header_valid(&h[i]);
    }
    /* newest first (sequence compare is wrap-around safe) */
    int order[2] = {0, 1};
    if (ok[0] && ok[1] && (int32_t)(h[1].seq - h[0].seq) > 0) {
        order[0] = 1;
        order[1] = 0;
    }
    for (int k = 0; k < 2; k++) {
        int i = order[k];
        if (!ok[i]) {
            continue;
        }
        if (load_image(i, &h[i], now_ms)) {
            s_cur = i;
            s_seq = h[i].seq;
            log_printf("[persist] restored image #%lu from bank 2 sectors %d-%d: %u floor(s), %u placed rooms\r\n",
                       (unsigned long)s_seq, s_first_sector[i], s_first_sector[i] + PERSIST_SECTORS_PER_IMAGE - 1,
                       (unsigned)h[i].floor_count, (unsigned)h[i].layout_count);
            break;
        }
        log_printf("[persist] image at sector %d is corrupt, ignored\r\n", s_first_sector[i]);
    }
    if (s_cur < 0) {
        if (migrate_v1(now_ms)) {
            s_force_save = true;
        } else {
            log_printf("[persist] no saved floors/layout, using defaults\r\n");
        }
    }
    s_seen_layout = s_saved_layout = room_state_layout_counter();
    s_seen_map    = s_saved_map    = map_store_generation();
    event_log_mute(false);
    {
        size_t n = 0, placed = 0;
        const room_t *t = room_state_get_table(&n);
        for (size_t i = 0; i < n; i++) placed += t[i].in_use ? 1u : 0u;
        if (s_cur >= 0 || s_force_save) {
            event_log_add(EV_INFO, "system", EV_NO_ROOM, EV_NO_FLOOR,
                          "Restored from flash: %d floor(s), %u placed/named room(s)%s",
                          map_store_floor_count(), (unsigned)placed, s_force_save ? " (migrated from 1.0)" : "");
        } else {
            event_log_add(EV_INFO, "system", EV_NO_ROOM, EV_NO_FLOOR, "No saved floors or layout in flash");
        }
    }
}

/* ---- Save state machine -------------------------------------------------- */

static void save_fail(const char *why, uint32_t now_ms)
{
    s_errors++;
    s_last_error = why;
    s_retry_at   = now_ms + RETRY_AFTER_ERROR_MS;
    release_views();
    HAL_FLASH_Lock();
    s_state = PS_IDLE;
    event_log_add(EV_WARN, "flash", EV_NO_ROOM, EV_NO_FLOOR, "Saving to flash failed (%s), retry in %lu s",
                  why, (unsigned long)(RETRY_AFTER_ERROR_MS / 1000u));
    log_printf("[persist] save failed: %s (FLASH SR2=0x%08lx), retry in %lu s\r\n", why,
               (unsigned long)FLASH->SR2, (unsigned long)(RETRY_AFTER_ERROR_MS / 1000u));
}

static void erase_sector(int sector)
{
    FLASH_Erase_Sector((uint32_t)sector, FLASH_BANK_2, FLASH_VOLTAGE_RANGE_3);
}

static void save_start(uint32_t now_ms)
{
    int8_t   order[MAX_FLOORS];
    int      nf;
    uint32_t off = OFF_SVG;

    s_snap_layout = s_seen_layout;
    s_snap_map    = s_seen_map;
    s_target      = (s_cur == 0) ? 1 : 0;

    memset(&s_hdr, 0, sizeof s_hdr);
    memset(s_floors, 0xFF, sizeof s_floors);
    s_hdr.layout_count = (uint8_t)room_state_export_layout(s_layout, ROOM_MAX_ROOMS);
    s_hdr.layout_crc   = crc32_update(0, s_layout, layout_bytes());

    nf = map_store_floor_order(order);
    for (int k = 0; k < nf; k++) {
        const floor_info_t *f = map_store_floor_at(order[k]);
        floor_rec_t        *r = &s_floors[k];
        memset(r, 0, sizeof *r);
        r->number = f->number;
        memcpy(r->name, f->name, sizeof f->name);
        if (f->has_custom_map) {
            map_store_acquire(f->number, &s_views[k]);   /* held until the save ends */
            r->flags   = FLOOR_F_CUSTOM;
            r->svg_off = off;
            r->svg_len = (uint32_t)s_views[k].len;
            r->svg_crc = f->svg_crc;
            off += ROUND_WORD(r->svg_len);
        }
    }
    s_hdr.floor_count = (uint8_t)nf;
    s_hdr.floors_crc  = crc32_update(0, s_floors, floors_bytes());
    s_hdr.magic       = PERSIST_MAGIC;
    s_hdr.version     = PERSIST_VERSION;
    s_hdr.seq         = s_seq + 1u;
    s_hdr.svg_end     = off;
    s_hdr.reserved    = 0xFFFFFFFFu;
    s_hdr.hdr_crc     = crc32_update(0, &s_hdr, offsetof(persist_hdr_t, hdr_crc));

    HAL_FLASH_Unlock();
    __HAL_FLASH_CLEAR_FLAG_BANK2(FLASH_FLAG_ALL_ERRORS_BANK2);
    if (FLASH->SR2 & (FLASH_SR_BSY | FLASH_SR_QW | FLASH_SR_WBNE)) {
        save_fail("flash bank 2 busy", now_ms);
        return;
    }
    s_erase_next = 1;
    erase_sector(s_first_sector[s_target]);
    s_state = PS_ERASING;
    log_printf("[persist] saving image #%lu to sectors %d-%d (%u floor(s), %lu B of maps, %u placed rooms)...\r\n",
               (unsigned long)s_hdr.seq, s_first_sector[s_target],
               s_first_sector[s_target] + PERSIST_SECTORS_PER_IMAGE - 1, (unsigned)nf,
               (unsigned long)(off - OFF_SVG), (unsigned)s_hdr.layout_count);
}

static bool erase_done(void)
{
    if (FLASH->SR2 & (FLASH_SR_BSY | FLASH_SR_QW | FLASH_SR_WBNE)) {
        return false;
    }
    FLASH->CR2 &= ~(FLASH_CR_SER | FLASH_CR_SNB);
    return true;
}

/* Copy the part of region [roff, roff+len) that falls into word [off, off+WORD). */
static void overlay(uint8_t *w, uint32_t off, uint32_t roff, const void *data, uint32_t len)
{
    uint32_t a = off > roff ? off : roff;
    uint32_t b = (off + WORD < roff + len) ? off + WORD : roff + len;
    if (a < b) {
        memcpy(w + (a - off), (const uint8_t *)data + (a - roff), b - a);
    }
}

/* Bytes of the virtual image at offset off (0xFF outside the payloads). */
static void image_word(uint32_t off, uint8_t *w)
{
    memset(w, 0xFF, WORD);
    overlay(w, off, 0, &s_hdr, sizeof s_hdr);
    overlay(w, off, OFF_FLOORS, s_floors, floors_bytes());
    overlay(w, off, OFF_LAYOUT, s_layout, layout_bytes());
    for (int k = 0; k < s_hdr.floor_count; k++) {
        if (s_floors[k].flags & FLOOR_F_CUSTOM) {
            overlay(w, off, s_floors[k].svg_off, s_views[k].data, s_floors[k].svg_len);
        }
    }
}

/* Program one word; erased (all-0xFF) words are skipped. */
static bool program_word(uint32_t off, bool *wrote)
{
    image_word(off, (uint8_t *)s_wbuf);
    *wrote = false;
    for (unsigned i = 0; i < WORD / 4; i++) {
        if (s_wbuf[i] != 0xFFFFFFFFu) {
            *wrote = true;
            break;
        }
    }
    if (!*wrote) {
        return true;
    }
    return HAL_FLASH_Program(FLASH_TYPEPROGRAM_FLASHWORD, image_addr(s_target) + off,
                             (uint32_t)(uintptr_t)s_wbuf) == HAL_OK;
}

/* Read the payload back (through a freshly invalidated cache) before the
 * header commits the image. */
static bool verify_payload(void)
{
    uint32_t base = image_addr(s_target);
    SCB_InvalidateDCache_by_Addr((void *)base, (int32_t)s_hdr.svg_end);
    if (crc32_update(0, (const void *)(base + OFF_FLOORS), floors_bytes()) != s_hdr.floors_crc ||
        crc32_update(0, (const void *)(base + OFF_LAYOUT), layout_bytes()) != s_hdr.layout_crc) {
        return false;
    }
    for (int k = 0; k < s_hdr.floor_count; k++) {
        const floor_rec_t *f = &s_floors[k];
        if ((f->flags & FLOOR_F_CUSTOM) &&
            crc32_update(0, (const void *)(base + f->svg_off), f->svg_len) != f->svg_crc) {
            return false;
        }
    }
    return true;
}

void persist_poll(uint32_t now_ms)
{
    uint32_t lay = room_state_layout_counter();
    uint32_t gen = map_store_generation();
    if (lay != s_seen_layout || gen != s_seen_map) {
        s_seen_layout = lay;
        s_seen_map    = gen;
        s_last_change = now_ms;
    }

    switch (s_state) {
    case PS_IDLE: {
        bool dirty = s_force_save || s_seen_layout != s_saved_layout || s_seen_map != s_saved_map;
        if (dirty && now_ms - s_last_change >= PERSIST_DEBOUNCE_MS &&
            (int32_t)(now_ms - s_retry_at) >= 0) {
            save_start(now_ms);
        }
        break;
    }

    case PS_ERASING:
        if (gen != s_snap_map) { /* maps changed: free our buffer references for uploads */
            release_views();
            s_state = PS_DRAIN;
            break;
        }
        if (!erase_done()) {
            break;
        }
        if (FLASH->SR2 & (FLASH_FLAG_ALL_ERRORS_BANK2 & ~ECC_FLAGS_BANK2 & 0x7FFFFFFFu)) {
            save_fail("sector erase error", now_ms);
            break;
        }
        if (s_erase_next < PERSIST_SECTORS_PER_IMAGE) {
            erase_sector(s_first_sector[s_target] + s_erase_next++);
            break;
        }
        s_off   = OFF_FLOORS;
        s_state = PS_PROGRAM;
        break;

    case PS_PROGRAM: {
        if (gen != s_snap_map) {
            /* Abandon: the header was not written, so this image stays
             * invalid and the previous one remains the current one. */
            release_views();
            HAL_FLASH_Lock();
            s_state = PS_IDLE;
            log_printf("[persist] maps changed during save, restarting\r\n");
            break;
        }
        uint32_t written = 0;
        for (uint32_t n = 0; n < 8u * WORDS_PER_POLL && written < WORDS_PER_POLL &&
                             s_off < s_hdr.svg_end; n++) {
            bool wrote;
            if (!program_word(s_off, &wrote)) {
                save_fail("program error", now_ms);
                return;
            }
            written += wrote ? 1u : 0u;
            s_off += WORD;
        }
        if (s_off < s_hdr.svg_end) {
            break;
        }
        bool wrote;
        if (!verify_payload()) {
            save_fail("read-back verify failed", now_ms);
            break;
        }
        if (!program_word(0, &wrote)) { /* header = commit point */
            save_fail("header program error", now_ms);
            break;
        }
        SCB_InvalidateDCache_by_Addr((void *)image_addr(s_target), WORD);
        HAL_FLASH_Lock();
        release_views();
        s_cur          = s_target;
        s_seq          = s_hdr.seq;
        s_saved_layout = s_snap_layout;
        s_saved_map    = s_snap_map;
        s_force_save   = false;
        s_saves++;
        s_last_error = "";
        s_state      = PS_IDLE;
        log_printf("[persist] saved image #%lu (sector %d)\r\n", (unsigned long)s_seq,
                   s_first_sector[s_cur]);
        break;
    }

    case PS_DRAIN:
        if (erase_done()) {
            __HAL_FLASH_CLEAR_FLAG_BANK2(FLASH_FLAG_ALL_ERRORS_BANK2);
            HAL_FLASH_Lock();
            s_state = PS_IDLE;
        }
        break;
    }
}

bool persist_pending(void)
{
    return s_state != PS_IDLE || s_force_save ||
           s_seen_layout != s_saved_layout || s_seen_map != s_saved_map;
}

int persist_info_json(char *buf, size_t cap)
{
    static const char *const names[] = {"idle", "erasing", "writing", "aborting"};
    return snprintf(buf, cap,
                    "{\"enabled\":true,\"format\":%u,\"state\":\"%s\",\"pending\":%s,\"saves\":%lu,"
                    "\"errors\":%lu,\"image_seq\":%lu,\"sector\":%d,\"image_bytes\":%lu,"
                    "\"last_error\":\"%s\"}",
                    (unsigned)PERSIST_VERSION, names[s_state], persist_pending() ? "true" : "false",
                    (unsigned long)s_saves, (unsigned long)s_errors, (unsigned long)s_seq,
                    s_cur >= 0 ? s_first_sector[s_cur] : -1, (unsigned long)IMAGE_SIZE, s_last_error);
}

#else /* !ENABLE_FLASH_PERSIST */

void persist_init(uint32_t now_ms) { (void)now_ms; }
void persist_poll(uint32_t now_ms) { (void)now_ms; }
bool persist_pending(void)         { return false; }
int  persist_info_json(char *buf, size_t cap)
{
    return snprintf(buf, cap, "{\"enabled\":false}");
}

#endif /* ENABLE_FLASH_PERSIST */
