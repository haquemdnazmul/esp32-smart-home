"""
Parametric 3D-printable enclosure for an ESP32 30-pin DevKit (USB-C, CH340C)
plugged into a "TERMINAL ADAPTER FOR ESP32 30PIN" screw-terminal board.

  - Base: the adapter sits on 4 standoffs (M3 self-tapping screws).
  - Long walls have a slot in line with the terminal wire openings, so wires go in from the side.
  - The lid has a screwdriver slot above each terminal row: loosen and tighten every
    terminal screw with the lid closed. There is also a window over the ESP32 (LEDs and BOOT/EN buttons).
  - USB-C opening in the end wall, vents in the other end, 4 M3 lid screws, 2 wall-mounting tabs.

Every size is a parameter below. Measure your board with a caliper, change the numbers,
and run:   python make_enclosure.py
It writes base.stl, lid.stl (already turned over for printing) and preview.png next to this file.
Needs only Python 3 + numpy + Pillow.
"""
import struct
from pathlib import Path
import numpy as np

# ------------------------------------------------------------------ parameters (mm)
P = dict(
    # screw-terminal adapter board
    pcb_l=78.0,          # length (USB end to the other end)   - measured by the user
    pcb_w=63.0,          # width (terminal row to terminal row) - measured by the user
    pcb_t=1.6,           # thickness
    hole_inset=3.5,      # mounting-hole centre distance from each board edge
    hole_dx=0.0, hole_dy=0.0,  # or: hole spacing along the length / across the width (0 = use hole_inset)
    standoff_h=5.0,      # gap under the board
    standoff_d=6.0,
    screw_pilot=2.6,     # M3 self-tapping pilot hole (use 2.2 for M2.5)

    # screw terminals (along both long edges)
    term_row_len=72.0,   # length of a terminal row (wire slot + screwdriver slot length)
    term_screw_in=3.5,   # screw centre distance from the board's long edge
    term_h=10.0,         # top of the terminal block above the board
    wire_z0=1.5,         # wire opening: from this height above the board ...
    wire_z1=7.5,         # ... up to this height (not used when wire_top > 0)
    wire_bottom=True,    # side wire slots at board level (wire_z0..wire_z1 above the board)
    lid_slots=False,     # screwdriver slots in the lid
    wire_top=10.0,       # side wire slots: open notch from the top rim down this far (0 = slot at board level)

    # ESP32 DevKit plugged into the adapter's female headers
    esp_top=19.0,        # highest part above the adapter board (header + DevKit + module)
    usb_z0=15.0, usb_z1=25.0, # USB-C opening: from / to this height above the inside floor (measured: port centre 16 mm)
    usb_y=0.0,           # opening centre offset across the width (0 = centred)
    usb_w=15.0,          # opening width
    win_l=0.0, win_w=20.0, win_x=2.0,    # lid window over the ESP32 (0 = none; the perfboard is there now)

    # enclosure (outside size of the base box)
    inner_h=60.0,        # inside height, floor to underside of the lid
    boss=5.5, boss_len=10.0,   # lid-screw bosses in the inside corners
    # perfboard screwed under the lid (4 x 6 cm prototype board); set lpcb_l=0 for none
    lpcb_l=60.0, lpcb_w=40.0, lpcb_hx=56.0, lpcb_hy=36.0,
    lpcb_x=0.0, lpcb_y=0.0, lpcb_standoff=6.0, lpcb_standoff_d=5.0,
    lpcb_pilot=1.8,      # M2 self-tapping screw (2.0 mm holes in the board)
    clear=0.8,           # gap between the board and the walls
    wall=2.2, floor=2.0, lid_t=2.4,
    lip_h=2.5, lip_t=1.6, lip_clear=0.3,
    slot_w=4.6,          # screwdriver slot width (fits a 3 mm driver)
    post_d=8.0, lid_hole=3.2, cbore_d=0.0, cbore_h=1.6, post_depth=9.0,
    tab_len=11.0, tab_w=16.0, tab_t=3.0, tab_hole=4.5,
    res=0.1,             # model resolution (0.1 mm)
)

