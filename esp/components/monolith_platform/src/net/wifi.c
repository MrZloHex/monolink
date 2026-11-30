#include "net/wifi.h"

#include <string.h>

#include "esp_log.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_wifi.h"
#include "esp_timer.h"

#include "mp_fmt.h"
#include "mp_platform.h"
#include "utils.h"



static const char *TAG = "WIFI";
static uint8_t s_retry_num = 0;
static esp_netif_t *s_sta_netif = NULL;

/* Two networks at most: the second only when its SSID is set. From the
 * storage partition's file, not from the app image. */
static mp_wifi_net_t s_nets[2];
static int s_nnets = 0;
#define HAVE_NET2 (s_nnets > 1)
static int s_net = 0;          /* 0 or 1, the one being tried */
static int s_net_fails = 0;    /* failed attempts on it since the last IP */

/* The other reason to switch: the network associates but the hub cannot be
 * reached through it (a guest network, a lost route). */
#define HUB_SILENT_US (600LL * 1000000LL)
static portMUX_TYPE s_wmux = portMUX_INITIALIZER_UNLOCKED;
static int64_t s_hub_ok_us;       /* last hub connection (network.c, wifi_hub_connected) */
static int64_t s_net_start_us;    /* when this network was chosen */

static esp_err_t wifi_use(int idx);

static void
switch_network(const char *why)
{
    int idx;
    portENTER_CRITICAL(&s_wmux);
    s_net ^= 1;
    s_net_fails = 0;
    s_net_start_us = esp_timer_get_time();
    idx = s_net;
    portEXIT_CRITICAL(&s_wmux);
    ESP_LOGW(TAG, "switching to network %d/2 (%s)", idx + 1, why);
    ESP_ERROR_CHECK_WITHOUT_ABORT(wifi_use(idx));
}

void
wifi_hub_connected(void)
{ s_hub_ok_us = esp_timer_get_time(); }

static void
hub_watch(void *arg)
{
    (void)arg;
    int64_t now = esp_timer_get_time();
    int64_t since = s_hub_ok_us > s_net_start_us ? s_hub_ok_us : s_net_start_us;
    if (now - since < HUB_SILENT_US) { return; }
    switch_network("hub unreachable for 10 minutes");
    esp_wifi_disconnect();   /* the disconnect event dials the other one */
}

static esp_err_t
wifi_use(int idx)
{
    wifi_config_t c = { .sta = { .threshold.authmode = WIFI_AUTH_WPA2_PSK } };
    strlcpy((char *)c.sta.ssid,     s_nets[idx].ssid, sizeof(c.sta.ssid));
    strlcpy((char *)c.sta.password, s_nets[idx].pass, sizeof(c.sta.password));
    return esp_wifi_set_config(WIFI_IF_STA, &c);
}

static void
wifi_handler
(
    void *arg,
    esp_event_base_t event_base,
    int32_t event_id,
    void   *event_data
)
{
    if (event_base == WIFI_EVENT)
    {
        switch (event_id)
        {
            case WIFI_EVENT_STA_START:
            {
                ESP_ERROR_CHECK_WITHOUT_ABORT(esp_netif_set_hostname(s_sta_netif, CONFIG_NODE_NAME));
                ESP_LOGI(TAG, "connecting");
                ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_connect());
            } break;

            case WIFI_EVENT_STA_DISCONNECTED:
            {
                /* Never give up: a board on the shelf has to find the AP
                 * again whenever it comes back. The driver paces the
                 * attempts (a scan each), so this does not spin. */
                xEventGroupClearBits((EventGroupHandle_t)arg, WIFI_CONNECTED_BIT);
                s_retry_num = (s_retry_num < 255) ? s_retry_num + 1 : 255;
                ESP_LOGI(TAG, "link down, reconnecting (attempt %u)", (unsigned)s_retry_num);
                if (HAVE_NET2 && ++s_net_fails >= CONFIG_ESP_WIFI_SWITCH_AFTER)
                {
                    /* This one will not have us: try the other, for ever by turns. */
                    switch_network("association failed");
                }
                ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_connect());
            } break;
        }
    }
    else if (event_base == IP_EVENT)
    {
        switch (event_id)
        {
            case IP_EVENT_STA_GOT_IP:
            {
                ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
                ESP_LOGI
                (
                    TAG,
                    "got ip: " IPSTR ", mask: " IPSTR ", gw: " IPSTR,
                    IP2STR(&event->ip_info.ip),
                    IP2STR(&event->ip_info.netmask),
                    IP2STR(&event->ip_info.gw)
                );
                s_retry_num = 0;
                s_net_fails = 0;
                ESP_LOGI(TAG, "on network %d/%d", s_net + 1, HAVE_NET2 ? 2 : 1);

                EventGroupHandle_t eg = (EventGroupHandle_t)arg;
                xEventGroupSetBits(eg, WIFI_CONNECTED_BIT);
            } break;
        }
    }
}

esp_err_t
wifi_init(EventGroupHandle_t eg, const char *conf)
{
    ESP_LOGI(TAG, "init");
    s_nnets = mp_wifi_conf_parse(conf, s_nets);
    if (s_nnets < 1)
    {
        s_nnets = 0;
        ESP_LOGE(TAG, "no usable WiFi network in the storage partition's file: flash it by USB (README: WIFI)");
        return ESP_ERR_INVALID_STATE;
    }
    ERR_CHECK_RET(esp_netif_init());
    s_sta_netif = esp_netif_create_default_wifi_sta();
    if (!s_sta_netif)
    { return ESP_FAIL; }

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ERR_CHECK_RET(esp_wifi_init(&cfg));
    ERR_CHECK_RET(esp_wifi_set_mode(WIFI_MODE_STA));


    ERR_CHECK_RET(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_handler, eg));
    ERR_CHECK_RET(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_handler, eg));

    ERR_CHECK_RET(wifi_use(0));
    ERR_CHECK_RET(esp_wifi_start());

    s_net_start_us = esp_timer_get_time();
    if (HAVE_NET2)
    {
        static esp_timer_handle_t watch;
        const esp_timer_create_args_t ta = { .callback = hub_watch, .name = "hubwatch" };
        ERR_CHECK_RET(esp_timer_create(&ta, &watch));
        ERR_CHECK_RET(esp_timer_start_periodic(watch, 30LL * 1000000LL));
    }

    if (mp_board()->wifi_max_tx_power > 0)
    {
        /* Units of 0.25 dBm. Many Super Mini clones cannot associate at full power. */
        ERR_CHECK_RET(esp_wifi_set_max_tx_power(mp_board()->wifi_max_tx_power));
    }

    ESP_LOGI(TAG, "OK");

    return ESP_OK;
}
