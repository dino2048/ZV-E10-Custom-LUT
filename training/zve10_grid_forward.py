"""Candidate forward model for the ZV-E10 5x9x9 native colour grid.

What is confirmed by ZV-E10 machine code:
  * 405 nodes, three signed-7-bit corrections each (-64..63).
  * source layout: three 405-byte planes; packed output: 405 u32, one per
    physical node, components at bits 16/8/0; logical->physical permutation
    is the firmware table at 0x90f4fe.
  * first axis samples 0,64,128,192,256; the two chroma axes sample
    -128..128 step 32.
  * the optional ConvSD stage computes luma-like and chroma-like deltas,
    so component 0 is treated as the first (luma-like) axis.

What is borrowed from A7C II (reference/a7c2-tools, src/looks/looktool/native.py):
  * BT.601 coordinates, the half-cell chroma offset (+4), clipping to the
    lattice, and the 8-corner trilinear weights.
  * the RGB-domain application delta = sum(coeff*weight)/256.

What is NOT known:
  * whether the camera interpolates trilinearly, tetrahedrally, or in hardware
    with a different lattice convention;
  * the exact input colour space and whether corrections are applied in RGB,
    YCbCr, or another domain.
Therefore this module exposes two application modes and three coordinate
spaces, and every caller must say which one it used.
"""
import json
from pathlib import Path

DATA = json.loads((Path(__file__).parent / 'data' / 'grid_tables.json').read_text(encoding='utf-8'))
PERM = DATA['permutation_logical_to_physical']
AXIS0 = DATA['axis0']
AXIS12 = DATA['axis12']
NODES = 405
PLANE = 405
SOURCE_BYTES = 1280
PACKED_BYTES = 1620


def s8(v):
    v &= 255
    return v - 256 if v & 128 else v


def clamp(v, lo, hi):
    return max(lo, min(hi, v))


# --------------------------------------------------------------------------- codec

def decode_source(raw):
    """1280 B (3 x 405 s7 + 65 B tail) -> 405 x 3 corrections."""
    if len(raw) != SOURCE_BYTES:
        raise ValueError('expected 1280-byte source table')
    return [[s8(raw[i]), s8(raw[405 + i]), s8(raw[810 + i])] for i in range(NODES)]


def encode_source(corr, tail=bytes(65)):
    out = bytearray()
    for c in range(3):
        out += bytes((corr[n][c] & 255) for n in range(NODES))
    return bytes(out) + tail


def encode_packed(corr):
    """405 x 3 corrections -> 1620 B physical order (firmware permutation)."""
    words = [0] * NODES
    for logical, physical in enumerate(PERM):
        a, b, c = corr[logical]
        for v in (a, b, c):
            if not -64 <= v <= 63:
                raise ValueError('correction outside -64..63')
        words[physical] = ((a & 127) << 16) | ((b & 127) << 8) | (c & 127)
    out = bytearray()
    for w in words:
        out += bytes((w & 255, (w >> 8) & 255, (w >> 16) & 255, (w >> 24) & 255))
    return bytes(out)


def decode_packed(raw):
    if len(raw) != PACKED_BYTES:
        raise ValueError('expected 1620-byte packed table')
    words = [int.from_bytes(raw[i * 4:i * 4 + 4], 'little') for i in range(NODES)]
    corr = [[0, 0, 0] for _ in range(NODES)]
    for logical, physical in enumerate(PERM):
        w = words[physical]
        vals = [(w >> 16) & 127, (w >> 8) & 127, w & 127]
        corr[logical] = [v - 128 if v & 64 else v for v in vals]
    return corr


# --------------------------------------------------------------------------- colour

