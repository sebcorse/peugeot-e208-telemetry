# -*- coding: utf-8 -*-
"""3D-printed enclosure of the e-2008 telemetry box (PETG, no supports). Printing and assembly: README.md.

Base + lid, closed by two 4.8 mm cable ties that wrap round the box and can also strap it to a harness under the
dashboard. A 45 degree notch on each long edge (base bottom, lid top) and a light rib each side of the tie on both
side faces keep each tie in place.

No screws, no glue: every part sits in a printed seat that holds it in x and y, and the closed lid holds it
down in z. The lid presses through spring tongues cut in its plate (U slots), each pushed up by PRELOAD when the
lid is closed: they take up the print tolerances and keep the parts from rattling.

Inside (top view, x along the box, y across, z up from the top of the floor):
  - back row: LilyGO T-A7670G (R2, L76K GPS) on 4 posts (each joined to its close walls by a full-height web)
    whose pins go through its holes, its 18650 underneath, ESP32 end towards x min, PY header (the one the wires
    are soldered to) facing the front row, USB-C through the back wall. Square lid pillars press around the holes
    and cap the pins;
  - GPS antenna lying on the ESP32 shield, centred by tabs under the lid and pressed by it;
  - front row: TPS5450 buck in a walled seat (lid finger on its coil), then the inline fuse holder standing
    between two 10 mm walls and end stops (lid pad on its cap); the flat OBD cable lies in a groove open to the
    top of the x-max end wall, a lid finger presses it and a tab of the lid closes the groove above it: once
    soldered, the cable lifts out with the parts;
  - LTE antenna standing against the front wall, its ends in two slots, the lid skirt above it;
  - SN65HVD230 module on ledges in corner stops, under the x-max end of the board, its screw terminal out in
    front of the board (screwed with the board in place) and pressed by a lid pad; header pins straightened
    up. No printed hooks: on an upright print they bend across the layers and break.

Board data: LilyGO's "T-A7670X-Board-3D.stp" (outline, holes, battery holder and the bump of its end contact under
the board), the T-A7670G R2 product photo (USB-C, power connector, switch, ESP32-WROVER position), then the real
board and parts.

Usage: python enclosure.py   (needs requirements.txt)
  -> base.stl, lid.stl (print orientation, centred), assembly.stl; checks every part against the box."""
import os
import numpy as np
import trimesh
from manifold3d import Manifold, set_circular_segments

set_circular_segments(64)
HERE = os.path.dirname(os.path.abspath(__file__))

# ---------------- box ----------------
WALL = 2.4                  # walls: multiple of the 0.4 nozzle line
FLOOR = 2.0
LID = 4.0                   # 2.0 was too flexible
IN_X, IN_Y, IN_Z = 116.0, 62.7, 34.0
SKIRT_H, SKIRT_T, SKIRT_GAP = 3.0, 1.2, 0.25      # lid skirt that drops inside the walls

# ---------------- lid locking ----------------
PRELOAD = 0.5               # each lid pad is pushed up this much by its part when the lid is closed
# Lengths corrected on the real parts, in mm, + = longer. The check keeps the nominal lid: these corrections are the
# measured difference between the model and the real parts.
PAD_TRIM = {"can_pad": -1.0}    # the pad on the CAN terminal pressed too hard
PLUG_TRIM = 1.5                 # the lid tab closing the cable groove of the end wall, down towards the cable:
                                # it closes the groove, it does not press the cable (the finger stays as drawn)
TONGUE_T = 1.6              # spring tongues, flush with the lid top (printed on the bed): 8 layers of 0.2
# On test prints 1.2 thick was too soft, 2.4 far too stiff. 1.6 thick, every tongue narrowed so that it is twice as
# stiff as the 1.2 one (stiffness goes with width x thickness^3).
TONGUE_W = (1.2 / TONGUE_T) ** 3 * 2.0      # width factor on the widths drawn for 1.2 mm tongues
TONGUE_S = 1.0              # width of the U slot around a tongue
TONGUE_L = 12.0             # from the pad centre to the tongue root
PETG_E = 2000.0             # MPa, printed PETG, for the spring force estimate
SEAT_GAP = 0.4              # clearance between a part and its seat walls

# ---------------- board (mm) ----------------
# Board frame: u across from the PY edge, t along from the ESP32 end.
PCB_L, PCB_W, PCB_T = 110.5, 33.07, 1.6
HOLES_UT = [(2.67, 2.63), (30.40, 2.63), (2.67, 108.19), (30.40, 108.19)]   # 3.46 mm
POST_H = 22.0               # height of the PCB underside above the floor (battery below)
POST_D, POST_BASE_D = 6.0, 9.0
POST_WEB = 7.0              # a post nearer a wall than this is joined to it over its full height (web POST_D wide)
PIN_D, PIN_UP = 3.1, 2.0    # pins on the posts, through the holes, sticking out above the PCB
PILLAR_D, SOCKET_D, SOCKET_DEPTH = 5.5, 3.8, 2.8   # lid pillars: press the free ring round a hole, cap the pin
PILLAR_FOOT = 3.0           # the pillars are square above a round foot of this height: the parts
                            # close to the holes (buttons, SMD, WROVER antenna edge) are lower than 2.6
