/**
 * @file    net_server.c
 * @brief   LwIP raw-API services: addressing (DHCP + static fallback),
 *          UDP ingest, discovery (UDP beacon + mDNS) and the HTTP/SSE API.
 *
 * All callbacks are invoked from net_server_poll() context (polled ETH driver,
 * NO_SYS=1), so there is no concurrency with room_state.
 */
#include "net_server.h"

#include "app_config.h"
#include "debug_log.h"
#include "ethernetif.h"
#include "map_store.h"
#include "persist.h"
#include "room_state.h"
#include "web_page.h"

#include "stm32h7xx_hal.h"

#include "lwip/apps/mdns.h"
#include "lwip/dhcp.h"
#include "lwip/init.h"
#include "lwip/ip4_addr.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/tcp.h"
#include "lwip/timeouts.h"
#include "lwip/udp.h"
#include "netif/ethernet.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ========================================================================= */
/* Network interface + addressing                                            */
/* ========================================================================= */

typedef enum {
    ADDR_WAIT_LINK,
    ADDR_DHCP,
    ADDR_READY,
} addr_state_t;

static struct netif  s_netif;
static addr_state_t  s_addr_state = ADDR_WAIT_LINK;
static const char   *s_addr_mode  = "none";
static uint32_t      s_dhcp_t0;
static uint32_t      s_printed_ip;
static char          s_ip_str[16] = "0.0.0.0";
static uint32_t      s_ingest_count;

static void update_ip_str(void)
{
    ip4addr_ntoa_r(netif_ip4_addr(&s_netif), s_ip_str, sizeof s_ip_str);
}

/* Extra expansion step so "a, b, c, d" config macros become 4 arguments. */
#define IP4_ADDR_LIST(addr, ...) IP4_ADDR(addr, __VA_ARGS__)

static void apply_static_ip(void)
{
    ip4_addr_t ip, nm, gw;
    IP4_ADDR_LIST(&ip, NET_STATIC_IP);
    IP4_ADDR_LIST(&nm, NET_STATIC_NETMASK);
    IP4_ADDR_LIST(&gw, NET_STATIC_GATEWAY);
    netif_set_addr(&s_netif, &ip, &nm, &gw);
}

static void print_banner(void)
{
    char nm[16], gw[16];
    ip4addr_ntoa_r(netif_ip4_netmask(&s_netif), nm, sizeof nm);
    ip4addr_ntoa_r(netif_ip4_gw(&s_netif), gw, sizeof gw);
    log_printf("\r\n================================================================\r\n");
    log_printf("  GATEWAY IP : %s  (%s)\r\n", s_ip_str, s_addr_mode);
    log_printf("  netmask %s  gateway %s\r\n", nm, gw);
    log_printf("  Phone app  : http://%s/api/status   (SSE: /api/events)\r\n", s_ip_str);
    log_printf("  Browser    : http://%s/   or   http://%s.local/\r\n", s_ip_str, GATEWAY_HOSTNAME);
    log_printf("  ESP ingest : UDP %s:%u  or  POST http://%s/api/room\r\n",
               s_ip_str, (unsigned)UDP_INGEST_PORT, s_ip_str);
    log_printf("  Discovery  : UDP broadcast beacon on port %u\r\n", (unsigned)UDP_DISCOVERY_PORT);
    log_printf("================================================================\r\n\r\n");
}

static void addressing_poll(uint32_t now)
{
    bool link = netif_is_link_up(&s_netif);

    if (!link && s_addr_state != ADDR_WAIT_LINK) {
#if NET_USE_DHCP
        dhcp_release_and_stop(&s_netif);
#endif
        netif_set_addr(&s_netif, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4);
        s_addr_state = ADDR_WAIT_LINK;
        s_addr_mode  = "none";
        s_printed_ip = 0;
        update_ip_str();
        log_printf("[net] waiting for Ethernet link...\r\n");
        return;
    }

    switch (s_addr_state) {
    case ADDR_WAIT_LINK:
        if (!link) {
            break;
        }
#if NET_USE_DHCP
        log_printf("[net] link up, starting DHCP (timeout %lu ms, fallback %d.%d.%d.%d)\r\n",
                   (unsigned long)NET_DHCP_TIMEOUT_MS, NET_STATIC_IP);
        dhcp_start(&s_netif);
        s_dhcp_t0    = now;
        s_addr_state = ADDR_DHCP;
#else
        apply_static_ip();
        s_addr_mode  = "static";
        s_addr_state = ADDR_READY;
#endif
        break;

    case ADDR_DHCP:
        if (dhcp_supplied_address(&s_netif)) {
            s_addr_mode  = "dhcp";
            s_addr_state = ADDR_READY;
        } else if (now - s_dhcp_t0 > NET_DHCP_TIMEOUT_MS) {
            log_printf("[net] no DHCP answer within %lu ms -> static fallback\r\n",
                       (unsigned long)NET_DHCP_TIMEOUT_MS);
            dhcp_release_and_stop(&s_netif);
            apply_static_ip();
            s_addr_mode  = "static-fallback";
            s_addr_state = ADDR_READY;
        }
        break;

    case ADDR_READY:
        break;
    }

    /* Print the banner whenever the usable address changes (incl. DHCP renew
     * to a different address). */
    uint32_t ip = ip4_addr_get_u32(netif_ip4_addr(&s_netif));
    if (s_addr_state == ADDR_READY && ip != 0 && ip != s_printed_ip) {
        s_printed_ip = ip;
        update_ip_str();
        print_banner();
#if ENABLE_MDNS
        mdns_resp_announce(&s_netif);
#endif
    }
}

bool net_server_has_ip(void)
{
    return s_addr_state == ADDR_READY && !ip4_addr_isany_val(*netif_ip4_addr(&s_netif));
}
const char *net_server_ip_str(void)    { return s_ip_str; }
const char *net_server_addr_mode(void) { return s_addr_mode; }
bool        net_server_link_up(void)   { return netif_is_link_up(&s_netif); }
uint32_t    net_server_ingest_count(void) { return s_ingest_count; }

