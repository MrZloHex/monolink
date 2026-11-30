/*
 * mp_props.c -- the properties every board has: WIFI.RSSI, UPTIME, VERSION,
 * OTA, CERT.UNTIL (SPEC sections 19, 20). See mp_platform.h.
 */

#include "mp_platform.h"

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_app_desc.h"
#include "esp_timer.h"
#include "esp_wifi.h"

#include "net/tls_creds.h"
#include "ota.h"

void
mp_fmt_dur(char *out, size_t sz, uint32_t ms)
{
    unsigned s = ms / 1000u, h = s / 3600u, m = (s % 3600u) / 60u;
    s %= 60u;
    if (h)      { snprintf(out, sz, "%uh%um%us", h, m, s); }
    else if (m) { snprintf(out, sz, "%um%us", m, s); }
    else        { snprintf(out, sz, "%us", s); }
}

uint32_t
mp_uptime_ms(void)
{ return (uint32_t)((uint64_t)esp_timer_get_time() / 1000ULL); }

/* ---- the WiFi signal: WIFI.RSSI, dBm; empty while not associated ------------ */

#define RSSI_CHECK_MS 10000     /* look at most this often ... */
#define RSSI_STEP_DB  3         /* ... publish on a move of this much */

/* Called from the network task, and by raport from its feed task: the state is
 * under a spinlock (short, no calls inside). */
static portMUX_TYPE s_rmux = portMUX_INITIALIZER_UNLOCKED;
static int64_t s_rssi_check_ms;
static bool    s_rssi_have;
static int     s_rssi;          /* the last published */

bool
mp_rssi_read(int *dbm)
{
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK) { return false; }
    *dbm = ap.rssi;
    return true;
}

void
mp_rssi_text(char *out, size_t cap, bool have, int dbm)
{
    if (have) { snprintf(out, cap, "%d", dbm); } else { out[0] = '\0'; }
}

void
mp_rssi_tick(Network *net)
{
    const int64_t t = esp_timer_get_time() / 1000LL;
    if (!network_connected(net)) { return; }
    if (s_rssi_check_ms && t - s_rssi_check_ms < RSSI_CHECK_MS) { return; }
    s_rssi_check_ms = t ? t : 1;
    int dbm = 0;
    bool have = mp_rssi_read(&dbm);
    bool pub;
    portENTER_CRITICAL(&s_rmux);
    int d = dbm - s_rssi;
    pub = !(have == s_rssi_have && (!have || (d < RSSI_STEP_DB && -d < RSSI_STEP_DB)));
    if (pub) { s_rssi_have = have; s_rssi = dbm; }
    portEXIT_CRITICAL(&s_rmux);
    if (!pub) { return; }
    char v[8];
    mp_rssi_text(v, sizeof(v), have, dbm);
    network_publish(net, "WIFI.RSSI", v);
}

/* ---- PUBs, as a board's announce publishes them on every connect ------------ */

void
mp_pub_version(Network *net)
{ network_publish(net, "VERSION", esp_app_get_description()->version); }

void
mp_pub_uptime(Network *net)
{
    char dur[24];
    mp_fmt_dur(dur, sizeof(dur), mp_uptime_ms());
    network_publish(net, "UPTIME", dur);
}

void
mp_pub_ota(Network *net)
{
    char ota[40];
    ota_state(ota, sizeof(ota));
    network_publish(net, "OTA", ota);
}

void
mp_pub_cert_until(Network *net)
{ network_publish(net, "CERT.UNTIL", creds_until()); }

void
mp_pub_rssi(Network *net)
{
    int dbm = 0;
    bool have = mp_rssi_read(&dbm);
    char rv[8];
    portENTER_CRITICAL(&s_rmux);
    s_rssi_have = have; s_rssi = dbm;
    s_rssi_check_ms = 0;
    portEXIT_CRITICAL(&s_rmux);
    mp_rssi_text(rv, sizeof(rv), have, dbm);
    network_publish(net, "WIFI.RSSI", rv);
}

/* ---- GET --------------------------------------------------------------------- */

bool
mp_prop_is(const char *noun)
{
    return noun && (strcmp(noun, "OTA") == 0 || strcmp(noun, "CERT.UNTIL") == 0 ||
                    strcmp(noun, "WIFI.RSSI") == 0);
}

bool
mp_prop_get(const char *noun, char *val, size_t cap)
{
    if (!noun || !val || !cap) { return false; }
    if (strcmp(noun, "OTA") == 0)        { ota_state(val, cap); return true; }
    if (strcmp(noun, "CERT.UNTIL") == 0) { snprintf(val, cap, "%s", creds_until()); return true; }
    if (strcmp(noun, "WIFI.RSSI") == 0)
    { int d = 0; bool h = mp_rssi_read(&d); mp_rssi_text(val, cap, h, d); return true; }
    return false;
}
