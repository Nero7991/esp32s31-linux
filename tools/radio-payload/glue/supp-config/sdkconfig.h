/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Configuration seen by the ESP-IDF supplicant sources compiled into the radio
 * payload (supp-sources.txt): the reference build's sdkconfig.h with the
 * features taken out that the WPA2-PSK station does not need. Found before
 * the real file through -iquote; the options ESP-IDF's CMakeLists.txt passes
 * as -D are removed with -U in build.sh.
 */
#include_next "sdkconfig.h"

/* No soft AP: no hostapd side, no AP callbacks in the supplicant table. */
#undef CONFIG_ESP_WIFI_SOFTAP_SUPPORT
#undef CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT
#undef CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_SOFTAP
/* No WPA2/WPA3 enterprise (EAP, TLS). */
#undef CONFIG_ESP_WIFI_ENTERPRISE_SUPPORT
#undef CONFIG_ESP_WIFI_MBEDTLS_TLS_CLIENT
/* The supplicant's own C crypto instead of mbedTLS. */
#undef CONFIG_ESP_WIFI_MBEDTLS_CRYPTO
/* No WPA3: SAE, SAE-PK, OWE, the WPA3 compatibility mode. */
#undef CONFIG_ESP_WIFI_ENABLE_WPA3_SAE
#undef CONFIG_ESP_WIFI_ENABLE_SAE_H2E
#undef CONFIG_ESP_WIFI_ENABLE_SAE_PK
#undef CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_STA
#undef CONFIG_ESP_WIFI_WPA3_COMPATIBLE_SUPPORT
/* No GMAC management frame protection ciphers (needs AES-GCM). */
#undef CONFIG_ESP_WIFI_GMAC_SUPPORT
