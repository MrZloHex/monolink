/*
 * ota.c -- see ota.h. The download runs in its own task so the network task
 * keeps pumping: the hub drops a node silent for 75 s.
 */

#include "ota.h"

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_app_desc.h"
#include "esp_err.h"
#include "spi_flash_mmap.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"

#include "mp_fmt.h"
#include "mp_platform.h"
#include "sdkconfig.h"

static const char *TAG = "OTA";

#define OTA_TASK_STACK   8192
#define OTA_TASK_PRIO    4
#define OTA_HTTP_MS      10000          /* one read, one connect */
#define OTA_TOTAL_S      600            /* the whole download    */

static Network       *s_net;
static ota_notify_fn  s_notify;
static ota_hooks_t    s_hooks;
static portMUX_TYPE   s_mux = portMUX_INITIALIZER_UNLOCKED;
static char           s_state[40] = "IDLE";
static bool           s_running;        /* atomic exchange only */
static char           s_url[MP_URL_MAX + 1];
static volatile bool  s_confirmed;      /* the hub has been reached and registered */

/* ------------------------------------------------------------------ */
/* The property                                                       */
/* ------------------------------------------------------------------ */

static void
set_state(mp_ota_state_t st, int pct, const char *reason)
{
    char v[40];
    if (mp_ota_fmt(v, sizeof(v), st, pct, reason) < 0) { return; }
    portENTER_CRITICAL(&s_mux);
    memcpy(s_state, v, sizeof(s_state));
    portEXIT_CRITICAL(&s_mux);
    if (s_notify) { s_notify("OTA", v); }
    else          { network_publish(s_net, "OTA", v); }
}

void
ota_state(char *out, size_t cap)
{
    portENTER_CRITICAL(&s_mux);
    snprintf(out, cap, "%s", s_state);
    portEXIT_CRITICAL(&s_mux);
}

/* ------------------------------------------------------------------ */
/* Rollback                                                           */
/* ------------------------------------------------------------------ */

static void
confirm_task(void *arg)
{
    (void)arg;
    /* A flag, polled: no task handle is shared with the network task, so
     * there is nothing to go stale when this task ends. */
    for (int t = 0; t < mp_board()->ota_confirm_s && !s_confirmed; t++)
    { vTaskDelay(pdMS_TO_TICKS(1000)); }

    if (s_confirmed)
    {
        if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK)
        { ESP_LOGI(TAG, "new image reached the hub: marked valid, rollback cancelled"); }
        else
        { ESP_LOGE(TAG, "could not mark the image valid"); }
    }
    else
    {
        ESP_LOGE(TAG, "new image did not reach the hub in %d s: rolling back", mp_board()->ota_confirm_s);
        esp_ota_mark_app_invalid_rollback_and_reboot();
        ESP_LOGE(TAG, "rollback failed");   /* returns only if there is nothing to go back to */
    }
    vTaskDelete(NULL);
}

void
ota_hub_confirmed(void)
{ s_confirmed = true; }

void
ota_init(Network *net, ota_notify_fn notify, const ota_hooks_t *hooks)
{
    s_net = net;
    s_notify = notify;
    memset(&s_hooks, 0, sizeof(s_hooks));
    if (hooks) { s_hooks = *hooks; }

    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    if (run && esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY)
    {
        ESP_LOGW(TAG, "running an image not yet confirmed: it must reach the hub within %d s",
                 mp_board()->ota_confirm_s);
        if (xTaskCreate(confirm_task, "otaconfirm", 4096, NULL, OTA_TASK_PRIO, NULL) != pdPASS)
        {
            /* Without the watcher a bad image would never roll back: do it now. */
            ESP_LOGE(TAG, "no memory for the rollback watch");
            esp_ota_mark_app_invalid_rollback_and_reboot();
        }
    }
}

/* ------------------------------------------------------------------ */
/* The update                                                         */
/* ------------------------------------------------------------------ */

static const char *
reason_of(esp_err_t e)
{
    switch (e)
    {
        case ESP_ERR_NO_MEM:             return "NOMEM";
        case ESP_ERR_INVALID_SIZE:       return "SIZE";
        case ESP_ERR_FLASH_OP_FAIL:
        case ESP_ERR_FLASH_OP_TIMEOUT:   return "FLASH";
        case ESP_ERR_OTA_ROLLBACK_INVALID_STATE: return "UNCONFIRMED";   /* the running image is still pending */
        case ESP_ERR_OTA_VALIDATE_FAILED:
        case ESP_ERR_INVALID_VERSION:    return "IMAGE";
        default:                         return "HTTP";
    }
}

/* What esp_http_client, esp-tls and the transport log can name the URL or its
 * host (a URL is a frame argument). Quiet during the update, restored after a
 * failure (success restarts). */
static const char *const QUIET_TAGS[] = { "HTTP_CLIENT", "esp-tls", "esp_https_ota", "transport_base", "transport" };
#define NQUIET (sizeof(QUIET_TAGS) / sizeof(QUIET_TAGS[0]))
static esp_log_level_t s_saved[NQUIET];

static void
quiet(void)
{
    for (size_t i = 0; i < NQUIET; i++)
    { s_saved[i] = esp_log_level_get(QUIET_TAGS[i]); esp_log_level_set(QUIET_TAGS[i], ESP_LOG_NONE); }
}