BX0 = 2.0                   # x of the ESP32 end (t = 0); the WROVER antenna overhangs it by 0.5
BY0 = 27.5                  # y of the PY edge (u = 0). Top view: ESP32 left, PY front (a rotation, no mirror)


def bx(t):
    return BX0 + t


def by(u):
    return BY0 + u


PCB_TOP = POST_H + PCB_T
TOP_COMP = 6.0              # tallest part on top of the PCB (PH2.0 header); wires soldered on PY: up to ~5
ESP32_TOP = PCB_TOP + 3.3   # ESP32-WROVER shield (Espressif: 3.3 mm)
USBC_T, USBC_U, USBC_H = (57.7, 68.1), (27.2, 34.5), 3.2       # from the R2 photo, protrudes 1.4 past PX
USB_WIN_X, USB_WIN_Z = 14.0, 8.4                                 # window for the cable's plug overmould
JST_T = (55.2, 61.2)        # PH2.0 power plug (LilyGO: SOLAR_IN) on the PY edge, takes the buck 5 V; plugged from the front: keep 12 mm free
SW_T = (46.7, 52.7)         # battery switch on the PY edge
BATT_HOLDER_UT = (6.7, 27.7, 14.4, 91.4)       # under the PCB, 15 mm deep without the cell
BATT_BUMP_UT = (14.0, 19.0, 91.4, 98.0)        # end contact of the holder, 3 mm under the PCB (STEP)
CELL_D = 18.7               # 18650 (protected cells up to 18.7)
CELL_RIBS_X = (35.0, 75.0)  # two ribs on the floor, 0.3 mm under the cell: it cannot leave its clips
GPS_UT = (-3.5, 2.6, 11.5, 38.0)               # L76K module hanging under the PY edge
GPS_DROP = 19.0
GPS_ANT = dict(x0=11.0, x1=36.3, y0=32.5, y1=57.8, t=6.5)    # active patch 25.3 x 25.3, on the ESP32 shield
GPS_TAB_E = 1.2 * 1.3       # tabs round the antenna: 1.2 was too thin
GPS_TAB_GRIP = 6.0          # height of the antenna's side they cover
GPS_TAB_CLEAR = 0.8         # the tab over the ESP32 shield stays this far above it (lid closed)
GPS_TAB_GAP = 0.1           # clearance antenna-tab: with SEAT_GAP the antenna was held badly

# ---------------- bought parts (measured, or from the listings) ----------------
FUSE = dict(x0=61.0, x1=101.0, yc=12.0)          # inline ATO holder: 40 long with its wire bosses
FUSE_BODY_W, FUSE_BODY_H = 15.6, 15.2           # 15 measured with a caliper
FUSE_CAP_L, FUSE_CAP_W, FUSE_CAP_TOP = 24.5, 19.5, 31.2
FUSE_BOSS_L, FUSE_BOSS_D = 6.0, 8.5
FUSE_RAIL_H, FUSE_RAIL_T = 10.0, 3.6   # walls along its body
FUSE_STOP_H = 3.0           # end stops beside the wire bosses
BUCK = dict(x0=15.85, x1=55.85, y0=2.05, y1=23.05, h=7.0)  # TPS5450 module 40 x 21 (listing), PCB on the floor
BUCK_GAP = 0.35             # its seat: 40.7 x 21.7 inside
BUCK_RES = dict(x0=55.85, x1=59.0, y0=10.6, y1=13.6)      # 10 k between EN and GND, past the PCB end
BUCK_COIL = dict(x0=22.8, x1=33.8, y0=10.1, y1=21.6)      # tallest part (top = BUCK h): the lid finger presses it
BUCK_WALL_H = 2.6
CAN = dict(x0=94.6, x1=105.8, y0=22.2, y1=51.0)          # VP230 PCB 11.2 x 28.8, terminal front, pins back
# Measured on the module, 11.2 x 28.8 without the pins (listings say 10.24 x 23.24), the screw terminal on the PCB.
# Far enough forward for the terminal to be out in front of the board (y < 27.5): the lid presses it, and it can be
# screwed with the board in place. The battery holder ends 1 mm from its x0 side.
CAN_TAILS = 2.0             # through-hole pins under its PCB
CAN_FLOOR = CAN_TAILS + 0.4 # PCB underside, on ledges: the pins stay 0.4 off the floor
CAN_LEDGE_Y = (CAN["y0"] + 10.0, CAN["y1"] - 4.0)       # under the long edges, clear of the solder tails at both ends
CAN_TERM = dict(y0=CAN["y0"], y1=CAN["y0"] + 8.5, top=CAN_FLOOR - CAN_TAILS + 13.0)  # 13 high from
# the tips of the pins under the PCB to the top of the terminal
CAN_PINS = dict(y0=CAN["y1"] - 2.6, y1=CAN["y1"] + 1.0, top=CAN_FLOOR + 1.6 + 9.5)  # header pins straightened up
CAN_STOP_H = CAN_FLOOR + 1.2  # the stops hold 1.2 of the PCB edge
STOP_T, STOP_L = 1.2, 3.0

