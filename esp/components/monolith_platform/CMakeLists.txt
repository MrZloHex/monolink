# monolith_platform: what every MONOLITH board shares (see include/mp_platform.h).
#
# A sibling of the `monolink` component, found the same way: a board adds
#
#     set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../monolink/esp/components")
#
# before project.cmake, and lists `monolith_platform` in its main component's
# REQUIRES. Nothing is fetched. It ships with the monolink tag.
idf_component_register(
    SRCS          "src/proto.c"
                  "src/mp_fmt.c"
                  "src/mp_board.c"
                  "src/mp_props.c"
                  "src/mp_crypto.c"
                  "src/network.c"
                  "src/ota.c"
                  "src/net/wifi.c"
                  "src/net/certs.c"
                  "src/net/tls_creds.c"
    INCLUDE_DIRS  "include"
    REQUIRES      monolink freertos esp_wifi esp_netif esp_event nvs_flash spiffs tcp_transport
                  esp-tls esp_timer esp_system app_update esp_https_ota esp_http_client
                  mbedtls bootloader_support spi_flash esp_hw_support lwip
)
