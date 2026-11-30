#include "net/tls_creds.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/error.h"
#include "mbedtls/oid.h"
#include "mbedtls/pk.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/x509_csr.h"

#include "mp_fmt.h"
#include "mp_platform.h"
#include "sdkconfig.h"

static const char *TAG = "CREDS";

/* The NVS namespace, "<board>_tls": a board's own name, as it has always been. */
#define NS             mp_board_ns()
#define NVS_PART       "nvs_tls"    /* its own partition: the default nvs (WiFi, PHY) may be erased on a version
                                     * change or when full, and that must never take the credentials with it */
#define K_PEND         "key_pend"
#define K_NEXT_KEY     "key_next"
#define K_NEXT_CRT     "crt_next"
#define K_NEXT_OK      "ok_next"
#define K_ACT_KEY      "key_act"
#define K_ACT_CRT      "crt_act"
#define K_ACT_OK       "ok_act"

#define MAX_REJECTS    3                    /* rejections by the hub ...                      */
#define REJECT_SPAN_US (600LL * 1000000LL)  /* ... spread over at least this long, before giving a pair up */
#define CYCLE_BACKOFF_MS 300000u            /* when every pair has been rejected: one try in five minutes */
#define KEY_DER_MAX    256      /* a P-256 SEC1 key is 121 B */
#define CRT_DER_MAX    1024
#define CSR_DER_MAX    512
#define CN_MAX         32

typedef struct { uint8_t *key; size_t klen; uint8_t *crt; size_t clen; } pair_t;

static mTLS_Certs        *s_spiffs;
static SemaphoreHandle_t  s_mx;               /* NVS, s_dirty, s_cn */
static volatile bool      s_dirty = true;

/* The network task's. */
static pair_t     s_act, s_next;
typedef struct { int rej; int64_t first_us; bool bad; } rej_t;
static rej_t      s_rej[3];         /* by cred_src_t: rejections counted, and given up on */
static bool       s_cycling;        /* every pair was rejected: going round again, slowly */
static bool       s_nvs_ok;         /* the nvs_tls partition came up */
static char       s_until[16] = "UNKNOWN";

/* Under s_mx. */
static char       s_cn[CN_MAX];

const char *
creds_rc_name(creds_rc_t rc)
{
    switch (rc)
    {
        case CREDS_OK:           return "OK";
        case CREDS_E_NO_CSR:     return "NO_CSR";
        case CREDS_E_ARG:        return "ARG";
        case CREDS_E_KEY_MISMATCH: return "KEY_MISMATCH";
        case CREDS_E_CHAIN:      return "CHAIN";
        case CREDS_E_CN:         return "CN_MISMATCH";
        case CREDS_E_BUSY:       return "BUSY";
        default:                 return "INTERNAL";
    }
}

const char *
creds_source_name(cred_src_t src)
{
    return src == CRED_NEXT ? "next" : src == CRED_ACTIVE ? "active" : "flashed";
}

/* ---- randomness -------------------------------------------------------- */

/* CTR_DRBG seeded from the entropy pool, whose hardware source is the SoC's
 * RNG (true random while WiFi is up, which it is whenever a request arrives
 * from the bus). This is what ESP-IDF's mbedTLS port is built around. */
typedef struct { mbedtls_entropy_context ent; mbedtls_ctr_drbg_context drbg; } rng_t;

static bool
rng_open(rng_t *r)
{
    mbedtls_entropy_init(&r->ent);
    mbedtls_ctr_drbg_init(&r->drbg);
    char pers[24];
    snprintf(pers, sizeof(pers), "%s-creds", mp_board()->board);
    if (mbedtls_ctr_drbg_seed(&r->drbg, mbedtls_entropy_func, &r->ent,
                              (const unsigned char *)pers, strlen(pers)) != 0)
    {
        mbedtls_ctr_drbg_free(&r->drbg);
        mbedtls_entropy_free(&r->ent);
        return false;
    }
    return true;
}