# ---------------- front wall: LTE antenna ----------------
LTE = dict(x0=2.75, x1=113.25, z0=10.0, z1=29.9)   # rigid antenna 110.5 x 19.9, up to 1 mm thick
LTE_GAP = 1.3               # slot between the wall and the end ribs
LTE_RIB_TOP = IN_Z - SKIRT_H - 0.4

# ---------------- OBD cable entry (flat cable 8.2 x 3) ----------------
CABLE_W, CABLE_T = 8.2, 3.0
SLOT_W, SLOT_T = CABLE_W + 0.8, CABLE_T + 0.8
CABLE_Y, CABLE_Z = 8.0, 1.5               # slot centre y, cable underside z (on a sill)
SILL_X0 = IN_X - 9.0                       # the sill under the cable, behind the end wall
CABLE_FINGER_X = 111.5                     # lid finger on the cable
PLUG_GAP = 0.25                            # lid tab in the groove, above the cable

# ---------------- closing ties ----------------
TIE_X = (25.0, IN_X - 25.0)
GROOVE_W = 5.4              # width of a tie's notches (4.8 tie); nothing of a tongue under its path on the lid
TIE_CHAMFER = 2.0           # legs of the 45 degree notch on each long edge
TIE_RIB_W, TIE_RIB_H = 1.2, 1.0     # light ribs (added, not cut) each side of a tie on the two side faces


def box(x0, x1, y0, y1, z0, z1):
    return Manifold.cube([x1 - x0, y1 - y0, z1 - z0]).translate([x0, y0, z0])


def cyl_z(x, y, z0, z1, d, d_top=None):
    return Manifold.cylinder(z1 - z0, d / 2, (d_top if d_top else d) / 2).translate([x, y, z0])


def cyl_x(x0, x1, y, z, d):
    return Manifold.cylinder(x1 - x0, d / 2).rotate([0, 90, 0]).translate([x0, y, z])


def stops(m, h, gap=SEAT_GAP):
    """Four L-shaped corner stops around a module on the floor."""
    x0, y0 = m["x0"] - gap, m["y0"] - gap
    x1, y1 = m["x1"] + gap, m["y1"] + gap
    e, l = STOP_T, STOP_L
    r = Manifold()
    for (cx, sx) in ((x0, -1), (x1, 1)):
        for (cy, sy) in ((y0, -1), (y1, 1)):
            r += box(min(cx, cx + sx * e), max(cx, cx + sx * e), min(cy - sy * l, cy + sy * e), max(cy - sy * l, cy + sy * e), 0, h)
            r += box(min(cx - sx * l, cx + sx * e), max(cx - sx * l, cx + sx * e), min(cy, cy + sy * e), max(cy, cy + sy * e), 0, h)
    return r


# ---------------- what the lid presses ----------------
def tongue(x, y, d, w, half):
    """Spring tongue for a pad centred on (x, y). d: direction of the root ('+x', '-x', '+y', '-y');
    w: tongue width; half: pad half-size along the tongue. Returns the tongue and slot rectangles."""
    a, s = d[1], (1 if d[0] == "+" else -1)
    c, o = (x, y) if a == "x" else (y, x)
    free, root = c - s * (half + 0.5), c + s * TONGUE_L
    lo, hi = min(free, root), max(free, root)
    olo, ohi = (lo - TONGUE_S, hi) if s > 0 else (lo, hi + TONGUE_S)
    t = (lo, hi, o - w / 2, o + w / 2)
    u = (olo, ohi, o - w / 2 - TONGUE_S, o + w / 2 + TONGUE_S)
    if a == "y":
        t, u = (t[2], t[3], t[0], t[1]), (u[2], u[3], u[0], u[1])
    return dict(rect=t, outer=u, root=(a, root), w=w)


