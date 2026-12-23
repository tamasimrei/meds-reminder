# Meds reminder

A small ESP32-C3 unit that turns an LED on every morning until you press a button to say you've taken your meds. It gets the time over Wi-Fi.

It only knows about button presses, not doses. If you're unsure whether you took your meds, check the pill box, not the LED.

## What the LEDs mean

**Reminder LED** (the external one):

| LED | Meaning |
|---|---|
| Off | Taken today, not time yet, or the clock isn't set |
| On | It's past the reminder time (7:00) and the button hasn't been pressed |
| Flashing once a second | More than 26 hours since the last recorded dose (not before the first press ever) |
| 4 flashes, 2 per second, then off | Button press registered |
| Fast flicker for 1 second | Button held for 8 seconds: today's dose is reset |

**Status LED** (the blue one on the board):

| LED | Meaning |
|---|---|
| Slow flashing | Powered on, not connected to Wi-Fi yet |
| On | Connected to Wi-Fi, waiting for the time |
| Off | Time synced over the internet since startup, all good |

## Parts

- ESP32-C3 Super Mini
- LED and a 330 Ω resistor (220 Ω to 1 kΩ is fine)
- Push button
- USB charger (it stays on Wi-Fi, so a battery would drain quickly)

## Wiring

Seen from the front: chip and buttons facing you, USB at the top.

```
                 ┌───[USB]───┐
  button ───── 5 │●         ●│ 5V
               6 │●         ●│ G ────── GND for LED and button
               7 │●         ●│ 3.3
               8 │●         ●│ 4 ────── 330 Ω ── LED long leg
               9 │●         ●│ 3
              10 │●         ●│ 2
              20 │●         ●│ 1
              21 │●         ●│ 0
                 └───────────┘
```

- **LED:** GPIO4 → resistor → long leg; short leg → GND
- **Button:** GPIO5 → button → GND. The internal pull-up is used, so no resistor. On a four-leg button, use two diagonally opposite legs.
- **Status LED:** the board's own blue LED on GPIO8. Nothing to wire.

Avoid GPIO2, 8 and 9 if you change pins: they affect how the C3 boots.

## Settings

**Wi-Fi:** run `idf.py menuconfig`, open **Meds reminder**, and enter your network name and password (2.4 GHz only). They're saved in `sdkconfig`, which git ignores, so they stay out of the code. Until you set them, the placeholders from `sdkconfig.defaults` are used, and the log shows "Wi-Fi SSID is still the placeholder" at startup.

Everything else is at the top of `main/main.c`:

| Setting | Default | Meaning |
|---|---|---|
| `TZ_INFO` | US Pacific | POSIX time zone string, including daylight saving |
| `REMIND_HOUR`, `REMIND_MINUTE` | 7:00 | When the LED turns on |
| `DAY_START_HOUR` | 3 | A press from this hour on counts for the new day |
| `OVERDUE_SECONDS` | 26 hours | When the LED starts flashing |
| `LONG_PRESS_MS` | 8000 | How long to hold the button to reset today's dose |
| `LED_PIN`, `BUTTON_PIN` | GPIO4, GPIO5 | See Wiring |
| `STATUS_LED_PIN`, `STATUS_LED_ON_LEVEL` | GPIO8, 0 | Onboard LED and the level that lights it (0 = active-low) |

If you delete `sdkconfig` or clone the project fresh, set the Wi-Fi details again.

## Build and flash

Needs ESP-IDF v5.1 or newer. Builds have been checked on v5.5 and v6.0.2. The project already targets the ESP32-C3, so `set-target` isn't needed.

```bash
. <your esp-idf folder>/export.sh      # once per terminal (see below for EIM installs)
idf.py menuconfig                      # first time: Meds reminder -> Wi-Fi details
ls /dev/cu.usb*                        # find the port (macOS)
idf.py -p /dev/cu.usbmodemXXXX flash monitor
```

If ESP-IDF was installed with the ESP-IDF Installation Manager (EIM) or the VS Code extension, `export.sh` may fail with "Python virtual environment … not found". Use the activation script instead, for example `. ~/.espressif/tools/activate_idf_v6.0.2.sh`.

