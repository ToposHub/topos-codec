# Topos Image 白皮书

**.toos 静态图像与线性 HDR 序列**　·　v0.1.0-preview · Apache-2.0

[English](Topos_Image_Whitepaper.md) · [视频白皮书](Topos_Codec_白皮书.md) · [项目主页](../README.zh-CN.md)

一个 `.toos` 文件只保存一幅画面。外层 **TPIM** 描述样本含义、颜色和元数据，内层 **TPIC** 保存一个完整的帧内编码包。图像和视频共享变换、量化和熵编码实现。渲染农场可以只重算坏帧，合成软件也可以直接读取所需帧。

**读图的关键在于判断样本含义。** 同样是装在 16 位内存里的数，可能代表整数亮度、相机采样、半精度浮点映射，或需要逆压扩的颜色码值。先看 `image_profile` 和 `sample_kind`，再决定如何解码和缩放。

[选格式](#choose) · [线性光](#float) · [全部预设](#tiers) · [文件结构](#format) · [五档实验](#example) · [接入](#api)

<a id="choose"></a>

## 1. 根据下一步处理选格式

| 下一步要做什么 | 建议起点 | 需要保留的内容 |
| --- | --- | --- |
| 快速浏览、大批量审片 | `422-low` 或 `422-medium` | 亮度细节优先，接受水平色度减半 |
| 保存图形、贴图、文字边缘 | `444-high` 或 `444-ultra` | 每个像素独立的 G、B、R 样本，避免 YUV 往返 |
| 继续调曝光、做线性合成 | `float-standard` 或 `float-hq` | 负值、超过 1.0 的高光，以及可选的半精度 Alpha |
| 延续已有 HALF 管线 | `float-high` 或 `float-ultra` | 继续使用原有 16 位单调映射，先检查下游兼容性 |
| 把相机显影留到后期 | `raw12-4` 或 `raw16-4` | Bayer 四个相位和相机元数据，显影由宿主负责 |

**最容易混淆的一对预设**　`float-high` 属于 HALF，`float-hq` 属于 TOPOS FLOAT。两者都能解码为线性 float16，但采用不同的映射和位深。已有 HALF 读取器需要增加 Profile 5 和高光曲线支持，才能完整读取新 FLOAT 文件。

### 六种图像 Profile

| 图像 ID | 名称 | sample_kind | 颜色或传感器样本 | TPIC profile |
| --- | --- | --- | --- | --- |
| 0 | Image Preview | 0 · UINT | YUV 4:2:2 · 10/12-bit | 3 |
| 1 | Image HQ | 0 · UINT | GBR · 10-bit | 5 |
| 2 | Image XQ | 0 · UINT | GBR · 12-bit | 5 / 6 |
| 3 | Image RAW | 0 · UINT | Bayer CFA · 12/16-bit | 7 |
| 4 | Image HALF | 1 · HALF | GBR · binary16 | 5 |
| 5 | TOPOS FLOAT | 2 · FLOAT | GBR · 10/12 位压扩 | 5 |

图像 Profile 与 TPIC 帧头 profile 分别编号。例如 HALF 与 FLOAT 的内层都可以是 TPIC profile 5。外层 `IDSC` 才能说明如何解释颜色。整数 GBR 图片支持 10 和 12 位。视频里的整数 GBR16 不能直接当作图片 Profile 4。

<a id="float"></a>

## 2. 从线性光到 TOPOS FLOAT

```mermaid
flowchart LR
    A["线性 GBR"] --> B["10/12 位压扩"]
    B --> C["有损颜色编码"]
    D["可选 Alpha"] --> E["无损 binary16"]
    C --> H["TPIC 包"]
    E --> H
    H --> F["TPIM 文件"]
    G["IDSC 曲线标志"] --> F
```

1. **确认源信号。** 对带显示传递函数的输入先做一次线性化。已经是场景线性的渲染结果可直接使用。不要把显示用的色调映射烘焙进还要调曝光的中间片。
2. **映射有限值。** FLOAT 接受负值和大于 1 的高光。binary32 输入先舍入为 binary16，拒绝 NaN、无穷大和转换溢出。各通道独立映射到 10 或 12 位码值，再进入有损编码。低幅值可能合并，极亮区域的相对误差也可能增大。
3. **按文件选择逆曲线。** `IDSC.flags` 的 bit 1 为 0 时使用原曲线，为 1 时使用高光曲线。重新封装旧载荷时要保留原标志。调整曝光、插值、缩放和合成前，先恢复线性值。
4. **最后做显示变换。** 解码后的 RGB 仍在文件声明的原色空间。用对应的色彩管理流程转换到目标屏幕。直接把码值除以 1023 或 4095 会得到错误亮度。

### 为什么高光曲线要随文件保存

下表是[规范第 16 节](../docs/image/topos_image_file_spec_v0.md)中的 **10 位映射锚点**，取值位于 TPIC 量化之前。新曲线把更多码级分给线性值 2 到 16 的常用高光区间，代价是 256 以上的极亮区域更粗。

| 线性值 | 0 | 1 | 2 | 4 | 8 | 16 | 64 | 256 | 65504 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 原曲线 | 161 | 700 | 784 | 837 | 873 | 900 | 938 | 961 | 1023 |
| 高光曲线 | 161 | 700 | 784 | 842 | 888 | 918 | 956 | 979 | 1023 |

例如线性值 64 在两条曲线中分别写成 938 和 956。同一个码值也会因曲线而代表不同亮度。对混合来源的序列，应逐帧读取标志。

### Alpha 与透明边缘

**关联方式和存储精度是两个独立字段。** `alpha_presence` 区分无 Alpha、直通和预乘，`alpha_mode` 描述编码方式。整数图像可用 A16 无损或声明误差的近似模式。RAW 的第四个平面是蓝色相位。

FLOAT 的第四平面为可选的全分辨率覆盖率，必须是 [0, 1] 内的有限数。编码器逐位保存转换后的 binary16 Alpha，不对它压扩，也不自动预乘或反预乘 RGB。RGB 颜色仍采用有损压缩。缩小直通图像时要考虑覆盖率，否则完全透明像素中的颜色可能污染边缘。

<a id="tiers"></a>

## 3. 27 个编码预设

`toos encode --tier` 接受下列 ID。显示名仅供识别，实际解码依据文件头。表中 MB/帧来自[预设清单](../docs/image/capability_manifest.json)的 1080p 参考值。素材、噪声和透明度都会改变结果。

### 整数与浮点

| 预设 ID | 样本 | 位深 | QM | QP | 参考 MB/帧 |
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

未指定档位的常规整数编码默认用 `422-ultra`。QM 表示量化矩阵。以 `422-high` 和 `422-ultra` 为例，两者 QP 都为 58，使用的矩阵却不同，因此不能只按 QP 排序。两个 444 预设均为 10 位。12 位整数 GBR 使用显式的 Image XQ 配置。

### RAW

每行对应两种 CLI 预设。12 位使用 LOG0，16 位使用线性采样。输入按 R、Gr、Gb、B 顺序分成四个 uint16 小端平面。普通相机文件需要先解析并拆分相位。

| 比率 | LOG0 · 12-bit | QP | Linear · 16-bit | QP | 名义 MB/帧 |
| --- | --- | --- | --- | --- | --- |
| 2:1 | `raw12-2` | 45 | `raw16-2` | 51 | 2.07 |
| 4:1 | `raw12-4` | 59 | `raw16-4` | 72 | 1.04 |
| 6:1 | `raw12-6` | 64 | `raw16-6` | 76 | 0.69 |
| 8:1 | `raw12-8` | 66 | `raw16-8` | 78 | 0.52 |
| 12:1 | `raw12-12` | 68 | `raw16-12` | 80 | 0.35 |
| 16:1 | `raw12-16` | 70 | `raw16-16` | 82 | 0.26 |

比率是质量档位标签。以 1920 × 1080 的单通道 16 位 Bayer 为例，原始采样占 4,147,200 字节。按 4:1 估算约 1.04 MB/帧。实际输出受画面影响，RAW 16 位预设也可能有量化损失。

<a id="format"></a>

## 4. 文件结构与序列写入

| 层次 | 读写要点 |
| --- | --- |
| 前导与目录 | 64 字节前导，目录每项 32 字节，封装整数使用大端序。按 `TPIM` 魔数识别文件 |
| `IDSC` | 必需的 128 字节图像描述。记录尺寸、样本域、位深、颜色和 Alpha 语义 |
| `PIXL` | 必需的单个 TPIC 帧内包。与 IDSC 交叉核对，最大 256 MiB |
| 可选块 | `ICCP`、`OCIO`、`EXIF`、`XMP`、`THMB`、`HASH` 等。`TMET` 可带档位名称，`TRWM` 可带 RAW 显影信息 |
| 限制 | 单边最大 16,384 像素，最多 64 个块。高噪声大图可能先达到包大小上限。当前不支持多图、分块 ROI 或 mipmap |

**验证分三步。** `probe` 获取描述，`verify` 检查结构和各块 CRC，`verify --deep` 进一步读取完整 PIXL 并探测内部结构。交付验收还应解码像素，检查颜色、透明度和错误状态。未知的关键块会导致拒读。

**序列由多个文件组成。** 在应用中用 `ToposImageSequenceEncoder` 逐帧写出。先在同一目录写临时文件，验证成功再替换目标。C 接口 `tc_image_write` 通过回调输出字节，调用方负责文件替换。帧号、帧率和缺帧策略由序列管理层维护。交换时建议附带帧范围、帧率和工作色域说明。

<a id="example"></a>

## 5. 可复现的 FLOAT 档位对照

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

下例在临时目录里生成一幅 **1024 × 256 的线性测试图**。绿、蓝通道包含不同方向的渐变，红通道每 16 像素切换一次，形成硬边。测试图包含负值和超白高光，无 Alpha。五档使用同一份小端 binary16 输入，按 G、B、R 排列。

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

### 测得的文件体积与误差

| 预设 | 文件字节数 | 平均绝对误差 | 最大绝对误差 |
| --- | --- | --- | --- |
| `float-proxy` | 10,800 | 0.04404 | 0.33594 |
| `float-lt` | 15,224 | 0.03151 | 0.32812 |
| `float-standard` | 22,078 | 0.01727 | 0.19531 |
| `float-hq` | 34,111 | 0.00973 | 0.10156 |
| `float-xq` | 43,776 | 0.00793 | 0.09375 |

误差以线性光单位表示。计算时先把解码输出和原始 binary16 样本转为双精度，再统计三个通道全部样本的绝对差。字节数包含 TPIM 封装。结果来自本版 macOS x86_64 Release 构建。

在这张图上，HQ 相对 Standard 的体积增加约 55%，平均绝对误差降低约 44%。XQ 进一步降低误差。渐变和规则条纹容易压缩，实际镜头的颗粒、透明遮罩和大面积高光都会改变结果。决定生产档位前，再用实际镜头比较曝光调整后的高光和边缘。

### 检查文件与预览

```bash
toos probe float-hq.toos
toos verify float-hq.toos --deep
toos benchmark float-hq.toos --iters 20
```

探测结果应包含 `image_profile=5`、`sample_kind=2`、`float_curve=highlights` 和 12 位颜色码值。基准工具分开报告热缓存下的探测、验证和解码加逆映射时间。它不包含显示变换和屏幕呈现。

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

## 6. 接入与兼容性

- **版本**　库版本、TPIM 文件版本和两套 ABI 分别编号。当前文件为 TPIM 1.0，图片结构体用 `TOPOS_IMAGE_ABI_VERSION = 1`，共享的 `topos_plane_view` 和 `topos_frame_output` 用 `TOPOS_CODEC_ABI_VERSION = 2`。用 `tc_image_query_capabilities` 的 `profiles_mask` 检查 Profile 5，再验证所需函数是否存在。
- **整数和 HALF**　Python 整数图像用 `decode()`。HALF 用 `decode_float()`，C 中用 `tc_image_codes_to_half` 还原单调映射。HALF 的浮点预设同样使用有损量化。
- **FLOAT 全分辨率**　对同一输入调用 `tc_image_probe`，准备好解码器和输出平面后调用 `tc_image_decode_float_prepared`。如果使用原始 `tc_image_decode`，将文件的 IDSC 标志传给 `tc_image_float_planes_to_half_ex`。第四平面已经是 binary16。
- **FLOAT 预览**　符合条件的未滤波切片包可用 `tc_image_decode_float_preview_prepared` 做精确的 1/2、1/4 或 1/8 缩小。遇到 `TC_ERR_UNSUPPORTED_PROFILE` 时，先完整解码到线性空间再做面积缩放。Python 的 `preview` 可选依赖为软件缩放提供 OpenCV。

## 规范与验证

[图片 SDK](../docs/image/SDK.md) · [文件规范](../docs/image/topos_image_file_spec_v0.md) · [C 头文件](../native/include/topos_image.h) · [压扩测试](../native/tests/unit/test_float_map.c) · [CLI 一致性](../native/tests/conformance/image_float_cli.cmake) · [Python 往返测试](../python/tests/test_float_image.py)

---

Copyright © 2026 Topos Color project authors · [Apache License 2.0](../LICENSE) · [NOTICE](../NOTICE)
