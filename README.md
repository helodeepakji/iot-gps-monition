# Bike GPS Navigator (ESP32-C3 + NEO-6M + round GC9A01)

Turn-by-turn navigation on a 1.28" round display. You pick the destination on your
phone; the phone works out the route and a street map along it and sends both to
the device over Wi-Fi. The device then navigates **on its own**: your phone can
stay in your pocket with the screen off. The route is saved in flash, so it
survives power cuts.

![Round display screens](docs/screens.png)

## Hardware

| Part | Pin on ESP32-C3 Super Mini |
|---|---|
| NEO-6M V2 **TX** | GPIO **5** (ESP RX) |
| NEO-6M V2 **RX** | GPIO **6** (ESP TX) |
| NEO-6M VCC / GND | 3V3 (or 5V) / GND |
| GC9A01 SCL (SCK) | GPIO 0 |
| GC9A01 SDA (MOSI) | GPIO 1 |
| GC9A01 DC | GPIO 2 |
| GC9A01 CS | GPIO 3 |
| GC9A01 RST | GPIO 4 |
| GC9A01 VCC / GND / BL | 3V3 / GND / 3V3 |
| Button | on-board **BOOT** button (GPIO 9), nothing to wire |
| Battery % (optional) | battery + → 100 kΩ → GPIO 4 → 100 kΩ → GND, and move display RST to GPIO 10 (see `config.h`) |
| Battery | charger module (e.g. TP4056) OUT+ → 5V pin, OUT- → GND |

The firmware switches the GPS to 38400 baud / 5 Hz updates and the "automotive"
motion model at every start-up (falls back to 9600 baud / 1 Hz if that fails).

## Build & flash

```bash
pio run -t upload        # PlatformIO (VS Code or CLI)
pio device monitor       # optional: logs at 115200
```

`tools/embed_web.py` runs before every build and packs `web/index.html` and
`web/setup.html` (gzipped) into `include/web_assets.h`, so edit the HTML files,
not the header. The `huge_app.csv` partition table is required: the firmware is
about 1.4 MB and the route is stored in the 896 KB LittleFS partition.

## First ride: connecting your phone

The device needs no home Wi-Fi and no hotspot. Away from saved networks it makes its
own Wi-Fi, the **direct link**. The phone joins it and keeps using **mobile data** for
maps and routes, because the device's DHCP does not announce a gateway.

1. Power on. The screen shows **1. Connect phone** with a QR code. Scan it with the
   phone camera to join `BikeGPS-XXXX` (the password is on the screen).
2. If iPhone says the network has no internet, choose to keep using the Wi-Fi. Leave
   **Mobile Data** on and allow it for Safari.
3. The screen changes to **2. Open the page**. Scan that code. Safari warns once about the
   device's own certificate: *Show Details → visit this website*. Then allow location.

The address is always `https://192.168.4.1/`, so it can be bookmarked.

### iPhone: connect by itself, like CarPlay

1. *Settings → Wi-Fi → BikeGPS-XXXX*: **Auto-Join** on.
2. *Shortcuts → Automation → + → Wi-Fi*, choose `BikeGPS-XXXX`, **Run Immediately**, and add
   the action **Open URLs** with `https://192.168.4.1/?gps=1`.
3. On the page, *Phone link* → **Always use the direct link**, so the device does not look
   for home Wi-Fi first.

Power on the bike, unlock the phone, and the page opens. iOS decides when it joins a network
without internet; at home it may prefer the home Wi-Fi.

Limits: a web page reads the phone's GPS only while it is open with the screen on. To lock the
phone, use a working GPS module or the Overland app (see *With the screen off* below). Safari has no Web Bluetooth, so the link is
Wi-Fi only. The device has no internet on the direct link, so short `maps.app.goo.gl` links
are searched by name, or paste the coordinates instead.

### Saved Wi-Fi or a phone hotspot (optional)

Add networks on the phone page, or hold the button for 6 seconds for the setup page. The
device tries saved networks first (it remembers 3) and starts the direct link when none is
there. While no phone is on the direct link it looks for saved networks every 30 seconds.
This is the way to use Android phones that do not use mobile data next to such a Wi-Fi.
On an iPhone hotspot turn on *Maximize Compatibility* (2.4 GHz).

## Navigating

On the phone page, choose the destination in any of these ways:

- **Search** a place. Suggestions appear while you type; results come from two
  free services together (Nominatim + Photon) and are shown as numbered pins on the map.
- **Paste from Google Maps** when a place is missing from OpenStreetMap: in the
  Google Maps app open the place, tap *Share → Copy link*, and paste it in the
  search box (or tap *Find in Google Maps ↗* first). Short `maps.app.goo.gl` links
  are expanded by the device itself, so it needs internet through the hotspot.
  Copied coordinates (`28.6129, 77.2295` or `28°36'46"N 77°13'46"E`) work too.
- **Pick on map**: drag the map under the red pin and tap *Navigate here*
  (long-press on the map also works).
