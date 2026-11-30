"""Refit Fuji grids under the effective chroma response reported in issue #4."""

import argparse
import hashlib
import io
import json
from pathlib import Path
import struct
import sys
from zipfile import ZipFile
import zlib

import numpy as np
from scipy.linalg import solve
from scipy.optimize import minimize_scalar

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))

import evaluate_fit as E
import fit_look as FL
import pipeline_model as P
from zve10_look_schema import BUNDLE_ENTRY_SIZE, SCHEMA, SCHEMA_V2, pack_bundle, pack_recipe_entry, static_coef24

FUJI = dict(zip(
    ('cc', 'nc', 'nn', 'astia', 'velvia', 'pnhi', 'pnstd', 'provia', 'reala',
     'eterna', 'ebb', 'acros'),
    ('CC', 'CLASSIC_NEG', 'NOSTALGIC_NEG', 'ASTIA', 'VELVIA', 'PRO_NEG_HI',
     'PRO_NEG_STD', 'PROVIA', 'REALA_ACE', 'ETERNA', 'ETERNA_BLEACH_BYPASS', 'ACROS'),
))
A = np.array([0.2601, 0.2539])
K = np.array([2.7235, 2.7382])


def read_bundle(raw):
    magic, version, count, size = struct.unpack_from('<8sIII', raw)
    assert magic == b'ZVLOOK01' and version == 1 and size == BUNDLE_ENTRY_SIZE
    assert 1 <= count <= 18 and len(raw) == 24 + count * size
    assert zlib.crc32(raw[:-4]) == struct.unpack_from('<I', raw, len(raw) - 4)[0]
    recipes = []
    for i in range(count):
        start = 20 + i * size
        entry = raw[start:start + size]
        ident, name, rev, flags, *defaults = struct.unpack_from('<32s64sIIbbbbBB2x', entry)
        recipe = dict(schema=SCHEMA, id=ident.rstrip(b'\0').decode(), name=name.rstrip(b'\0').decode(),
                      revision=rev, grid_enabled=bool(flags & 1),
                      defaults=dict(zip(('contrast', 'highlights', 'shadows', 'saturation', 'fade', 'strength10'), defaults)),
                      matrix=list(struct.unpack_from('<9h', entry, 112)),
                      coef=list(struct.unpack_from('<8h', entry, 132)),
                      gamma96=list(struct.unpack_from('<96I', entry, 148)),
                      grid_1620=list(struct.unpack_from('<405I', entry, 532)) if flags & 1 else [])
        assert pack_recipe_entry(recipe, version=1) == entry
        recipes.append(recipe)
    return recipes


def read_arrays(path):
    with ZipFile(path) as archive:
        files = {}
        hashes = {}
        for name in ('sony_input.npz', 'fuji_targets.npz'):
            member, = (entry for entry in archive.namelist() if entry.endswith('/charts/' + name))
            payload = archive.read(member)
            hashes[name] = hashlib.sha256(payload).hexdigest()
            with np.load(io.BytesIO(payload)) as arrays:
                keys = ('after_sscs', 'split') if name == 'sony_input.npz' else tuple(FUJI.values())
                files.update((key, arrays[key]) for key in keys)
    return files, hashes


def compress(ycc):
    out = ycc.copy()
    chroma = ycc[:, 1:]
    out[:, 1:] = np.sign(chroma) * np.log1p(K / A * np.abs(chroma)) / K
    return out


def expand(z):
    out = z.copy()
    chroma = z[:, 1:]
    out[:, 1:] = np.sign(chroma) * A / K * np.expm1(K * np.abs(chroma))
    return out


def chroma_design(z):
    coords = z.copy()
    # Keep the model's physical endpoints at +/-0.5 while interpolating on the compressed axes.
    coords[:, 1:] *= .5 / compress(np.full((1, 3), .5))[0, 1:]
    return P.build_trilinear_matrix(coords)


def render(z, design, grid):
    return np.clip(expand(z + (design @ grid) / 256.) @ P.M_YCC2RGB.T, 0., 1.)


