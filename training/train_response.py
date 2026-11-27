"""Train the ZV-E10 response blocks from paired data.

Two very different operations, kept separate on purpose (same distinction as
the A7 IV tree):

  * fitting native JSON to an existing camera model  -> fit_native_grid.py
  * training a *new* camera model from measurements  -> this file

The public A7 IV tree ships a frozen model; the training data and weights are
not in the repository. Here every block is a placeholder until ZV-E10
measurements exist, and nothing is presented as calibrated.
"""
import numpy as np
from scipy.optimize import minimize

import evaluate_fit as E
import zve10_grid_forward as G
import zve10_response_model as R


class ResponseResidual:
    """Optional linear + quadratic residual on the interpolated amplitude.

    A7 IV uses a small MLP for this term. Without ZV-E10 data we expose a
    parametric stand-in that can be fitted by least squares; `enabled=False`
    keeps the model exactly linear in the grid coefficients.
    """

    def __init__(self, enabled=False):
        self.enabled = enabled
        self.linear = np.zeros((3, 3))
        self.quad = np.zeros((3, 3))

    def features(self, amp):
        return np.concatenate([amp, amp * np.abs(amp)], axis=1)

    def fit(self, amp, residual_rgb):
        if not self.enabled:
            return self
        x = self.features(amp)
        coef, *_ = np.linalg.lstsq(x, residual_rgb, rcond=None)
        self.linear, self.quad = coef[:3].T, coef[3:].T
        return self

    def apply(self, amp):
        if not self.enabled:
            return np.zeros_like(amp)
        return amp @ self.linear.T + (amp * np.abs(amp)) @ self.quad.T


def fit_response_from_pairs(rgb_before, rgb_after, corr, model=None):
    """Fit the 3x3 response from MEASURED pairs and a KNOWN native grid.

    This is camera-model calibration, not LUT fitting. Never pass a .cube
    target here: the grid must be the one that was actually installed when the
    photo was taken.
    """
    model = model or R.Zve10ResponseModel()
    model.fit_response(rgb_before, corr, rgb_after)
    return model.response


def calibrate_coordinates(rgb, target, corr, model=None, maxiter=400, seed_matrix=None):
    """Finite-difference fit of the 3x3 coordinate warp (needs real probes).

    The lattice weights are piecewise constant in the coordinates, so the loss
    is only piecewise smooth; Nelder-Mead is used instead of a gradient method.
    Returns (model, loss) and never claims convergence to the camera truth.
    """
    model = model or R.Zve10ResponseModel()
    if seed_matrix is not None:
        model.coord_matrix = np.asarray(seed_matrix, float).copy()
    x0 = np.concatenate([model.coord_matrix.reshape(-1), model.coord_offset])

    def unpack(theta):
        model.coord_matrix = theta[:9].reshape(3, 3)
        model.coord_offset = theta[9:]

    def loss(theta):
        unpack(theta)
        pred = model.forward(rgb, corr)['rgb']
        return float(((pred - target) ** 2).mean())

    res = minimize(loss, x0, method='Nelder-Mead',
                   options={'maxiter': maxiter, 'xatol': 1e-4, 'fatol': 1e-8})
    unpack(res.x)
    return model, float(res.fun)


def calibrate_then_fit(rgb_baseline, anchor_corr, measured, model=None, **fit_kwargs):
    """Calibrate the response from one measured pair set, then freeze it.

    `anchor_corr` must be the native grid that was installed for `measured`.
    The LUT fitter itself never changes the response.
    """
    import fit_native_grid as F
    model = model or R.Zve10ResponseModel()
    fit_response_from_pairs(rgb_baseline, measured, anchor_corr, model)
    return F.fit(rgb_baseline, measured, model, **fit_kwargs)


def report(model, rgb, target, corr=None):
    """Score a trained model on a split; never labels it a camera result."""
    corr = G.zero_grid() if corr is None else corr
    pred = model.forward(rgb, corr)['rgb']
    out = E.score(pred, target)
    out['response'] = model.response.tolist()
    out['coord_matrix'] = model.coord_matrix.tolist()
    out['coord_offset'] = model.coord_offset.tolist()
    out['actual_camera_accuracy_verified'] = False
    return out