/* Gateway identity JSON (used by /api/info and the discovery beacon). */
static int info_json(char *buf, size_t cap, uint32_t now)
{
    const uint8_t *m = s_netif.hwaddr;
    const ethernetif_stats_t *st = ethernetif_stats();
    return snprintf(buf, cap,
                    "{\"service\":\"room-gateway\",\"hostname\":\"%s\",\"fw\":\"%s\","
                    "\"ip\":\"%s\",\"addr_mode\":\"%s\",\"mac\":\"%02X:%02X:%02X:%02X:%02X:%02X\","
                    "\"http_port\":%u,\"udp_ingest_port\":%u,\"api\":\"/api/status\","
                    "\"events\":\"/api/events\",\"ingest_http\":\"/api/room\",\"uptime_ms\":%lu,"
                    "\"eth\":{\"rx\":%lu,\"tx\":%lu,\"rx_nobuf\":%lu,\"tx_drop\":%lu}}",
                    GATEWAY_HOSTNAME, GATEWAY_FW_VERSION, s_ip_str, s_addr_mode,
                    m[0], m[1], m[2], m[3], m[4], m[5], (unsigned)HTTP_PORT,
                    (unsigned)UDP_INGEST_PORT, (unsigned long)now,
                    (unsigned long)st->rx_frames, (unsigned long)st->tx_frames,
                    (unsigned long)st->rx_no_buffer, (unsigned long)st->tx_busy_drops);
}

/* ========================================================================= */
/* UDP ingest (ESP mesh -> gateway)                                          */
/* ========================================================================= */

static struct udp_pcb *s_udp_ingest;
static char            s_udp_buf[1600];

static void udp_send_text(struct udp_pcb *pcb, const ip_addr_t *addr, u16_t port,
                          const char *txt, size_t len)
{
    struct pbuf *q = pbuf_alloc(PBUF_TRANSPORT, (u16_t)len, PBUF_RAM);
    if (q != NULL) {
        memcpy(q->payload, txt, len);
        udp_sendto(pcb, q, addr, port);
        pbuf_free(q);
    }
}

static void udp_ingest_recv(void *arg, struct udp_pcb *pcb, struct pbuf *p,
                            const ip_addr_t *addr, u16_t port)
{
    (void)arg;
    size_t len = p->tot_len < sizeof s_udp_buf - 1 ? p->tot_len : sizeof s_udp_buf - 1;
    len = pbuf_copy_partial(p, s_udp_buf, (u16_t)len, 0);
    s_udp_buf[len] = '\0';
    pbuf_free(p);

    const char *err = NULL;
    int n = room_state_ingest_json(s_udp_buf, len, ip4_addr_get_u32(ip_2_ip4(addr)),
                                   HAL_GetTick(), &err);
    if (n > 0) {
        s_ingest_count += (uint32_t)n;
    } else {
        log_printf("[udp] rejected packet from %s:%u: %s\r\n",
                   ipaddr_ntoa(addr), port, err ? err : "?");
    }
#if UDP_INGEST_SEND_ACK
    char ack[96];
    int  k = (n > 0) ? snprintf(ack, sizeof ack, "{\"ok\":true,\"accepted\":%d}", n)
                     : snprintf(ack, sizeof ack, "{\"ok\":false,\"error\":\"%s\"}", err ? err : "invalid");
    if (k > 0) {
        udp_send_text(pcb, addr, port, ack, (size_t)k);
    }
#endif
}

/* ========================================================================= */
/* Discovery: UDP beacon + "DISCOVER" replies, mDNS                          */
/* ========================================================================= */

static struct udp_pcb *s_udp_disc;
static uint32_t        s_last_beacon;

static void udp_disc_recv(void *arg, struct udp_pcb *pcb, struct pbuf *p,
                          const ip_addr_t *addr, u16_t port)
{
    (void)arg;
    char req[16] = {0};
    pbuf_copy_partial(p, req, sizeof req - 1, 0);
    pbuf_free(p);
    if (strncmp(req, "DISCOVER", 8) == 0 && net_server_has_ip()) {
        char buf[512];
        int  n = info_json(buf, sizeof buf, HAL_GetTick());
        if (n > 0 && (size_t)n < sizeof buf) {
            udp_send_text(pcb, addr, port, buf, (size_t)n);
        }
    }
}

static void discovery_poll(uint32_t now)
{
    if (DISCOVERY_BEACON_MS == 0u || !net_server_has_ip() ||
        now - s_last_beacon < DISCOVERY_BEACON_MS) {
        return;
    }
    s_last_beacon = now;
    char buf[512];
    int  n = info_json(buf, sizeof buf, now);
    if (n > 0 && (size_t)n < sizeof buf) {
        udp_send_text(s_udp_disc, IP_ADDR_BROADCAST, UDP_DISCOVERY_PORT, buf, (size_t)n);
    }
}

#if ENABLE_MDNS
static void mdns_txt(struct mdns_service *service, void *userdata)
{
    (void)userdata;
    static const char path[] = "path=/api/status";
    static const char kind[] = "type=room-gateway";
    mdns_resp_add_service_txtitem(service, path, (u8_t)(sizeof path - 1));
    mdns_resp_add_service_txtitem(service, kind, (u8_t)(sizeof kind - 1));
}
#endif

/* ========================================================================= */
/* HTTP server (raw TCP API) + Server-Sent Events                            */
/* ========================================================================= */

typedef struct {
    bool            used;
    bool            keep_alive;
    bool            close_after;
    bool            sse;
    bool            in_process; /* re-entrancy guard for http_process() */
    bool            streaming;  /* response body streamed from `view` after tx */
    bool            upload;     /* request body goes straight into map_store */
    size_t          upload_left;
    map_view_t      view;       /* body source while streaming (map or static page) */
    size_t          stream_off;
    struct tcp_pcb *pcb;
    uint32_t        last_activity;
    uint32_t        sse_last_counter;
    uint32_t        sse_last_push;
    size_t          rx_len;
    size_t          tx_len;
    size_t          tx_off;
    char            rx[HTTP_RX_BUF_SIZE + 1];
    char            tx[HTTP_TX_BUF_SIZE];
} http_conn_t;