def lid_pads(trims=True):
    """Every lid pad: name, its tongue, the top of what it presses, and the pad solid (free state, lid closed).
    trims=False: nominal pads, without the PAD_TRIM corrections (for the check)."""
    ztongue = IN_Z + LID - TONGUE_T + 0.05
    trim = (lambda n: PAD_TRIM.get(n, 0.0)) if trims else (lambda n: 0.0)
    pads = []
    w = 7.0 * TONGUE_W          # pillars and buck finger: square, as wide as their tongue
    for (u, t) in HOLES_UT:
        x, y = bx(t), by(u)
        zb = PCB_TOP - PRELOAD
        p = cyl_z(x, y, zb, zb + PILLAR_FOOT + 0.01, PILLAR_D) + \
            box(x - w / 2, x + w / 2, y - w / 2, y + w / 2, zb + PILLAR_FOOT, ztongue)
        p -= cyl_z(x, y, zb - 0.1, zb + SOCKET_DEPTH, SOCKET_D) + \
            cyl_z(x, y, zb - 0.01, zb + 0.6, SOCKET_D + 1.0, SOCKET_D)
        pads.append(("pillar_%.0f_%.0f" % (u, t), tongue(x, y, "-y", w, w / 2), PCB_TOP, p))
    # buck: finger on the coil, its tongue just clear of the tie groove (x >= 27.7)
    fx, fy = 30.75, (BUCK_COIL["y0"] + BUCK_COIL["y1"]) / 2
    pads.append(("buck_finger", tongue(fx, fy, "+y", w, w / 2), BUCK["h"],
                 box(fx - w / 2, fx + w / 2, fy - w / 2, fy + w / 2, BUCK["h"] - PRELOAD, ztongue)))
    # fuse holder: pad on the cap (it also keeps the cap shut)
    cx = (FUSE["x0"] + FUSE["x1"]) / 2
    pads.append(("fuse_pad", tongue(cx, FUSE["yc"], "-x", 9.0 * TONGUE_W, 4.0), FUSE_CAP_TOP,
                 box(cx - 4.0, cx + 4.0, FUSE["yc"] - 4.0, FUSE["yc"] + 4.0, FUSE_CAP_TOP - PRELOAD, ztongue)))
    # CAN module: pad on the front of its screw terminal, in front of the board's PY edge (0.5 clear of it)
    cx, cy = (CAN["x0"] + CAN["x1"]) / 2, min((CAN_TERM["y0"] + CAN_TERM["y1"]) / 2, by(0) - 0.5 - w / 2)
    top = CAN_TERM["top"]
    pads.append(("can_pad", tongue(cx, cy, "+y", w, w / 2), top,
                 box(cx - w / 2, cx + w / 2, cy - w / 2, cy + w / 2, top - PRELOAD - trim("can_pad"), ztongue)))
    # OBD cable: finger on it, just inside the end wall
    cx, top = CABLE_FINGER_X, CABLE_Z + CABLE_T
    pads.append(("cable_finger", tongue(cx, CABLE_Y, "-x", w, w / 2), top,
                 box(cx - w / 2, cx + w / 2, CABLE_Y - w / 2, CABLE_Y + w / 2, top - PRELOAD - trim("cable_finger"),
                     ztongue)))
    # GPS antenna: one pad where the ESP32 shield is under it, left of the tie
    gx, gy = 16.5, (GPS_ANT["y0"] + GPS_ANT["y1"]) / 2
    top = ESP32_TOP + GPS_ANT["t"]
    pads.append(("gps_pad", tongue(gx, gy, "-y", 7.0 * TONGUE_W, 2.5), top,
                 box(gx - 2.5, gx + 2.5, gy - 2.5, gy + 2.5, top - PRELOAD, ztongue)))
    return pads


def gps_tabs():
    """Four tabs under the lid around the GPS antenna (one per side, clear of the tongues and of its cable)."""
    g, c, e = GPS_ANT, GPS_TAB_GAP, GPS_TAB_E
    z0 = ESP32_TOP + g["t"] - GPS_TAB_GRIP
    z1 = max(z0, ESP32_TOP + GPS_TAB_CLEAR)     # the first tab stands over the ESP32 shield, the others over low parts
    return [(g["x0"] - c - e, g["x0"] - c, 37.0, 43.0, z1),
            (g["x1"] + c, g["x1"] + c + e, 42.0, 48.0, z0),
            (13.0, 19.0, g["y0"] - c - e, g["y0"] - c, z0),
            (18.0, 28.0, g["y1"] + c, g["y1"] + c + e, z0)]


def tongue_force(w):
    k = PETG_E * w * TONGUE_T ** 3 / (4 * TONGUE_L ** 3)
    return k, k * PRELOAD, 3 * PETG_E * TONGUE_T * PRELOAD / (2 * TONGUE_L ** 2)


