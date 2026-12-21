# Enclosure

A printed box for the parts of [docs/hardware.md](../docs/hardware.md): 120.8 × 67.5 × 40 mm, two pieces, no screws.
Two cable ties close it, and can strap it to a harness in the car.

![Exploded view](preview_exploded.png)

- `base.stl` and `lid.stl`: the two pieces, already turned the right way for printing.
- `assembly.stl`: both pieces in place, to look at.
- `enclosure.py`: the source. Every dimension is a constant with a comment.

## How it holds the parts

Each part sits in a printed seat that stops it sideways. The lid holds it down: it carries pillars and fingers, each on
a spring tongue cut in the plate (the U shapes seen from outside). Closing the lid bends each tongue by half a
millimetre, which takes up the print's tolerances and keeps the parts from rattling.

- The board stands on four posts whose pins go through its holes, the 18650 cell underneath, USB-C behind a window.
- The GPS antenna lies on the ESP32's metal shield, ceramic side up, between four tabs of the lid.
- The LTE antenna stands along the front wall, in a slot at each end.
- The CAN module's screw terminal comes out in front of the board: it can be screwed with the board in place.
- The OBD cable drops into a groove of the end wall, open at the top. A finger of the lid holds it down, but does not stop
  a pull: glue it inside.

<img src="../docs/images/lid-inside.jpg" width="420" alt="The lid as it comes off the printer, strings not removed yet"> <img src="../docs/images/base-side.jpg" width="420" alt="The side of the base: USB-C window, ribs for the cable ties">

The photos show the box that was printed. It has one more seat, that nothing uses: the files no longer have it.

## Printing

| | |
|---|---|
| Material | PETG. PLA softens in a parked car in summer |
| Layers | 0.2 mm with a 0.4 mm nozzle. The spring tongues are exactly 8 layers thick |
| Supports | none |
| Walls | solid: enough perimeters to fill 2.4 mm walls, 100 % infill |
| Weight and time | base 66 g, 7 h; lid 46 g, 4 h 40 (slow settings) |

Remove the strings around the pins and in the slots before assembly. Try the board on its posts first: the pins are
3.1 mm in holes of 3.46 mm.

The order of assembly is in [docs/hardware.md](../docs/hardware.md#assembly).

## Changing it

```
python3 -m venv .venv && . .venv/bin/activate
pip install -r requirements.txt
python enclosure.py     # base.stl, lid.stl, assembly.stl
python preview.py       # the pictures below and the exploded view
```

With Python 3.9 to 3.12: two of the pinned libraries have no ready-made build for a later one.

`enclosure.py` models the space taken by every part, and checks it against the base, the closed lid and the other parts:
its first line must be `check: 0 error(s)`.

Parts differ from one seller to the next, even under the same name. Measure yours before printing, then change the
constants: `BUCK`, `CAN`, `CABLE_W`, `CABLE_T`, `CELL_D`. `PAD_TRIM` lengthens or shortens one finger of the lid,
when it presses too hard or not at all.

| ![Seen from above, lid removed](preview_top.png) | ![Sections](preview_sections.png) |
|---|---|
| Seen from above, lid removed | Sections |

![The underside of the lid](preview_lid.png)
