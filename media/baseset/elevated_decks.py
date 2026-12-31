# SPDX-License-Identifier: GPL-2.0-only
"""Generate the decks, parapets, ramps and piers used by DrawElevatedRail(), and the walled entrances of DrawWalledEntrance().

The models are plain boxes in tile coordinates (x towards the south-west, y towards the
south-east, z upwards, 16 units per tile). They are rendered for all three close zoom levels
in 32bpp in the manner of OpenGFX2 High Def, and in 8bpp for the palette blitters.
Needs numpy. The order of the sprites is that of the SPR_ELEVATED_* constants in table/sprites.h.
"""

import re
from pathlib import Path
from struct import pack

import numpy as np

HERE = Path(__file__).parent
WALL_TOP = 3.0         # Height of the parapet above the deck.
DECK_BOTTOM = -2.5     # Underside of the deck.
WALL = 0.9             # Thickness of the parapet.

CONCRETE = (158, 157, 152)
COPING = (186, 185, 179)
BALLAST = (88, 80, 70)

# Light as in the base set: the face towards the south-east is bright, the one towards the south-west dark.
SHADE = {"top": 1.0, "se": 0.88, "sw": 0.60, "s": 0.74, "n": 0.74}

# Hard-edged noise which repeats with every tile, so neighbouring decks join without a seam.
_rng = np.random.default_rng(20261228)
NOISE_FINE = _rng.normal(0, 1, (64, 64))
NOISE_COARSE = np.kron(_rng.normal(0, 1, (16, 16)), np.ones((4, 4)))
NOISE_STAIN = np.kron(_rng.normal(0, 1, (8, 8)), np.ones((8, 8)))


def noise(field, u, v):
    return field[(np.floor(v * 4).astype(int)) % 64, (np.floor(u * 4).astype(int)) % 64]


class Face:
    """A convex, planar polygon with a colour and a surface texture."""

    def __init__(self, points, colour, shade, texture="concrete", occlusion=None):
        self.points = np.array(points, float)
        self.colour = np.array(colour, float)
        self.shade = SHADE[shade] if isinstance(shade, str) else shade
        self.texture = texture
        self.occlusion = occlusion  # (z_top, depth): darkening below an overhanging deck.


def project(p):
    return np.array([2 * (p[1] - p[0]), p[0] + p[1] - p[2]])


def paint(face, x, y, z):
    """Colour of points on a face."""
    n = np.cross(face.points[1] - face.points[0], face.points[2] - face.points[0])
    axis = int(np.argmax(np.abs(n)))
    u, v = ((y, z), (x, z), (x, y))[axis]
    if face.texture == "ballast":
        value = 1 + 0.17 * noise(NOISE_FINE, u, v) + 0.09 * noise(NOISE_COARSE, v, u)
        tint = 1 + 0.03 * noise(NOISE_COARSE, u + 5, v)
    else:
        value = 1 + 0.035 * noise(NOISE_FINE, u, v) + 0.03 * noise(NOISE_COARSE, u, v) + 0.03 * noise(NOISE_STAIN, u, v)
        if axis != 2:
            # Formwork joints every quarter tile.
            joint = np.abs((u + 0.125) % 8 - 0.125) < 0.125
            value = np.where(joint, value * 0.82, value)
        tint = 1.0
    value = np.clip(value, 0.45, 1.5) * face.shade
    if face.occlusion is not None:
        top, depth = face.occlusion
        value = value * np.clip(0.55 + 0.45 * (top - z) / depth, 0.55, 1)
    rgb = face.colour[None, :] * value[:, None]
    rgb[:, 2] *= tint
    return rgb


