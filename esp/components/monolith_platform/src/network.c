/*
 * network.c — WiFi + TLS + WebSocket pump (monolith_platform, every board's)
 *
 *   ┌──────────┐   xTaskCreate(network_run)
 *   │ network_ │ ─────────────────────────────────┐
 *   │   run    │                                  │
 *   └────┬─────┘                                  │
 *        │ wait WIFI_CONNECTED_BIT                │
 *        ▼                                        │
 *   ┌──────────┐   esp_transport_connect          │
 *   │ connect  │ ───────────────► concentrator    │
 *   └────┬─────┘                                  │
 *        │ on success                             │
 *        ▼                                        │
 *   ┌──────────┐   esp_transport_read             │
 *   │ rx_pump  │ ──► rx_parser ──► proto_parse ──► handler_dispatch
 *   └────┬─────┘                                  │
 *        │ on error / close                       │
 *        ▼                                        │
 *   ┌──────────┐                                  │
 *   │disconnect│ ─────────────────────────────────┘
 *   └──────────┘   backoff and retry
 *
 * Inbound frames are line-oriented but tolerant of WS message
 * boundaries (the concentrator delivers one frame per WS message
 * without a trailing newline).
 *
 * Outbound writes can come from any task; tx_mutex serializes them
 * against each other and against teardown.
 */

#include "esp_heap_caps.h"
#include "network.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_system.h"
#include <errno.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "esp_log.h"
#include "freertos/task.h"
#include "esp_transport_ssl.h"
#include "esp_transport_ws.h"

#include "net/wifi.h"
#include "net/certs.h"
#include "net/tls_creds.h"
#include "esp_tls.h"
#include "mbedtls/ssl.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "mp_fmt.h"
#include "mp_platform.h"
#include "mlrx.h"
#include "ota.h"
#include "utils.h"

#include "sdkconfig.h"

static const char *TAG = "NETWORK";

/* ================================================================== */
/* Tunables                                                           */
/* ================================================================== */

#define NET_CONNECT_TIMEOUT_MS    10000
#define NET_READ_TIMEOUT_MS        5000
#define NET_WRITE_TIMEOUT_MS       5000
#define NET_TX_MUTEX_WAIT_MS       1000

/* WS application-level ping after this much idle time */
#define NET_KEEPALIVE_MS          20000

/* Reconnect backoff: NET_BACKOFF_MIN_MS << attempt, capped */
#define NET_BACKOFF_MIN_MS         1000
#define NET_BACKOFF_MAX_MS        30000
#define NET_BACKOFF_MAX_SHIFT          5

/* RX line buffer must hold one full proto frame */
#define NET_LINE_MAX              PROTO_MAX_FRAME

/* Bytes pulled per esp_transport_read() call */
#define NET_RX_CHUNK                128

/* WS handshake parameters */
#define NET_WS_PATH                 "/"

/* ================================================================== */
/* RX line parser                                                     */
/* ================================================================== */

/*
 * One WebSocket message is exactly one frame. Since monolink 1.0.0 the hub
 * passes an argument's bytes unchanged and CR and LF are data in it, so a
 * message is NEVER split on them: a text that carried "\n2:x:FORGED:..." would
 * otherwise become a second frame, from a sender nobody checked. The payloads
 * of a message's WebSocket frames are gathered (mlrx.h) and parsed whole when
 * the last one is complete; one over NET_LINE_MAX is dropped whole.
 */
typedef struct
{
    char   buf[NET_LINE_MAX];
    mlrx_t m;
} rx_parser_t;

static void
rx_reset(rx_parser_t *p)
{
    mlrx_init(&p->m, p->buf, sizeof(p->buf));
}

/* A connection's receive buffers: the line parser and the parsed frame -- about
 * 2.4 KB, on the heap, one set per Network (they were static while there was one;
 * the task's stack cannot spare them). */
struct net_rx
{
    rx_parser_t  parser;
    proto_frame_t f;
};

