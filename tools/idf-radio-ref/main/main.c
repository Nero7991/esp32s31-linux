/*
 * Reference capture for the Linux radio port: dump the clock, power and modem
 * registers before esp_wifi_init(), after esp_wifi_start(), and after a scan,
 * plus the interrupt allocation table and heap marks. Run under plain ESP-IDF.
 * Output is line oriented ("REG <phase> <addr> <value>") so runs can be diffed.
 */
#include <stdio.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_intr_alloc.h"
#include "esp_timer.h"
#include "nvs_flash.h"

static const struct { const char *name; uint32_t base, len; } blocks[] = {
    { "hp_sys_clkrst", 0x20587000, 0x180 },
    { "hp_alive_sys",  0x20589000, 0x040 },
    { "lp_aon_clkrst", 0x20701000, 0x060 },
    { "pmu",           0x20704000, 0x220 },
    { "modem_syscon",  0x20109C00, 0x040 },
    { "modem_lpcon",   0x2010F000, 0x040 },
    { "intmtx_core0",  0x20585000, 0x220 },
};

static void dump(const char *phase)
{
    for (size_t b = 0; b < sizeof(blocks) / sizeof(blocks[0]); b++) {
        for (uint32_t off = 0; off < blocks[b].len; off += 4) {
            uint32_t v = *(volatile uint32_t *)(blocks[b].base + off);
            printf("REG %s %s %08" PRIx32 " %08" PRIx32 "\n", phase, blocks[b].name,
                   blocks[b].base + off, v);
        }
        vTaskDelay(1); /* let the USB console drain */
    }
    printf("HEAP %s internal_free %u internal_min %u largest %u\n", phase,
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    printf("INTR %s begin\n", phase);
    esp_intr_dump(stdout);
    printf("INTR %s end\n", phase);
}

void app_main(void)
{
    vTaskDelay(pdMS_TO_TICKS(3000)); /* time for the host to open the port */
    printf("RADIOREF start\n");
    dump("boot");

    esp_err_t r = nvs_flash_init();
    if (r == ESP_ERR_NVS_NO_FREE_PAGES || r == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    esp_netif_init();
    esp_event_loop_create_default();
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    int64_t t0 = esp_timer_get_time();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    int64_t t1 = esp_timer_get_time();
    dump("wifi_init");
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    int64_t t2 = esp_timer_get_time();
    printf("TIME wifi_init_us %lld wifi_start_us %lld\n", (long long)(t1 - t0), (long long)(t2 - t1));
    dump("wifi_start");

    ESP_ERROR_CHECK(esp_wifi_scan_start(NULL, true));
    uint16_t n = 0;
    esp_wifi_scan_get_ap_num(&n);
    printf("SCAN ap_count %u\n", n);
    dump("after_scan");
    printf("RADIOREF end\n");
}
