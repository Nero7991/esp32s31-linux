/*
 * Reference capture for stage 1a of the Linux radio port: run esp_phy_enable()
 * alone (no Wi-Fi stack) under plain ESP-IDF and record what the PHY library
 * entry register_chipv7_phy() is given, what it returns, how long it takes, and
 * the clock/power/modem registers right before and right after the call.
 * Output is line oriented so runs can be diffed against /proc/s31radio.
 */
#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_phy_init.h"
#include "esp_timer.h"
#include "nvs_flash.h"

static const struct { const char *name; uint32_t base, len; int modem; } blocks[] = {
    { "hp_sys_clkrst", 0x20587000, 0x200, 0 },
    { "hp_alive_sys",  0x20589000, 0x040, 0 },
    { "lp_aon_clkrst", 0x20701000, 0x060, 0 },
    { "pmu",           0x20704000, 0x220, 0 },
    { "modem_syscon",  0x20109C00, 0x040, 0 },
    { "modem_lpcon",   0x2010F000, 0x05c, 0 },
    { "i2c_ana_mst",   0x2010F800, 0x040, 1 },
};

static void dump(const char *phase, int modem_on)
{
    for (size_t b = 0; b < sizeof(blocks) / sizeof(blocks[0]); b++) {
        if (blocks[b].modem && !modem_on)
            continue;
        for (uint32_t off = 0; off < blocks[b].len; off += 4) {
            uint32_t v = *(volatile uint32_t *)(blocks[b].base + off);
            printf("REG %s %s %08" PRIx32 " %08" PRIx32 "\n", phase, blocks[b].name,
                   blocks[b].base + off, v);
        }
        vTaskDelay(2); /* let the USB console drain */
    }
}

static void hexdump(const char *tag, const void *p, size_t n)
{
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i += 16) {
        printf("%s %04x", tag, (unsigned)i);
        for (size_t j = i; j < n && j < i + 16; j++)
            printf(" %02x", b[j]);
        printf("\n");
        if ((i & 0xff) == 0xf0)
            vTaskDelay(2);
    }
}

int __real_register_chipv7_phy(const esp_phy_init_data_t *init, esp_phy_calibration_data_t *cal,
                               esp_phy_calibration_mode_t mode);

int __wrap_register_chipv7_phy(const esp_phy_init_data_t *init, esp_phy_calibration_data_t *cal,
                               esp_phy_calibration_mode_t mode)
{
    printf("PHYCALL init=%p cal=%p mode=%d sizeof_init=%u sizeof_cal=%u\n", init, cal, (int)mode,
           (unsigned)sizeof(*init), (unsigned)sizeof(*cal));
    hexdump("INITDATA", init, sizeof(*init));
    hexdump("CALIN", cal, sizeof(*cal));
    dump("pre_phy", 1);
    int64_t t0 = esp_timer_get_time();
    int r = __real_register_chipv7_phy(init, cal, mode);
    int64_t t1 = esp_timer_get_time();
    printf("PHYRET %d time_us %lld\n", r, (long long)(t1 - t0));
    hexdump("CALOUT", cal, sizeof(*cal));
    dump("post_phy", 1);
    return r;
}

void app_main(void)
{
    vTaskDelay(pdMS_TO_TICKS(3000)); /* time for the host to open the port */
    printf("PHYREF start\n");
    printf("ROMVER %08" PRIx32 " %08" PRIx32 "\n", *(volatile uint32_t *)0x2F800010,
           *(volatile uint32_t *)0x2F800014);
    dump("boot", 0);
    /* No NVS on purpose: calibration data load fails and the PHY does a full calibration. */
    nvs_flash_erase();
    esp_phy_enable(PHY_MODEM_WIFI);
    dump("phy_enabled", 1);
    printf("PHYREF end\n");
}