static http_conn_t     s_conns[HTTP_MAX_CONNS];
static char            s_body[HTTP_TX_BUF_SIZE]; /* scratch for response bodies */
static struct tcp_pcb *s_http_listen;
/* Set when http_close() had to tcp_abort() a pcb: LwIP requires the callback
 * that is currently running for that pcb to return ERR_ABRT. */
static bool            s_cb_aborted;

static const char CORS_HEADERS[] =
    "Access-Control-Allow-Origin: *\r\n"
    "Access-Control-Allow-Methods: GET, POST, PUT, DELETE, OPTIONS\r\n"
    "Access-Control-Allow-Headers: Content-Type, If-None-Match\r\n"
    "Access-Control-Expose-Headers: ETag\r\n"
    "Access-Control-Max-Age: 600\r\n";

/* The SVG is user-uploaded content served from the gateway's own origin:
 * forbid scripts/external loads if someone opens /api/map directly. */
static const char SVG_HEADERS[] =
    "Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'; img-src data:\r\n"
    "X-Content-Type-Options: nosniff\r\n";

static void http_close(http_conn_t *c, bool abort_conn);
static void http_process(http_conn_t *c);

static int count_sse(void)
{
    int n = 0;
    for (int i = 0; i < HTTP_MAX_CONNS; i++) {
        if (s_conns[i].used && s_conns[i].sse) n++;
    }
    return n;
}

/* Queue data[*off..len) into LwIP (copied). 0 = all queued, 1 = no room
 * left (resume from the sent/poll callback), -1 = connection error. */
static int tcp_queue(http_conn_t *c, const char *data, size_t len, size_t *off, bool more_after)
{
    while (*off < len) {
        size_t room = tcp_sndbuf(c->pcb);
        if (room == 0 || tcp_sndqueuelen(c->pcb) >= TCP_SND_QUEUELEN) {
            return 1;
        }
        size_t n = len - *off;
        if (n > room) n = room;
        if (n > 0xFFFFu) n = 0xFFFFu;
        u8_t flags = TCP_WRITE_FLAG_COPY;
        if (*off + n < len || more_after) flags |= TCP_WRITE_FLAG_MORE;
        err_t e = tcp_write(c->pcb, data + *off, (u16_t)n, flags);
        if (e == ERR_MEM) {
            if (n > TCP_MSS) {     /* retry with a smaller chunk */
                n = TCP_MSS;
                e = tcp_write(c->pcb, data + *off, (u16_t)n, flags);
            }
            if (e == ERR_MEM) return 1;
        }
        if (e != ERR_OK) {
            return -1;
        }
        *off += n;
    }
    return 0;
}

/* Push the pending response (tx buffer, then the streamed body if any) into
 * LwIP as far as it will take it. */
static void http_send(http_conn_t *c)
{
    int r = tcp_queue(c, c->tx, c->tx_len, &c->tx_off, c->streaming);
    if (r == 0 && c->streaming) {
        r = tcp_queue(c, c->view.data, c->view.len, &c->stream_off, false);
    }
    if (r < 0) {
        http_close(c, true);
        return;
    }
    tcp_output(c->pcb);

    if (r == 0) {
        c->tx_len = c->tx_off = 0;
        if (c->streaming) {
            c->streaming = false;
            map_store_release(&c->view); /* data is copied into LwIP: buffer free */
        }
        if (c->close_after) {
            http_close(c, false); /* FIN is queued after the data */
        } else if (!c->sse && c->rx_len > 0) {
            http_process(c);      /* pipelined request already buffered */
        }
    }
}

/* Response header into c->tx. extra = additional header lines or "". */
static int http_header(http_conn_t *c, int code, const char *reason, const char *ctype,
                       size_t body_len, const char *cache, const char *extra)
{
    return snprintf(c->tx, sizeof c->tx,
                    "HTTP/1.1 %d %s\r\n"
                    "Content-Type: %s\r\n"
                    "Content-Length: %u\r\n"
                    "Cache-Control: %s\r\n"
                    "%s%s"
                    "Connection: %s\r\n\r\n",
                    code, reason, ctype, (unsigned)body_len, cache, CORS_HEADERS, extra,
                    c->keep_alive ? "keep-alive" : "close");
}

/* Header in tx + body streamed from a referenced view (large or static
 * bodies: the map, the dashboard page). Takes ownership of *v. */
static void http_respond_stream(http_conn_t *c, int code, const char *reason, const char *ctype,
                                const char *cache, const char *extra, map_view_t *v, bool head_only)
{
    int h = http_header(c, code, reason, ctype, v->len, cache, extra);
    if (h < 0 || (size_t)h >= sizeof c->tx) {
        h = 0;
    }
    c->tx_len = (size_t)h;
    c->tx_off = 0;
    if (head_only || v->len == 0) {
        map_store_release(v);
    } else {
        c->view       = *v;
        c->stream_off = 0;
        c->streaming  = true;
        v->ref        = -1;
    }
    if (!c->keep_alive) {
        c->close_after = true;
    }
    http_send(c);
}

/* Build a complete response (header + body) into c->tx and start sending. */
static void http_respond(http_conn_t *c, int code, const char *reason, const char *ctype,
                         const char *body, size_t body_len, bool head_only)
{
    int h = http_header(c, code, reason, ctype, body_len, "no-store", "");
    if (h < 0 || (size_t)h + body_len > sizeof c->tx) {
        static const char err500[] =
            "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        memcpy(c->tx, err500, sizeof err500 - 1);
        c->tx_len      = sizeof err500 - 1;
        c->close_after = true;
    } else {
        if (!head_only && body_len > 0) {
            memcpy(c->tx + h, body, body_len);
        } else {
            body_len = 0;
        }
        c->tx_len = (size_t)h + body_len;
    }
    c->tx_off = 0;
    if (!c->keep_alive) {
        c->close_after = true;
    }
    http_send(c);
}