def sample(faces, px, py):
    """Topmost colour at screen points given in units of the normal zoom level, and whether there is one."""
    colour = np.zeros((len(px), 3))
    depth = np.full(len(px), -np.inf)
    for face in faces:
        poly = np.array([project(p) for p in face.points])
        area = sum(a[0] * b[1] - b[0] * a[1] for a, b in zip(poly, np.roll(poly, -1, 0)))
        if abs(area) < 1e-9:
            continue
        inside = np.ones(len(px), bool)
        for a, b in zip(poly, np.roll(poly, -1, 0)):
            if area < 0:
                a, b = b, a
            cross = (b[0] - a[0]) * (py - a[1]) - (b[1] - a[1]) * (px - a[0])
            # Half-open, so that adjoining faces share no pixel and leave no gap.
            closed = b[1] - a[1] < 0 or (b[1] == a[1] and b[0] > a[0])
            inside &= (cross >= 0) if closed else (cross > 0)
        if not inside.any():
            continue
        # Solve the plane together with the projection.
        n = np.cross(face.points[1] - face.points[0], face.points[2] - face.points[0])
        m = np.array([[-2, 2, 0], [1, 1, -1], n], float)
        if abs(np.linalg.det(m)) < 1e-9:
            continue
        rhs = np.stack([px[inside], py[inside], np.full(inside.sum(), n @ face.points[0])])
        x, y, z = np.linalg.solve(m, rhs)
        near = x + y + 2 * z
        index = np.flatnonzero(inside)
        visible = near > depth[index] + 1e-7
        index = index[visible]
        depth[index] = near[visible]
        colour[index] = paint(face, x[visible], y[visible], z[visible])
    return colour, depth > -np.inf


def clipped(faces, scale):
    """Render the part of a hole which is seen through the outline of its tile."""
    colour, mask, x, y = render(faces, scale)
    _, window, wx, wy = render(surface(HALVES["full"]), scale)
    out = np.zeros_like(window)
    out_colour = np.zeros(window.shape + (3,), np.uint8)
    y0, y1, x0, x1 = max(y, wy), min(y + mask.shape[0], wy + window.shape[0]), max(x, wx), min(x + mask.shape[1], wx + window.shape[1])
    out[y0 - wy:y1 - wy, x0 - wx:x1 - wx] = mask[y0 - y:y1 - y, x0 - x:x1 - x]
    out_colour[y0 - wy:y1 - wy, x0 - wx:x1 - wx] = colour[y0 - y:y1 - y, x0 - x:x1 - x]
    return out_colour, np.minimum(out, window), wx, wy


def render(faces, scale):
    """Render at 1, 2 or 4 pixels per unit. Returns colours, a mask and the offsets."""
    pts = np.array([project(p) for f in faces for p in f.points])
    left, top = np.floor(pts.min(0) - 1).astype(int)
    right, bottom = np.ceil(pts.max(0) + 1).astype(int)
    w, h = (right - left) * scale, (bottom - top) * scale
    jj, ii = np.meshgrid(np.arange(w), np.arange(h))
    base_x = left + (jj.ravel() + 0.5) / scale
    base_y = top + (ii.ravel() + 0.5) / scale
    _, mask = sample(faces, base_x, base_y)
    # The mask comes from the pixel centre alone. The colour is averaged over the pixel.
    total, weight = np.zeros((w * h, 3)), np.zeros(w * h)
    grid = {4: 2, 2: 4, 1: 6}[scale]
    for sy in range(grid):
        for sx in range(grid):
            c, m = sample(faces, base_x + ((sx + 0.5) / grid - 0.5) / scale * 0.98, base_y + ((sy + 0.5) / grid - 0.5) / scale * 0.98)
            total += c * m[:, None]
            weight += m
    colour = np.where(weight[:, None] > 0, total / np.maximum(weight, 1)[:, None], 0)
    colour = np.clip(np.round(colour), 1, 255).astype(np.uint8).reshape(h, w, 3)
    mask = (mask & (weight > 0)).reshape(h, w)
    rows, cols = np.flatnonzero(mask.any(1)), np.flatnonzero(mask.any(0))
    r0, r1, c0, c1 = rows[0], rows[-1] + 1, cols[0], cols[-1] + 1
    return colour[r0:r1, c0:c1], mask[r0:r1, c0:c1] * 255, left * scale + c0, top * scale + r0


