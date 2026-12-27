"""P1-14：SDK 文档与实现一致性门（过期文本不得进入 release）。

以实现为单一事实源解析常量（tpool.h 硬上限 / binding docstring /
CLI usage），比对 docs/SDK.md 的相应陈述。常量改动而文档未跟
时，本测试失败——取代"文档改了没人知道"的静默漂移。
"""
from __future__ import annotations

import re
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SDK_MD = REPO / "docs" / "SDK.md"
TPOOL_H = REPO / "native" / "src" / "common" / "tpool.h"
BINDING = REPO / "python" / "topos_codec" / "topos_binding.py"


def _thread_limits() -> tuple[int, int, int]:
    text = TPOOL_H.read_text(encoding="utf-8")
    windows, other = re.findall(r"#define\s+TC_SLICE_MAX_THREADS\s+(\d+)", text)
    default, = re.findall(r"#define\s+TC_SLICE_DEFAULT_MAX_THREADS\s+(\d+)", text)
    return int(windows), int(other), int(default)


def test_sdk_doc_matches_tpool_thread_constants() -> None:
    windows, other, default = _thread_limits()
    for path in (SDK_MD, REPO / "native/docs/SDK.md"):
        sdk = path.read_text(encoding="utf-8")
        assert f"min(ncpu, {default})" in sdk
        for platform, cap in (("Windows ", windows), ("其他平台", other)):
            assert f"{platform}硬上限 {cap}，`TOPOS_SLICE_THREADS`（1..{cap}）" in sdk
        assert "硬上限 8" not in sdk and "min(4, ncpu)" not in sdk


def test_binding_docstring_matches_tpool_constants() -> None:
    windows, other, default = _thread_limits()
    text = BINDING.read_text(encoding="utf-8")
    assert f"min(ncpu, {default})" in text
    assert f"Windows 可设为 1..{windows}，其他平台 1..{other}" in text


def test_sdk_no_static_stripe_claim() -> None:
    """M10 起为动态领取分发；SDK.md 不得再声称静态条带语义。"""
    sdk = SDK_MD.read_text(encoding="utf-8")
    assert "静态条带语义不变" not in sdk, \
        "SDK.md 仍声称静态条带——与 tpool 动态领取实现不一致（P1-14）"
