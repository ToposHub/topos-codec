"""Scene-linear RGB input for the five TPIM FLOAT presets."""
from __future__ import annotations

import ctypes as ct
import os
import platform
import queue
import sys
from functools import lru_cache
from typing import Any

import numpy as np

from .slice_threads_policy import SLICE_THREADS_POLICY


def float_encode_workers(codec: Any, width: int, height: int) -> int:
    """Use a per-frame budget only on otherwise idle UHD Windows encoders."""
    if ((width, height) != (3840, 2160) or sys.platform != "win32"
            or "TOPOS_SLICE_THREADS" in os.environ
            or not getattr(codec, "has_frame_workers", False)
            or platform.machine().lower() not in ("amd64", "x86_64")
            or (getattr(os, "process_cpu_count", os.cpu_count)() or 0) < 32
            or SLICE_THREADS_POLICY.active_count() or codec.slice_threads() != 16):
        return 0
    try:
        import psutil
    except ImportError:
        return 0
    try:
        return 32 if len(psutil.Process().cpu_affinity()) >= 32 else 0
    except (psutil.Error, OSError, NotImplementedError):
        return 0


def float_primaries_code(name: str) -> int:
    """FLOAT supports P3 with D65 white (H.273 code 12), not DCI white."""
    codes = {"bt709": 1, "bt2020": 9, "smpte432": 12}
    try:
        return codes[str(name).lower()]
    except KeyError as exc:
        raise ValueError(f"Unsupported TOPOS FLOAT primaries: {name!r}") from exc


@lru_cache(maxsize=1)
def _encoder() -> Any:
    from .topos_image_binding import get_image_codec

    lib = get_image_codec()._lib
    if not hasattr(lib, "tc_image_float_codes_to_half"):
        raise RuntimeError("TOPOS FLOAT requires an updated native codec")
    ptr = ct.c_void_p
    lib.tc_image_half_to_float_codes.argtypes = [ptr, ct.c_size_t, ct.c_uint8, ptr]
    lib.tc_image_half_to_float_codes.restype = ct.c_int32
    lib.tc_image_packed_to_float_codes.argtypes = [
        ptr, ct.c_size_t, ct.c_uint8, ct.c_uint8, ct.c_uint8, ptr, ptr, ptr]
    lib.tc_image_packed_to_float_codes.restype = ct.c_int32
    if hasattr(lib, "tc_image_rgba_to_float_codes"):
        lib.tc_image_rgba_to_float_codes.argtypes = [*lib.tc_image_packed_to_float_codes.argtypes, ptr]
        lib.tc_image_rgba_to_float_codes.restype = ct.c_int32
    if hasattr(lib, "tc_image_half_to_sdr_bgr"):
        lib.tc_image_half_to_sdr_bgr.argtypes = [ptr, ptr, ptr, ct.c_size_t, ct.c_uint8, ptr, ct.POINTER(ct.c_uint16)]
        lib.tc_image_half_to_sdr_bgr.restype = ct.c_int32
    return lib


def supports_companded_float(*, alpha: bool = False) -> bool:
    try:
        lib = _encoder()
        if alpha and not hasattr(lib, "tc_image_rgba_to_float_codes"):
            return False
    except (AttributeError, OSError, RuntimeError, ImportError):
        return False
    return True


def quantize_half_bgr(
    planes: tuple[np.ndarray, ...], *, high_depth: bool,
) -> tuple[np.ndarray, float] | None:
    """Quantize full-range linear GBR and report the original peak for SDR warnings."""
    if (len(planes) != 3 or planes[0].ndim != 2 or any(
            p.dtype != np.float16 or p.shape != planes[0].shape
            or not p.flags.c_contiguous or not p.flags.aligned for p in planes)):
        return None
    convert = getattr(_encoder(), "tc_image_half_to_sdr_bgr", None)
    if convert is None:
        return None
    packed = np.empty((*planes[0].shape, 3), np.uint16 if high_depth else np.uint8)
    peak = ct.c_uint16()
    if convert(*(p.ctypes.data for p in planes), planes[0].size, 16 if high_depth else 8,
               packed.ctypes.data, ct.byref(peak)):
        raise ValueError("Invalid floating point samples for SDR delivery")
    return packed, float(np.uint16(peak.value).view(np.float16))


