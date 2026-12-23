// Morning meds reminder for ESP32-C3 (native ESP-IDF, v5.1 or newer)
//
// LED off         taken today, or not time yet
// LED on          time to take your meds
// LED flashing    more than 26 hours since the last button press
// Brief blip/2 s  the clock isn't set yet (no Wi-Fi since power-up)
//
// Wiring:  GPIO4 -> 330 ohm resistor -> LED long leg, LED short leg -> GND
//          GPIO5 -> button -> GND  (uses the internal pull-up)

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs.h"
#include "nvs_flash.h"

// ---------- Settings ----------
#define WIFI_SSID "your-wifi"      // the C3 is 2.4 GHz only
#define WIFI_PASS "your-password"
#define TZ_INFO   "PST8PDT,M3.2.0,M11.1.0"  // US Pacific, automatic DST

#define REMIND_HOUR     7   // LED turns on at 7:00 local time
#define REMIND_MINUTE   0
#define DAY_START_HOUR  3   // a press from 3:00 on counts for the new day
#define OVERDUE_SECONDS (26 * 3600)

#define LED_PIN    GPIO_NUM_4
#define BUTTON_PIN GPIO_NUM_5
// ------------------------------

static const char *TAG = "meds";
static nvs_handle_t s_nvs;

// --- logic begin ---
typedef enum { LED_OFF, LED_ON, LED_FLASH, LED_NO_CLOCK } led_mode_t;

static time_t s_last_taken = 0;    // 0 = never recorded

static bool clock_is_set(time_t now) { return now > 1700000000; }

// Local time hour:minute on the current "meds day", which starts at DAY_START_HOUR.
static time_t meds_day_time(time_t now, int hour, int minute)
{
    struct tm t;
    localtime_r(&now, &t);
    if (t.tm_hour < DAY_START_HOUR) t.tm_mday -= 1;
    t.tm_hour = hour;
    t.tm_min = minute;
    t.tm_sec = 0;
    t.tm_isdst = -1;               // let mktime work out DST
    return mktime(&t);
}

static bool taken_today(time_t now)
{
    return s_last_taken >= meds_day_time(now, DAY_START_HOUR, 0);
}

static led_mode_t choose_mode(time_t now)
{
    if (!clock_is_set(now)) return LED_NO_CLOCK;
    if (taken_today(now)) return LED_OFF;
    if (s_last_taken > 0 && now - s_last_taken > OVERDUE_SECONDS) return LED_FLASH;
    if (now >= meds_day_time(now, REMIND_HOUR, REMIND_MINUTE)) return LED_ON;
    return LED_OFF;
}
// --- logic end ---

static int64_t millis(void) { return esp_timer_get_time() / 1000; }

static void record_taken(time_t when)
{
    if (taken_today(when)) return;  // keep the time of the first press
    s_last_taken = when;
    esp_err_t err = nvs_set_i64(s_nvs, "last_taken", (int64_t)when);  // survives power loss
    if (err == ESP_OK) err = nvs_commit(s_nvs);
    if (err != ESP_OK) ESP_LOGE(TAG, "Could not save: %s", esp_err_to_name(err));

    struct tm t;
    char text[32];
    localtime_r(&when, &t);
    strftime(text, sizeof text, "%Y-%m-%d %H:%M:%S", &t);
    ESP_LOGI(TAG, "Taken at %s", text);
}

static void show_led(led_mode_t mode)
{
    int64_t ms = millis();
    bool on = false;
    switch (mode) {
    case LED_OFF:      on = false; break;
    case LED_ON:       on = true; break;
    case LED_FLASH:    on = (ms % 500) < 250; break;
    case LED_NO_CLOCK: on = (ms % 2000) < 50; break;
    }
    gpio_set_level(LED_PIN, on);
}

// True once per press, debounced.
static bool button_pressed(void)
{
    static int stable = 1, last_read = 1;
    static int64_t changed_at = 0;
    int reading = gpio_get_level(BUTTON_PIN);
    if (reading != last_read) {
        last_read = reading;
        changed_at = millis();
    }
    if (reading != stable && millis() - changed_at > 30) {
        stable = reading;
        return stable == 0;
    }
    return false;
}

// Three quick blinks: "got it".
static void acknowledge(void)
{
    for (int i = 0; i < 3; i++) {
        gpio_set_level(LED_PIN, 1);
        vTaskDelay(pdMS_TO_TICKS(60));
        gpio_set_level(LED_PIN, 0);
        vTaskDelay(pdMS_TO_TICKS(60));
    }
}

static void on_network_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        ESP_LOGW(TAG, "Wi-Fi disconnected, retrying");
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ESP_LOGI(TAG, "Wi-Fi connected, syncing the clock");
        esp_netif_sntp_start();    // then resyncs by itself
    }
}

static void start_network(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    sntp.start = false;            // started once we have an IP address
    ESP_ERROR_CHECK(esp_netif_sntp_init(&sntp));

    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_network_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_network_event, NULL));

    wifi_config_t wifi = { .sta = { .ssid = WIFI_SSID, .password = WIFI_PASS } };
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi));
    ESP_ERROR_CHECK(esp_wifi_start());
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    ESP_ERROR_CHECK(nvs_open("meds", NVS_READWRITE, &s_nvs));
    int64_t saved = 0;
    nvs_get_i64(s_nvs, "last_taken", &saved);  // stays 0 on the first run
    s_last_taken = (time_t)saved;

    setenv("TZ", TZ_INFO, 1);
    tzset();

    gpio_config_t led = { .pin_bit_mask = 1ULL << LED_PIN, .mode = GPIO_MODE_OUTPUT };
    ESP_ERROR_CHECK(gpio_config(&led));
    gpio_config_t button = {
        .pin_bit_mask = 1ULL << BUTTON_PIN,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&button));

    start_network();

    bool press_pending = false;    // pressed before the clock was set
    int64_t pending_at = 0;

    while (true) {
        time_t now = time(NULL);

        if (button_pressed()) {
            if (clock_is_set(now)) {
                record_taken(now);
            } else {
                press_pending = true;
                pending_at = millis();
            }
            acknowledge();
        }

        if (press_pending && clock_is_set(now)) {
            record_taken(now - (time_t)((millis() - pending_at) / 1000));
            press_pending = false;
        }

        show_led(choose_mode(now));
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