# ---------------- printed parts ----------------
def base():
    m = box(-WALL, IN_X + WALL, -WALL, IN_Y + WALL, -FLOOR, IN_Z) - box(0, IN_X, 0, IN_Y, 0, IN_Z + 1)
    inner = box(0, IN_X, 0, IN_Y, -0.01, IN_Z)
    # board posts: flared foot, pin through the board hole, chamfered tip
    for (u, t) in HOLES_UT:
        x, y = bx(t), by(u)
        ztip = PCB_TOP + PIN_UP
        p = cyl_z(x, y, 0, 3.0, POST_BASE_D, POST_D) + cyl_z(x, y, 0, POST_H, POST_D)
        p += cyl_z(x, y, POST_H - 0.5, ztip - 0.5, PIN_D) + cyl_z(x, y, ztip - 0.5, ztip, PIN_D, PIN_D - 1.0)
        # web to each close wall (it stiffens both), corner filled when two walls are close
        r = POST_D / 2
        wx = [w for w in (0.0, IN_X) if abs(w - x) < POST_WEB]
        wy = [w for w in (0.0, IN_Y) if abs(w - y) < POST_WEB]
        for w in wx:
            p += box(min(w, x), max(w, x), y - r, y + r, 0, POST_H)
        for w in wy:
            p += box(x - r, x + r, min(w, y), max(w, y), 0, POST_H)
        for w in wx:
            for v in wy:
                p += box(min(w, x), max(w, x), min(v, y), max(v, y), 0, POST_H)
        m += p ^ inner
    # buck: walls along both long sides, corner stops at the ends (wires, and the resistor past x1)
    b, g = BUCK, BUCK_GAP
    m += stops(b, BUCK_WALL_H, g)
    lo = b["y0"] - g - STOP_T
    lo = -0.5 if lo < 1.0 else lo       # front wall joined to the box wall: no thin slit between them
    for (y0, y1) in ((lo, b["y0"] - g), (b["y1"] + g, b["y1"] + g + STOP_T)):
        m += box(b["x0"] - g - STOP_T, b["x1"] + g + STOP_T, y0, y1, 0, BUCK_WALL_H) ^ inner
    # transceiver: ledges under its long edges, corner stops
    c = CAN
    for (x0, x1) in ((c["x0"], c["x0"] + 1.2), (c["x1"] - 1.2, c["x1"])):
        m += box(x0, x1, CAN_LEDGE_Y[0], CAN_LEDGE_Y[1], 0, CAN_FLOOR)
    m += stops(c, CAN_STOP_H) ^ inner
    # fuse holder: two walls along its body, end stops beside the wire bosses
    fx0, fx1 = FUSE["x0"] + FUSE_BOSS_L + 2.0, FUSE["x1"] - FUSE_BOSS_L - 2.0
    for s in (-1, 1):
        y = FUSE["yc"] + s * (FUSE_BODY_W / 2 + 0.4)
        y0, y1 = min(y, y + s * FUSE_RAIL_T), max(y, y + s * FUSE_RAIL_T)
        if y0 < 1.0:            # joined to the front wall (no thin slit), 0.5 under the LTE antenna that stands there
            y0 = -0.5
        r = box(fx0, fx1, y0, y1, 0, FUSE_RAIL_H) ^ inner
        m += r - box(fx0 - 1, fx1 + 1, -1, LTE_GAP + 0.2, FUSE_RAIL_H - 0.5, FUSE_RAIL_H + 1)
    yb0, yb1 = FUSE["yc"] - FUSE_BODY_W / 2, FUSE["yc"] + FUSE_BODY_W / 2
    for (x0, x1) in ((FUSE["x0"] + FUSE_BOSS_L - SEAT_GAP - STOP_T, FUSE["x0"] + FUSE_BOSS_L - SEAT_GAP),
                     (FUSE["x1"] - FUSE_BOSS_L + SEAT_GAP, FUSE["x1"] - FUSE_BOSS_L + SEAT_GAP + STOP_T)):
        for (y0, y1) in ((yb0, yb0 + 3.1), (yb1 - 3.1, yb1)):
            m += box(x0, x1, y0, y1, 0, FUSE_STOP_H)
    # 18650: two ribs under the cell
    yc = by((BATT_HOLDER_UT[0] + BATT_HOLDER_UT[1]) / 2)
    hr = POST_H - 1.0 - CELL_D - 0.3
    for x in CELL_RIBS_X:
        m += box(x - 0.6, x + 0.6, yc - 5.0, yc + 5.0, 0, hr)
    # LTE antenna: a slot at each end of the front wall, the antenna standing on a ledge
    for (x0, x1) in ((0, LTE["x0"] + 3.0), (LTE["x1"] - 3.0, IN_X)):
        m += box(x0, x1, 0, LTE_GAP + 1.2, 0, LTE["z0"]) + box(x0, x1, LTE_GAP, LTE_GAP + 1.2, 0, LTE_RIB_TOP)
    # USB-C window in the back wall
    ux = (bx(USBC_T[0]) + bx(USBC_T[1])) / 2
    uz = PCB_TOP + USBC_H / 2
    m -= box(ux - USB_WIN_X / 2, ux + USB_WIN_X / 2, IN_Y - 1, IN_Y + WALL + 1, uz - USB_WIN_Z / 2, uz + USB_WIN_Z / 2)
    # OBD cable: sill, groove open to the top of the x-max wall (the cable drops in, the lid closes it)
    m += box(SILL_X0, IN_X, CABLE_Y - SLOT_W / 2 - 1.0, CABLE_Y + SLOT_W / 2 + 1.0, 0, CABLE_Z)
    m -= box(IN_X - 0.5, IN_X + WALL + 1, CABLE_Y - SLOT_W / 2, CABLE_Y + SLOT_W / 2, CABLE_Z - 0.4, IN_Z + 1)
    # closing ties: a notch on both bottom edges, a light rib each side of the tie on both side faces
    for xc in TIE_X:
        for y in (-WALL, IN_Y + WALL):
            m -= tie_notch(xc, y, -FLOOR)
        for x0 in (xc - GROOVE_W / 2 - TIE_RIB_W, xc + GROOVE_W / 2):
            m += box(x0, x0 + TIE_RIB_W, -WALL - TIE_RIB_H, -WALL + 0.01, -FLOOR, IN_Z)
            m += box(x0, x0 + TIE_RIB_W, IN_Y + WALL - 0.01, IN_Y + WALL + TIE_RIB_H, -FLOOR, IN_Z)
    return m