static void
rng_close(rng_t *r)
{
    mbedtls_ctr_drbg_free(&r->drbg);
    mbedtls_entropy_free(&r->ent);
}

/* ---- NVS --------------------------------------------------------------- */

static bool
lock(void)
{ return xSemaphoreTake(s_mx, pdMS_TO_TICKS(5000)) == pdTRUE; }

static void
unlock(void)
{ xSemaphoreGive(s_mx); }

static bool
get_blob(nvs_handle_t h, const char *key, size_t max, uint8_t **out, size_t *len)
{
    size_t n = 0;
    if (nvs_get_blob(h, key, NULL, &n) != ESP_OK || n == 0 || n > max) { return false; }
    uint8_t *b = malloc(n);
    if (!b) { return false; }
    if (nvs_get_blob(h, key, b, &n) != ESP_OK) { free(b); return false; }
    *out = b;
    *len = n;
    return true;
}

static void
pair_free(pair_t *p)
{
    if (p->key) { mbedtls_platform_zeroize(p->key, p->klen); }
    free(p->key);
    free(p->crt);
    memset(p, 0, sizeof(*p));
}

static bool
pair_load(nvs_handle_t h, const char *kk, const char *kc, const char *kok, pair_t *p)
{
    uint8_t ok = 0;
    if (nvs_get_u8(h, kok, &ok) != ESP_OK || ok != 1) { return false; }
    if (!get_blob(h, kk, KEY_DER_MAX, &p->key, &p->klen) ||
        !get_blob(h, kc, CRT_DER_MAX, &p->crt, &p->clen))
    { pair_free(p); return false; }

    /* It must still parse; if flash went bad it is better dropped than offered. */
    mbedtls_x509_crt c;
    mbedtls_x509_crt_init(&c);
    bool good = mbedtls_x509_crt_parse_der(&c, p->crt, p->clen) == 0;
    mbedtls_x509_crt_free(&c);
    if (!good) { pair_free(p); }
    return good;
}

/* A flag first, so a power cut mid-write leaves a pair nobody reads. */
static bool
pair_store(nvs_handle_t h, const char *kk, const char *kc, const char *kok,
           const uint8_t *key, size_t klen, const uint8_t *crt, size_t clen)
{
    if (nvs_set_u8(h, kok, 0) != ESP_OK) { return false; }
    if (nvs_set_blob(h, kc, crt, clen) != ESP_OK) { return false; }
    if (nvs_set_blob(h, kk, key, klen) != ESP_OK) { return false; }
    if (nvs_set_u8(h, kok, 1) != ESP_OK) { return false; }
    return nvs_commit(h) == ESP_OK;
}

static void
pair_erase(nvs_handle_t h, const char *kk, const char *kc, const char *kok)
{
    nvs_set_u8(h, kok, 0);
    nvs_erase_key(h, kc);
    nvs_erase_key(h, kk);
    nvs_erase_key(h, kok);
    nvs_commit(h);
}

/* Under s_mx; network task. */
static void
reload(void)
{
    pair_free(&s_act);
    pair_free(&s_next);
    memset(&s_rej[CRED_NEXT], 0, sizeof(s_rej[0]));
    memset(&s_rej[CRED_ACTIVE], 0, sizeof(s_rej[0]));

    nvs_handle_t h;
    if (!s_nvs_ok || nvs_open_from_partition(NVS_PART, NS, NVS_READWRITE, &h) != ESP_OK)
    { ESP_LOGW(TAG, "credential store unavailable; using the flashed pair"); return; }
    if (!pair_load(h, K_ACT_KEY, K_ACT_CRT, K_ACT_OK, &s_act))
    {
        uint8_t ok;
        if (nvs_get_u8(h, K_ACT_OK, &ok) == ESP_OK && ok == 1)
        { ESP_LOGW(TAG, "stored active pair unusable, dropped"); pair_erase(h, K_ACT_KEY, K_ACT_CRT, K_ACT_OK); }
    }
    if (!pair_load(h, K_NEXT_KEY, K_NEXT_CRT, K_NEXT_OK, &s_next))
    {
        uint8_t ok;
        if (nvs_get_u8(h, K_NEXT_OK, &ok) == ESP_OK && ok == 1)
        { ESP_LOGW(TAG, "stored next pair unusable, dropped"); pair_erase(h, K_NEXT_KEY, K_NEXT_CRT, K_NEXT_OK); }
    }
    nvs_close(h);
}

