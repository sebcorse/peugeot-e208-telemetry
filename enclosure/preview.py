# -*- coding: utf-8 -*-
"""Pictures of the enclosure, drawn from the model of enclosure.py: exploded view, top view of the open base with
the space of every part, lid from below (spring tongues, pads, tabs) and two cross-sections.
Usage: python preview.py   (needs requirements.txt)
  -> preview_exploded.png, preview_top.png, preview_lid.png, preview_sections.png"""
import os
import numpy as np
import matplotlib
matplotlib.use("Agg")
import matplotlib.colors
import matplotlib.pyplot as plt
import enclosure as E

HERE = os.path.dirname(os.path.abspath(__file__))
COLOURS = {"pcb": "#1f6f50", "top_parts": "#3f9b74", "usbc": "#b0b8c0", "jst_plug": "#f2f2f2", "switch": "#444",
           "batt_holder": "#333", "cell": "#3a6fd8", "gps": "#c9302c", "fuse": "#222", "buck": "#2b4a7a",
           "can": "#2b6f7a", "cable": "#555", "batt_bump": "#333", "gps_ant": "#d8cfb4", "lte": "#c3ccd2"}
LABELS = {"pcb": "LilyGO board", "cell": "18650, under the board", "gps": "GPS module, under the board", "fuse": "fuse holder",
          "buck": "5 V buck", "can": "CAN\nmodule", "cable": "OBD cable", "usbc": "USB-C", "jst_plug": "power plug",
          "switch": "switch", "gps_ant": "GPS antenna", "lte": "LTE antenna"}
PRESSES = {"buck_finger": "5 V buck", "fuse_pad": "fuse holder", "can_pad": "CAN module", "cable_finger": "OBD cable",
           "gps_pad": "GPS antenna"}
LABEL_AT = {"pcb": (92, 58.2), "lte": (58, -1.25), "cell": (66, 44.6), "jst_plug": (60.2, 25.2)}


def env_meshes():
    return {n: E.to_trimesh(g) for n, g in E.envelopes().items()}


# ---------------- exploded view ----------------
def parts():
    """What the box holds, simplified: (name, solid, colour, lift). The board's top is from photos of it."""
    bx, by, z = E.bx, E.by, E.PCB_TOP
    env = E.envelopes()
    b, c = E.BUCK, E.CAN
    on_board = [("esp32", E.box(bx(4.5), bx(30), by(8.6), by(25), z, z + 3.3), "#aeb4ba"),
                ("modem", E.box(bx(77.6), bx(102.4), by(5.1), by(28.9), z, z + 2.4), "#e4e8ea"),
                ("sim", E.box(bx(61.2), bx(73.4), by(2.3), by(16.6), z, z + 1.5), "#9aa3ab"),
                ("jst", E.box(bx(54.9), bx(61.5), by(-1.2), by(4.7), z, z + 6.0), "#efe3cf"),
                ("usbc", env["usbc"], "#c2c8cd"), ("switch", env["switch"], "#3a3f44")]
    r = [("base", E.base(), "#c9d3da", 0), ("lid", E.lid(), "#dfb263", 188)]
    r += [("lte", env["lte"], "#e9e4d6", 24), ("fuse", E.fuse_holder(), "#3b4046", 62),
          ("cable", E.box(E.SILL_X0 - 6, E.IN_X + 30, E.CABLE_Y - E.CABLE_W / 2, E.CABLE_Y + E.CABLE_W / 2,
                          E.CABLE_Z, E.CABLE_Z + E.CABLE_T), "#50565c", 62),
          ("buck", E.box(b["x0"], b["x1"], b["y0"], b["y1"], 0, 1.6), "#2b4a7a", 62),
          ("coil", E.box(E.BUCK_COIL["x0"], E.BUCK_COIL["x1"], E.BUCK_COIL["y0"], E.BUCK_COIL["y1"], 1.6, b["h"]), "#8f979e", 62),
          ("can", E.box(c["x0"], c["x1"], c["y0"], c["y1"], E.CAN_FLOOR, E.CAN_FLOOR + 1.6), "#1f6fa8", 62),
          ("terminal", E.box(c["x0"], c["x1"], E.CAN_TERM["y0"], E.CAN_TERM["y1"], E.CAN_FLOOR + 1.6, E.CAN_TERM["top"]), "#3f8fd0", 62)]
    r += [(n, g, col, 114) for (n, g, col) in on_board]
    r += [("pcb", env["pcb"], "#20805c", 114), ("holder", env["batt_holder"], "#3a3f44", 114), ("cell", env["cell"], "#4a80e0", 114),
          ("gps_module", env["gps"], "#c9443c", 114), ("gps_ant", env["gps_ant"], "#e5bd9a", 142)]
    return r


