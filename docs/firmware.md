# Firmware

The box spends its life asleep. Once a minute it wakes up, listens to the car for a fraction of a second, and goes back
to sleep if nothing happens. When there is something to say, it looks for its position, sends one report over 4G, checks
whether an update is waiting, and sleeps again. While the car is on it stays awake, and on the road it sends a report every
minute.

- [Build and flash](#build-and-flash)
- [Settings](#settings)
- [Wake cycle](#wake-cycle)
- [When it reports](#when-it-reports)
- [Position and trace](#position-and-trace)
- [Its own battery](#its-own-battery)
- [Autonomy](#autonomy)
- [Guards](#guards)
- [The report](#the-report)
- [Source files](#source-files)
- [Tests and test builds](#tests-and-test-builds)

## Build and flash

You need [PlatformIO](https://platformio.org/). It downloads the rest: the same platform as LilyGO's own examples
(espressif32 6.12.0, Arduino-ESP32 2.0.17) and three libraries, versions pinned in [platformio.ini](../platformio.ini).
The unit tests also need a C++ compiler on your computer.

```
cp include/secrets.example.h include/secrets.h     # then fill it in
pio test -e native                                 # unit tests, on the computer
pio run -e t-a7670g -t upload                      # over USB
pio device monitor                                 # log at 115200 baud
```

Do the [bench checks](hardware.md#checks-on-the-bench) first if the box is new.

## Settings

**`include/secrets.h`** holds what belongs to your installation. Git ignores it.

| | |
|---|---|
| `CELL_APN` | Your operator's APN |
| `WEBHOOK_URL` | Where the reports go: the address of a [Home Assistant webhook](home-assistant.md) |
| `OTA_LTE_URL_PREFIX` | Where the updates come from: a [secret folder on your server](updates.md) |
| `HOME_LAT`, `HOME_LON` | Where the car is parked at home. Take it from a map, or from the points of "GPS trace" once the box has reported from there. Left at 0, the box always says `home` |
| `WIFI_*`, `MQTT_*`, `NTP_SERVER`, `OTA_URL_PREFIX` | Only with the optional Wi-Fi path |

**`include/config.h`** holds the choices: pace of the wakes, thresholds, durations. Each one has a comment. The pins are
in `include/board.h`.

The certificate authorities that the modem accepts are in `include/ca_roots.h`: those of Let's Encrypt. If your server's
certificate comes from another one, put its root there and change `CA_FILE_NAME`: the modem keeps the file it already has
as long as the name stays the same.

## Wake cycle

```mermaid
flowchart TD
    W([Wake up]) --> L["Listen to the CAN bus<br/>0.3 s if it is silent, 3 s at most"]
    L --> B["Read the 18650,<br/>decide whether to charge it"]
    B --> Q{"Something new<br/>to report?"}
    Q -- yes --> G["GPS: a fix, 60 s at most"]
    G --> M["4G: send the report,<br/>look for an update"]
    M --> O{"Car on?"}
    Q -- no --> O
    O -- no --> S["Deep sleep, 1 minute"]
    O -- yes --> A["Stay awake 1 minute:<br/>CAN and GPS, trace of the trip"]
    A --> V{"Moving?"}
    V -- "yes: GPS and 4G stay on" --> L
    V -- no --> H["Deep sleep, 1 second"]
    S --> W
    H --> W
```

Each wake is a fresh start of the program, which does one cycle and sleeps: only on the road do the cycles follow one
another. What must survive is kept in the RTC memory, which stays powered in deep sleep.

**What the bus tells.** Nothing for 300 ms: the car is asleep. Traffic without frame 0x5C3: it is awake (a door, the
ignition, a charge with the car locked). Frame 0x5C3: its high-voltage system is up, the car is ready to drive or
charging, and this frame gives the state of charge. The code calls these three states `asleep`, `awake` and `hv`.

**While the car is on** the box only sleeps for a second between two cycles, just enough to start afresh, GPS included. The
car feeds its charger, and a new cycle starts every minute, or at once when the car is switched off or crosses the home
limit. Not that second, though, while the GPS looks for its first position, 20 minutes in a row at most: after hours
parked it must hear each satellite for half a minute without a break, which takes minutes with a weak signal, and a second
without supply would make it start again. In the first 20 minutes after the car is switched on, the 4G does not go off
either, for the same reason: the GPS shares its supply.

**On the road** it does not sleep at all. The 4G session of the first report stays up, the GPS never stops, and every cycle
sends a report. This lasts until the car is switched off, stands still for 5 minutes (from its first position, if the GPS
was slow to find it), or has been followed for an hour: the box then starts afresh. It also starts afresh after 3 reports in a row that failed although the network was there, or 15
without network.

The trace says whether the car moves: from one point to the next, it must have gone at 10 km/h or more. Under a roof, the
GPS of a car that stands still wanders, at up to 5 km/h in a garage (measured).

**Wi-Fi is off.** With `WIFI_ENABLED` at 1, the box looks for your home network at each wake, sends its reports to your
MQTT broker when it can join it (without a login: the broker must accept that), and uses 4G elsewhere. That path works, but the network is often too weak inside a parked
car, and 4G alone is simpler.

## When it reports

At once:

- the car is switched on or off (or a charge starts or ends with the car unlocked);
- it leaves home, or comes back;
- the previous report could not be sent.

Every minute: the car moves. A little less often where the network is poor and a report takes half a minute to go.

Less urgently:

- the state of charge moved by half a point: every 10 minutes at most while the car is on, charging or standing still;
- the bus woke up or fell asleep without the high-voltage system: 10 minutes at least after the previous report, then an
  hour after four of these in a row. A bus that keeps waking up would otherwise empty the cell;
- nothing for 6 hours: a sign of life, with the position.

Out of coverage, it tries again after 1, 2, 4, then every 6 hours. This back-off does not apply while the car is on, nor
to the end of a trip: if the trip's 4G session cannot carry the report that says the car is parked, a minute later the box
tries with a fresh one.

Each report is an HTTPS POST of 0.7 to 2.5 KB. The modem checks the server's certificate and sends nothing if the check
fails. With the TLS handshake and the look for an update, allow 12 KB on the network. On the road it only looks for an update
every 10 minutes: 0.4 MB an hour. That makes about 20 MB a month for an hour on the road every day (calculated).

## Position and trace

**Home or away.** Home begins within 150 m of the home point, away begins beyond 300 m. At home, the report says "home"
and leaves `lat` and `lon` empty. Its trace still holds the point where the car is: your Home Assistant does learn where
you live.

**A lone fix far away** while the car is parked is more often a GPS error than a theft. The receiver then gets 10 more
seconds, and the last fix decides.

**The trace of a trip** is a list of points kept between two reports and sent with the next one: a point every 30 seconds
at most, once the car has moved by 25 m. Out of coverage it goes on, and holds 48 points. When it is full, every other
point is dropped and the spacing doubles, up to 8 minutes, so a long drive without network still leaves a line on the map.

**The clock** is set from the GPS.

**One gap:** the box notices the departure at its next wake, up to a minute later, and the GPS then has to find its
position: within a minute after a short stop, several minutes after hours parked. The beginning of a trip is missing. The [trips card](home-assistant.md#trips-card) draws its probable way, dotted.

## Its own battery

The ESP32 and the modem always run on the 18650. The car only charges it, and only when the firmware says so:

- **When:** while the high-voltage system is up. The car's converter then feeds its 12 V network, and the box takes
  nothing from the 12 V battery.
- **How far:** up to 4.00 V, about 80 %, and again only below 3.90 V, about 70 %. The board's charger would go to 100 %,
  and a full cell in a hot car ages quickly. The voltage is read with the charge cut for a second.
- **Temperature:** a lithium cell must not be charged below 0 °C, nor above 45 °C. The code has a guard for both, but no
  frame giving the cabin's temperature has been found yet, so **this guard does nothing**. The charge only depends on the
  car being on.

**Rescue charge.** An empty cell is a dead end. The 5 V converter is off by default and only a running ESP32 can switch
it on, so an empty box stays dead even when the car starts, until someone plugs a USB cable. So, if the cell falls below
3.50 V with the car parked, the box charges from the car's 12 V: up to 3.80 V or for 2 hours, at least 3 days apart. It
starts between 11:00 and 14:00 UTC, when it is warmest, or at any time if the clock was never set. If you do not live in
Europe, change `RESCUE_FROM_HOUR_UTC` and `RESCUE_TO_HOUR_UTC`. One such charge takes about 0.45 Ah from the 12 V battery and
gives the box some 27 days.

This charge has never been needed yet, so it has never been seen working in the car. To know in advance, each report sent
with the car asleep first switches the charge on for 3 seconds and gives the rise of the cell's voltage (`chg_test_mv`):
some tens of millivolts mean that the 12 V is there.

## Autonomy

Car parked and never started, from the ceiling (4.00 V) down to 3.45 V, where the box stops using its radios. These are
**calculated** figures, for a 3400 mAh cell:

| Wakes | A report every 6 h | |
|---|---|---|
| every minute | about 45 days (27 to 69) | the default |
| every 2 minutes | about 64 days (38 to 97) | `SLEEP_ASLEEP_S` |

Without the top-ups of the modem's supply ([Switching the modem on](#switching-the-modem-on)), it was about 55 and
72 days.

| What it costs | | Where the figure comes from |
|---|---|---|
| A silent wake | 0.012 mAh | half a second awake, measured |
| The top-up at each wake | 0.005 mAh (0.004 to 0.006) | 0.3 s more at full speed, calculated |
| A report, GPS then 4G | 2.7 mAh (1.8 to 3.5) | the cell's voltage over a night of reports |
| Deep sleep | 0.2 mA | the board's documentation, not measured |
| Self-discharge | 2.3 mAh a day | usual for a lithium cell |

Below 3.45 V the box wakes up every 10 minutes and only listens. It uses GPS and 4G again once the car has charged it
for half an hour. Below 3.30 V it only listens, until the car or the rescue charge has fed it.

## Guards

The box is out of reach once in the car, so a fault must never leave it dead:

- **A cycle has 390 seconds**, 10 minutes with an update in it. Past that, the modem is shut down properly and the box
  sleeps for half an hour.
- **Three abnormal resets in a row** (crash, watchdog, brown-out) put it to sleep for an hour.
- **Two crashes while following a trip**, or while the GPS has been looking for its first position for over a minute, and
  it gives both up for a day: it then opens a 4G session for each report, every 10 minutes.
- **After a brown-out**, the next start uses neither the modem nor the GPS. A report it cut short as the modem's supply
  went up is tried again a minute later, once: [Switching the modem on](#switching-the-modem-on).
- **The modem's supply starts softly**, because its inrush current can reset the ESP32:
  [docs/modem-soft-start.md](modem-soft-start.md).
- **The modem is always switched off** before its supply is cut, by command, or with its power key if it no longer answers
  or ignores the command twice: its flash memory can be damaged otherwise. It gets the 9 seconds its manual allows the
  command, then 3 more. Never the key once it has accepted the command, unless it still answers 30 seconds later: on its
  way off, the key would start it again. After a command left unanswered, or the key, it waits for 25 seconds of silence
  before the cut, in case the modem is starting again; one that is still starting is never cut, but given the time to
  answer, then switched off.
- **An update that does not manage to send a report is undone** by itself: [docs/updates.md](updates.md).

The counters of these events are in every report.

## Switching the modem on

The modem and the GPS share one supply, the modem rail. A switch-on always goes through the same steps, and the box writes
down the step it is at as it begins, in the memory that survives a reset: after one, the next start knows where it
stopped.

| Step | | In the reports |
|---|---|---|
| 1 | The rail goes up: five short pulses ([docs/modem-soft-start.md](modem-soft-start.md))... | `rail` |
| 2 | ...then the full switch-on, and a short wait | `rail_edge` |
| 3 | The GPS looks for a position, the modem still off | `gps` |
| 4 | The modem is started: its power key, then up to about 20 seconds for its first answer | `modem_start` |
| 5 | It answers: SIM, network, data, the report | `modem_on` |
| 6 | It is switched off, then the rail | `modem_off` |

The rail only goes up from off, and then always softly, at full CPU speed. When it is already up (the GPS has just looked
for a position, or runs while the car is on), it stays as it is and steps 1 and 2 are skipped. The box also notes when
the rail goes off, so that each switch-on knows how long it rested before.

**Between two switch-ons, the rail's capacitors are topped up at every wake**: the five pulses of step 1 alone, without
the full switch-on, so the rail stays off and the modem and the GPS get nothing. A minute apart, the capacitors should
never empty (not measured), and no switch-on starts after hours of rest. It costs 0.3 seconds more per wake, about 7 mAh a day
(calculated): see [Autonomy](#autonomy). Not with the cell too low, nor at the start that follows an abnormal reset
(brown-out, crash, watchdog). A top-up cut short (by a brown-out: `topup` in `rst_step`) stops them until a switch-on
goes through, so they can never make a loop of resets. `rail_topup` says whether they run. `RAIL_TOPUP` 0 in `config.h`
turns them off.

**A report that a brown-out cut short as the rail went up (`rail` or `rail_edge`) is tried again at the next wake**, a
minute later, instead of waiting for the back-off of an hour or more. The start right after the brown-out still uses
neither the GPS nor the modem. Once only: if the retry is cut short too, the back-off goes on as usual (1 hour, 2, 4,
then every 6). With the car on, there is no back-off and the next wake tries again anyway. These are not retried:

- a brown-out later on, with the rail up and charged: the modem's own peaks, which a minute does not change, and the
  modem would be cut again in the middle of its work;
- a crash that is not a brown-out (a panic, the watchdog);
- a retry whose wake starts after a crash: done there, seconds after the brown-out, another one would be the third
  abnormal reset in a row.

Why: one night in December, the car parked outside, five switch-ons in a row browned the box out, and the back-off
spaced them by one to four hours. The soft start had been proven for a rail off ten minutes, not for hours. In the
trials, a rail off for two minutes, or switched on right after such a brown-out, went up every time, even without the
pulses (9 out of 9 and 12 out of 12): its capacitors still held some charge. In the morning, with the car on, a
switch-on a minute after a brown-out went through as well. Hence the top-ups, so that the capacitors are never empty,
and the retry as a safety net. `rail_topup`, `retry_1min` and `retry_1min_failed` are in the reports to tell whether
this holds ([docs/modem-soft-start.md](modem-soft-start.md#what-is-not-known)).

## The report

An example, with made-up values:

```json
{"v":1,"fw":"0.3.19","boot":1234,"bus":"hv","soc":69.0,"soc_age_s":1,"hv_v":391.5,"cabin_c":null,"chg":true,
 "vbat_mv":3985,"chg_test_mv":null,"rescues":0,"loc":"away","lat":47.325120,"lon":1.049870,"acc_m":5,"spd_kmh":62,
 "fix_age_s":2,"link":"lte","csq":17,"ts":1797000000,"awake_ms":41250,"fails":0,"deadline_hits":0,"brownouts":0,
 "resets":0,"rst":null,"rail_rest_s":5400,"rst_step":null,"rst_rest_s":null,"retry_1min":0,"retry_1min_failed":0,
 "rail_topup":true,"lte_stage":"up","lte_reg":1,"lte_http":-1,"lte_fails":0,"live":true,"live_crashes":0,
 "heap_kb":270,"wifi_mqtt_fails":0,"gps_ms":300,"gps_used":11,"gps_view":16,"gps_snr":39,"gps_strong":9,"gps_chars":980,
 "can":{"552":"0080B12600C350FE","563":"00000000129680","3F4":"8035343434353434","5B2":"0000628000020000"},
 "trk":[[58,47.33012,1.03541],[28,47.32790,1.04215]]}
```

| Field | |
|---|---|
| `v`, `fw`, `boot` | Format of the report, firmware version, number of wakes |
| `bus` | `asleep`, `awake` or `hv` |
| `soc`, `soc_age_s`, `hv_v` | State of charge in %, its age, and the voltage of the high-voltage battery. The box only gets them while the car is on, so they can be old |
| `cabin_c` | Always `null`: no frame gives the cabin's temperature so far |
| `chg`, `vbat_mv` | The box is charging its cell; the cell's voltage |
| `chg_test_mv`, `rescues` | Charge test with the car asleep, number of rescue charges |
| `loc`, `lat`, `lon`, `acc_m`, `spd_kmh`, `fix_age_s` | `home` or `away`; the position, only when away; a rough accuracy; the speed; the age of the position |
| `link`, `csq` | `lte` (or `wifi`), signal quality from 0 to 31, 99 when unknown (`rssi` in dBm over Wi-Fi) |
| `ts` | Time of the report, Unix seconds, `null` until a first GPS fix has set the clock |
| `awake_ms` | Time since the box last slept |
| `fails`, `deadline_hits`, `brownouts`, `resets`, `rst` | Failed reports, cycles cut by the 390 s limit, brown-outs, abnormal resets, cause of the last one |
| `rail_rest_s` | How long the modem rail had been off before its latest switch-on, in seconds (it stays off through the top-ups); 65534 for 18 hours or more, `null` when the clock cannot tell |
| `rst_step`, `rst_rest_s` | Where the last abnormal reset stopped a switch-on (`off` when none was under way, `topup` in a top-up, else the step: see [Switching the modem on](#switching-the-modem-on)), and how long the rail had been off before it |
| `retry_1min`, `retry_1min_failed` | Reports tried again a minute after a brown-out cut them short, and how many of these failed in their turn |
| `rail_topup` | The rail's capacitors are topped up at every wake; `false` when turned off, or paused after a top-up browned the box out |
| `lte_stage`, `lte_reg`, `lte_fails` | How far the 4G session went (`boot`, `sim`, `register`, `pdp`, `up`), registration status, failures in a row. With the car off, the session that sends the report is already counted: 1 is normal |
| `lte_http` | Answer of the last report sent over 4G. Always -1 in a report that goes over 4G: its own answer is not known yet |
| `live`, `live_crashes` | Sent over a session kept up since an earlier report: the car is being followed. Times this ended in a crash, back to 0 a day after the last one |
| `heap_kb` | Free memory of the ESP32 |
| `wifi_mqtt_fails` | Wi-Fi joined but broker out of reach |
| `gps_*` | This wake's GPS: time spent, satellites used and in view, best signal in dB-Hz, satellites above 30 dB-Hz, characters received |
| `can` | One raw frame of each identifier of `CAN_RAW_IDS`, in hexadecimal. Home Assistant decodes them ([docs/can-frames.md](can-frames.md)) |
| `trk` | Trace since the previous report: seconds before `ts`, latitude, longitude, oldest first |

## Source files

| | |
|---|---|
| `src/main.cpp` | The wake cycle, from top to bottom |
| `lib/telemetry_core/` | The decisions, in plain C++ without Arduino, so that they can be tested on a computer: `policy.h` (when to report, to charge, to sleep), `psa_can.h` and `can_raw.h` (CAN frames), `geo.h` (distances, home), `trace.h` (trace), `rail.h` (soft start), `diag_core.h` (diagnostic build) |
| `src/power.cpp` | Supplies, charge, deep sleep, the time limit of a cycle |
| `src/switch_on.h` | Where a switch-on of the modem stands, kept through a reset |
| `src/can_sniffer.cpp`, `gps_l76k.cpp`, `net_cell.cpp`, `net_wifi.cpp` | CAN, GPS, modem, Wi-Fi |
| `src/payload.cpp` | The report |
| `src/ota.cpp` | Updates |
| `src/state.cpp`, `trace_store.cpp` | What survives deep sleep |
| `src/diag_lte.cpp` | Diagnostic build only |

**Another car?** Three places know this one:

- `psa_can.h`: one identifier and two bytes give the state of charge, two more the voltage. Choose a frame that is only sent
  while the car is on. It is also what tells the box that the car feeds its 12 V network, so that it may charge its cell.
- `CAN_RAW_IDS`, in `include/config.h`: the frames that the box sends as they are. A frame that is not in this list needs a
  new firmware.
- The templates of `ha/e2008_telemetry.yaml`, which decode them. To correct a value, change its template: the box needs no
  update.

## Tests and test builds

`pio test -e native` runs 46 unit tests of the decisions and of the frame decoding, then the whole wake cycle against a
simulated car: 29 scenarios of trips, dead zones, charges, a slow GPS, crashes and updates. `SIM_LOG=1` shows what the box does in each.

| Environment | |
|---|---|
| `t-a7670g` | The firmware |
| `bringup`, `wiring-check`, `https-check`, `wifi-check` | [Bench checks](hardware.md#checks-on-the-bench), one subject each |
| `t-a7670g-bench` | The firmware with one-minute waits and a report every 3 minutes |
| `t-a7670g-cartest` | Never sleeps, one cycle a minute for about 7 days, then the normal pace. For the first days in a car: it empties the cell |
| `t-a7670g-diag` | [Trials of the modem's switch-on](modem-soft-start.md#running-the-trials-yourself) |
| `ota-rollback-test` | A version that never confirms itself, to check that [updates](updates.md) can be undone |
