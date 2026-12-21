# Hardware

A LilyGO 4G board with a GPS and its own 18650 cell, a CAN transceiver that can only listen, and a 5 V converter that
the board switches on when it wants to charge. Everything sits in a printed box, on the end of a cut OBD-II cable.

You need a soldering iron, a multimeter, a small 12 V supply for the bench checks, hot glue, and a 3D printer (or a print
service). There are about fifteen joints.

![The open box: board, GPS antenna, 5 V converter, OBD cable](images/box-open.jpg)

- [Parts](#parts)
- [Wiring](#wiring)
- [Why it is wired this way](#why-it-is-wired-this-way)
- [Preparing the parts](#preparing-the-parts)
- [Assembly](#assembly)
- [Checks on the bench](#checks-on-the-bench)
- [In the car](#in-the-car)
- [Power figures](#power-figures)

## Parts

Prices are those of late 2026, mostly from AliExpress. Expect about 100 € in all, with shipping, VAT and the small
supplies.

| Part | What to look for | Price |
|---|---|---|
| LilyGO **T-A7670G**, ESP32 version, with the L76K GPS (product Q425, PCB V1.4) | Sold with its LTE antenna, its active GPS antenna and a PH2.0 power cable | 26 to 42 € |
| 18650 Li-ion cell | A genuine one, 3000 to 3500 mAh, 18.7 mm in diameter at most | 7 € |
| 5 V buck converter module, **TPS5450**, 40 × 21 mm | 5.5 to 36 V in, an **EN** pad, a Schottky diode in series on the input, the 5 V version | 2 € |
| CAN transceiver module, **SN65HVD230** ("VP230"), with a screw terminal | 3.3 V. Buy two: one part must be broken off, see below | 2 € each |
| Flat OBD-II extension cable, 30 cm, right-angle male plug | Pins 4, 5, 6, 14 and 16 must be wired. Cable 8.2 × 3 mm, the size of the groove in the enclosure. Its socket end is cut off | 6 € |
| A **2 A fuse** and its inline holder | For a car blade fuse, 15 mm thick at most to fit its seat, with thin wires. If yours is too bulky, take a fuse with leads: [see below](#preparing-the-parts) | 5 € |
| Resistor, 10 kΩ | | |
| Nano-SIM with 4G data | PIN code disabled. The reports use 7 to 11 MB a month | |
| PETG, about 115 g | PLA would soften in a hot car | 3 € |
| 2 cable ties, 4.8 mm wide | They close the box | |

**About the board.** Take the classic ESP32 version. This firmware cuts the modem's supply between two reports, to sleep
for weeks and to restart a stuck modem, and LilyGO's pin tables show no such switch on the ESP32-S3 versions
(T-A7670X-S3, T-SIM7670G-S3). The letter after A7670 is the set of radio bands: check it against your operator's. The G
has band 28, which the E lacks.

The board in the photos is marked "XY--A7670(GPS+ADC) V1.4". Its GPS is a small module that hangs under the board.

![The board, components side](images/board-top.jpg)

![The board, cell side: holder, GPS module at the top left, power connector "IN G" and battery switch](images/board-underside.jpg)

## Wiring

![Wiring diagram](wiring.svg)

| From | To | |
|---|---|---|
| OBD pin 16, permanent 12 V | fuse holder, then buck **VIN** | |
| OBD pins 4 and 5, ground | buck **GND** (input side) | |
| buck **VOUT** and **GND** (output side) | the board's white PH2.0 connector | with the cable sold with the board. It charges the cell, nothing else |
| buck **EN** | board **IO13** | |
| 10 kΩ | between buck **EN** and the **GND** pad next to it | keeps the buck off while the ESP32 does not drive it |
| board **IO14** | CAN module **3.3V** | powers the module, only while it listens |
| board **GND** | CAN module **GND** | |
| CAN module **RX** | board **IO34** | |
| CAN module **TX** | CAN module **3.3V** | **never to the board**: this is what makes the box unable to transmit |
| OBD pin 6 | CAN module **CANH** | |
| OBD pin 14 | CAN module **CANL** | |
| board **IO32** | nothing | the CAN driver wants a transmit pin; it is left unconnected |

The wires go to the row of holes on the side of the power connector. From the hole nearest to the battery switch:
VBAT, IO12, IO13, IO14, IO15, IO2, IO4, IO27, IO26, IO25, IO35, IO34, IO33, IO32, GND, 3V3.

> **Three mistakes that cost something**
> - 5 V on a 3V3 pin destroys the ESP32. The buck's output only ever goes to the white connector.
> - The white connector has a polarity ("IN" and "G" under the board). Check your cable with the multimeter: some are
>   wired the other way round.
> - The CAN module's 120 Ω resistor must be off before the box is plugged into the car.

## Why it is wired this way

**The transmit pin is not connected.** In listen-only mode, the ESP32's CAN controller still sends an error flag when it
sees an error on the bus: a documented flaw, whose workaround is off in the precompiled Arduino core. So the software
alone cannot promise silence. With the transceiver's transmit input tied to its own supply, nothing the ESP32 does can
reach the car. This matters: the owner of a 2025 e-Doblò
[reports](https://github.com/openvehicles/Open-Vehicle-Monitoring-System-3/issues/719#issuecomment-7212873457) airbag and
engine warnings as soon as an adapter sends requests, and knows of similar cases on a new e-2008. It has a price: the box
cannot acknowledge what the car says either, which is most likely why it gets
[nothing from a locked charge](can-frames.md#why-nothing-comes-from-a-locked-charge).

**The CAN module is powered by an ESP32 pin.** An SN65HVD230 draws 10 mA (17 at most) as soon as it is powered, some 60
times the board's deep sleep current. IO14 only powers it while it listens. At its strongest drive setting, an ESP32
pin gives 3.0 V or more at that current, which is what the transceiver needs. Unpowered, its bus pins are high impedance
and do not disturb the car.

**The buck has an enable pin.** The board has no way to stop charging its cell: the only clean switch is the 5 V input.
The 10 kΩ resistor keeps EN under 0.5 V, the converter's "off" threshold, whenever the ESP32 is reset, asleep without
holding the pin, or dead. The box then takes a few tens of microamperes from the car.

**The buck feeds the charger only.** The white connector goes to the board's CN3065 charger, 500 mA at most. The ESP32
and the modem always run on the cell. Feeding the board's USB rail instead would bring a restart at each switch between
USB power and battery: LilyGO documents it.

**No terminating resistor.** The car's bus already has its two. A third one would load it, whether the box is powered or
not.

## Preparing the parts

**Board.** Check it bare, before soldering anything on it: that is the first of the
[bench checks](#checks-on-the-bench). Then, with no power at all, measure from 3V3 to IO13 and to IO14: hundreds of kΩ or
more. A few kΩ would mean a pull-up resistor (some boards have them for a memory card), and the 10 kΩ resistor would no
longer keep the buck off.

**CAN module.** The usual modules carry a 120 Ω resistor across CANH and CANL, marked "121" and often labelled R2 or
120R, without a jumper to disable it. It snaps off with flat pliers, no iron needed. Measure between CANH and CANL
before and after: 120 Ω, then tens of kΩ. The little yellow header of these modules is not a jumper, only two more
CANH and CANL pins.

**Buck.** Power it alone from 12 V, EN left open: 5 V on its output. Then solder the 10 kΩ resistor between EN and GND:
0 V. If it stays on, this module pulls EN up strongly: lower the resistor until EN stays under 0.5 V.

**OBD cable.** Cut the socket end off. The colours mean nothing from one seller to the next: find the wires of pins 16,
4 and 5, 6 and 14 with a multimeter from the pins of the plug, whose numbers are moulded inside. The other wires are
connected to the car: insulate each one separately.

<img src="images/obd-plug.jpg" width="420" alt="The male plug, numbers moulded next to the pins"> <img src="obd-plug-pin-side.png" width="420" alt="Pin numbers of the plug, seen from the pins">

**SIM.** Disable its PIN code in a phone first. Insert it with the board switched off.

**Fuse.** The holder goes on the 12 V wire, in the box, before the buck. The 30 cm of cable before it only have the car's
own fuse to protect them: do not make them longer, and keep them away from sharp edges and from anything that moves.

The holders for blade fuses often come with thick wires, and may not fit. A 2 A fuse with leads, rated 32 V or more, is the
size of a resistor: solder its leads into the 12 V wire, not too close to its body, and cover it with heat-shrink tubing. The
seat of the holder then stays empty.

<img src="images/fuse-holder.jpg" width="420" alt="The fuse holder with a ruler">

## Assembly

Print the [enclosure](../enclosure/README.md) first: the parts are wired in their seats. Its page has an exploded view.
Nothing is screwed: each part sits in a printed seat and the lid presses it down.

1. Solder the wires to the board, on the side of the power connector, long enough to work with the board next to the
   box. No pin headers: they would not fit.
2. Straighten the CAN module's header pins upwards, tie TX to 3.3V on the module, and put it in its seat, screw
   terminal towards the front. The board will come above it.
3. Put the buck in its seat, coil up, input side (VIN, EN) towards the fuse holder. Solder EN and its resistor.
4. Lay the OBD cable in the groove of the end wall. **Solder the fuse holder, or the fuse with leads, between its 12 V
   wire and VIN**, and insulate both joints. The holder goes in its seat with the 2 A fuse in. Solder the ground wires to GND.
   Screw CANH and CANL into the terminal.
5. Glue the cable to the box, inside (hot glue in the photos): a pull on it must never reach the 12 V joints.
6. Slide the LTE antenna into its two slots along the front wall. Plug it on the connector marked RF.
7. Battery switch on OFF, put the cell in its holder, the right way round. Plug the GPS antenna on the GPS module.
8. Plug the white connector and, with the board still beside the box, do the other
   [bench checks](#checks-on-the-bench).
9. Battery switch back on OFF, lower the board onto its four posts, USB-C facing the window. Lay the GPS antenna on the
   ESP32's metal shield, ceramic side up.
10. **Slide the battery switch to ON** (out of reach once the box is closed), close the lid, tighten the two cable ties.

![The base with the converter, the CAN module and the OBD cable wired, before the board goes in](images/base-wired.jpg)

**The box in these photos has no fuse:** the holder and its wires were too bulky, and its seat, between the converter and the
end wall, stayed empty. Do not copy that. Only the car's own fuse then protects the box, and it is sized for the car's wires,
not for these.

## Checks on the bench

Four small programs, in this order. The settings they need are in `include/secrets.h`
([docs/firmware.md](firmware.md#build-and-flash)). Each one says what it does in its first lines.

| Program | When, and what it needs | What to see |
|---|---|---|
| `pio run -e bringup -t upload` | Before soldering anything: the board on USB, the cell, the SIM, both antennas | Cell voltage, modem start, SIM ready, 4G registration, an IP address, a GPS fix (near a window). It never sends a PIN code |
| `pio run -e wiring-check -t upload` | Everything wired, white connector plugged, battery switch ON, 12 V from your supply on pins 16 (+) and 4 of the plug | On USB, type `c`: 5 V at the buck's output. `C`: 0 V. `t`: 3.0 V or more on the CAN module's 3.3V pin, its RX output high. Then unplug the USB: 15 s later the buck comes on for 5 minutes and the blue charge LED lights up |
| `pio run -e https-check -t upload` | The server and the webhook ready | Your webhook answers 200. A server with another certificate authority is refused. So is yours under a wrong name |
| `pio run -e t-a7670g -t upload` | | The real firmware. Its log shows a whole cycle, and the first report reaches Home Assistant |

Read the log of each with `pio device monitor`.

Good to know:

- Use a USB-A to USB-C cable. LilyGO [says](https://github.com/Xinyuan-LilyGO/LilyGo-Modem-Series/blob/main/docs/en/esp32/a7670-esp32/README.MD)
  not to power this board with a USB-C to USB-C one.
- The board has no power LED. The red one is the modem's, the blue one the charger's. All dark on battery is normal.
- Plugging or unplugging USB may restart the board. LilyGO documents this too.
- The charge ceiling depends on the reading of the cell's voltage. Compare the `battery ... mV` line of the log with a
  multimeter on the cell. If they differ, set `BAT_ADC_CAL_PERMIL` (`include/config.h`) to
  (multimeter ÷ reading - 1) × 1000: -12 for a log that says 4050 mV when the cell is at 4000 mV.

## In the car

On a left-hand drive e-2008, the OBD port is in the driver-side fuse compartment, left of the steering wheel: the orange
connector, on the right of the picture. The box fits next to it, behind the cover. On an e-208, an owner
[finds the port](https://www.openvehicles.com/node/2505) at the same place, with the pins that the box needs. Measure the room
behind the cover: it was only tried on the e-2008.

![The driver-side fuse compartment, open, with the orange OBD port on the right](images/fuse-compartment.jpg)

Plug it in, switch the car on and leave it on for a few minutes: a report should arrive with the battery level and the
position, which is just `home` when the car is at home. From this spot, under the dashboard, the GPS sees 10 to 16
satellites. Its first fix takes about a minute, or more.

The box must not be able to fall towards the pedals, nor press on a cable. The two cable ties can also strap it to a
harness.

After that it does not need to come out: [updates arrive over 4G](updates.md).

## Power figures

From the datasheets, except where noted:

| | Current |
|---|---|
| Board in deep sleep, modem and GPS unpowered | about 0.16 mA (LilyGO's figure). The firmware's estimates use 0.2 mA, never measured on this box |
| Modem registered on LTE | 2 mA asleep, 23 mA idle |
| Modem transmitting | 600 mA, peaks of 2 to 2.8 A |
| GPS receiver | 29 mA, 20 µA in standby, plus its antenna's 8 to 12 mA |
| CAN transceiver | 10 mA, 17 at most |
| Buck disabled | 18 µA from the car (TPS5450 typical value) |

What this means for the time the box can stay parked is in [docs/firmware.md](firmware.md#autonomy).

IO15, IO2 and IO39 are reserved for a second transceiver on the car's diagnostic bus (OBD pins 3 and 8). Nothing uses them
today: the firmware keeps that transceiver's supply off, and leaves the diagnostic bus alone.
