// Morning meds reminder for ESP32-C3 (native ESP-IDF, v5.1 or newer)
//
// Copyright (c) 2026 Tom Imrei. MIT License, see LICENSE.
// Not a medical device. Use entirely at your own risk: the author accepts no
// responsibility for missed, late or wrong doses, or any harm from relying on
// it. See "Not a medical device" in README.md.
//
// Reminder LED (external, GPIO4)
//   off             taken today, not time yet, or the clock isn't set
//   on              time to take your meds
//   flashing 1/s    more than 26 hours since the last button press
//   4 flashes 2/s   button press registered ("taken"), then off
//   1 s flicker     button held 8 s: today's "taken" is reset
//
// Status LED (onboard, GPIO8)
//   slow flashing   powered on, no Wi-Fi yet
//   on              Wi-Fi connected, waiting for the time (NTP)
//   off             clock set
//
// Wiring:  GPIO4 -> 330 ohm resistor -> LED long leg, LED short leg -> GND
//          GPIO5 -> button -> GND  (uses the internal pull-up)
//          GPIO8 is the Super Mini's onboard LED (active-low), nothing to wire

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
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
#include "sdkconfig.h"

// ---------- Settings ----------
// Wi-Fi credentials come from sdkconfig (git-ignored): set them with
// `idf.py menuconfig` -> "Meds reminder". The C3 is 2.4 GHz only.
#define WIFI_SSID CONFIG_MEDS_WIFI_SSID
#define WIFI_PASS CONFIG_MEDS_WIFI_PASSWORD
_Static_assert(sizeof(WIFI_SSID) > 1, "Set the Wi-Fi SSID in idf.py menuconfig -> Meds reminder");
#define TZ_INFO   "PST8PDT,M3.2.0,M11.1.0"  // US Pacific, automatic DST

#define REMIND_HOUR     7   // LED turns on at 7:00 local time
#define REMIND_MINUTE   0
#define DAY_START_HOUR  3   // a press from 3:00 on counts for the new day
#define OVERDUE_SECONDS (26 * 3600)
#define LONG_PRESS_MS   8000        // hold the button this long to reset today's "taken"

#define LED_PIN    GPIO_NUM_4
#define BUTTON_PIN GPIO_NUM_5
#define STATUS_LED_PIN      GPIO_NUM_8
#define STATUS_LED_ON_LEVEL 0       // onboard LED is wired to 3.3 V, so low = on
// ------------------------------

static const char *TAG = "meds";
static nvs_handle_t s_nvs;
static volatile bool s_wifi_connected = false;  // set from the event task
static volatile bool s_ntp_synced = false;      // set from the SNTP callback, this boot only
static int64_t s_ack_started = -1;              // millis() of the last "taken" press, -1 = none

// --- logic begin ---
typedef enum { LED_OFF, LED_ON, LED_FLASH, LED_NO_CLOCK } led_mode_t;

static time_t s_last_taken = 0;    // 0 = never recorded
static time_t s_prev_taken = 0;    // the dose before s_last_taken, for reset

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

static void format_time(time_t when, char *text, size_t size)
{
    struct tm t;
    localtime_r(&when, &t);
    strftime(text, size, "%Y-%m-%d %H:%M:%S", &t);
}

// Saves both times so a reset can go back to the previous dose (survives power loss).
static void save_taken(void)
{
    esp_err_t err = nvs_set_i64(s_nvs, "last_taken", (int64_t)s_last_taken);
    if (err == ESP_OK) err = nvs_set_i64(s_nvs, "prev_taken", (int64_t)s_prev_taken);
    if (err == ESP_OK) err = nvs_commit(s_nvs);
    if (err != ESP_OK) ESP_LOGE(TAG, "Could not save: %s", esp_err_to_name(err));
}

static void record_taken(time_t when)
{
    if (taken_today(when)) return;  // keep the time of the first press
    s_prev_taken = s_last_taken;
    s_last_taken = when;
    save_taken();

    char text[32];
    format_time(when, text, sizeof text);
    ESP_LOGI(TAG, "Taken at %s", text);
}

// Undo today's "taken": go back to the dose before it, so overdue flashing still works.
static void reset_taken(time_t now)
{
    if (!clock_is_set(now) || !taken_today(now)) {
        ESP_LOGI(TAG, "Reset: nothing taken today");
        return;
    }
    s_last_taken = s_prev_taken;
    s_prev_taken = 0;               // only one step of undo
    save_taken();
    ESP_LOGI(TAG, "Reset: today's dose cleared");
}

// Feedback patterns on the reminder LED, played without blocking the loop.
typedef struct { int flashes; int period_ms; } ack_pattern_t;
static const ack_pattern_t ACK_TAKEN = { 4, 500 };   // 4 flashes, 2 per second
static const ack_pattern_t ACK_RESET = { 10, 100 };  // 1 s fast flicker
static ack_pattern_t s_ack;