static void http_respond_json(http_conn_t *c, int code, const char *reason, const char *json, bool head)
{
    http_respond(c, code, reason, "application/json", json, strlen(json), head);
}

/* Map fields added to every /api/status snapshot and SSE event. */
static const char *status_extra(void)
{
    static char buf[160];
    snprintf(buf, sizeof buf,
             "\"map_available\":true,\"map_custom\":%s,\"map_bytes\":%lu,"
             "\"map_version\":\"%08lx\",\"layout_saved\":%s,",
             map_store_is_custom() ? "true" : "false", (unsigned long)map_store_bytes(),
             (unsigned long)map_store_crc(), persist_pending() ? "false" : "true");
    return buf;
}

/* Queue one SSE "status" event with the current snapshot. */
static void sse_push(http_conn_t *c, uint32_t now)
{
    static const char pre[] = "event: status\ndata: ";
    size_t            pl    = sizeof pre - 1;
    int n = room_state_to_json(c->tx + pl, sizeof c->tx - pl - 2, now, now, status_extra());
    if (n < 0) {
        return;
    }
    memcpy(c->tx, pre, pl);
    c->tx[pl + (size_t)n]     = '\n';
    c->tx[pl + (size_t)n + 1] = '\n';
    c->tx_len = pl + (size_t)n + 2;
    c->tx_off = 0;
    c->sse_last_push    = now;
    c->sse_last_counter = room_state_change_counter();
    http_send(c);
}

static void sse_start(http_conn_t *c, uint32_t now)
{
    int h = snprintf(c->tx, sizeof c->tx,
                     "HTTP/1.1 200 OK\r\n"
                     "Content-Type: text/event-stream\r\n"
                     "Cache-Control: no-cache\r\n"
                     "X-Accel-Buffering: no\r\n"
                     "%s"
                     "Connection: keep-alive\r\n\r\n"
                     "retry: 3000\n\n",
                     CORS_HEADERS);
    c->sse         = true;
    c->keep_alive  = true;
    c->close_after = false;
    c->rx_len      = 0;
    /* Detect phones that walk away without closing (TCP keepalive). */
    ip_set_option(c->pcb, SOF_KEEPALIVE);
    c->pcb->keep_idle  = 10000;
    c->pcb->keep_intvl = 2000;
    c->pcb->keep_cnt   = 3;

    c->tx_len = (size_t)h;
    c->tx_off = 0;
    http_send(c);
    if (c->used && c->tx_len == 0) {
        sse_push(c, now);
    } else {
        c->sse_last_push = 0; /* push as soon as the header has drained */
    }
}

static bool str_ieq_prefix(const char *s, const char *prefix)
{
    for (; *prefix; s++, prefix++) {
        if (tolower((unsigned char)*s) != tolower((unsigned char)*prefix)) return false;
    }
    return true;
}

static bool query_u32(const char *query, const char *key, uint32_t *out)
{
    size_t kl = strlen(key);
    for (const char *q = query; q && *q; ) {
        if (strncmp(q, key, kl) == 0 && q[kl] == '=') {
            char *end;
            unsigned long v = strtoul(q + kl + 1, &end, 10);
            if (end == q + kl + 1) return false;
            *out = (uint32_t)v;
            return true;
        }
        q = strchr(q, '&');
        if (q) q++;
    }
    return false;
}

/* ---- Map upload (body streamed straight into map_store) ------------------ */

static void upload_complete(http_conn_t *c)
{
    c->upload = false;
    map_err_t e = map_store_upload_finish();
    if (e == MAP_OK) {
        snprintf(s_body, sizeof s_body,
                 "{\"status\":\"ok\",\"ok\":true,\"bytes_stored\":%lu,\"map_version\":\"%08lx\","
                 "\"persisted\":%s}",
                 (unsigned long)map_store_bytes(), (unsigned long)map_store_crc(),
                 ENABLE_FLASH_PERSIST ? "\"pending\"" : "false");
        http_respond_json(c, 200, "OK", s_body, false);
    } else {
        snprintf(s_body, sizeof s_body, "{\"status\":\"error\",\"ok\":false,\"error\":\"%s\"}",
                 map_store_err_str(e));
        http_respond_json(c, e == MAP_ERR_NOT_SVG ? 415 : 400,
                          e == MAP_ERR_NOT_SVG ? "Unsupported Media Type" : "Bad Request", s_body, false);
    }
}

/* Copy up to n body bytes into the upload buffer; returns bytes taken. */
static size_t upload_feed(http_conn_t *c, const char *data, size_t n)
{
    size_t space;
    char  *dst = map_store_upload_ptr(&space);
    if (n > c->upload_left) n = c->upload_left;
    if (n > space) n = space;
    if (dst != NULL && n > 0) {
        memcpy(dst, data, n);
        map_store_upload_advance(n);
        c->upload_left -= n;
    }
    return n;
}

static void send_100_continue(http_conn_t *c)
{
    static const char msg[] = "HTTP/1.1 100 Continue\r\n\r\n";
    if (tcp_write(c->pcb, msg, sizeof msg - 1, TCP_WRITE_FLAG_COPY) == ERR_OK) {
        tcp_output(c->pcb);
    }
}

