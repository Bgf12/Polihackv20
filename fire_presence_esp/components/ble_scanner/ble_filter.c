#include "ble_filter.h"

#include <string.h>

/* all times are uint32 ms; differences use unsigned wrap-around, valid for
 * intervals under ~49 days (the longest one used is BLE_LEARN_FORGET_S) */
#define TTL_MS        ((uint32_t)BLE_EXPIRY_S * 1000u)
#define EMPTY_MS      ((uint32_t)BLE_LEARN_EMPTY_S * 1000u)
#define STATIONARY_MS ((uint32_t)BLE_LEARN_STATIONARY_S * 1000u)
#define FORGET_MS     ((uint32_t)BLE_LEARN_FORGET_S * 1000u)

static bool alive(const ble_dev_t *d, uint32_t now) { return d->used && now - d->last_ms < TTL_MS; }

void ble_filter_init(ble_filter_t *f)
{
    memset(f, 0, sizeof(*f));
}

static bool same_addr(const uint8_t *a, uint8_t at, const uint8_t *b, uint8_t bt)
{
    return at == bt && memcmp(a, b, 6) == 0;
}

/* ---- learned fixtures ---- */

static bool addr_known(ble_filter_t *f, const ble_dev_t *d, uint32_t now)
{
    for (int i = 0; i < BLE_LEARNED_MAX; i++) {
        ble_learned_addr_t *l = &f->addrs[i];
        if (l->used && same_addr(l->addr, l->addr_type, d->addr, d->addr_type)) {
            l->last_ms = now;
            return true;
        }
    }
    return false;
}

static bool fp_known(ble_filter_t *f, uint32_t fp, uint32_t now)
{
    for (int i = 0; i < BLE_LEARNED_MAX; i++) {
        if (f->fps[i].fp == fp) { f->fps[i].last_ms = now; return true; }
    }
    return false;
}

static void learn(ble_filter_t *f, const ble_dev_t *d, uint32_t now)
{
    int slot = 0;   /* free slot, else the one heard longest ago */
    if (ble_addr_kind_fixed((ble_addr_kind_t)d->kind)) {
        for (int i = 0; i < BLE_LEARNED_MAX; i++) {
            if (!f->addrs[i].used) { slot = i; break; }
            if (now - f->addrs[i].last_ms > now - f->addrs[slot].last_ms) slot = i;   /* older */
        }
        ble_learned_addr_t *l = &f->addrs[slot];
        memcpy(l->addr, d->addr, 6);
        l->addr_type = d->addr_type;
        l->used = 1;
        l->last_ms = now;
    } else {   /* rotating address: remember the advertisement layout */
        for (int i = 0; i < BLE_LEARNED_MAX; i++) {
            if (!f->fps[i].fp) { slot = i; break; }
            if (now - f->fps[i].last_ms > now - f->fps[slot].last_ms) slot = i;
        }
        f->fps[slot].fp = d->fp;
        f->fps[slot].last_ms = now;
    }
}

/* ---- device table ---- */

