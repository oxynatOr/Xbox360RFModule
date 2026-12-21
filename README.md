<a id="readme-top"></a>

<h1 align="center">Xbox 360 RF Module <sup>WIP</sup></h1>

<p align="center">
  An ESP32-C3 wired to the RF module of an Xbox 360, so the module runs without the console:<br />
  power button, ring of light and controller sync, powered and controlled by the ESP alone.
</p>

<p align="center">
  <img src="https://img.shields.io/badge/chip-ESP32--C3-3c3c3c?style=for-the-badge" alt="ESP32-C3" />
  <img src="https://img.shields.io/badge/ESP--IDF-v6.1.1-e7352c?style=for-the-badge" alt="ESP-IDF v6.1.1" />
  <a href="LICENSE"><img src="https://img.shields.io/github/license/oxynatOr/Xbox360RFModule.svg?style=for-the-badge" alt="License" /></a>
  <a href="https://github.com/oxynatOr/Xbox360RFModule/issues"><img src="https://img.shields.io/github/issues/oxynatOr/Xbox360RFModule.svg?style=for-the-badge" alt="Issues" /></a>
</p>

<p align="center">
  <img src="doc/revH-RF01.jpeg" alt="Xbox 360 RF module, revision H" width="640" />
</p>

<details>
  <summary>Contents</summary>