/* Answer a location update: updated/rejected counts, plus the room when one changed. */
static void respond_location(http_conn_t *c, const room_loc_result_t *res, uint32_t now)
{
    if (res->updated == 0) {
        snprintf(s_body, sizeof s_body, "{\"ok\":false,\"updated\":0,\"rejected\":%d,\"error\":\"%s\"}",
                 res->rejected, res->err ? res->err : "invalid");
        if (res->table_full) {
            http_respond_json(c, 507, "Insufficient Storage", s_body, false);
        } else {
            http_respond_json(c, 400, "Bad Request", s_body, false);
        }
        return;
    }
    int n = snprintf(s_body, sizeof s_body, "{\"ok\":true,\"updated\":%d,\"rejected\":%d",
                     res->updated, res->rejected);
    if (res->err != NULL && res->rejected > 0 && n > 0 && (size_t)n < sizeof s_body) {
        n += snprintf(s_body + n, sizeof s_body - (size_t)n, ",\"error\":\"%s\"", res->err);
    }
    if (res->updated == 1 && n > 0 && (size_t)n + 10 < sizeof s_body) {
        memcpy(s_body + n, ",\"room\":", 8);
        int r = room_state_room_json(res->last_room_id, s_body + n + 8,
                                     sizeof s_body - (size_t)n - 10, now);
        if (r > 0) n += 8 + r;
    }
    if (n > 0 && (size_t)n + 2 <= sizeof s_body) {
        s_body[n++] = '}';
        s_body[n]   = '\0';
    }
    http_respond_json(c, 200, "OK", s_body, false);
}

/* "/api/rooms/123/location" -> 123 */
static bool path_room_location(const char *path, uint32_t *id)
{
    static const char pre[] = "/api/rooms/";
    if (strncmp(path, pre, sizeof pre - 1) != 0) return false;
    const char *p = path + sizeof pre - 1;
    char *end;
    if (*p < '0' || *p > '9') return false;
    unsigned long v = strtoul(p, &end, 10);
    if (strcmp(end, "/location") != 0 || v == 0 || v > 0x7FFFFFFFul) return false;
    *id = (uint32_t)v;
    return true;
}

/* Parse and answer one complete request at the start of c->rx.
 * @return number of request bytes to consume, 0 if the request is incomplete.
 *         Error paths clear rx themselves and return 1. */