- Tap a **recent place**.

The phone map has four styles: Google, Satellite, OSM and Dark. None of them
needs an API key (Leaflet loads the map tiles directly). If a style is blocked on
your network, the page shows OSM instead.

The phone then:

1. gets a route from OSRM (Motorbike = car profile, or Bicycle),
2. downloads the map around the route from OpenStreetMap (Overpass): streets, rivers,
   parks, lakes and (for routes under 12 km) buildings,
3. simplifies everything to fit the device memory and uploads it (a few KB to ~100 KB).

The phone needs mobile data for this step only. If you go off route and the page
is open, it plans a new route and sends it automatically (at most every 20 s).

### Round display screens (short-press the BOOT button to switch)

| Screen | Shows |
|---|---|
| **Map** | Heading-up moving map, street lines, route ahead (blue), travelled part (grey), next turn arrow + distance + street name, speed, distance left, arrival time. Zoom follows speed and zooms in before turns. |
| **Overview** | Whole route north-up, start, destination and your position. |
| **Dash** | Speed gauge, clock, trip distance, moving time, average, max, altitude, satellites. |
| **QR** | Address of the phone app (or the setup hotspot details). |

The **Map** screen looks like a phone navigation app: GPS status row, green turn
banner (arrow, distance, street), dark map with streets, buildings, green parks and
blue water, glowing blue route, speed badge, and a "12 min · 1.8 km · 14:32" bar
with the battery level under it. If the device is short of memory, parks and
buildings are skipped and the route still loads.

**Map themes** (phone page → *Round display*): Auto (Day in daylight, Night after
dark, by the GPS clock), Night, Day, Navy, AMOLED (pure black) and Contrast (for
bright sun). The choice is saved on the device.

Button: **short press** = next screen, **hold 1 s** = zoom (Auto, 80 m, 150 m,
300 m, 600 m, 1.2 km), **hold 6 s** = Wi-Fi setup hotspot. The two dots on the
side show GPS (green fix / amber searching / red no data) and Wi-Fi (green
connected, ring = phone app open).

## GPS module not working?

Open the phone page → *Position*, or type `GPS?` in the serial monitor (115200).
`GPSRAW` shows the raw module output.

| Message | Meaning | Check |
|---|---|---|
| sends nothing | no bytes on GPIO 5 | VCC, GND, GPS **TX** → GPIO **5** (not swapped with RX) |
| data unreadable | bytes, but no valid sentence | common GND, loose TX wire; other baud rates are tried automatically |
| no satellites | module and wiring are fine | antenna plug, ceramic side up, open sky, several minutes |

### Use the phone's GPS instead (live)

The phone finds its position (GPS, helped by the mobile network) and sends it to the
device about once a second over the hotspot, so navigation works even with no GPS module
connected.

**The device switches between module and phone by itself:**

| Situation | Used |
|---|---|
| Module has a good signal | GPS module |
| Module has no fix, or is unplugged | phone, at once |
| Module is weak (HDOP over 5) and the phone is clearly more accurate | phone, after 5 s |
| Module signal is good again (HDOP 3 or less) | GPS module, after 5 s |
| Phone page closed or phone out of reach | GPS module, after 6 s |

The round display shows *Using phone GPS* or *Using GPS module* at every change.
The phone can take over only while its secure page is open (or GPSLogger is running).

1. Phone page → *Position* → **Use phone GPS** → **Open the secure page**.
2. The browser warns once, because the device made its own certificate. Chrome:
   *Advanced → Proceed*. iPhone: *Show Details → visit this website*.
3. Tap **Allow** for location. The top bar shows `Phone GPS · ±6 m`.
4. Choose the destination on that page and leave it open with the screen on.

Bookmark the `https://` address: next time the phone GPS starts by itself. If the hotspot
gives the device a new address, the warning appears once more.

Positions worse than ±100 m (cell tower only) set the start point for planning a route,
but are not used for turn-by-turn. *I am here…* sets a start position by hand.

**With the screen off** a web page cannot read the GPS, so an app has to send the position.

*iPhone:* install the free [Overland GPS Tracker](https://apps.apple.com/app/id1292426766).

1. Allow location *Always*, with *Precise Location* on.
2. On the phone page, *Position* → *iPhone: use it with the screen off* → **Connect Overland to
   the device** (or enter `http://192.168.4.1:8080/` as the server in Overland).
3. In Overland turn tracking on and tap *Send Now*. Allow *local network* if iPhone asks.

The device answers the first position with the app's settings (every second, full accuracy,
newest position only), so nothing else has to be set. The phone page says *Overland is sending
positions* when it works. Do not swipe the app away, and turn tracking off after the ride to
save battery. Choosing a destination and planning a new route after a wrong turn still need
the page open: with the phone locked the device says *Off route* and keeps the old route.

*Android:* install *GPSLogger* (by mendhak) and set *Log to custom URL* (GET) to:

