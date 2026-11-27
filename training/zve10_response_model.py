"""ZV-E10 response model (v2): frozen camera response, absolute grid + anchor.

Conventions fixed in this revision:

  * `response` R is 3x3 with ROW = output RGB channel and COLUMN = grid
    component:   out = x + R @ amp            (column-vector form)
    Equivalently, with row vectors: out = x + amp @ R.T.
  * `corr` is the ABSOLUTE native grid (405x3). `anchor` is the camera's
    Standard grid. The model predicts
        out = x + R @ (amp(corr) - amp(anchor))
    where x is the measured Standard image (i.e. after the anchor grid).
    corr == anchor therefore reproduces x exactly: 0% strength = Standard.
  * The camera response is NEVER fitted from a .cube target. It is only
    trained from measured pairs (known grid perturbation -> real photo), which
    lives in train_response.py and is not called by the LUT fitter.

No torch dependency; the model is affine in the coefficients when the
response and residual are fixed, which fit_native_grid.py exploits.
"""
import numpy as np

import zve10_grid_forward as G


IDENTITY = np.eye(3)


class Zve10ResponseModel:
    def __init__(self, space=G.DEFAULT_SPACE, scale=256.0, response=None,
                 coord_matrix=None, coord_offset=None, anchor=None,
                 residual=None):
        self.space = space
        self.scale = float(scale)
        self.response = IDENTITY.copy() if response is None else np.asarray(response, float).copy()
        if self.response.shape != (3, 3):
            raise ValueError('response must be 3x3 (rows = output channels)')
        self.coord_matrix = np.eye(3) if coord_matrix is None else np.asarray(coord_matrix, float).copy()
        self.coord_offset = np.zeros(3) if coord_offset is None else np.asarray(coord_offset, float).copy()
        self.anchor = G.zero_grid() if anchor is None else [[int(v) for v in row] for row in anchor]
        if np.asarray(self.anchor).shape != (405, 3):
            raise ValueError('anchor must be 405x3')
        self.residual = residual          # optional ResponseResidual, default None

    # ---------------------------------------------------------------- lattice
    def coordinates(self, rgb):
        ycc = np.asarray([G.SPACES[self.space].to_ycc(row) for row in np.atleast_2d(rgb)], float)
        return ycc @ self.coord_matrix.T + self.coord_offset

    def design(self, rgb):
        rgb = np.atleast_2d(np.asarray(rgb, float))
        ycc = self.coordinates(rgb)
        nodes, weights = [], []
        for row in ycc:
            n, w = G.locate(tuple(row))
            nodes.append(n)
            weights.append(w)
        return {'rgb': rgb, 'coords': ycc,
                'nodes': np.asarray(nodes, dtype=np.int16),
                'weights': np.asarray(weights, dtype=np.float64)}

    def amplitude(self, corr, design):
        corr = np.asarray(corr, float)
        amp = np.zeros((len(design['rgb']), 3))
        for k in range(8):
            amp += corr[design['nodes'][:, k]] * design['weights'][:, k, None]
        return amp / self.scale

    def forward(self, rgb, corr, anchor=None):
        design = self.design(rgb)
        base = self.anchor if anchor is None else anchor
        amp = self.amplitude(corr, design) - self.amplitude(base, design)
        if self.residual is not None and getattr(self.residual, 'enabled', False):
            amp = amp + self.residual.apply(amp)
        out = design['rgb'] + amp @ self.response.T
        return {'rgb': np.clip(out, 0, 1), 'raw': out, 'design': design,
                'amplitude': amp, 'response': self.response.copy()}

    # ------------------------------------------------------------- training
    def set_response(self, matrix):
        m = np.asarray(matrix, float)
        if m.shape != (3, 3):
            raise ValueError('response must be 3x3')
        self.response = m
        return self

    def fit_response(self, rgb, corr, target, anchor=None):
        """Closed-form 3x3 response from MEASURED pairs only.

        Do not call this with a .cube target: that would train the camera model
        on the look being fitted (see fit_native_grid.py for the frozen path).
        """
        d = self.forward(rgb, corr, anchor=anchor)
        a = d['amplitude']
        b = np.asarray(target, float) - d['design']['rgb']
        m, *_ = np.linalg.lstsq(a, b, rcond=None)
        self.response = m.T          # rows = output channels
        return self.response


def design_matrix(design, response, n_nodes=405, scale=256.0):
    """Sparse A with shape (3N, 3*nodes): pred - x = A @ d (d = corr - anchor).

    Column (comp, node) flows through response[out, comp].
    """
    from scipy import sparse
    if response.shape != (3, 3):
        raise ValueError('response must be 3x3')
    n = len(design['rgb'])
    rows, cols, vals = [], [], []
    for k in range(8):
        node = design['nodes'][:, k]
        w = design['weights'][:, k] / scale
        for comp in range(3):
            for out in range(3):
                rows.append(np.arange(n) * 3 + out)
                cols.append(node * 3 + comp)
                vals.append(w * response[out, comp])
    return sparse.coo_matrix((np.concatenate(vals),
                              (np.concatenate(rows), np.concatenate(cols))),
                             shape=(3 * n, 3 * n_nodes)).tocsr()
