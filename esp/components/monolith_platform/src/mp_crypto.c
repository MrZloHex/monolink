/*
 * mp_crypto.c -- DO:CSR and DO:CERT, the certificate renewal's two requests
 * (net/tls_creds.h has the rest of it). See mp_platform.h.
 */

#include "mp_platform.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "mbedtls/platform_util.h"

#include "mp_fmt.h"
#include "net/tls_creds.h"

static const char *TAG = "CRYPTO";

/* An error to the asker as it goes on the wire, "ERR:<CODE>[:<detail>]" (SPEC section 13). */
static esp_err_t
reply2_err(Network *net, const proto_frame_t *req, const char *code, const char *detail)
{
    char p[PROTO_MAX_REPLY];
    if (detail) { snprintf(p, sizeof(p), "ERR:%s:%s", code, detail); }
    else        { snprintf(p, sizeof(p), "ERR:%s", code); }
    return network_send_v2(net, req->id, req->from, p);
}

/* DO:CSR and DO:CERT: key generation and certificate checks are heavy (an EC
 * key, a signature, a chain), so they run in a task of their own and answer
 * from there; the network task keeps pumping. One at a time. */

typedef enum { JOB_CSR, JOB_CERT } job_kind_t;

typedef struct
{
    Network   *net;
    job_kind_t kind;
    char       id[ML_MAX_ID + 1];
    char       from[PROTO_MAX_FIELD];
    uint8_t   *der;        /* JOB_CERT: the certificate, decoded */
    size_t     len;
} job_t;

static bool s_crypto_busy;

#define CRYPTO_STACK 12288
#define B64_FIELD 240      /* characters per wire field: a field holds 256 escaped bytes at most */

static esp_err_t
job_err(const job_t *j, creds_rc_t rc)
{
    char p[PROTO_MAX_REPLY];
    switch (rc)
    {
        case CREDS_E_ARG:      snprintf(p, sizeof(p), "ERR:ARG"); break;
        case CREDS_E_BUSY:     snprintf(p, sizeof(p), "ERR:BUSY"); break;
        case CREDS_E_INTERNAL: snprintf(p, sizeof(p), "ERR:INTERNAL"); break;
        default:               snprintf(p, sizeof(p), "ERR:STATE:%s", creds_rc_name(rc)); break;
    }
    return network_send_v2(j->net, j->id, j->from, p);
}

typedef struct { uint8_t der[512]; char b64[720], chunked[760], payload[780]; } csr_ws_t;

static void
crypto_task(void *arg)
{
    job_t *j = (job_t *)arg;

    if (j->kind == JOB_CSR)
    {
        /* The buffers are on the heap: the stack is mbedTLS's (key generation, x509). */
        csr_ws_t *w = malloc(sizeof(*w));
        size_t n = 0;
        if (!w) { job_err(j, CREDS_E_BUSY); }
        else
        {
            creds_rc_t rc = creds_make_csr(w->der, sizeof(w->der), &n);
            if (rc != CREDS_OK) { job_err(j, rc); }
            else if (mp_b64_encode(w->b64, sizeof(w->b64), w->der, n) < 0 ||
                     mp_chunk(w->chunked, sizeof(w->chunked), w->b64, strlen(w->b64), B64_FIELD) < 0 ||
                     snprintf(w->payload, sizeof(w->payload), "OK:CSR:%s", w->chunked) >= (int)sizeof(w->payload))
            { job_err(j, CREDS_E_INTERNAL); }
            else { network_send_v2(j->net, j->id, j->from, w->payload); }
            mbedtls_platform_zeroize(w, sizeof(*w));
            free(w);
        }
    }
    else
    {
        char until[16];
        creds_rc_t rc = creds_install(j->der, j->len, until, sizeof(until));
        if (rc != CREDS_OK) { job_err(j, rc); }
        else
        {
            char payload[40];
            snprintf(payload, sizeof(payload), "OK:CERT:%s", until);
            network_send_v2(j->net, j->id, j->from, payload);
            /* Dial again, now with the new pair. */
            network_request_reconnect(j->net);
        }
    }

    /* The one exit: log the stack's high-water mark, free, clear the flag. */
    ESP_LOGI(TAG, "crypto task done; stack free at its lowest: %u B",
             (unsigned)(uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t)));
    free(j->der);
    free(j);
    __atomic_store_n(&s_crypto_busy, false, __ATOMIC_SEQ_CST);
    vTaskDelete(NULL);
}

/* True if the task runs (it answers, and clears s_crypto_busy). False: an
 * ERR has been sent and the caller must clear s_crypto_busy itself -- the
 * reply's own result says nothing about that, which is how the flag once
 * stuck after a failed spawn. */
static bool
spawn_job(Network *net, const proto_frame_t *f, job_kind_t kind, uint8_t *der, size_t len)
{
    job_t *j = calloc(1, sizeof(*j));
    if (!j) { free(der); reply2_err(net, f, "BUSY", NULL); return false; }
    j->net = net;
    j->kind = kind;
    j->der = der;
    j->len = len;
    snprintf(j->id, sizeof(j->id), "%s", f->id);
    snprintf(j->from, sizeof(j->from), "%s", f->from);

    if (xTaskCreate(crypto_task, "crypto", CRYPTO_STACK, j, 3, NULL) != pdPASS)
    {
        free(j->der);
        free(j);
        reply2_err(net, f, "BUSY", NULL);
        return false;
    }
    return true;
}

esp_err_t
mp_do_csr(Network *net, const proto_frame_t *f)
{
    if (f->argc != 0) { return reply2_err(net, f, "ARGC", NULL); }
    if (__atomic_exchange_n(&s_crypto_busy, true, __ATOMIC_SEQ_CST)) { return reply2_err(net, f, "BUSY", NULL); }
    if (!spawn_job(net, f, JOB_CSR, NULL, 0)) { __atomic_store_n(&s_crypto_busy, false, __ATOMIC_SEQ_CST); }
    return ESP_OK;
}

esp_err_t
mp_do_cert(Network *net, proto_frame_t *f)
{
    if (f->argc < 1) { return reply2_err(net, f, "ARGC", NULL); }

    /* The arguments, unescaped and joined by ':'; the pieces of the base64 go
     * back together once the separators are taken out. */
    int n = proto_text(f);
    if (n <= 0) { return reply2_err(net, f, "ARG", NULL); }
    mp_unchunk(f->tail);

    size_t b64len = strlen(f->tail);
    uint8_t *der = malloc(b64len / 4 * 3 + 3);
    int dl = der ? mp_b64_decode(der, b64len / 4 * 3 + 3, f->tail, b64len) : -1;
    if (dl <= 0)
    {
        bool nomem = (der == NULL);
        free(der);
        return nomem ? reply2_err(net, f, "BUSY", NULL) : reply2_err(net, f, "ARG", NULL);
    }

    if (__atomic_exchange_n(&s_crypto_busy, true, __ATOMIC_SEQ_CST))
    { free(der); return reply2_err(net, f, "BUSY", NULL); }
    if (!spawn_job(net, f, JOB_CERT, der, (size_t)dl)) { __atomic_store_n(&s_crypto_busy, false, __ATOMIC_SEQ_CST); }
    return ESP_OK;
}