def prism(outline, z0, z1, colour=CONCRETE, top=COPING, texture="concrete", occlusion=None):
    """An upright prism over a convex outline. z0 and z1 are functions of the position or constants."""
    f0 = z0 if callable(z0) else lambda x, y: z0
    f1 = z1 if callable(z1) else lambda x, y: z1
    # Clockwise on the map as seen from above or not: normalise by the signed area.
    if sum(a[0] * b[1] - b[0] * a[1] for a, b in zip(outline, outline[1:] + outline[:1])) < 0:
        outline = outline[::-1]
    faces = [Face([(x, y, f1(x, y)) for x, y in outline], top, "top", texture)]
    for (ax, ay), (bx, by) in zip(outline, outline[1:] + outline[:1]):
        nx, ny = by - ay, ax - bx  # Outward normal.
        if nx + ny <= 1e-9:
            continue  # Faces away from the viewer.
        shade = "se" if nx <= 1e-9 else "sw" if ny <= 1e-9 else "s"
        faces.append(Face([(ax, ay, f0(ax, ay)), (bx, by, f0(bx, by)), (bx, by, f1(bx, by)), (ax, ay, f1(ax, ay))], colour, shade, occlusion=occlusion))
    return faces


def box(x0, y0, x1, y1, z0, z1, **kw):
    return prism([(x0, y0), (x1, y0), (x1, y1), (x0, y1)], z0, z1, **kw)


HALVES = {  # Outline of a deck: the whole tile, or the half towards one corner of the screen.
    "full": [(0, 0), (16, 0), (16, 16), (0, 16)],
    "n": [(0, 0), (16, 0), (0, 16)],
    "s": [(16, 0), (16, 16), (0, 16)],
    "w": [(0, 0), (16, 0), (16, 16)],
    "e": [(0, 0), (16, 16), (0, 16)],
}

EDGES = {  # Strip of a parapet along each side of the tile.
    "ne": (0, 0, WALL, 16),
    "se": (0, 16 - WALL, 16, 16),
    "sw": (16 - WALL, 0, 16, 16),
    "nw": (0, 0, 16, WALL),
}


def surface(outline, height=lambda x, y: 0.0):
    shade = "top"
    return [Face([(x, y, height(x, y)) for x, y in outline], BALLAST, shade, "ballast")]


def climb(direction):
    """Height above the foot of a ramp which rises towards the given side."""
    return {"ne": lambda x, y: 8 - x / 2, "se": lambda x, y: y / 2, "sw": lambda x, y: x / 2, "nw": lambda x, y: 8 - y / 2}[direction]


