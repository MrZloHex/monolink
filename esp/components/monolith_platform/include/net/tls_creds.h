#ifndef __TLS_CREDS_H__
#define __TLS_CREDS_H__

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_transport_ssl.h"

#include "net/certs.h"

/*
 * Which certificate and key the board presents to the hub, and how a new pair
 * gets there. The pair in SPIFFS (flashed by USB) is the fallback and is
 * never touched. A renewal is made on the board:
 *
 *   DO:CSR  -> a fresh P-256 key, kept in NVS as "pending"; the request goes out
 *   DO:CERT -> the signed certificate, checked, kept in NVS with that key as "next"
 *   the next connect uses "next"; the first one the hub accepts makes it "active"
 *   a pair the hub REJECTS (a fatal TLS alert, or HTTP 403 to the upgrade) three times over at least ten minutes
 *   is given up: "next" is erased and the board goes back to what it had;
 *   "active" is set aside for the flashed pair (kept in NVS, tried again after
 *   a restart); if the flashed one is rejected too, all are tried again in
 *   turn with five minutes between attempts, for ever.
 *   Other failures (hub or WiFi down, timeouts, the hub's 409/429/503, low memory) count for nothing.
 *
 * The pairs live in the "nvs_tls" partition, apart from the default nvs. If it
 * cannot be opened it is left alone (never erased) and the flashed pair is used.
 *
 * At boot: active if there is one, else SPIFFS.
 *
 * Threads: select/ok/failed run on the network task alone. make_csr and
 * install run on a worker task and only write NVS (under a lock) and raise a
 * flag that the network task reads at its next select.
 *
 * Never logged: key material, the request, the certificate.
 */

typedef enum { CRED_SPIFFS = 0, CRED_ACTIVE, CRED_NEXT } cred_src_t;

typedef enum
{
    CREDS_OK = 0,
    CREDS_E_NO_CSR,        /* no pending key: DO:CSR first                  */
    CREDS_E_ARG,           /* not a certificate                             */
    CREDS_E_KEY_MISMATCH,  /* its public key is not the pending key's       */
    CREDS_E_CHAIN,         /* does not verify against the CA already trusted */
    CREDS_E_CN,            /* names someone else                            */
    CREDS_E_BUSY,
    CREDS_E_INTERNAL,
} creds_rc_t;

const char *creds_rc_name(creds_rc_t rc);

/* spiffs (Network.certs: CA, and the flashed pair) must outlive the module. */
esp_err_t creds_init(mTLS_Certs *spiffs);

/* Load the CA, and the client pair that should be used now, into ssl. */
cred_src_t creds_select(esp_transport_handle_t ssl);

/* The hub accepted the connection made with src / it failed; `rejected` says
 * the failure was the hub's TLS alert against the certificate. */
void creds_connect_ok(cred_src_t src);
void creds_connect_failed(cred_src_t src, bool rejected);

/* Extra wait after a failed connect when every pair has been rejected (else 0). */
uint32_t creds_extra_backoff_ms(void);

/* "YYYY.M.D" of the pair in use as of the last select, "UNKNOWN" if unreadable. */
const char *creds_until(void);
const char *creds_source_name(cred_src_t src);

/* Worker-task side. out gets the DER request (cap >= 512). */
creds_rc_t creds_make_csr(uint8_t *out, size_t cap, size_t *len);
/* until gets "YYYY.M.D" (cap >= 16). */
creds_rc_t creds_install(const uint8_t *der, size_t len, char *until, size_t cap);

#endif /* __TLS_CREDS_H__ */