/* Every connection of the board, so that a restart can say goodbye on all of them. */
#define NET_MAX 2
static Network *s_all[NET_MAX];

/* ================================================================== */
/* Forward declarations                                               */
/* ================================================================== */

static esp_err_t  net_connect      (Network *net, cred_src_t *src);
static void       net_disconnect   (Network *net);
static esp_err_t  net_fresh_wss    (Network *net);
static void       net_rx_pump      (Network *net);

static void       deliver_line     (Network *net, const char *line, size_t len);
static void       rx_feed          (Network *net, rx_parser_t *p,
                                    const char *buf, int n, bool frame_done, bool fin);

static esp_err_t  tx_send          (Network *net, const char *buf, int len);
static esp_err_t  ws_keepalive     (Network *net);

static uint32_t   backoff_ms       (uint32_t attempt);

/* ================================================================== */
/* Helpers                                                            */
/* ================================================================== */

static uint32_t
backoff_ms(uint32_t attempt)
{
    if (attempt > NET_BACKOFF_MAX_SHIFT)
    { attempt = NET_BACKOFF_MAX_SHIFT; }

    uint32_t v = NET_BACKOFF_MIN_MS << attempt;
    if (v > NET_BACKOFF_MAX_MS)
    { v = NET_BACKOFF_MAX_MS; }
    return v;
}

/* ================================================================== */
/* TX path                                                            */
/* ================================================================== */

/*
 * Single-writer protected by tx_mutex.  Any failure flips
 * net->connected = false so the RX pump's next iteration tears the
 * connection down and triggers a reconnect.
 *
 * As a TEXT frame: the hub takes nothing else, and the transport's plain
 * write sends BINARY.
 */
static esp_err_t
tx_send(Network *net, const char *buf, int len)
{
    if (!net->connected)
    { return ESP_ERR_INVALID_STATE; }

    if (xSemaphoreTake(net->tx_mutex,
                       pdMS_TO_TICKS(NET_TX_MUTEX_WAIT_MS)) != pdTRUE)
    {
        ESP_LOGW(TAG, "tx mutex timeout");
        return ESP_ERR_TIMEOUT;
    }

    esp_err_t rc = ESP_OK;

    if (!net->connected)
    { rc = ESP_ERR_INVALID_STATE; goto out; }

    /* FIN set: send_raw takes the opcode byte as given, and without FIN a
     * frame opens a fragmented message — the hub closes the connection
     * when the next one starts a new message instead of continuing it. */
    int sent = esp_transport_ws_send_raw(net->wss, WS_TRANSPORT_OPCODES_TEXT | WS_TRANSPORT_OPCODES_FIN,
                                         buf, len, NET_WRITE_TIMEOUT_MS);
    if (sent < 0)
    {
        ESP_LOGE(TAG, "transport_write failed, errno=%d", errno);
        net->connected = false;
        rc = ESP_FAIL;
    }
    else if (sent != len)
    {
        ESP_LOGW(TAG, "short write %d/%d", sent, len);
        net->connected = false;
        rc = ESP_FAIL;
    }
    else
    {
        net->stats.frames_tx++;
        net->last_tx = xTaskGetTickCount();
    }

out:
    xSemaphoreGive(net->tx_mutex);
    return rc;
}

/*
 * Send a WS PONG (opcode 0xA) carrying data: the answer to a ping, or,
 * empty and unasked, a heartbeat -- RFC 6455 5.5.3 allows one, and the
 * hub counts it as life.
 */
