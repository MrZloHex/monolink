#ifndef __MP_FMT_H__
#define __MP_FMT_H__

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Pure helpers for the update and certificate features: no ESP-IDF, no
 * FreeRTOS, so `make test` runs them on a host (tools/fmt_test.c).
 */

/* ---- DO:OTA's URL ------------------------------------------------------ */

#define MP_URL_MAX 200

/*
 * An http:// URL the board will fetch an image from: at most MP_URL_MAX
 * printable ASCII characters, a non-empty host (letters, digits, '.', '-',
 * ':' and a bracketed IPv6 literal; no userinfo) and nothing that is a space
 * or a control. https:// is refused: the signature is what makes the image
 * trustworthy, and a TLS trust root for a LAN file server is not on the
 * board.
 */
bool mp_url_ok(const char *url);

/* ---- base64 (RFC 4648, standard alphabet, padded) ---------------------- */

/* Bytes written (no NUL added beyond the count), or -1 if cap is too small. */
int mp_b64_encode(char *dst, size_t cap, const uint8_t *src, size_t n);
/* Strict: length a multiple of 4, padding only at the end. -1 on any fault. */
int mp_b64_decode(uint8_t *dst, size_t cap, const char *src, size_t n);

/*
 * A v2 field carries 256 bytes at most, a certificate in base64 is more than
 * that: it travels in several fields. chunk puts a ':' between pieces of
 * `per` characters (NUL-terminated, returns the length or -1); unchunk takes
 * them out again, in place.
 */
int  mp_chunk(char *dst, size_t cap, const char *src, size_t n, size_t per);
void mp_unchunk(char *s);

/* ---- dates ------------------------------------------------------------- */

/* "2027.3.9": the wire has no ':' and no '-', and months and days are not padded. */
int mp_fmt_date(char *dst, size_t cap, int year, int mon, int day);

/* ---- versions ---------------------------------------------------------- */

#define MP_VER_BAD 2

/*
 * Compare two dotted-numeric versions ("0.2.0", "1.10", "0.2.0-3-gabc" -- the
 * numeric prefix counts, a suffix is ignored; a missing part is 0). -1 if a is
 * older than b, 0 if equal, 1 if newer, MP_VER_BAD if either has no numeric
 * prefix, an empty part ("1..2") or a part too large to compare.
 */
int mp_ver_cmp(const char *a, const char *b);

/*
 * Why an image of version `vc` (ver_cmp of the image against the running one)
 * is refused, as an OTA failure reason, or NULL if it may be installed. Only
 * a strictly newer one may: an equal version is refused too, so a release
 * must bump PROJECT_VER.
 */
const char *mp_ota_version_refusal(int vc);

/* ---- which refusals count against a credential pair ----------------------- */

/*
 * A failed connect counts as a strike against the pair that was presented
 * only if the hub refused the pair itself: a fatal TLS alert, or the HTTP
 * status 403 to the WebSocket upgrade (a revoked, unlisted or expired
 * certificate). A timeout, a dead hub, a busy hub (409: the node's old
 * connection is not yet dropped, 429, 503), a bad answer: none of them.
 * `http_status` is what the upgrade was answered with, 0 or negative when
 * it was not answered.
 */
bool mp_refusal_counts(bool tls_fatal_alert, int http_status);

/* ---- the WiFi file in the storage partition ------------------------------ */

#define MP_WIFI_SSID_MAX 32
#define MP_WIFI_PASS_MAX 64

typedef struct
{
    char ssid[MP_WIFI_SSID_MAX + 1];
    char pass[MP_WIFI_PASS_MAX + 1];
} mp_wifi_net_t;

/*
 * The WiFi networks are not in the app image (it travels over the air, over
 * plain HTTP) but in a file of the storage partition, written by `make flash`
 * (tools/wifi_conf.py) from sdkconfig: lines "ssid1=...", "pass1=...",
 * "ssid2=...", "pass2=...", each value being the rest of the line. Unknown
 * keys are skipped. Returns how many networks there are (1, or 2 when ssid2
 * is set), or -1 if ssid1 is missing or empty, or a value is too long.
 * `text` must be NUL-terminated.
 */
int mp_wifi_conf_parse(const char *text, mp_wifi_net_t out[2]);

/* ---- which board an image is for --------------------------------------- */

#define MP_PROJECT_NAME_MAX 32      /* esp_app_desc_t.project_name */

/*
 * One signing key signs every board's image, so the signature alone does not
 * say an image is for THIS board. The project name in the image's descriptor
 * does: true only if the incoming name is the running one's, byte for byte.
 * Both must be non-empty and NUL-terminated within MP_PROJECT_NAME_MAX bytes
 * (a field filled to the last byte with no NUL is refused).
 */
bool mp_project_ok(const char *running, const char *incoming);

/* ---- the OTA property -------------------------------------------------- */

typedef enum
{
    MP_OTA_IDLE = 0,
    MP_OTA_DOWNLOADING,
    MP_OTA_VERIFYING,
    MP_OTA_REBOOTING,
    MP_OTA_FAILED,
} mp_ota_state_t;

/*
 * IDLE | DOWNLOADING.<pct> | VERIFYING | REBOOTING | FAILED.<REASON>. pct is
 * clamped to 0..100; a reason that is not [A-Z0-9_]+ becomes UNKNOWN.
 * Returns the length, or -1 if cap is too small.
 */
int mp_ota_fmt(char *dst, size_t cap, mp_ota_state_t st, int pct, const char *reason);

/*
 * Is it time to publish a download at pct? True when it has moved five
 * points past *last, or reached 100 (once); *last then follows.
 */
bool mp_ota_progress_due(int *last, int pct);

/* ---- what every board registers (SPEC section 20) ------------------------ */

/*
 * The REG payloads the platform's own properties and actions have, one text
 * for all boards: a board lists them in its own REG array at the place it
 * wants them (the order on the wire is the board's), next to its own lines.
 * No colons in the help text: they go out as fields, unescaped. A DO's
 * arguments each take at most 256 bytes on the wire, which is why CERT is
 * told it comes in pieces.
 */
#define MP_REG_PROP_OTA \
    "REG:PROP:OTA:str::r:firmware update state, IDLE or DOWNLOADING.pct or VERIFYING or REBOOTING or FAILED.reason"
#define MP_REG_PROP_CERT_UNTIL \
    "REG:PROP:CERT.UNTIL:str::r:when the certificate in use expires, year.month.day"
#define MP_REG_PROP_WIFI_RSSI \
    "REG:PROP:WIFI.RSSI:int:-127|0:r:WiFi signal, dBm; empty while not associated"
#define MP_REG_ACT_OTA \
    "REG:ACT:OTA:str::update the firmware from a URL (signed image)"
#define MP_REG_ACT_CSR \
    "REG:ACT:CSR:none::make a new key and answer with its certificate request, base64 DER"
#define MP_REG_ACT_CERT \
    "REG:ACT:CERT:str::install the signed certificate, base64 DER in fields of at most 240 characters"
/* "REG:PROP:UPTIME:dur::r:time since <name> started" and the VERSION line. */
#define MP_REG_PROP_UPTIME(name) "REG:PROP:UPTIME:dur::r:time since " name " started"
#define MP_REG_PROP_VERSION      "REG:PROP:VERSION:str::r:software version"

#endif /* __MP_FMT_H__ */