bool ble_filter_seen(ble_filter_t *f, uint8_t addr_type, const uint8_t addr[6], uint8_t event_type,
                     const uint8_t *adv, uint8_t len, int8_t rssi, uint32_t now)
{
    ble_addr_kind_t kind = ble_addr_kind(addr_type, addr);
    ble_class_t cls;
    ble_classify(kind, event_type, adv, len, &cls);

    ble_dev_t *d = NULL;
    int free_idx = -1, oldest = 0;
    for (int i = 0; i < BLE_TABLE_SIZE; i++) {
        ble_dev_t *e = &f->dev[i];
        if (e->used && same_addr(e->addr, e->addr_type, addr, addr_type)) { d = e; break; }
        if (free_idx < 0 && !alive(e, now)) free_idx = i;
        if (now - e->last_ms > now - f->dev[oldest].last_ms) oldest = i;
    }
    bool evicted = false;
    bool fresh = d == NULL || !alive(d, now);   /* new, or back after a gap */
    if (!d) {
        if (free_idx < 0) { free_idx = oldest; evicted = true; f->evictions++; }   /* R2 */
        d = &f->dev[free_idx];
    }
    if (fresh) {
        memcpy(d->addr, addr, 6);
        d->addr_type = addr_type;
        d->used = 1;
        d->kind = (uint8_t)kind;
        d->cat = BLE_CAT_UNKNOWN;
        d->learned = 0;
        d->first_ms = now;
        d->rssi_avg_x16 = (int16_t)(rssi * 16);
        d->rssi_dev_x16 = 0;
    }
    d->last_ms = now;
    if (cls.cat > d->cat) d->cat = (uint8_t)cls.cat;   /* highest category seen wins */
    d->fp = cls.fingerprint;

    /* running mean and mean deviation of RSSI (1/8 weight per advert) */
    int diff = rssi * 16 - d->rssi_avg_x16;
    d->rssi_avg_x16 = (int16_t)(d->rssi_avg_x16 + diff / 8);
    int adiff = diff < 0 ? -diff : diff;
    d->rssi_dev_x16 = (uint16_t)(d->rssi_dev_x16 + (adiff - d->rssi_dev_x16) / 8);

    /* learning applies only to devices the rules could not identify */
    if (d->cat != BLE_CAT_UNKNOWN) {
        d->learned = 0;
        return evicted;
    }
    bool fixed = ble_addr_kind_fixed((ble_addr_kind_t)d->kind);
    bool known = fixed ? addr_known(f, d, now) : fp_known(f, d->fp, now);
    if (known) {
        d->learned = 1;
    } else if (BLE_LEARN_CAMERA && f->empty && now - f->empty_since_ms >= EMPTY_MS) {
        learn(f, d, now);   /* the camera sees nobody: this cannot be a visitor's device */
        d->learned = 1;
        f->learned_camera++;
    } else if (BLE_LEARN_STATIONARY && fixed && now - d->first_ms >= STATIONARY_MS &&
               d->rssi_dev_x16 <= BLE_STATIONARY_RSSI_DEV_DB * 16) {
        learn(f, d, now);   /* same address, same place, for a long time */
        d->learned = 1;
        f->learned_stationary++;
    } else {
        d->learned = 0;
    }
    return evicted;
}

void ble_filter_set_room_empty(ble_filter_t *f, bool empty, uint32_t now)
{
    if (empty && !f->empty) f->empty_since_ms = now;
    f->empty = empty;
}

void ble_filter_stats(ble_filter_t *f, uint32_t now, ble_scanner_stats_t *out)
{
    memset(out, 0, sizeof(*out));
    for (int i = 0; i < BLE_TABLE_SIZE; i++) {
        const ble_dev_t *d = &f->dev[i];
        if (!alive(d, now)) continue;
        out->total++;
        switch ((ble_cat_t)d->cat) {
        case BLE_CAT_PERSONAL:  out->personal++;  break;
        case BLE_CAT_COMPUTER:  out->computer++;  break;
        case BLE_CAT_ACCESSORY: out->accessory++; break;
        case BLE_CAT_TAG:       out->tag++;       break;
        case BLE_CAT_FIXTURE:   out->fixture++;   break;
        default:
            if (d->learned) out->learned++;
            else            out->unknown++;
            break;
        }
    }
    out->counted = out->personal
                 + (BLE_COUNT_COMPUTERS   ? out->computer  : 0)
                 + (BLE_COUNT_ACCESSORIES ? out->accessory : 0)
                 + (BLE_COUNT_TAGS        ? out->tag       : 0)
                 + (BLE_COUNT_UNKNOWN     ? out->unknown   : 0);

    /* forget fixtures not heard for BLE_LEARN_FORGET_S (moved away, or a
     * fingerprint that belonged to a short-lived device) */
    for (int i = 0; i < BLE_LEARNED_MAX; i++) {
        if (f->addrs[i].used && now - f->addrs[i].last_ms >= FORGET_MS) f->addrs[i].used = 0;
        if (f->addrs[i].used) out->learned_addrs++;
        if (f->fps[i].fp && now - f->fps[i].last_ms >= FORGET_MS) f->fps[i].fp = 0;
        if (f->fps[i].fp) out->learned_fps++;
    }
    out->learning = BLE_LEARN_CAMERA && f->empty && now - f->empty_since_ms >= EMPTY_MS;
}
