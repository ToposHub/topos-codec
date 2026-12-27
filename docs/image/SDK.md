# Topos Image SDK 文档（v1 Preview）

文件格式见 [TPIM 规范](topos_image_file_spec_v0.md)，预设参数见[能力清单](capability_manifest.json)。

## 1. 支持矩阵（真相源 docs/image/capability_manifest.json）

| Profile | 像素 | 位深 | Alpha | 状态 |
| --- | --- | --- | --- | --- |
| Image Preview (0) | YUV 4:2:2 | 10/12 | 无 / A16 无损 / bounded | ✅ supported |
| Image HQ (1) | GBR 4:4:4 | 10 | 同上 | ✅ supported |
| Image XQ (2) | GBR 4:4:4 | 12 | 同上 | ✅ supported |
| Image RAW (3) | Bayer CFA 4 相位平面（R/Gr/Gb/B 各 W/2×H/2） | 12（Log 制作）/ 16（Linear 归档） | 无（与 alpha 互斥） | ✅ supported（2026-09-13 由 reserved 改派；ADR-I001 D9 相应作废） |
| Image HALF (4) | GBR 4:4:4（float16 线性，spec §15） | 16 | 无 / A16 无损 / premultiplied | ✅ supported（2026-09-19，ADR-C057） |
| TOPOS FLOAT (5) | 场景线性 GBR 4:4:4 压扩（§16） | 10/12 | 无 / 直通或预乘，binary16 无损 | ✅ supported |

硬上限：16384×16384、单 PIXL ≤256 MiB、chunk 数 ≤64、
ICCP 8MiB / XMP 16MiB / EXIF 16MiB / OCIO 4KiB / THMB 4MiB / HASH 36B。
明确非目标：tile/ROI、直接存储 FLOAT32、多图、mipmap、浏览器解码。

## 2. C ABI（include/topos_image.h；随 libtopos_codec 分发）

```c
const char* tc_image_status_message(int32_t status);      // 任意码→静态文本
int32_t tc_image_probe(const topos_io*, topos_image_info*);            // 只读头部
int32_t tc_image_validate(const topos_io*, uint32_t flags,
                          topos_image_info*);             // flags: TC_IMG_VALIDATE_DEEP
int32_t tc_image_decode(const topos_io*,
                        const topos_plane_view[4],
                        topos_frame_output*);              // 语义==直连 tc_frame_decode
int32_t tc_image_decode_preview(const topos_io*, uint32_t target_w,
                                uint32_t target_h,
                                const topos_plane_view[4],
                                topos_frame_output*);       // target-size native reconstruction
int32_t tc_image_query_decode_buffer(const topos_image_info*, uint32_t plane,
                                     uint32_t* w, uint32_t* h);
int32_t tc_image_read_metadata(const topos_io*, const topos_image_info*,
                               uint32_t chunk_type, void* buf, size_t cap,
                               size_t* out_size);
int32_t tc_image_query_capabilities(topos_image_capabilities*);
int32_t tc_image_derive_idsc(const void* packet, size_t size,
                             uint8_t image_profile, topos_image_idsc*);
int32_t tc_image_write(const topos_image_write_params*, const topos_io*,
                       uint64_t* out_size);
int32_t tc_image_half_to_codes(const uint16_t* half, size_t n, uint16_t* codes);   /* spec §15 冻结映射 */
int32_t tc_image_codes_to_half(const uint16_t* codes, size_t n, uint16_t* half);
```

`tc_image_decode()` 返回 FLOAT 压扩码值。要读取线性 binary16 平面，先对同一文件调用 `tc_image_probe()`，再使用 `tc_image_decode_float_prepared()`。解码旧文件时务必保留原始 IDSC 标志，以选择正确的高光曲线。未滤波且符合条件的切片包可通过 `tc_image_decode_float_preview_prepared()` 生成 1/2、1/4 或 1/8 预览。

### 错误模型

- 复用 codec `TC_ERR_*`（-1..-16）；image 层新增 -100..-107
  （BAD_MAGIC / BAD_PREAMBLE / BAD_DIRECTORY / UNKNOWN_CRITICAL /
  CHUNK_CONFLICT / METADATA_CONFLICT / LIMIT / IO_WRITE_FAILED）；
- 文本：`tc_image_status_message()` + 线程局部 `tc_last_error()` 详情；
- 同一坏文件按冻结的解析顺序（spec §2.11）稳定返回同一错误码。