static esp_err_t
ws_pong(Network *net, char *data, int len)
{
    if (!net->connected)
    { return ESP_ERR_INVALID_STATE; }

    if (xSemaphoreTake(net->tx_mutex,
                       pdMS_TO_TICKS(NET_TX_MUTEX_WAIT_MS)) != pdTRUE)
    { return ESP_ERR_TIMEOUT; }

    esp_err_t rc = ESP_OK;

    if (!net->connected)
    { rc = ESP_ERR_INVALID_STATE; goto out; }

    int sent = esp_transport_ws_send_raw(net->wss,
                                         WS_TRANSPORT_OPCODES_PONG | WS_TRANSPORT_OPCODES_FIN,
                                         data, len,
                                         NET_WRITE_TIMEOUT_MS);
    if (sent < 0)
    {
        ESP_LOGW(TAG, "ws pong failed, errno=%d", errno);
        net->connected = false;
        rc = ESP_FAIL;
    }
    else
    {
        ESP_LOGD(TAG, "ws pong sent");
        net->last_tx = xTaskGetTickCount();
    }

out:
    xSemaphoreGive(net->tx_mutex);
    return rc;
}

/*
 * The heartbeat.  The hub drops a client it hears nothing from for 75 s,
 * and its pings are empty -- which the transport reads exactly as it reads
 * silence, so a board cannot count on seeing them to answer.  Instead it sends
 * an empty PONG whenever it has sent nothing for NET_KEEPALIVE_MS: by what
 * it sent, not what it heard, since a hub talking to a board still wants to
 * hear from it.
 */
static esp_err_t
ws_keepalive(Network *net)
{
    uint32_t quiet_ms = (xTaskGetTickCount() - net->last_tx) * portTICK_PERIOD_MS;
    if (quiet_ms < NET_KEEPALIVE_MS)
    { return ESP_OK; }
    return ws_pong(net, NULL, 0);
}

/* ================================================================== */
/* RX path                                                            */
/* ================================================================== */

/*
 * Hand a single completed line to the proto parser and dispatcher.
 * `line` is not NUL-terminated and is not modified.
 */
static void
deliver_line(Network *net, const char *line, size_t len)
{
    if (len == 0)
    { return; }

    /* Heap, not stack: ~1.2 KB, which the RX task's stack cannot spare. Only
     * this connection's task calls deliver_line, and it does so one line at a
     * time, so there is no sharing to guard against. The line is parsed where
     * it lies: the core takes a pointer and a length. */
    proto_frame_t *f = &net->rx->f;

    if (proto_parse(line, len, f) != ESP_OK)
    {
        ESP_LOGW(TAG, "malformed frame dropped (%u B)", (unsigned)len);
        net->stats.frames_dropped++;
        return;
    }

    net->stats.frames_rx++;
    if (net->hooks.on_frame) { net->hooks.on_frame(net, f); }
}

/*
 * A chunk of the current message's payload. frame_done: it ends the payload
 * of its WebSocket frame; fin: that frame is the message's last. The message
 * is delivered, whole, when both hold -- never at a newline.
 */
static void
rx_feed(Network *net, rx_parser_t *p, const char *buf, int n, bool frame_done, bool fin)
{
    switch (mlrx_feed(&p->m, buf, (size_t)n, frame_done, fin))
    {
        case MLRX_MESSAGE:
            deliver_line(net, p->buf, p->m.len);
            break;
        case MLRX_TOO_LONG:
            ESP_LOGW(TAG, "dropped oversized message (%u B)", (unsigned)p->m.skipped);
            net->stats.frames_dropped++;
            break;
        default:
            break;
    }
}

/*
 * Inner loop: read from the WS transport, route control opcodes,
 * feed payload bytes through the line parser.  Returns to the caller
 * (network_run) on close / read error / WS close opcode.
 */