def sprites():
    # Surfaces of level decks.
    for half in HALVES.values():
        yield surface(half)
    # Parapets on the sides of a tile, the front ones with the edge of the deck.
    for side, strip in EDGES.items():
        yield box(*strip, 0 if side in ("ne", "nw") else DECK_BOTTOM, WALL_TOP)
    # Parapets along the cut of a half tile: in front of and behind the horizontal cut, right and left of the vertical one.
    d = WALL
    # Their ends are square, so that they join from tile to tile.
    yield prism([(16, 0), (0, 16), (-d, 16 - d), (16 - d, -d)], DECK_BOTTOM, WALL_TOP)
    yield prism([(16, 0), (0, 16), (d, 16 + d), (16 + d, d)], 0, WALL_TOP)
    yield prism([(0, 0), (16, 16), (16 + d / 2, 16 - d / 2), (d / 2, -d / 2)], DECK_BOTTOM, WALL_TOP)
    yield prism([(0, 0), (16, 16), (16 - d / 2, 16 + d / 2), (-d / 2, d / 2)], DECK_BOTTOM, WALL_TOP)
    # Edges of a deck without a parapet.
    for side in ("se", "sw"):
        yield box(*EDGES[side], DECK_BOTTOM, -0.02)
    # Ramps, by the side towards which they rise.
    ramps = ("ne", "se", "sw", "nw")
    sides = {"ne": ("nw", "se"), "sw": ("nw", "se"), "se": ("ne", "sw"), "nw": ("ne", "sw")}
    for r in ramps:
        yield surface(HALVES["full"], climb(r))
    for r in ramps:
        h = climb(r)
        yield box(*EDGES[sides[r][0]], h, lambda x, y: h(x, y) + WALL_TOP)
    for r in ramps:
        h = climb(r)
        yield box(*EDGES[sides[r][1]], lambda x, y: h(x, y) + DECK_BOTTOM, lambda x, y: h(x, y) + WALL_TOP)
    for r in ramps:
        # A retaining wall down to the ground, closed below the upper end where that can be seen.
        h = climb(r)
        faces = box(*EDGES[sides[r][1]], 0, lambda x, y: h(x, y) + WALL_TOP)
        if r in ("se", "sw"):
            faces += [f for f in box(*EDGES[r], 0, 7.98, occlusion=(8, 6))][1:]
        yield faces
    # Heads of the piers, across a road or track in x and in y direction.
    top, bottom = DECK_BOTTOM, DECK_BOTTOM - 3.2
    for along_x in (True, False):
        def place(p):
            return p if along_x else (p[1], p[0], p[2])
        profile = [(1.5, top), (14.5, top), (14.5, top - 1.2), (10.5, bottom), (5.5, bottom), (1.5, top - 1.2)]
        near = Face([place((10.4, y, z)) for y, z in profile], CONCRETE, "sw" if along_x else "se", occlusion=(top, 3.5))
        end = Face([place((x, 14.5, z)) for x, z in ((5.6, top), (10.4, top), (10.4, top - 1.2), (5.6, top - 1.2))], CONCRETE, "se" if along_x else "sw", occlusion=(top, 3.5))
        yield [near, end]
    # Shaft of the piers, one level high, first an ordinary piece and then the one below the deck. The foot stands on the ground.
    yield box(6, 6, 10, 10, 0, 8)[1:]
    yield box(6, 6, 10, 10, 0, 8, occlusion=(8 + DECK_BOTTOM, 8))[1:]
    yield box(5, 5, 11, 11, 0, 1.2)


ENTRANCE_COVER = 3.4   # Length of the roof at the lower end of an entrance.
ENTRANCE_WALL = 1.8    # Height of the walls of an entrance above the ground.
DARK = (14, 14, 16)


def entrance_pit(direction):
    """The hole of an entrance which descends towards the given side: its floor and the walls behind it, up to the edges of the tile."""
    h = climb({"ne": "sw", "sw": "ne", "se": "nw", "nw": "se"}[direction])

    def floor(x, y):
        return h(x, y) - 8
    def wall(points, shade):
        # The wall ends in a point where the floor meets the ground.
        return Face(list(dict.fromkeys(points)), CONCRETE, shade, occlusion=(0, 14))

    faces = [Face([(x, y, floor(x, y)) for x, y in HALVES["full"]], CONCRETE, "top")]
    # The inner sides of the back walls face the viewer.
    faces.append(wall([(16, WALL, floor(16, WALL)), (0, WALL, floor(0, WALL)), (0, WALL, 0.0), (16, WALL, 0.0)], "se"))
    faces.append(wall([(WALL, 0, floor(WALL, 0)), (WALL, 16, floor(WALL, 16)), (WALL, 16, 0.0), (WALL, 0, 0.0)], "sw"))
    open_side = {"ne": "sw", "sw": "ne", "se": "nw", "nw": "se"}[direction]
    if open_side == "ne":
        faces.pop()
    elif open_side == "nw":
        faces.pop(1)
    return faces


def entrance_mouth(direction):
    """The face of the roof, with the opening below it, seen when an entrance descends away from the viewer."""
    c = ENTRANCE_COVER
    low = -8 + c / 2

    def place(y, z, front=0):
        return (c + front, y, z) if direction == "ne" else (y, c + front, z)
    shade = "sw" if direction == "ne" else "se"
    return [
        Face([place(0, low), place(16, low), place(16, 0), place(0, 0)], CONCRETE, shade),
        Face([place(y, z, 0.05) for y, z in ((2.6, low), (13.4, low), (13.4, -1.6), (12.2, -0.7), (3.8, -0.7), (2.6, -1.6))], DARK, 1.0),
    ]


