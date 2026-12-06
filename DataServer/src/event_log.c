/**
 * @file    event_log.c
 * @brief   RAM-only event ring buffer. See event_log.h.
 */
#include "event_log.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

extern uint32_t HAL_GetTick(void);

typedef struct {
    uint32_t seq;                         /* 0 = empty slot */
    uint32_t t_ms;
    uint32_t room_id;
    int8_t   floor;
    uint8_t  sev;
    char     type[10];
    char     text[EVENT_LOG_TEXT_MAX + 1];
} event_t;

/* D2 SRAM (CPU only), see linker script; ~20 KB with the defaults. */
static event_t  s_ev[EVENT_LOG_SIZE] __attribute__((section(".d2_bss")));
static uint32_t s_next = 1;               /* next sequence number */
static uint32_t s_cleared_upto;           /* events <= this were cleared */
static bool     s_muted;

void event_log_mute(bool on) { s_muted = on; }

void event_log_add(ev_sev_t sev, const char *type, uint32_t room_id, int floor, const char *fmt, ...)
{
    event_t *e = &s_ev[s_next % EVENT_LOG_SIZE];   /* overwrites the oldest when full */
    va_list  ap;

    if (s_muted) return;

    e->seq     = s_next++;
    e->t_ms    = HAL_GetTick();
    e->room_id = room_id;
    e->floor   = (int8_t)(floor < -127 ? -128 : floor > 127 ? 127 : floor);
    e->sev     = (uint8_t)sev;
    snprintf(e->type, sizeof e->type, "%s", type);
    va_start(ap, fmt);
    vsnprintf(e->text, sizeof e->text, fmt, ap);
    va_end(ap);
    /* vsnprintf may have cut a UTF-8 sequence (room names): trim to a boundary */
    size_t n = strlen(e->text);
    if (n == EVENT_LOG_TEXT_MAX) {
        while (n > 0 && ((unsigned char)e->text[n - 1] & 0xC0u) == 0x80u) n--;
        if (n > 0 && ((unsigned char)e->text[n - 1] & 0x80u) != 0u) n--;
        e->text[n] = '\0';
    }
}

uint32_t event_log_last_seq(void)
{
    return s_next - 1u;
}

void event_log_clear(void)
{
    s_cleared_upto = s_next - 1u;
}

/* Append s to buf as a JSON string; false if it does not fit. */
static bool put_str(char *buf, size_t cap, size_t *n, const char *s)
{
    size_t k = *n;
    if (k + 2 > cap) return false;
    buf[k++] = '"';
    for (; *s != '\0'; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') {
            if (k + 3 > cap) return false;
            buf[k++] = '\\';
            buf[k++] = (char)c;
        } else if (c < 0x20u) {
            if (k + 7 > cap) return false;
            k += (size_t)snprintf(buf + k, cap - k, "\\u%04x", c);
        } else {
            if (k + 2 > cap) return false;
            buf[k++] = (char)c;
        }
    }
    if (k + 2 > cap) return false;
    buf[k++] = '"';
    buf[k]   = '\0';
    *n = k;
    return true;
}

int event_log_json(char *buf, size_t cap, uint32_t since, unsigned limit, uint32_t now_ms)
{
    static const char *const SEV[] = {"info", "warn", "alert"};
    uint32_t last  = s_next - 1u;
    uint32_t avail = (last >= EVENT_LOG_SIZE) ? last - EVENT_LOG_SIZE + 1u : 1u; /* oldest kept */
    uint32_t from;
    size_t   n;
    int      k;
    bool     more = false;
    unsigned sent = 0;

    if (avail <= s_cleared_upto) avail = s_cleared_upto + 1u;
    from = (since + 1u > avail) ? since + 1u : avail;
    if (limit == 0 || limit > EVENT_LOG_SIZE) limit = EVENT_LOG_SIZE;

    k = snprintf(buf, cap, "{\"now_ms\":%lu,\"last_seq\":%lu,\"capacity\":%u,\"events\":[",
                 (unsigned long)now_ms, (unsigned long)last, (unsigned)EVENT_LOG_SIZE);
    if (k < 0 || (size_t)k + 64 >= cap) return -1;
    n = (size_t)k;

    for (uint32_t seq = from; seq <= last && seq != 0u; seq++) {
        const event_t *e = &s_ev[seq % EVENT_LOG_SIZE];
        if (e->seq != seq) continue;              /* overwritten meanwhile */
        if (sent == limit) { more = true; break; }
        size_t save = n;
        char   head[160];
        int    h = snprintf(head, sizeof head,
                            "%s{\"seq\":%lu,\"ago_ms\":%lu,\"t_ms\":%lu,\"severity\":\"%s\",\"type\":\"%s\",\"room_id\":",
                            sent ? "," : "", (unsigned long)e->seq, (unsigned long)(now_ms - e->t_ms),
                            (unsigned long)e->t_ms, SEV[e->sev <= EV_ALERT ? e->sev : 0], e->type);
        if (e->room_id != EV_NO_ROOM) {
            h += snprintf(head + h, sizeof head - (size_t)h, "%lu", (unsigned long)e->room_id);
        } else {
            h += snprintf(head + h, sizeof head - (size_t)h, "null");
        }
        if (e->floor != EV_NO_FLOOR) {
            h += snprintf(head + h, sizeof head - (size_t)h, ",\"floor\":%d,\"text\":", e->floor);
        } else {
            h += snprintf(head + h, sizeof head - (size_t)h, ",\"floor\":null,\"text\":");
        }
        /* keep room for the closing  ],"oldest_seq":..,"more":..}  */
        if ((size_t)h + n + 64 >= cap) { more = true; break; }
        memcpy(buf + n, head, (size_t)h);
        n += (size_t)h;
        if (!put_str(buf, cap - 64, &n, e->text) || n + 2 + 64 >= cap) {
            n = save;
            more = true;
            break;
        }
        buf[n++] = '}';
        sent++;
    }
    /* oldest_seq > since + 1 means events were overwritten before this client saw them */
    k = snprintf(buf + n, cap - n, "],\"oldest_seq\":%lu,\"more\":%s}",
                 (unsigned long)avail, more ? "true" : "false");
    if (k < 0 || (size_t)k >= cap - n) return -1;
    return (int)(n + (size_t)k);
}