static size_t http_handle_one(http_conn_t *c)
{
    c->rx[c->rx_len] = '\0';
    char *hdr_end = strstr(c->rx, "\r\n\r\n");
    if (hdr_end == NULL) {
        if (c->rx_len >= HTTP_RX_BUF_SIZE) {
            c->keep_alive = false;
            c->rx_len     = 0;
            http_respond_json(c, 431, "Request Header Fields Too Large",
                              "{\"ok\":false,\"error\":\"headers too large\"}", false);
            return 1;
        }
        return 0;
    }
    size_t hdr_len = (size_t)(hdr_end - c->rx) + 4;

    /* Request line: METHOD SP PATH SP VERSION */
    char method[8] = {0}, target[128] = {0}, version[10] = {0};
    if (sscanf(c->rx, "%7s %127s %9s", method, target, version) != 3) {
        c->keep_alive = false;
        c->rx_len     = 0;
        http_respond_json(c, 400, "Bad Request", "{\"ok\":false,\"error\":\"bad request line\"}", false);
        return 1;
    }

    /* Headers we care about */
    size_t content_length = 0;
    bool   has_length     = false;
    bool   chunked        = false;
    bool   expect_100     = false;
    char   if_none_match[24] = {0};
    bool   keep_alive     = (strcmp(version, "HTTP/1.1") == 0);
    for (char *line = strstr(c->rx, "\r\n") + 2; line < hdr_end; ) {
        char *eol = strstr(line, "\r\n");
        if (eol == NULL) break;
        if (str_ieq_prefix(line, "content-length:")) {
            content_length = (size_t)strtoul(line + 15, NULL, 10);
            has_length     = true;
        } else if (str_ieq_prefix(line, "transfer-encoding:")) {
            chunked = true; /* any transfer coding: we only accept Content-Length */
        } else if (str_ieq_prefix(line, "expect:")) {
            const char *v = line + 7;
            while (*v == ' ') v++;
            expect_100 = str_ieq_prefix(v, "100-continue");
        } else if (str_ieq_prefix(line, "if-none-match:")) {
            const char *v = line + 14;
            while (*v == ' ') v++;
            size_t n = (size_t)(eol - v);
            if (n >= sizeof if_none_match) n = sizeof if_none_match - 1;
            memcpy(if_none_match, v, n);
        } else if (str_ieq_prefix(line, "connection:")) {
            const char *v = line + 11;
            while (*v == ' ') v++;
            if (str_ieq_prefix(v, "close")) keep_alive = false;
            else if (str_ieq_prefix(v, "keep-alive")) keep_alive = true;
        }
        line = eol + 2;
    }
    c->keep_alive = keep_alive;

    char  *query    = strchr(target, '?');
    if (query) *query++ = '\0';
    bool   is_get   = strcmp(method, "GET") == 0;
    bool   is_head  = strcmp(method, "HEAD") == 0;
    bool   is_post  = strcmp(method, "POST") == 0;
    bool   is_put   = strcmp(method, "PUT") == 0;
    bool   is_del   = strcmp(method, "DELETE") == 0;
    uint32_t now    = HAL_GetTick();

    if (chunked && (is_post || is_put)) {
        c->keep_alive = false;
        c->rx_len     = 0;
        http_respond_json(c, 411, "Length Required",
                          "{\"ok\":false,\"error\":\"send the body with Content-Length (no chunked encoding)\"}", false);
        return 1;
    }

    /* ---- POST/PUT /api/map: body may be far larger than rx, stream it ---- */
    if ((is_post || is_put) && strcmp(target, "/api/map") == 0) {
        map_err_t e = has_length ? map_store_upload_begin(content_length) : MAP_ERR_EMPTY;
        if (e != MAP_OK) {
            c->keep_alive = false;
            c->rx_len     = 0;
            if (e == MAP_ERR_TOO_LARGE) {
                snprintf(s_body, sizeof s_body,
                         "{\"status\":\"error\",\"ok\":false,\"error\":\"SVG too large\",\"max_bytes\":%lu}",
                         (unsigned long)MAP_SVG_MAX_BYTES);
                http_respond_json(c, 413, "Payload Too Large", s_body, false);
            } else if (e == MAP_ERR_BUSY) {
                http_respond_json(c, 503, "Service Unavailable",
                                  "{\"status\":\"error\",\"ok\":false,\"error\":\"map store busy, retry in a few seconds\"}", false);
            } else {
                http_respond_json(c, has_length ? 400 : 411, has_length ? "Bad Request" : "Length Required",
                                  "{\"status\":\"error\",\"ok\":false,\"error\":\"empty body\"}", false);
            }
            return 1;
        }
        c->upload      = true;
        c->upload_left = content_length;
        log_printf("[map] receiving %lu byte SVG from %s\r\n", (unsigned long)content_length,
                   ipaddr_ntoa(&c->pcb->remote_ip));
        size_t taken = upload_feed(c, c->rx + hdr_len, c->rx_len - hdr_len);
        if (c->upload_left == 0) {
            upload_complete(c);
        } else if (expect_100) {
            send_100_continue(c);
        }
        return hdr_len + taken;
    }

    if (content_length > HTTP_RX_BUF_SIZE - hdr_len) {
        c->keep_alive = false;
        c->rx_len     = 0;
        http_respond_json(c, 413, "Payload Too Large", "{\"ok\":false,\"error\":\"body too large\"}", false);
        return 1;
    }
    if (c->rx_len < hdr_len + content_length) {
        if (expect_100 && c->rx_len == hdr_len) {
            send_100_continue(c);
        }
        return 0; /* wait for the rest of the body */
    }

    char  *body     = c->rx + hdr_len;
    size_t req_len  = hdr_len + content_length;
    uint32_t loc_id = 0;

    /* The response is built before consuming the request (body is in rx). */
    if (strcmp(method, "OPTIONS") == 0) {
        http_respond(c, 204, "No Content", "text/plain", NULL, 0, false);
    } else if ((is_get || is_head) && (strcmp(target, "/") == 0 || strcmp(target, "/index.html") == 0)) {
        map_view_t v = {.data = WEB_INDEX_HTML, .len = sizeof WEB_INDEX_HTML - 1, .ref = -1};
        http_respond_stream(c, 200, "OK", "text/html; charset=utf-8", "no-cache", "", &v, is_head);
    } else if ((is_get || is_head) && strcmp(target, "/api/map") == 0) {
        map_view_t v;
        char       etag[16], extra[sizeof SVG_HEADERS + 40];
        map_store_acquire(&v);
        snprintf(etag, sizeof etag, "\"%08lx\"", (unsigned long)map_store_crc());
        snprintf(extra, sizeof extra, "ETag: %s\r\n%s", etag, SVG_HEADERS);
        if (if_none_match[0] != '\0' && strstr(if_none_match, etag) != NULL) {
            size_t len = v.len;
            map_store_release(&v);
            /* 304: headers only (Content-Length describes the 200 body). */
            int h = http_header(c, 304, "Not Modified", "image/svg+xml; charset=utf-8", len, "no-cache", extra);
            c->tx_len = (h > 0 && (size_t)h < sizeof c->tx) ? (size_t)h : 0;
            c->tx_off = 0;
            if (!c->keep_alive) c->close_after = true;
            http_send(c);
        } else {
            http_respond_stream(c, 200, "OK", "image/svg+xml; charset=utf-8", "no-cache", extra, &v, is_head);
        }
    } else if (is_del && strcmp(target, "/api/map") == 0) {
        map_store_reset_default();
        snprintf(s_body, sizeof s_body, "{\"status\":\"ok\",\"ok\":true,\"bytes_stored\":%lu,\"map_custom\":false}",
                 (unsigned long)map_store_bytes());
        http_respond_json(c, 200, "OK", s_body, false);
    } else if ((is_post || is_put) &&
               (strcmp(target, "/api/room/location") == 0 || strcmp(target, "/api/rooms/locations") == 0 ||
                path_room_location(target, &loc_id))) {
        room_loc_result_t res;
        room_state_location_json(body, content_length, loc_id, now, &res);
        if (res.updated > 0) {
            log_printf("[map] %d room location(s) updated from %s\r\n", res.updated,
                       ipaddr_ntoa(&c->pcb->remote_ip));
        }
        respond_location(c, &res, now);
    } else if ((is_get || is_head) && (strcmp(target, "/api/status") == 0 || strcmp(target, "/api/rooms") == 0)) {
        int n = room_state_to_json(s_body, sizeof s_body, now, now, status_extra());
        if (n < 0) {
            http_respond_json(c, 500, "Internal Server Error", "{\"ok\":false,\"error\":\"snapshot too large\"}", is_head);
        } else {
            http_respond(c, 200, "OK", "application/json", s_body, (size_t)n, is_head);
        }
    } else if (is_get && strcmp(target, "/api/events") == 0) {
        if (count_sse() >= HTTP_MAX_SSE_CLIENTS) {
            c->keep_alive = false;
            http_respond_json(c, 503, "Service Unavailable", "{\"ok\":false,\"error\":\"too many event streams\"}", false);
        } else {
            c->rx_len = 0;
            sse_start(c, now);
            return 1;
        }
    } else if ((is_get || is_head) && strcmp(target, "/api/info") == 0) {
        int n = info_json(s_body, sizeof s_body, now);
        if (n > 1 && (size_t)n < sizeof s_body) {
            n--; /* reopen the object to append map + persistence info */
            n += snprintf(s_body + n, sizeof s_body - (size_t)n,
                          ",\"map\":{\"path\":\"/api/map\",\"custom\":%s,\"bytes\":%lu,\"max_bytes\":%lu,"
                          "\"version\":\"%08lx\"},\"persist\":",
                          map_store_is_custom() ? "true" : "false", (unsigned long)map_store_bytes(),
                          (unsigned long)MAP_SVG_MAX_BYTES, (unsigned long)map_store_crc());
            if ((size_t)n < sizeof s_body) {
                int k = persist_info_json(s_body + n, sizeof s_body - (size_t)n);
                if (k > 0) n += k;
            }
            if ((size_t)n + 1 < sizeof s_body) {
                s_body[n++] = '}';
                s_body[n]   = '\0';
            }
        }
        http_respond(c, 200, "OK", "application/json", s_body,
                     (n > 0 && (size_t)n < sizeof s_body) ? (size_t)n : 0, is_head);
    } else if (is_post && (strcmp(target, "/api/room") == 0 || strcmp(target, "/api/rooms") == 0)) {
        const char *err = NULL;
        int n = room_state_ingest_json(body, content_length,
                                       ip4_addr_get_u32(ip_2_ip4(&c->pcb->remote_ip)), now, &err);
        if (n > 0) {
            s_ingest_count += (uint32_t)n;
            snprintf(s_body, sizeof s_body, "{\"ok\":true,\"accepted\":%d}", n);
            http_respond_json(c, 200, "OK", s_body, false);
        } else {
            snprintf(s_body, sizeof s_body, "{\"ok\":false,\"error\":\"%s\"}", err ? err : "invalid");
            http_respond_json(c, 400, "Bad Request", s_body, false);
        }
    } else if (is_del && strcmp(target, "/api/room") == 0) {
        uint32_t id;
        if (query_u32(query, "id", &id) && room_state_remove(id)) {
            log_printf("[http] room %lu removed\r\n", (unsigned long)id);
            http_respond_json(c, 200, "OK", "{\"ok\":true}", false);
        } else {
            http_respond_json(c, 404, "Not Found", "{\"ok\":false,\"error\":\"unknown room\"}", false);
        }
    } else if (strncmp(target, "/api/", 5) == 0 || strcmp(target, "/") == 0) {
        http_respond_json(c, 405, "Method Not Allowed", "{\"ok\":false,\"error\":\"method not allowed\"}", is_head);
    } else {
        http_respond_json(c, 404, "Not Found", "{\"ok\":false,\"error\":\"not found\"}", is_head);
    }

    return req_len;
}

