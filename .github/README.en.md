# BMO: a desktop voice assistant

[Русский](https://github.com/MABc92/bmo-firmware/blob/main/.github/README.md) | **English**

A home assistant shaped like the BMO game console. It listens, answers out loud, shows an animated face, runs timers and alarms, sends Telegram messages and plays games. BMO speaks Russian, uses free services and needs no server of its own.

## Features

- **Conversation:** say "Hi ESP" or press a button; BMO recognizes speech and answers by voice, then keeps listening.
- **Instant answers without a language model:** time and date, calculator, timers, reminders, alarms, volume.
- **Online:** weather, Google Calendar and notes, messages through your own Telegram bot.
- **Screen:** animated face, subtitles, night clock.
- **Button menu:** contacts and an on-screen keyboard, alarms, stopwatch, Wi-Fi, brightness, volume, board status.
- **Menu language:** Russian or English, switched in System → Lang ("Система → Язык").
- **Games:** a dinosaur runner, a fly shooter, and a tower defense game with six tower types.
- **Keys without rebuilding:** System → Keys ("Система → Ключи") opens a page on your home network, protected by a PIN shown on the screen.
- **Reset:** System → Reset ("Система → Сброс") erases the board's memory: keys, Wi-Fi networks, contacts and high scores.

## Languages

- **Menu:** Russian (default) and English. You can add another language yourself: all menu texts are in one table in `main/bmo_lang.h`, and the steps are at the top of that file. The font covers Latin and Russian letters; other alphabets need a new font.
- **Speech recognition, voice commands and answers:** Russian only for now.
- **Keys page:** Russian and English.

## Hardware

| Part | Used here |
|---|---|
| Board | LCDWIKI ES3N28P: ESP32-S3, 16 MB flash, 8 MB PSRAM |
| Screen | 2.8", 320×240, ILI9341 |
| Audio | ES8311 codec, microphone and speaker |
| Buttons | 7 buttons through a PCF8574 (I2C, address 0x20) |
| Memory card | optional microSD, for the alarm music `alarm.mp3` |

PCF8574 wiring: VCC → 3.3V, GND → GND, SDA → IO16, SCL → IO15. The buttons connect pins P0–P6 to GND.

| Button | Outside the menu | In the menu |
|---|---|---|
| D-pad (P0–P3) | volume and brightness | move |
| Triangle (P4) | hold: mute the microphone | OK |
| Red (P5) | talk, same as BOOT | back |
| Green (P6) | open the menu; hold: mute the microphone | close the menu |

## Our files

Almost all BMO code is in `main/`, in files named `bmo_*`:

| Files | Purpose |
|---|---|
| `bmo_assistant.h`, `bmo_local.h` | conversation, and commands handled without a language model |
| `bmo_tts.h`, `bmo_phrases.h` | voice and prerecorded phrases |
| `bmo_weather.h`, `bmo_google.h`, `bmo_telegram.h` | weather, calendar and notes, messages |
| `bmo_menu.h`, `bmo_lang.h`, `bmo_menu_art.h`, `bmo_buttons.h` | menu, its languages and buttons |
| `bmo_clock.h`, `bmo_alarms.h`, `bmo_boot.h`, `bmo_anim_config.h` | clock, alarms, boot screen, animations |
| `bmo_keys.h`, `bmo_setup_web.h` | key storage and the setup page |
| `bmo_games.h`, `bmo_gfx.h`, `bmo_dino.h`, `bmo_galaga.h`, `bmo_td.h` and related files | games |

In the original project we also changed the application startup (`application.cc`), the `freenove-esp32s3-display-2.8-lcd` board file and the hotspot name (`wifi_board.cc`). The rest is XiaoZhi code.

## Build and flash

You need Windows, ESP-IDF 6.1, Git and Python.

1. Create `main/secrets.h`. Only the time zone line is required, for example:

   ```c
   #pragma once
   #define BMO_TIMEZONE "UTC0"
   ```

   You can put the keys there too, or enter them later in System → Keys.

2. In the ESP-IDF terminal, from the project folder:

   ```powershell
   $env:IDF_TARGET = "esp32s3"
   python scripts/build.py freenove-esp32s3-display-2.8-lcd
   idf.py -p COM4 app-flash
   ```

   Replace `COM4` with your board's port.

`app-flash` updates only the program. The faces and the wake word model are in a separate flash partition and have to be written to a new board separately.

**Never add `secrets.h` to git, send it in a chat or show it in a screenshot.** Its keys end up inside the built firmware, so build without keys for someone else's board.

## Services

| Purpose | Service | Key needed |
|---|---|---|
| Speech recognition | Wit.ai (Meta) | yes |
| Answers | Cloudflare Workers AI (GPT-OSS 120B), 10,000 free units a day | yes: Account ID and token |
| Spare answers | OpenRouter, free models | optional |
| Voice | Google Translate (unofficial) | no |
| Weather | Open-Meteo; location by IP: ipwho.is | no |
| Calendar and notes | your own Google Apps Script | optional |
| Messages | Telegram Bot API | optional |

Voice recordings go to Wit.ai and questions go to Cloudflare or OpenRouter. The voice service is unofficial and may stop working.

## Credits and licenses

| What | Source | License |
|---|---|---|
| Firmware base | [78/xiaozhi-esp32](https://github.com/78/xiaozhi-esp32) | MIT, see `LICENSE` |
| MP3 decoder, `minimp3.h` | [lieff/minimp3](https://github.com/lieff/minimp3) | CC0 |
| Dinosaur sprites | [wayou/t-rex-runner](https://github.com/wayou/t-rex-runner) | BSD-3-Clause, `main/LICENSE_t-rex-runner.txt` |
| Nunito font | [googlefonts/nunito](https://github.com/googlefonts/nunito) | OFL-1.1, `main/LICENSE_Nunito_OFL.txt` |

Libraries downloaded by ESP-IDF have their own licenses. Do not remove the license files.

BMO is a character from the animated series Adventure Time and belongs to its rights holders. This is a personal fan project and is not affiliated with them.

Notes, the 3D-printed enclosure, artwork and game tests are in a separate repository, `bmo-workshop`.
