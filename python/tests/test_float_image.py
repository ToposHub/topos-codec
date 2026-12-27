"""Cross-check the public Python sequence API, C codec and image manifest."""
from dataclasses import dataclass
from fractions import Fraction
import json
from pathlib import Path
from types import SimpleNamespace

import numpy as np
import pytest

from topos_codec import TOPOS_IMAGE_TIERS, ToposImageCodec, ToposImageSequenceEncoder
from topos_codec.topos_image_binding import TC_IMG_IDSC_FLAG_FLOAT_HIGHLIGHTS


@dataclass
class Config:
    profile: str
    has_alpha: bool
    alpha_premultiplied: bool
    width: int = 64
    height: int = 32
    fps: Fraction = Fraction(24)
    crf: int = 0
    pix_fmt: str = ""


def test_public_image_tier_registry():
    spec = Path(__file__).resolve().parents[2] / "docs/image/capability_manifest.json"
    tiers = json.loads(spec.read_text(encoding="utf-8"))["tiers"]
    tiers.pop("$comment", None)
    assert tiers.keys() == TOPOS_IMAGE_TIERS.keys()
    for tier, preset in tiers.items():
        for field in ("image_profile", "pixel_format", "bit_depth", "qmatrix", "qp"):
            assert preset[field] == getattr(TOPOS_IMAGE_TIERS[tier], field), (tier, field)


@pytest.mark.parametrize("tier", ["float-proxy", "float-lt", "float-standard", "float-hq", "float-xq"])
@pytest.mark.parametrize("alpha", [None, "straight", "premultiplied"])
def test_float_roundtrip(tmp_path, tier, alpha):
    config = Config(tier, alpha is not None, alpha == "premultiplied")
    spec = Path(__file__).resolve().parents[2] / "docs/image/capability_manifest.json"
    preset = json.loads(spec.read_text(encoding="utf-8"))["tiers"][tier]
    assert preset["qp"] == TOPOS_IMAGE_TIERS[tier].qp
    rgb = np.full((32, 64, 3), [-0.5, 0.25, 2.0], dtype=np.float32)
    if alpha:
        coverage = np.full((32, 64, 1), 0.5, np.float32)
        coverage[:, 1::2] = 1.0
        if config.alpha_premultiplied:
            rgb *= coverage
        rgb = np.concatenate((rgb, coverage), axis=2)
    frame = SimpleNamespace(data=rgb, pixel_format="rgbaf32le" if alpha else "rgbf32le",
                            width=64, height=32, is_planar=False, frame_index=0, planes=None,
                            extra={"topos_alpha_premultiplied": config.alpha_premultiplied})
    output = tmp_path / "frames"
    encoder = ToposImageSequenceEncoder(str(output), config)
    encoder.open()
    encoder.encode_frame(frame)
    encoder.close()
    path, = output.glob("*.toos")
    reader = ToposImageCodec()
    planes, info, _ = reader.decode_float(str(path))
    assert info.sample_kind == 2 and info.image_profile == 5
    assert info.idsc_flags & TC_IMG_IDSC_FLAG_FLOAT_HIGHLIGHTS
    assert info.bit_depth == preset["bit_depth"]
    assert info.alpha_premultiplied == config.alpha_premultiplied
    assert len(planes) == (4 if alpha else 3)
    assert all(p.dtype == np.float16 for p in planes)
    assert planes[2].mean() < 0 < planes[0].mean() < 1 < planes[1].mean()
    if alpha:
        np.testing.assert_array_equal(planes[3].view(np.uint16),
                                      coverage[..., 0].astype(np.float16).view(np.uint16))
    for w, h in ((32, 16), (16, 8), (8, 4), (22, 11)):
        preview, _, _ = reader.decode_float(str(path), target_size=(w, h))
        assert all(p.shape == (h, w) and np.isfinite(p).all() for p in preview)
        if alpha:
            np.testing.assert_allclose(preview[3].mean(), 0.75, atol=0.002)