/* ---- certificate facts ------------------------------------------------- */

static bool
cn_ok(const char *s)
{
    size_t n = strlen(s);
    if (n == 0 || n >= CN_MAX) { return false; }
    for (size_t i = 0; i < n; i++)
    { if (!isalnum((unsigned char)s[i]) && s[i] != '.' && s[i] != '-' && s[i] != '_') { return false; } }
    return true;
}

static bool
crt_cn(const mbedtls_x509_crt *c, char *out, size_t cap)
{
    for (const mbedtls_x509_name *n = &c->subject; n; n = n->next)
    {
        if (MBEDTLS_OID_CMP(MBEDTLS_OID_AT_CN, &n->oid) == 0)
        {
            if (n->val.len == 0 || n->val.len >= cap) { return false; }
            memcpy(out, n->val.p, n->val.len);
            out[n->val.len] = '\0';
            return cn_ok(out);
        }
    }
    return false;
}

static void
crt_until(const mbedtls_x509_crt *c, char *out, size_t cap)
{
    if (mp_fmt_date(out, cap, c->valid_to.year, c->valid_to.mon, c->valid_to.day) < 0)
    { snprintf(out, cap, "UNKNOWN"); }
}

static void
default_cn(char *out, size_t cap)
{
    snprintf(out, cap, "%s", CONFIG_NODE_NAME);
    for (char *p = out; *p; p++) { *p = (char)tolower((unsigned char)*p); }
}

/* ---- selection --------------------------------------------------------- */

esp_err_t
creds_init(mTLS_Certs *spiffs)
{
    if (!spiffs) { return ESP_ERR_INVALID_ARG; }
    s_spiffs = spiffs;
    s_mx = xSemaphoreCreateMutex();
    if (!s_mx) { return ESP_ERR_NO_MEM; }

    /* Its own partition. If it cannot be opened it is NOT erased here (that
     * would destroy a renewed pair that may be the only one the hub accepts);
     * the board runs with the flashed pair and says so. */
    esp_err_t e = nvs_flash_init_partition(NVS_PART);
    s_nvs_ok = (e == ESP_OK);
    if (!s_nvs_ok)
    { ESP_LOGE(TAG, "partition %s did not open (%s): running with the flashed pair, renewals unavailable",
               NVS_PART, esp_err_to_name(e)); }
    return ESP_OK;
}