static void
net_rx_pump(Network *net)
{
    /* On the heap for the same reason deliver_line's buffers are: this holds a
     * full inbound frame (~1.1 KB). On the stack it was the dominant term in
     * this task's budget. */
    rx_parser_t *parser_p = &net->rx->parser;
    rx_reset(parser_p);

    char        chunk[NET_RX_CHUNK];
    int         msg_seen = 0;   /* payload bytes of the current WS frame */

    net->last_tx = xTaskGetTickCount(); /* a new connection owes nothing yet */

    /* A freshly updated image proves itself (ota_hub_confirmed) only when the
     * link has stayed up for 60 s and the hub has sent something since the
     * registration. A bus that says nothing to a board for minutes would
     * never confirm a good image, so with no word at all it is 180 s of link
     * (kept alive by our own heartbeat, which the hub drops us for lacking
     * after 75 s). A drop before then starts the count again. */
    const TickType_t up_since = xTaskGetTickCount();
    bool heard = false, confirmed = false;

    while (net->connected)
    {
        int n = esp_transport_read(net->wss, chunk, sizeof(chunk),
                                   NET_READ_TIMEOUT_MS);

        if (net->reconnect)
        {
            net->reconnect = false;
            ESP_LOGI(TAG, "reconnecting on request");
            return;
        }

        if (n < 0)
        {
            ESP_LOGW(TAG, "read error, errno=%d", errno);
            return;
        }

        /* Idle, an empty control frame, or a frame: whichever, the hub
         * must hear from the board often enough. */
        if (ws_keepalive(net) != ESP_OK) { return; }
        if (net->hooks.on_tick) { net->hooks.on_tick(net); }

        if (n > 0) { heard = true; }
        if (!confirmed)
        {
            uint32_t up_s = (xTaskGetTickCount() - up_since) * portTICK_PERIOD_MS / 1000;
            if (up_s >= 60 && (heard || up_s >= 180))
            { confirmed = true; if (!net->parent) { ota_hub_confirmed(); } }
        }

        if (n == 0)
        {
            /* A timeout, or a data frame with no payload -- which may be the
             * FIN of a fragmented message: that must reach the assembler, or
             * the next message is glued on to this one (mlrx.h). */
            if (mlrx_empty_frame((int)esp_transport_ws_get_read_opcode(net->wss),
                                 esp_transport_ws_get_read_payload_len(net->wss)))
            {
                rx_feed(net, parser_p, chunk, 0, true, esp_transport_ws_get_fin_flag(net->wss));
                msg_seen = 0;
            }
            continue;
        }

        ws_transport_opcodes_t op =
            esp_transport_ws_get_read_opcode(net->wss);

        ESP_LOGD(TAG, "<= ws read: %d B, opcode=0x%x", n, op);

        if (op == WS_TRANSPORT_OPCODES_CLOSE)
        {
            ESP_LOGI(TAG, "peer sent CLOSE");
            return;
        }

        if (op == WS_TRANSPORT_OPCODES_PING)
        {
            /* A ping is answered with its own data (RFC 6455 5.5.2). */
            if (ws_pong(net, chunk, n) != ESP_OK) { return; }
            continue;
        }

        if (op == WS_TRANSPORT_OPCODES_PONG)
        { continue; }

        /* A message is one frame, however many reads and WebSocket frames
         * it takes. Count payload bytes against the length the transport
         * reports for the frame to know where the frame ends, and take the
         * FIN flag for where the message does; the message is handed on only
         * when both are reached, never at a newline. A transport that cannot
         * report a length (<= 0) counts every read as a whole frame, which
         * is right for a short one. */
        msg_seen += n;
        int  payload_len = esp_transport_ws_get_read_payload_len(net->wss);
        bool frame_done  = (payload_len <= 0 || msg_seen >= payload_len);
        rx_feed(net, parser_p, chunk, n, frame_done, esp_transport_ws_get_fin_flag(net->wss));
        if (frame_done) { msg_seen = 0; }
    }
}

/* ================================================================== */
/* Connect / disconnect                                               */
/* ================================================================== */

/* A WebSocket transport on the TLS one, with its path and agent. The old one,
 * if any, is destroyed: that clears the upgrade status it kept (the IDF has
 * no call to) and anything left of its last connection. Under the tx lock,
 * as a sender may hold the pointer. It is in no list: the list only ever
 * held it for show. */
