# Topos Video Codec 白皮书

**从剪辑代理到 RAW 中间片**　·　v0.1.0-preview · Apache-2.0

[English](Topos_Codec_Whitepaper.md) · [图片白皮书](Topos_Image_白皮书.md) · [项目主页](../README.zh-CN.md)

Topos 把一帧画面压成一个 **TPIC 包**，再把这些包按时间排进 MOV。剪辑时想随意跳到某一帧，可选独立编码的帧内档。做连续播放缓存时，如果相邻画面相似，422 LP 可以利用上一帧减少重复数据。保留相机原始采样则走 RAW 路径，把去马赛克留给后期。

读完本文，你可以按素材和访问方式选档，估算存储预算，并用仓库自带的工具验证生成的文件。本文对应预览版。交换文件前，请用接收端的实际解码器测试代表性样片。

[选档](#choose) · [预算](#budget) · [编码原理](#pipeline) · [文件交换](#interop) · [上手示例](#example) · [量化实验](#measure)

<a id="choose"></a>

## 1. 先看素材，再选档位

| 制作需求 | 建议起点 | 选择依据 |
| --- | --- | --- |
| 低带宽审片、远程粗剪 | 422 Net Proxy 或 422 Proxy | 同为 10-bit 4:2:2，前者目标体积更小。两者都能独立取帧 |
| 离线剪辑、缓存、常规中间片 | 422 LT 或 422 | LT 节省存储，422 给纹理和颗粒留出更多预算 |
| 调色、高位深母版 | 422 HQ | 支持 10、12、16 位。先确认输出像素格式，HQ 也接受 4:4:4 和 GBR |
| 字幕、抠像、动态图形 | 4444 或 4444 XQ | 4:4:4 保留每个像素的色彩采样。XQ 固定 12 位，16 位素材可选 4444 |
| 连续播放的临时缓存 | 422 LP | 可利用相邻帧的相似性。跳到 P 帧要先恢复参考帧，不支持 Alpha |
| 延后白平衡和去马赛克 | RAW | 保留 Bayer 相位平面。接收端需要理解相机元数据和显影流程 |

**以透明字幕为例。** 即使提高 4:2:2 的码率，水平相邻的像素仍然共享色度采样。如果要继续抠像或合成，先选 GBR 4:4:4 和正确的 Alpha 语义，再比较不同质量档。如果需要逐帧重渲染、保留负值和超白高光，可以改用 [TOPOS FLOAT 图片序列](Topos_Image_白皮书.md#float)。

### 九个视频档位

下表使用 Python 注册表里的 `tier_id`。**档位**描述编码策略，**profile** 是帧头里的解码约束。两者可以多对一。解码器还要读取像素格式、位深、帧类型和特性标志。

| 档位 | ID | 帧头 profile | 采样 | 位深 |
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

前七档均支持可选 Alpha。YUV 4:2:2 的两个色度平面各为半宽，YUV 4:4:4 和 GBR 的三个平面都是全宽。GBR 的存储顺序为绿、蓝、红。档位和格式组合可在[能力清单](../docs/capability_manifest.json)与[预设定义](../python/topos_codec/topos_profiles.py)中核对。

<a id="budget"></a>

## 2. 估算码率和存储

下表七个帧内档位的 `target_bpp` 表示每帧每像素的目标比特数。表中按十进制 Mbps 计算，未计入额外的 Alpha、音频和封装开销。

```text
目标码率（bit/s） = 每像素比特数 × 宽 × 高 × 帧率
目标字节数 = 每像素比特数 × 宽 × 高 × 帧数 ÷ 8
```

| 档位 | bpp | 1920 × 1080 @ 25 fps | 3840 × 2160 @ 25 fps | Alpha 目标 / 上限 |
| --- | --- | --- | --- | --- |
| Topos 422 Net Proxy | 0.29108 | 15.1 Mbps | 60.4 Mbps | 20% / 25% |
| Topos 422 Proxy | 0.64483 | 33.4 Mbps | 133.7 Mbps | 20% / 25% |
| Topos 422 LT | 1.35234 | 70.1 Mbps | 280.4 Mbps | 20% / 25% |
| Topos 422 | 2.11179 | 109.5 Mbps | 437.9 Mbps | 25% / 30% |
| Topos 422 HQ | 3.15075 | 163.3 Mbps | 653.3 Mbps | 25% / 30% |
| Topos 4444 | 4.26335 | 221.0 Mbps | 884.0 Mbps | 25% / 30% |
| Topos 4444 XQ | 6.28784 | 326.0 Mbps | 1303.8 Mbps | 30% / 30% |

以 **10 分钟 1920 × 1080、25 fps 的 Topos 422** 为例。每帧目标约 547,376 字节，15,000 帧合计约 **8.21 GB**。若帧率和档位不变，宽高各翻倍，目标容量约为 32.84 GB。可变帧率素材可直接按实际帧数估算。

- **固定 QP**　`tc_frame_encode` 使用指定量化参数。在相同格式、矩阵和编码工具下，调高 QP 通常会降低体积，也可能抹去颗粒和细纹。
- **目标字节数**　`tc_frame_encode_sized` 在允许的 QP 区间搜索。即使到达最高 QP，包仍可能超出目标。需要硬性限额时，检查实际包长和最终文件大小，预留音频、索引与元数据空间。
- **Alpha 预算**　[Python 编码器](../python/topos_codec/topos_encoder.py)按 Alpha 载荷与颜色载荷的比值统计。显式指定的 Alpha 精度保持不变。默认 `record` 策略会记录超限，要求超限即失败时使用 `error`。

<a id="pipeline"></a>

## 3. 从平面到可定位的视频帧

```mermaid
flowchart LR
    A["YUV / GBR / CFA"] --> B["分块变换与量化"]
    B --> C["切片熵编码"]
    C --> D["TPIC 包"]
    D --> E["MOV 样本与索引"]
    F["音轨与时间码"] --> E
```

### 帧内编码和低延迟编码

常规帧内档按帧独立编码，切片可以并行处理。高层编码器默认使用 [V7-R2 上下文 rANS](../docs/bitstream_spec_v7r2_ctx.md)。编码端把整数变换系数按量化矩阵和 QP 量化，再编码符号。损失主要发生在量化和可能的色度降采样阶段。连续多代转码时，应对最终图像做实测。

**422 LP** 采用 [V7-R3 的 IP-2 结构](../docs/bitstream_spec_v7r3_microgop.md)。I 帧独立，P 帧仅参考同组前一帧相同位置的重建像素，编码差值，无运动矢量。切镜或残差过大时，编码器可以改写为 I 帧。默认 QP 锚点为 72。定位到 P 帧时，从对应同步帧开始解码，最多多恢复一帧。

### 量化、去块与预览

在支持的 10-bit 4:2:2 帧内路径上，高层编码器可选边缘均衡矩阵 QM4，部分分辨率与档位组合使用平坦矩阵。输出去块滤波处理 8 × 8 块边界。宽度达到 3840 像素的 Standard 和 HQ 还可使用细化的高 QP 步长表。实际使用的矩阵与特性以包头为准。

缩放请求可以减少重建工作。使用 `--report` 检查实际解码路径和输出尺寸。`TC_DECODE_FLAG_NO_DEBLOCK` 会改变输出像素，比较母版质量时请保持开关一致。原生实现会按 CPU 能力选择标量、AVX2 或 NEON 路径。多路并发时，`tc_frame_encode_with_workers` 可为单次编码限制工作线程数。

### RAW 保留什么

TRAW 使用帧头 profile 7，按 R、Gr、Gb、B 存储 Bayer 的四个相位。Gr 和 Gb 分别对应红行与蓝行上的绿色采样。每个 2 × 2 传感器单元贡献四个样本。RAW 使用帧内编码，不携带 Alpha。

| 比率标签 | 2:1 | 4:1 | 6:1 | 8:1 | 12:1 | 16:1 |
| --- | --- | --- | --- | --- | --- | --- |
| 12-bit QP | 45 | 59 | 64 | 66 | 68 | 70 |
| 16-bit QP | 51 | 72 | 76 | 78 | 80 | 82 |

12 位采用 LOG0 分段对数映射，16 位使用线性采样。上表与图片 RAW 共用 QP 锚点。比率标签表示预设目标，实际压缩率随噪声、纹理和曝光变化。16 位表示样本精度，量化后可能产生误差。需要逐位保真的项目应保留原始相机文件。

<a id="interop"></a>

## 4. MOV 交换与接入

MOV 的样本表提供时间、大小和偏移。`FastStart` 将索引等元数据放到文件前部，适合边下载边读取。接收端还需要能解码 `TPIC` 视频样本。能列出 MOV 轨道，只能证明容器可解析。

| 接入点 | 应用需要处理的内容 |
| --- | --- |
| `tpcC` 和帧头 | 检查几何、采样、范围、原色、传递函数、矩阵和像素宽高比。GBR 使用恒等矩阵。色彩标签描述像素，转换由应用安排 |
| `tpcD` | 可选的档位及名称。Net Proxy 和 Proxy 共用容器档位 1，RAW 使用 8。旧文件缺少标签时按包头解码 |
| Alpha 和 `tpcB` | 区分直通与预乘。A16 模式逐值保存 Alpha，近似模式声明 8、10 或 12 位。可选 `tpcB` 记录预算结果 |
| 音频与时间码 | 可封装多条 LPCM 或 AAC 音轨，最多 16 条，并支持 `tmcd` 时间码轨。宿主提供音频数据包 |
| 异常处理 | `TC_WARN_CONCEALED` 表示已交付带错误隐藏的画面。预览可标记后继续，母版验收应记录受影响帧并排查源文件 |

C 调用方用 `tc_abi_version()` 核对 **核心 ABI 2**，用 `tc_query_support` 检查 profile、像素格式、位深与 Alpha 组合，再用 `tc_frame_config_validate` 验证完整编码配置。ABI 相同的库也可能缺少后来新增的函数。部署前检查所需符号，并用真正的接收端做一次带特性标志的解码。

<a id="example"></a>

## 5. 从零生成并验证一个 MOV

以下命令适用于 macOS 或 Linux 的 Bash 环境。准备 C11 编译器、CMake、Python 3.10 或更新版本，在仓库根目录执行。使用独立虚拟环境并让工具从当前构建目录加载动态库。多配置生成器的可执行文件可能在 `Release` 子目录。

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

以下命令在临时目录中生成一段合成颗粒素材，输出四帧 FastStart MOV。编码工具显式选择 `rans2`，方便区分命令行配置与高层档位默认值。

```bash
topos_rawgen --width 96 --height 64 --frames 4 --kind 2 --out sample.raw
topos_encoder_cli --width 96 --height 64 --fps 24 --qp 24 --qm 1 \
  --entropy rans2 --faststart --input sample.raw --output sample.mov
topos_probe_cli sample.mov --verify
topos_decoder_cli --input sample.mov --scale 1/2 --frames 1 --report
```

检查 `verify: 4/4`、`output=48x32` 和 `concealed_frames=0`。探测器校验包结构，解码器才会重建像素。下面的 Python 示例读取同一个文件的第一帧。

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

完整编码、封装、重开与解码示例见 [C 程序](../native/examples/encode_decode.c)和 [Python 程序](../native/examples/topos_roundtrip.py)。后一份示例还会检查 Alpha 误差。

<a id="measure"></a>

## 6. 量化对颗粒的影响

以下是本版原生 Release 构建在 macOS x86_64 上的单次对照。使用 12 帧 640 × 360、24 fps、10-bit YUV 4:2:2 合成颗粒，固定 QM1、rANS2 和 FastStart，只改变 QP。文件大小包含 MOV 开销。亮度 PSNR 以 1023 为峰值，先对所有帧的亮度样本合并计算均方误差，再转换为 dB。

| QP | MOV 字节数 | 亮度 PSNR |
| --- | --- | --- |
| 48 | 3,163,046 | 64.79 dB |
| 60 | 943,012 | 51.82 dB |
| 72 | 64,772 | 48.81 dB |

从 QP 60 提高到 72，文件大幅缩小，亮度 PSNR 下降约 3 dB。这个指标只统计亮度误差，无法说明颗粒的运动观感、色度边缘或 Alpha 是否达标。对真实项目，建议另测暗部、细字、快速运动和多代转码。

<details>
<summary>复现实验（沿用第 5 节的终端与临时目录）</summary>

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

### 如何看待历史性能数字

[解码报告](../docs/bench_topos_decode_2026-08-31.md)记录的 1080p 与 UHD 顺序读取**平均值**为 4.93 和 13.40 ms/帧，包含读包、解码和 Python 装配。[编码报告](../docs/bench_topos_encode_2026-08-31.md)使用合成颗粒、QP 20、QM1 和 12 次迭代，固定 QP 编码**中位数**为 26.4 和 90.2 ms/帧，目标字节编码为 50.2 和 180.4 ms/帧。两组数据来自 2026-08-31 的不同测试路径，不能相加得出当前版本的往返延迟。

在目标设备运行 `topos_quality perf quick`，记录编译选项、CPU、线程数与素材。评估播放时，除中位数外还要看 p95、最大值和跳转后的首帧延迟。25 fps 每帧有 40 ms，磁盘读取、色彩转换和显示都要占用这段时间。

## 规范与验证

[SDK 指南](../docs/SDK.md) · [C 头文件](../native/include/topos_codec.h) · [MOV 规范](../docs/container_spec_v1.md) · [位流基础](../docs/bitstream_spec_v1.md) · [基准协议](../docs/benchmark_protocol.md) · [一致性测试](../native/tests/conformance/) · [导出符号](../native/tests/abi/public_symbols_v1.txt)

---

Copyright © 2026 Topos Color project authors · [Apache License 2.0](../LICENSE) · [NOTICE](../NOTICE)