cred_src_t
creds_select(esp_transport_handle_t ssl)
{
    cred_src_t src = CRED_SPIFFS;
    const uint8_t *crt = NULL, *key = NULL;
    size_t clen = 0, klen = 0;

    if (lock())
    {
        if (s_dirty) { reload(); s_dirty = false; }
        unlock();
    }

    /* The first of next, active, flashed that exists and has not been given
     * up on. If every one has, start over (and wait long between tries). */
    for (int pass = 0; pass < 2; pass++)
    {
        bool found = false;
        for (int c = CRED_NEXT; ; c = (c == CRED_NEXT) ? CRED_ACTIVE : (c == CRED_ACTIVE) ? CRED_SPIFFS : -1)
        {
            if (c < 0) { break; }
            const pair_t *p = (c == CRED_NEXT) ? &s_next : (c == CRED_ACTIVE) ? &s_act : NULL;
            if (c != CRED_SPIFFS && !p->crt) { continue; }
            if (s_rej[c].bad) { continue; }
            src = (cred_src_t)c;
            if (p) { crt = p->crt; clen = p->clen; key = p->key; klen = p->klen; }
            found = true;
            break;
        }
        if (found) { break; }
        ESP_LOGW(TAG, "every credential was rejected by the hub: starting over, slowly");
        memset(s_rej, 0, sizeof(s_rej));
        s_cycling = true;
    }

    /* The CA (and the flashed pair); then the pair in use, over it. */
    certs_load(s_spiffs, ssl);
    if (src != CRED_SPIFFS)
    {
        esp_transport_ssl_set_client_cert_data_der(ssl, (const char *)crt, (int)clen);
        esp_transport_ssl_set_client_key_data_der (ssl, (const char *)key, (int)klen);
    }

    /* What it is called, and until when. */
    mbedtls_x509_crt c;
    mbedtls_x509_crt_init(&c);
    int rc = (src == CRED_SPIFFS)
        ? mbedtls_x509_crt_parse(&c, (const unsigned char *)s_spiffs->cli_cert, strlen(s_spiffs->cli_cert) + 1)
        : mbedtls_x509_crt_parse_der(&c, crt, clen);
    char cn[CN_MAX];
    if (rc == 0)
    {
        crt_until(&c, s_until, sizeof(s_until));
        if (!crt_cn(&c, cn, sizeof(cn))) { default_cn(cn, sizeof(cn)); }
    }
    else
    {
        snprintf(s_until, sizeof(s_until), "UNKNOWN");
        default_cn(cn, sizeof(cn));
    }
    mbedtls_x509_crt_free(&c);
    if (lock()) { memcpy(s_cn, cn, sizeof(s_cn)); unlock(); }

    ESP_LOGI(TAG, "using the %s credentials", creds_source_name(src));
    return src;
}

const char *
creds_until(void)
{ return s_until; }

uint32_t
creds_extra_backoff_ms(void)
{ return s_cycling ? CYCLE_BACKOFF_MS : 0; }

void
creds_connect_ok(cred_src_t src)
{
    memset(&s_rej[src], 0, sizeof(s_rej[0]));
    s_cycling = false;
    if (src != CRED_NEXT || !s_next.crt) { return; }

    /* The hub took the new pair: it is the active one now. */
    bool done = false;
    if (lock())
    {
        nvs_handle_t h;
        if ((s_nvs_ok ? nvs_open_from_partition(NVS_PART, NS, NVS_READWRITE, &h) : ESP_FAIL) == ESP_OK)
        {
            done = pair_store(h, K_ACT_KEY, K_ACT_CRT, K_ACT_OK, s_next.key, s_next.klen, s_next.crt, s_next.clen);
            if (done) { pair_erase(h, K_NEXT_KEY, K_NEXT_CRT, K_NEXT_OK); }
            nvs_close(h);
        }
        if (done) { s_dirty = true; }
        unlock();
    }
    if (done) { ESP_LOGI(TAG, "next credentials accepted by the hub, now active"); }
    else      { ESP_LOGE(TAG, "could not make the next credentials active"); }
}

