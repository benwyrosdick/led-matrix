# LED Matrix Clock

A WiFi clock and weather display for a 64x32 HUB75 RGB LED panel, driven by an ESP32. It has a settings page and updates itself from GitHub releases.

![The time, date, weather icon and temperature on the panel](docs/display.png)

- Time from the internet, with automatic daylight saving
- Current weather, high and low, sunrise and sunset from [Open-Meteo](https://open-meteo.com) (no API key needed)
- NFL, NBA, MLB, and college football, basketball and baseball scores for the teams, conferences and top 25s you follow
- Settings page with a live view of the panel at `http://led-clock.local`
- Updates over WiFi, returning to the previous version if a new one crashes or can't get online

## Hardware

- One of these boards:
  - An original ESP32 board with 4 MB of flash, such as a WROOM-32 DevKit
  - An ESP32-S3 board with a HUB75 connector that identifies itself as `RGB_Matrix_HUB75_S3`, with 16 MB of flash
- A 64x32 HUB75 panel (built for a Waveshare one)
- A 5V supply, 4A or more. The S3 board takes it through its USB-C port marked Power and passes it on to the panel. With an original ESP32, connect the supply to the panel, and don't power the panel from the ESP32.

The S3 board connects to the panel's **input** connector with a HUB75 cable. Its pins are in `src/main.cpp`; other S3 boards may use different ones.

For the original ESP32, wire it to the panel's **input** connector, and join the ESP32 and power supply grounds.

| Panel | GPIO | Panel | GPIO |
|---|---|---|---|
| R1 | 25 | A | 23 |
| G1 | 26 | B | 19 |
| B1 | 27 | C | 5 |
| R2 | 14 | D | 17 (may be labeled TX2) |
| G2 | 12 | CLK | 16 (may be labeled RX2) |
| B2 | 13 | LAT | 4 |
| GND | GND | OE | 15 |

## First install

This needs a USB cable and [PlatformIO](https://platformio.org/install/cli).

1. Copy `src/secrets.example.h` to `src/secrets.h` and enter your WiFi details. The network must be 2.4 GHz.
2. Flash the board, using your repository's name so it knows where to find updates:

   ```
   FW_VERSION=1 GITHUB_REPOSITORY=benwyrosdick/led-matrix pio run -t upload
   ```

   For the S3 board, use `pio run -e clock-s3 -t upload` instead.

The clock saves the WiFi details in its own memory, then installs the latest release. Git ignores `secrets.h`, and released firmware doesn't contain your WiFi details. Don't share firmware you build yourself, because it does.

To change the WiFi details later, edit `secrets.h` and flash again.

## Settings

Open `http://led-clock.local` on the same network. If that name doesn't work, use the clock's IP address, which your router can show you.

You can set the location and time zone, 12 or 24-hour time, temperature unit, which weather details to show, sports, and brightness. Changes save immediately.

On the S3 board, **Sound** plays a sound with each scoring animation. You can limit it to your own teams, keep it quiet from 10 PM to 7 AM, set the volume, and test each sound.

### The wheel

The S3 board has a wheel on its edge:

| Wheel | On the clock or games | In the menu |
|---|---|---|
| Roll up or down | Brightness, or the night level while it's dimmed for the night | Move through the menu, or change a number |
| Press | In sports mode, keep the clock up. Press again to go back to the games. | Switch a setting, or start and finish changing a number |
| Press twice | Turn the screen off | |
| Hold | Open the menu | Close the menu |

Each press shows `CLOCK` or `SPORTS` for a moment, or `NO GAMES` if there are none to show. The clock stays up until you press again or the next day's games start, around 3 or 4 AM Central. Until then there are no scoring animations or sounds. With the screen off, sounds are off too, and any roll or press turns it back on. The menu closes by itself after 20 seconds, and also shows the address of the settings page.

**Dim after sunset** lowers the brightness from sunset to sunrise at your location. Set **Night brightness** as a percentage of the normal brightness.

There is no password, so anyone on your network can change these settings.

## Sports mode

Set **Mode** to **Sports scores** and add what you follow: a team, a conference, a top 25, a playoff, or every NFL, NBA or MLB game. The NFL, the NBA, MLB, college football, men's and women's college basketball, and college baseball are supported.

When there are games that day, the panel takes turns showing them, with live games first:

- **Upcoming:** both teams' logos, names and rankings, with the day, start time and TV network
- **Live football:** score, possession, quarter, time left, and down and distance, above a field showing where the ball is and which way the offense is going. The yellow mark on the field is the line to gain.
- **Live basketball:** a team on each side with its score, name and fouls this period (`FLS`), and the game clock, period and TV network in the middle. `BONUS` appears above the fouls of the team that shoots free throws because of the other team's fouls. In men's games it means one-and-one, and `BONUS+` means two shots. In women's and NBA games, `BONUS` means two shots.
- **Live baseball:** score, runners on base, inning, balls and strikes, outs, batter and TV network. The arrow points up for the top of the inning and down for the bottom. Some college games have no count, so they show only the score and inning.
- **Final:** the score, with the losing team dimmed. Baseball also shows runs, hits and errors, and the number of innings if it wasn't nine.

Touchdowns, extra points, two-point conversions, field goals, home runs and grand slams in the games you follow play a short animation, then the panel shows that game. It interrupts whatever is on the panel, whichever team scored.

Basketball free throws, two-pointers and three-pointers have shorter animations. Baskets are frequent, so they never interrupt another game. They wait up to 2 minutes for their own game's turn, and only the newest three play.

Turn on **Stay on live games** to show only the games being played. If there are several, they take turns. At halftime or during a delay, with no other game being played, the clock and other games come back.

Scores update about every 30 seconds during games and every 5 minutes otherwise. Large scoreboards, such as the football top 25 on a Saturday, can take longer. On days without games, the panel shows the clock.

Fouls are counted from each game's play-by-play, up to four games per update, so they can trail the score. The basket animations use the same data, and so do home runs, which are looked up after a team scores. College baseball games without a play-by-play have no home run animations. There is no possession arrow, because the feed doesn't include it.

ESPN covers every college baseball game in the biggest conferences, but only some of the other schools' games.

Scores come from ESPN's public feed, which is unofficial and could change without notice.

## Updates

Pushing a firmware change to `main` makes [GitHub Actions](.github/workflows/release.yml) build it for both boards and publish the next version. Each clock installs only the file for its own board. The clock checks for a new version at startup and about every 15 minutes, or when you press **Check for updates** on the settings page.

- The repository must be public, because the clock downloads releases without logging in.
- Anyone who can push to `main` can change what runs on your clock.
- After an update, leave the clock powered for a minute. Until it has reached GitHub once, a restart counts as a failed update.

## Development

```
pio run -t upload          # build and flash over USB (add -e clock-s3 for the S3 board)
pio device monitor         # view the log
```

Without `FW_VERSION`, this makes a development build, which never updates itself. Use the first install command to turn updates back on.

### Simulator

Try changes on your computer before they reach the clock:

```
pio pkg install                      # once, to download the libraries
python3 tools/simulator/serve.py     # then open http://localhost:8032
```

This runs the clock's own drawing, scoreboard and settings code behind the real settings page. Extra controls let you show example games for every situation, play the scoring animations, choose the weather, and change the date and time. It shows the panel's brightness as a number, since the picture doesn't get dimmer. Setting a past date replays that day's real scores. The **Wheel** buttons work like the wheel on the S3 board. Your browser plays the scoring sounds, made by the same code as on the S3 board. It needs Python 3 and `g++`.

It doesn't simulate the ESP32 itself, so WiFi, updates, memory limits, the speaker and the panel's wiring and colors still need checking on the clock.

| Path | Contents |
|---|---|
| `src/main.cpp` | WiFi, downloads, updates, web server and the panel |
| `src/face.h` | Everything that decides what the panel shows |
| `src/controls.h` | What the wheel does, and its menu |
| `src/wheel.h` | Reads the wheel on the S3 board |
| `src/sound.h` | The speaker on the S3 board |
| `src/effects.h` | The scoring sounds |
| `src/settings.h` | The settings, and how they are saved and checked |
| `web/index.html` | The settings page |
| `src/sports.h` | Reads the scoreboards and describes each game |
| `src/logos.bin` | Small team logos, generated by `tools/make_logos.py`. Run it after `make_teams.py`. The logos belong to their schools. |
| `web/teams.json` | Teams and conferences, generated by `tools/make_teams.py`. Run it each season, since teams change conference. |
| `web/timezones.json` | Time zone rules, generated by `tools/make_timezones.py` |
| `tools/simulator/` | The simulator |
| `site/` | The website, plain files with no build step. Its recordings come from `tools/make_site.py`. Run `python3 -m http.server -d site` to see it. |
| `wrangler.jsonc` | Tells Cloudflare to host `site/` at [led-clock.benwyrosdick.com](https://led-clock.benwyrosdick.com). Run `npx wrangler deploy` to publish it. |
| `extras/panel_test.cpp` | Test pattern for checking the panel's wiring |

To add a setting, add it to `src/settings.h` and add a control with a matching `data-key` to `web/index.html`.

## Troubleshooting

- **Flicker around text or edges:** the panel may need the other clock edge. Change `cfg.clkphase` in `src/main.cpp`.
- **Green and blue swapped:** panels differ in their color order. The code is set up for one that reverses green and blue when wired as in the table. If yours doesn't, swap the G and B numbers in `pins` in `src/main.cpp`.
- **Colors or rows in the wrong place:** check the wiring with `extras/panel_test.cpp`. Swap it in for `src/main.cpp` temporarily.
- **The board won't start or flash:** disconnect G2 (GPIO 12) and try again. The panel can hold that pin at the wrong level during startup.
- **Permission denied on the USB port (Linux):** add yourself to the group that owns it, usually `dialout` or `uucp`, then log out and back in.

## License

[MIT](LICENSE). Team names and logos aren't covered, and belong to their teams and schools.
