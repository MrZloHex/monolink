#ifndef __WIFI_H__
#define __WIFI_H__

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"

#include "esp_err.h"

#define WIFI_CONNECTED_BIT BIT0

/* conf: the WiFi file's text (fmt.h, read from the storage partition; the
 * password is not in the app image). It is read here and may be wiped after. */
esp_err_t
wifi_init(EventGroupHandle_t eg, const char *conf);

/*
 * The hub accepted a connection through the current network. With a second
 * network configured, ten minutes without one switches networks (as five failed
 * associations do).
 */
void
wifi_hub_connected(void);

#endif /* __WIFI_H__ */

