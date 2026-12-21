**English** · [Français](README.fr.md)

# Peugeot e-208 / e-2008 telemetry box for Home Assistant

<img src="docs/images/box-and-plug.jpg" width="340" align="right" alt="The open box and its OBD plug">

**A small box on the OBD port of the car. It sends the battery level and the position to your own Home Assistant, over
4G, wherever the car is. It only listens to the car, it lives on its own battery, and it updates itself over the air.**

The telematics unit of a 2020 e-2008 went silent, and the official app with it. This box brings back what was missed most:
how full is the battery, and where is the car.

**Every test was made on that e-2008.** The e-208 is built on the same platform and shows the same frames. The box should work
there too, but nobody has tried it yet: [does this match your car?](#does-this-match-your-car)

> **Use at your own risk.** This box stays connected to the permanent 12 V of a car and holds a lithium-ion cell: a
> mistake can start a fire or disturb the car. It was built for one car, and tested on that one only. It does not replace
> the emergency call (eCall). This project is not affiliated with Peugeot, Stellantis or LilyGO.

<br clear="right">

- [What you get](#what-you-get)
- [How it works](#how-it-works)
- [Does this match your car?](#does-this-match-your-car)
- [What you need](#what-you-need)
- [Build it](#build-it)
- [In this repository](#in-this-repository)
- [Known limitations](#known-limitations)
- [Credits](#credits)
- [License](#license)

## What you get

![The trips card in Home Assistant, with made-up trips](docs/images/trips-card.jpg)

- **The car in Home Assistant:** battery level, position, odometer, outside and battery temperatures, 12 V voltage, an
  estimate of the battery's health.
- **Its trips on a map,** day by day, drawn on the roads by a server of your own. Positions stay at home: only the map
  background comes from the Internet.
- **News when something happens:** a report when the car starts, stops, leaves or comes home, about every ten minutes on
  the road, and every six hours when it is parked.
- **A box you can forget:** the car charges its cell each time it is on, and a parked car should not empty it before about
  55 days. New versions arrive over 4G. One that does not manage to send its first report is undone by itself.
- **A small data plan:** 7 to 11 MB a month.

## How it works

```mermaid
flowchart LR
    CAN["Car<br/>CAN bus, OBD port"] -- "listens only" --> BOX["Box<br/>ESP32, 4G, GPS"]
    BOX -- "HTTPS over 4G" --> WEB["Your server<br/>nginx"]
    WEB -- webhook --> HA["Home Assistant<br/>and MQTT"]
    HA --> UI["Sensors<br/>and trips card"]
```

The box sleeps. Once a minute it wakes up and listens to the car for a fraction of a second. If nothing has changed, it goes
back to sleep. Otherwise it finds its position, sends one small report, and checks whether an update is waiting. While the
car is on, it stays awake and follows the trip.

It decodes only what it needs to decide: is the car on, and how full is the battery. The other values travel as raw
frames, and Home Assistant decodes them. To correct one, you change a template, not the box.

**It cannot act on the car.** The transmit wire of its CAN transceiver is not connected. So there are no remote commands,
and no risk of sending something wrong.

More: [the firmware, step by step](docs/firmware.md).

## Does this match your car?

It was made for a 2020 Peugeot **e-2008**, 50 kWh, left-hand drive, and tested on that car only.

- **e-208:** same platform, same battery. Its owners have found [the same frames](docs/can-frames.md#other-cars) on it. It
  should work, but nobody has tried it yet.
- **Corsa-e, Mokka-e, ë-C4, e-Doblò:** the same, from what their owners have published.
- **More recent cars of the group:** it depends. Some show almost nothing on the OBD port.
- **Another make:** [three places](docs/firmware.md#source-files) know this car: the decoding of the battery level, the list
  of the frames that are sent, and the templates of Home Assistant. The rest can be reused.

Before you buy anything, listen to your OBD port, the car switched to READY, with an adapter that shows raw frames in
listen-only mode, and look for `5C3`: the box relies on it ([what the car says](docs/can-frames.md)). Use no diagnostic app:
on recent cars of the group, adapters that send requests have set off
[warnings](docs/hardware.md#why-it-is-wired-this-way).

The files and the entities are named `e2008`, after the car they were made on. They are the same for an e-208.

## What you need

| | |
|---|---|
| **Parts, about 100&nbsp;€** | A LilyGO T-A7670G board (ESP32, 4G, GPS), an 18650 cell, a CAN module, a 5 V converter, an OBD cable, a fuse: [full list](docs/hardware.md#parts) |
| **A SIM card** | With 4G data, the smallest plan |
| **Tools** | A soldering iron, a multimeter, a small 12 V supply, a 3D printer or a print service |
| **At home** | Home Assistant with an MQTT broker, reachable over HTTPS from the Internet |
| **On your computer** | [PlatformIO](https://platformio.org/) |

## Build it

| <img src="docs/images/board-top.jpg" alt="The LilyGO board"> | <img src="docs/images/base-wired.jpg" alt="The base of the box, wired"> | <img src="docs/images/box-open.jpg" alt="The open box, with the board in place"> |
|---|---|---|
| The board | The base, wired | The board in place |

The box in these photos has no fuse: its holder was too bulky. Put one in yours, a small one if need be:
[the fuse](docs/hardware.md#preparing-the-parts).

1. **Gather and measure the parts:** [list and wiring diagram](docs/hardware.md).
2. **Print the box:** [enclosure](enclosure/README.md), two pieces, no supports, no screws.
3. **Prepare the other end:** [Home Assistant](docs/home-assistant.md), and [a web server](server/README.md) if you have none.
4. **Fill in your settings,** and check the board alone: [firmware](docs/firmware.md#build-and-flash),
   [first check](docs/hardware.md#checks-on-the-bench).
5. **Wire it and put it in its box:** [assembly](docs/hardware.md#assembly). Its other checks are done on the way.
6. **Plug it into the car.** From then on, [updates arrive over 4G](docs/updates.md).

Before step 6, have a real report reach Home Assistant, and an update reach the box. If the APN, an address or the
certificate is wrong, nothing gets through, and you cannot correct it from a distance.

The box records where the car goes. Tell the people who drive it.

## In this repository

```
docs/            the guides: hardware, firmware, Home Assistant, updates, CAN frames
enclosure/       the printed box: STL files and their Python source
src/, include/   the firmware (PlatformIO, Arduino-ESP32)
lib/             its decisions, in plain C++, tested on a computer
test/            unit tests: pio test -e native
ha/              the Home Assistant packages and the trips card
server/          examples: nginx for the reports and updates, OSRM for the roads
tools/           publishing an update, following the modem trials
```

If you have a LilyGO T-A7670 that restarts when its modem is switched on, see
[starting the modem without resetting the ESP32](docs/modem-soft-start.md). It is useful outside this project.

## Known limitations

- **No battery level while the car charges locked,** most likely because the box
  [cannot acknowledge](docs/can-frames.md#why-nothing-comes-from-a-locked-charge) what the car says. Home Assistant can
  [estimate it](docs/home-assistant.md#state-of-charge-while-charging) from the energy given by a wallbox.
- **The beginning of a trip is missing:** the box takes up to a minute to notice that the car is awake, then it has to find
  its position. The card draws this part dotted.
- **The box's cell is charged without checking the temperature.** A lithium cell must not be charged below 0 °C, nor above
  45 °C, and no frame giving the cabin's temperature has been found yet.
- **Some figures are calculated, not measured:** the 55 days of autonomy, and the current drawn in deep sleep.
- **Some situations have not come up yet:** the rescue charge from the 12 V of a parked car, and the start of the modem after
  hours in the cold.
- **The battery's health is an estimate,** scaled on one car. With the figures published for
  [three others](docs/can-frames.md#state-of-health), an e-208 among them, it is right within one point.
- **Updates are not signed.** Whoever can write in the folder of your server decides what the box runs.

## Credits

- The pulses that let the modem start on battery come from Rikests, in
  [LilyGO's issue 61](https://github.com/Xinyuan-LilyGO/LilyGo-Modem-Series/issues/61#issuecomment-1944129536).
- Many of the CAN frames were understood by the contributors of the
  [Open Vehicle Monitoring System](https://github.com/openvehicles/Open-Vehicle-Monitoring-System-3/issues/719), above all
  Synovialbasher. Others are named in [docs/can-frames.md](docs/can-frames.md).
- Libraries: [LilyGO's TinyGSM](https://github.com/lewisxhe/TinyGSM), [TinyGPSPlus](https://github.com/mikalhart/TinyGPSPlus),
  [PubSubClient](https://github.com/knolleary/pubsubclient), [Leaflet](https://leafletjs.com/).
- Roads: [OSRM](https://project-osrm.org/) and [OpenStreetMap](https://www.openstreetmap.org/copyright) contributors. Default
  map: [IGN](https://www.ign.fr/).

## License

Copyright (C) 2026 sebcorse. This program is free software: you can redistribute it and/or modify it under the terms of the
GNU General Public License as published by the Free Software Foundation, either version 3 of the License, or (at your
option) any later version. See [LICENSE](LICENSE).

Leaflet, copied in `ha/www/e2008/leaflet`, keeps its own BSD 2-Clause licence.