def entrance_cover(direction):
    """The roof over the lower end of an entrance and the wall along the edge of the tile."""
    c = ENTRANCE_COVER
    x0, y0, x1, y1 = {"ne": (0, 0, c, 16), "sw": (16 - c, 0, 16, 16), "nw": (0, 0, 16, c), "se": (0, 16 - c, 16, 16)}[direction]
    return box(x0, y0, x1, y1, 0, ENTRANCE_WALL, top=COPING)


def cut_floor():
    """The floor of a dug tile, one level below the ground. The ground in front covers what reaches beyond the tile."""
    return [Face([(x, y, -8) for x, y in HALVES["full"]], CONCRETE, "top")]


def cut_wall(side):
    """The vertical wall along a far side of a dug tile."""
    if side == "ne":
        return [Face([(0.05, 0, -8), (0.05, 16, -8), (0.05, 16, 0), (0.05, 0, 0)], CONCRETE, "sw", occlusion=(0, 14))]
    return [Face([(16, 0.05, -8), (0, 0.05, -8), (0, 0.05, 0), (16, 0.05, 0)], CONCRETE, "se", occlusion=(0, 14))]


def cut_mouth(side):
    """The opening of a tunnel in a far wall of a dug tile."""
    def place(a, z):
        return (0.1, a, z) if side == "ne" else (a, 0.1, z)
    return [Face([place(a, z) for a, z in ((2.6, -8), (13.4, -8), (13.4, -2.6), (12.2, -1.5), (3.8, -1.5), (2.6, -2.6))], DARK, 1.0)]


def shadow(outline, scale):
    colour, mask, x, y = render([Face([(a, b, 0) for a, b in outline], BALLAST, "top")], scale)
    return np.ones_like(colour), (mask > 0) * 70, x, y


def load_palette():
    text = (HERE / "../../src/table/palettes.h").read_text()
    block = text[text.index("_palette"):]
    values = [tuple(map(int, m)) for m in re.findall(r"M\(\s*(\d+),\s*(\d+),\s*(\d+)\)", block)][:255]
    return np.array([(0, 0, 0)] + values, float)  # The first colour is transparent.


def compress(data):
    """LZ77 of the GRF format, greedy with a hash of three bytes."""
    out, literal, last = bytearray(), bytearray(), {}
    i, n = 0, len(data)

    def flush():
        for k in range(0, len(literal), 127):
            part = literal[k:k + 127]
            out.append(len(part))
            out.extend(part)
        literal.clear()

    while i < n:
        best, offset = 0, 0
        key = data[i:i + 3]
        for j in reversed(last.get(key, ())[-24:]) if len(key) == 3 else ():
            if i - j > 2047:
                break
            k = 3
            while k < 16 and i + k < n and data[j + k] == data[i + k]:
                k += 1
            if k > best:
                best, offset = k, i - j
                if k == 16:
                    break
        step = best if best >= 3 else 1
        if best >= 3:
            flush()
            out.append((-best << 3 & 0xF8) | offset >> 8)
            out.append(offset & 0xFF)
        else:
            literal.append(data[i])
        for k in range(i, min(i + step, n - 2)):
            last.setdefault(data[k:k + 3], []).append(k)
        i += step
    flush()
    return bytes(out)