# ------------------------------------------------------------------ 2D mask helpers
class Grid:
    def __init__(self, xmin, xmax, ymin, ymax, res):
        self.res = res
        self.nx = int(round((xmax - xmin) / res)); self.ny = int(round((ymax - ymin) / res))
        self.x0, self.y0 = xmin, ymin
        xs = xmin + (np.arange(self.nx) + 0.5) * res
        ys = ymin + (np.arange(self.ny) + 0.5) * res
        self.X, self.Y = np.meshgrid(xs, ys)          # [row=y, col=x]

    def rect(self, x0, x1, y0, y1):
        return (self.X >= min(x0, x1)) & (self.X <= max(x0, x1)) & (self.Y >= min(y0, y1)) & (self.Y <= max(y0, y1))

    def rrect(self, cx, cy, l, w, r):
        dx = np.maximum(np.abs(self.X - cx) - (l / 2 - r), 0); dy = np.maximum(np.abs(self.Y - cy) - (w / 2 - r), 0)
        return dx * dx + dy * dy <= r * r

    def circle(self, cx, cy, d):
        return (self.X - cx) ** 2 + (self.Y - cy) ** 2 <= (d / 2) ** 2


class Part:
    """A solid described as 2D masks that are active between two heights."""
    def __init__(self, grid): self.g = grid; self.ops = []
    def add(self, z0, z1, m): self.ops.append((z0, z1, True, m))
    def sub(self, z0, z1, m): self.ops.append((z0, z1, False, m))

    def slabs(self):
        zs = sorted({round(z, 4) for o in self.ops for z in o[:2]})
        out = []
        for a, b in zip(zs, zs[1:]):
            zm = (a + b) / 2
            m = np.zeros((self.g.ny, self.g.nx), bool)
            for z0, z1, add, mk in self.ops:          # order matters: later ops win
                if z0 <= zm <= z1:
                    m = (m | mk) if add else (m & ~mk)
            if out and np.array_equal(out[-1][2], m): out[-1] = (out[-1][0], b, m)
            else: out.append((a, b, m))
        return [s for s in out if s[2].any()] if all(s[2].any() for s in out) else out

# ------------------------------------------------------------------ mesh from slabs
def runs(v):
    """start/end indexes of True runs in a 1-D bool array"""
    d = np.diff(np.concatenate(([0], v.astype(np.int8), [0])))
    return np.flatnonzero(d == 1), np.flatnonzero(d == -1)

