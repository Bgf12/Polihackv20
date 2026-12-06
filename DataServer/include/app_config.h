/**
 * @file    app_config.h
 * @brief   Compile-time configuration for the room-occupancy / disaster gateway.
 *
 * Everything a deployment is likely to tweak lives here. All values can also be
 * overridden from platformio.ini, e.g.  build_flags = -DROOM_STALE_TIMEOUT_MS=20000
 */
#ifndef APP_CONFIG_H
#define APP_CONFIG_H

/* ------------------------------------------------------------------------- */
/* Identity                                                                  */
/* ------------------------------------------------------------------------- */
#ifndef GATEWAY_HOSTNAME
#define GATEWAY_HOSTNAME          "roomgw"     /* DHCP hostname + mDNS name -> roomgw.local */
#endif
#ifndef GATEWAY_FW_VERSION
#define GATEWAY_FW_VERSION        "1.1.0"
#endif

/* ------------------------------------------------------------------------- */
/* Network addressing                                                        */
/* ------------------------------------------------------------------------- */
#ifndef NET_USE_DHCP
#define NET_USE_DHCP              0            /* 0 = always use the static IP below; 1 = DHCP, static as fallback */
#endif
#ifndef NET_DHCP_TIMEOUT_MS
#define NET_DHCP_TIMEOUT_MS       10000u       /* fall back to static IP after this */
#endif

/* Fallback / static IPv4 configuration (a.b.c.d written as 4 bytes) */
#ifndef NET_STATIC_IP
#define NET_STATIC_IP             192, 168, 0, 102
#endif
#ifndef NET_STATIC_NETMASK
#define NET_STATIC_NETMASK        255, 255, 255, 0
#endif
#ifndef NET_STATIC_GATEWAY
#define NET_STATIC_GATEWAY        192, 168, 0, 1   /* router; only used for traffic leaving the LAN */
#endif

/* ------------------------------------------------------------------------- */
/* Service ports                                                             */
/* ------------------------------------------------------------------------- */
#ifndef HTTP_PORT
#define HTTP_PORT                 80           /* phone app REST/SSE + ESP HTTP POST */
#endif
#ifndef UDP_INGEST_PORT
#define UDP_INGEST_PORT           5005         /* ESP mesh JSON datagrams */
#endif
#ifndef UDP_INGEST_SEND_ACK
#define UDP_INGEST_SEND_ACK       1            /* reply {"ok":true,...} to the sender */
#endif
#ifndef UDP_DISCOVERY_PORT
#define UDP_DISCOVERY_PORT        5006         /* broadcast beacon + "DISCOVER" replies */
#endif
#ifndef DISCOVERY_BEACON_MS
#define DISCOVERY_BEACON_MS       2000u        /* 0 disables the periodic broadcast */
#endif
#ifndef ENABLE_MDNS
#define ENABLE_MDNS               1            /* advertise roomgw.local + _http._tcp */
#endif

/* ------------------------------------------------------------------------- */
/* Room table                                                                */
/* ------------------------------------------------------------------------- */
#ifndef ROOM_MAX_ROOMS
#define ROOM_MAX_ROOMS            32
#endif
#ifndef ROOM_NAME_MAX
#define ROOM_NAME_MAX             32           /* bytes, excluding NUL */
#endif
#ifndef ROOM_HAZARD_MAX
#define ROOM_HAZARD_MAX           15           /* bytes, excluding NUL */
#endif
#ifndef ROOM_NODE_ID_MAX
#define ROOM_NODE_ID_MAX          24           /* string node id ("node-a1b2c3"), bytes */
#endif
#ifndef ROOM_RAW_MAX
#define ROOM_RAW_MAX              320          /* last raw telemetry object kept per room (Properties view) */
#endif
#ifndef EVENT_LOG_SIZE
#define EVENT_LOG_SIZE            200          /* events kept in RAM; the oldest is overwritten */
#endif
#ifndef EVENT_LOG_TEXT_MAX
#define EVENT_LOG_TEXT_MAX        86           /* bytes of text per event */
#endif
#ifndef ROOM_STALE_TIMEOUT_MS
#define ROOM_STALE_TIMEOUT_MS     60000u       /* no update for this long -> stale */
#endif

