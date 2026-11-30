#ifndef __CERTS_H__
#define __CERTS_H__

#include "esp_err.h"
#include "esp_transport_ssl.h"

typedef struct
{
    char *ca_bundle;
    char *cli_key;
    char *cli_cert;
    char *alt_cert;    /* a second identity's own pair (raport's VERTEX), or NULL when its files are not in the partition */
    char *alt_key;
    char *wifi_conf;   /* the storage partition's WiFi file (mp_fmt.h), until network_init has used it */
} mTLS_Certs;

esp_err_t
certs_init(mTLS_Certs *certs);

esp_err_t
certs_load(mTLS_Certs *certs, esp_transport_handle_t ssl);

#endif /* __CERTS_H__ */
