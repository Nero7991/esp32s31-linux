/*
 * Reference capture for the Linux radio port, Bluetooth LE side: dump the
 * clock, power and modem registers and the interrupt allocation table at boot,
 * after esp_bt_controller_init(), after esp_bt_controller_enable(), during and
 * after a passive scan, plus heap marks and timings. Run under plain ESP-IDF.
 * Output is line oriented ("REG <phase> <block> <addr> <value>") so runs can be
 * diffed against tools/idf-radio-ref (Wi-Fi) and against the Linux captures.
 *
 * Receive only: the scan is passive (no scan requests), nothing advertises,
 * nothing connects. No device address or name is printed.
 */
#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_bt.h"
#include "esp_heap_caps.h"
#include "esp_intr_alloc.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"

#define SCAN_MS 10000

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

/* One entry per advertiser address seen. The address stays in RAM only. */
#define MAX_ADV 256
static struct adv {
    uint8_t type;
    uint8_t val[6];
    int8_t rssi_min, rssi_max;
    uint16_t reports;
} advs[MAX_ADV];
static int n_adv, n_reports, n_dropped;
static int n_evtype[8];
static SemaphoreHandle_t sync_sem, done_sem;
static int disc_reason = -1;

static int gap_event(struct ble_gap_event *event, void *arg)
{
    if (event->type == BLE_GAP_EVENT_DISC) {
        const struct ble_gap_disc_desc *d = &event->disc;
        int i;

        n_reports++;
        if (d->event_type < 8) {
            n_evtype[d->event_type]++;
        }
        for (i = 0; i < n_adv; i++) {
            if (advs[i].type == d->addr.type && !memcmp(advs[i].val, d->addr.val, 6)) {
                break;
            }
        }
        if (i == n_adv) {
            if (n_adv == MAX_ADV) {
                n_dropped++;
                return 0;
            }
            n_adv++;
            advs[i].type = d->addr.type;
            memcpy(advs[i].val, d->addr.val, 6);
            advs[i].rssi_min = advs[i].rssi_max = d->rssi;
        }
        if (d->rssi < advs[i].rssi_min) {
            advs[i].rssi_min = d->rssi;
        }
        if (d->rssi > advs[i].rssi_max) {
            advs[i].rssi_max = d->rssi;
        }
        advs[i].reports++;
    } else if (event->type == BLE_GAP_EVENT_DISC_COMPLETE) {
        disc_reason = event->disc_complete.reason;
        xSemaphoreGive(done_sem);
    }
    return 0;
}

static void on_sync(void)
{
    xSemaphoreGive(sync_sem);
}

static void on_reset(int reason)
{
    printf("BLE host reset reason %d\n", reason);
}

static void host_task(void *arg)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void app_main(void)
{
    vTaskDelay(pdMS_TO_TICKS(3000)); /* time for the host to open the port */
    printf("BLEREF start\n");
    dump("boot");

    esp_err_t r = nvs_flash_init();
    if (r == ESP_ERR_NVS_NO_FREE_PAGES || r == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    sync_sem = xSemaphoreCreateBinary();
    done_sem = xSemaphoreCreateBinary();

    esp_bt_controller_config_t cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    int64_t t0 = esp_timer_get_time();
    r = esp_bt_controller_init(&cfg);
    int64_t t1 = esp_timer_get_time();
    printf("RESULT esp_bt_controller_init 0x%x\n", (unsigned)r);
    dump("bt_init");
    if (r != ESP_OK) {
        printf("BLEREF end (controller init failed)\n");
        return;
    }
    int64_t t2 = esp_timer_get_time();
    r = esp_bt_controller_enable(ESP_BT_MODE_BLE);
    int64_t t3 = esp_timer_get_time();
    printf("RESULT esp_bt_controller_enable 0x%x\n", (unsigned)r);
    printf("TIME bt_init_us %lld bt_enable_us %lld\n", (long long)(t1 - t0), (long long)(t3 - t2));
    dump("bt_enable");
    if (r != ESP_OK) {
        printf("BLEREF end (controller enable failed)\n");
        return;
    }

    t0 = esp_timer_get_time();
    r = esp_nimble_init();
    printf("RESULT esp_nimble_init 0x%x\n", (unsigned)r);
    if (r != ESP_OK) {
        printf("BLEREF end (host init failed)\n");
        return;
    }
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    nimble_port_freertos_init(host_task);
    if (xSemaphoreTake(sync_sem, pdMS_TO_TICKS(10000)) != pdTRUE) {
        printf("BLEREF end (host never synchronised with the controller)\n");
        return;
    }
    t1 = esp_timer_get_time();
    printf("TIME host_sync_us %lld\n", (long long)(t1 - t0));
    dump("host_sync");

    struct ble_gap_disc_params dp = {
        .passive = 1,           /* receive only, no scan requests */
        .filter_duplicates = 0, /* every report, for the RSSI range */
        .itvl = 0x00a0,         /* 100 ms */
        .window = 0x00a0,       /* 100 ms: continuous */
    };
    /* A passive scanner never sends its address; public is only a label here. */
    int rc = ble_gap_disc(BLE_OWN_ADDR_PUBLIC, SCAN_MS, &dp, gap_event, NULL);
    printf("RESULT ble_gap_disc %d (passive, %d ms)\n", rc, SCAN_MS);
    if (rc != 0) {
        printf("BLEREF end (scan did not start)\n");
        return;
    }
    int64_t ts = esp_timer_get_time();
    vTaskDelay(pdMS_TO_TICKS(3000));
    dump("scanning");
    /* The host is asked to end the scan by itself after SCAN_MS. If its
     * completion event does not come, cancel the scan here. */
    if (xSemaphoreTake(done_sem, pdMS_TO_TICKS(SCAN_MS + 2000)) != pdTRUE) {
        rc = ble_gap_disc_cancel();
        printf("SCAN no completion event from the host, ble_gap_disc_cancel %d\n", rc);
    }
    int reports_at_stop = n_reports;
    printf("TIME scan_us %lld\n", (long long)(esp_timer_get_time() - ts));
    vTaskDelay(pdMS_TO_TICKS(1000));
    printf("SCAN reports in the second after the stop: %d\n", n_reports - reports_at_stop);

    int lo = 127, hi = -128;
    for (int i = 0; i < n_adv; i++) {
        if (advs[i].rssi_min < lo) {
            lo = advs[i].rssi_min;
        }
        if (advs[i].rssi_max > hi) {
            hi = advs[i].rssi_max;
        }
    }
    printf("SCAN complete reason %d advertisers %d reports %d table_overflow %d rssi_min %d rssi_max %d\n",
           disc_reason, n_adv, n_reports, n_dropped, n_adv ? lo : 0, n_adv ? hi : 0);
    printf("SCAN report types adv_ind %d adv_direct_ind %d adv_scan_ind %d adv_nonconn_ind %d scan_rsp %d\n",
           n_evtype[0], n_evtype[1], n_evtype[2], n_evtype[3], n_evtype[4]);
    for (int i = 0; i < n_adv; i++) {
        printf("ADV %3d addr_type %s reports %u rssi %d..%d\n", i + 1,
               advs[i].type == BLE_ADDR_PUBLIC ? "public" : "random",
               advs[i].reports, advs[i].rssi_min, advs[i].rssi_max);
        if ((i & 15) == 15) {
            vTaskDelay(1);
        }
    }
    dump("after_scan");
    printf("BLEREF end\n");
}