static esp_err_t
net_fresh_wss(Network *net)
{
    esp_transport_handle_t t = esp_transport_ws_init(net->ssl);
    if (!t) { ESP_LOGE(TAG, "no memory for ws transport"); return ESP_ERR_NO_MEM; }
    esp_transport_ws_set_path      (t, NET_WS_PATH);
    esp_transport_ws_set_user_agent(t, net->agent);

    bool took = (net->tx_mutex &&
                 xSemaphoreTake(net->tx_mutex, pdMS_TO_TICKS(NET_TX_MUTEX_WAIT_MS)) == pdTRUE);
    esp_transport_handle_t old = net->wss;
    net->wss = t;
    if (took) { xSemaphoreGive(net->tx_mutex); }
    if (old) { esp_transport_destroy(old); }
    return ESP_OK;
}

static esp_err_t
net_connect(Network *net, cred_src_t *src)
{
    ESP_LOGI(TAG, "connecting to %s:%d (path=%s, ua=%s, node=%s)",
             CONFIG_CONCENTRATOR_URI, CONFIG_CONCENTRATOR_PORT,
             NET_WS_PATH, net->agent, net->name);

    /* TLS needs ~20 KB in one piece for its buffers, and more for the
     * handshake: what is free, and the largest block, before each try. */
    ESP_LOGI(TAG, "heap: free %u B, largest block %u B, lowest ever %u B",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT));

    /* Which certificate and key to present this time (SPIFFS, the active
     * renewal, or one not yet proved). */
    *src = CRED_SPIFFS;
    if (!net->parent) { *src = creds_select(net->ssl); }
    net->reconnect = false;

    /* Forget the last attempt's error, to tell this one's apart. */
    esp_tls_error_handle_t eh = esp_transport_get_error_handle(net->wss);
    if (eh) { memset(eh, 0, sizeof(*eh)); }

    TickType_t t0 = xTaskGetTickCount();

    int rc = esp_transport_connect(net->wss,
                                   CONFIG_CONCENTRATOR_URI,
                                   CONFIG_CONCENTRATOR_PORT,
                                   NET_CONNECT_TIMEOUT_MS);

    uint32_t took_ms = (xTaskGetTickCount() - t0) * portTICK_PERIOD_MS;

    if (rc < 0)
    {
        ESP_LOGE(TAG, "connect failed after %u ms, errno=%d, tls error 0x%x",
                 (unsigned)took_ms, errno, eh ? (unsigned)eh->esp_tls_error_code : 0u);
        /* Count it against the credentials only if the hub refused the pair
         * itself: a fatal TLS alert (esp-tls keeps the mbedTLS code, negated;
         * the alert's kind is not exposed), or HTTP 403 to the WebSocket
         * upgrade -- the hub's answer for a revoked, unlisted or expired
         * certificate, after the handshake. Its other refusals (409: the
         * node's old connection is held for up to 75 s; 429; 503), a timeout,
         * a dead hub or a failed session setup count for nothing and back
         * off like any failure.
         *
         * The transport keeps the last upgrade status for ever, so one read
         * after a connect that never got as far as the upgrade is the
         * status of an earlier one. It is trusted only if it is 403 now and
         * the transport was new for this try: after a 403 the transport is
         * made again (net_fresh_wss), so that status cannot outlive its try. */
        bool alert = (eh && eh->esp_tls_error_code == -MBEDTLS_ERR_SSL_FATAL_ALERT_MESSAGE);
        int  http  = esp_transport_ws_get_upgrade_request_status(net->wss);
        if (http == 403)
        {
            ESP_LOGW(TAG, "the hub refused the certificate (HTTP 403)");
        }
        else if (http == 409 || http == 429 || http == 503)
        {
            ESP_LOGW(TAG, "the hub is busy (HTTP %d): not the credentials' fault", http);
        }
        if (!net->parent) { creds_connect_failed(*src, mp_refusal_counts(alert, http)); }
        /* A connect can fail after TLS is up — at the WebSocket upgrade —
         * and the transport keeps that TLS session. The next connect then
         * allocates another over it: tens of KB lost each time, until
         * mbedtls_ssl_setup fails with ALLOC_FAILED. Close it here. */
        esp_transport_close(net->wss);
        if (http == 403) { net_fresh_wss(net); }
        return ESP_FAIL;
    }

    net->connected = true;
    net->stats.connects++;
    wifi_hub_connected();

    /* Free stack on this task, in bytes. Worth logging: the buffers on
     * this path are large enough that a size change can silently overflow
     * it, and the only symptom is a reboot. */
    ESP_LOGI(TAG, "[%s] connected; rx task stack free: %u B", net->name,
             (unsigned)(uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t)));
    ESP_LOGI(TAG, "connected (#%u) in %u ms",
             (unsigned)net->stats.connects, (unsigned)took_ms);
    return ESP_OK;
}

