# Home Assistant

The box sends its reports to a webhook. Home Assistant puts them on MQTT, turns them into the sensors of an "e-2008 box"
device, and draws the trips on a map.

- [What you need](#what-you-need)
- [Installation](#installation)
- [What each entity tells](#what-each-entity-tells)
- [Trips card](#trips-card)
- [Trips on the roads](#trips-on-the-roads)
- [State of charge while charging](#state-of-charge-while-charging)
- [When nothing arrives](#when-nothing-arrives)

Everything is optional except the first package:

| File | |
|---|---|
| `ha/e2008_telemetry.yaml` | The webhook and the entities |
| `ha/www/e2008/` | The trips card and its map library |
| `ha/e2008_roads.yaml` | Trips drawn on the roads. Needs [an OSRM server](../server/README.md#roads) |
| `ha/e2008_soc_estimate.yaml` | State of charge while the car charges at home. Needs a wallbox known to Home Assistant |

## What you need

- Home Assistant 2024.10 or later, 2025.12 for the [trips on the roads](#trips-on-the-roads). Tested with 2026.12.
- An MQTT broker and the **MQTT integration**, installed first: without it, the automations of the package cannot
  subscribe.
- An HTTPS address reachable from the Internet, with a Let's Encrypt certificate. If you have none, the example of
  [server/nginx](../server/README.md#reports-and-updates) opens the webhook of the box and nothing else.

## Installation

1. Enable the packages, if you have not yet, in `configuration.yaml`:

   ```yaml
   homeassistant:
     packages: !include_dir_named packages
   ```

2. Copy `ha/e2008_telemetry.yaml` into the `packages` folder.
3. Make a random id (`openssl rand -hex 32`) and put it in `secrets.yaml`. It is the only password of this link:

   ```yaml
   e2008_webhook_id: "your long random id"
   ```

4. Check the configuration and restart Home Assistant.
5. Send it a made-up report, through the public address. Many routers do not lead it back inside: from home, use a phone's
   connection.

   ```
   curl -H "Content-Type: application/json" --data @ha/test/report.json https://<your address>/api/webhook/<your id>
   ```

   A device named "e-2008 box" now shows 69 %, and "test" as its firmware version. The first real report replaces these
   values.
6. Put the same address in `WEBHOOK_URL` (`include/secrets.h`) and flash the box.

## What each entity tells

<img src="images/home-assistant-device.png" width="330" alt="The e-2008 box device in Home Assistant, with made-up values">

| Entity | |
|---|---|
| SOC, SOC read at | Last state of charge read on the car, and when. The box gets it while the car is on, not while it charges locked: see [below](#state-of-charge-while-charging) |
| HV battery voltage, HV battery temperature | The car's high-voltage battery. The temperature is the average of seven of its probes |
| Car state | asleep, awake, ready or charging |
| Position | `home`, or the zone given by the GPS |
| Odometer, Outside temperature, 12 V voltage | From the car's frames, last values kept while it is off |
| Estimated SOH | Battery health, worked out from the capacity that the battery reports. Scaled on one car, and right within one point [on three others](can-frames.md#state-of-health) |
| Box battery, Box battery charging | The box's own cell |
| Link, Last report, GPS trace, CAN frames, Firmware version | Diagnostics. The attributes of "Last report" carry the counters of [the report](firmware.md#the-report). It turns unavailable after 13 hours of silence, two missed reports: a good trigger for a notification |

Except the state of charge and the high-voltage battery's voltage, the values read on the CAN are decoded here, in the
package, from the raw frames that the box sends as they are. If one is wrong on your car, correct its template: the box
needs no update. What is known of the frames:
[docs/can-frames.md](can-frames.md).

## Trips card

![The trips card, with made-up trips](images/trips-card.jpg)

A day's trips, on a map and as a list: departure and arrival, distance, duration, state of charge used. In English, or in
French when Home Assistant is.

1. Copy the folder `ha/www/e2008` into `config/www`. If `www` did not exist, restart Home Assistant.
2. In the dashboard's resources, add `/local/e2008/trips-card.js`, type JavaScript module.
3. Add the card, best in a panel or a wide column:

   ```yaml
   type: custom:e2008-trips-card
   tracker: device_tracker.e_2008_box_position
   trace: sensor.e_2008_box_gps_trace
   soc: sensor.e_2008_box_soc
   ```

| Option | |
|---|---|
| `tracker`, `trace` | The positions of the reports and the trace between them. At least one of them |
| `soc` | For the state of charge used by each trip |
| `roads` | `rest_command.e2008_roads`: see the next section |
| `height` | Height of the map, `420px` by default |
| `age` | Attribute of the tracker with the age of its position in seconds: `fix_age_s` by default |
| `tiles`, `tiles_credit`, `tiles_referrer` | Another map background |

A trip ends after a pause of 20 minutes. Less than 300 m is not a trip. Home Assistant keeps 10 days of history by
default, and so does the card.

**Outside France, change the background.** The default one, from the French mapping agency (IGN), covers France only.
For OpenStreetMap:

```yaml
tiles: https://tile.openstreetmap.org/{z}/{x}/{y}.png
tiles_credit: '&copy; <a href="https://www.openstreetmap.org/copyright">OpenStreetMap</a>'
tiles_referrer: origin
```

Its servers refuse requests that do not say where they come from. The last line therefore sends them the address of your
Home Assistant. Without it, no background ever receives that address.

Files in `config/www` are served without a login. That is why the card holds no place and no entity name: they stay in
your dashboard.

## Trips on the roads

With one point every 30 seconds, a trip drawn with straight lines cuts the bends. With your own OSRM server, the card
follows the roads. It also draws, dotted, the probable way between the last known position and the first point of the
trip, which the box missed while it was waking up.

1. Install the server: [server/README.md](../server/README.md#roads). Your positions stay on it.
2. Copy `ha/e2008_roads.yaml` into the `packages` folder and restart Home Assistant. It expects the server on the same
   machine. If it is on another one, change the address in this file, and `--ip` in `server/osrm/compose.yaml`, which only
   listens to its own machine: the server has no login, let nothing else reach it.
3. Add `roads: rest_command.e2008_roads` to the card.

If the server does not answer, the card says so and keeps the straight lines.

## State of charge while charging

Once the car is locked, the box no longer gets the state of charge, even during a charge
([why](can-frames.md#why-nothing-comes-from-a-locked-charge)). If your wallbox is in Home Assistant,
`ha/e2008_soc_estimate.yaml` fills the gap: it starts from the last value read, and adds the energy given by the wallbox since
then.

1. In the file, replace `sensor.wallbox_session_energy` (kWh, back to 0 at each session) and `sensor.wallbox_power` (kW) with
   yours. The wallbox must charge this car only.
2. Copy it into the `packages` folder and restart.
3. "e-2008 estimated SOC" appears after the next fresh reading, once the wallbox has given some energy.

It counts 0.5 kWh at the wallbox for one point, losses included: the value observed on a 50 kWh battery charged at 10 A.
At each new reading after a charge, the logbook compares the estimate with the truth and gives the value observed. Correct
`input_number.e2008_kwh_per_point` with it, in the file: the initial value comes back at each restart.

## When nothing arrives

Home Assistant answers 200 even to an unknown webhook id, so a 200 does not prove much:

- **The answer is 404.** Webhooks are off: add `webhook:` to `configuration.yaml`, unless it has `default_config:`. With the
  nginx example of this repository, a 404 also means that the address is not exactly the one written in its configuration.
- **The id is wrong.** Compare `WEBHOOK_URL` and `secrets.yaml`. Home Assistant writes a warning in its log.
- **It was still starting.** A report received before it is ready is lost. The next one gets through.
- **The answer is 400.** Your proxy adds `X-Forwarded-For` and Home Assistant does not trust it: `trusted_proxies` in its
  `http` settings.
- **The box's log, over USB, shows the 4G up and then a failed POST.** Most often the certificate: it must come from
  Let's Encrypt, be sent with its whole chain, and match the name in the address. The `https-check` program tests exactly
  that ([bench checks](hardware.md#checks-on-the-bench)).
- **Values disappear after a restart.** The messages must be retained by the broker, whose persistence must be on.