def mesh(part):
    g, r, tris = part.g, part.g.res, []
    X = lambda i: g.x0 + i * r
    Y = lambda j: g.y0 + j * r
    def quad(a, b, c, d):                              # counter-clockwise seen from outside
        tris.append((a, b, c)); tris.append((a, c, d))
    sl = part.slabs()
    empty = np.zeros((g.ny, g.nx), bool)
    # horizontal faces at every height change
    levels = [(sl[0][0], empty, sl[0][2])]
    for k in range(1, len(sl)):
        below = sl[k - 1][2] if abs(sl[k - 1][1] - sl[k][0]) < 1e-6 else empty
        levels.append((sl[k][0], below, sl[k][2]))
        if abs(sl[k - 1][1] - sl[k][0]) > 1e-6: levels.append((sl[k - 1][1], sl[k - 1][2], empty))
    levels.append((sl[-1][1], sl[-1][2], empty))
    for z, A, B in levels:
        up, dn = A & ~B, B & ~A
        for j in range(g.ny):
            for i0, i1 in zip(*runs(up[j])):
                quad((X(i0), Y(j), z), (X(i1), Y(j), z), (X(i1), Y(j + 1), z), (X(i0), Y(j + 1), z))
            for i0, i1 in zip(*runs(dn[j])):
                quad((X(i0), Y(j), z), (X(i0), Y(j + 1), z), (X(i1), Y(j + 1), z), (X(i1), Y(j), z))
    # vertical side faces
    for z0, z1, M in sl:
        P_ = np.pad(M, 1)
        ex = P_[1:-1, 1:] != P_[1:-1, :-1]             # boundary between column i-1 and i  (nx+1 columns)
        left_filled = P_[1:-1, :-1]
        for i in range(g.nx + 1):
            col_pos = ex[:, i] & left_filled[:, i]     # solid on the left -> face looks +x
            col_neg = ex[:, i] & ~left_filled[:, i]
            for j0, j1 in zip(*runs(col_pos)):
                quad((X(i), Y(j0), z0), (X(i), Y(j1), z0), (X(i), Y(j1), z1), (X(i), Y(j0), z1))
            for j0, j1 in zip(*runs(col_neg)):
                quad((X(i), Y(j0), z0), (X(i), Y(j0), z1), (X(i), Y(j1), z1), (X(i), Y(j1), z0))
        ey = P_[1:, 1:-1] != P_[:-1, 1:-1]
        low_filled = P_[:-1, 1:-1]
        for j in range(g.ny + 1):
            row_pos = ey[j] & low_filled[j]            # solid below (smaller y) -> face looks +y
            row_neg = ey[j] & ~low_filled[j]
            for i0, i1 in zip(*runs(row_pos)):
                quad((X(i0), Y(j), z0), (X(i0), Y(j), z1), (X(i1), Y(j), z1), (X(i1), Y(j), z0))
            for i0, i1 in zip(*runs(row_neg)):
                quad((X(i0), Y(j), z0), (X(i1), Y(j), z0), (X(i1), Y(j), z1), (X(i0), Y(j), z1))
    return np.array(tris, dtype=np.float64)

def volume_of(part):
    return sum((b - a) * m.sum() * part.g.res ** 2 for a, b, m in part.slabs())

def write_stl(path, T, name):
    n = np.cross(T[:, 1] - T[:, 0], T[:, 2] - T[:, 0])
    n /= np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-12)
    with open(path, "wb") as f:
        f.write(name.encode().ljust(80, b" ")[:80]); f.write(struct.pack("<I", len(T)))
        rec = np.zeros(len(T), dtype=[("n", "<f4", 3), ("v", "<f4", (3, 3)), ("a", "<u2")])
        rec["n"] = n; rec["v"] = T; f.write(rec.tobytes())

def mesh_volume(T):
    return np.einsum("ij,ij->i", T[:, 0], np.cross(T[:, 1], T[:, 2])).sum() / 6

# Other boards: only the differences from P. Run   python make_enclosure.py s3   to build one.
VARIANTS = {
    # YD-ESP32-S3 (N16R8, 44-pin, two USB-C ports) on its "TERMINAL ADAPTER FOR YD-ESP32-S3 44P"
    "s3": dict(
        pcb_l=79.5, pcb_w=70.0,          # adapter board (seller's spec)
        hole_dx=72.5, hole_dy=32.0,      # M3 holes, 3.0 mm, spacing from the seller's spec / photo
        term_row_len=76.0,               # 22 terminals at 3.5 mm pitch per side
        usb_w=28.0,                      # one opening for both USB-C ports (port centres about 12 mm apart)
    ),
}

