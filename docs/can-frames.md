# CAN frames of the Peugeot e-2008 and e-208

What a 2020 e-2008 (50 kWh) says on its OBD port without being asked: pins 6 (CAN-H) and 14 (CAN-L), 500 kbit/s, 11-bit
identifiers. Everything here was checked by listening only: no request was sent for it. What the owners of an e-208 and of
other cars of the group have found on theirs is [further down](#other-cars).

About 95 identifiers are seen with the car on. This page keeps the ones that make sense so far. Bytes are numbered from 0;
`b4..b6` is the big-endian number made of bytes 4 to 6.

| Frame | Bytes | Meaning | Checked on this car |
|---|---|---|---|
| **0x5C3** | 2, 3 | State of charge: `((b2 & 3) × 256 + b3) / 10` % | agrees with the dashboard |
| | 0, 1 | High-voltage battery: `(b0 × 8 + (b1 >> 5)) / 4` V | always plausible |
| **0x3A8** | 4, 5 | State of charge: `b4..b5 / 512` %. Byte 3 is its whole part | within 0.1 point of 0x5C3 |
| **0x563**&nbsp;¹ | 4 to 6 | Charge left in the battery: `(b4..b6 >> 4) / 1000` Ah | 110 Ah for 100 %, whatever the state of charge |
| **0x563**&nbsp;¹ | 3 | Gear lever: `b3 >> 5` is 0 for P, 1 for R, 2 for N, 3 for D | P and D seen |
| **0x3F4**&nbsp;¹ | 1 to 7 | Battery temperatures: `b - 40` °C, seven probes at a time. `b0 >> 5` is the group, 0 to 7; a zero byte is a missing probe | 54 probes, one or two degrees apart |
| **0x5B2**&nbsp;¹ | 2 | Outside temperature: `b2 / 2 - 40` °C; 0 and 255 when not known | 0 to 2 °C below a sensor at home |
| **0x44E** | 0, 1 | 12 V network: `b0..b1 / 1000` V | always plausible |
| **0x552** | 4 to 6 | Odometer: `b4..b6` km | agrees with the trips |
| | 1 to 3 | A clock: one more every 0.1 s | agrees with the time |
| 0x5C1&nbsp;¹ | 5, 6 | Motor inverter and stator temperatures: `b - 40` °C | both rise along a drive |
| 0x3CE&nbsp;¹ | 1 | Air entering the climate control: `b1 / 2 - 40` °C. The next bytes describe the heating | same value as 0x5B2 |
| 0x462&nbsp;¹ | 0 | Charge: `b0 >> 5` is 0 for AC, 1 for DC, 2 for none | 0 and 2 seen |
| 0x4A2&nbsp;¹ | 1 | 0x40 when unplugged, 0 with the cable in | both seen |
| 0x522&nbsp;¹ | 6, 7 | Minutes left to a full battery: `(b6 & 15) × 256 + b7`, 4094 when not charging | seen when plugging in |

¹ Meaning published by Synovialbasher for the Corsa-e
([source code](https://github.com/Synovialbasher/Open-Vehicle-Monitoring-System-3/blob/corsa-e-ecmp/vehicle/OVMS.V3/components/vehicle_fiatedoblo/src/vehicle_fiatedoblo.cpp)),
then checked here.

An example of 0x5C3: `C5 00 09 CD 00 07 D0 00` is 46.1 % and 394.0 V.

## When they are there

On this car, with a box that only listens:

| The car is | What the box hears |
|---|---|
| asleep | nothing |
| awake: a door, the minutes after a drive | some traffic, none of the frames above |
| ready to drive, or charging while unlocked | everything |
| charging, locked | some traffic, but not 0x5C3 |

The last line is the annoying one: a charge at home goes on, and the box no longer gets the state of charge until someone
opens the car. Hence the [estimate](home-assistant.md#state-of-charge-while-charging) made by Home Assistant.

### Why nothing comes from a locked charge

Most likely because the box keeps quiet. On a CAN bus, a frame that nobody acknowledges is sent again at once, for ever, and
the next ones wait. While a locked car charges, nothing awake seems to be left on this bus to acknowledge its frames, and a
box that cannot transmit cannot do it either. What points to it:

- The owner of a [Mokka-e](https://github.com/meatpiHQ/wican-fw/discussions/278#discussioncomment-19496729) measured both
  during a charge. With a silent adapter: one frame, 0x208, some 3650 times a second, and nothing else. With an adapter that
  acknowledges: everything is there, 0x5C3 included.
- On this car, a silent adapter also received 0x208, unchanged, 73 times in a row, while the car was going back to sleep with
  the charging cable in.
- An [e-208](https://github.com/meatpiHQ/wican-fw/discussions/278#discussioncomment-15893827), a
  [Corsa-e](https://github.com/evcc-io/evcc/discussions/13685#discussioncomment-13914257) and an
  [ë-C4](https://github.com/openvehicles/Open-Vehicle-Monitoring-System-3/issues/719#issuecomment-4189181759) go on giving
  their state of charge to other adapters while they charge, switched off.

If so, a box able to acknowledge would get it back: transmit pin wired, listen-only mode off. It would also be able to
transmit. This has not been tried, and the firmware does not do it.

## State of health

The battery's state of health is normally read by a diagnostic request, which a box that cannot transmit cannot send.
0x563 is a way round it: the charge left, divided by the state of charge, is the capacity that the battery reports,
110 Ah on this car. Its health, known from Peugeot's servers, was 91 %. A new battery would therefore give about 121 Ah,
which is the value used by the Home Assistant package.

Three owners have published both figures for their car, its health being read by a diagnostic request. The same calculation
falls within one point:

| | Health read | From 0x563 |
|---|---|---|
| [e-208](https://github.com/meatpiHQ/wican-fw/discussions/810) | 88.4 % | 88.1 % |
| [ë-Berlingo](https://github.com/meatpiHQ/wican-fw/issues/543#issuecomment-3694206593), 2023 | 96 % | 95.2 % |
| [Combo-e](https://github.com/meatpiHQ/wican-fw/issues/543#issuecomment-4588119576), 2023 | 100.6 % | 100.2 % |

## Other cars

Owners of other electric cars of the group have published the same frames, and the formulas above suit them.

**The e-208,** from four owners:

- The [first](https://github.com/meatpiHQ/wican-fw/discussions/278#discussioncomment-15888443), whose car is
  [from 2021](https://github.com/evcc-io/evcc/discussions/13685#discussioncomment-16861941), finds 0x5C3 and 0x3A8 on it, but no
  realistic odometer in 0x552.
- The [second](https://www.goingelectric.de/forum/viewtopic.php?f=325&t=80016) reads the state of charge in 0x3A8 and the
  odometer in 0x552, with an adapter that only listens. The car stops talking during some of its charges.
- The [third](https://github.com/meatpiHQ/wican-fw/discussions/810) follows the charge in 0x563.
- The [fourth](https://www.openvehicles.com/node/2505) has published a raw frame of a new car, in 2020:
  `03 4E AA 49 00 00 A7 FE` in 0x552, which makes 167 km.

**Other models:**

- **[Corsa-e](https://github.com/evcc-io/evcc/discussions/13685#discussioncomment-13914257)**, 2020: battery voltage in
  0x5C3, state of charge in 0x3A8, odometer in 0x552.
- **[Mokka-e](https://github.com/meatpiHQ/wican-fw/discussions/278#discussioncomment-19496729)**, 2022: 0x5C3 and 0x3A8
  give the same state of charge, within 0.1 point.
- **[ë-C4](https://github.com/openvehicles/Open-Vehicle-Monitoring-System-3/issues/719#issuecomment-4190934990)**, 2023: its
  0x5C3 gives 98.9 % and 442 V.
- **[Fiat e-Doblò](https://github.com/openvehicles/Open-Vehicle-Monitoring-System-3/issues/719#issuecomment-4189462452)**: its
  owner reads the state of charge in 0x3A8 and did not find it in 0x5C3. With the formula above, that frame does give the
  same value: 81.7 %.
- **[e-Rifter](https://github.com/meatpiHQ/wican-fw/issues/847)**, a van: state of charge in 0x3A8, odometer in 0x552, cable
  in 0x4A2.

More recent ones may show almost nothing. On an Astra Electric, a single frame reaches the OBD port,
[0x353](https://github.com/evcc-io/evcc/discussions/13685#discussioncomment-16064563). The facelifted Corsa
[is said](https://github.com/evcc-io/evcc/discussions/13685#discussioncomment-16862108) to be as silent, but the owner of
[one from November 2023](https://github.com/meatpiHQ/wican-fw/issues/543#issuecomment-6549971269) reads 0x5C3 on it.

So listen first, build later. Switch the car to READY, and use an adapter that shows raw frames, in listen-only mode and
without any diagnostic app: on recent cars of the group, adapters that send requests have set off
[warnings](hardware.md#why-it-is-wired-this-way).

## Looking further

The box sends one raw frame of each identifier listed in `CAN_RAW_IDS` (`include/config.h`) with its reports. Home Assistant
keeps the last ones as attributes of "CAN frames". To study another identifier, add it to the list: nine today,
twelve at most, about 25 bytes each in a report.

Useful reading:

- [Open Vehicle Monitoring System, issue 719](https://github.com/openvehicles/Open-Vehicle-Monitoring-System-3/issues/719),
  where these owners compare their frames, and Synovialbasher's
  [Corsa-e branch](https://github.com/Synovialbasher/Open-Vehicle-Monitoring-System-3/tree/corsa-e-ecmp), which reads far more,
  partly by asking the car;
- meatpiHQ/wican-fw, [discussion 278](https://github.com/meatpiHQ/wican-fw/discussions/278) and
  [issue 543](https://github.com/meatpiHQ/wican-fw/issues/543): owners of an e-208 and of its sisters look for the state of
  charge during a charge, with a ready-made adapter;
- [evcc, discussion 13685](https://github.com/evcc-io/evcc/discussions/13685#discussioncomment-13914257): hurzhurz listens to a
  Corsa-e with a ready-made WiCAN adapter instead of a box, and also reads its pre-conditioning (0x782, byte 7, bit 1; not
  checked here);
- [prototux/PSA-RE](https://github.com/prototux/PSA-RE): buses and frames of PSA cars.