def tie_notch(xc, y, z):
    """45 degree notch on the long edge of the box at (y, z), GROOVE_W wide, legs TIE_CHAMFER."""
    a = TIE_CHAMFER * 2 ** 0.5
    return Manifold.cube([GROOVE_W, a, a], True).rotate([45, 0, 0]).translate([xc, y, z])


def lid(with_pads=True, trims=True):
    """In the closed-box frame, tongues in their free state: plate from IN_Z to IN_Z + LID, skirt inside the walls.
    with_pads=False: only the rigid parts (plate, skirt, GPS tabs), to check them where they really are, lid closed.
    trims=False: nominal lid, without the PAD_TRIM and PLUG_TRIM corrections."""
    pads = lid_pads(trims)
    m = box(-WALL, IN_X + WALL, -WALL, IN_Y + WALL, IN_Z, IN_Z + LID)
    outer = box(SKIRT_GAP, IN_X - SKIRT_GAP, SKIRT_GAP, IN_Y - SKIRT_GAP, IN_Z - SKIRT_H, IN_Z + 0.01)
    hole = box(SKIRT_GAP + SKIRT_T, IN_X - SKIRT_GAP - SKIRT_T, SKIRT_GAP + SKIRT_T, IN_Y - SKIRT_GAP - SKIRT_T,
               IN_Z - SKIRT_H - 1, IN_Z + 1)
    skirt = outer - hole
    for (_, tg, _, _) in pads:          # the skirt stops where a tongue comes close to a wall (no thin sliver)
        x0, x1, y0, y1 = tg["outer"]
        skirt -= box(x0 - 1.5, x1 + 1.5, y0 - 1.5, y1 + 1.5, IN_Z - SKIRT_H - 1, IN_Z + 0.02)
    m += skirt
    for xc in TIE_X:
        for y in (-WALL, IN_Y + WALL):
            m -= tie_notch(xc, y, IN_Z + LID)
    for (_, tg, _, solid) in pads:
        x0, x1, y0, y1 = tg["rect"]
        a, root = tg["root"]
        ox0, ox1, oy0, oy1 = tg["outer"]
        if a == "x":            # tongue box pushed past the root so the U slot has no sliver there
            tx0, tx1 = (x0 - 1, x1) if root == x0 else (x0, x1 + 1)
            ty0, ty1 = y0, y1
        else:
            ty0, ty1 = (y0 - 1, y1) if root == y0 else (y0, y1 + 1)
            tx0, tx1 = x0, x1
        m -= box(ox0, ox1, oy0, oy1, IN_Z - 1, IN_Z + LID + 1) - box(tx0, tx1, ty0, ty1, IN_Z - 2, IN_Z + LID + 2)
        m -= box(x0, x1, y0, y1, IN_Z - 1, IN_Z + LID - TONGUE_T)
        if with_pads:
            m += solid
    for (x0, x1, y0, y1, z0) in gps_tabs():
        m += box(x0, x1, y0, y1, z0, IN_Z + 0.05)
    # tab closing the cable groove of the end wall, drawn 1 mm above the cable, PLUG_TRIM lower on the real parts
    m += box(IN_X, IN_X + WALL, CABLE_Y - SLOT_W / 2 + PLUG_GAP, CABLE_Y + SLOT_W / 2 - PLUG_GAP,
             CABLE_Z + CABLE_T + 1.0 - (PLUG_TRIM if trims else 0.0), IN_Z + 0.05)
    return m


def fuse_holder():
    x0, x1, yc = FUSE["x0"], FUSE["x1"], FUSE["yc"]
    xm = (x0 + x1) / 2
    r = cyl_x(x0, x0 + FUSE_BOSS_L, yc, FUSE_BOSS_D / 2, FUSE_BOSS_D) + cyl_x(x1 - FUSE_BOSS_L, x1, yc, FUSE_BOSS_D / 2, FUSE_BOSS_D)
    r += box(x0 + FUSE_BOSS_L, x1 - FUSE_BOSS_L, yc - FUSE_BODY_W / 2, yc + FUSE_BODY_W / 2, 0, FUSE_BODY_H)
    r += box(xm - FUSE_CAP_L / 2, xm + FUSE_CAP_L / 2, yc - FUSE_CAP_W / 2, yc + FUSE_CAP_W / 2, FUSE_BODY_H, FUSE_CAP_TOP)
    return r


