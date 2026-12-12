/*
 * Bluetooth controller without a host stack, driven through raw HCI over the
 * VHCI calls. Two purposes:
 *  - reference for the Linux port's stage 6 (the same three commands are sent
 *    from the kernel): HCI Reset, Read Local Version Information, Read BD_ADDR;
 *  - its build directory supplies compile_commands.json and sdkconfig.h for the
 *    Bluetooth sources of tools/radio-payload (controller-only configuration).
 * Receive only: after the three commands it runs a passive LE scan for 5 s and
 * counts advertising reports. No address is printed.
 */
#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_bt.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "nvs_flash.h"

static SemaphoreHandle_t evt_sem;
static volatile int n_adv_reports, n_events;
static uint16_t want_opcode;

/* Called from the controller task. */
static int host_recv(uint8_t *data, uint16_t len)
{
    n_events++;
    if (len >= 3 && data[0] == 0x04 && data[1] == 0x3e) { /* LE meta event */
        if (len >= 5 && data[3] == 0x02) {                /* advertising report */
            n_adv_reports += data[4];
        }
        return 0;
    }
    printf("EVT len %u:", len);
    for (int i = 0; i < len; i++) {
        /* Read BD_ADDR command complete: blank the six address bytes. */
        if (len == 13 && data[1] == 0x0e && data[4] == 0x09 && data[5] == 0x10 && i >= 7) {
            printf(" xx");
        } else {
            printf(" %02x", data[i]);
        }
    }
    printf("\n");
    if (len >= 6 && data[0] == 0x04 && data[1] == 0x0e &&
        (data[4] | (data[5] << 8)) == want_opcode) {
        xSemaphoreGive(evt_sem);
    }
    return 0;
}

static void host_send_available(void)
{
}

static const esp_vhci_host_callback_t vhci_cb = {
    .notify_host_send_available = host_send_available,
    .notify_host_recv = host_recv,
};

static void cmd(const char *name, uint16_t opcode, const uint8_t *params, uint8_t plen)
{
    uint8_t buf[4 + 32];
    buf[0] = 0x01;
    buf[1] = opcode & 0xff;
    buf[2] = opcode >> 8;
    buf[3] = plen;
    if (plen) {
        memcpy(&buf[4], params, plen);
    }
    want_opcode = opcode;
    int64_t t0 = esp_timer_get_time();
    esp_vhci_host_send_packet(buf, 4 + plen);
    int ok = xSemaphoreTake(evt_sem, pdMS_TO_TICKS(2000)) == pdTRUE;
    printf("CMD %s opcode 0x%04x %s after %lld us\n", name, opcode,
           ok ? "complete" : "NO ANSWER", (long long)(esp_timer_get_time() - t0));
}

void app_main(void)
{
    vTaskDelay(pdMS_TO_TICKS(3000));
    printf("BTHCIREF start\n");
    esp_err_t r = nvs_flash_init();
    if (r == ESP_ERR_NVS_NO_FREE_PAGES || r == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    evt_sem = xSemaphoreCreateBinary();
    printf("HEAP boot internal_free %u\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));

    esp_bt_controller_config_t cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    int64_t t0 = esp_timer_get_time();
    r = esp_bt_controller_init(&cfg);
    int64_t t1 = esp_timer_get_time();
    printf("RESULT esp_bt_controller_init 0x%x after %lld us\n", (unsigned)r, (long long)(t1 - t0));
    if (r != ESP_OK) {
        return;
    }
    r = esp_bt_controller_enable(ESP_BT_MODE_BLE);
    printf("RESULT esp_bt_controller_enable 0x%x after %lld us\n", (unsigned)r,
           (long long)(esp_timer_get_time() - t1));
    if (r != ESP_OK) {
        return;
    }
    printf("HEAP bt_enable internal_free %u\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    r = esp_vhci_host_register_callback(&vhci_cb);
    printf("RESULT esp_vhci_host_register_callback 0x%x\n", (unsigned)r);

    cmd("reset", 0x0c03, NULL, 0);
    cmd("read_local_version", 0x1001, NULL, 0);
    cmd("read_bd_addr", 0x1009, NULL, 0);

    /* LE Set Scan Parameters: passive, 100 ms interval and window, public, accept all. */
    static const uint8_t scan_params[] = { 0x00, 0xa0, 0x00, 0xa0, 0x00, 0x00, 0x00 };
    static const uint8_t scan_on[] = { 0x01, 0x00 }, scan_off[] = { 0x00, 0x00 };
    cmd("le_set_scan_params(passive)", 0x200b, scan_params, sizeof(scan_params));
    cmd("le_set_scan_enable(1)", 0x200c, scan_on, sizeof(scan_on));
    vTaskDelay(pdMS_TO_TICKS(5000));
    cmd("le_set_scan_enable(0)", 0x200c, scan_off, sizeof(scan_off));
    printf("SCAN passive 5 s: advertising reports %d, events %d\n", n_adv_reports, n_events);
    printf("HEAP end internal_free %u internal_min %u\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    printf("BTHCIREF end\n");
}
