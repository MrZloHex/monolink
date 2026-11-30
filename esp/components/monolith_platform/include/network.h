#ifndef __NETWORK_H__
#define __NETWORK_H__

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"

#include "esp_err.h"
#include "esp_transport.h"

#include "net/certs.h"
#include "proto.h"

/* ------------------------------------------------------------------ */
/* Task config                                                        */
/* ------------------------------------------------------------------ */

/* The TLS handshake and every handler run on this task (its high-water mark is logged on every
 * connect and disconnect). A board whose handlers need more defines NET_TASK_STACK before
 * including this, or passes its own size to xTaskCreate: raport parses replies (agenda, timers)
 * on it too and takes 10240. */
#ifndef NET_TASK_STACK
#define NET_TASK_STACK   8192
#endif
#define NET_TASK_PRIO       5

/* ------------------------------------------------------------------ */
/* Stats                                                              */
/* ------------------------------------------------------------------ */

/*
 * Lightweight counters for observability.  All fields are 32-bit so a
 * reader on this MCU sees coherent values without locking.
 */
typedef struct
{
    uint32_t connects;          /* successful TLS+WS handshakes        */
    uint32_t disconnects;       /* clean or forced teardowns           */
    uint32_t frames_rx;         /* well-formed frames handed to dispatcher */
    uint32_t frames_tx;         /* frames written to the wire          */
    uint32_t frames_dropped;    /* malformed / oversized               */
} network_stats_t;

/* ------------------------------------------------------------------ */
/* Network                                                            */
/* ------------------------------------------------------------------ */

/*
 * One connection to the hub, as one node. The first (the primary) also owns
 * the WiFi STA and the credentials that can be renewed; a second one
 * (vertex's, vertex.c) borrows the first's WiFi and CA, presents a fixed
 * pair of its own, and dials only once the first is connected, so two TLS
 * handshakes never overlap in the heap. Each has its own transport, task,
 * send lock, reconnect and backoff.
 *
 * Fields are public for compactness, but only network.c writes to
 * them.  Treat the struct as opaque from the outside.
 */
struct Network;

typedef struct
{
    /* One parsed frame (v1 or v2: the hook decides). */
    esp_err_t (*on_frame)(struct Network *net, proto_frame_t *f);
    /* The hub took the connection: say what this node is (SPEC section 20). */
    void      (*on_connect)(struct Network *net);
    /* The connection ended. May be NULL. */
    void      (*on_disconnect)(struct Network *net);
    /* After every read of the pump and its heartbeat, connected: for what is checked now and then
     * (mp_rssi_tick). On the network task; keep it short. May be NULL. */
    void      (*on_tick)(struct Network *net);
} net_hooks_t;

typedef struct
{
    const char        *name;          /* the node this connection speaks as: "RAPORT", "VERTEX" */
    const struct Network *parent;     /* NULL: the primary. Else: share its WiFi and CA, wait for it */
    const char        *client_cert;   /* secondary: PEM of its own pair (must outlive the connection) */
    const char        *client_key;
    const char        *user_agent;    /* the WebSocket upgrade's agent; NULL: "<board>/1.0" (mp_board) */
    net_hooks_t        hooks;
} net_cfg_t;

typedef struct Network
{
    /* The node and what it does with the connection */
    const char                  *name;
    net_hooks_t                  hooks;
    const struct Network        *parent;      /* NULL for the primary */
    const char                  *own_cert;    /* secondary only */
    const char                  *own_key;
    char                         agent[32];   /* the WebSocket agent */

    /* WiFi link state — set by the WIFI_CONNECTED_BIT in this group (the parent's, for a secondary) */
    EventGroupHandle_t           wifi_eg;

    /* TLS + WebSocket transport stack */
    mTLS_Certs                   certs;       /* the primary's: CA, flashed pair, optional vertex pair */
    esp_transport_list_handle_t  transports;
    esp_transport_handle_t       ssl;
    esp_transport_handle_t       wss;

    /* Connection state */
    volatile bool                connected;
    volatile bool                reconnect;   /* asked to dial again, e.g. with new credentials */
    SemaphoreHandle_t            tx_mutex;
    uint32_t                     tx_seq;      /* ids of announcements */
    TickType_t                   last_tx;     /* tick of the last frame sent: what the heartbeat goes by */

    /* Receive buffers, on the heap (a frame is over 1 KB; the task's stack cannot carry two) */
    struct net_rx               *rx;

    /* Counters */
    network_stats_t              stats;
} Network;

/* ------------------------------------------------------------------ */
/* Public API                                                         */
/* ------------------------------------------------------------------ */

/*
 * One-time setup.  The primary (cfg->parent == NULL) brings up WiFi STA and
 * loads client certs; a secondary takes those of its parent, which must be
 * initialised first. Builds the TLS+WS transport stack.  Does not connect to
 * the concentrator.
 *
 * Must be called exactly once per Network before its network_run().
 */
esp_err_t
network_init(Network *net, const net_cfg_t *cfg);

/*
 * FreeRTOS task entry point.  Connects to the concentrator, pumps the
 * RX loop, reconnects with exponential backoff on any failure.  Never
 * returns.  Pass the Network* as the task argument:
 *
 *   xTaskCreate(network_run, "network",
 *               NET_TASK_STACK, &g_net, NET_TASK_PRIO, NULL);
 */
void
network_run(void *arg);

/*
 * Build and send a v2 frame "2:<id>:<name>:<to>:<payload>", answering a
 * request and echoing its id. payload is "VERB:NOUN[:ARG...]": see
 * proto_build_v2, which splits it and has the core validate and escape it.
 */
esp_err_t
network_send_v2(Network *net, const char *id, const char *to, const char *payload);

/*
 * Ask another node something, in v2 with a fresh id: "2:<id>:<name>:<to>:
 * <payload>". The hub carries v2 alone and routes the answer back by that
 * id. payload is "VERB:NOUN[:ARG...]", as for network_send_v2. Thread-safe.
 */
esp_err_t
network_request(Network *net, const char *to, const char *payload);

/*
 * Send a pre-built frame as-is.  Useful for re-transmits and code
 * paths that already have a wire frame in hand.
 * Thread-safe.  Returns ESP_ERR_INVALID_STATE if not connected.
 */
esp_err_t
network_send_raw(Network *net, const char *frame, size_t len);

/*
 * Drop the connection and dial again (the pump notices within its read
 * timeout, a few seconds). Used when the credentials have changed. Safe
 * from any task.
 */
void
network_request_reconnect(Network *net);

/* An announcement (PUB, REG) to ALL with an id of its own. Best effort; dropped while the link is down. */
void
network_announce(Network *net, const char *payload);

/* "PUB:<noun>:<value>" to ALL: network_announce, and nothing while the link is down (the next connect publishes every value again). */
void
network_publish(Network *net, const char *noun, const char *value);

/*
 * Say goodbye (a WebSocket CLOSE) before the board restarts, so the hub
 * does not have to wait out a dead connection: on every connection of the
 * board, whichever is passed. Best effort.
 */
void
network_close_for_restart(Network *net);

/* True while the WebSocket to the hub is up. */
bool
network_connected(const Network *net);

#endif /* __NETWORK_H__ */