def envelopes():
    """Space taken by every part (conservative), to check against the box."""
    g = {}
    x0, x1 = bx(0) - 0.5, bx(PCB_L)
    holes, free = Manifold(), Manifold()
    sq = 7.0 * TONGUE_W + 0.7
    for (u, t) in HOLES_UT:
        x, y = bx(t), by(u)
        holes += cyl_z(x, y, POST_H - 1, PCB_TOP + 1, 3.46)
        free += cyl_z(x, y, PCB_TOP - 1, PCB_TOP + TOP_COMP + 1, PILLAR_D + 0.7)
        # around the round foot, parts up to 2.6 only (checked on photos of the board)
        free += box(x - sq / 2, x + sq / 2, y - sq / 2, y + sq / 2, PCB_TOP + 2.6, PCB_TOP + TOP_COMP + 1)
    # under the GPS tabs: the ESP32 shield under the first one, parts up to 3.0 under the others (photos of the board)
    for i, (tx0, tx1, ty0, ty1, _) in enumerate(gps_tabs()):
        free += box(tx0 - 0.3, tx1 + 0.3, ty0 - 0.3, ty1 + 0.3, ESP32_TOP if i == 0 else PCB_TOP + 3.0,
                    PCB_TOP + TOP_COMP + 1)
    g["pcb"] = box(x0, x1, by(0), by(PCB_W), POST_H, PCB_TOP) - holes
    g["top_parts"] = box(x0, x1, by(0), by(PCB_W), PCB_TOP, PCB_TOP + TOP_COMP) - free
    g["usbc"] = box(bx(USBC_T[0]), bx(USBC_T[1]), by(USBC_U[0]), by(USBC_U[1]), PCB_TOP, PCB_TOP + USBC_H)
    g["jst_plug"] = box(bx(JST_T[0]), bx(JST_T[1]), by(0) - 12.0, by(4.8), PCB_TOP, PCB_TOP + 6.0)
    g["switch"] = box(bx(SW_T[0]), bx(SW_T[1]), by(0) - 1.7, by(1.5), PCB_TOP - 1.0, PCB_TOP + 3.5)
    u0, u1, t0, t1 = BATT_HOLDER_UT
    g["batt_holder"] = box(bx(t0), bx(t1), by(u0), by(u1), POST_H - 15.0, POST_H)
    bu0, bu1, bt0, bt1 = BATT_BUMP_UT
    g["batt_bump"] = box(bx(bt0), bx(bt1), by(bu0), by(bu1), POST_H - 3.0, POST_H)
    zc = POST_H - 1.0 - CELL_D / 2
    g["cell"] = cyl_x(bx(t0) + 6.0, bx(t0) + 6.0 + 65.5, by((u0 + u1) / 2), zc, CELL_D)
    u0, u1, t0, t1 = GPS_UT
    g["gps"] = box(bx(t0), bx(t1), by(u0), by(u1), POST_H - GPS_DROP, POST_H)
    a = GPS_ANT
    g["gps_ant"] = box(a["x0"], a["x1"], a["y0"], a["y1"], ESP32_TOP, ESP32_TOP + a["t"])
    g["fuse"] = fuse_holder()
    b = BUCK
    g["buck"] = box(b["x0"], b["x1"], b["y0"], b["y1"], 0, b["h"]) + \
        box(BUCK_RES["x0"], BUCK_RES["x1"], BUCK_RES["y0"], BUCK_RES["y1"], 0.4, 2.6)
    c, ct, cp, zp = CAN, CAN_TERM, CAN_PINS, CAN_FLOOR + 1.6
    g["can"] = box(c["x0"], c["x1"], c["y0"], c["y1"], CAN_FLOOR, zp + 2.6) + \
        box(c["x0"], c["x1"], ct["y0"], ct["y1"], zp, ct["top"]) + \
        box(c["x0"] + 0.4, c["x1"] - 0.4, cp["y0"], cp["y1"], zp, cp["top"]) + \
        box(c["x0"], c["x1"], c["y0"], CAN_LEDGE_Y[0] - 0.3, CAN_FLOOR - CAN_TAILS, CAN_FLOOR) + \
        box(c["x0"], c["x1"], CAN_LEDGE_Y[1] + 0.3, c["y1"], CAN_FLOOR - CAN_TAILS, CAN_FLOOR)
    g["lte"] = box(LTE["x0"], LTE["x1"], 0.15, 1.15, LTE["z0"], LTE["z1"])
    g["cable"] = box(SILL_X0, IN_X + WALL + 5, CABLE_Y - CABLE_W / 2, CABLE_Y + CABLE_W / 2, CABLE_Z, CABLE_Z + CABLE_T)
    return g


LOOSE = ["fuse", "buck", "can", "lte", "cable"]


