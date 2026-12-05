/**
 * @file    persist.c
 * @brief   Flash persistence of the floor-plan SVG + room layout. See persist.h.
 *
 * STM32H753 flash notes:
 *  - Programming unit is a 256-bit (32-byte) flash word, written once after
 *    erase (HAL_FLASH_Program(FLASH_TYPEPROGRAM_FLASHWORD, ...)).
 *  - The two persistence sectors are in bank 2; the firmware runs from bank 1
 *    (the linker script stops FLASH at 1792 KB), so erasing/programming never
 *    stalls instruction fetch and interrupts can stay enabled.
 *  - The data cache may hold stale lines of the sector after erase/program:
 *    they are invalidated before reading back.
 *  - A word whose programming was cut by a power loss can hold a double ECC
 *    error, and reading it raises a bus fault. Boot-time reads of the
 *    sectors therefore run with FAULTMASK + CCR.BFHFNMIGN and check the
 *    DBECCERR flag instead of faulting (otherwise: reset loop).
 */
#include "persist.h"

#include "app_config.h"
#include "debug_log.h"
#include "map_store.h"
#include "room_state.h"

#include "stm32h7xx_hal.h"

#include <stdio.h>
#include <string.h>

#if ENABLE_FLASH_PERSIST

#define PERSIST_MAGIC        0x31574752u   /* "RGW1" */
#define PERSIST_VERSION      1u
#define OFF_LAYOUT           0x0020u
#define OFF_SVG              0x0800u
#define WORD                 32u           /* flash word */
#define WORDS_PER_POLL       16u           /* ~1-2 ms of programming per call */
#define RETRY_AFTER_ERROR_MS 30000u

_Static_assert(OFF_LAYOUT + ROOM_MAX_ROOMS * sizeof(room_layout_rec_t) <= OFF_SVG,
               "room layout does not fit before the SVG area");
_Static_assert(OFF_SVG + MAP_SVG_MAX_BYTES <= FLASH_SECTOR_SIZE,
               "MAP_SVG_MAX_BYTES does not fit in one flash sector");
_Static_assert(PERSIST_SECTOR_A != PERSIST_SECTOR_B && PERSIST_SECTOR_A < 8 && PERSIST_SECTOR_B < 8,
               "bad persistence sectors");

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t layout_count;
    uint32_t seq;
    uint32_t svg_len;     /* 0 = built-in default map */
    uint32_t svg_crc;
    uint32_t layout_crc;
    uint32_t reserved;
    uint32_t hdr_crc;     /* CRC32 of the 28 bytes above */
} persist_hdr_t;
_Static_assert(sizeof(persist_hdr_t) == WORD, "header must be one flash word");

typedef enum {
    PS_IDLE,
    PS_ERASING,
    PS_PROGRAM,
    PS_DRAIN,   /* save aborted during erase: wait for the hardware, then idle */
} pstate_t;

static pstate_t          s_state;
static int               s_cur_sector = -1;   /* sector holding the newest image */
static int               s_target;
static uint32_t          s_seq;
static uint32_t          s_saves, s_errors;
static const char       *s_last_error = "";
static uint32_t          s_retry_at;

/* change tracking */
static uint32_t          s_seen_layout, s_seen_map;
static uint32_t          s_saved_layout, s_saved_map;
static uint32_t          s_snap_layout, s_snap_map;
static uint32_t          s_last_change;

/* image being written */
static persist_hdr_t     s_hdr;
static room_layout_rec_t s_layout[ROOM_MAX_ROOMS];
static map_view_t        s_view;
static size_t            s_svg_len;
static uint32_t          s_off;
static uint32_t          s_wbuf[WORD / 4] __attribute__((aligned(32)));

static inline uint32_t sector_addr(int sector)
{
    return FLASH_BANK2_BASE + (uint32_t)sector * FLASH_SECTOR_SIZE;
}

static inline uint32_t round_word(uint32_t n)
{
    return (n + WORD - 1u) & ~(WORD - 1u);
}

static uint32_t layout_bytes(void)
{
    return (uint32_t)s_hdr.layout_count * (uint32_t)sizeof(room_layout_rec_t);
}

/* ---- Fault-tolerant read (see file header) ------------------------------ */

#define ECC_FLAGS_BANK2 (FLASH_FLAG_SNECCERR_BANK2 | FLASH_FLAG_DBECCERR_BANK2)

static bool flash_safe_read(void *dst, uint32_t addr, size_t len)
{
    uint32_t ccr = SCB->CCR;

    SCB_InvalidateDCache_by_Addr((void *)(addr & ~31u), (int32_t)(round_word(len) + 32u));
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
           h->svg_len <= MAP_SVG_MAX_BYTES && h->layout_count <= ROOM_MAX_ROOMS;
}