def view(azim, elev):
    """Screen axes (right, up) and the direction towards the camera, for an orthographic view."""
    a, e = np.radians(azim), np.radians(elev)
    cam = np.array([np.cos(e) * np.cos(a), np.cos(e) * np.sin(a), np.sin(e)])
    right = np.array([-np.sin(a), np.cos(a), 0.0])
    return right, np.cross(cam, right), cam


def render(meshes, axes, scale, margin):
    """Small z-buffer renderer. meshes: (vertices, faces, rgb). Flat shading, a dark line where the part, the depth or
    the facing changes. Returns the picture and the function from model to pixel coordinates."""
    right, up, cam = axes
    allv = np.vstack([v for v, _, _ in meshes])
    x0, y0 = (allv @ right).min(), (allv @ up).max()
    w = int(((allv @ right).max() - x0) * scale + 2 * margin)
    h = int((y0 - (allv @ up).min()) * scale + 2 * margin)
    px = lambda p: np.c_[(np.atleast_2d(p) @ right - x0) * scale + margin, (y0 - np.atleast_2d(p) @ up) * scale + margin]
    depth = np.full((h, w), -1e9)
    part = np.full((h, w), -1)
    normal = np.zeros((h, w, 3))
    for k, (v, f, _) in enumerate(meshes):
        s, d = px(v), v @ cam
        n = np.cross(v[f[:, 1]] - v[f[:, 0]], v[f[:, 2]] - v[f[:, 0]])
        n /= np.maximum(np.linalg.norm(n, axis=1), 1e-12)[:, None]
        for t in np.nonzero(n @ cam > 1e-6)[0]:
            a, b, c = s[f[t]]
            lo, hi = np.floor(np.min((a, b, c), 0)).astype(int), np.ceil(np.max((a, b, c), 0)).astype(int) + 1
            X, Y = np.meshgrid(np.arange(lo[0], hi[0]), np.arange(lo[1], hi[1]))
            den = (b[1] - c[1]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[1] - c[1])
            if abs(den) < 1e-9:
                continue
            u = ((b[1] - c[1]) * (X - c[0]) + (c[0] - b[0]) * (Y - c[1])) / den
            q = ((c[1] - a[1]) * (X - c[0]) + (a[0] - c[0]) * (Y - c[1])) / den
            r = 1 - u - q
            z = u * d[f[t, 0]] + q * d[f[t, 1]] + r * d[f[t, 2]]
            ok = (u >= -1e-6) & (q >= -1e-6) & (r >= -1e-6) & (z > depth[Y, X])
            depth[Y[ok], X[ok]], part[Y[ok], X[ok]], normal[Y[ok], X[ok]] = z[ok], k, n[t]
    light = np.array([0.35, -0.45, 0.82]) / np.linalg.norm([0.35, -0.45, 0.82])
    rgb = np.array([c for _, _, c in meshes] + [(1.0, 1.0, 1.0)])[part]
    img = np.where((part >= 0)[..., None], rgb * (0.52 + 0.5 * np.clip(normal @ light, 0, 1))[..., None], 1.0)
    line = np.zeros((h, w), bool)
    for ax in (0, 1):
        i, j = [slice(None)] * 2, [slice(None)] * 2
        i[ax], j[ax] = slice(1, None), slice(None, -1)
        i, j = tuple(i), tuple(j)
        line[i] |= (part[i] != part[j]) | ((np.abs(depth[i] - depth[j]) > 0.9) & (part[i] >= 0)) | \
            (((normal[i] * normal[j]).sum(-1) < 0.8) & (part[i] >= 0) & (part[j] >= 0))
    line[1:, :] |= line[:-1, :]
    line[:, 1:] |= line[:, :-1]
    img[line] *= 0.35
    img[line & (part < 0)] = 0.35
    return np.clip(img, 0, 1), px