def prepare_float_planes(
    frame: Any, width: int, height: int, depth: int,
    pool: queue.LifoQueue[np.ndarray] | None = None, *, primaries: int = 1,
    alpha: bool = False, premultiplied: bool = False,
) -> list[np.ndarray]:
    """Fuse finite checks, float conversion and companding into one native pass."""
    if depth not in (10, 12):
        raise ValueError("TOPOS FLOAT requires 10 or 12 bit codes")
    fmt = str(getattr(frame, "pixel_format", "")).lower()
    planes = getattr(frame, "planes", None)
    metadata = getattr(frame, "metadata", None)
    source = getattr(metadata, "color_primaries", None)
    if ((source and float_primaries_code(source) != primaries)
            or getattr(metadata, "color_transfer", None) not in (None, "", "linear")
            or getattr(metadata, "color_range", None) not in (None, "", "full")):
        raise RuntimeError("TOPOS FLOAT input must be full-range linear RGB in the target gamut")
    size = height * width
    lib = _encoder()
    if alpha:
        if not hasattr(lib, "tc_image_rgba_to_float_codes"):
            raise RuntimeError("TOPOS FLOAT Alpha requires an updated native codec")
        associated = (getattr(frame, "extra", None) or {}).get("topos_alpha_premultiplied")
        if associated is not None and bool(associated) != premultiplied:
            raise RuntimeError("TOPOS FLOAT Alpha association mismatch")
    shape = (4 if alpha else 3, height, width)
    if pool is None:
        result = list(np.empty(shape, np.uint16))
    else:
        from ._buffers import PooledPixelBuffer

        # Retain the lease until even deferred consumers release their last plane.
        try:
            storage = pool.get_nowait()
        except queue.Empty:
            storage = np.empty(shape, np.uint16)
        if (storage.shape != shape or storage.dtype != np.uint16
                or not storage.flags.c_contiguous or not storage.flags.writeable):
            raise ValueError("Unexpected FLOAT buffer layout")
        result = list(np.asarray(PooledPixelBuffer(storage, pool)))
    if planes or getattr(frame, "is_planar", False):
        if (not planes or len(planes) not in (3, 4)
                or (len(planes) == 4 and not alpha)
                or fmt != ("topos_gbraph16a16" if len(planes) == 4 else "gbrph16le")
                or any(p.dtype != np.float16 or p.shape != (height, width) for p in planes)):
            raise RuntimeError("TOPOS FLOAT requires full-size float16 GBR or GBRA planes")
        for plane, dst in zip(planes[:3], result[:3], strict=True):
            src = np.require(plane, requirements=["C", "A"])
            if lib.tc_image_half_to_float_codes(src.ctypes.data, size, depth, dst.ctypes.data):
                raise RuntimeError("TOPOS FLOAT cannot encode Inf/NaN")
        if len(planes) == 4:
            # Keep the binary16 bits exactly, including signed zero.
            np.copyto(result[3], planes[3].view(np.uint16))
            # Unsigned half bits are ordered on [0, 1]. Only the signed-zero
            # exception needs a full mask, so normal frames use a reduction.
            if (result[3].max(initial=0) > 0x3c00
                    and np.any((result[3] > 0x3c00) & (result[3] != 0x8000))):
                raise RuntimeError("TOPOS FLOAT Alpha must be finite and in [0, 1]")
        elif alpha:
            result[3].fill(0x3c00)
        return result

    data = getattr(frame, "data", None)
    rgba = fmt in ("rgba", "bgra", "bgraf16le", "rgbaf16le", "bgraf32le", "rgbaf32le")
    rgb = fmt in ("bgr", "rgb", "bgr24", "rgb24", "bgrf16le", "rgbf16le", "bgrf32le", "rgbf32le")
    if (not isinstance(data, np.ndarray) or data.shape != (height, width, 4 if rgba else 3)
            or data.dtype not in (np.float16, np.float32) or not (rgb or (rgba and alpha))):
        raise RuntimeError("TOPOS FLOAT requires linear float16/32 RGB or BGR. Enable Alpha for RGBA/BGRA")
    src = np.require(data, requirements=["C", "A"])
    convert = lib.tc_image_rgba_to_float_codes if rgba else lib.tc_image_packed_to_float_codes
    if convert(src.ctypes.data, size, src.itemsize, fmt.startswith("bgr"), depth,
               *(plane.ctypes.data for plane in result[:4 if rgba else 3])):
        raise RuntimeError("TOPOS FLOAT cannot encode Inf/NaN, float16 overflow or Alpha outside [0, 1]")
    if alpha and not rgba:
        result[3].fill(0x3c00)
    return result


def float_image_slice_rows(width: int, height: int) -> int:
    """Match toos. Reserve space for four planes within the 512-slice limit."""
    rows = 4 if width * height >= 3840 * 2160 else 16
    while height > 1024 * rows:
        rows *= 2
    return rows