static void acknowledge(ack_pattern_t pattern)
{
    s_ack = pattern;
    s_ack_started = millis();
}

static void show_reminder_led(led_mode_t mode)
{
    int64_t ms = millis();
    bool on = false;
    int64_t since_ack = ms - s_ack_started;
    if (s_ack_started >= 0 && since_ack < (int64_t)s_ack.flashes * s_ack.period_ms) {
        on = (since_ack % s_ack.period_ms) < s_ack.period_ms / 2;
    } else {
        switch (mode) {
        case LED_OFF:      on = false; break;
        case LED_ON:       on = true; break;
        case LED_FLASH:    on = (ms % 1000) < 500; break;   // once a second
        case LED_NO_CLOCK: on = false; break;               // shown on the status LED
        }
    }
    gpio_set_level(LED_PIN, on);
}

// Uses s_ntp_synced, not clock_is_set(): the RTC keeps the time across software,
// USB and flashing resets, so the clock can be set before Wi-Fi is up.
static void show_status_led(void)
{
    bool on;
    if (s_ntp_synced)           on = false;                       // time synced
    else if (s_wifi_connected)  on = true;                        // waiting for NTP
    else                        on = (millis() % 2000) < 1000;    // no Wi-Fi: slow flash
    gpio_set_level(STATUS_LED_PIN, on ? STATUS_LED_ON_LEVEL : !STATUS_LED_ON_LEVEL);
}

typedef enum { BUTTON_NONE, BUTTON_SHORT, BUTTON_LONG } button_event_t;

// Debounced. BUTTON_SHORT on release before LONG_PRESS_MS; BUTTON_LONG once,
// while still held, when LONG_PRESS_MS is reached (the release is then ignored).
static button_event_t button_event(void)
{
    static int stable = 1, last_read = 1;
    static int64_t changed_at = 0, pressed_at = 0;
    static bool long_sent = false;
    int64_t ms = millis();
    int reading = gpio_get_level(BUTTON_PIN);
    if (reading != last_read) {
        last_read = reading;
        changed_at = ms;
    }
    if (reading != stable && ms - changed_at > 30) {
        stable = reading;
        if (stable == 0) {
            pressed_at = ms;
            long_sent = false;
        } else if (!long_sent) {
            return BUTTON_SHORT;
        }
    }
    if (stable == 0 && !long_sent && ms - pressed_at >= LONG_PRESS_MS) {
        long_sent = true;
        return BUTTON_LONG;
    }
    return BUTTON_NONE;
}

static void on_time_synced(struct timeval *tv)
{
    struct tm t;
    char text[32];
    localtime_r(&tv->tv_sec, &t);
    strftime(text, sizeof text, "%Y-%m-%d %H:%M:%S", &t);
    ESP_LOGI(TAG, "Clock synced: %s", text);
    s_ntp_synced = true;
}

static void on_network_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        ESP_LOGW(TAG, "Wi-Fi disconnected, retrying");
        s_wifi_connected = false;
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ESP_LOGI(TAG, "Wi-Fi connected, syncing the clock");
        s_wifi_connected = true;
        esp_netif_sntp_start();    // then resyncs by itself
    }
}

static void start_network(void)
{
    if (strcmp(WIFI_SSID, "your-wifi") == 0) {   // placeholder from sdkconfig.defaults
        ESP_LOGE(TAG, "Wi-Fi SSID is still the placeholder: set it in idf.py menuconfig -> Meds reminder");
    }

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    sntp.start = false;            // started once we have an IP address
    sntp.sync_cb = on_time_synced;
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
    saved = 0;
    nvs_get_i64(s_nvs, "prev_taken", &saved);
    s_prev_taken = (time_t)saved;

    setenv("TZ", TZ_INFO, 1);
    tzset();

    gpio_config_t led = {
        .pin_bit_mask = (1ULL << LED_PIN) | (1ULL << STATUS_LED_PIN),
        .mode = GPIO_MODE_OUTPUT,
    };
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

        button_event_t button = button_event();
        if (button == BUTTON_SHORT) {
            if (clock_is_set(now)) {
                record_taken(now);
            } else {
                press_pending = true;
                pending_at = millis();
            }
            acknowledge(ACK_TAKEN);
        } else if (button == BUTTON_LONG) {
            if (press_pending) {
                press_pending = false;
                ESP_LOGI(TAG, "Reset: cancelled the press waiting for the clock");
            } else {
                reset_taken(now);
            }
            acknowledge(ACK_RESET);
        }

        if (press_pending && clock_is_set(now)) {
            record_taken(now - (time_t)((millis() - pending_at) / 1000));
            press_pending = false;
        }

        show_reminder_led(choose_mode(now));
        show_status_led();
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