# ------------------------------------------------------------------ the enclosure
def build(p):
    L, W = p["pcb_l"] + 2 * p["clear"], p["pcb_w"] + 2 * p["clear"]       # inside = board + clearance
    OL, OW = L + 2 * p["wall"], W + 2 * p["wall"]                         # outside = inside + walls
    H = p["floor"] + p["inner_h"]                                         # top of the base walls
    assert p["pcb_w"] + 2 * p["clear"] <= W + 1e-6, "terminal board is wider than the inside of the box"
    assert p["pcb_l"] + 2 * p["clear"] <= L + 1e-6, "terminal board is longer than the inside of the box"
    z_pb = p["floor"] + p["standoff_h"]; z_pt = z_pb + p["pcb_t"]
    bx = -L / 2 + p["clear"] + p["pcb_l"] / 2                             # board pushed to the USB (-x) end
    ext = p["tab_len"] + 1
    g = Grid(-OL / 2 - ext, OL / 2 + ext, -OW / 2 - 2, OW / 2 + 2, p["res"])

    outline = g.rrect(0, 0, OL, OW, 3.0)
    inner = g.rrect(0, 0, L, W, 1.0)
    s = p["boss"]                                                         # corner boss size (from the inner walls)
    corners = [(sx, sy) for sx in (-1, 1) for sy in (-1, 1)]
    post_xy = [(sx * (L / 2 - s / 2), sy * (W / 2 - s / 2)) for sx, sy in corners]
    def corner_sq(size):
        m = np.zeros_like(outline)
        if size <= 0: return m
        for sx, sy in corners:
            m |= g.rect(sx * L / 2, sx * (L / 2 - size), sy * W / 2, sy * (W / 2 - size))
        return m & inner

    # ---------- base
    b = Part(g)
    b.add(0, H, outline)
    b.sub(p["floor"], H + 1, inner)
    tabs = np.zeros_like(outline); tab_holes = np.zeros_like(outline)
    for sgn in (-1, 1):
        tabs |= g.rrect(sgn * (OL / 2 + p["tab_len"] / 2 - 0.5), 0, p["tab_len"] + 1, p["tab_w"], 2.0)
        tab_holes |= g.circle(sgn * (OL / 2 + p["tab_len"] / 2), 0, p["tab_hole"])
    b.add(0, p["tab_t"], tabs); b.sub(0, p["tab_t"], tab_holes)
    hx = p["hole_dx"] / 2 if p["hole_dx"] else p["pcb_l"] / 2 - p["hole_inset"]
    hy = p["hole_dy"] / 2 if p["hole_dy"] else p["pcb_w"] / 2 - p["hole_inset"]
    for sx, sy in corners:
        x, y = bx + sx * hx, sy * hy
        b.add(p["floor"] - 0.01, z_pb, g.circle(x, y, p["standoff_d"]))
        b.sub(0, z_pb + 0.01, g.circle(x, y, p["screw_pilot"]))
    # lid-screw bosses hanging in the inside corners, with a 45-degree base so they print without support
    z_boss = H - p["boss_len"]
    b.add(z_boss, H, corner_sq(s))
    step = 0.3
    for k in range(1, int(s / step) + 1):
        b.add(z_boss - k * step, z_boss - (k - 1) * step + 0.001, corner_sq(s - k * step))
    for x, y in post_xy: b.sub(H - p["post_depth"], H + 1, g.circle(x, y, p["screw_pilot"]))
    # wire slots in both long walls, in line with the terminal openings
    if p["wire_top"] > 0:   # open notch from the top rim, kept clear of the corner screw bosses
        half = min(p["term_row_len"] / 2, L / 2 - s - 1.0)
        wall_y = g.rect(-half, half, -OW, OW) & outline & ~inner
        wall_y &= (np.abs(g.Y) > W / 2 - 0.5)
        b.sub(H - p["wire_top"], H + 1, wall_y)
    if p["wire_bottom"]:
        wall_y = g.rect(bx - p["term_row_len"] / 2, bx + p["term_row_len"] / 2, -OW, OW) & outline & ~inner
        wall_y &= (np.abs(g.Y) > W / 2 - 0.5)
        b.sub(z_pt + p["wire_z0"], z_pt + p["wire_z1"], wall_y)
    # USB-C opening in the -x end wall
    usb = g.rect(-OL / 2 - 1, -L / 2 + 0.5, p["usb_y"] - p["usb_w"] / 2, p["usb_y"] + p["usb_w"] / 2)
    b.sub(p["floor"] + p["usb_z0"], p["floor"] + p["usb_z1"], usb)
    # vents in the +x end wall
    vents = np.zeros_like(outline)
    for k in range(-4, 5): vents |= g.rect(L / 2 - 0.5, OL / 2 + 1, k * 5 - 1.0, k * 5 + 1.0)
    b.sub(z_pt + 2, min(z_boss - s - 2, H - 4), vents)

    # ---------- lid (built in place on top of the base, turned over afterwards)
    li = Part(g)
    top0, top1 = H, H + p["lid_t"]
    li.add(top0, top1, outline)
    lip_out = g.rrect(0, 0, L - 2 * p["lip_clear"], W - 2 * p["lip_clear"], 1.0)
    lip_in = g.rrect(0, 0, L - 2 * (p["lip_clear"] + p["lip_t"]), W - 2 * (p["lip_clear"] + p["lip_t"]), 1.0)
    lip = lip_out & ~lip_in
    for sx, sy in corners:                                                # leave room for the corner bosses
        lip &= ~g.rect(sx * L, sx * (L / 2 - s - 0.4), sy * W, sy * (W / 2 - s - 0.4))
    li.add(H - p["lip_h"], top0 + 0.01, lip)
    sy_ = p["pcb_w"] / 2 - p["term_screw_in"]
    slots = np.zeros_like(outline)
    if p["lid_slots"]:
        for sgn in (-1, 1): slots |= g.rrect(bx, sgn * sy_, p["term_row_len"] + 1, p["slot_w"], p["slot_w"] / 2 - 0.01)
    if slots.any(): li.sub(H - p["lip_h"] - 1, top1 + 1, slots)
    if p["win_l"] > 0: li.sub(H - p["lip_h"] - 1, top1 + 1, g.rrect(p["win_x"], 0, p["win_l"], p["win_w"], 2.0))
    # standoffs for the perfboard under the lid
    if p["lpcb_l"] > 0:
        for sx, sy in corners:
            x, y = p["lpcb_x"] + sx * p["lpcb_hx"] / 2, p["lpcb_y"] + sy * p["lpcb_hy"] / 2
            li.add(top0 - p["lpcb_standoff"], top0 + 0.01, g.circle(x, y, p["lpcb_standoff_d"]))
            li.sub(top0 - p["lpcb_standoff"] - 1, top1 - 0.8, g.circle(x, y, p["lpcb_pilot"]))
        overlap = slots & g.rrect(p["lpcb_x"], p["lpcb_y"], p["lpcb_l"], p["lpcb_w"], 0.5)
        assert not overlap.any(), "the lid PCB would cover a screwdriver slot"
    for x, y in post_xy:
        li.sub(top0 - 1, top1 + 1, g.circle(x, y, p["lid_hole"]))
        if p["cbore_d"] > 0: li.sub(top1 - p["cbore_h"], top1 + 1, g.circle(x, y, p["cbore_d"]))
    return b, li, dict(L=L, W=W, OL=OL, OW=OW, H=H, z_pt=z_pt, bx=bx,
                       driver=H + p["lid_t"] - (z_pt + p["term_h"]), space=H - (z_pt + p["esp_top"]))

