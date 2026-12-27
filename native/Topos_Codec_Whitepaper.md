# Topos Video Codec Whitepaper

**From editing proxies to camera RAW** · v0.1.0-preview · Apache-2.0

[简体中文](Topos_Codec_白皮书.md) · [Image whitepaper](Topos_Image_Whitepaper.md) · [Project overview](../README.md)

Topos encodes each picture as a **TPIC packet** and places the packets on a MOV timeline. Intra tiers let an editor open any frame independently. For sequential playback, 422 LP can reduce repetition between nearby frames. The RAW path keeps sensor samples separate so that the colorist can defer demosaicing.

This paper covers tier selection, storage planning and a round trip using the public tools. For an exchange between systems, test a representative clip on the receiving decoder before committing to a preset.

[Tiers](#choose) · [Budget](#budget) · [Pipeline](#pipeline) · [Interchange](#interop) · [Example](#example) · [Measurements](#measure)

<a id="choose"></a>

## 1. Choose a tier by source and access pattern

| Workflow | Starting point | What matters |
| --- | --- | --- |
| Remote review and offline editing | 422 Net Proxy or 422 Proxy | Both offer independent 10-bit 4:2:2 frames. Net Proxy uses a smaller target budget |
| Editorial, render caches and intermediates | 422 LT or 422 | LT saves space. Standard gives texture and grain more room |
| Grading and high bit depth masters | 422 HQ | Select the pixel format explicitly. HQ accepts 10, 12 and 16 bits and can also carry 4:4:4 |
| Titles, keys and motion graphics | 4444 or 4444 XQ | Full chroma sampling preserves spatial color detail. XQ takes 12 bits. Choose 4444 for 16-bit sources |
| Sequential playback caches | 422 LP | Can reuse information from the preceding frame. Seeking to a P frame requires its reference. No alpha |
| Deferred white balance and demosaicing | RAW | Preserves Bayer phase planes. The receiving application needs camera metadata and a development pipeline |

**Example**　A colored title on transparency still shares horizontal chroma samples in 4:2:2 even at high bitrates. For further compositing, choose GBR 4:4:4 and the correct alpha association first, then compare quality settings. For individually replaceable frames with negative values and highlights above 1.0, consider a [TOPOS FLOAT sequence](Topos_Image_Whitepaper.md#float).

### Nine video tiers

The table uses the Python registry's `tier_id`. A **tier** selects an encoding policy. A **profile** constrains what a decoder must support. Several tiers share a profile. Also inspect the pixel format, bit depth, frame type and feature flags.

| Tier | ID | Bitstream profile | Sampling | Bits |
| --- | --- | --- | --- | --- |
| Topos 422 Net Proxy | `netproxy` | 3 | YUV 4:2:2 | 10 |
| Topos 422 Proxy | `proxy` | 3 | YUV 4:2:2 | 10 |
| Topos 422 LT | `lt` | 3 | YUV 4:2:2 | 10 |
| Topos 422 | `standard` | 3 | YUV 4:2:2 | 10 |
| Topos 422 HQ | `hq` | 3 | YUV 4:2:2 / 4:4:4 / GBR | 10/12/16 |
| Topos 4444 | `4444` | 5 | YUV 4:4:4 / GBR | 10/12/16 |
| Topos 4444 XQ | `4444xq` | 6 | YUV 4:4:4 / GBR | 12 |
| Topos 422 LP | `lp` | 3 | YUV 4:2:2 | 10 |
| Topos RAW | `raw` | 7 | Bayer CFA | 12/16 |

The first seven tiers support optional alpha. YUV 4:2:2 has two half-width chroma planes. All three planes are full width for YUV 4:4:4 and GBR. GBR stores green, blue and red in that order. Check combinations in the [capability manifest](../docs/capability_manifest.json) and [preset definitions](../python/topos_codec/topos_profiles.py).

<a id="budget"></a>

## 2. Estimate bitrate and storage

For the intra tiers below, `target_bpp` is the target number of bits per pixel per frame. Rates use decimal Mbps. Allow additional space for alpha, audio and the container.

```text
target bits/s = target_bpp × width × height × frames/s
target bytes  = target_bpp × width × height × frames ÷ 8
```

| Tier | bpp | 1920 × 1080 @ 25 fps | 3840 × 2160 @ 25 fps | Alpha target / cap |
| --- | --- | --- | --- | --- |
| Topos 422 Net Proxy | 0.29108 | 15.1 Mbps | 60.4 Mbps | 20% / 25% |
| Topos 422 Proxy | 0.64483 | 33.4 Mbps | 133.7 Mbps | 20% / 25% |
| Topos 422 LT | 1.35234 | 70.1 Mbps | 280.4 Mbps | 20% / 25% |
| Topos 422 | 2.11179 | 109.5 Mbps | 437.9 Mbps | 25% / 30% |
| Topos 422 HQ | 3.15075 | 163.3 Mbps | 653.3 Mbps | 25% / 30% |
| Topos 4444 | 4.26335 | 221.0 Mbps | 884.0 Mbps | 25% / 30% |
| Topos 4444 XQ | 6.28784 | 326.0 Mbps | 1303.8 Mbps | 30% / 30% |

For **ten minutes of Topos 422 at 1920 × 1080 and 25 fps**, the target is about 547,376 bytes per frame. Across 15,000 frames that gives **8.21 GB**. Doubling both dimensions brings the estimate to 32.84 GB at the same tier and frame rate. For variable frame rates, use the actual frame count.

- **Fixed QP**　`tc_frame_encode` uses the selected quantization parameter. With the same format, matrix and coding tools, a higher QP generally reduces file size and can remove grain or fine texture.
- **Target bytes**　`tc_frame_encode_sized` searches the allowed QP range. A packet can exceed the requested size even at the upper QP limit. For a strict delivery budget, check actual packet lengths and the final file, including audio, indexes and metadata.
- **Alpha budget**　The [Python encoder](../python/topos_codec/topos_encoder.py) measures alpha payload relative to color payload. It preserves explicitly requested alpha precision. The default `record` policy logs overruns. Select `error` to reject them.

<a id="pipeline"></a>

## 3. From planes to a seekable frame

```mermaid
flowchart LR
    A["YUV / GBR / CFA"] --> B["Block transform and quantization"]
    B --> C["Slice entropy coding"]
    C --> D["TPIC packet"]
    D --> E["MOV samples and index"]
    F["Audio and timecode"] --> E
```

### Intra coding and low latency

Ordinary intra tiers encode frames independently and can process slices in parallel. The high-level encoder defaults to [V7-R2 context rANS](../docs/bitstream_spec_v7r2_ctx.md). The encoder quantizes integer transform coefficients using a matrix and QP before entropy coding. Quantization and any chroma subsampling can discard detail. Test the last generation of a repeated transcode workflow.

**422 LP** uses [V7-R3 IP-2 groups](../docs/bitstream_spec_v7r3_microgop.md). An I frame stands alone. A P frame encodes differences from the same pixel positions in the preceding reconstructed frame of its group, without motion vectors. A cut or large residual may trigger another I frame. The default anchor is QP 72. To seek to a P frame, start at its sync frame. This requires at most one additional frame of reconstruction.

### Quantization, deblocking and previews

On supported 10-bit 4:2:2 intra paths the encoder can use edge-balanced matrix QM4. Some combinations of tier and resolution use a flat matrix. Output deblocking smooths 8 × 8 boundaries. Standard and HQ can also select a finer high-QP step table at widths of 3840 pixels or more. Read the packet header for the actual matrix and features.

Scaled requests can reduce reconstruction work. Use `--report` to see the selected path and dimensions. `TC_DECODE_FLAG_NO_DEBLOCK` changes the output pixels, so keep this setting fixed when comparing masters. The core dispatches to scalar, AVX2 or NEON implementations according to CPU capabilities. When running multiple streams, `tc_frame_encode_with_workers` can limit workers for an individual call.

### What RAW preserves

TRAW uses bitstream profile 7. Each Bayer cell supplies four samples stored in R, Gr, Gb and B phase planes. Gr and Gb are the green samples on the red and blue rows. RAW frames are independent and carry no alpha.

| Ratio label | 2:1 | 4:1 | 6:1 | 8:1 | 12:1 | 16:1 |
| --- | --- | --- | --- | --- | --- | --- |
| 12-bit QP | 45 | 59 | 64 | 66 | 68 | 70 |
| 16-bit QP | 51 | 72 | 76 | 78 | 80 | 82 |

The 12-bit path uses piecewise LOG0 encoding. The 16-bit path uses linear samples. The QP anchors are shared with still-image RAW. The ratios describe preset targets. Noise, texture and exposure affect the achieved ratio. A 16-bit sample can still incur quantization error. Retain the camera originals where exact recovery is required.

<a id="interop"></a>

## 4. MOV interchange and integration

MOV sample tables hold timing, sizes and offsets. `FastStart` puts the index and other metadata near the start of the file for progressive reading. A tool may list the tracks successfully while lacking a decoder for `TPIC` video samples. Test both operations.

| Integration point | What to check |
| --- | --- |
| `tpcC` and frame header | Geometry, sampling, range, primaries, transfer function, matrix and pixel aspect ratio. GBR uses the identity matrix. The application performs any required color conversion |
| `tpcD` | Optional tier and label. Net Proxy and Proxy share container tier 1. RAW uses 8. Use packet headers when labels are absent |
| Alpha and `tpcB` | Distinguish straight from premultiplied color. A16 preserves alpha samples exactly. Bounded mode declares 8, 10 or 12 bits. Optional `tpcB` records budget results |
| Audio and timecode | Up to 16 LPCM or AAC tracks and a `tmcd` timecode track. The host supplies audio packets |
| Damage | `TC_WARN_CONCEALED` means a picture was delivered with error concealment. Preview may continue with a warning. For master QC, record affected frames and investigate the source |

Check **core ABI 2** with `tc_abi_version()`. Use `tc_query_support` for the profile, pixel format, bit depth and alpha combination, then `tc_frame_config_validate` for the complete configuration. Libraries with the same ABI may differ in optional functions. Verify required symbols and decode a sample with the intended feature flags on the receiving system.

<a id="example"></a>

## 5. Create and verify a MOV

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

These commands generate four frames of synthetic grain and write a FastStart MOV in a temporary directory. The CLI selects `rans2` explicitly so the example is independent of high-level preset defaults.

```bash
topos_rawgen --width 96 --height 64 --frames 4 --kind 2 --out sample.raw
topos_encoder_cli --width 96 --height 64 --fps 24 --qp 24 --qm 1 \
  --entropy rans2 --faststart --input sample.raw --output sample.mov
topos_probe_cli sample.mov --verify
topos_decoder_cli --input sample.mov --scale 1/2 --frames 1 --report
```

Look for `verify: 4/4`, `output=48x32` and `concealed_frames=0`. The probe checks packet structure. Decoding reconstructs the pixels. This Python example reads the first frame of the same file.

```bash
python3 - <<'PY'
from topos_codec import ToposCodec, get_topos_tier
from topos_codec.topos_binding import ToposMovieFile

codec = ToposCodec()
tier = get_topos_tier("standard")
assert codec.query_support(tier.native_profile, 0, 10, 0) == 0
movie = ToposMovieFile(codec, "sample.mov")
try:
    frame = codec.decode(movie.packet(0))
    assert movie.info().sample_count == 4
    assert frame.info.concealed_slices == 0
    print(frame.info.visible_width, frame.info.visible_height)
finally:
    movie.close()
PY
```

The [C program](../native/examples/encode_decode.c) and [Python program](../native/examples/topos_roundtrip.py) demonstrate encoding, muxing, reopening and decoding. The Python program also checks alpha error.

<a id="measure"></a>

## 6. What quantization does to grain

This controlled run used the native Release build on macOS x86_64. The input was 12 frames of 640 × 360 synthetic grain at 24 fps in 10-bit YUV 4:2:2. Only QP varied. QM1, rANS2 and FastStart stayed fixed. Sizes include the MOV container. Luma PSNR uses a peak of 1023 and mean squared error pooled over all luma samples before conversion to dB.

| QP | MOV bytes | Luma PSNR |
| --- | --- | --- |
| 48 | 3,163,046 | 64.79 dB |
| 60 | 943,012 | 51.82 dB |
| 72 | 64,772 | 48.81 dB |

Raising QP from 60 to 72 sharply reduced size and cost about 3 dB of luma PSNR. That metric alone cannot describe moving grain, chroma edges or alpha quality. Repeat the comparison with shadows, fine titles, fast motion and multiple generations from your own project.

<details>
<summary>Reproduce the experiment in the shell and directory from section 5</summary>

```bash
topos_rawgen --width 640 --height 360 --frames 12 --kind 2 --out grain.raw
for q in 48 60 72; do
  topos_encoder_cli --width 640 --height 360 --fps 24 --qp "$q" --qm 1 \
    --entropy rans2 --faststart --input grain.raw --output "grain-$q.mov"
  topos_decoder_cli --input "grain-$q.mov" --output "out-$q.raw"
done
```

```bash
python3 - <<'PY'
from pathlib import Path
import numpy as np

def luma(path):
    frames = np.fromfile(path, dtype="<u2").reshape(12, 2, 360, 640)
    return frames[:, 0].astype(np.float64)

original = luma("grain.raw")
for qp in (48, 60, 72):
    mse = np.mean((luma(f"out-{qp}.raw") - original) ** 2)
    psnr = 10 * np.log10(1023 ** 2 / mse)
    print(qp, Path(f"grain-{qp}.mov").stat().st_size, f"{psnr:.2f}")
PY
```

</details>

### Reading historical speed measurements

The [decode report](../docs/bench_topos_decode_2026-08-31.md) gives sequential **means** of 4.93 and 13.40 ms/frame at 1080p and UHD, including packet reads, decoding and Python assembly. The [encode report](../docs/bench_topos_encode_2026-08-31.md) used synthetic grain, QP 20, QM1 and 12 iterations. The **medians** were 26.4 and 90.2 ms/frame for fixed QP and 50.2 and 180.4 ms/frame for target bytes. The two measurements used different paths on 2026-08-31. Adding them would misrepresent current round-trip latency.

Run `topos_quality perf quick` on the target hardware. Record the build options, CPU, worker count and input. For playback, check p95, worst case and first-frame latency after a seek. At 25 fps, storage, color conversion and display share the same 40 ms frame budget with decoding.

## Specifications and validation

[SDK guide](../docs/SDK.md) · [C header](../native/include/topos_codec.h) · [MOV specification](../docs/container_spec_v1.md) · [Bitstream basics](../docs/bitstream_spec_v1.md) · [Benchmark protocol](../docs/benchmark_protocol.md) · [Conformance tests](../native/tests/conformance/) · [Exported API](../native/tests/abi/public_symbols_v1.txt)

---

Copyright © 2026 Topos Color project authors · [Apache License 2.0](../LICENSE) · [NOTICE](../NOTICE)