def exploded(path):
    solids = parts()
    meshes, lift = [], {}
    for n, g, col, up in solids:
        t = E.to_trimesh(g)
        meshes.append((np.asarray(t.vertices) + [0, 0, up], np.asarray(t.faces), matplotlib.colors.to_rgb(col)))
        lift[n] = up
    ss, scale, margin = 2, 8.0, 24
    img, px = render(meshes, view(-58, 24), scale * ss, margin * ss)
    h, w = (img.shape[0] // ss) * ss, (img.shape[1] // ss) * ss
    img = img[:h, :w].reshape(h // ss, ss, w // ss, ss, 3).mean((1, 3))
    at = lambda n, x, y, z: px(np.array([x, y, z + lift[n]], float))[0] / ss
    b, c, g = E.BUCK, E.CAN, E.GPS_ANT
    notes = [("Lid. Its spring tongues press\nevery part into its seat", at("lid", 118, 30, 37), "right"),
             ("GPS antenna,\nceramic side up", at("gps_ant", g["x0"] + 4, g["y0"], E.ESP32_TOP + 3), "left"),
             ("LilyGO T-A7670G, 18650 cell\nand GPS module underneath", at("pcb", E.bx(E.PCB_L), E.by(14), E.PCB_TOP), "right"),
             ("CAN module, SN65HVD230", at("can", c["x1"], c["y0"] + 4, 9), "right"),
             ("Flat OBD-II cable", at("cable", E.IN_X + 22, E.CABLE_Y, 4), "right"),
             ("Base, four posts\nthrough the board's holes", at("base", E.IN_X + E.WALL, 40, 14), "right"),
             ("5 V buck, TPS5450", at("buck", b["x0"], b["y0"] + 8, 1), "left"),
             ("LTE antenna", at("lte", 14, 0.2, 20), "left"),
             ("Fuse holder", at("fuse", E.FUSE["x0"] + 9, E.FUSE["yc"] - 8, 27), "left"),
             ("Notches and ribs for\ntwo 4.8 mm cable ties", at("base", E.TIE_X[0], -E.WALL - 0.5, 8), "left")]
    side, H, W = 330, img.shape[0], img.shape[1]
    fig = plt.figure(figsize=((W + 2 * side) / 100, H / 100), dpi=100)
    ax = fig.add_axes([0, 0, 1, 1])
    ax.imshow(img, extent=(0, W, H, 0), interpolation="none")
    for where in ("left", "right"):
        group = sorted([n for n in notes if n[2] == where], key=lambda n: n[1][1])
        last = -1e9
        for text, p, _ in group:
            y = max(p[1], last + 62)
            last = y
            x = -24 if where == "left" else W + 24
            ax.annotate(text, xy=p, xytext=(x, y), ha="right" if where == "left" else "left", va="center", fontsize=15,
                        color="#192127", arrowprops=dict(arrowstyle="-", color="#5a6670", lw=1.2, shrinkA=2, shrinkB=0))
            ax.plot(*p, "o", ms=5, color="#5a6670")
    ax.set_xlim(-side, W + side); ax.set_ylim(H, 0); ax.axis("off")
    fig.savefig(path, facecolor="white"); plt.close(fig)


# ---------------- plans ----------------
def top_view(b, env, path):
    fig, ax = plt.subplots(figsize=(13, 7.6), dpi=130)
    for p in b.section(plane_origin=[0, 0, 1.0], plane_normal=[0, 0, 1]).discrete:
        ax.fill(p[:, 0], p[:, 1], color="#c9d3da", lw=0.4, ec="k")
    for n in ("cell", "batt_holder", "gps", "can", "buck", "fuse", "cable", "lte", "pcb", "usbc", "jst_plug", "switch", "gps_ant"):
        lo, hi = env[n].bounds
        ax.add_patch(plt.Rectangle((lo[0], lo[1]), hi[0] - lo[0], hi[1] - lo[1], fc=COLOURS[n], ec="k", lw=0.6,
                                   alpha=0.25 if n == "pcb" else 0.75, zorder=3 if n == "pcb" else 2))
        if n in LABELS:
            c = LABEL_AT.get(n, ((lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2))
            ax.text(*c, LABELS[n], ha="center", va="center", fontsize=8.5, zorder=8,
                    color="white" if n in ("cell", "fuse", "buck", "can", "gps", "cable", "switch") else "black")
    for p in b.section(plane_origin=[0, 0, 2.2], plane_normal=[0, 0, 1]).discrete:
        ax.plot(p[:, 0], p[:, 1], color="#c2255c", lw=0.8, zorder=6)
    for (u, t) in E.HOLES_UT:
        ax.add_patch(plt.Circle((E.bx(t), E.by(u)), E.POST_D / 2, fc="#6b7a88", ec="k", zorder=4))
        ax.add_patch(plt.Circle((E.bx(t), E.by(u)), E.PIN_D / 2, fc="#c2255c", ec="k", zorder=7))
    ax.set_aspect("equal"); ax.set_xlim(-8, E.IN_X + 12); ax.set_ylim(-8, E.IN_Y + 8)
    ax.set_xticks(range(0, int(E.IN_X) + 1, 10)); ax.set_yticks(range(0, int(E.IN_Y) + 1, 10)); ax.grid(alpha=0.3)
    ax.set_title("open base from above, in mm; red: the printed seats, 2.2 mm above the floor", fontsize=9)
    plt.tight_layout(); plt.savefig(path); plt.close()


def lid_view(l, path):
    """Lid seen from below, in the box frame (x as in the top view)."""
    fig, ax = plt.subplots(figsize=(13, 7.6), dpi=130)
    for z, col in ((E.IN_Z + E.LID - 0.1, "#e6c27a"), (E.IN_Z + 0.2, "#d9a441"), (E.IN_Z - 1.0, "#8a6420"), (E.PCB_TOP + 1.0, "#3b2a10")):
        sec = l.section(plane_origin=[0, 0, z], plane_normal=[0, 0, 1])
        if sec is None:
            continue
        p2, tf = sec.to_2D()
        for poly in p2.polygons_full:
            for ring, fill in [(poly.exterior, col)] + [(r, "white") for r in poly.interiors]:
                xy = np.asarray(ring.coords)
                w = (tf @ np.c_[xy, np.zeros(len(xy)), np.ones(len(xy))].T).T
                ax.fill(w[:, 0], w[:, 1], color=fill, ec="k", lw=0.4)
    for (n, tg, top, _) in E.lid_pads():        # what each tongue presses, written next to its opening
        x0, x1, y0, y1 = tg["outer"]
        below = n.startswith("pillar_")
        ax.text((x0 + x1) / 2, y0 - 0.8 if below else y1 + 0.8, "board" if below else PRESSES[n], fontsize=9,
                ha="center", va="top" if below else "bottom")
    ax.set_aspect("equal"); ax.set_xlim(-8, E.IN_X + 12); ax.set_ylim(-8, E.IN_Y + 8); ax.grid(alpha=0.3)
    ax.set_title("underside of the lid, in mm, turned like the base above: with the lid upside down in your hand, it is mirrored\n"
                 "white: the openings of the spring tongues, with the part that each one presses; the darker, the deeper", fontsize=9)
    plt.tight_layout(); plt.savefig(path); plt.close()


def sections(b, l, env, path):
    """Cross-sections across the box: through the CAN module and through the fuse cap."""
    xs = [((E.CAN["x0"] + E.CAN["x1"]) / 2, "CAN module, terminal in front of the board"),
          ((E.FUSE["x0"] + E.FUSE["x1"]) / 2 - 8, "fuse holder, 18650, board")]
    fig, axs = plt.subplots(1, 2, figsize=(13, 4.6), dpi=130)
    for axc, (x, title) in zip(axs, xs):
        for t, col in [(b, "#9aa8b5"), (l, "#d9a441")] + [(env[n], COLOURS.get(n, "#888")) for n in env]:
            s = t.section(plane_origin=[x, 0, 0], plane_normal=[1, 0, 0])
            for p in (s.discrete if s is not None else []):
                axc.fill(p[:, 1], p[:, 2], color=col, alpha=0.85, lw=0.4, ec="k")
        axc.set_aspect("equal"); axc.grid(alpha=0.3); axc.set_title("x = %.0f mm: %s" % (x, title), fontsize=9)
    plt.tight_layout(); plt.savefig(path); plt.close()


if __name__ == "__main__":
    out = lambda n: os.path.join(HERE, n)
    base, lid, env = E.to_trimesh(E.base()), E.to_trimesh(E.lid()), env_meshes()
    exploded(out("preview_exploded.png"))
    top_view(base, env, out("preview_top.png"))
    lid_view(lid, out("preview_lid.png"))
    sections(base, lid, env, out("preview_sections.png"))
    print("preview_exploded.png, preview_top.png, preview_lid.png, preview_sections.png")