void
creds_connect_failed(cred_src_t src, bool rejected)
{
    /* Only the hub's refusal of the certificate counts (a fatal TLS alert, or
     * HTTP 403 to the upgrade: network.c decides, mp_fmt.h). A hub that is down,
     * a timeout, a weak link, no memory for the session, or the hub's 409
     * for a second connection while it still holds the old one: none of those
     * says anything about the pair. */
    if (!rejected) { return; }

    rej_t *r = &s_rej[src];
    const int64_t now = esp_timer_get_time();
    if (r->rej == 0) { r->first_us = now; }
    r->rej++;
    if (r->rej < MAX_REJECTS || now - r->first_us < REJECT_SPAN_US)
    {
        ESP_LOGW(TAG, "%s credentials rejected by the hub (%d so far, over %d s)",
                 creds_source_name(src), r->rej, (int)((now - r->first_us) / 1000000));
        return;
    }

    if (src == CRED_NEXT)
    {
        if (lock())
        {
            nvs_handle_t h;
            if ((s_nvs_ok ? nvs_open_from_partition(NVS_PART, NS, NVS_READWRITE, &h) : ESP_FAIL) == ESP_OK)
            { pair_erase(h, K_NEXT_KEY, K_NEXT_CRT, K_NEXT_OK); nvs_close(h); }
            s_dirty = true;
            unlock();
        }
        ESP_LOGE(TAG, "next credentials rejected %d times over 10 minutes: dropped, back to the previous pair", r->rej);
    }
    else
    {
        r->bad = true;   /* kept in flash (until a restart or a new pair) but not tried again for now */
        ESP_LOGE(TAG, "%s credentials rejected %d times over 10 minutes: trying the %s ones",
                 creds_source_name(src), r->rej, src == CRED_ACTIVE ? "flashed" : "stored");
    }
}

/* ---- the request ------------------------------------------------------- */

creds_rc_t
creds_make_csr(uint8_t *out, size_t cap, size_t *len)
{
    if (!out || cap < CSR_DER_MAX || !len || !s_mx || !s_nvs_ok) { return CREDS_E_INTERNAL; }

    creds_rc_t rc = CREDS_E_INTERNAL;
    rng_t rng;
    mbedtls_pk_context pk;
    mbedtls_x509write_csr csr;
    uint8_t keybuf[KEY_DER_MAX];
    uint8_t *csrbuf = malloc(CSR_DER_MAX);
    char subject[CN_MAX + 24];

    mbedtls_pk_init(&pk);
    mbedtls_x509write_csr_init(&csr);
    if (!csrbuf) { goto out_nomem; }
    if (!rng_open(&rng)) { goto out_free; }

    if (!lock()) { rc = CREDS_E_BUSY; goto out_rng; }
    snprintf(subject, sizeof(subject), "O=MONOLITH,CN=%s", s_cn[0] ? s_cn : mp_board()->board);

    if (mbedtls_pk_setup(&pk, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)) != 0) { goto out_unlock; }
    if (mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(pk),
                            mbedtls_ctr_drbg_random, &rng.drbg) != 0)
    { ESP_LOGE(TAG, "key generation failed"); goto out_unlock; }

    int kn = mbedtls_pk_write_key_der(&pk, keybuf, sizeof(keybuf));
    if (kn <= 0) { goto out_unlock; }

    mbedtls_x509write_csr_set_md_alg(&csr, MBEDTLS_MD_SHA256);
    mbedtls_x509write_csr_set_key(&csr, &pk);
    if (mbedtls_x509write_csr_set_subject_name(&csr, subject) != 0) { goto out_unlock; }
    int cn = mbedtls_x509write_csr_der(&csr, csrbuf, CSR_DER_MAX, mbedtls_ctr_drbg_random, &rng.drbg);
    if (cn <= 0 || (size_t)cn > cap) { goto out_unlock; }

    /* The key is kept only once the request that goes with it exists. */
    nvs_handle_t h;
    if ((s_nvs_ok ? nvs_open_from_partition(NVS_PART, NS, NVS_READWRITE, &h) : ESP_FAIL) != ESP_OK) { goto out_unlock; }
    esp_err_t e = nvs_set_blob(h, K_PEND, keybuf + sizeof(keybuf) - kn, (size_t)kn);
    if (e == ESP_OK) { e = nvs_commit(h); }
    nvs_close(h);
    if (e != ESP_OK) { ESP_LOGE(TAG, "cannot keep the pending key"); goto out_unlock; }

    memcpy(out, csrbuf + CSR_DER_MAX - cn, (size_t)cn);
    *len = (size_t)cn;
    rc = CREDS_OK;
    ESP_LOGI(TAG, "new key made, request ready");

out_unlock:
    unlock();
