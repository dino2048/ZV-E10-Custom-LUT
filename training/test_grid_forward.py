"""Tests for the candidate ZV-E10 grid forward model.

Every test prints what it established; nothing here is a camera measurement.
"""
import math
import random
import sys

import zve10_grid_forward as G

random.seed(20261124)


def samples(n=400):
    out = [(0.0, 0.0, 0.0), (1.0, 1.0, 1.0), (0.5, 0.5, 0.5)]
    out += [(1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0),
            (1.0, 1.0, 0.0), (0.0, 1.0, 1.0), (1.0, 0.0, 1.0)]
    out += [(random.random(), random.random(), random.random()) for _ in range(n)]
    return out


def check(name, cond, detail=''):
    assert cond, (name, detail)
    print('PASS', name, detail)


def codec_tests():
    corr = [[random.randint(-64, 63) for _ in range(3)] for _ in range(405)]
    src = G.encode_source(corr)
    check('source is 1280 B', len(src) == 1280)
    check('source round-trip', G.decode_source(src) == corr)
    packed = G.encode_packed(corr)
    check('packed is 1620 B', len(packed) == 1620)
    check('packed round-trip', G.decode_packed(packed) == corr)
    for v in (-64, 63, -1, 0):
        c = [[v, 0, 0] for _ in range(405)]
        assert G.decode_packed(G.encode_packed(c)) == c
    print('PASS extreme values survive packing')


def zero_grid_tests():
    for space in ('limited601', 'full601', 'full709'):
        for mode in ('rgb', 'yuv'):
            worst = 0.0
            for rgb in samples(80):
                out = G.forward(rgb, G.zero_grid(), space=space, mode=mode)['rgb']
                worst = max(worst, max(abs(a - b) for a, b in zip(out, rgb)))
            check(f'zero grid identity {space}/{mode}', worst < 2e-6, f'max {worst:.2e}')


def single_node_test():
    node = 2 * 81 + 4 * 9 + 4
    corr = G.zero_grid()
    corr[node] = [8, 0, 0]
    affected = 0
    total = 0
    for rgb in samples(400):
        r = G.forward(rgb, corr)
        total += 1
        if abs(r['delta'][0]) > 0:
            affected += 1
    check('single node affects a subset', 0 < affected < total,
          f'{affected}/{total} samples')
    check('weights sum to 1', abs(sum(r['weights']) - 1.0) < 1e-12)

    # Which lattice cells does a pure mid-grey hit?
    r = G.forward((0.5, 0.5, 0.5), corr)
    check('mid-grey hits the centre node', node in r['nodes'],
          f"coords={tuple(round(v,3) for v in r['coords'])}")
    return node


def single_component_test():
    node = 2 * 81 + 4 * 9 + 4
    rgb = (0.5, 0.5, 0.5)
    for comp in range(3):
        corr = G.zero_grid()
        corr[node][comp] = 8
        out = G.forward(rgb, corr, mode='rgb')['rgb']
        changed = [i for i in range(3) if abs(out[i] - rgb[i]) > 1e-9]
        check(f'rgb mode component {comp} isolated', changed == [comp], str(changed))
    corr = G.zero_grid()
    corr[node][0] = 8
    out = G.forward(rgb, corr, mode='yuv')['rgb']
    check('yuv mode luma delta spreads to RGB channels',
          sum(abs(out[i] - rgb[i]) > 1e-9 for i in range(3)) >= 2)


def continuity_test():
    # walk along the first axis between two adjacent nodes' coordinate centres
    node_a = 1 * 81 + 4 * 9 + 4
    node_b = 2 * 81 + 4 * 9 + 4
    corr = G.zero_grid()
    corr[node_a] = [32, 0, 0]
    corr[node_b] = [-32, 0, 0]
    worst = 0.0
    prev = None
    for i in range(201):
        t = i / 200
        # solve approximately: sample luma by a grey ramp around the nodes
        rgb = (0.2 + 0.55 * t, 0.2 + 0.55 * t, 0.2 + 0.55 * t)
        d = G.forward(rgb, corr)['delta'][0]
        if prev is not None:
            worst = max(worst, abs(d - prev))
        prev = d
    check('delta is continuous along a ramp', worst < 0.02, f'max step {worst:.4f}')