def fit_grid(pre, target, standard, split, old):
    z = compress(pre @ P.M_RGB2YCC.T)
    design = chroma_design(z)
    train, valid, test = (split == label for label in ('train', 'valid', 'test'))
    target_lab = E.srgb_to_lab(target)
    source_lab = E.srgb_to_lab(standard)
    train_design = design[train]
    delta = (compress(target[train] @ P.M_RGB2YCC.T) - z[train]) * 256.
    roughness = P.build_laplacian_405()
    smooth = (roughness.T @ roughness).toarray()
    ridge = np.full(405, .35)
    ridge[:81] = .6
    ridge[40] = 1.7
    base_weight = FL.balanced_weights(source_lab[train]) ** 2
    # Display-space clipping gives a weaker constraint on the pre-clipping residual.
    base_weight *= np.where(np.any((target[train] <= 3/255) | (target[train] >= 252/255), axis=1), .15, 1.)
    low = np.tile([-40, -56, -56], (405, 1))
    high = -low
    low[:81], high[:81] = [-20, -36, -36], [20, 36, 36]

    def errors(grid, select):
        return FL.ciede2000_error(render(z[select], design[select], grid), target_lab[select])

    def rank(error):
        return float(error.mean() + .12 * np.percentile(error, 95))

    baseline = errors(old, valid)
    best_grid, best_score, best_lambda = old, rank(baseline), None
    for lam in (.22, .49, .9):
        weight = base_weight.copy()
        for _ in range(4):
            lhs = (train_design.T @ train_design.multiply(weight[:, None])).toarray()
            lhs += lam ** 2 * smooth + np.diag(ridge ** 2)
            rhs = train_design.T @ (delta * weight[:, None]) + ridge[:, None] ** 2 * old
            grid = np.clip(np.rint(solve(lhs, rhs, assume_a='pos')), low, high).astype(int)
            error = errors(grid, train)
            weight = base_weight * np.minimum(1., 3. / np.maximum(error, 1e-6))
        error = errors(grid, valid)
        score = rank(error)
        if score < best_score and np.percentile(error, 95) <= np.percentile(baseline, 95):
            best_grid, best_score, best_lambda = grid, score, lam

    def stats(error):
        return dict(mean=float(error.mean()), p95=float(np.percentile(error, 95)))

    return best_grid, dict(lambda_=best_lambda, valid_before=stats(baseline),
                           valid_after=stats(errors(best_grid, valid)),
                           test_before=stats(errors(old, test)), test_after=stats(errors(best_grid, test)),
                           test_linear_old=stats(FL.ciede2000_error(P.apply_grid(pre[test], old), target_lab[test])),
                           test_linear_new=stats(FL.ciede2000_error(P.apply_grid(pre[test], best_grid), target_lab[test])))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--training-zip', required=True, type=Path, help='Upstream M4 RFCEX training archive')
    parser.add_argument('--baseline-dir', required=True, type=Path,
                        help='Directory with the v0.2.0 default-18.bin and fuji-rfcex-12.bin')
    parser.add_argument('--output-dir', required=True, type=Path, help='Directory for the two new bundles and score report')
    args = parser.parse_args()
    if args.output_dir.resolve() == args.baseline_dir.resolve():
        parser.error('--output-dir must differ from --baseline-dir')
    inputs, hashes = read_arrays(args.training_zip)
    raw, split = inputs['after_sscs'].astype(float), inputs['split'].astype(str)
    calib = P.load_reference_calibration()
    axis = P.build_gamma_axis(calib['gamma_axis_exponents'])
    luma = np.asarray(calib['chroma_luma_weights'])

    def standard(base):
        return P.forward_four_stage(base, calib['st_seed_matrix_q10'], calib['st_seed_coef'],
                                    P.STOCK_GAMMA, axis=axis, luma=luma)

    provia = inputs['PROVIA']
    neutral = ((split == 'train') & (np.ptp(provia, axis=1) < .015) &
               (provia.mean(axis=1) > .15) & (provia.mean(axis=1) < .85))
    assert neutral.any()
    divisor = minimize_scalar(lambda x: np.mean((standard(raw[neutral] / x).mean(axis=1) -
                                                  provia[neutral].mean(axis=1)) ** 2),
                              bounds=(10000, 35000), method='bounded').x
    base = raw / divisor
    st_rgb = standard(base)
    bundles = {name: (args.baseline_dir / name).read_bytes() for name in ('default-18.bin', 'fuji-rfcex-12.bin')}
    sources = {name: read_bundle(data) for name, data in bundles.items()}
    recipes = {r['id']: r for r in sources['fuji-rfcex-12.bin']}
    assert all(r == recipes[r['id']] for r in sources['default-18.bin'] if r['id'] in recipes)
    outputs, scores = {}, {}
    for ident, recipe in recipes.items():
        film = FUJI[ident.removeprefix('fuji-')]
        if film == 'ACROS':
            scores[ident] = {'retained': 'Preserve the existing monochrome recipe for comparison'}
            continue
        pre = P.forward_four_stage(base, recipe['matrix'], recipe['coef'], recipe['gamma96'], axis=axis, luma=luma)
        old = P.decode_grid_u32(recipe['grid_1620']) if recipe['grid_enabled'] else np.zeros((405, 3), dtype=int)
        grid, score = fit_grid(pre, inputs[film], st_rgb, split, old)
        score['changed_words'] = int(np.count_nonzero(np.any(grid != old, axis=1)))
        if score['changed_words']:
            outputs[ident] = dict(recipe, grid_enabled=True, grid_1620=P.encode_grid_u32(grid),
                                  revision=recipe['revision'] + 1)
        scores[ident] = score
        print(ident, score, flush=True)

    result = dict(source_sha256=hashes, divisor=float(divisor), split={s: int(np.count_nonzero(split == s))
                  for s in ('train', 'valid', 'test')}, recipes=scores, bundles={})
    payloads = {}
    for name, recipes_in_bundle in sources.items():
        expected = [outputs.get(r['id'], r) for r in recipes_in_bundle]
        payload = pack_bundle([dict(r, schema=SCHEMA_V2, coef24=static_coef24(r['coef']))
                               for r in expected])
        payloads[name] = payload
        result['bundles'][name] = dict(bytes=len(payload), sha256=hashlib.sha256(payload).hexdigest(),
                                       slots=[r['id'] for r in expected])
    args.output_dir.mkdir(parents=True, exist_ok=True)
    for name, payload in payloads.items():
        (args.output_dir / name).write_bytes(payload)
    (args.output_dir / 'scores.json').write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')


if __name__ == '__main__':
    main()