/* Answer every complete request in c->rx (supports keep-alive + pipelining:
 * the next request is handled once the previous response is fully queued). */
static void http_process(http_conn_t *c)
{
    if (c->in_process) {
        return;
    }
    c->in_process = true;
    while (c->used && !c->sse && !c->upload && c->tx_len == 0 && c->rx_len > 0) {
        size_t used = http_handle_one(c);
        if (used == 0 || !c->used) {
            break;
        }
        if (c->rx_len > used) {
            memmove(c->rx, c->rx + used, c->rx_len - used);
            c->rx_len -= used;
        } else {
            c->rx_len = 0;
        }
    }
    c->in_process = false;
}

/* ---- LwIP callbacks ----------------------------------------------------- */

static void http_free_slot(http_conn_t *c)
{
    if (c->upload) {          /* connection lost mid-upload: keep the old map */
        map_store_upload_abort();
        c->upload = false;
        log_printf("[map] upload aborted (connection closed)\r\n");
    }
    if (c->streaming) {
        map_store_release(&c->view);
        c->streaming = false;
    }
    c->used = false;
    c->pcb  = NULL;
}

static void http_close(http_conn_t *c, bool abort_conn)
{
    struct tcp_pcb *pcb = c->pcb;
    http_free_slot(c);
    if (pcb == NULL) return;
    tcp_arg(pcb, NULL);
    tcp_recv(pcb, NULL);
    tcp_sent(pcb, NULL);
    tcp_err(pcb, NULL);
    tcp_poll(pcb, NULL, 0);
    if (abort_conn || tcp_close(pcb) != ERR_OK) {
        tcp_abort(pcb);
        s_cb_aborted = true;
    }
}

static err_t http_recv_cb(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    http_conn_t *c = (http_conn_t *)arg;
    s_cb_aborted   = false;
    if (c == NULL) {
        if (p) pbuf_free(p);
        tcp_abort(pcb);
        return ERR_ABRT;
    }
    if (p == NULL) { /* peer closed */
        http_close(c, false);
        return s_cb_aborted ? ERR_ABRT : ERR_OK;
    }
    if (err != ERR_OK) {
        pbuf_free(p);
        return err;
    }
    c->last_activity = HAL_GetTick();
    tcp_recved(pcb, p->tot_len);

    if (c->sse) { /* SSE clients have nothing to say; discard */
        pbuf_free(p);
        return ERR_OK;
    }
    /* Map upload in progress: body bytes go straight to the SVG buffer. */
    u16_t off = 0;
    if (c->upload) {
        size_t space;
        char  *dst  = map_store_upload_ptr(&space);
        size_t take = p->tot_len < c->upload_left ? p->tot_len : c->upload_left;
        if (take > space) take = space;
        if (dst != NULL && take > 0) {
            pbuf_copy_partial(p, dst, (u16_t)take, 0);
            map_store_upload_advance(take);
            c->upload_left -= take;
        }
        off = (u16_t)take;
    }
    size_t avail = (size_t)(p->tot_len - off);
    size_t space = HTTP_RX_BUF_SIZE - c->rx_len;
    size_t n     = avail < space ? avail : space;
    if (n > 0) {
        pbuf_copy_partial(p, c->rx + c->rx_len, (u16_t)n, off);
        c->rx_len += n;
    }
    bool overflow = avail > space;
    pbuf_free(p);

    if (c->upload && c->upload_left == 0) {
        upload_complete(c);   /* responds; later pipelined data waits in rx */
        return s_cb_aborted ? ERR_ABRT : ERR_OK;
    }
    if (overflow && c->tx_len == 0) {
        c->keep_alive = false;
        c->rx_len     = 0;
        http_respond_json(c, 413, "Payload Too Large", "{\"ok\":false,\"error\":\"request too large\"}", false);
        return s_cb_aborted ? ERR_ABRT : ERR_OK;
    }
    http_process(c);
    return s_cb_aborted ? ERR_ABRT : ERR_OK;
}