static void
net_disconnect(Network *net)
{
    bool took = (xSemaphoreTake(net->tx_mutex,
                                pdMS_TO_TICKS(NET_TX_MUTEX_WAIT_MS))
                 == pdTRUE);

    /* Close whether or not a failed write already cleared connected:
     * tx_send does, and skipping the close then kept the TLS session —
     * tens of KB a reconnect. Closing a closed transport is harmless. */
    if (net->connected)
    {
        net->connected = false;
        net->stats.disconnects++;
        ESP_LOGI(TAG, "disconnected (#%u)", (unsigned)net->stats.disconnects);
    }
    esp_transport_close(net->wss);

    if (took)
    { xSemaphoreGive(net->tx_mutex); }

    /* The deepest this task has gone (handlers run on it): a reboot from an
     * overflow is silent otherwise. */
    ESP_LOGI(TAG, "[%s] network task stack: lowest free %u B", net->name,
             (unsigned)(uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t)));
}

/* ================================================================== */
/* Public API                                                         */
/* ================================================================== */

esp_err_t
network_init(Network *net, const net_cfg_t *cfg)
{
    if (!net || !cfg || !cfg->name) { return ESP_ERR_INVALID_ARG; }
    const Network *parent = cfg->parent;
    if (parent && (!cfg->client_cert || !cfg->client_key || !parent->certs.ca_bundle))
    { return ESP_ERR_INVALID_ARG; }

    ESP_LOGI(TAG, "init %s", cfg->name);
    memset(net, 0, sizeof(*net));
    net->name   = cfg->name;
    snprintf(net->agent, sizeof(net->agent), "%s", cfg->user_agent ? cfg->user_agent : "");
    if (!net->agent[0]) { snprintf(net->agent, sizeof(net->agent), "%s/1.0", mp_board()->board); }
    net->hooks  = cfg->hooks;
    net->parent = parent;

    net->rx = calloc(1, sizeof(*net->rx));
    if (!net->rx)
    { ESP_LOGE(TAG, "no memory for the receive buffers"); return ESP_ERR_NO_MEM; }

    net->tx_mutex = xSemaphoreCreateMutex();
    if (!net->tx_mutex)
    { ESP_LOGE(TAG, "no memory for tx mutex"); return ESP_ERR_NO_MEM; }

    net->transports = esp_transport_list_init();
    if (!net->transports)
    { ESP_LOGE(TAG, "no memory for transport list"); return ESP_FAIL; }

    net->ssl = esp_transport_ssl_init();
    if (!net->ssl)
    { ESP_LOGE(TAG, "no memory for ssl transport"); return ESP_FAIL; }

    if (parent)
    {
        /* Another identity on the same radio: its WiFi, the same CA, its own fixed pair. The
         * transport keeps the pointers (the parent's CA, the caller's pair), so they must live on. */
        net->wifi_eg  = parent->wifi_eg;
        net->own_cert = cfg->client_cert;
        net->own_key  = cfg->client_key;
        esp_transport_ssl_set_cert_data       (net->ssl, parent->certs.ca_bundle, strlen(parent->certs.ca_bundle));
        esp_transport_ssl_set_client_cert_data(net->ssl, net->own_cert, strlen(net->own_cert));
        esp_transport_ssl_set_client_key_data (net->ssl, net->own_key,  strlen(net->own_key));
    }
    else
    {
        net->wifi_eg = xEventGroupCreate();
        if (!net->wifi_eg)
        { ESP_LOGE(TAG, "no memory for wifi event group"); return ESP_ERR_NO_MEM; }

        /* The flashed pair is read once; creds_select puts the pair to use into
         * the transport before every connect. */
        ERR_CHECK_RET(certs_init(&net->certs));

        /* WiFi comes from the file in the same partition, which is why it starts
         * only now. The text is wiped once read. */
        esp_err_t werr = wifi_init(net->wifi_eg, net->certs.wifi_conf);
        if (net->certs.wifi_conf)
        {
            memset(net->certs.wifi_conf, 0, strlen(net->certs.wifi_conf));
            free(net->certs.wifi_conf);
            net->certs.wifi_conf = NULL;
        }
        ERR_CHECK_RET(werr);
        ERR_CHECK_RET(creds_init(&net->certs));
    }

    /* The hub's certificate must carry CONCENTRATOR_NAME, a DNS SAN only
     * the hub's has: reservoir's server certificate names the same
     * addresses, so an address check could not tell them apart. Never skip
     * this check -- any serverAuth cert from the bubble CA would pass. */
    esp_transport_ssl_set_common_name(net->ssl, CONFIG_CONCENTRATOR_NAME);

    ERR_CHECK_RET(net_fresh_wss(net));

    ERR_CHECK_RET(esp_transport_list_add(net->transports, net->ssl, "ssl"));

    for (int i = 0; i < NET_MAX; i++)
    { if (!s_all[i]) { s_all[i] = net; break; } }

    ESP_LOGI(TAG, "init OK (%s)", cfg->name);
    return ESP_OK;
}