# ------------------------------------------------------------------ preview
def render(parts, path, size=(1400, 760)):
    from PIL import Image, ImageDraw
    img = Image.new("RGB", size, (245, 247, 250)); d = ImageDraw.Draw(img)
    az, el = np.radians(-35), np.radians(32)
    R = np.array([[np.cos(az), -np.sin(az), 0], [np.sin(az) * np.sin(el), np.cos(az) * np.sin(el), np.cos(el)],
                  [np.sin(az) * np.cos(el), np.cos(az) * np.cos(el), -np.sin(el)]])
    light = np.array([0.35, -0.55, 0.75]); light /= np.linalg.norm(light)
    allp = []
    for T, off, col in parts:
        V = (T + off) @ R.T
        allp.append((V, T, col))
    pts = np.concatenate([a[0].reshape(-1, 3) for a in allp])
    mn, mx = pts[:, :2].min(0), pts[:, :2].max(0)
    sc = min((size[0] - 60) / (mx[0] - mn[0]), (size[1] - 60) / (mx[1] - mn[1]))
    faces = []
    for V, T, col in allp:
        n = np.cross(T[:, 1] - T[:, 0], T[:, 2] - T[:, 0]); n /= np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-12)
        vis = (n @ R.T)[:, 2] < 0
        shade = 0.35 + 0.65 * np.clip(n @ light, 0, 1)
        for k in np.flatnonzero(vis):
            faces.append((V[k, :, 2].max(), V[k, :, :2], shade[k], col))
    faces.sort(key=lambda f: -f[0])
    for _, xy, s, col in faces:
        q = [(30 + (x - mn[0]) * sc, size[1] - 30 - (y - mn[1]) * sc) for x, y in xy]
        c = tuple(int(v * s) for v in col); d.polygon(q, fill=c, outline=c)
    img.save(path)