/* Load one image completely; false if anything does not check out. */
static bool load_image(int sector, const persist_hdr_t *h, uint32_t now_ms)
{
    uint32_t base = sector_addr(sector);
    size_t   lb   = (size_t)h->layout_count * sizeof(room_layout_rec_t);

    if (!flash_safe_read(s_layout, base + OFF_LAYOUT, lb) ||
        crc32_update(0, s_layout, lb) != h->layout_crc) {
        return false;
    }
    if (h->svg_len > 0) {
        if (!flash_safe_read(map_store_restore_buffer(), base + OFF_SVG, h->svg_len) ||
            !map_store_restore_commit(h->svg_len, h->svg_crc)) {
            return false;
        }
    }
    room_state_import_layout(s_layout, h->layout_count, now_ms);
    return true;
}

void persist_init(uint32_t now_ms)
{
    const int     sectors[2] = {PERSIST_SECTOR_A, PERSIST_SECTOR_B};
    persist_hdr_t h[2];
    bool          ok[2];

    for (int i = 0; i < 2; i++) {
        ok[i] = flash_safe_read(&h[i], sector_addr(sectors[i]), sizeof h[i]) && header_valid(&h[i]);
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
        if (load_image(sectors[i], &h[i], now_ms)) {
            s_cur_sector = sectors[i];
            s_seq        = h[i].seq;
            log_printf("[persist] restored image #%lu from bank 2 sector %d: map %s (%lu B), %u placed rooms\r\n",
                       (unsigned long)s_seq, s_cur_sector, h[i].svg_len ? "custom" : "default",
                       (unsigned long)h[i].svg_len, (unsigned)h[i].layout_count);
            break;
        }
        log_printf("[persist] image in sector %d is corrupt, ignored\r\n", sectors[i]);
    }
    if (s_cur_sector < 0) {
        log_printf("[persist] no saved map/layout, using defaults\r\n");
    }
    s_seen_layout = s_saved_layout = room_state_layout_counter();
    s_seen_map    = s_saved_map    = map_store_generation();
    s_view.ref    = -1;
}

/* ---- Save state machine -------------------------------------------------- */

static void save_fail(const char *why, uint32_t now_ms)
{
    s_errors++;
    s_last_error = why;
    s_retry_at   = now_ms + RETRY_AFTER_ERROR_MS;
    map_store_release(&s_view);
    HAL_FLASH_Lock();
    s_state = PS_IDLE;
    log_printf("[persist] save failed: %s (FLASH SR2=0x%08lx), retry in %lu s\r\n", why,
               (unsigned long)FLASH->SR2, (unsigned long)(RETRY_AFTER_ERROR_MS / 1000u));
}

static void save_start(uint32_t now_ms)
{
    s_snap_layout = s_seen_layout;
    s_snap_map    = s_seen_map;
    s_target      = (s_cur_sector == PERSIST_SECTOR_A) ? PERSIST_SECTOR_B : PERSIST_SECTOR_A;

    memset(&s_hdr, 0, sizeof s_hdr);
    s_hdr.layout_count = (uint16_t)room_state_export_layout(s_layout, ROOM_MAX_ROOMS);
    s_hdr.layout_crc   = crc32_update(0, s_layout, layout_bytes());

    map_store_acquire(&s_view);
    s_svg_len = map_store_is_custom() ? s_view.len : 0u;
    s_hdr.magic    = PERSIST_MAGIC;
    s_hdr.version  = PERSIST_VERSION;
    s_hdr.seq      = s_seq + 1u;
    s_hdr.svg_len  = (uint32_t)s_svg_len;
    s_hdr.svg_crc  = s_svg_len ? map_store_crc() : 0u;
    s_hdr.reserved = 0xFFFFFFFFu;
    s_hdr.hdr_crc  = crc32_update(0, &s_hdr, offsetof(persist_hdr_t, hdr_crc));

    HAL_FLASH_Unlock();
    __HAL_FLASH_CLEAR_FLAG_BANK2(FLASH_FLAG_ALL_ERRORS_BANK2);
    if (FLASH->SR2 & (FLASH_SR_BSY | FLASH_SR_QW | FLASH_SR_WBNE)) {
        save_fail("flash bank 2 busy", now_ms);
        return;
    }
    FLASH_Erase_Sector((uint32_t)s_target, FLASH_BANK_2, FLASH_VOLTAGE_RANGE_3);
    s_state = PS_ERASING;
    log_printf("[persist] saving image #%lu to sector %d (map %lu B, %u placed rooms)...\r\n",
               (unsigned long)s_hdr.seq, s_target, (unsigned long)s_svg_len,
               (unsigned)s_hdr.layout_count);
}

static bool erase_done(void)
{
    if (FLASH->SR2 & (FLASH_SR_BSY | FLASH_SR_QW | FLASH_SR_WBNE)) {
        return false;
    }
    FLASH->CR2 &= ~(FLASH_CR_SER | FLASH_CR_SNB);
    return true;
}