void
network_run(void *arg)
{
    Network *net     = (Network *)arg;
    uint32_t attempt = 0;

    ESP_LOGI(TAG, "task started, node=%s", net->name);

    for (;;)
    {
        /* 1. Wait for WiFi before any connect attempt */
        xEventGroupWaitBits(net->wifi_eg, WIFI_CONNECTED_BIT,
                            pdFALSE, pdTRUE, portMAX_DELAY);

        /* A second identity dials only when the first is up: one TLS handshake at a time in the heap. */
        if (net->parent && !net->parent->connected)
        { vTaskDelay(pdMS_TO_TICKS(500)); continue; }

        /* 2. Connect (or back off and retry) */
        cred_src_t src = CRED_SPIFFS;
        if (net_connect(net, &src) != ESP_OK)
        {
            uint32_t delay = backoff_ms(attempt);
            if (!net->parent)
            {
                uint32_t extra = creds_extra_backoff_ms();   /* every pair rejected: slowly */
                if (extra > delay) { delay = extra; }
            }
            attempt++;
            ESP_LOGW(TAG, "[%s] backing off %u ms (attempt %u)", net->name,
                     (unsigned)delay, (unsigned)attempt);
            vTaskDelay(pdMS_TO_TICKS(delay));
            continue;
        }
        attempt = 0;

        /* The hub took this pair: a renewal that was waiting becomes the one in use. */
        if (!net->parent) { creds_connect_ok(src); }

        /* Say what this node is and has, on every connect (SPEC §20). */
        if (net->hooks.on_connect) { net->hooks.on_connect(net); }

        /* 3. Pump RX until the link dies */
        net_rx_pump(net);

        /* 4. Tear down and loop back to reconnect */
        net_disconnect(net);
        if (net->hooks.on_disconnect) { net->hooks.on_disconnect(net); }

        vTaskDelay(pdMS_TO_TICKS(NET_BACKOFF_MIN_MS));
    }
}

