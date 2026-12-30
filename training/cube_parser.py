"""Minimal .cube parser/sampler/writer for the offline fitter.

Only the 3D LUT subset is supported: TITLE, LUT_3D_SIZE, DOMAIN_MIN/MAX and
r g b triples. 1D LUTs and shaper curves are rejected explicitly rather than
silently ignored.
"""
import numpy as np


class Cube:
    def __init__(self, size, data, domain_min=(0.0, 0.0, 0.0), domain_max=(1.0, 1.0, 1.0), title=''):
        self.size = int(size)
        self.data = np.asarray(data, dtype=np.float64).reshape(self.size, self.size, self.size, 3)
        self.domain_min = np.asarray(domain_min, dtype=np.float64)
        self.domain_max = np.asarray(domain_max, dtype=np.float64)
        self.title = title
        if not np.all(self.domain_max > self.domain_min):
            raise ValueError('DOMAIN_MAX must exceed DOMAIN_MIN')

    def __repr__(self):
        return f'Cube(size={self.size}, title={self.title!r}, range={self.data.min():.3f}..{self.data.max():.3f})'

    def sample(self, rgb):
        """Sample at rgb expressed in the cube's declared domain.

        Input is clamped to [DOMAIN_MIN, DOMAIN_MAX] and mapped linearly onto
        the lattice, so a non-default domain is honoured instead of being
        treated as 0..1.
        """
        rgb = np.atleast_2d(np.asarray(rgb, dtype=np.float64))
        if not np.isfinite(rgb).all():
            raise ValueError('non-finite sample request')
        clipped = np.clip(rgb, self.domain_min, self.domain_max)
        pos = (clipped - self.domain_min) / (self.domain_max - self.domain_min) * (self.size - 1)
        lo = np.minimum(pos.astype(int), self.size - 2)
        f = pos - lo
        out = np.zeros((len(rgb), 3))
        for corner in np.ndindex(2, 2, 2):
            c = np.asarray(corner)
            at = lo + c
            w = np.prod(np.where(c, f, 1 - f), axis=1)
            out += w[:, None] * self.data[at[:, 0], at[:, 1], at[:, 2]]
        return out

    def sample_tetrahedral(self, rgb):
        """Cinema-grade 4-vertex tetrahedral interpolation matching standard 3D LUT engines."""
        rgb = np.atleast_2d(np.asarray(rgb, dtype=np.float64))
        if not np.isfinite(rgb).all():
            raise ValueError('non-finite sample request')
        clipped = np.clip(rgb, self.domain_min, self.domain_max)
        pos = (clipped - self.domain_min) / (self.domain_max - self.domain_min) * (self.size - 1)
        lo = np.minimum(pos.astype(np.int32), self.size - 2)
        frac = pos - lo
        x, y, z = frac[:, 0], frac[:, 1], frac[:, 2]
        x_ge_y = x >= y
        x_le_y = x <= y
        largest = np.where(x_ge_y, np.where(x >= z, 0, 2), np.where(y >= z, 1, 2))
        smallest = np.where(x_le_y, np.where(x <= z, 0, 2), np.where(y <= z, 1, 2))
        a = np.maximum(np.maximum(x, y), z)
        c = np.minimum(np.minimum(x, y), z)
        b = np.maximum(np.minimum(x, y), np.minimum(np.maximum(x, y), z))
        s = self.size
        flat = self.data.reshape(-1, 3)
        sx, sy, sz = s * s, s, 1
        base = lo[:, 0] * sx + lo[:, 1] * sy + lo[:, 2]
        top = base + sx + sy + sz
        m1 = base + np.where(largest == 0, sx, np.where(largest == 1, sy, sz))
        m2 = top - np.where(smallest == 0, sx, np.where(smallest == 1, sy, sz))
        return (
            (1.0 - a)[:, None] * flat[base]
            + (a - b)[:, None] * flat[m1]
            + (b - c)[:, None] * flat[m2]
            + c[:, None] * flat[top]
        )


def parse_cube(path):
    title = ''
    size = None
    domain_min = np.array([0.0, 0.0, 0.0])
    domain_max = np.array([1.0, 1.0, 1.0])
    values = []
    with open(path, 'r', encoding='utf-8', errors='replace') as fh:
        for line in fh:
            line = line.strip()
            if not line or line.startswith('#'):
                continue
            head = line.split()[0].upper()
            if head == 'TITLE':
                title = line[len('TITLE'):].strip().strip('"')
            elif head == 'LUT_3D_SIZE':
                size = int(line.split()[1])
            elif head == 'DOMAIN_MIN':
                domain_min = np.array([float(v) for v in line.split()[1:4]])
            elif head == 'DOMAIN_MAX':
                domain_max = np.array([float(v) for v in line.split()[1:4]])
            elif head in ('LUT_1D_SIZE', 'LUT_1D_INPUT_RANGE', 'LUT_3D_INPUT_RANGE'):
                raise ValueError(f'unsupported cube keyword: {head}')
            else:
                try:
                    values.append([float(v) for v in line.split()[:3]])
                except ValueError:
                    raise ValueError(f'unparsable cube line: {line!r}')
    if size is None:
        raise ValueError('missing LUT_3D_SIZE')
    if not 2 <= size <= 129:
        raise ValueError('LUT_3D_SIZE outside 2..129')
    if len(values) != size ** 3:
        raise ValueError(f'expected {size**3} entries, found {len(values)}')
    # .cube lists red fastest; convert to an [r, g, b] array.
    data = np.asarray(values, dtype=np.float64).reshape(size, size, size, 3).transpose(2, 1, 0, 3)
    return Cube(size, data, domain_min, domain_max, title)


def write_cube(path, cube):
    lines = ['TITLE "%s"' % cube.title, f'LUT_3D_SIZE {cube.size}',
             'DOMAIN_MIN %.8f %.8f %.8f' % tuple(cube.domain_min),
             'DOMAIN_MAX %.8f %.8f %.8f' % tuple(cube.domain_max)]
    for b in range(cube.size):
        for g in range(cube.size):
            for r in range(cube.size):
                lines.append('%.8f %.8f %.8f' % tuple(cube.data[r, g, b]))
    with open(path, 'w', encoding='utf-8', newline='\n') as fh:
        fh.write('\n'.join(lines) + '\n')


def identity_cube(size=17, title='identity'):
    axis = np.linspace(0.0, 1.0, size)
    data = np.stack(np.meshgrid(axis, axis, axis, indexing='ij'), axis=-1)
    return Cube(size, data.reshape(-1, 3), title=title)


def functional_cube(fn, size=17, title='synthetic'):
    """Build a cube by evaluating fn on the lattice (fn maps Nx3 -> Nx3)."""
    axis = np.linspace(0.0, 1.0, size)
    grid = np.stack(np.meshgrid(axis, axis, axis, indexing='ij'), axis=-1).reshape(-1, 3)
    data = np.clip(fn(grid), 0.0, 1.0)
    return Cube(size, data, title=title)
