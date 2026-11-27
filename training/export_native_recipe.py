"""Export fitted coefficients in the formats the camera path already uses.

Writes the 1280-byte source table and the 1620-byte packed table through the
same codec as zve10_grid_forward.py, then re-decodes both and refuses to write
a recipe whose bytes do not round-trip.
"""
import base64
import hashlib
import json
from pathlib import Path

import numpy as np

import zve10_grid_forward as G


def _sha(data):
    return hashlib.sha256(data).hexdigest()


def export(corr, out_dir, name='candidate', model=None, metrics=None, notes=''):
    corr = np.asarray(corr, dtype=int)
    if corr.shape != (405, 3):
        raise ValueError('expected 405x3 corrections')
    if np.any(corr < -64) or np.any(corr > 63):
        raise ValueError('corrections outside -64..63')

    source = G.encode_source([list(map(int, row)) for row in corr])
    packed = G.encode_packed([list(map(int, row)) for row in corr])
    if G.decode_source(source) != [list(map(int, row)) for row in corr]:
        raise ValueError('source round-trip mismatch')
    if G.decode_packed(packed) != [list(map(int, row)) for row in corr]:
        raise ValueError('packed round-trip mismatch')

    out = Path(out_dir)
    out.mkdir(parents=True, exist_ok=True)
    (out / 'grid-source-1280.bin').write_bytes(source)
    (out / 'grid-packed-1620.bin').write_bytes(packed)

    recipe = {
        'schema': 'zvc-recipe/1',
        'name': name,
        'grid_semantics': 'absolute',
        'grid_route': 'final',
        'grid_source_bytes': len(source),
        'grid_packed_bytes': len(packed),
        'grid_source_sha256': _sha(source),
        'grid_packed_sha256': _sha(packed),
        'grid_source_base64': base64.b64encode(source).decode('ascii'),
        'grid_packed_base64': base64.b64encode(packed).decode('ascii'),
        'response': None if model is None else np.asarray(model.response).tolist(),
        'anchor_source_sha256': None if model is None else _sha(G.encode_source([[int(v) for v in row] for row in model.anchor])),
        'coord_space': None if model is None else model.space,
        'coord_matrix': None if model is None else np.asarray(model.coord_matrix).tolist(),
        'coord_offset': None if model is None else np.asarray(model.coord_offset).tolist(),
        'metrics': metrics,
        'notes': notes,
        'candidate_model_only': True,
        'actual_camera_accuracy_verified': False,
    }
    (out / 'recipe.json').write_text(json.dumps(recipe, indent=2) + '\n', encoding='utf-8')
    return {'source_sha256': recipe['grid_source_sha256'],
            'packed_sha256': recipe['grid_packed_sha256'],
            'dir': str(out)}


def load_corr(path):
    """Read either export format and return 405x3 integers."""
    raw = Path(path).read_bytes()
    if len(raw) == 1280:
        return G.decode_source(raw)
    if len(raw) == 1620:
        return G.decode_packed(raw)
    raise ValueError('expected a 1280- or 1620-byte grid file')
