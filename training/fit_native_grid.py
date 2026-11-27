"""Fit the 1215 signed-7 grid coefficients with a FROZEN camera response.

Revision 2 (phase-7 review):
  * the camera response is never trained here; only known measured pairs may
    change it (train_response.py);
  * coefficients are solved as `d = corr - anchor`, then exported as the
    absolute grid `corr = anchor + d`; corr == anchor reproduces the baseline;
  * bounds are derived from both the signed-7 range and the anchor, not from
    an assumed zero Standard;
  * optional perceptual row weights (dark-region and high-error emphasis) are
    a weighted least-squares approximation of the A7 IV loss; the exact
    CIEDE2000/top-5% objective is not reproduced by LSQR.

Fixed: coordinate map, trilinear lattice, response, scale /256.
"""
import numpy as np
from scipy import sparse
from scipy.sparse.linalg import lsqr

import evaluate_fit as E
import zve10_response_model as R

NODES = 405
COEFFS = 1215


def smoothness(weight=0.0):
    rows, cols, vals = [], [], []
    r = 0
    for comp in range(3):
        for y in range(5):
            for u in range(9):
                for v in range(9):
                    n = y * 81 + u * 9 + v
                    for ok, step in ((1 <= y <= 3, 81), (1 <= u <= 7, 9), (1 <= v <= 7, 1)):
                        if not ok:
                            continue
                        for off, k in ((-step, 1), (0, -2), (step, 1)):
                            rows.append(r)
                            cols.append((n + off) * 3 + comp)
                            vals.append(k)
                        r += 1
    return sparse.coo_matrix((vals, (rows, cols)), shape=(r, COEFFS)).tocsr()


def _row_weights(rgb, target, perceptual, dark_weight):
    if not perceptual:
        return np.ones(len(rgb))
    lab = E.srgb_to_lab(np.clip(target, 0, 1))
    dark = (lab[:, 0] >= 5) & (lab[:, 0] <= 35)
    return np.sqrt(1.0 + dark_weight * dark.astype(float))


def _solve(design, response, b, lam, lower, upper, weights, passes=2):
    a = R.design_matrix(design, response)
    sw = np.repeat(weights, 3)
    a = sparse.diags(sw) @ a
    bb = b * sw
    s = smoothness()
    if lam:
        s = s * np.sqrt(lam)
        a = sparse.vstack([a, s]).tocsr()
        bb = np.concatenate([bb, np.zeros(s.shape[0])])
    d = lsqr(a, bb, atol=1e-10, btol=1e-10, iter_lim=4000)[0]
    d = np.clip(d, lower, upper)
    for _ in range(passes):
        free = (d > lower + 1e-9) & (d < upper - 1e-9)
        if not free.any():
            break
        resid = bb - a @ d
        corr = lsqr(a[:, free], resid, atol=1e-10, btol=1e-10, iter_lim=4000)[0]
        d[free] = np.clip(d[free] + corr, lower[free], upper[free])
    return d


def fit(rgb, target, model=None, *, lam=1e-4, iterations=3, trust=64,
        quantize=False, perceptual=False, dark_weight=2.0):
    model = model or R.Zve10ResponseModel()
    if model.residual is not None and getattr(model.residual, 'enabled', False):
        raise ValueError('disable the nonlinear residual before linear fitting')
    response_before = model.response.copy()
    rgb = np.atleast_2d(np.asarray(rgb, float))
    target = np.atleast_2d(np.asarray(target, float))
    if rgb.shape != target.shape:
        raise ValueError('rgb/target shape mismatch')

    anchor = np.asarray(model.anchor, float).reshape(NODES, 3)
    lower = np.maximum(-64 - anchor, -trust).reshape(-1)
    upper = np.minimum(63 - anchor, trust).reshape(-1)

    design = model.design(rgb)
    b = (target - rgb).reshape(-1)
    weights = _row_weights(rgb, target, perceptual, dark_weight)

    d = np.zeros((NODES, 3))
    history = []
    for _ in range(iterations):
        d = _solve(design, model.response, b, lam, lower, upper, weights).reshape(NODES, 3)
        corr = anchor + d
        history.append(E.score(model.forward(rgb, corr)['rgb'], target))

    corr = anchor + d
    out = {'corr': corr, 'd': d, 'response': model.response.copy(),
           'history': history, 'quantized': None}
    if quantize:
        q = np.clip(np.rint(corr), -64, 63).astype(int)
        q = refine(rgb, target, model, q)
        out['quantized'] = q
        out['quantized_score'] = E.score(model.forward(rgb, q)['rgb'], target)
    if not np.array_equal(model.response, response_before):
        raise RuntimeError('camera response changed during LUT fitting')
    return out


def _node_weights(design):
    table = {}
    for k in range(8):
        nodes = design['nodes'][:, k]
        w = design['weights'][:, k]
        order = np.argsort(nodes, kind='stable')
        nodes_s, w_s = nodes[order], w[order]
        start = 0
        while start < len(nodes_s):
            stop = start
            node = nodes_s[start]
            while stop < len(nodes_s) and nodes_s[stop] == node:
                stop += 1
            table.setdefault(int(node), []).append((order[start:stop], w_s[start:stop]))
            start = stop
    return {node: (np.concatenate([p[0] for p in parts]),
                   np.concatenate([p[1] for p in parts]))
            for node, parts in table.items()}


def refine(rgb, target, model, corr, sweeps=2):
    """Greedy +-1 integer refinement; uses the same R[:, comp] direction."""
    design = model.design(rgb)
    corr = np.asarray(corr, int).copy()
    pred = model.forward(rgb, corr)['rgb']
    table = _node_weights(design)
    for _ in range(sweeps):
        changed = 0
        for node, (idx, w) in table.items():
            base = pred[idx]
            cur = ((base - target[idx]) ** 2).sum()
            for comp in range(3):
                for delta in (1, -1):
                    cand = base + (w * delta / model.scale)[:, None] * model.response[:, comp][None, :]
                    sse = ((cand - target[idx]) ** 2).sum()
                    if sse < cur - 1e-15:
                        base, cur = cand, sse
                        corr[node, comp] = int(np.clip(corr[node, comp] + delta, -64, 63))
                        changed += 1
            pred[idx] = base
        if not changed:
            break
    return corr