def boundary_test():
    corr = G.zero_grid()
    corr[0] = [63, 63, 63]
    for rgb in [(0, 0, 0), (1, 1, 1), (0.5, 0.5, 0.5), (1, 0, 0), (0, 0, 1)]:
        for mode in ('rgb', 'yuv'):
            r = G.forward(rgb, corr, mode=mode)
            check(f'finite and clipped {mode} {rgb}',
                  all(math.isfinite(v) and 0 <= v <= 1 for v in r['rgb']))
    # coordinates are clipped to the lattice
    r = G.forward((1.0, 0.0, 0.0), corr)
    check('coordinates stay inside the lattice', all(0 <= n < 405 for n in r['nodes']))


def all_nodes_test():
    corr = [[8, 0, 0] for _ in range(405)]
    worst = 0.0
    for rgb in samples(60):
        d = G.forward(rgb, corr)['delta'][0]
        worst = max(worst, abs(d - 8 / 256))
    check('uniform grid gives a constant delta', worst < 1e-12, f'max {worst:.2e}')


def extreme_test():
    corr = [[63, -64, 63] for _ in range(405)]
    for rgb in samples(60):
        r = G.forward(rgb, corr)
        assert all(0 <= v <= 1 for v in r['rgb'])
        assert abs(r['delta'][0] - 63 / 256) < 1e-12
        assert abs(r['delta'][1] + 64 / 256) < 1e-12
    check('extreme grid stays in range', True)
    # quantisation: 1 LSB is 1/256 in the A7C2 scale
    corr = G.zero_grid()
    node = 2 * 81 + 4 * 9 + 4
    corr[node] = [1, 0, 0]
    # a grey whose Y coordinate lands exactly on the node-2 centre
    y_raw = 0.5 * 219 / 255 + 16 / 255
    d = G.forward((y_raw, y_raw, y_raw), corr)['delta'][0]
    check('one LSB is a measurable delta', abs(d - 1 / 256) < 1e-12, f'{d:.6f}')


def a7c2_reference_test():
    """Reproduce A7 C II native.py coordinates/interpolation exactly."""
    kr, kb = 0.299, 0.114
    kg = 1 - kr - kb
    m = [[kr, kg, kb],
         [-kr / (2 * (1 - kb)), -kg / (2 * (1 - kb)), 0.5],
         [0.5, -kg / (2 * (1 - kr)), -kb / (2 * (1 - kr))]]
    worst_ids = worst_w = worst_delta = 0.0
    corr = [[random.randint(-64, 63) for _ in range(3)] for _ in range(405)]
    for rgb in samples(200):
        y = sum(m[0][i] * rgb[i] for i in range(3))
        c1 = sum(m[1][i] * rgb[i] for i in range(3))
        c2 = sum(m[2][i] * rgb[i] for i in range(3))
        coords = [(y - 16 / 255) * 255 / 219, c1 * 255 / 224, c2 * 255 / 224]
        at = [min(max(coords[0] * 4 + 0, 0), 4),
              min(max(coords[1] * 8 + 4, 0), 8),
              min(max(coords[2] * 8 + 4, 0), 8)]
        lo = [min(int(at[0]), 3), min(int(at[1]), 7), min(int(at[2]), 7)]
        f = [at[k] - lo[k] for k in range(3)]
        ids, ws = [], []
        for dy in (0, 1):
            for d1 in (0, 1):
                for d2 in (0, 1):
                    ids.append((lo[0] + dy) * 81 + (lo[1] + d1) * 9 + lo[2] + d2)
                    ws.append((f[0] if dy else 1 - f[0]) *
                              (f[1] if d1 else 1 - f[1]) *
                              (f[2] if d2 else 1 - f[2]))
        ref = [sum(corr[n][i] * w for n, w in zip(ids, ws)) / 256 for i in range(3)]
        r = G.forward(rgb, corr, space='limited601')
        worst_ids = max(worst_ids, max(abs(a - b) for a, b in zip(ids, r['nodes'])))
        worst_w = max(worst_w, max(abs(a - b) for a, b in zip(ws, r['weights'])))
        worst_delta = max(worst_delta, max(abs(a - b) for a, b in zip(ref, r['delta'])))
    check('A7C2 ids match', worst_ids == 0)
    check('A7C2 weights match', worst_w < 1e-15, f'{worst_w:.2e}')
    check('A7C2 delta match', worst_delta < 1e-15, f'{worst_delta:.2e}')


def main():
    codec_tests()
    zero_grid_tests()
    single_node_test()
    single_component_test()
    continuity_test()
    boundary_test()
    all_nodes_test()
    extreme_test()
    a7c2_reference_test()
    print('all grid-forward tests passed')
    return 0


if __name__ == '__main__':
    sys.exit(main())
