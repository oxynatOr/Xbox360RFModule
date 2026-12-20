<!-- Improved compatibility of back to top link: See: https://github.com/othneildrew/Best-README-Template/pull/73 -->
<a id="readme-top"></a>
<!--
*** Thanks for checking out the Best-README-Template. If you have a suggestion
*** that would make this better, please fork the repo and create a pull request
*** or simply open an issue with the tag "enhancement".
*** Don't forget to give the project a star!
*** Thanks again! Now go create something AMAZING! :D
-->



<!-- PROJECT SHIELDS -->
<!--
*** I'm using markdown "reference style" links for readability.
*** Reference links are enclosed in brackets [ ] instead of parentheses ( ).
*** See the bottom of this document for the declaration of the reference variables
*** for contributors-url, forks-url, etc. This is an optional, concise syntax you may use.
*** https://www.markdownguide.org/basic-syntax/#reference-style-links
-->
[![Contributors][contributors-shield]][contributors-url]
[![Forks][forks-shield]][forks-url]
[![Stargazers][stars-shield]][stars-url]
[![Issues][issues-shield]][issues-url]
[![project_license][license-shield]][license-url]
<br />
<h1 align="center">Xbox360 RFModule <sup>WIP</sup></h1>

<!-- ABOUT THE PROJECT -->


<p align="right">(<a href="#readme-top">back to top</a>)</p>

### GPIO Pinout

| ESP | RF | Note |
| --- | --- | --- |
| GPIO 03 | | WS2812B data (2 LEDs) |
| GPIO 04 | PIN-5 | SW1 |
| GPIO 05 | | external button SW2 |
| GPIO 06 | TP16 | Data  |
| GPIO 07 | TP15 | Clock |
| 3V3 | TP18 |  |
| GND | TP10 |  |

| USB | RF | Note |
| --- | --- | --- |
| D- | TP14 |  |
| D+ | TP13 |  |



### Installation

Build with ESP-IDF 6.1 (tested with v6.1.1) for the ESP32-C3. The required settings (target `esp32c3`,
`CONFIG_FREERTOS_HZ=1000`, the OTA partition table, rollback) are in `src/sdkconfig.defaults` and are
applied automatically when no `sdkconfig` exists yet. If you already have an `sdkconfig`,
delete it once so the defaults are picked up.

```sh
cd src
idf.py build flash monitor
```

The first flash after switching to the OTA partition table (`src/partitions.csv`, two slots of 960 KB,
fits a 2 MB flash) has to be done over USB with `idf.py flash`. After that, updates can go through the
web page.

### Buttons

After waking the module with SW1 or SW2, what happens depends on how long the button is held.
The WS2812 LEDs show what releasing the button will do:

| Hold | LEDs | Action |
| --- | --- | --- |
| short | off | Sync controllers |
| ≥ 5 s | orange | Turn all controllers off |
| ≥ 10 s | blue, blinking | Start maintenance mode |

Both durations can be changed on the web page.

### Maintenance mode

The module opens a Wi-Fi access point and a web page:

- Wi-Fi: `XboxRF-Setup`, password `xbox360rf` (change both on the page under *Einstellungen → Wartungsmodus*)
- Page: http://192.168.4.1

The page sends RF commands, shows the log, stores the settings in NVS and installs firmware updates
(`build/360ti-RF-Modul.bin`). If a new firmware does not start properly, the bootloader switches back
to the previous one. While maintenance mode runs, the LEDs breathe blue; it goes back to deep sleep
after the idle time set on the page (default 5 min), on *Jetzt schlafen legen*, or when the button is
held for the maintenance duration again.

Opening `src/web/index.html` directly from disk runs the page in a demo mode with made-up values,
handy for working on the layout without hardware.

## Roadmap

See the [open issues](https://github.com/oxynatOr/Xbox360RFModule/issues) for a full list of proposed features (and known issues).

<p align="right">(<a href="#readme-top">back to top</a>)</p>


### Top contributors:

<a href="https://github.com/oxynatOr/Xbox360RFModule/graphs/contributors">
  <img src="https://contrib.rocks/image?repo=oxynatOr/Xbox360RFModule" alt="contrib.rocks image" />
</a>

<!-- LICENSE -->
## License

Distributed under the MIT. See `LICENSE` for more information.

<p align="right">(<a href="#readme-top">back to top</a>)</p>


<!-- MARKDOWN LINKS & IMAGES -->
<!-- https://www.markdownguide.org/basic-syntax/#reference-style-links -->
[wip-shield]: https://img.shields.io/github/contributors/oxynatOr/Xbox360RFModule.svg?style=for-the-badge
[contributors-shield]: https://img.shields.io/github/contributors/oxynatOr/Xbox360RFModule.svg?style=for-the-badge
[contributors-url]: https://github.com/oxynatOr/Xbox360RFModule/graphs/contributors
[forks-shield]: https://img.shields.io/github/forks/oxynatOr/Xbox360RFModule.svg?style=for-the-badge
[forks-url]: https://github.com/oxynatOr/Xbox360RFModule/network/members
[stars-shield]: https://img.shields.io/github/stars/oxynatOr/Xbox360RFModule.svg?style=for-the-badge
[stars-url]: https://github.com/oxynatOr/Xbox360RFModule/stargazers
[issues-shield]: https://img.shields.io/github/issues/oxynatOr/Xbox360RFModule.svg?style=for-the-badge
[issues-url]: https://github.com/oxynatOr/Xbox360RFModule/issues
[license-shield]: https://img.shields.io/github/license/oxynatOr/Xbox360RFModule.svg?style=for-the-badge
[license-url]: https://github.com/oxynatOr/Xbox360RFModule/blob/main/LICENSE
[Next.js]: https://img.shields.io/badge/next.js-000000?style=for-the-badge&logo=nextdotjs&logoColor=white
[Next-url]: https://nextjs.org/
[React.js]: https://img.shields.io/badge/React-20232A?style=for-the-badge&logo=react&logoColor=61DAFB
[React-url]: https://reactjs.org/
[Vue.js]: https://img.shields.io/badge/Vue.js-35495E?style=for-the-badge&logo=vuedotjs&logoColor=4FC08D
[Vue-url]: https://vuejs.org/
[Angular.io]: https://img.shields.io/badge/Angular-DD0031?style=for-the-badge&logo=angular&logoColor=white
[Angular-url]: https://angular.io/
[Svelte.dev]: https://img.shields.io/badge/Svelte-4A4A55?style=for-the-badge&logo=svelte&logoColor=FF3E00
[Svelte-url]: https://svelte.dev/
[Laravel.com]: https://img.shields.io/badge/Laravel-FF2D20?style=for-the-badge&logo=laravel&logoColor=white
[Laravel-url]: https://laravel.com
[Bootstrap.com]: https://img.shields.io/badge/Bootstrap-563D7C?style=for-the-badge&logo=bootstrap&logoColor=white
[Bootstrap-url]: https://getbootstrap.com
[JQuery.com]: https://img.shields.io/badge/jQuery-0769AD?style=for-the-badge&logo=jquery&logoColor=white
[JQuery-url]: https://jquery.com 
