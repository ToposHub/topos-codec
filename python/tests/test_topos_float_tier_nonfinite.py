"""有损 half-float 产品档不得静默把非有限值量化成普通数。"""

from __future__ import annotations

import subprocess
import sys
from pathlib import Path

import numpy as np
import pytest

from topos_codec.topos_binding import resolve_topos_codec_library

resolved = resolve_topos_codec_library()
CLI = Path(resolved.library_path or ".").parent / ("toos.exe" if sys.platform == "win32" else "toos")


def test_cli_float_tier_rejects_inf_without_output(tmp_path: Path) -> None:
    if not CLI.is_file():
        pytest.skip("toos CLI 未构建")
    source = tmp_path / "half.raw"
    with source.open("wb") as dest:
        for index in range(3):
            plane = np.full((32, 32), 0x3800, dtype="<u2")
            if index == 1:
                plane[0, 0] = 0x7C00
            dest.write(plane.tobytes())
    output = tmp_path / "nonfinite.toos"
    result = subprocess.run(
        [str(CLI), "encode", str(source), "-o", str(output),
         "--width", "32", "--height", "32", "--tier", "float-ultra"],
        capture_output=True, text=True,
    )
    assert result.returncode != 0
    assert "Inf/NaN" in result.stderr
    assert not output.exists()
