# Sourced by run.sh and fetch.sh: the tags, and the arguments of each run
# of `mote cparse` over the vendor headers. POSIX sh.
#
# esp_args ROOT HAND   the ESP-IDF headers Phase 3 needs, for the ESP32-C3
# pico_args ROOT HAND PLATFORM   the pico-sdk's hardware/*.h for rp2040 or rp2350
#
# ROOT is a checkout of the repository (or the subset committed here),
# HAND the directory of the hand-written files (hand/esp-idf, hand/pico-sdk).

ESP_IDF_URL=https://github.com/espressif/esp-idf
ESP_IDF_TAG=v5.4.1
ESP_IDF_COMMIT=4c2820d377d1375e787bcef612f0c32c1427d183
PICO_SDK_URL=https://github.com/raspberrypi/pico-sdk
PICO_SDK_TAG=2.1.1
PICO_SDK_COMMIT=bddd20f928ce76142793bef434d4f75f4af6e433

# The include directories the IDF's build gives a component that requires
# esp_wifi, bt, esp_common and log on the ESP32-C3, in its order; the
# hand-written sdkconfig.h first, the stand-ins for newlib's own headers last.
ESP_DIRS="
esp_wifi/include esp_wifi/include/local esp_event/include esp_netif/include
esp_common/include log/include esp_system/include esp_hw_support/include
esp_hw_support/include/soc esp_rom/include esp_rom/include/esp32c3 esp_rom/esp32c3
soc/include soc/esp32c3 soc/esp32c3/include soc/esp32c3/register hal/include hal/esp32c3/include
hal/platform_port/include heap/include riscv/include newlib/platform_include
freertos/FreeRTOS-Kernel/include freertos/FreeRTOS-Kernel/portable/riscv/include
freertos/FreeRTOS-Kernel/portable/riscv/include/freertos freertos/config/include
freertos/config/include/freertos freertos/config/riscv/include freertos/esp_additions/include
bt/include/esp32c3/include esp_timer/include esp_coex/include esp_phy/include esp_pm/include
lwip/include lwip/port/include lwip/lwip/src/include
"
ESP_HEADERS="esp_wifi/include/esp_wifi.h bt/include/esp32c3/include/esp_bt.h
esp_common/include/esp_err.h log/include/esp_log.h"

esp_args() {
	printf '%s' "--abi rv32 -I $2"
	for d in $ESP_DIRS; do printf ' %s' "-I $1/components/$d"; done
	printf ' %s' "-I $2/newlib"
	for h in $ESP_HEADERS; do printf ' %s' "$1/components/$h"; done
}

# hardware/*.h of src/rp2_common that the RP2040 does not have: each says
# so with #error, or includes registers only the RP2350 has.
PICO_RP2350_ONLY="gpio_coproc.h riscv.h hazard3.h powman.h sha256.h rcp.h dcp.h riscv_platform_timer.h"
# and the one the RP2350 does not have
PICO_RP2040_ONLY="rtc.h"

pico_args() {
	case $3 in
	rp2040) printf '%s' "--target rp2040 -DPICO_RP2040=1" ;;
	*) printf '%s' "--target rp2350 -DPICO_RP2350=1" ;;
	esac
	printf ' %s' "-I $2"
	for d in "$1"/src/rp2_common/*/include "$1"/src/"$3"/*/include "$1"/src/common/*/include; do
		[ -d "$d" ] && printf ' %s' "-I $d"
	done
	for h in "$1"/src/rp2_common/hardware_*/include/hardware/*.h; do
		if [ "$3" = rp2040 ]; then
			case " $PICO_RP2350_ONLY " in *" ${h##*/} "*) continue ;; esac
		else
			case " $PICO_RP2040_ONLY " in *" ${h##*/} "*) continue ;; esac
		fi
		printf ' %s' "$h"
	done
}