# ------------------------------------------------------------------ main
if __name__ == "__main__":
    import sys
    here = Path(__file__).resolve().parent
    variant = sys.argv[1] if len(sys.argv) > 1 else ""
    if variant:                       # e.g. "s3": files go to enclosure/esp32-s3/
        P = {**P, **VARIANTS[variant]}
        here = here / ("esp32-" + variant); here.mkdir(exist_ok=True)
    base, lid, dims = build(P)
    Tb, Tl = mesh(base), mesh(lid)
    # lid turned over for printing (top face on the bed, lip pointing up)
    Tl_print = Tl.copy(); Tl_print[:, :, 2] = -Tl_print[:, :, 2]; Tl_print[:, :, 1] = -Tl_print[:, :, 1]
    Tl_print[:, :, 2] -= Tl_print[:, :, 2].min()
    write_stl(here / "base.stl", Tb, "ESP32 terminal enclosure base")
    write_stl(here / "lid.stl", Tl_print, "ESP32 terminal enclosure lid")
    # both parts side by side on one plate (10 mm apart)
    gap = 10.0
    Tl_side = Tl_print.copy()
    Tl_side[:, :, 1] += (Tb[:, :, 1].max() - Tl_side[:, :, 1].min()) + gap
    both = np.concatenate([Tb, Tl_side])
    both[:, :, :2] -= (both[:, :, :2].reshape(-1, 2).max(0) + both[:, :, :2].reshape(-1, 2).min(0)) / 2
    write_stl(here / "both_parts_one_plate.stl", both, "ESP32 terminal enclosure base + lid")
    ext = both.reshape(-1, 3).max(0) - both.reshape(-1, 3).min(0)
    print(f"one plate: {ext[0]:.1f} x {ext[1]:.1f} mm footprint")
    for nm, T, part in (("base", Tb, base), ("lid", Tl, lid)):
        print(f"{nm}: {len(T)} triangles, mesh volume {mesh_volume(T)/1000:.2f} cm3, model volume {volume_of(part)/1000:.2f} cm3")
    print("outside {OL:.1f} x {OW:.1f} mm, base height {H:.1f} mm, inside {L:.1f} x {W:.1f} mm".format(**dims))
    print("screwdriver reach from lid top to terminal screws: {driver:.1f} mm; space above ESP32: {space:.1f} mm".format(**dims))
    lift = np.array([0, 0, 25.0])
    render([(Tb, np.zeros(3), (90, 150, 230)), (Tl, lift, (250, 170, 70))], here / "preview.png")
    render([(Tb, np.zeros(3), (90, 150, 230))], here / "preview_base.png")
    print("wrote base.stl, lid.stl, preview.png, preview_base.png")