/* Bytes of the virtual image at offset off (0xFF outside the payloads). */
static void image_word(uint32_t off, uint8_t *w)
{
    const uint8_t *lay = (const uint8_t *)s_layout;
    const uint8_t *svg = (const uint8_t *)s_view.data;
    uint32_t       lb  = layout_bytes();

    memset(w, 0xFF, WORD);
    for (uint32_t i = 0; i < WORD; i++) {
        uint32_t o = off + i;
        if (o < OFF_LAYOUT) {
            w[i] = ((const uint8_t *)&s_hdr)[o];
        } else if (o < OFF_LAYOUT + lb) {
            w[i] = lay[o - OFF_LAYOUT];
        } else if (o >= OFF_SVG && o < OFF_SVG + s_svg_len) {
            w[i] = svg[o - OFF_SVG];
        }
    }
}

/* Next offset to program after `off`; 0 = only the header is left. */
static uint32_t next_offset(uint32_t off)
{
    uint32_t lay_end = OFF_LAYOUT + round_word(layout_bytes());
    uint32_t svg_end = OFF_SVG + round_word((uint32_t)s_svg_len);
    off += WORD;
    if (off >= lay_end && off < OFF_SVG) {
        off = OFF_SVG;
    }
    return off >= svg_end ? 0u : off;
}

static bool program_word(uint32_t off)
{
    image_word(off, (uint8_t *)s_wbuf);
    return HAL_FLASH_Program(FLASH_TYPEPROGRAM_FLASHWORD, sector_addr(s_target) + off,
                             (uint32_t)(uintptr_t)s_wbuf) == HAL_OK;
}

/* Read the payload back (through a freshly invalidated cache) before the
 * header commits the image. */
static bool verify_payload(void)
{
    uint32_t base = sector_addr(s_target);
    SCB_InvalidateDCache_by_Addr((void *)base, (int32_t)(OFF_SVG + round_word((uint32_t)s_svg_len)));
    if (crc32_update(0, (const void *)(base + OFF_LAYOUT), layout_bytes()) != s_hdr.layout_crc) {
        return false;
    }
    return s_svg_len == 0 ||
           crc32_update(0, (const void *)(base + OFF_SVG), s_svg_len) == s_hdr.svg_crc;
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
        bool dirty = s_seen_layout != s_saved_layout || s_seen_map != s_saved_map;
        if (dirty && now_ms - s_last_change >= PERSIST_DEBOUNCE_MS &&
            (int32_t)(now_ms - s_retry_at) >= 0) {
            save_start(now_ms);
        }
        break;
    }

    case PS_ERASING:
        if (gen != s_snap_map) { /* new map: its buffer swap may reuse ours */
            map_store_release(&s_view);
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
        s_off   = OFF_LAYOUT;
        s_state = PS_PROGRAM;
        break;

    case PS_PROGRAM:
        if (gen != s_snap_map) {
            /* Abandon: the header was not written, so this sector stays
             * invalid and the previous image remains the current one. */
            map_store_release(&s_view);
            HAL_FLASH_Lock();
            s_state = PS_IDLE;
            log_printf("[persist] map changed during save, restarting\r\n");
            break;
        }
        for (uint32_t n = 0; n < WORDS_PER_POLL && s_off != 0u; n++) {
            if (!program_word(s_off)) {
                save_fail("program error", now_ms);
                return;
            }
            s_off = next_offset(s_off);
        }
        if (s_off != 0u) {
            break;
        }
        if (!verify_payload()) {
            save_fail("read-back verify failed", now_ms);
            break;
        }
        if (!program_word(0)) { /* header = commit point */
            save_fail("header program error", now_ms);
            break;
        }
        SCB_InvalidateDCache_by_Addr((void *)sector_addr(s_target), WORD);
        HAL_FLASH_Lock();
        map_store_release(&s_view);
        s_cur_sector   = s_target;
        s_seq          = s_hdr.seq;
        s_saved_layout = s_snap_layout;
        s_saved_map    = s_snap_map;
        s_saves++;
        s_last_error = "";
        s_state      = PS_IDLE;
        log_printf("[persist] saved image #%lu (sector %d)\r\n", (unsigned long)s_seq, s_cur_sector);
        break;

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
    return s_state != PS_IDLE || s_seen_layout != s_saved_layout || s_seen_map != s_saved_map;
}

int persist_info_json(char *buf, size_t cap)
{
    static const char *const names[] = {"idle", "erasing", "writing", "aborting"};
    return snprintf(buf, cap,
                    "{\"enabled\":true,\"state\":\"%s\",\"pending\":%s,\"saves\":%lu,"
                    "\"errors\":%lu,\"image_seq\":%lu,\"sector\":%d,\"last_error\":\"%s\"}",
                    names[s_state], persist_pending() ? "true" : "false",
                    (unsigned long)s_saves, (unsigned long)s_errors, (unsigned long)s_seq,
                    s_cur_sector, s_last_error);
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
