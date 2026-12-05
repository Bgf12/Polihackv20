/**
 * @file    net_server.h
 * @brief   Ethernet bring-up and all LAN services of the gateway.
 *
 *   Ingest (from ESP-WIFI-MESH nodes via the router):
 *     UDP  :5005            JSON datagram (object, array, or {"rooms":[...]})
 *     HTTP POST /api/room   same JSON in the request body
 *
 *   Phone app / browser (CORS enabled, Access-Control-Allow-Origin: *):
 *     GET  /                built-in live status page
 *     GET  /api/status      building + per-floor + per-room snapshot (alias /api/rooms);
 *                           ?floor=N limits "rooms" to floor N
 *     GET  /api/events      Server-Sent Events stream ("status" events), ?floor=N
 *     GET  /api/info        gateway identity / network info / map + flash status
 *     GET  /api/floors      floors: name, map size/version, nodes, people, status
 *     GET|POST|PUT|DELETE /api/floors/{N}   one floor; create / rename ({"floor_name"}) / remove
 *     GET  /api/map[?floor=N]   floor-plan SVG of floor N (default 0), also /api/floors/{N}/map
 *     POST|PUT /api/map?floor=N[&name=..]   upload SVG (raw body, streamed, <= MAP_FLOOR_SVG_MAX_BYTES)
 *     DELETE /api/map?floor=N   revert floor N to its placeholder plan
 *     POST|PUT /api/room/location, /api/rooms/locations, /api/rooms/{id}/location
 *                           place / move / rename rooms ({"id","floor","x","y","room_name"})
 *     DELETE /api/room?id=N forget a room
 *
 *   Discovery:
 *     mDNS  roomgw.local, service _http._tcp
 *     UDP   broadcast beacon on :5006 every 2 s; send "DISCOVER" to :5006 to
 *           get a unicast reply.
 *
 * Everything runs from net_server_poll() in the main loop; nothing blocks.
 */
#ifndef NET_SERVER_H
#define NET_SERVER_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void        net_server_init(void);
void        net_server_poll(uint32_t now_ms);

bool        net_server_has_ip(void);
const char *net_server_ip_str(void);      /* "0.0.0.0" until an address is set */
const char *net_server_addr_mode(void);   /* "none" | "dhcp" | "static" | "static-fallback" */
bool        net_server_link_up(void);
uint32_t    net_server_ingest_count(void);/* total accepted room updates */

/** Ingest debug mode (user button): print every received ESP packet. */
void        net_server_set_ingest_debug(bool on);
bool        net_server_ingest_debug(void);

#ifdef __cplusplus
}
#endif

#endif /* NET_SERVER_H */