static void
unquiet(void)
{
    for (size_t i = 0; i < NQUIET; i++) { esp_log_level_set(QUIET_TAGS[i], s_saved[i]); }
}

__attribute__((noreturn)) static void
fail(esp_https_ota_handle_t h, const char *reason)
{
    if (h) { esp_https_ota_abort(h); }
    unquiet();
    ESP_LOGE(TAG, "ota failed: %s", reason);
    set_state(MP_OTA_FAILED, 0, reason);
    if (s_hooks.end) { s_hooks.end(); }
    __atomic_store_n(&s_running, false, __ATOMIC_SEQ_CST);
    vTaskDelete(NULL);
    for (;;) { vTaskDelay(portMAX_DELAY); }
}

static void
ota_task(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "ota started");
    quiet();

    esp_http_client_config_t http = { .url = s_url, .timeout_ms = OTA_HTTP_MS, .keep_alive_enable = true };
    esp_https_ota_config_t cfg = { .http_config = &http };
    esp_https_ota_handle_t h = NULL;

    int last = 0;
    set_state(MP_OTA_DOWNLOADING, 0, NULL);

    esp_err_t e = esp_https_ota_begin(&cfg, &h);
    if (e != ESP_OK) { fail(NULL, reason_of(e)); }

    /* Read the new image's descriptor before a byte is written. One key signs
     * every board's images, so the signature does not say this one is for this
     * board: its project name must be ours. Then only a strictly newer version. */
    esp_app_desc_t desc;
    if (esp_https_ota_get_img_desc(h, &desc) != ESP_OK) { fail(h, "IMAGE"); }
    if (!mp_project_ok(esp_app_get_description()->project_name, desc.project_name))
    { fail(h, "PROJECT"); }
    const char *why = mp_ota_version_refusal(
        mp_ver_cmp(desc.version, esp_app_get_description()->version));
    if (why) { fail(h, why); }

    const int64_t deadline = esp_timer_get_time() + OTA_TOTAL_S * 1000000LL;
    for (;;)
    {
        e = esp_https_ota_perform(h);
        if (e != ESP_ERR_HTTPS_OTA_IN_PROGRESS) { break; }

        int total = esp_https_ota_get_image_size(h);
        int got   = esp_https_ota_get_image_len_read(h);
        if (total > 0 && got >= 0)
        {
            int pct = (int)((int64_t)got * 100 / total);
            if (mp_ota_progress_due(&last, pct)) { set_state(MP_OTA_DOWNLOADING, pct, NULL); }
        }
        if (esp_timer_get_time() > deadline) { fail(h, "TIMEOUT"); }
    }
    if (e != ESP_OK) { fail(h, reason_of(e)); }
    if (!esp_https_ota_is_complete_data_received(h)) { fail(h, "HTTP"); }

    /* The board's last word before the image is committed (a supply switches
     * its output off, verified): a reason, and nothing is replaced. */
    if (s_hooks.before_commit)
    {
        const char *no = s_hooks.before_commit();
        if (no) { fail(h, no); }
    }

    /* The signature is checked here, by esp_ota_end, against the key the
     * running image was signed with. */
    set_state(MP_OTA_VERIFYING, 0, NULL);
    e = esp_https_ota_finish(h);
    if (e != ESP_OK)
    { fail(NULL, e == ESP_ERR_OTA_VALIDATE_FAILED ? "SIGNATURE" : reason_of(e)); }

    ESP_LOGI(TAG, "image verified, restarting");
    set_state(MP_OTA_REBOOTING, 0, NULL);
    vTaskDelay(pdMS_TO_TICKS(500));
    network_close_for_restart(s_net);
    esp_restart();
}

bool
ota_busy(void)
{ return __atomic_load_n(&s_running, __ATOMIC_SEQ_CST); }

bool
ota_confirmed(void)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    return !(run && esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY);
}

ota_rc_t
ota_start(const char *url, int *refusal)
{
    if (refusal) { *refusal = 0; }
    if (__atomic_exchange_n(&s_running, true, __ATOMIC_SEQ_CST)) { return OTA_E_BUSY; }

    if (!mp_url_ok(url))
    { __atomic_store_n(&s_running, false, __ATOMIC_SEQ_CST); return OTA_E_URL; }

    /* esp_ota_begin refuses while the running image is pending verification. */
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    if (run && esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY)
    { __atomic_store_n(&s_running, false, __ATOMIC_SEQ_CST); return OTA_E_UNCONFIRMED; }

    /* The board's gate: claimed first (s_running), looked at second, so a
     * rival that does the opposite (raport's STM32 flash) is seen by one of
     * the two. From here on, until the update ends or fails, `end` is owed. */
    if (s_hooks.begin)
    {
        int no = s_hooks.begin();
        if (no != 0)
        {
            if (refusal) { *refusal = no; }
            __atomic_store_n(&s_running, false, __ATOMIC_SEQ_CST);
            return OTA_E_REFUSED;
        }
    }

    snprintf(s_url, sizeof(s_url), "%s", url);
    if (xTaskCreate(ota_task, "ota", OTA_TASK_STACK, NULL, OTA_TASK_PRIO, NULL) != pdPASS)
    {
        if (s_hooks.end) { s_hooks.end(); }
        __atomic_store_n(&s_running, false, __ATOMIC_SEQ_CST);
        return OTA_E_INTERNAL;
    }
    return OTA_OK;
}
