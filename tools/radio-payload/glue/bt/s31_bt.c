/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ESP32-S31 radio payload for Linux, Bluetooth part (stage 6a): entry points
 * the kernel calls to bring up Espressif's Bluetooth controller and to pass
 * HCI packets.
 *
 * The controller is ESP-IDF's: components/bt/controller/esp32s31/bt.c and the
 * porting layer components/bt/porting_btdm (compiled unmodified, list in
 * bt-sources.txt) on top of libble_app.a, libbtdm_common.a and libbtbb.a. It
 * is built controller-only: the HCI transport is ESP-IDF's "VHCI" driver
 * (hci_driver_standard.c), whose two calls exchange H4 packets (one type
 * byte, then the HCI packet) with a host.
 *
 * Nothing here transmits: the controller does not advertise, scan or connect
 * until a host tells it to over HCI.
 */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "sdkconfig.h"
#include "esp_err.h"
#include "esp_bt.h"
#include "esp_mac.h"

#include "s31_kernel.h"

void s31_system_init(int cpu_mhz);			/* s31_glue.c */
esp_err_t esp_efuse_mac_get_default(uint8_t *mac);	/* s31_glue.c */

/*
 * The base address is in eFuse; with two universal addresses per chip
 * (CONFIG_ESP32S31_UNIVERSAL_MAC_ADDRESSES_TWO, ESP-IDF's default) Bluetooth
 * uses base + 1, as esp_read_mac() in components/esp_hw_support/mac_addr.c.
 */
esp_err_t esp_read_mac(uint8_t *mac, esp_mac_type_t type)
{
	esp_efuse_mac_get_default(mac);
	if (type == ESP_MAC_BT)
		mac[5] += 1;
	return ESP_OK;
}

/*
 * Stands in for the library's r_btdm_broker_linear_selfcheck() (see
 * bt-sources.txt). A broker is { count, entry[1..count] }; an entry is NULL
 * or { 0xc55c0000 | n, fn[1..n] }. The library's version also requires the
 * placement ESP-IDF's linker script gives: "flash" tables outside
 * 0x2f000000..0x2f3fffff, "RAM" tables, their entries and every function
 * they list inside it. Only the format is checked here.
 */
int s31b_broker_selfcheck(const void *broker, bool is_ram)
{
	const void *const *tab = broker;
	uint32_t n = (uint32_t)tab[0] & 0xffff, i;

	for (i = 1; i <= n; i++) {
		const uint32_t *entry = tab[i];

		if (entry && (entry[0] >> 16) != 0xc55c) {
			s31k_note("bt broker entry without magic", (uint32_t)broker, i);
			return -1;
		}
	}
	return 0;
}

/* Called from the controller task with one H4 packet. The kernel copies it. */
static int host_recv(uint8_t *data, uint16_t len)
{
	s31k_bt_rx(data, len);
	return 0;
}

static void host_send_available(void)
{
}

static const esp_vhci_host_callback_t s_vhci_cb = {
	.notify_host_send_available = host_send_available,
	.notify_host_recv = host_recv,
};

/* esp_bt_controller_init() with ESP-IDF's default configuration. */
int s31b_init(int cpu_mhz)
{
	esp_bt_controller_config_t cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();

	s31_system_init(cpu_mhz);
	return esp_bt_controller_init(&cfg);
}

int s31b_enable(void)
{
	int r = esp_bt_controller_enable(ESP_BT_MODE_BLE);

	if (r != ESP_OK)
		return r;
	return esp_vhci_host_register_callback(&s_vhci_cb);
}

int s31b_disable(void)
{
	return esp_bt_controller_disable();
}

/* 0 idle, 1 initialised, 2 enabled. */
int s31b_status(void)
{
	return esp_bt_controller_get_status();
}

/* One H4 packet from the host (type byte first). Copied before returning. */
int s31b_hci_send(const uint8_t *pkt, uint32_t len)
{
	if (esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_ENABLED)
		return ESP_ERR_INVALID_STATE;
	if (!esp_vhci_host_check_send_available())
		return ESP_ERR_NOT_FINISHED;
	esp_vhci_host_send_packet((uint8_t *)pkt, (uint16_t)len);
	return ESP_OK;
}