### 所有权与线程

- 全部结构 caller 分配；`pixels` 缓冲 caller 提供（decode 零拷贝直写）；
- `topos_io` 回调 caller 所有，仅调用期间引用；
- 每个入口单发无阻塞、可多线程并发（错误详情线程局部）；无长循环，
  取消语义由序列层 generation 模型承载（`topos_image_sequence.py`）。

### 原子写（spec §12）

调用方（CLI/适配器）负责临时文件 + fsync + 写后自检 + rename；
核心 `tc_image_write` 保证确定性输出与失败语义（sink 失败 → TC_ERR_IO，
不留下半文件的责任在调用层按 §12 清理）。参考实现：`toos encode`。

## 3. CLI（build/<cfg>/toos）

```
toos probe <file>                      打印描述（profile/尺寸/平面/位深/色彩/PIXL 位置）
toos verify <file> [--deep]            结构+CRC（--deep 附 PIXL 结构探测）
toos decode <file> -o out.raw          planar uint16 LE + out.raw.json sidecar
                                       （通道名 G,B,R|Y,U,V,A；色彩标签显式）
toos encode in.raw -o out.toos         --width/--height/--pixel-format/--bit-depth
                                       [--alpha-mode --qp --entropy vlc|v1|rans2
                                        --image-profile --overwrite]
toos encode scene.raw -o scene.toos --width 1920 --height 1080 --tier float-hq
toos benchmark <file> [--iters N]      probe/validate/decode 分项 p50/p95/p99/max
```

默认（2026-09-12 起跟随视频优化集，ADR-C038）：熵编码 = rans2（V7-R2 上下文
rANS，AQ 开启）；`--entropy vlc` = spec v2 canonical VLC（+AQ/RDO）；
`--entropy v1` 退回旧 Rice 位流；intra/intra-range/rans 已退役（ADR-C046）；
`--qp 28` = 10-bit 数学无损（归档用，不在档位菜单）。

`--tier <id>` 共 27 档。1080p 每帧体积仅作参考，实际体积随素材变化。

| id | 标签 | 质量 | 格式 | qm | qp | MB/帧 |
|---|---|---|---|---|---|---|
| 422-low | Topos 422 Low | 低 | 4:2:2 10-bit | 3 | 63 | 1.08 |
| 422-medium | Topos 422 Medium | 中 | 4:2:2 10-bit | 1 | 61 | 1.29 |
| 422-high | Topos 422 High | 高 | 4:2:2 10-bit | 1 | 58 | 1.71 |
| 422-ultra | Topos 422 Ultra | 超高 | 4:2:2 10-bit | 0 | 58 | 2.86 |
| 444-high | Topos 444 High | 高 | GBR 4:4:4 10-bit | 1 | 63 | 1.30 |
| 444-ultra | Topos 444 Ultra | 超高 | GBR 4:4:4 10-bit | 0 | 58 | 3.40 |
| float-low | toos Low 16bit float | 低 | GBR HALF 16-bit float | 0 | 82 | 0.38 |
| float-medium | toos Medium 16bit float | 中 | GBR HALF 16-bit float | 0 | 72 | 0.99 |
| float-high | toos High 16bit float | 高 | GBR HALF 16-bit float | 0 | 58 | 4.45 |
| float-ultra | toos Ultra 16bit float | 超高 | GBR HALF 16-bit float | 0 | 44 | 5.75 |
| float-proxy | TOPOS FLOAT Proxy | PROXY | GBR FLOAT 10-bit | 0 | 76 | 0.50 |
| float-lt | TOPOS FLOAT LT | LT | GBR FLOAT 10-bit | 0 | 72 | 0.96 |
| float-standard | TOPOS FLOAT | STANDARD | GBR FLOAT 12-bit | 0 | 72 | 1.58 |
| float-hq | TOPOS FLOAT HQ | HQ | GBR FLOAT 12-bit | 0 | 67 | 2.46 |
| float-xq | TOPOS FLOAT XQ | XQ | GBR FLOAT 12-bit | 0 | 64 | 3.03 |
| raw12-2 … raw12-16 | Topos RAW 12-bit N:1（6 档） | RAW | CFA 12-bit | 0 | 45/59/64/66/68/70 | 2.07…0.26 |
| raw16-2 … raw16-16 | Topos RAW 16-bit N:1（6 档） | RAW | CFA 16-bit | 0 | 51/72/76/78/80/82 | 2.07…0.26 |