def check(b, l):
    """Parts against the base, the lid lifted by its preload (pads just touching) and each other."""
    errors = []
    env = envelopes()
    lid_up = lid(trims=False).translate([0, 0, PRELOAD + 0.05])   # nominal pads: see PAD_TRIM
    for name, g in env.items():
        for piece, p in (("base", b), ("lid", lid_up)):
            v = (g ^ p).volume()
            if v > 0.01:
                errors.append("%s hits the %s (%.2f mm3)" % (name, piece, v))
    # rigid parts of the lid (GPS tabs, skirt) where they really are: lid closed, not lifted
    rigid = lid(with_pads=False, trims=False)
    for name, g in env.items():
        v = (g ^ rigid).volume()
        if v > 0.01:
            errors.append("%s hits the closed lid (%.2f mm3)" % (name, v))
    # the lid itself against the base: rigid parts closed, pads just touching
    for what, piece in (("closed lid", rigid), ("lid pads", lid_up)):
        v = (piece ^ b).volume()
        if v > 0.01:
            errors.append("%s hits the base (%.2f mm3)" % (what, v))
    board = [k for k in env if k not in LOOSE]
    for i, a in enumerate(LOOSE):
        for k in LOOSE[i + 1:] + board:
            v = (env[a] ^ env[k]).volume()
            if v > 0.01:
                errors.append("%s hits %s (%.2f mm3)" % (a, k, v))
    # lid: tongues clear of each other, of the GPS tabs and of the ties' path
    pads = lid_pads()
    rects = [(n, tg["outer"]) for (n, tg, _, _) in pads]
    over = lambda r, s: r[0] < s[1] and s[0] < r[1] and r[2] < s[3] and s[2] < r[3]
    for i, (n, r) in enumerate(rects):
        for (k, s) in rects[i + 1:]:
            if over(r, s):
                errors.append("tongues %s and %s overlap" % (n, k))
        for (x0, x1, y0, y1, _) in gps_tabs():
            if over(r, (x0 - 0.3, x1 + 0.3, y0 - 0.3, y1 + 0.3)):
                errors.append("tongue %s too close to a GPS tab" % n)
        if not (0 <= r[0] and r[1] <= IN_X and 0 <= r[2] and r[3] <= IN_Y):
            errors.append("tongue %s leaves the cavity" % n)
    for (n, tg, _, _) in pads:
        for xc in TIE_X:
            if over(tg["rect"], (xc - GROOVE_W / 2, xc + GROOVE_W / 2, -WALL, IN_Y + WALL)):
                errors.append("tongue %s under a tie" % n)
    return errors


def to_trimesh(m):
    me = m.to_mesh()
    return trimesh.Trimesh(np.asarray(me.vert_properties)[:, :3], np.asarray(me.tri_verts), process=True)


def centred(t):
    b = t.bounds
    t.apply_translation([-(b[0][0] + b[1][0]) / 2, -(b[0][1] + b[1][1]) / 2, -b[0][2]])
    return t


def flipped(t):
    t = t.copy()
    t.apply_transform(trimesh.transformations.rotation_matrix(np.pi, [1, 0, 0]))
    return centred(t)


if __name__ == "__main__":
    b, l = base(), lid()
    tb, tl = to_trimesh(b), to_trimesh(l)
    for name, t in (("base", tb), ("lid", tl)):
        assert t.is_watertight, name + " not watertight"
    errors = check(b, l)
    for e in errors:
        print("ERROR:", e)
    print("check: %d error(s)" % len(errors))
    for w in (7.0 * TONGUE_W, 9.0 * TONGUE_W):
        k, f, s = tongue_force(w)
        print("tongue %.1f mm wide: %.1f N/mm, %.1f N at %.1f mm, %.0f MPa" % (w, k, f, PRELOAD, s))
    print("cell %.1f mm above the floor, %.1f above the ribs | fuse cap %.1f mm under the lid | GPS antenna top %.1f"
          % (POST_H - 1.0 - CELL_D, 0.3, IN_Z - FUSE_CAP_TOP, ESP32_TOP + GPS_ANT["t"]))
    print("transceiver: %.1f mm from the battery holder, its terminal %.1f in front of the board; lid pad %.1f long"
          % (CAN["x0"] - bx(BATT_HOLDER_UT[3]), by(0) - CAN_TERM["y0"],
             IN_Z + LID - TONGUE_T - CAN_TERM["top"] + PRELOAD + PAD_TRIM["can_pad"]))
    print("trims from the real parts: " + ", ".join("%s %+.1f mm" % kv for kv in PAD_TRIM.items())
          + ", cable groove tab %+.1f mm" % PLUG_TRIM)
    trimesh.util.concatenate([tb, tl]).export(os.path.join(HERE, "assembly.stl"))
    centred(tb.copy()).export(os.path.join(HERE, "base.stl"))
    flipped(tl).export(os.path.join(HERE, "lid.stl"))
    print("cavity %.1f x %.1f x %.1f | outside %.1f x %.1f x %.1f mm" % (
        IN_X, IN_Y, IN_Z, IN_X + 2 * WALL, IN_Y + 2 * WALL, FLOOR + IN_Z + LID))
    print("volumes: base %.1f cm3, lid %.1f cm3" % (tb.volume / 1000, tl.volume / 1000))