esp_err_t
network_send_v2(Network *net, const char *id, const char *to, const char *payload)
{
    if (!net || !id || !to || !payload)
    { return ESP_ERR_INVALID_ARG; }

    /* The usual frame is built on the stack; the rare long one (the answer to
     * DO:CSR) on the heap, so no task's stack has to carry it. */
    char  small[PROTO_MAX_TX];
    char *buf = small;
    size_t cap = sizeof(small);
    size_t plen = strlen(payload);
    if (plen + 96 > cap)
    {
        cap = plen + 96;
        buf = malloc(cap);
        if (!buf) { return ESP_ERR_NO_MEM; }
    }

    int n = proto_build_v2(buf, cap, id, net->name, to, payload);
    esp_err_t rc = ESP_ERR_NO_MEM;
    if (n < 0) { ESP_LOGE(TAG, "v2 payload unusable"); }
    else       { rc = tx_send(net, buf, n); }
    if (buf != small) { free(buf); }
    return rc;
}

/* A fresh v2 id: base36 of a counter begun at a random point, so an answer
 * to a question asked before a reboot is not taken for one asked after. */
static void
next_id(char out[8])
{
    static uint32_t seq;
    static bool     seeded;
    static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
    static const char digits[] = "0123456789abcdefghijklmnopqrstuvwxyz";

    portENTER_CRITICAL(&mux);
    if (!seeded)
    {
        seq    = esp_random();
        seeded = true;
    }
    uint32_t v = ++seq;
    portEXIT_CRITICAL(&mux);

    char rev[8];
    int  n = 0;
    do
    {
        rev[n++] = digits[v % 36];
        v /= 36;
    } while (v && n < 7);
    for (int i = 0; i < n; i++)
    { out[i] = rev[n - 1 - i]; }
    out[n] = '\0';
}

esp_err_t
network_request(Network *net, const char *to, const char *payload)
{
    char id[8];
    next_id(id);
    return network_send_v2(net, id, to, payload);
}

esp_err_t
network_send_raw(Network *net, const char *frame, size_t len)
{
    if (!net || !frame || len == 0)
    { return ESP_ERR_INVALID_ARG; }

    return tx_send(net, frame, (int)len);
}

void
network_request_reconnect(Network *net)
{ if (net) { net->reconnect = true; } }

void
network_announce(Network *net, const char *payload)
{
    if (!net || !payload) { return; }
    char id[ML_MAX_ID + 1];
    snprintf(id, sizeof(id), "%u", (unsigned)(__atomic_add_fetch(&net->tx_seq, 1, __ATOMIC_RELAXED) % 100000000u));
    network_send_v2(net, id, "ALL", payload);
}

void
network_publish(Network *net, const char *noun, const char *value)
{
    if (!net || !noun || !value || !network_connected(net)) { return; }
    char p[PROTO_MAX_REPLY];
    snprintf(p, sizeof(p), "PUB:%s:%s", noun, value);
    network_announce(net, p);
}

void
network_close_for_restart(Network *net)
{
    (void)net;
    bool any = false;
    for (int i = 0; i < NET_MAX; i++)
    {
        Network *n = s_all[i];
        if (!n || !n->connected) { continue; }
        if (xSemaphoreTake(n->tx_mutex, pdMS_TO_TICKS(NET_TX_MUTEX_WAIT_MS)) != pdTRUE) { continue; }
        if (n->connected)
        {
            esp_transport_ws_send_raw(n->wss, WS_TRANSPORT_OPCODES_CLOSE | WS_TRANSPORT_OPCODES_FIN,
                                      NULL, 0, 1000);
            any = true;
        }
        xSemaphoreGive(n->tx_mutex);
    }
    if (any) { vTaskDelay(pdMS_TO_TICKS(200)); }   /* let it leave before the radio goes */
}

bool
network_connected(const Network *net)
{
    return net && net->connected;
}