/* ------------------------------------------------------------------------- */
/* HTTP server                                                               */
/* ------------------------------------------------------------------------- */
#ifndef HTTP_MAX_CONNS
#define HTTP_MAX_CONNS            6            /* simultaneous TCP clients (incl. SSE) */
#endif
#ifndef HTTP_MAX_SSE_CLIENTS
#define HTTP_MAX_SSE_CLIENTS      4
#endif
#ifndef HTTP_RX_BUF_SIZE
#define HTTP_RX_BUF_SIZE          6144         /* max request (headers + body); /api/map streams past this */
#endif
#ifndef HTTP_TX_BUF_SIZE
#define HTTP_TX_BUF_SIZE          19456        /* max buffered response (full /api/status); map + page are streamed */
#endif
#ifndef HTTP_IDLE_TIMEOUT_MS
#define HTTP_IDLE_TIMEOUT_MS      15000u       /* close idle keep-alive connections */
#endif
#ifndef SSE_PUSH_INTERVAL_MS
#define SSE_PUSH_INTERVAL_MS      1000u        /* periodic push even without changes */
#endif
#ifndef SSE_MIN_GAP_MS
#define SSE_MIN_GAP_MS            150u         /* rate-limit change-triggered pushes */
#endif

/* ------------------------------------------------------------------------- */
/* Floors: per-floor floor-plan SVG + node coordinates                       */
/* ------------------------------------------------------------------------- */
#ifndef MAX_FLOORS
#define MAX_FLOORS                6            /* floor slots (Ground, 1, 2, basement ...), max 8 */
#endif
#ifndef MAP_FLOOR_SVG_MAX_BYTES
#define MAP_FLOOR_SVG_MAX_BYTES   (24u * 1024u) /* max SVG per floor; (MAX_FLOORS+1) RAM buffers in AXI SRAM */
#endif
#ifndef FLOOR_NAME_MAX
#define FLOOR_NAME_MAX            23           /* bytes, excluding NUL (char floor_name[24]) */
#endif
#ifndef FLOOR_NUMBER_MIN
#define FLOOR_NUMBER_MIN          (-10)        /* lowest accepted floor number (basements) */
#endif
#ifndef FLOOR_NUMBER_MAX
#define FLOOR_NUMBER_MAX          99
#endif
#ifndef MAP_COORD_LIMIT
#define MAP_COORD_LIMIT           100000.0f    /* |x|,|y| above this are rejected */
#endif
/* Old name of the per-floor limit, kept for existing build flags. */
#ifdef MAP_SVG_MAX_BYTES
#undef  MAP_FLOOR_SVG_MAX_BYTES
#define MAP_FLOOR_SVG_MAX_BYTES   MAP_SVG_MAX_BYTES
#endif

/* ------------------------------------------------------------------------- */
/* Flash persistence (floors, SVGs, room layout)                              */
/* ------------------------------------------------------------------------- */
#ifndef ENABLE_FLASH_PERSIST
#define ENABLE_FLASH_PERSIST      1            /* 0 = RAM only, lost on reset */
#endif
#ifndef PERSIST_DEBOUNCE_MS
#define PERSIST_DEBOUNCE_MS       2000u        /* coalesce bursts of edits into one save */
#endif
/* Two images of PERSIST_SECTORS_PER_IMAGE x 128 KB at the top of flash bank 2,
 * written alternately so a power cut during a save never loses the last good
 * copy. Defaults: image A = sectors 4-5 (0x08180000), image B = sectors 6-7
 * (0x081C0000). The linker script keeps the firmware below 0x08180000. */
#ifndef PERSIST_SECTORS_PER_IMAGE
#define PERSIST_SECTORS_PER_IMAGE 2
#endif
#ifndef PERSIST_SECTOR_A
#define PERSIST_SECTOR_A          4            /* first sector of image A */
#endif
#ifndef PERSIST_SECTOR_B
#define PERSIST_SECTOR_B          6            /* first sector of image B */
#endif

/* ------------------------------------------------------------------------- */
/* Debug                                                                     */
/* ------------------------------------------------------------------------- */
#ifndef DEBUG_UART_BAUD
#define DEBUG_UART_BAUD           115200u
#endif
#ifndef DEBUG_DUMP_MAX_BYTES
#define DEBUG_DUMP_MAX_BYTES      600u         /* raw packet bytes printed in ingest debug mode */
#endif
#ifndef DEBUG_LONG_PRESS_MS
#define DEBUG_LONG_PRESS_MS       1500u        /* user button held this long -> room table dump */
#endif
#ifndef STATUS_PRINT_INTERVAL_MS
#define STATUS_PRINT_INTERVAL_MS  10000u       /* periodic one-line status on UART */
#endif

#endif /* APP_CONFIG_H */
