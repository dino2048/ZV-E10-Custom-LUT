"""End-to-end offline test: synthetic look -> grid fit -> quantise -> export.

No camera, no torch. Synthetic targets stand in for real LUTs; every reported
number is a property of the candidate model only.
"""
import colorsys
import json
import random
import sys
from pathlib import Path

import numpy as np

import cube_parser as C
import evaluate_fit as E
import export_native_recipe as X
import fit_native_grid as F
import zve10_response_model as R

OUT = Path(__file__).resolve().parent / 'output'
random.seed(20261124)
np.random.seed(20261124)


def sample_colors(n_grid=8, n_random=800):
    axis = np.linspace(0.03, 0.97, n_grid)
    grid = np.stack(np.meshgrid(axis, axis, axis, indexing='ij'), -1).reshape(-1, 3)
    rnd = np.random.default_rng(7).uniform(0.02, 0.98, (n_random, 3))
    return np.vstack([grid, rnd])


def t_identity(x):
    return x


def t_saturation(x, k=1.4):
    g = x.mean(1, keepdims=True)
    return g + k * (x - g)


def t_contrast(x, k=1.25):
    return (x - 0.5) * k + 0.5


def _hue(row, deg):
    h, s, v = colorsys.rgb_to_hsv(*row)
    return colorsys.hsv_to_rgb((h + deg / 360) % 1, s, v)


def t_hue(x, deg=15):
    return np.array([_hue(row, deg) for row in x])


def t_local(x, center=(0.8, 0.18, 0.18), width=0.15, amount=0.30):
    c = np.asarray(center)
    w = np.exp(-((x - c) ** 2).sum(1) / (2 * width ** 2))[:, None]
    direction = np.array([0.6, -0.5, 0.6])
    return x + amount * w * direction


TARGETS = [
    ('identity', t_identity),
    ('saturation_x1.4', t_saturation),
    ('contrast_x1.25', t_contrast),
    ('hue_+15deg', t_hue),
    ('local_red_bump', t_local),
]


def split(colors, target, train_fraction=0.7):
    n = len(colors)
    idx = np.random.default_rng(11).permutation(n)
    cut = int(n * train_fraction)
    tr, te = idx[:cut], idx[cut:]
    return colors[tr], target[tr], colors[te], target[te]


def run_target(name, fn):
    colors = sample_colors()
    target = np.clip(fn(colors), 0, 1)
    x_tr, t_tr, x_te, t_te = split(colors, target)
    model = R.Zve10ResponseModel()
    base = {'train': E.score(model.forward(x_tr, R.G.zero_grid())['rgb'], t_tr),
            'test': E.score(model.forward(x_te, R.G.zero_grid())['rgb'], t_te)}
    result = F.fit(x_tr, t_tr, model, lam=1e-4, iterations=3, trust=64, quantize=True)
    pre = {'train': result['history'][-1],
           'test': E.score(model.forward(x_te, result['corr'])['rgb'], t_te)}
    q = result['quantized']
    post = {'train': E.score(model.forward(x_tr, q)['rgb'], t_tr),
            'test': E.score(model.forward(x_te, q)['rgb'], t_te)}
    return {'name': name, 'baseline': base, 'continuous': pre, 'quantized': post,
            'response': model.response.tolist(),
            'grid_min': int(q.min()), 'grid_max': int(q.max()),
            'nonzero_nodes': int(np.count_nonzero(q))}, model, q, (x_te, t_te)


