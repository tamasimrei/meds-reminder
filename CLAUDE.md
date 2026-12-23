# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## What this is

A single-file ESP-IDF firmware (`main/main.c`) for an ESP32-C3 that reminds you to take morning meds: an external reminder LED (GPIO4), the board's onboard status LED (GPIO8, active-low; shows Wi-Fi/NTP state), and one button (GPIO5, internal pull-up). The behavior table and wiring are in the header comment of `main/main.c`, and again in `README.md` ("What the LEDs mean", "How it behaves", and a Settings table that repeats the `#define` defaults). When behavior or defaults change, update both.

It's MIT licensed (`LICENSE`), with a "not a medical device" disclaimer in the README and the `main.c` header. Keep both if those files are restructured.

## Build / flash

The toolchain is ESP-IDF v6.0.2 (installed at `~/.espressif/v6.0.2/esp-idf`, per `.vscode/settings.json`). Activate the environment first with `. ~/.espressif/tools/activate_idf_v6.0.2.sh` (the install is EIM-managed; `esp-idf/export.sh` fails looking for a missing python_env), then:

```sh
idf.py build
idf.py -p <PORT> flash monitor   # Ctrl+] exits the monitor
```

`set-target` isn't needed: `sdkconfig.defaults` pins the target (esp32c3) and 4 MB flash and holds the Wi-Fi placeholders. `sdkconfig` and `build/` are generated. Defaults only seed a new `sdkconfig`, so changing them means editing the existing `sdkconfig` too. VS Code IntelliSense reads `build/compile_commands.json` via the local, git-ignored `.vscode/c_cpp_properties.json`. The build writes `build/meds-reminder.bin` (and `.elf`). There is no test suite and no linter configured.

The code is meant to build on ESP-IDF v5.1 or newer, not just v6.0.2 (the README says builds were checked on v5.5 and v6.0.2), so avoid APIs that exist only in v6.

The top-level `CMakeLists.txt` sets `KCONFIG_REPORT_VERBOSITY=quiet` (unless already set) to hide ESP-IDF's own Kconfig NOTEs. Build steps outside the CMake process get it through `RULE_LAUNCH_CUSTOM`: `ldgen`, which rereads `build/config.env`, and the bootloader subproject. Run with `KCONFIG_REPORT_VERBOSITY=default` to see the notes again.

## Architecture

Everything runs in a polling loop in `app_main` (10 ms tick), with no extra tasks. Never block in the loop; LED patterns are derived from `millis()` (e.g. the "taken" flashes key off `s_ack_started`). The only cross-task state is `s_wifi_connected` (written by the Wi-Fi event handler) and `s_ntp_synced` (written by the SNTP sync callback).

- **State**: `time_t s_last_taken` and `s_prev_taken` (the dose before it), persisted in NVS (namespace `meds`, keys `last_taken`/`prev_taken`) and reloaded at boot. `prev_taken` exists so a reset can restore the earlier dose and keep overdue detection working.
- **Button**: `button_event()` returns `BUTTON_SHORT` on release before `LONG_PRESS_MS` ("taken"), or `BUTTON_LONG` once while still held at `LONG_PRESS_MS` (`reset_taken`: one step of undo, the release is then ignored). LED feedback is an `ack_pattern_t` (`ACK_TAKEN`, `ACK_RESET`) played by `show_reminder_led`.
- **Pure decision logic** sits between the `// --- logic begin ---` and `// --- logic end ---` markers: `meds_day_time`, `taken_today`, `choose_mode`. It depends only on `s_last_taken`, `now`, and the libc `TZ`, with no ESP-IDF calls. Keep it that way so it stays separable from the hardware code.
- **"Meds day"**: a day runs from `DAY_START_HOUR` (03:00) to 03:00 the next day, not midnight to midnight. `taken_today` compares against the start of the current meds day. `mktime` with `tm_isdst = -1` handles DST and day underflow.
- **Clock handling**: the time comes only from SNTP over Wi-Fi (`esp_netif_sntp`, started on `IP_EVENT_STA_GOT_IP`). `clock_is_set()` treats any epoch before 1700000000 as unset (LED_NO_CLOCK mode). The RTC keeps the time across software, USB and flashing resets (not power-on or the RST button), so the clock can already be set at boot, before Wi-Fi connects. That's why the status LED uses `s_ntp_synced`, set by the SNTP `sync_cb`, and not `clock_is_set()`. A button press before the clock is set is buffered (`press_pending`) and recorded later, backdated using `esp_timer`'s monotonic millis. The `ACK_TAKEN` feedback plays right away, even while the press is pending, and a long press while one is pending cancels it instead of calling `reset_taken`.
- `record_taken` ignores repeat presses within the same meds day, so the first press's time is the one kept.

## Configuration

Most settings are `#define`s in the `Settings` block at the top of `main/main.c` (POSIX `TZ_INFO` string, reminder time, overdue threshold, pins).

Wi-Fi credentials are Kconfig options defined in `main/Kconfig.projbuild` (`CONFIG_MEDS_WIFI_SSID`, `CONFIG_MEDS_WIFI_PASSWORD`). Set them with `idf.py menuconfig` → "Meds reminder". Real values belong only in the git-ignored `sdkconfig`, never in `main.c` or `sdkconfig.defaults`, which holds placeholders (`your-wifi`/`your-password`) that seed a fresh `sdkconfig`. A `_Static_assert` fails the build if the SSID is empty.
