"""Math-consistency tests: response direction, anchor, residual, cube domain."""
import sys

import numpy as np

import cube_parser as C
import evaluate_fit as E
import fit_native_grid as F
import train_response as T
import zve10_grid_forward as G
import zve10_response_model as R

ASYM = np.array([[1.0, 0.20, 0.0],
                 [0.0, 0.90, 0.10],
                 [0.05, 0.0, 1.10]])


def check(name, cond, detail=''):
    assert cond, (name, detail)
    print('PASS', name, detail)


def direction_tests():
    rng = np.random.default_rng(1)
    rgb = rng.uniform(0.1, 0.9, (40, 3))
    corr = rng.integers(-40, 41, (405, 3))
    model = R.Zve10ResponseModel(response=ASYM)
    f = model.forward(rgb, corr)
    expected = rgb + f['amplitude'] @ ASYM.T
    check('forward uses out = x + R @ amp',
          np.abs(f['raw'] - expected).max() < 1e-12)
    wrong = rgb + f['amplitude'] @ ASYM
    check('transposed direction is detectably different',
          np.abs(f['raw'] - wrong).max() > 1e-3)

    a = R.design_matrix(f['design'], ASYM)
    d = np.asarray(corr, float).reshape(-1)
    delta = (a @ d).reshape(-1, 3)
    check('design_matrix matches forward',
          np.abs(delta - (f['raw'] - rgb)).max() < 1e-12)

    # single node exactly at the lattice centre
    y_raw = 0.5 * 219 / 255 + 16 / 255
    probe = np.array([[y_raw, y_raw, y_raw]])
    node = 2 * 81 + 4 * 9 + 4
    for comp in range(3):
        c = G.zero_grid()
        c[node][comp] = 1
        f1 = model.forward(probe, c)
        check(f'refine direction comp {comp}',
              np.abs(f1['raw'][0] - (probe[0] + ASYM[:, comp] / 256)).max() < 1e-12)


def anchor_tests():
    rng = np.random.default_rng(2)
    anchor = np.zeros((405, 3), int)
    for node in (0, 100, 202, 300, 404):
        anchor[node] = [3, -2, 1]
    model = R.Zve10ResponseModel(response=ASYM, anchor=anchor)
    rgb = rng.uniform(0.1, 0.9, (50, 3))
    f = model.forward(rgb, anchor)
    check('corr == anchor reproduces the baseline (0%)',
          np.abs(f['raw'] - rgb).max() < 1e-12)

    d = rng.integers(-10, 11, (405, 3))
    corr = anchor + d
    f2 = model.forward(rgb, corr)
    amp = (model.amplitude(corr, f2['design']) - model.amplitude(anchor, f2['design']))
    check('forward is relative to the anchor',
          np.abs(f2['raw'] - (rgb + amp @ ASYM.T)).max() < 1e-12)

    # fit must return the anchor when the target is the baseline image
    res = F.fit(rgb, rgb, model, iterations=2, quantize=True)
    check('fit of an identity target returns the anchor',
          np.abs(res['quantized'] - anchor).max() == 0,
          f"max delta {np.abs(res['quantized'] - anchor).max()}")


def frozen_response_test():
    model = R.Zve10ResponseModel(response=ASYM)
    before = model.response.copy()
    rng = np.random.default_rng(3)
    rgb = rng.uniform(0.1, 0.9, (60, 3))
    target = np.clip(rgb + 0.05, 0, 1)
    F.fit(rgb, target, model, iterations=2)
    check('LUT fitting never changes the camera response',
          np.array_equal(model.response, before))


def residual_tests():
    rng = np.random.default_rng(4)
    rgb = rng.uniform(0.1, 0.9, (30, 3))
    corr = rng.integers(-20, 21, (405, 3))
    plain = R.Zve10ResponseModel(response=ASYM)
    res = T.ResponseResidual(enabled=True)
    res.linear = np.array([[0.3, 0, 0], [0, -0.2, 0], [0, 0, 0.1]])
    with_res = R.Zve10ResponseModel(response=ASYM, residual=res)
    a = plain.forward(rgb, corr)['raw']
    b = with_res.forward(rgb, corr)['raw']
    check('residual enters the forward pass', np.abs(a - b).max() > 1e-3)
    try:
        F.fit(rgb, rgb, with_res)
    except ValueError:
        print('PASS linear fitter refuses an enabled residual')
    else:
        raise AssertionError('enabled residual accepted by the linear fitter')


def cube_domain_test():
    size = 5
    axis = np.linspace(0.1, 0.9, size)
    data = np.stack(np.meshgrid(axis, axis, axis, indexing='ij'), -1).reshape(-1, 3)
    cube = C.Cube(size, data, domain_min=(0.1, 0.1, 0.1), domain_max=(0.9, 0.9, 0.9))
    pts = np.array([[0.1, 0.1, 0.1], [0.9, 0.9, 0.9], [0.5, 0.5, 0.5], [0.0, 1.0, 0.5]])
    got = cube.sample(pts)
    want = np.array([[0.1, 0.1, 0.1], [0.9, 0.9, 0.9], [0.5, 0.5, 0.5], [0.1, 0.9, 0.5]])
    check('non-default DOMAIN is honoured and clamped',
          np.abs(got - want).max() < 1e-12)

    import tempfile
    from pathlib import Path
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / 'domain-0.1-0.9.cube'
        C.write_cube(path, cube)
        back = C.parse_cube(path)
    check('domain survives write/parse',
          np.allclose(back.domain_min, cube.domain_min) and np.allclose(back.domain_max, cube.domain_max))
    check('domain cube round-trip sample',
          np.abs(back.sample(pts) - want).max() < 5e-8)


def cube_fit_test():
    cube = C.functional_cube(lambda x: x.mean(1, keepdims=True) + 1.4 * (x - x.mean(1, keepdims=True)), 17)
    colors = np.random.default_rng(9).uniform(0.03, 0.97, (600, 3))
    target = cube.sample(colors)
    model = R.Zve10ResponseModel()
    base = E.score(model.forward(colors, model.anchor)['rgb'], target)
    res = F.fit(colors[:420], target[:420], model, quantize=True)
    test = E.score(model.forward(colors[420:], res['quantized'])['rgb'], target[420:])
    check('non-identity .cube improves held-out colours',
          test['rgb_mae'] < 0.8 * base['rgb_mae'],
          f"{base['rgb_mae']:.4f} -> {test['rgb_mae']:.4f}")


def main():
    direction_tests()
    anchor_tests()
    frozen_response_test()
    residual_tests()
    cube_domain_test()
    cube_fit_test()
    print('all model-consistency tests passed')
    return 0


if __name__ == '__main__':
    sys.exit(main())