class Space:
    def __init__(self, name, kr, kb, limited):
        self.name = name
        kg = 1 - kr - kb
        self.m = [[kr, kg, kb],
                  [-kr / (2 * (1 - kb)), -kg / (2 * (1 - kb)), 0.5],
                  [0.5, -kg / (2 * (1 - kr)), -kb / (2 * (1 - kr))]]
        self.limited = limited
        self.inv = _inv3(self.m)

    def to_ycc(self, rgb):
        y = self.m[0][0] * rgb[0] + self.m[0][1] * rgb[1] + self.m[0][2] * rgb[2]
        c1 = self.m[1][0] * rgb[0] + self.m[1][1] * rgb[1] + self.m[1][2] * rgb[2]
        c2 = self.m[2][0] * rgb[0] + self.m[2][1] * rgb[1] + self.m[2][2] * rgb[2]
        if self.limited:
            y = (y - 16 / 255) * 255 / 219
            c1 *= 255 / 224
            c2 *= 255 / 224
        return y, c1, c2

    def to_rgb(self, y, c1, c2):
        if self.limited:
            y = y * 219 / 255 + 16 / 255
            c1 *= 224 / 255
            c2 *= 224 / 255
        out = []
        for row in self.inv:
            out.append(row[0] * y + row[1] * c1 + row[2] * c2)
        return out


def _inv3(m):
    a, b, c = m[0]
    d, e, f = m[1]
    g, h, i = m[2]
    det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g)
    return [[(e * i - f * h) / det, (c * h - b * i) / det, (b * f - c * e) / det],
            [(f * g - d * i) / det, (a * i - c * g) / det, (c * d - a * f) / det],
            [(d * h - e * g) / det, (b * g - a * h) / det, (a * e - b * d) / det]]


SPACES = {
    'limited601': Space('limited601', 0.299, 0.114, True),   # A7C2 reference
    'full601': Space('full601', 0.299, 0.114, False),
    'full709': Space('full709', 0.2126, 0.0722, False),
}
DEFAULT_SPACE = 'limited601'


# --------------------------------------------------------------------------- interpolation

def coordinates(rgb, space=DEFAULT_SPACE):
    return SPACES[space].to_ycc(rgb)


def locate(ycc):
    """A7 C II convention: 5/9/9 lattice with half-cell chroma offset."""
    at = [clamp(ycc[0] * 4 + 0, 0, 4),
          clamp(ycc[1] * 8 + 4, 0, 8),
          clamp(ycc[2] * 8 + 4, 0, 8)]
    lo = [min(int(at[0]), 3), min(int(at[1]), 7), min(int(at[2]), 7)]
    f = [at[k] - lo[k] for k in range(3)]
    nodes, weights = [], []
    for dy in (0, 1):
        for dc1 in (0, 1):
            for dc2 in (0, 1):
                nodes.append((lo[0] + dy) * 81 + (lo[1] + dc1) * 9 + lo[2] + dc2)
                weights.append((f[0] if dy else 1 - f[0]) *
                               (f[1] if dc1 else 1 - f[1]) *
                               (f[2] if dc2 else 1 - f[2]))
    return nodes, weights


def interpolated_delta(corr, nodes, weights, scale=256.0):
    d = [0.0, 0.0, 0.0]
    for n, w in zip(nodes, weights):
        d[0] += corr[n][0] * w
        d[1] += corr[n][1] * w
        d[2] += corr[n][2] * w
    return [v / scale for v in d]


# --------------------------------------------------------------------------- forward

IDENTITY = [[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, 1.0]]


def forward(rgb, corr, *, space=DEFAULT_SPACE, mode='rgb', response=None,
            scale=256.0, clip=True):
    """Apply a 405x3 correction grid to one RGB triple in 0..1.

    mode='rgb'  : delta is added in RGB (A7 C II reference model).
    mode='yuv'  : delta is added to (Y,Cb,Cr) and converted back to RGB.
    Returns a dict with every intermediate so tests can look at the lattice.
    """
    ycc = coordinates(rgb, space)
    nodes, weights = locate(ycc)
    delta = interpolated_delta(corr, nodes, weights, scale)

    if mode == 'rgb':
        resp = response or IDENTITY
        out = []
        for i in range(3):
            v = rgb[i] + sum(resp[i][j] * delta[j] for j in range(3))
            out.append(clamp(v, 0.0, 1.0) if clip else v)
    elif mode == 'yuv':
        out = SPACES[space].to_rgb(ycc[0] + delta[0], ycc[1] + delta[1], ycc[2] + delta[2])
        out = [clamp(v, 0.0, 1.0) if clip else v for v in out]
    else:
        raise ValueError("mode must be 'rgb' or 'yuv'")

    return {'rgb': out, 'coords': ycc, 'nodes': nodes, 'weights': weights,
            'delta': delta, 'space': space, 'mode': mode}


def zero_grid():
    return [[0, 0, 0] for _ in range(NODES)]
