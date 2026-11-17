/* The VHCI glue of the blob OS layer's C half (docs/blob_osi.md §6): the
 * controller takes its host's two callbacks as a struct of function
 * pointers, vhci_host_callback_t (ESP-IDF's esp_bt.h), which Mote cannot
 * make (a function pointer does not cross as a field, docs/cabi.md §2).
 * This member of libesp_osi.a is that struct, its two functions calling
 * the #[c_callback] fns of hal.arch.riscv.esp_ble by name; it is linked
 * only into a program that calls esp_osi_vhci_register or
 * esp_osi_no_hci_tl. */

#include <stddef.h>
#include <stdint.h>

/* hal.arch.riscv.esp_ble */
extern void mote_ble_ready(void);
extern int32_t mote_ble_recv(const uint8_t *data, size_t len);

typedef struct {
	void (*notify_host_send_available)(void);
	int (*notify_host_recv)(uint8_t *data, uint16_t len);
} vhci_host_callback_t;

extern int API_vhci_host_register_callback(const vhci_host_callback_t *callback);

static void ready(void)
{
	mote_ble_ready();
}

static int recv(uint8_t *data, uint16_t len)
{
	return mote_ble_recv(data, len);
}

static const vhci_host_callback_t callbacks = {ready, recv};

/* hci_tl_funcs of the controller's configuration: NULL, for VHCI */
void *esp_osi_no_hci_tl(void)
{
	return NULL;
}

int32_t esp_osi_vhci_register(void)
{
	return API_vhci_host_register_callback(&callbacks);
}