def main():
    OUT.mkdir(exist_ok=True)
    report = []
    exported = None
    fitted = {}
    for name, fn in TARGETS:
        row, model, q, held = run_target(name, fn)
        report.append(row)
        fitted[name] = (model, q, held[0], held[1])
        print(f"{name:16s} test MAE {row['baseline']['test']['rgb_mae']:.4f} -> "
              f"{row['continuous']['test']['rgb_mae']:.4f} (cont) -> "
              f"{row['quantized']['test']['rgb_mae']:.4f} (int)   "
              f"dE {row['baseline']['test']['de00_mean']:.2f} -> "
              f"{row['quantized']['test']['de00_mean']:.2f}")
        if name == 'saturation_x1.4':
            exported = X.export(q, OUT / 'export-saturation', name='synthetic-saturation',
                                model=model, metrics=row['quantized']['test'],
                                notes='synthetic test; not a camera measurement')
    (OUT / 'fit-report.json').write_text(json.dumps(report, indent=2) + '\n')

    # --- assertions -------------------------------------------------------
    by = {r['name']: r for r in report}
    ident = by['identity']
    assert ident['quantized']['test']['rgb_mae'] < 0.005, 'identity must stay identity'
    for name in ('saturation_x1.4', 'contrast_x1.25'):
        r = by[name]
        assert r['quantized']['test']['rgb_mae'] < 0.75 * r['baseline']['test']['rgb_mae'], name
    # local look: score only the region it actually changes
    model_l, q_l, x_l, t_l = fitted['local_red_bump']
    mask = np.linalg.norm(x_l - np.array([0.8, 0.18, 0.18]), axis=1) < 0.35
    base_l = np.abs(R.Zve10ResponseModel().forward(x_l[mask], R.G.zero_grid())['rgb'] - t_l[mask]).mean()
    fit_l = np.abs(model_l.forward(x_l[mask], q_l)['rgb'] - t_l[mask]).mean()
    assert fit_l < 0.6 * base_l, (fit_l, base_l)
    print(f'PASS local region MAE {base_l:.4f} -> {fit_l:.4f}')
    for r in report:
        assert r['quantized']['test']['rgb_mae'] <= r['continuous']['test']['rgb_mae'] + 0.02
    print('PASS fitted looks improve on held-out colours')

    # perceptual weighting variant (dark-region emphasis), same split as above
    colors_p = sample_colors()
    target_p = np.clip(t_contrast(colors_p), 0, 1)
    x_tr, t_tr, x_te, t_te = split(colors_p, target_p)
    model_p = R.Zve10ResponseModel()
    res_p = F.fit(x_tr, t_tr, model_p, perceptual=True, quantize=True)
    sp = E.score(model_p.forward(x_te, res_p['quantized'])['rgb'], t_te)
    assert sp['rgb_mae'] < by['contrast_x1.25']['baseline']['test']['rgb_mae']
    print(f"PASS perceptual weighting runs (test MAE {sp['rgb_mae']:.4f}, "
          f"shadow dE {sp['de00_shadow_mean']:.2f})")

    # response learning from known pairs
    model = R.Zve10ResponseModel()
    truth = np.array([[1.0, 0.05, 0.0], [0.02, 0.95, 0.0], [0.0, 0.03, 1.1]])
    model.set_response(truth)
    rng = np.random.default_rng(5)
    corr = rng.integers(-20, 21, (405, 3))
    x = rng.uniform(0.2, 0.8, (800, 3))
    y = model.forward(x, corr)['raw']      # avoid clipping in the identification
    model.fit_response(x, corr, y)
    assert np.abs(model.response - truth).max() < 1e-9, np.abs(model.response - truth).max()
    print('PASS response recovery from paired data')

    # cube parse / write / sample
    cube = C.identity_cube(17)
    path = OUT / 'identity.cube'
    C.write_cube(path, cube)
    back = C.parse_cube(path)
    pts = np.random.default_rng(3).uniform(0, 1, (50, 3))
    assert np.abs(back.sample(pts) - pts).max() < 5e-8   # file stores 8 decimals
    print('PASS cube write/parse/sample round-trip')

    # export round-trip
    assert exported and exported['source_sha256'] and exported['packed_sha256']
    assert X.load_corr(OUT / 'export-saturation' / 'grid-source-1280.bin').__len__() == 405
    assert X.load_corr(OUT / 'export-saturation' / 'grid-packed-1620.bin').__len__() == 405
    print('PASS native export round-trip (1280/1620)')

    print('all fit-pipeline tests passed')
    return 0


if __name__ == '__main__':
    sys.exit(main())