`raw16-*` 表示 CFA 传感器码值。HALF 和 FLOAT 两组预设使用小端 binary16 输入，颜色平面顺序为 G、B、R。HALF 使用 16-bit 单调映射，FLOAT 使用 10/12-bit 压扩映射。两组都支持有限负值和大于 1.0 的高光。请在编码前处理 Inf 和 NaN。整数 GBR 图片仍为 10/12-bit。

qm = 量化矩阵（0 = flat；1 = Standard；2 = 444 Compact，修订六后无档位
引用——仅显式 `--qmatrix 2` 可达；3 = 422 Low Compact，仅 422-low）。
ADR-I011 修订四：锚点素材修正——真 4:2:2（色度 2:1 降采样）下 4:2:2
家族比旧锚点低 10~16%（PSNR 不变）；422-low 在 qp=63 地板上启用轻度
422 Low Compact（qm3），medium/high 为 Standard 矩阵单轴 qp 61/58。
修订六（2026-09-12）：444 档 12-bit→10-bit（ProRes 4444 同位深口径），
qm2→qm1/qm0，锚点 1.30/3.40 MB。修订七（ADR-C057）：浮点四档
（HALF 域，spec §15；`decode_float()` 读出 float16 线性平面）。RAW 十二
档（TRAW，bitstream profile 7 / IDSC image_profile 3；输入 = 4 相位
平面 R/Gr/Gb/B 依次拼接 uint16 LE；比率档为 CQ 语义，体积随内容浮动）。
产品语义（修订三定案）：很好画质 + 相对体积，档位不设真无损——真无损
需求走 `--qp 28`（10-bit 数学无损）或无损容器。422-ultra = qm0 qp58
（视觉无损级 PSNR≈69 dB，与 high 同 qp 仅矩阵不同，**= 无 --tier 默认**）。
tier 是质量预设（命名空间与 image profile 分离）；显式
--pixel-format/--bit-depth/--qp/--qmatrix/--image-profile 覆盖档位。

视频 → toos 序列推荐流（4:2:2 10-bit，保色彩信息且解码快）：转出
yuv422p10le planar u16 LE 帧文件后逐帧 `toos encode --pixel-format 0
--bit-depth 10 --image-profile 0`（其余参数走默认）。

代理/审片序列推荐流（体积优先）：转出半分辨率（如 960×540）4:2:2 帧
后 `toos encode --tier 422-low`，≈0.4 MB/帧（约为全分辨率 low 的 30%，
PSNR≈47 dB@540p，代理观感良好）。tier 是质量预设，分辨率由输入决定。

## 4. Python 绑定

在仓库根目录运行 `python3 -m pip install -e '.[preview]'`。使用 `TOPOS_CODEC_LIB` 指定本机动态库，或直接使用本仓库的 CMake 构建目录。

```python
from topos_codec import ToposImageCodec, get_topos_image_tier

print(get_topos_image_tier("float-hq").qp)
codec = ToposImageCodec()
planes, info, metadata = codec.decode_float("scene.toos", target_size=(960, 540))
green, blue, red = planes[:3]
alpha = planes[3] if len(planes) == 4 else None
```

`decode_float()` 将 HALF、FLOAT 解码为线性 NumPy float16 平面，省略 `target_size` 即返回原分辨率。需要软件缩放时依赖 OpenCV。整数图像使用 `decode()`。序列写入接口 `ToposImageSequenceEncoder` 的用法及 Alpha 校验示例见仓库中的 `python/tests/test_float_image.py`。

## 5. 独立 SDK 验证

在构建目录运行 `ctest --output-on-failure`，在仓库根目录运行 `python3 -m pytest python/tests`。测试覆盖 FLOAT 预设、线性预览、Alpha 语义、原有 HALF 读写与发布包加载。跨平台发布前还需在各目标平台上验证动态库。

## 6. 兼容与演进

- file_version 1.x：新增 optional chunk / compatibility 位 → minor +1；
  IDSC 布局/必需性/窗口语义变更 → major +1（读端对未知 major 硬失败）；
- 内层 TPIC packet 版本独立（payload_major/minor 随 codec），封装升级不改 codec 语义；
- 未知 optional chunk：跳过；可编辑 round-trip 字节级保留（preserve 位）；
  未知 critical：TC_IMG_ERR_UNKNOWN_CRITICAL；
- golden 兼容门禁：tests/conformance/golden_image_v1*.bin 在后续版本持续通过。
