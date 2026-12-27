# Topos Image Whitepaper

**.toos still images and linear HDR sequences** · v0.1.0-preview · Apache-2.0

[简体中文](Topos_Image_白皮书.md) · [Video whitepaper](Topos_Codec_Whitepaper.md) · [Project overview](../README.md)

A `.toos` file holds one picture. The **TPIM** envelope describes the samples, color and metadata. The **TPIC** payload contains one complete intra packet. Pictures and video share the same transform, quantization and entropy coding implementation. A render farm can replace a failed frame individually, and a compositor can open the exact frame it needs.

**Start by identifying what a sample means.** A 16-bit word in memory may hold integer luma, a sensor sample, a mapped half-float value or a companded color code. Read `image_profile` and `sample_kind` before deciding how to decode or resize it.

[Selection](#choose) · [FLOAT](#float) · [Presets](#tiers) · [Structure](#format) · [Experiment](#example) · [Integration](#api)

<a id="choose"></a>

## 1. Choose for the next operation

| Next step | Starting point | What to preserve |
| --- | --- | --- |
| Browse or review many frames | `422-low` or `422-medium` | Prioritize luma detail and accept half horizontal chroma resolution |
| Store graphics, textures or titles | `444-high` or `444-ultra` | Keep independent G, B and R samples at every pixel without a YUV round trip |
| Adjust exposure or composite in linear light | `float-standard` or `float-hq` | Negative values, highlights above 1.0 and optional half-precision alpha |
| Continue an existing HALF pipeline | `float-high` or `float-ultra` | Keep the original 16-bit monotonic mapping and check downstream compatibility |
| Defer camera development | `raw12-4` or `raw16-4` | Four Bayer phases and camera metadata for a host development pipeline |

**Two similar names deserve attention.** `float-high` selects HALF. `float-hq` selects TOPOS FLOAT. Both decode to linear float16 planes, but they use different mappings and code depths. Older HALF readers need profile 5 and highlight-curve support to read new FLOAT files correctly.

### Six image profiles

| Image ID | Name | sample_kind | Color or sensor samples | TPIC profile |
| --- | --- | --- | --- | --- |
| 0 | Image Preview | 0 · UINT | YUV 4:2:2 · 10/12-bit | 3 |
| 1 | Image HQ | 0 · UINT | GBR · 10-bit | 5 |
| 2 | Image XQ | 0 · UINT | GBR · 12-bit | 5 / 6 |
| 3 | Image RAW | 0 · UINT | Bayer CFA · 12/16-bit | 7 |
| 4 | Image HALF | 1 · HALF | GBR · binary16 | 5 |
| 5 | TOPOS FLOAT | 2 · FLOAT | GBR · 10/12-bit companded | 5 |

The image profile and TPIC bitstream profile have separate numbering. HALF and FLOAT can both carry TPIC profile 5. The outer `IDSC` tells the reader how to interpret color. Integer GBR images support 10 and 12 bits. Treating 16-bit integer GBR video as image profile 4 would change the sample meaning.

<a id="float"></a>

## 2. From linear light to TOPOS FLOAT

```mermaid
flowchart LR
    A["Linear GBR"] --> B["10/12-bit companding"]
    B --> C["Lossy color coding"]
    D["Optional alpha"] --> E["Lossless binary16"]
    C --> H["TPIC packet"]
    E --> H
    H --> F["TPIM file"]
    G["IDSC curve flag"] --> F
```

1. **Identify the source transfer function.** Linearize display-encoded input once. A scene-linear render can go straight in. Keep display tone mapping out of intermediates intended for further exposure adjustments.
2. **Map finite values.** FLOAT accepts negative samples and highlights above 1. Binary32 input is rounded to binary16. NaN, infinity and conversion overflow are rejected. Channels map independently to 10- or 12-bit codes before lossy compression. Small values can merge, and extreme highlights can show larger relative errors.
3. **Select the inverse curve from the file.** Bit 1 of `IDSC.flags` selects the original curve when clear and the highlight curve when set. Preserve this flag when rewrapping a payload. Recover linear values before applying exposure, interpolation, resizing or compositing.
4. **Apply the display transform last.** Decoded RGB still uses the declared primaries. Convert to the target display through the appropriate color management pipeline. Simply dividing codes by 1023 or 4095 gives incorrect brightness.

### Why the curve travels with the file

These **10-bit anchors** from [section 16 of the specification](../docs/image/topos_image_file_spec_v0.md) describe the mapping before TPIC quantization. The new curve assigns more codes to highlights from 2 to 16 at the cost of coarser steps above 256.

| Linear input | 0 | 1 | 2 | 4 | 8 | 16 | 64 | 256 | 65504 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Original | 161 | 700 | 784 | 837 | 873 | 900 | 938 | 961 | 1023 |
| Highlights | 161 | 700 | 784 | 842 | 888 | 918 | 956 | 979 | 1023 |

A linear value of 64 maps to 938 on the original curve and 956 on the new one. The same code can therefore imply different brightness. Read flags per frame in a sequence assembled from multiple sources.

### Alpha and transparent edges

**Association and storage precision are independent.** `alpha_presence` distinguishes absent, straight and premultiplied alpha. `alpha_mode` describes coding. Integer images support lossless A16 or bounded precision with a declared error. In RAW the fourth plane contains blue samples.

FLOAT optionally carries a full-resolution coverage plane. Values must be finite and in [0, 1]. The encoder preserves the rounded binary16 alpha bits exactly, bypasses color companding for alpha and leaves RGB association unchanged. Color remains lossy. When reducing straight-alpha images, weight by coverage to prevent hidden colors from leaking into edges.

<a id="tiers"></a>

## 3. All 27 encoding presets

Use the following IDs with `toos encode --tier`. Labels help people identify a preset. Decoders use the file headers. The 1080p size references in MB/frame come from the [preset manifest](../docs/image/capability_manifest.json). Content, noise and transparency affect the actual size.

### Integers and floating point

| Preset ID | Samples | Bits | QM | QP | Reference MB/frame |
| --- | --- | --- | --- | --- | --- |
| `422-low` | YUV 4:2:2 | 10 | 3 | 63 | 1.08 |
| `422-medium` | YUV 4:2:2 | 10 | 1 | 61 | 1.29 |
| `422-high` | YUV 4:2:2 | 10 | 1 | 58 | 1.71 |
| `422-ultra` | YUV 4:2:2 | 10 | 0 | 58 | 2.86 |
| `444-high` | GBR | 10 | 1 | 63 | 1.30 |
| `444-ultra` | GBR | 10 | 0 | 58 | 3.40 |
| `float-proxy` | FLOAT | 10 | 0 | 76 | 0.50 |
| `float-lt` | FLOAT | 10 | 0 | 72 | 0.96 |
| `float-standard` | FLOAT | 12 | 0 | 72 | 1.58 |
| `float-hq` | FLOAT | 12 | 0 | 67 | 2.46 |
| `float-xq` | FLOAT | 12 | 0 | 64 | 3.03 |
| `float-low` | HALF | 16 | 0 | 82 | 0.38 |
| `float-medium` | HALF | 16 | 0 | 72 | 0.99 |
| `float-high` | HALF | 16 | 0 | 58 | 4.45 |
| `float-ultra` | HALF | 16 | 0 | 44 | 5.75 |

For ordinary integer input, omitting the tier selects `422-ultra`. QM identifies the quantization matrix. For example, `422-high` and `422-ultra` share QP 58 but use different matrices, so QP alone cannot rank them. Both 444 presets use 10 bits. For 12-bit integer GBR, configure Image XQ explicitly.

### RAW

Each row covers two CLI presets. The 12-bit path uses LOG0 and the 16-bit path uses linear samples. Input consists of four little-endian uint16 planes in R, Gr, Gb and B order. Parse the camera file and separate its Bayer phases before encoding.

| Ratio | LOG0 · 12-bit | QP | Linear · 16-bit | QP | Nominal MB/frame |
| --- | --- | --- | --- | --- | --- |
| 2:1 | `raw12-2` | 45 | `raw16-2` | 51 | 2.07 |
| 4:1 | `raw12-4` | 59 | `raw16-4` | 72 | 1.04 |
| 6:1 | `raw12-6` | 64 | `raw16-6` | 76 | 0.69 |
| 8:1 | `raw12-8` | 66 | `raw16-8` | 78 | 0.52 |
| 12:1 | `raw12-12` | 68 | `raw16-12` | 80 | 0.35 |
| 16:1 | `raw12-16` | 70 | `raw16-16` | 82 | 0.26 |

The ratio is a quality label. A 1920 × 1080 single-channel Bayer frame stored in 16-bit words occupies 4,147,200 bytes. A nominal 4:1 ratio gives about 1.04 MB/frame. Actual output depends on content. Even the 16-bit RAW presets can introduce quantization error.

<a id="format"></a>

## 4. File structure and sequences

| Layer | Reader and writer responsibilities |
| --- | --- |
| Preamble and directory | 64-byte preamble, 32 bytes per directory entry, big-endian envelope integers. Identify files by the `TPIM` magic |
| `IDSC` | Required 128-byte descriptor with dimensions, sample domain, depth, color and alpha semantics |
| `PIXL` | One required TPIC intra packet, checked against IDSC. Maximum 256 MiB |
| Optional chunks | `ICCP`, `OCIO`, `EXIF`, `XMP`, `THMB` and `HASH`. `TMET` can name the tier and `TRWM` can carry RAW development data |
| Limits | 16,384 pixels per dimension, up to 64 chunks. A noisy image may hit the packet limit first. No multi-image files, tiled ROI or mipmaps |

**Verify in stages.** `probe` reads the description. `verify` checks structure and chunk CRCs. `verify --deep` additionally reads the entire PIXL payload and probes the packet structure. For delivery QC, also decode the pixels and inspect color, alpha and error status. Readers reject unknown critical chunks.

**A sequence consists of separate files.** Applications can use `ToposImageSequenceEncoder` to write successive frames. Write a temporary file in the destination directory, validate it and then replace the target. The C function `tc_image_write` sends bytes to callbacks. The caller manages file replacement. The sequence layer manages numbering, frame rate and missing frames. Share the frame range, playback rate and working color space with the sequence.

<a id="example"></a>

## 5. Compare the five FLOAT tiers

These commands use Bash on macOS or Linux. Start at the repository root with a C11 compiler, CMake and Python 3.10 or later. The example uses a virtual environment and the local build. Multi-configuration generators may place executables in a `Release` subdirectory.

```bash
cmake -S native -B build/release -DCMAKE_BUILD_TYPE=Release -DTOPOS_ENABLE_TESTS=ON
cmake --build build/release --parallel
python3 -m venv .venv
source .venv/bin/activate
python3 -m pip install -e '.[preview]'
export PATH="$PWD/build/release:$PATH"
unset TOPOS_CODEC_LIB
cd "$(mktemp -d)" || exit 1
```

This example creates a **1024 × 256 scene-linear test pattern** in a temporary directory. Green and blue use gradients in different directions. Red switches between them every 16 pixels to form hard edges. The pattern contains negative values and highlights above 1, without alpha. All five tiers receive identical little-endian binary16 planes in G, B, R order.

```bash
python3 - <<'PY'
from pathlib import Path
from subprocess import run

import numpy as np
from topos_codec import ToposImageCodec

x = np.linspace(-0.5, 8, 1024, dtype=np.float32)
y = np.linspace(0, 1, 256, dtype=np.float32)[:, None]
g = x + y
b = 8 * y + 0.25 * x
r = np.where((np.arange(1024) // 16) % 2, g, b)
src = np.stack([g, b, r]).astype("<f2")
src.tofile("ramp.raw")
codec = ToposImageCodec()
for name in ("proxy", "lt", "standard", "hq", "xq"):
    tier = "float-" + name
    path = Path(tier + ".toos")
    run(["toos", "encode", "ramp.raw", "-o", str(path), "--width", "1024",
         "--height", "256", "--tier", tier], check=True)
    planes, info, _ = codec.decode_float(str(path))
    diff = np.abs(np.stack(planes).astype(np.float64) - src)
    print(tier, path.stat().st_size, f"{diff.mean():.5f}", f"{diff.max():.5f}")
PY
```

### Measured file sizes and errors

| Preset | File bytes | Mean absolute error | Max absolute error |
| --- | --- | --- | --- |
| `float-proxy` | 10,800 | 0.04404 | 0.33594 |
| `float-lt` | 15,224 | 0.03151 | 0.32812 |
| `float-standard` | 22,078 | 0.01727 | 0.19531 |
| `float-hq` | 34,111 | 0.00973 | 0.10156 |
| `float-xq` | 43,776 | 0.00793 | 0.09375 |

Errors are in linear-light units. The calculation promotes decoded and original binary16 values to double precision and reduces absolute differences across all three channels. Sizes include the TPIM envelope. These measurements used this revision's Release build on macOS x86_64.

On this pattern, HQ used about 55% more space than Standard and reduced mean absolute error by about 44%. XQ reduced error further. Gradients and regular stripes compress easily. Film grain, varying coverage and large bright areas can change the result. Compare edges and highlights on actual shots after an exposure adjustment before choosing a production tier.

### Inspect and preview

```bash
toos probe float-hq.toos
toos verify float-hq.toos --deep
toos benchmark float-hq.toos --iters 20
```

Look for `image_profile=5`, `sample_kind=2`, `float_curve=highlights` and 12-bit color codes. The benchmark reports hot-cache probe, validation and decode-plus-inverse times separately. It excludes the display transform and presentation.

```bash
python3 - <<'PY'
from topos_codec import ToposImageCodec

planes, info, metadata = ToposImageCodec().decode_float(
    "float-hq.toos", target_size=(512, 128)
)
green, blue, red = planes[:3]
assert info.image_profile == 5 and info.sample_kind == 2
assert green.shape == (128, 512)
print(green.dtype, float(green.min()), float(green.max()))
PY
```

<a id="api"></a>

## 6. Integration and compatibility

- **Versioning.** The library, TPIM files and the two ABIs have separate versions. Current files use TPIM 1.0. Image structures use `TOPOS_IMAGE_ABI_VERSION = 1`. Shared `topos_plane_view` and `topos_frame_output` structures use `TOPOS_CODEC_ABI_VERSION = 2`. Check bit 5 in the `profiles_mask` returned by `tc_image_query_capabilities` and verify the required functions are present.
- **Integers and HALF.** Use Python `decode()` for integer images. For HALF, use `decode_float()` or invert the monotonic mapping in C with `tc_image_codes_to_half`. The HALF presets also apply lossy quantization.
- **Full-resolution FLOAT.** Call `tc_image_probe` on the same input, prepare a decoder and output planes, then call `tc_image_decode_float_prepared`. If reading raw codes with `tc_image_decode`, pass the file's IDSC flags to `tc_image_float_planes_to_half_ex`. The fourth plane already holds binary16 bits.
- **FLOAT previews.** Eligible unfiltered slice packets support exact 1/2, 1/4 and 1/8 reductions with `tc_image_decode_float_preview_prepared`. On `TC_ERR_UNSUPPORTED_PROFILE`, decode fully to linear light and use area resampling. The Python `preview` extra provides OpenCV for software resizing.

## Specifications and validation

[Image SDK](../docs/image/SDK.md) · [File specification](../docs/image/topos_image_file_spec_v0.md) · [C header](../native/include/topos_image.h) · [Mapping tests](../native/tests/unit/test_float_map.c) · [CLI conformance](../native/tests/conformance/image_float_cli.cmake) · [Python round trips](../python/tests/test_float_image.py)

---

Copyright © 2026 Topos Color project authors · [Apache License 2.0](../LICENSE) · [NOTICE](../NOTICE)
