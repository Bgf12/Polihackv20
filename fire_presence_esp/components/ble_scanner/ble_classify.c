/* Rule layer of the BLE filter (R19). Sources for the codes below: the
 * Bluetooth SIG Assigned Numbers (company IDs, 16-bit UUIDs, appearance
 * categories), Apple Continuity as documented by public research
 * (furiousMAC "continuity"), Microsoft CDP beacon format. Anything not
 * matched stays UNKNOWN and is handled by the learning layer. */
#include "ble_classify.h"

#include <stddef.h>

#define AD_UUID16_PART   0x02
#define AD_UUID16_FULL   0x03
#define AD_APPEARANCE    0x19
#define AD_SVC_DATA16    0x16
#define AD_MANUFACTURER  0xFF

#define CID_APPLE        0x004C
#define CID_MICROSOFT    0x0006

static ble_cat_t max_cat(ble_cat_t a, ble_cat_t b) { return a > b ? a : b; }

ble_addr_kind_t ble_addr_kind(uint8_t addr_type, const uint8_t addr[6])
{
    if (addr_type == 0 || addr_type == 2) return BLE_ADDR_KIND_PUBLIC;
    switch (addr[5] >> 6) {           /* two most significant bits */
    case 3:  return BLE_ADDR_KIND_STATIC;
    case 1:  return BLE_ADDR_KIND_RPA;
    default: return BLE_ADDR_KIND_NRPA;
    }
}

/* Apple Continuity: a list of [type][len][payload] after the company ID */
static ble_cat_t apple_type(uint8_t t)
{
    switch (t) {
    case 0x05: /* AirDrop */
    case 0x08: /* Hey Siri */
    case 0x0A: /* AirPlay source */
    case 0x0B: /* Magic Switch (Watch) */
    case 0x0C: /* Handoff */
    case 0x0D: /* tethering target */
    case 0x0E: /* tethering source (hotspot) */
    case 0x0F: /* Nearby Action */
    case 0x10: /* Nearby Info: iPhone, iPad, Watch, Mac */
        return BLE_CAT_PERSONAL;
    case 0x02: /* iBeacon */
    case 0x06: /* HomeKit accessory */
    case 0x09: /* AirPlay target: Apple TV, HomePod */
        return BLE_CAT_FIXTURE;
    case 0x07: /* proximity pairing: AirPods, Beats */
        return BLE_CAT_ACCESSORY;
    case 0x12: /* Find My offline finding: AirTag, lost devices */
        return BLE_CAT_TAG;
    default:
        return BLE_CAT_UNKNOWN;
    }
}

static ble_cat_t apple(const uint8_t *d, uint8_t n, uint32_t *fp_types)
{
    ble_cat_t c = BLE_CAT_UNKNOWN;
    for (unsigned i = 2; i + 1 < n; i += 2u + d[i + 1]) {
        c = max_cat(c, apple_type(d[i]));
        *fp_types = *fp_types * 31u + d[i];
    }
    return c;
}

/* Microsoft CDP beacon: [scenario 0x01][version<<5 | device type] */
static ble_cat_t microsoft(const uint8_t *d, uint8_t n)
{
    if (n < 4) return BLE_CAT_UNKNOWN;
    if (d[2] == 0x03) return BLE_CAT_ACCESSORY;    /* Swift Pair: a peripheral asking to pair */
    if (d[2] != 0x01) return BLE_CAT_UNKNOWN;
    switch (d[3] & 0x1F) {
    case 6: case 7: case 8: case 11: return BLE_CAT_PERSONAL;   /* iPhone, iPad, Android, Win phone */
    case 9: case 12: case 15:        return BLE_CAT_COMPUTER;   /* Windows desktop, Linux, Windows laptop */
    case 1: case 13: case 14:        return BLE_CAT_FIXTURE;    /* Xbox, Windows IoT, Surface Hub */
    default:                         return BLE_CAT_UNKNOWN;
    }
}

static ble_cat_t uuid16(uint16_t u)
{
    switch (u) {
    case 0xFD6F: return BLE_CAT_PERSONAL;    /* exposure notification (phones) */
    case 0xFE2C: return BLE_CAT_ACCESSORY;   /* Google Fast Pair (headphones) */
    case 0x1812: return BLE_CAT_ACCESSORY;   /* HID service (keyboard, mouse) */
    case 0xFEAA: return BLE_CAT_FIXTURE;     /* Eddystone beacon */
    case 0x181A: return BLE_CAT_FIXTURE;     /* environmental sensing */
    case 0xFEED: case 0xFEEC: return BLE_CAT_TAG;   /* Tile */
    case 0xFD5A: return BLE_CAT_TAG;         /* Samsung SmartTag */
    default:     return BLE_CAT_UNKNOWN;
    }
}