Press `Ctrl+]` to leave the monitor. After switching ESP-IDF versions, run `idf.py fullclean` first.

### VS Code IntelliSense

If VS Code shows "#include errors detected. Please update your includePath", point the C/C++ extension at the compile commands that the build writes. Create `.vscode/c_cpp_properties.json`:

```json
{
    "configurations": [
        {
            "name": "ESP-IDF",
            "compileCommands": "${workspaceFolder}/build/compile_commands.json",
            "cStandard": "gnu17"
        }
    ],
    "version": 4
}
```

Then run **Developer: Reload Window** from the Command Palette. If the errors remain, also run **C/C++: Reset IntelliSense Database**.

- `build/compile_commands.json` exists only after a build, so build once after a fresh clone or `idf.py fullclean`.
- You can also add `"compilerPath"` with the full path to `riscv32-esp-elf-gcc`. It's under `~/.espressif/tools/riscv32-esp-elf/`, and the version folder changes with each ESP-IDF release, so update it when you upgrade.
- `.vscode/` is git-ignored, so this file stays on your machine.

## How it behaves

- **Early dose:** a press from 3:00 am on counts for that day, so the LED stays off at 7:00.
- **Late dose:** a press before 3:00 am counts for the previous day.
- **Second press on the same day:** ignored; the first time is kept.
- **Missed dose:** flashes until the button is pressed, including overnight.
- **First use:** with no press recorded yet, the LED comes on at 7:00 but never flashes.
- **Power cut:** the last dose time is saved, but the clock needs Wi-Fi again after a restart. A software reset or a reflash keeps the clock running, so the reminder LED works right away. The status LED still waits for a fresh sync.
- **Press before the clock is set:** remembered, then recorded once the time is known.
- **Pressing the button:** a press counts when you let go of the button.
- **Accidental press:** hold the button for 8 seconds. The LED flickers and today's dose is cleared, so the reminder comes back as if you hadn't pressed. The previous day's dose time is restored, so overdue flashing still works. There's only one step of undo. A long press before the clock is set cancels the press waiting to be recorded.

## Troubleshooting

- **No port listed:** try another USB cable; many only carry power.
- **Can't connect to flash:** hold BOOT, tap RST, release BOOT, then flash again. Tap RST when it finishes.
- **LED never lights:** turn it around.
- **Status LED does the opposite of the table:** your board's LED is active-high. Set `STATUS_LED_ON_LEVEL` to 1.
- **Status LED stays on:** Wi-Fi is connected but the time server can't be reached. Check that the network allows NTP (UDP port 123).
- **"Wi-Fi SSID is still the placeholder" in the log:** the Wi-Fi details were never set. Run `idf.py menuconfig`, then flash again.
- **"Wi-Fi disconnected, retrying" repeats:** check the password in `idf.py menuconfig` → Meds reminder, and that the network is 2.4 GHz. Some Super Mini boards have trouble at full transmit power; if so, add this right after `esp_wifi_start()`:

  ```c
  ESP_ERROR_CHECK(esp_wifi_set_max_tx_power(34));  // 8.5 dBm
  ```

- **"Detected size larger than the one in the image header" warning:** the project is set for 4 MB of flash, which is what Super Mini boards have. If your board has more, change the flash size in `idf.py menuconfig` → Serial flasher config, or in `sdkconfig.defaults`.

## Not a medical device

This is a hobby project, not a medical device. It hasn't been tested, certified or approved for any medical use. It can fail without warning: the power goes out, Wi-Fi or the time server is unreachable, the clock is wrong, a part breaks, someone presses the button by accident, or the code has a bug.

Don't rely on it to take medication correctly or on time. Always follow your doctor's or pharmacist's instructions, and use a pill organizer or another reliable method as your main check.

If you build, use, change or share this design or code, you do so entirely at your own risk. The author accepts no responsibility or liability of any kind for missed, late, doubled or wrong doses, or for any harm, injury, loss or damage that results from using or relying on it.

## License

MIT, see [LICENSE](LICENSE). The software and the hardware design are provided "as is", without warranty of any kind.
