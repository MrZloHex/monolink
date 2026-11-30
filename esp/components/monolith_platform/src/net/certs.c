#include "net/certs.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "esp_spiffs.h"
#include "esp_log.h"

#include "mp_platform.h"
#include "sdkconfig.h"
#include "utils.h"

static const char *TAG = "CERTS";


/* The bridge image (a board's `make bridge`, its README: WIFI): for a board last
 * flashed by USB before WiFi moved to the storage partition, which therefore has
 * no wifi.conf and could never get one by an update. The board hands this
 * image's networks over as the text of the file (mp_board_t.bridge_wifi_conf);
 * finding no file, certs_init writes one from it and uses it, so the next
 * (ordinary) update finds the file there. Never a release: it puts the
 * password on the wire, once.
 *
 * Written whole to a temporary name, then renamed: a cut in the middle leaves
 * no half file under the real name. Runs only while there is none. */
static void
bridge_write_wifi_conf(const char *text)
{
    const char *tmp = "/spiffs/wifi.conf.tmp", *dst = "/spiffs/wifi.conf";
    remove(tmp);
    FILE *f = fopen(tmp, "wb");
    if (!f) { ESP_LOGE(TAG, "bridge: cannot create the WiFi file"); return; }
    size_t n = strlen(text);
    bool ok = fwrite(text, 1, n, f) == n;
    ok = (fclose(f) == 0) && ok;
    if (!ok || rename(tmp, dst) != 0)
    {
        remove(tmp);
        ESP_LOGE(TAG, "bridge: the WiFi file was not written; running on the built-in networks");
        return;
    }
    ESP_LOGW(TAG, "bridge: wrote the WiFi file to the storage partition");
}

static esp_err_t
read_text_file(char **data, const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0)
    { return ESP_ERR_NOT_FOUND; }

    FILE *f = fopen(path, "rb");
    if (!f)
    { return ESP_ERR_NOT_SUPPORTED; }

    *data = (char *)malloc((size_t)st.st_size + 1);
    if (!(*data))
    {
        fclose(f);
        return ESP_ERR_NO_MEM;
    }

    size_t n = fread(*data, 1, (size_t)st.st_size, f);
    if (n != (size_t)st.st_size)
    {
        free(*data);
        *data = NULL;
        fclose(f);
        return ESP_FAIL;
    }

    (*data)[st.st_size] = 0;
    fclose(f);

    return ESP_OK;
}


esp_err_t
certs_init(mTLS_Certs *certs)
{
    /* Never format: a partition that will not mount may be a flash fault or a
     * half-written update of it, and formatting would throw away the one copy
     * of the certificates (and the WiFi file). The board says so and stays up
     * without a bus; `make flash` writes the partition again. */
    esp_vfs_spiffs_conf_t spiffs =
    {
        .base_path              = "/spiffs",
        .partition_label        = NULL,
        .max_files              = 5,
        .format_if_mount_failed = false
    };

    esp_err_t e = esp_vfs_spiffs_register(&spiffs);
    if (e != ESP_OK)
    {
        ESP_LOGE(TAG, "the storage partition did not mount (%s); it is left as it is -- "
                      "flash it again by USB (README: CERTIFICATE)", esp_err_to_name(e));
        return e;
    }
    ESP_LOGI(TAG,"spiffs registered");

    size_t total = 0, used = 0;
    if (esp_spiffs_info(NULL, &total, &used) == ESP_OK)
    { ESP_LOGI(TAG, "Partition size: total: %d, used: %d", total, used); }

    e = read_text_file(&certs->ca_bundle, "/spiffs/"CONFIG_CA_BUNDLE);
    if (e == ESP_OK) { e = read_text_file(&certs->cli_cert, "/spiffs/"CONFIG_CLIENT_CERT); }
    if (e == ESP_OK) { e = read_text_file(&certs->cli_key,  "/spiffs/"CONFIG_CLIENT_KEY); }
    if (e != ESP_OK)
    { ESP_LOGE(TAG, "the certificates cannot be read (%s)", esp_err_to_name(e)); }
    else
    {
        /* WiFi networks: from the file `make flash` writes, not from the app. */
        e = read_text_file(&certs->wifi_conf, "/spiffs/wifi.conf");
        if (e == ESP_ERR_NOT_FOUND && mp_board()->bridge_wifi_conf)
        {
            bridge_write_wifi_conf(mp_board()->bridge_wifi_conf);
            certs->wifi_conf = strdup(mp_board()->bridge_wifi_conf);
            e = certs->wifi_conf ? ESP_OK : ESP_ERR_NO_MEM;
        }
        if (e != ESP_OK)
        { ESP_LOGE(TAG, "no WiFi file in the storage partition (%s): flash it by USB (README: WIFI)",
                   esp_err_to_name(e)); }
    }
    /* A second identity (raport's VERTEX) has a pair of its own. Both files or neither: without
     * them the board runs with no connection of its own for it -- not an error here. */
    if (e == ESP_OK && mp_board()->second_cert && mp_board()->second_key)
    {
        char path[64];
        snprintf(path, sizeof(path), "/spiffs/%s", mp_board()->second_cert);
        esp_err_t ve = read_text_file(&certs->alt_cert, path);
        if (ve == ESP_OK)
        {
            snprintf(path, sizeof(path), "/spiffs/%s", mp_board()->second_key);
            ve = read_text_file(&certs->alt_key, path);
        }
        if (ve != ESP_OK)
        {
            if (certs->alt_cert) { free(certs->alt_cert); certs->alt_cert = NULL; }
            if (certs->alt_key)  { free(certs->alt_key);  certs->alt_key = NULL; }
            ESP_LOGW(TAG, "no certificate for the second identity (%s)", esp_err_to_name(ve));
        }
    }
    if (e == ESP_OK) { ESP_LOGI(TAG, "read OK"); }

    esp_vfs_spiffs_unregister(NULL);
    return e;
}

esp_err_t
certs_load(mTLS_Certs *certs, esp_transport_handle_t ssl)
{
    /* mbedTLS reads PEM only when the length includes the NUL — and
     * esp_transport_ssl_set_*_data adds that 1 itself (transport_ssl.c).
     * Adding it here too made the length run a byte past the NUL: mbedTLS
     * then took the text for DER (-0x2180) and read past the buffer. */
    size_t la = strlen(certs->ca_bundle);
    size_t lc = strlen(certs->cli_cert);
    size_t lk = strlen(certs->cli_key);

    esp_transport_ssl_set_cert_data       (ssl, certs->ca_bundle, la);
    esp_transport_ssl_set_client_cert_data(ssl, certs->cli_cert,  lc);
    esp_transport_ssl_set_client_key_data (ssl, certs->cli_key,   lk);

    ESP_LOGI(TAG, "load OK");

    return ESP_OK;
}
