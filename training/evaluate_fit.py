"""Error metrics for the offline fitter: RGB MAE/P95, CIEDE2000, shadow/neutral."""
import numpy as np


def srgb_to_lab(rgb):
    x = np.clip(np.asarray(rgb, float), 0, 1)
    lin = np.where(x <= 0.04045, x / 12.92, ((x + 0.055) / 1.055) ** 2.4)
    m = np.array([[0.4124564, 0.3575761, 0.1804375],
                  [0.2126729, 0.7151522, 0.0721750],
                  [0.0193339, 0.1191920, 0.9503041]])
    v = (lin @ m.T) / np.array([0.95047, 1.0, 1.08883])
    d = 6 / 29
    f = np.where(v > d ** 3, np.cbrt(np.maximum(v, 1e-20)), v / (3 * d * d) + 4 / 29)
    return np.stack((116 * f[:, 1] - 16, 500 * (f[:, 0] - f[:, 1]),
                     200 * (f[:, 1] - f[:, 2])), axis=1)


def delta_e_2000(lab1, lab2):
    L1, a1, b1 = lab1.T
    L2, a2, b2 = lab2.T
    norm = lambda a, b: np.sqrt(a * a + b * b + 1e-24)
    c1, c2 = norm(a1, b1), norm(a2, b2)
    cb = (c1 + c2) / 2
    g = 0.5 * (1 - np.sqrt(cb ** 7 / (cb ** 7 + 25 ** 7)))
    ap1, ap2 = (1 + g) * a1, (1 + g) * a2
    cp1, cp2 = norm(ap1, b1), norm(ap2, b2)
    hp1 = np.mod(np.arctan2(b1, ap1), 2 * np.pi)
    hp2 = np.mod(np.arctan2(b2, ap2), 2 * np.pi)
    dl, dc = L2 - L1, cp2 - cp1
    dh = hp2 - hp1
    zero = (cp1 * cp2) < 1e-20
    dh = np.where(zero, 0.0, np.where(dh > np.pi, dh - 2 * np.pi,
                                      np.where(dh < -np.pi, dh + 2 * np.pi, dh)))
    dH = 2 * np.sqrt(cp1 * cp2) * np.sin(dh / 2)
    lb = (L1 + L2) / 2
    cp = (cp1 + cp2) / 2
    hp = np.where(zero, hp1 + hp2,
                  np.where(np.abs(hp1 - hp2) <= np.pi, (hp1 + hp2) / 2,
                           np.where(hp1 + hp2 < 2 * np.pi,
                                    (hp1 + hp2 + 2 * np.pi) / 2,
                                    (hp1 + hp2 - 2 * np.pi) / 2)))
    t = (1 - .17 * np.cos(hp - np.pi / 6) + .24 * np.cos(2 * hp)
         + .32 * np.cos(3 * hp + np.pi / 30) - .20 * np.cos(4 * hp - 63 * np.pi / 180))
    sl = 1 + .015 * (lb - 50) ** 2 / np.sqrt(20 + (lb - 50) ** 2)
    sc = 1 + .045 * cp
    sh = 1 + .015 * cp * t
    rt = (-2 * np.sqrt(cp ** 7 / (cp ** 7 + 25 ** 7))
          * np.sin(np.pi / 3 * np.exp(-((hp * 180 / np.pi - 275) / 25) ** 2)))
    return np.sqrt(np.maximum((dl / sl) ** 2 + (dc / sc) ** 2 + (dH / sh) ** 2
                              + rt * (dc / sc) * (dH / sh), 1e-24))


def score(prediction, target):
    p = np.clip(np.asarray(prediction, float), 0, 1)
    t = np.clip(np.asarray(target, float), 0, 1)
    if p.shape != t.shape:
        raise ValueError('prediction/target shape mismatch')
    pl, tl = srgb_to_lab(p), srgb_to_lab(t)
    de = delta_e_2000(pl, tl)
    err = np.abs(p - t)
    shadow = (tl[:, 0] >= 5) & (tl[:, 0] <= 35)
    chroma = np.hypot(tl[:, 1], tl[:, 2])
    neutral = chroma < 2
    return {
        'count': int(len(p)),
        'rgb_mae': float(err.mean()),
        'rgb_p95': float(np.quantile(err, 0.95)),
        'rgb_max': float(err.max()),
        'de00_mean': float(de.mean()),
        'de00_p95': float(np.quantile(de, 0.95)),
        'de00_shadow_mean': float(de[shadow].mean()) if shadow.any() else None,
        'de00_neutral_mean': float(de[neutral].mean()) if neutral.any() else None,
        'unit': 'RGB in 0..1; CIEDE2000 on sRGB D65 Lab',
        'physical_camera_test': False,
    }


def compare(reference, candidate, label=''):
    """Return metric deltas (candidate - reference); negative is better."""
    keys = ('rgb_mae', 'rgb_p95', 'de00_mean', 'de00_p95')
    return {k: round(candidate[k] - reference[k], 6) for k in keys}