- [About](#about)
- [Hardware](#hardware)
- [Wiring the RF module](#wiring-the-rf-module)
- [Building and flashing](#building-and-flashing)
- [Buttons](#buttons)
- [Maintenance mode](#maintenance-mode)
- [Project layout](#project-layout)
- [Roadmap](#roadmap)
- [License and credits](#license-and-credits)

</details>

## About

The RF module of the Xbox 360 carries the power button, the ring of light and the radio for the
wireless controllers. In the console, the motherboard talks to it over two lines, clock and data.
This project replaces the motherboard with an ESP32-C3 soldered to the module's test points, for
builds that use the RF module on its own.

- **Small and low power.** The ESP32-C3 spends its time in deep sleep. The power button (SW1) or an
  external button (SW2) wakes it, it sends one command to the module and goes back to sleep.
- **One button, three actions.** Short press: sync a controller. Long press: turn all controllers off.
  Very long press: maintenance mode. Two WS2812B LEDs show what releasing the button will do.
- **No reflashing over USB after the first time.** Settings and firmware updates go through a
  Wi-Fi maintenance page.

<p align="right">(<a href="#readme-top">back to top</a>)</p>

## Hardware

- ESP32-C3 module or board with at least 2 MB flash
- Xbox 360 RF module (pinout below tested on revision H, shown in the photo)
- Two WS2812B LEDs for feedback
- Optional: an external push button (SW2)

A dedicated PCB (`gerber/`) and an enclosure (`case/`) are planned; until then the ESP32-C3 is wired
to the module by hand.

<p align="right">(<a href="#readme-top">back to top</a>)</p>

## Wiring the RF module

| ESP32-C3 | RF module | Note |
| --- | --- | --- |
| GPIO 07 | TP15 | Clock (from the module) |
| GPIO 06 | TP16 | Data (to the module) |
| GPIO 04 | PIN-9 | SW1, the power button on the module |
| GPIO 05 | | external button SW2 to GND |
| GPIO 03 | | WS2812B data (2 LEDs in a chain) |
| 3V3 | TP18 | |
| GND | TP10 | |

| ESP32-C3 USB | RF module | Note |
| --- | --- | --- |
| D- (GPIO 18) | TP14 | |
| D+ (GPIO 19) | TP13 | |

Notes:

- SW1 and SW2 are active low and use the ESP32-C3's internal pull-ups; no external resistors are
  needed. Both pins can wake the chip from deep sleep.
- The module only accepts a command while it drives its clock line. If it doesn't clock, the firmware
  gives up after a timeout and logs it instead of hanging.
- The WS2812B data line (GPIO 3) is held low while the ESP32-C3 sleeps, so noise can't change the
  standby colour. On a PCB, a 10 kΩ pull-down on DIN and a 330 Ω series resistor in the data line
  are still a good idea.
- The pin numbers are defined in [`src/main/rfmodule.h`](src/main/rfmodule.h) if your board needs
  different ones.

<p align="right">(<a href="#readme-top">back to top</a>)</p>

## Building and flashing

Built with [ESP-IDF](https://docs.espressif.com/projects/esp-idf/) 6.1 (tested with v6.1.1).

```sh
cd src
idf.py build flash monitor
```

The required settings are in `src/sdkconfig.defaults` and are applied when no `sdkconfig` exists yet:
target `esp32c3`, `CONFIG_FREERTOS_HZ=1000` (needed for the RF timing), the OTA partition table,
app rollback and size optimisation. If you already have an `sdkconfig`, delete it once so the defaults
are picked up.

The partition table (`src/partitions.csv`) has two app slots of 960 KB and fits a 2 MB flash. The first
flash must be done over USB with `idf.py flash`; after that, updates can go through the maintenance
page.

Without a local ESP-IDF, the official Docker image works too:

```sh
docker run --rm -v "$PWD/src:/project" -w /project espressif/idf:v6.1.1 idf.py build
```

A VS Code dev container (`src/.devcontainer`) uses the same image.

<p align="right">(<a href="#readme-top">back to top</a>)</p>

## Buttons

After SW1 or SW2 wakes the module, what happens depends on how long the button is held.
The WS2812B LEDs show what releasing the button will do:

| Hold | LEDs | Action |
| --- | --- | --- |
| short | off | Sync controllers |
| ≥ 5 s | orange | Turn all controllers off |
| ≥ 10 s | blue, blinking | Start maintenance mode |

In maintenance mode the LEDs breathe blue; they blink white while the page waits for a confirmation,
and a short press then confirms instead of syncing.

Both hold times can be changed in maintenance mode. On the very first start after power-up, the
module initialises the ring of light, plays the boot animation and goes to sleep.

<p align="right">(<a href="#readme-top">back to top</a>)</p>

## Maintenance mode

Hold a button for 10 s. The LEDs breathe blue and the module opens a Wi-Fi access point:

| | |
| --- | --- |
| Wi-Fi | `XboxRF-Setup` |
| Password | `xbox360rf` |
| Page | http://192.168.4.1 |

Change the Wi-Fi name and password on the page under *Settings → Maintenance mode*; until you do,
the page shows a reminder at the top.

**Confirmation at the module.** Being in the Wi-Fi is not enough to take over the module. Installing
a firmware, switching back to the previous one, a factory reset and changing the Wi-Fi name or
password each need a short press on the module's button: the page asks for it, the LEDs blink white,
and you have 30 s. Only the device that asked can then carry out that one action.

<p align="center">
  <img src="doc/screenshots/control.png" alt="Maintenance page: ring light control" width="760" />
</p>

- **Control:** ring light colours, blinking segments, every RF command; the header always has
  *Sync*, *Controllers off* and *Ring off*.
- **Status:** the commands of this session (failed ones say why) and the live firmware log, which can be
  filtered, copied or saved.
- **Settings:** hold times, idle timeout, mounting orientation of the ring, LED colour and
  brightness in standby, Wi-Fi name and password, factory reset. Stored in NVS, so they survive updates.
- **Update:** drop in `build/360ti-RF-Modul.bin`. The page checks the file before uploading (ESP image,
  chip, project name, size, version) and shows after the restart whether the new version runs. If it
  doesn't start properly, the bootloader goes back to the previous one; *Previous version* switches
  back by hand.

The countdown at the top right shows how long the module stays awake (5 min by default). Its menu has
*Stay awake 5 min longer* and *Go to sleep now*. Maintenance mode also ends when the button is held
for 10 s again; the module then goes back to deep sleep.

<details>
  <summary>More screenshots</summary>

| Status: commands of this session | Status: firmware log |
| --- | --- |
| ![Status page with command history](doc/screenshots/status.png) | ![Status page with the firmware log](doc/screenshots/log.png) |
| **Settings** | **Update** |
| ![Settings page with the Wi-Fi of maintenance mode](doc/screenshots/settings.png) | ![Update page with firmware upload](doc/screenshots/update.png) |

On a phone:

<p align="center">
  <img src="doc/screenshots/mobile.png" alt="Maintenance page on a phone" width="620" />
</p>

</details>

### Working on the page

The page is a single file, `src/web/index.html`, with styles, script and font inlined; the build
compresses it with gzip and embeds it in the firmware. Opened straight from disk (or with `?demo` in
the URL) it runs in a demo mode with made-up values, so the layout can be worked on without a module.

<p align="right">(<a href="#readme-top">back to top</a>)</p>

## Project layout

```
src/
├── main/
│   ├── main.c          wake-up, button press handling, deep sleep
│   ├── rfmodule.c/.h   RF commands bit-banged over clock/data, pin numbers
│   ├── button.c/.h     button driver
│   ├── maint.c/.h      maintenance mode: Wi-Fi AP, HTTP API, OTA
│   ├── settings.c/.h   settings in NVS
│   └── logbuf.c/.h     log lines kept in RAM for the web page
├── components/
│   └── esp_ws28xx-main WS2812B driver (SPI + DMA)
├── web/                maintenance page and its font
├── partitions.csv      two OTA slots for 2 MB flash
└── sdkconfig.defaults
doc/                    photos and screenshots
gerber/                 PCB (to come)
case/                   enclosure (to come)
```

<p align="right">(<a href="#readme-top">back to top</a>)</p>

## Roadmap

- [x] RF commands, sync and controllers off from deep sleep
- [x] Maintenance mode with settings and OTA updates
- [ ] PCB (`gerber/`)
- [ ] Enclosure (`case/`)
- [ ] Testing on more RF module revisions

See the [open issues](https://github.com/oxynatOr/Xbox360RFModule/issues) for proposed features and
known issues.

<p align="right">(<a href="#readme-top">back to top</a>)</p>

## License and credits

Distributed under the Apache License 2.0, see [`LICENSE`](LICENSE).

- [esp_ws28xx](src/components/esp_ws28xx-main), a WS2812B driver for ESP-IDF (MIT)
- [Oxanium](https://github.com/sevmeyer/oxanium) font by the Oxanium Project Authors
  ([SIL Open Font License 1.1](src/web/fonts/OFL-Oxanium.txt))

Xbox and Xbox 360 are trademarks of Microsoft. This project is not affiliated with Microsoft.

### Contributors

<a href="https://github.com/oxynatOr/Xbox360RFModule/graphs/contributors">
  <img src="https://contrib.rocks/image?repo=oxynatOr/Xbox360RFModule" alt="Contributors" />
</a>

<p align="right">(<a href="#readme-top">back to top</a>)</p>