out_rng:
    rng_close(&rng);
out_free:
    free(csrbuf);
out_nomem:
    mbedtls_x509write_csr_free(&csr);
    mbedtls_pk_free(&pk);
    mbedtls_platform_zeroize(keybuf, sizeof(keybuf));
    return rc;
}

/* ---- the certificate --------------------------------------------------- */

creds_rc_t
creds_install(const uint8_t *der, size_t len, char *until, size_t cap)
{
    if (!der || len == 0 || len > CRT_DER_MAX || !until || cap < 16 || !s_mx || !s_spiffs)
    { return CREDS_E_ARG; }
    if (!s_nvs_ok) { return CREDS_E_INTERNAL; }

    creds_rc_t rc = CREDS_E_INTERNAL;
    rng_t rng;
    mbedtls_x509_crt crt, ca;
    mbedtls_pk_context pk;
    uint8_t *key = NULL;
    size_t klen = 0;
    bool rng_up = false;

    mbedtls_x509_crt_init(&crt);
    mbedtls_x509_crt_init(&ca);
    mbedtls_pk_init(&pk);

    if (!lock()) { rc = CREDS_E_BUSY; goto out; }

    nvs_handle_t h;
    if ((s_nvs_ok ? nvs_open_from_partition(NVS_PART, NS, NVS_READWRITE, &h) : ESP_FAIL) != ESP_OK) { goto out_unlock; }

    if (!get_blob(h, K_PEND, KEY_DER_MAX, &key, &klen)) { rc = CREDS_E_NO_CSR; goto out_h; }

    if (mbedtls_x509_crt_parse_der(&crt, der, len) != 0 || crt.next != NULL)
    { rc = CREDS_E_ARG; goto out_h; }

    if (!rng_open(&rng)) { goto out_h; }
    rng_up = true;

    if (mbedtls_pk_parse_key(&pk, key, klen, NULL, 0, mbedtls_ctr_drbg_random, &rng.drbg) != 0)
    { goto out_h; }
    if (mbedtls_pk_check_pair(&crt.pk, &pk, mbedtls_ctr_drbg_random, &rng.drbg) != 0)
    { rc = CREDS_E_KEY_MISMATCH; goto out_h; }

    /* Against the CA that was flashed: what the board already trusts. The
     * clock is not set here (and mbedTLS is built without date checks), so
     * validity dates are the hub's to judge. */
    if (mbedtls_x509_crt_parse(&ca, (const unsigned char *)s_spiffs->ca_bundle,
                               strlen(s_spiffs->ca_bundle) + 1) < 0)
    { goto out_h; }
    uint32_t flags = 0;
    if (mbedtls_x509_crt_verify(&crt, &ca, NULL, NULL, &flags, NULL, NULL) != 0)
    { rc = CREDS_E_CHAIN; goto out_h; }

    char cn[CN_MAX];
    if (!crt_cn(&crt, cn, sizeof(cn)) || strcmp(cn, s_cn[0] ? s_cn : mp_board()->board) != 0)
    { rc = CREDS_E_CN; goto out_h; }

    crt_until(&crt, until, cap);

    if (!pair_store(h, K_NEXT_KEY, K_NEXT_CRT, K_NEXT_OK, key, klen, der, len))
    { ESP_LOGE(TAG, "cannot keep the certificate"); goto out_h; }
    nvs_erase_key(h, K_PEND);
    nvs_commit(h);
    s_dirty = true;
    rc = CREDS_OK;
    ESP_LOGI(TAG, "new certificate installed, to be used on the next connect");

out_h:
    nvs_close(h);
out_unlock:
    unlock();
out:
    if (rng_up) { rng_close(&rng); }
    if (key) { mbedtls_platform_zeroize(key, klen); free(key); }
    mbedtls_pk_free(&pk);
    mbedtls_x509_crt_free(&ca);
    mbedtls_x509_crt_free(&crt);
    return rc;
}
