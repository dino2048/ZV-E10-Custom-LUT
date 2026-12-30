"""Refit Fuji grids under the effective chroma response reported in issue #4."""

import argparse
import hashlib
import io
import json
import math
import os
from pathlib import Path
import struct
import sys
import tempfile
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
A = P.CHROMA_COMPAND_A
K = P.CHROMA_COMPAND_K


def read_bundle(raw):
    recipes = P.unpack_bundle_bytes(raw)
    for r in recipes:
        r.pop("flags", None)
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
    return P.compress_ycc(ycc)


def expand(z):
    return P.expand_ycc(z)


def chroma_design(z):
    return P.build_grid_design(z, grid_model='nonlinear')


def render(z, design, grid):
    return np.clip(P.expand_ycc(z + (design @ grid) / 256.) @ P.M_YCC2RGB.T, 0., 1.)


def fit_grid(pre, target, standard, split, old, *, neutral_chroma_lock: bool = False, blind_test: bool = False):
    z = compress(pre @ P.M_RGB2YCC.T)
    design = chroma_design(z)
    train, valid, test = (split == label for label in ('train', 'valid', 'test'))
    # In --blind-test mode, only convert train & valid (tune) targets so holdout test rows can be NaN!
    target_lab = np.zeros_like(target, dtype=np.float64)
    if blind_test:
        tv_mask = train | valid
        target_lab[tv_mask] = E.srgb_to_lab(target[tv_mask])
    else:
        target_lab = E.srgb_to_lab(target)
    source_lab = E.srgb_to_lab(standard)
    train_design = design[train]
    delta = (compress(target[train] @ P.M_RGB2YCC.T) - z[train]) * 256.
    roughness = P.build_curvature_405()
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
    if neutral_chroma_lock:
        low[:, 1:] = 0
        high[:, 1:] = 0

    def errors(grid, select):
        return FL.ciede2000_error(render(z[select], design[select], grid), target_lab[select])

    def rank(error):
        return float(error.mean() + .12 * np.percentile(error, 95))

    old_seed = old.copy()
    if neutral_chroma_lock:
        old_seed[:, 1:] = 0
    baseline = errors(old, valid)
    best_grid, best_score, best_lambda = old.copy(), rank(baseline), None
    for lam in (.22, .49, .9):
        weight = base_weight.copy()
        for _ in range(4):
            lhs = (train_design.T @ train_design.multiply(weight[:, None])).toarray()
            lhs += lam ** 2 * smooth + np.diag(ridge ** 2)
            rhs = train_design.T @ (delta * weight[:, None]) + ridge[:, None] ** 2 * old_seed
            grid = np.clip(np.rint(solve(lhs, rhs, assume_a='pos')), low, high).astype(int)
            if neutral_chroma_lock:
                grid[:, 1:] = 0
            error = errors(grid, train)
            weight = base_weight * np.minimum(1., 3. / np.maximum(error, 1e-6))
        error = errors(grid, valid)
        score = rank(error)
        if score < best_score and np.percentile(error, 95) <= np.percentile(baseline, 95):
            best_grid, best_score, best_lambda = grid, score, lam

    def stats(error):
        return dict(mean=float(error.mean()), p95=float(np.percentile(error, 95)))

    out_stats = dict(lambda_=best_lambda, valid_before=stats(baseline), valid_after=stats(errors(best_grid, valid)))
    if blind_test:
        out_stats.update(blind_test=True, test_before=None, test_after=None, test_linear_old=None, test_linear_new=None)
    else:
        out_stats.update(
            test_before=stats(errors(old, test)),
            test_after=stats(errors(best_grid, test)),
            test_linear_old=stats(FL.ciede2000_error(P.apply_grid(pre[test], old, grid_model='linear'), target_lab[test])),
            test_linear_new=stats(FL.ciede2000_error(P.apply_grid(pre[test], best_grid, grid_model='linear'), target_lab[test])),
        )
    return best_grid, out_stats


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--training-zip', required=True, type=Path, help='Upstream M4 RFCEX training archive')
    parser.add_argument('--baseline-dir', required=True, type=Path,
                        help='Directory with 01-default-18.bin/03-fuji-digital-12.bin (or legacy default-18.bin/fuji-rfcex-12.bin)')
    parser.add_argument('--output-dir', required=True, type=Path, help='Directory for the two new bundles and score report')
    parser.add_argument('--refit-acros', action='store_true',
                        help='Also refit ACROS 3D grid with strict neutral-chroma lock (default: score ACROS on still_sub1 and retain)')
    parser.add_argument('--blind-test', action='store_true',
                        help='Mask out holdout test targets with NaN before fitting & bundle sealing so zero test labels are read')
    parser.add_argument('--default-bundle', type=str, default=None,
                        help='Optional filename inside --baseline-dir for the 18-slot default bundle')
    parser.add_argument('--fuji-bundle', type=str, default=None,
                        help='Optional filename inside --baseline-dir for the 12-slot Fuji bundle')
    args = parser.parse_args()
    if not args.baseline_dir.is_dir():
        parser.error(f'--baseline-dir is not an existing directory: {args.baseline_dir}')
    if args.output_dir.resolve() == args.baseline_dir.resolve() or (
        args.output_dir.exists() and os.path.samefile(args.output_dir, args.baseline_dir)
    ):
        parser.error('--output-dir must differ from --baseline-dir')

    candidate_pairs = (
        ('01-default-18.bin', '03-fuji-digital-12.bin'),
        ('default-18.bin', 'fuji-rfcex-12.bin'),
        ('Default-18-Fuji-RFCEX.bin', 'fuji-rfcex-12.bin'),
    )
    if (args.default_bundle is None) != (args.fuji_bundle is None):
        parser.error('--default-bundle and --fuji-bundle must be provided together or omitted together')
    if args.default_bundle is not None and args.fuji_bundle is not None:
        for opt_name, val in (('--default-bundle', args.default_bundle), ('--fuji-bundle', args.fuji_bundle)):
            if not isinstance(val, str) or not val or val != val.strip():
                parser.error(f'{opt_name} must be a non-empty bare filename, got {val!r}')
            p_val = Path(val)
            if p_val.is_absolute() or p_val.drive or p_val.name != val or val in ('.', '..'):
                parser.error(f'{opt_name} must be a bare filename inside --baseline-dir, got {val!r}')
        default_name, fuji_name = args.default_bundle, args.fuji_bundle
        if default_name == fuji_name:
            parser.error('--default-bundle and --fuji-bundle must refer to two distinct files')
        src_def_p = args.baseline_dir / default_name
        src_fuj_p = args.baseline_dir / fuji_name
        if not (src_def_p.is_file() and src_fuj_p.is_file()):
            parser.error(f'--baseline-dir missing specified bundles ({default_name}, {fuji_name})')
        if os.path.samefile(src_def_p, src_fuj_p):
            parser.error('--default-bundle and --fuji-bundle must not alias the same underlying file')
    else:
        matched = next((pair for pair in candidate_pairs if all((args.baseline_dir / n).is_file() for n in pair)), None)
        if matched is None:
            parser.error(f'--baseline-dir must contain one of {candidate_pairs} (or pass --default-bundle / --fuji-bundle)')
        default_name, fuji_name = matched
        if os.path.samefile(args.baseline_dir / default_name, args.baseline_dir / fuji_name):
            parser.error(f'matched baseline bundles alias the same file: {default_name}, {fuji_name}')

    # Pre-flight output safety check BEFORE reading/fitting: reject symlinks, hardlinks (st_nlink > 1),
    # or any target aliasing --training-zip or any file inside --baseline-dir!
    protected_inputs = [p for p in [args.training_zip, *args.baseline_dir.iterdir()] if p.exists()]

    def _assert_safe_output_targets() -> None:
        if args.output_dir.is_symlink():
            raise RuntimeError(f'refusing symlink --output-dir: {args.output_dir}')
        if args.output_dir.exists() and os.path.samefile(args.output_dir, args.baseline_dir):
            raise RuntimeError('--output-dir aliases --baseline-dir')
        for out_name in (default_name, fuji_name, 'scores.json'):
            cand = args.output_dir / Path(out_name).name
            if cand.is_symlink():
                raise RuntimeError(f'refusing symlink output target: {cand}')
            if cand.exists():
                st = cand.stat()
                if st.st_nlink > 1:
                    raise RuntimeError(f'refusing hardlinked output target (st_nlink={st.st_nlink}): {cand}')
                for inp in protected_inputs:
                    if os.path.samefile(cand, inp):
                        raise RuntimeError(f'refusing output target aliasing protected input {inp}: {cand}')

    _assert_safe_output_targets()

    inputs, hashes = read_arrays(args.training_zip)
    raw, split = inputs['after_sscs'].astype(float), inputs['split'].astype(str)
    if args.blind_test:
        te_mask = (split == 'test')
        keep_mask = ~te_mask
        for f_key in FUJI.values():
            raw_arr = inputs[f_key]
            arr_f = np.full(raw_arr.shape, np.nan, dtype=np.float64)
            arr_f[keep_mask] = np.asarray(raw_arr[keep_mask], dtype=np.float64)
            inputs[f_key] = arr_f
    calib = P.load_reference_calibration()
    axis_sub1 = P.G0S1_GAMMA_AXIS
    luma = np.asarray(calib['chroma_luma_weights'])
    st_gamma_sub1 = P.STOCK_GAMMA_SUB1

    def standard(base):
        return P.forward_four_stage(base, calib['st_seed_matrix_q10'], calib['st_seed_coef'],
                                    st_gamma_sub1, axis=axis_sub1, luma=luma)

    provia = inputs['PROVIA']
    neutral = ((split == 'train') & (np.ptp(provia, axis=1) < .015) &
               (provia.mean(axis=1) > .15) & (provia.mean(axis=1) < .85))
    if not neutral.any():
        raise RuntimeError('no neutral midtone PROVIA training samples found for exposure scaling')
    divisor = minimize_scalar(lambda x: np.mean((standard(raw[neutral] / x).mean(axis=1) -
                                                  provia[neutral].mean(axis=1)) ** 2),
                              bounds=(10000, 35000), method='bounded').x
    base = raw / divisor
    st_rgb = standard(base)

    bundles = {name: (args.baseline_dir / name).read_bytes() for name in (default_name, fuji_name)}
    sources = {name: read_bundle(data) for name, data in bundles.items()}
    expected_fuji_ids = {f'fuji-{k}' for k in FUJI}
    expected_shared_ids = {'fuji-provia', 'fuji-cc', 'fuji-nc', 'fuji-reala', 'fuji-nn', 'fuji-acros'}
    if len(sources[default_name]) != 18:
        raise RuntimeError(f'{default_name}: expected 18 slots in default bundle, got {len(sources[default_name])}')
    fuji_ids_actual = [r['id'] for r in sources[fuji_name]]
    if len(fuji_ids_actual) != 12 or set(fuji_ids_actual) != expected_fuji_ids:
        raise RuntimeError(f'{fuji_name}: expected exact 12 Fuji IDs, got {fuji_ids_actual}')
    recipes = {r['id']: r for r in sources[fuji_name]}
    shared_in_default = {r['id'] for r in sources[default_name]} & expected_fuji_ids
    if shared_in_default != expected_shared_ids:
        raise RuntimeError(
            f'{default_name}: expected exact 6 shared Fuji IDs {sorted(expected_shared_ids)}, got {sorted(shared_in_default)}'
        )
    if not all(r == recipes[r['id']] for r in sources[default_name] if r['id'] in recipes):
        raise RuntimeError(f'shared Fuji slots in {default_name} diverge from {fuji_name}')
    outputs, scores = {}, {}
    for ident, recipe in recipes.items():
        film = FUJI[ident.removeprefix('fuji-')]
        c8 = P.daylight_coef8(recipe) if 'coef24' in recipe else recipe['coef']
        gamma_sub1 = P.resample_gamma_g0s1(recipe['gamma96'])
        pre = P.forward_four_stage(base, recipe['matrix'], c8, gamma_sub1, axis=axis_sub1, luma=luma)
        old = P.decode_grid_u32(recipe['grid_1620']) if recipe['grid_enabled'] else np.zeros((405, 3), dtype=int)
        if film == 'ACROS' and not args.refit_acros:
            pred_acros = P.apply_grid(pre, old, grid_model=P.DEFAULT_GRID_MODEL) if recipe['grid_enabled'] else pre
            va_m = (split == 'valid')
            de_va = FL.ciede2000_error(pred_acros[va_m], E.srgb_to_lab(inputs[film][va_m]))
            if args.blind_test:
                scores[ident] = {
                    'retained': True,
                    'blind_test': True,
                    'gamma_slot': 'still_sub1',
                    'valid_after': {'mean': float(de_va.mean()), 'p95': float(np.percentile(de_va, 95))},
                    'test_after': None,
                }
            else:
                te_m = (split == 'test')
                de_te = FL.ciede2000_error(pred_acros[te_m], E.srgb_to_lab(inputs[film][te_m]))
                scores[ident] = {
                    'retained': True,
                    'gamma_slot': 'still_sub1',
                    'valid_after': {'mean': float(de_va.mean()), 'p95': float(np.percentile(de_va, 95))},
                    'test_after': {'mean': float(de_te.mean()), 'p95': float(np.percentile(de_te, 95))},
                    'max_channel_spread_test': float(np.ptp(pred_acros[te_m], axis=1).max()),
                }
            continue
        grid, score = fit_grid(pre, inputs[film], st_rgb, split, old,
                               neutral_chroma_lock=(film == 'ACROS'), blind_test=args.blind_test)
        score['gamma_slot'] = 'still_sub1'
        score['changed_words'] = int(np.count_nonzero(np.any(grid != old, axis=1)))
        if score['changed_words']:
            outputs[ident] = dict(recipe, grid_enabled=bool(np.any(grid != 0)),
                                  grid_1620=(P.encode_grid_u32(grid) if np.any(grid != 0) else []),
                                  revision=recipe['revision'] + 1)
        scores[ident] = score
        print(ident, score, flush=True)

    result = dict(source_sha256=hashes, divisor=float(divisor), gamma_slot='still_sub1',
                  split={s: int(np.count_nonzero(split == s)) for s in ('train', 'valid', 'test')},
                  recipes=scores, bundles={})
    payloads = {}
    unpacked_by_bundle = {}
    for name, recipes_in_bundle in sources.items():
        expected = [outputs.get(r['id'], r) for r in recipes_in_bundle]
        payload = pack_bundle([
            dict(r, schema=SCHEMA_V2, coef24=(r['coef24'] if 'coef24' in r else static_coef24(r['coef'])))
            for r in expected
        ])
        unpacked_chk = P.unpack_bundle_bytes(payload, require_v2=True)
        if len(unpacked_chk) != len(expected):
            raise RuntimeError(f'{name}: unpacked count {len(unpacked_chk)} != {len(expected)}')
        unpacked_by_bundle[name] = {r['id']: r for r in unpacked_chk}
        # Mandatory post-export byte-unpacked replay check across BOTH bundles (NaN-safe mean + P95 + shared slots)!
        for unp_rec in unpacked_chk:
            ident = unp_rec['id']
            if ident not in recipes:
                continue
            film = FUJI[ident.removeprefix('fuji-')]
            va_m = (split == 'valid')
            pred_va = P.forward_recipe(base[va_m], unp_rec, luma=luma, gamma_slot='still_sub1')
            de_va = FL.ciede2000_error(pred_va, E.srgb_to_lab(inputs[film][va_m]))
            unp_va = {'mean': float(de_va.mean()), 'p95': float(np.percentile(de_va, 95))}
            for metric_k in ('mean', 'p95'):
                ref_va = float(scores[ident]['valid_after'][metric_k])
                if not (math.isfinite(unp_va[metric_k]) and math.isfinite(ref_va)) or abs(unp_va[metric_k] - ref_va) >= 1e-12:
                    raise RuntimeError(f"{name}/{ident}: post-pack valid {metric_k} {unp_va[metric_k]} != {ref_va}")
            if not args.blind_test:
                te_m = (split == 'test')
                pred_te = P.forward_recipe(base[te_m], unp_rec, luma=luma, gamma_slot='still_sub1')
                de_te = FL.ciede2000_error(pred_te, E.srgb_to_lab(inputs[film][te_m]))
                unp_te = {'mean': float(de_te.mean()), 'p95': float(np.percentile(de_te, 95))}
                for metric_k in ('mean', 'p95'):
                    ref_te = float(scores[ident]['test_after'][metric_k])
                    if not (math.isfinite(unp_te[metric_k]) and math.isfinite(ref_te)) or abs(unp_te[metric_k] - ref_te) >= 1e-12:
                        raise RuntimeError(f"{name}/{ident}: post-pack test {metric_k} {unp_te[metric_k]} != {ref_te}")
                if name == fuji_name:
                    scores[ident]['unpacked_test'] = unp_te
            if name == fuji_name:
                scores[ident]['unpacked_valid'] = unp_va
        payloads[name] = payload
        result['bundles'][name] = dict(bytes=len(payload), sha256=hashlib.sha256(payload).hexdigest(),
                                       slots=[r['id'] for r in expected])
    # Verify complete unpacked shared entries match identically between output default & Fuji bundles
    for sid in sorted(expected_shared_ids):
        if unpacked_by_bundle[default_name].get(sid) != unpacked_by_bundle[fuji_name].get(sid):
            raise RuntimeError(f'output shared entry {sid} diverges between {default_name} and {fuji_name}')

    args.output_dir.mkdir(parents=True, exist_ok=True)
    _assert_safe_output_targets()
    out_root = args.output_dir.resolve()
    files_to_write = {
        **{Path(name).name: payload for name, payload in payloads.items()},
        'scores.json': (json.dumps(result, indent=2) + '\n').encode('utf-8'),
    }
    staged_tmps: list[tuple[Path, Path]] = []
    try:
        for safe_name, raw_bytes in files_to_write.items():
            dest_p = (args.output_dir / safe_name)
            if dest_p.resolve().parent != out_root:
                raise RuntimeError(f'refusing unsafe write outside --output-dir: {dest_p}')
            fd, tmp_str = tempfile.mkstemp(prefix=f'.tmp_{safe_name}_', dir=str(out_root))
            tmp_p = Path(tmp_str)
            try:
                with os.fdopen(fd, 'wb') as f_out:
                    f_out.write(raw_bytes)
                    f_out.flush()
            except Exception:
                tmp_p.unlink(missing_ok=True)
                raise
            staged_tmps.append((tmp_p, dest_p))
        for tmp_p, dest_p in staged_tmps:
            os.replace(tmp_p, dest_p)
    finally:
        for tmp_p, _ in staged_tmps:
            if tmp_p.exists():
                tmp_p.unlink(missing_ok=True)


if __name__ == '__main__':
    main()
