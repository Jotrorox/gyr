/* The stub PHY (docs/blob_osi.md §6.3): libphy_stub.a stands in for
 * Espressif's libphy.a and libbtbb.a in a build for the simulator, which
 * has no radio. It defines what the controller (libbtdm_app.a) and
 * hal.arch.riscv.esp_ble call of the PHY and the baseband, and its
 * register_chipv7_phy reports that there is no hardware (-1): the point
 * where the blob needs the radio. The baseband's functions do nothing;
 * nothing calls them before the PHY is up. */

#include <stdint.h>

int register_chipv7_phy(const uint8_t *init_data, uint8_t *cal_data, int cal_mode)
{
	(void)init_data;
	(void)cal_data;
	(void)cal_mode;
	return -1;
}

void phy_wakeup_init(void)
{
}

void phy_close_rf(void)
{
}

void bt_bb_v2_init_cmplx(uint8_t i)
{
	(void)i;
}

void bt_bb_tx_cca_set(uint8_t en, uint8_t thresh)
{
	(void)en;
	(void)thresh;
}

void bt_track_pll_cap(void)
{
}

void coex_pti_v2(void)
{
}
