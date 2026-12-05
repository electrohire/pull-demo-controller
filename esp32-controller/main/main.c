/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include "sdkconfig.h"
#include "nvs_flash.h"
#include "esp_bt.h"
#include "esp_log.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#if CONFIG_EXAMPLE_CTE_ANTENNA_GPIO
#include "ble_cte_antenna.h"
#endif

#if CONFIG_EXAMPLE_HCI_CONSOLE
#include "hci_common.h"
#endif

static const char *tag = "CONTROLLER_UART_HCI";

#if CONFIG_EXAMPLE_CTE_ANTENNA_GPIO
static const uint8_t antenna_use_gpio[] = {
    CONFIG_EXAMPLE_ANT_GPIO_0,
#if CONFIG_EXAMPLE_ANT_GPIO_BIT_COUNT > 1
    CONFIG_EXAMPLE_ANT_GPIO_1,
#endif
#if CONFIG_EXAMPLE_ANT_GPIO_BIT_COUNT > 2
    CONFIG_EXAMPLE_ANT_GPIO_2,
#endif
#if CONFIG_EXAMPLE_ANT_GPIO_BIT_COUNT > 3
    CONFIG_EXAMPLE_ANT_GPIO_3,
#endif
};
#endif

void app_main(void)
{
    esp_err_t ret;

    /* Board patch (the only change from the stock example): mirror
     * the stock bridge firmware's pin setup for the RA4M1. GPIO9 is
     * the RA4M1 BOOT/MD line and GPIO4 is its reset line; the bridge
     * drives both HIGH from setup. Left floating, the RA4M1 samples
     * BOOT low at a pin reset and enters its ROM serial boot mode
     * instead of running the flash application. Proven on the bench
     * 2026-12-04/05, see docs/bench-log-2026-12-04.md. */
    gpio_config_t host_cfg = {
        .pin_bit_mask = (1ULL << 9) | (1ULL << 4),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&host_cfg);
    gpio_set_level(9, 1);
    gpio_set_level(4, 1);

    /* Initialize NVS — it is used to store PHY calibration data */
    ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    esp_bt_controller_config_t bt_cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    ret = esp_bt_controller_init(&bt_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(tag, "Bluetooth Controller initialize failed: %s", esp_err_to_name(ret));
        return;
    }

#if CONFIG_EXAMPLE_CTE_ANTENNA_GPIO
    ret = ble_cte_antenna_init(antenna_use_gpio, CONFIG_EXAMPLE_ANT_GPIO_BIT_COUNT);
    if (ret != ESP_OK) {
        ESP_LOGE(tag, "Antenna init failed: %s", esp_err_to_name(ret));
        esp_bt_controller_deinit();
        return;
    }
#endif

#if defined(CONFIG_BTDM_CTRL_MODE_BTDM) && CONFIG_BTDM_CTRL_MODE_BTDM
    ret = esp_bt_controller_enable(ESP_BT_MODE_BTDM);
#elif defined(CONFIG_BTDM_CTRL_MODE_BR_EDR_ONLY) && CONFIG_BTDM_CTRL_MODE_BR_EDR_ONLY
    ret = esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT);
#else
    ret = esp_bt_controller_enable(ESP_BT_MODE_BLE);
#endif
    if (ret != ESP_OK) {
        ESP_LOGE(tag, "Bluetooth Controller enable failed: %s", esp_err_to_name(ret));
        return;
    }

    /* Board patch, continued: the controller is up, so pulse the
     * RA4M1 reset line (ESP32 GPIO4) to give the host a clean boot
     * against a live controller. Without this the RA4M1 boots first
     * (both chips power up together) and its first HCI bring-up runs
     * against a controller that is still starting. The stock bridge
     * firmware performs the same reset choreography on this board. */
    vTaskDelay(pdMS_TO_TICKS(500));
    gpio_config_t rst_cfg = {
        .pin_bit_mask = (1ULL << 4),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&rst_cfg);
    gpio_set_level(4, 0);
    vTaskDelay(pdMS_TO_TICKS(250));
    gpio_set_level(4, 1);
    ESP_LOGI(tag, "Pulsed RA4M1 reset on GPIO4");

#if CONFIG_EXAMPLE_HCI_CONSOLE
    hci_console_init();
#endif
}