static err_t http_sent_cb(void *arg, struct tcp_pcb *pcb, u16_t len)
{
    http_conn_t *c = (http_conn_t *)arg;
    (void)pcb; (void)len;
    s_cb_aborted = false;
    if (c != NULL && c->used) {
        c->last_activity = HAL_GetTick();
        if (c->tx_len > 0 || c->streaming) http_send(c);
    }
    return s_cb_aborted ? ERR_ABRT : ERR_OK;
}

static err_t http_poll_cb(void *arg, struct tcp_pcb *pcb)
{
    http_conn_t *c = (http_conn_t *)arg;
    s_cb_aborted   = false;
    if (c == NULL || !c->used) {
        tcp_abort(pcb);
        return ERR_ABRT;
    }
    if (c->tx_len > 0 || c->streaming) {
        http_send(c);
    } else if (!c->sse && HAL_GetTick() - c->last_activity > HTTP_IDLE_TIMEOUT_MS) {
        http_close(c, false);
    }
    return s_cb_aborted ? ERR_ABRT : ERR_OK;
}

static void http_err_cb(void *arg, err_t err)
{
    http_conn_t *c = (http_conn_t *)arg;
    (void)err;
    if (c != NULL) {
        http_free_slot(c); /* pcb already freed by LwIP */
    }
}

static err_t http_accept_cb(void *arg, struct tcp_pcb *newpcb, err_t err)
{
    (void)arg;
    if (err != ERR_OK || newpcb == NULL) {
        return ERR_VAL;
    }
    http_conn_t *c = NULL;
    for (int i = 0; i < HTTP_MAX_CONNS; i++) {
        if (!s_conns[i].used) {
            c = &s_conns[i];
            break;
        }
    }
    if (c == NULL) {
        tcp_abort(newpcb);
        return ERR_ABRT;
    }
    c->used             = true;
    c->pcb              = newpcb;
    c->keep_alive       = true;
    c->close_after      = false;
    c->sse              = false;
    c->in_process       = false;
    c->streaming        = false;
    c->upload           = false;
    c->upload_left      = 0;
    c->view.ref         = -1;
    c->stream_off       = 0;
    c->rx_len           = 0;
    c->tx_len           = 0;
    c->tx_off           = 0;
    c->last_activity    = HAL_GetTick();
    c->sse_last_counter = 0;
    c->sse_last_push    = 0;

    tcp_setprio(newpcb, TCP_PRIO_NORMAL);
    tcp_nagle_disable(newpcb); /* low latency for small JSON replies */
    tcp_arg(newpcb, c);
    tcp_recv(newpcb, http_recv_cb);
    tcp_sent(newpcb, http_sent_cb);
    tcp_err(newpcb, http_err_cb);
    tcp_poll(newpcb, http_poll_cb, 2); /* every ~1 s */
    return ERR_OK;
}

static void sse_poll(uint32_t now)
{
    uint32_t counter = room_state_change_counter();
    for (int i = 0; i < HTTP_MAX_CONNS; i++) {
        http_conn_t *c = &s_conns[i];
        if (!c->used || !c->sse || c->tx_len > 0) {
            continue; /* slow client: skip this frame instead of queueing */
        }
        bool changed  = counter != c->sse_last_counter && now - c->sse_last_push >= SSE_MIN_GAP_MS;
        bool periodic = now - c->sse_last_push >= SSE_PUSH_INTERVAL_MS;
        if (changed || periodic) {
            sse_push(c, now);
        }
    }
}

/* ========================================================================= */
/* Init / poll                                                               */
/* ========================================================================= */

void net_server_init(void)
{
    lwip_init();

    netif_add(&s_netif, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4, NULL,
              ethernetif_init, ethernet_input);
    netif_set_default(&s_netif);
    netif_set_hostname(&s_netif, GATEWAY_HOSTNAME);
    netif_set_link_down(&s_netif);

    /* UDP ingest */
    s_udp_ingest = udp_new();
    if (s_udp_ingest == NULL || udp_bind(s_udp_ingest, IP4_ADDR_ANY, UDP_INGEST_PORT) != ERR_OK) {
        log_printf("[net] UDP %u bind failed\r\n", (unsigned)UDP_INGEST_PORT);
    } else {
        udp_recv(s_udp_ingest, udp_ingest_recv, NULL);
    }

    /* UDP discovery */
    s_udp_disc = udp_new();
    if (s_udp_disc == NULL || udp_bind(s_udp_disc, IP4_ADDR_ANY, UDP_DISCOVERY_PORT) != ERR_OK) {
        log_printf("[net] UDP %u bind failed\r\n", (unsigned)UDP_DISCOVERY_PORT);
    } else {
        ip_set_option(s_udp_disc, SOF_BROADCAST);
        udp_recv(s_udp_disc, udp_disc_recv, NULL);
    }

    /* HTTP */
    struct tcp_pcb *pcb = tcp_new();
    if (pcb == NULL || tcp_bind(pcb, IP4_ADDR_ANY, HTTP_PORT) != ERR_OK) {
        log_printf("[net] HTTP bind :%u failed\r\n", (unsigned)HTTP_PORT);
    } else {
        s_http_listen = tcp_listen(pcb);
        tcp_accept(s_http_listen, http_accept_cb);
    }

#if ENABLE_MDNS
    mdns_resp_init();
    if (mdns_resp_add_netif(&s_netif, GATEWAY_HOSTNAME, 120) == ERR_OK) {
        mdns_resp_add_service(&s_netif, "Room Gateway", "_http", DNSSD_PROTO_TCP,
                              HTTP_PORT, 120, mdns_txt, NULL);
    } else {
        log_printf("[net] mDNS init failed\r\n");
    }
#endif

    log_printf("[net] LwIP %s up, waiting for Ethernet link...\r\n", LWIP_VERSION_STRING);
}

void net_server_poll(uint32_t now)
{
    ethernetif_input_poll(&s_netif);
    ethernetif_link_poll(&s_netif, now);
    sys_check_timeouts();
    addressing_poll(now);
    discovery_poll(now);
    sse_poll(now);
}