/* Appearance: category = value >> 6 */
static ble_cat_t appearance(uint16_t v)
{
    switch (v >> 6) {
    case 0x001: case 0x003: case 0x007:      /* phone, watch, eye-glasses */
        return BLE_CAT_PERSONAL;
    case 0x002:                              /* computer */
        return BLE_CAT_COMPUTER;
    case 0x00F: case 0x021: case 0x025:      /* HID, audio sink, wearable audio */
        return BLE_CAT_ACCESSORY;
    case 0x008: case 0x009:                  /* tag, keyring */
        return BLE_CAT_TAG;
    case 0x004: case 0x005: case 0x006:      /* clock, display, remote control */
    case 0x00A: case 0x00C:                  /* media player, thermometer */
    case 0x013: case 0x014: case 0x015:      /* control device, network device, sensor */
    case 0x016: case 0x017: case 0x018:      /* light fixture, fan, HVAC */
    case 0x019: case 0x01A: case 0x01B:      /* air conditioning, humidifier, heating */
    case 0x01C: case 0x01D: case 0x01E:      /* access control, motorized device, power */
    case 0x01F: case 0x020: case 0x024:      /* light source, window covering, appliance */
    case 0x027: case 0x028: case 0x02B:      /* AV equipment, display equipment, signage */
        return BLE_CAT_FIXTURE;
    default:
        return BLE_CAT_UNKNOWN;
    }
}

static uint32_t mix(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }   /* FNV-1a step */

void ble_classify(ble_addr_kind_t kind, uint8_t event_type,
                  const uint8_t *adv, uint8_t len, ble_class_t *out)
{
    ble_cat_t c = BLE_CAT_UNKNOWN;
    /* fingerprint: address kind, PDU type, the AD types present and their
     * identifying parts (company, message types, UUIDs, appearance), never
     * the changing payload bytes or the address */
    uint32_t fp = mix(mix(2166136261u, kind), event_type);

    for (unsigned i = 0; adv && i < len;) {
        uint8_t l = adv[i];
        if (l == 0 || (unsigned)i + 1 + l > len) break;   /* end or malformed */
        uint8_t type = adv[i + 1];
        const uint8_t *d = &adv[i + 2];
        uint8_t n = l - 1;
        fp = mix(fp, type);

        if (type == AD_MANUFACTURER && n >= 2) {
            uint16_t cid = (uint16_t)(d[0] | d[1] << 8);
            fp = mix(fp, cid);
            if (cid == CID_APPLE) {
                uint32_t types = 0;
                c = max_cat(c, apple(d, n, &types));
                fp = mix(fp, types);
            } else {
                if (cid == CID_MICROSOFT) c = max_cat(c, microsoft(d, n));
                /* first payload bytes often encode a device model or type */
                if (n >= 3) fp = mix(fp, d[2]);
                if (n >= 4) fp = mix(fp, d[3]);
                fp = mix(fp, n);
            }
        } else if ((type == AD_UUID16_PART || type == AD_UUID16_FULL) && n >= 2) {
            for (unsigned j = 0; j + 1 < n; j += 2) {
                uint16_t u = (uint16_t)(d[j] | d[j + 1] << 8);
                c = max_cat(c, uuid16(u));
                fp = mix(fp, u);
            }
        } else if (type == AD_SVC_DATA16 && n >= 2) {
            uint16_t u = (uint16_t)(d[0] | d[1] << 8);
            c = max_cat(c, uuid16(u));
            fp = mix(fp, u);
        } else if (type == AD_APPEARANCE && n >= 2) {
            uint16_t a = (uint16_t)(d[0] | d[1] << 8);
            c = max_cat(c, appearance(a));
            fp = mix(fp, a);
        }
        i += 1 + l;
    }
    out->cat = c;
    out->fingerprint = fp ? fp : 1;
}

const char *ble_cat_name(ble_cat_t c)
{
    static const char *const names[BLE_CAT_COUNT] = {
        "unknown", "tag", "accessory", "fixture", "computer", "personal",
    };
    return (unsigned)c < BLE_CAT_COUNT ? names[c] : "?";
}