```
http://<device address>/api/gps?lat=%LAT&lon=%LON&spd=%SPD&dir=%DIR&acc=%ACC&alt=%ALT&ts=%TIMESTAMP
```

with a logging interval of 1 s and *Keep GPS on between fixes*. The phone page has
this URL ready to copy.

## How it fits together

```
 phone browser (served by the device)          ESP32-C3
 ┌─────────────────────────────────┐   HTTP   ┌───────────────────────────────┐
 │ web/index.html                  │ ───────▶ │ net.cpp  WebServer + API      │
 │  search  (Nominatim)            │  route   │ app.cpp  state, trip, trail   │
 │  route   (OSRM)                 │  package │ nav.cpp  route parser, snap,  │
 │  streets (Overpass)             │ ◀─────── │          next turn, off-route │
 │  encode -> BGR1 text package    │  status  │ gps.cpp  NEO-6M 5 Hz          │
 └─────────────────────────────────┘          │ ui.cpp   LovyanGFX screens    │
                                              └───────────────────────────────┘
```

**Route package (BGR1)** – plain text, projected to metres around an origin so the
device never does map maths in degrees:

```
BGR1
I <id>
O <lat0> <lon0>                 projection origin
D <lat> <lon> <name>            destination
M <metres> <seconds> <profile>
P <n>          then n lines:  x y              (route, metres)
S <n>          then n lines:  pt angle kind exit name
W <ways> <pts> then one line per street: class x y x y ...
E
```

Limits (`src/config.h` and `LIMITS` in `web/index.html`, keep them equal):
1500 route points, 200 turns, 4500 street points, 1200 streets.

### HTTP API

Also available on `https://` (`src/tls_proxy.cpp`, BearSSL in `lib/bearssl`).

| Method | Path | Purpose |
|---|---|---|
| GET | `/api/status` | GPS, navigation, trip, Wi-Fi as JSON |
| POST | `/api/route` | multipart upload of a BGR1 package |
| GET | `/api/route` | the stored package |
| POST | `/api/route/part` | the same package in pieces (`off`, `last=1`), used by the https page |
| POST | `/api/route/clear` | end navigation |
| GET | `/api/trail` | breadcrumb trail `[[lat,lng],...]` |
| POST | `/api/cmd` | `view=0..3`, `zoom=0..5`, `tz=<minutes>`, `tripreset=1` |
| GET/POST | `/api/gps` | phone position: `lat`, `lon`, `spd` (m/s), `dir`, `acc` (m), `alt`, `ts` (unix s); `src=map` = start position only |
| POST | `:8080/` | positions from the Overland app as GeoJSON (`src/overland.cpp`) |
| GET/POST | `/api/wifi` | list saved networks / add one (`ssid`, `pass`) |
| POST | `/api/wifi/forget` | `ssid=...` or `all=1` |
| GET | `/api/scan` | nearby networks (setup page) |

USB serial (115200) still prints `[DATA] {...}` every second and accepts `IP?`,
`WIFI:ssid,pass`, `WIFI:FORGET`, `SETUP`, `CLEAR`, `GPS?`, `GPSRAW`, so the old USB dashboard
(`tools/usb-dashboard.html`) keeps working.

## Tests (on a PC, no hardware)

```bash
pio run                      # once, downloads LovyanGFX
npm i jsdom                  # optional, for the phone-app test
bash test/host/run_tests.sh
```

- `encode_test.js` – route encoder: simplification, turn angles, ASCII names, size limits
- `webapp_test.js` – phone page in jsdom: search → route → streets → upload → auto re-route
- `test_gps.cpp` – module diagnosis, baud search and automatic module/phone switching against a simulated module
- `test_overland.cpp` – background GPS receiver: real requests over sockets, app settings, 1000-point backlog, bad data
- `test_nav.cpp` – device parser and navigator: next turn, distance left, off-route, arrival, bad files
- `https_test.py` – real Chrome against the device's HTTPS code: certificate warning, live phone GPS, route upload, re-route (needs `playwright`, `google-chrome`, `libmbedtls-dev`)
- `preview.cpp` – renders every screen with the real UI code to `/tmp/preview_*.ppm`

## Notes and limits

- Street names are shown in ASCII; names written only in other scripts fall back
  to the road number or are left out (the display font has Latin letters only).
- Routing and street data come from public OpenStreetMap services
  (routing.openstreetmap.de, router.project-osrm.org, overpass-api.de). They are
  free but rate-limited; for a commercial product, host your own OSRM/Overpass or
  use a paid provider and change the URLs in `web/index.html`.
- The same page is served on `http://` and `https://`. Only the https one can read the
  phone's GPS. It uses about 23 KB of RAM while open, so it sends a lighter street map.
- No battery percentage: every ADC-capable pin of the C3 (GPIO 0-4) is already
  used by the display.
- Many C3 Super Mini boards have weak Wi-Fi; the firmware limits TX power to
  8.5 dBm, which is the usual fix (`WIFI_TX_POWER` in `src/config.h`).