def chunked(pixels, mask):
    """Rows of opaque stretches; pixels are the ready made bytes of each pixel."""
    h, w = mask.shape
    rows = []
    limit = 0x7FFF if w > 256 else 0x7F
    for y in range(h):
        solid = np.flatnonzero(mask[y])
        row = bytearray()
        stretches = []
        for part in np.split(solid, np.flatnonzero(np.diff(solid) > 1) + 1) if len(solid) else []:
            for k in range(part[0], part[-1] + 1, limit):
                stretches.append((k, min(limit, part[-1] + 1 - k)))
        if not stretches:
            stretches = [(0, 0)]
        for i, (start, length) in enumerate(stretches):
            final = i == len(stretches) - 1
            row += pack("<HH", length | final << 15, start) if w > 256 else pack("<BB", length | final << 7, start)
            row += pixels[y, start:start + length].tobytes()
        rows.append(bytes(row))
    size = 2 * h + sum(map(len, rows))
    wide = size > 0xFFFF
    if wide:
        size += 2 * h
    table, position = b"", (4 if wide else 2) * h
    for row in rows:
        table += pack("<I" if wide else "<H", position)
        position += len(row)
    return table + b"".join(rows)


def section(number, colour_type, zoom, pixels, mask, x, y):
    data = chunked(pixels, mask)
    body = pack("<BBHHhhI", colour_type | 0x08, zoom, mask.shape[0], mask.shape[1], x, y, len(data)) + compress(data)
    return pack("<II", number, len(body)) + body


def encode(number, draw, palette, allowed):
    out = b""
    for scale, zoom in ((4, 1), (2, 2), (1, 0)):
        colour, alpha, x, y = draw(scale)
        # Few distinct values compress well and suit the look of the base set.
        colour = np.clip((colour.astype(int) + 2) // 4 * 4, 1, 255).astype(np.uint8)
        if scale == 1:
            opaque = alpha > 127
            distance = ((colour[:, :, None, :].astype(float) - palette[None, None, allowed, :]) ** 2).sum(-1)
            index = np.array(allowed)[distance.argmin(-1)].astype(np.uint8)
            out += section(number, 0x04, zoom, index[:, :, None], opaque, x, y)
        out += section(number, 0x03, zoom, np.dstack([colour, alpha.astype(np.uint8)]), alpha > 0, x, y)
    return out


if __name__ == "__main__":
    palette = load_palette()
    greys = [i for i in range(1, 198) if np.ptp(palette[i]) <= 34]
    draws = [lambda scale, faces=faces: render(faces, scale) for faces in sprites()]
    draws += [lambda scale, half=half: shadow(half, scale) for half in HALVES.values()]
    draws += [lambda scale, r=r: clipped(entrance_pit(r), scale) for r in ("ne", "se", "sw", "nw")]
    draws += [lambda scale, r=r: clipped(entrance_mouth(r), scale) for r in ("ne", "nw")]
    draws += [lambda scale, r=r: render(entrance_cover(r), scale) for r in ("ne", "se", "sw", "nw")]
    draws += [lambda scale, r=r: render(box(*EDGES[r], 0, ENTRANCE_WALL), scale) for r in ("ne", "se", "sw", "nw")]
    draws += [lambda scale: render(cut_floor(), scale)]
    draws += [lambda scale, r=r: render(cut_wall(r), scale) for r in ("ne", "nw")]
    draws += [lambda scale, r=r: render(cut_mouth(r), scale) for r in ("ne", "nw")]
    draws += [lambda scale, r=r: render(box(*EDGES[r], 0, 0.4, top=COPING), scale) for r in ("ne", "se", "sw", "nw")]
    # Entrances which run out into a dug tile: without the wall at their lower end.
    draws += [lambda scale: clipped([f for i, f in enumerate(entrance_pit("ne")) if i != 2], scale)]
    draws += [lambda scale: clipped([f for i, f in enumerate(entrance_pit("nw")) if i != 1], scale)]
    index = pack("<B", 0) + b"".join(pack("<IBI", 4, 0xFD, i + 1) for i in range(len(draws))) + pack("<I", 0)
    body = b"".join(encode(i + 1, draw, palette, greys) for i, draw in enumerate(draws)) + pack("<I", 0)
    header = b"\x00\x00GRF\x82\r\n\x1a\n" + pack("<I", len(index))
    Path(__file__).with_suffix(".grf").write_bytes(header + index + body)
    print(len(draws), "sprites")
