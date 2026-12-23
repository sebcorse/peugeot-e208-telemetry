# Starting the modem without resetting the ESP32

For anyone with a LilyGO T-A7670 running on its battery, not only for this project.

**The problem.** On a T-A7670 powered by its 18650, raising IO12 to power the modem can reset the ESP32 (brown-out).
It works on USB, it works when you try again, and it fails once the modem has been off for some minutes: exactly what
a box that sleeps does all day.

**The fix.** Raise IO12 for a few microseconds, five times, before raising it for good. No soldering:

```cpp
#include <esp_rom_sys.h>
#include <soc/gpio_struct.h>

// The modem has been off. IO12 is an output, low (and not held, if you hold it through deep sleep).
const uint8_t pulseUs[] = {2, 5, 10, 20, 20};
for (uint8_t us : pulseUs) {
  portDISABLE_INTERRUPTS();          // none of them may be stretched by an interrupt
  GPIO.out_w1ts = BIT(12);
  esp_rom_delay_us(us);
  GPIO.out_w1tc = BIT(12);
  portENABLE_INTERRUPTS();
  delayMicroseconds(60000);
}
digitalWrite(12, HIGH);              // then the usual sequence: PWRKEY and so on
```

The idea and the durations come from the user Rikests, in
[issue #61](https://github.com/Xinyuan-LilyGO/LilyGo-Modem-Series/issues/61#issuecomment-1944129536) of LilyGO's
repository, on T-A7670E boards that also had two added capacitors. On the V1.4 board of this project, the pulses alone
were enough. In the firmware: `lib/telemetry_core/rail.h` and `railPulses()` in `src/power.cpp`.

## What was measured

One board (T-A7670G, V1.4), on its 18650 alone at 4.06 to 4.09 V, modem and GPS off for the time given:

| How IO12 is raised | Off for | Result |
|---|---|---|
| directly | 10 min | **11 resets out of 11** |
| directly | 2 min | 9 successes out of 9 |
| directly, right after such a reset | seconds | 12 successes out of 12 |
| **five pulses, then for good** | 10 min | **37 successes out of 37** |
| a 200 ms ramp of 12.5 ns pulses, then for good | 10 min | 2 resets out of 2 |

Every reset happened as IO12 went up, before the modem or the GPS had even started.

## Why

On the V1.4 schematic, IO12 drives a transistor (Q8) that connects the modem's capacitors, 169 µF, to the output of the
converter that also feeds the ESP32's 3.3 V regulator. Once discharged, they draw a very high current for an instant. The
voltage dips and the ESP32's brown-out detector, set at 2.43 V by default, resets it.

That fits the measurements. After two minutes the capacitors still hold some charge, so the dip is smaller: the detector,
set at higher levels for the occasion, showed that the ESP32's supply went under 2.58 V but stayed above 2.43 V. After ten
minutes they are empty. And a second try passes, because the first one has just charged them.

Each short pulse lets a little charge through. With the pulses, the lowest reading of the cell was 3.76 to 3.79 V,
during the pulses, and it barely moved at the final switch-on: 4.03 to 4.06 V.

On USB nothing of this shows: USB power keeps the modem's supply on, whatever IO12 does.

## What is not known

- **Other conditions.** The trials ran after 10 minutes off, indoors, with a well charged cell. Hours off, a cold cell or
  a nearly empty one were not tried. In the car, parked outside, one night of December (about 8 °C), five switch-ons on
  the cell alone browned out in a row: the first 11 minutes after the previous one, the others after one to four hours.
  In the morning, with the car on, a switch-on a minute after a brown-out went through. The cause is not known: the
  length of the rest, the cold, or both. The reports now say how long the rail had rested before each switch-on and
  where a reset stopped one (`rail_rest_s`, `rst_step`, `rst_rest_s`:
  [docs/firmware.md](firmware.md#switching-the-modem-on)).
- **Other boards.** This is one board. Rikests had fourteen, and they did not all behave alike.

So since 0.3.19 the rail's capacitors are topped up at every wake, a minute apart, by the five pulses alone, the rail
staying off: no switch-on starts with them empty. The pulses charge them less than a full switch-on does, and how much
they still hold a minute later was not measured: this is not quite the second row of the table (off for two minutes
after being up), but much closer to it than hours of rest.

And the firmware still assumes that a reset can happen: a brown-out counts as a failed attempt, the next start uses
neither the modem nor the GPS, and three in a row put the box to sleep for an hour. A report that a brown-out cut short
as the rail went up is tried again at the next wake, a minute later, once, while the capacitors that the failed
switch-on charged are not empty yet (the third row). Whether all this holds is in the reports: `rail_topup`,
`retry_1min`, `retry_1min_failed`.

Two ideas that do not help here: charging the cell from the car at that moment (the board's power connector feeds the
charger, not the supply that dips) and switching the brown-out detector off (reported in the same issue to leave the
ESP32 hung).

## Running the trials yourself

The `t-a7670g-diag` environment is the firmware with a test campaign inside. At home, with the car off, it sleeps
10 minutes, switches the modem on, sends its report, and does it again: 40 times, about 7 hours. Each step is written down
in memory before it begins, so after a reset the next start knows where the previous one stopped. The records of the
last trials travel with every report, in a `dg` field. When the campaign is over, the box behaves like the normal version.

```
pio run -e t-a7670g-diag -t upload                 # or, over the air, under a version newer than the box's own:
tools/ota_publish.sh t-a7670g-diag 0.3.20

tools/diag_report.py                               # the trials of the last report, as a table
```

`tools/diag_collect.py`, left running on the server, keeps the records of every report. `tools/diag_report.py --all` then
merges them and adds a summary for each way of switching on. Both say how to use them in their first lines.

The schedule is `kSchedule` in `lib/telemetry_core/diag_core.h`, which runs the pulses alone. The other ways of switching
on (`kAway` is the direct one) are there to compare on your board, and so is the level of the brown-out detector during the
switch-on. Trials stop below 3.7 V, away from home, while the car is on, and after two resets with the modem already
running.
