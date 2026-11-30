#ifndef __MP_PLATFORM_H__
#define __MP_PLATFORM_H__

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#include "network.h"
#include "proto.h"

/*
 * monolith_platform: what every MONOLITH board shares -- WiFi with its
 * reconnects, the mTLS WebSocket to the hub and its pump, the certificate
 * and its renewal (DO:CSR, DO:CERT), signed updates over the bus (DO:OTA)
 * with their rollback, and the properties WIFI.RSSI, UPTIME, VERSION, OTA
 * and CERT.UNTIL. What a board does differently is said here, once, before
 * network_init, and in the hooks of network.h and ota.h.
 *
 * The settings every board has under the same name in its Kconfig (NODE_NAME,
 * CONCENTRATOR_URI, CONCENTRATOR_PORT, CONCENTRATOR_NAME, CA_BUNDLE,
 * CLIENT_CERT, CLIENT_KEY, ESP_WIFI_SWITCH_AFTER) are read from sdkconfig
 * here; those a board prefixes with its name (<BOARD>_WIFI_MAX_TX_POWER,
 * <BOARD>_OTA_CONFIRM_S) are passed in.
 */

typedef struct
{
    const char *board;            /* lower case: "ukaz". The NVS namespace "<board>_tls", the default
                                   * certificate CN and the WebSocket agent "<board>/1.0" */
    int         wifi_max_tx_power;/* units of 0.25 dBm; 0 leaves the driver's default */
    int         ota_confirm_s;    /* seconds a new image has to reach the hub before it is rolled back */
    const char *second_cert;      /* NULL, or the files (in the storage partition) of a second */
    const char *second_key;       /* identity's own pair: certs.alt_cert and alt_key */
    const char *bridge_wifi_conf; /* NULL, or the text of a wifi.conf to write when there is none:
                                   * only the one-off bridge image (fulgur's `make bridge`) */
} mp_board_t;

/* Once, first thing in app_main. The pointed-to struct must outlive the board. */
void              mp_board_set(const mp_board_t *b);
const mp_board_t *mp_board(void);
/* "<board>_tls" */
const char       *mp_board_ns(void);

/* ---- properties ------------------------------------------------------- */

/* ms as a Go duration, "1h2m3s" -- what the dur type is (SPEC section 19). */
void     mp_fmt_dur(char *out, size_t sz, uint32_t ms);
uint32_t mp_uptime_ms(void);

/*
 * WIFI.RSSI, dBm; empty while not associated. Read, published and served on
 * the network task alone, so no lock. mp_rssi_tick (the network hooks' on_tick,
 * called after every read and heartbeat of the pump) looks every 10 s and
 * publishes when it has moved 3 dB. mp_rssi_read is false while not associated.
 */
bool mp_rssi_read(int *dbm);
void mp_rssi_text(char *out, size_t cap, bool have, int dbm);
void mp_rssi_tick(Network *net);

/*
 * The platform's properties as PUBs to ALL: what a board's announce (on every
 * connect) publishes, in the order it wants.
 */
void mp_pub_version(Network *net);
void mp_pub_uptime(Network *net);
void mp_pub_ota(Network *net);
void mp_pub_cert_until(Network *net);
void mp_pub_rssi(Network *net);      /* also resets the tick's baseline */

/*
 * The value of a platform property, for GET: OTA, CERT.UNTIL, WIFI.RSSI.
 * False if noun is none of them. (UPTIME and VERSION are every board's too,
 * but a board that has more to say about them keeps them.)
 */
bool mp_prop_get(const char *noun, char *val, size_t cap);
bool mp_prop_is(const char *noun);

/* ---- DO:CSR and DO:CERT ------------------------------------------------ */

/*
 * The certificate renewal: key generation and certificate checks are heavy (an
 * EC key, a signature, a chain), so each runs in a task of its own and answers
 * from there; the network task keeps pumping. One at a time. v2 only. The
 * handler's own reply (an error) and the task's go out through net. DO:CERT
 * dials again with the new pair once installed. Both return ESP_OK: the reply
 * is sent, whichever it is.
 */
esp_err_t mp_do_csr (Network *net, const proto_frame_t *f);
esp_err_t mp_do_cert(Network *net, proto_frame_t *f);   /* takes f's tail apart in place */

#endif /* __MP_PLATFORM_H__ */
