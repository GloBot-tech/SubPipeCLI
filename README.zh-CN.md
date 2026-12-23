[English](README.md) | [简体中文](README.zh-CN.md)

# SubPipeCLI

跨平台（Windows / Linux / macOS）视频硬字幕提取命令行工具，输出帧级对齐的字幕时间轴与文本。基于 GNU AGPLv3 开源。

## 特性

- **极简输入、单文件输出**：生成一份 `.ass` 字幕（白字黑边，时间戳向下截断至 `0.01s`，该策略面向 `libass` 以保证帧级对齐渲染，在其他字幕渲染器上可能出现意料之外的帧错位）。
- **硬解优先**：macOS 原生 `AVFoundation`，配合 `libavcodec`（`VideoToolbox` / `D3D11VA` / `CUDA` / `QSV` / `VAAPI`）及多线程软解回退。
- **双 OCR 后端**：Apple Silicon（`arm64`）默认使用 Apple Vision；Intel macOS、Windows 和 Linux 动态加载 ONNX Runtime + PP-OCRv6（`small` / `medium`）。
- **帧级精准时间轴**：按句输出并与原视频帧严格对齐，时间戳精确到帧，后续几乎无需手动调轴。
- **可选多模态校对**：通过 `.env` 接入 OpenAI 兼容或 Gemini 原生 API，基于参考帧拼图批量校对文本。

## 适用范围

专注于单色、居中、静态且行高固定的单行硬字幕；暂不支持同句套色及动画或移动字幕。对于单行与双行交替出现的视频，虽可扩大 `--roi` 高度覆盖两行，但可能导致识别与分句准确性下降。

## 快速开始

```bash
# 纯白或纯黑字幕
subpipecli -i video.mp4 --roi 520,966,1400,1033 --color "#FFFFFF" --tolerance 14 --lang ja,en

# 彩色字幕
subpipecli -i video.mp4 --roi 520,966,1400,1033 --color "#FFE600" --tolerance 26 --lang zh-Hans,en -o out.ass

# 安装 PP-OCRv6 运行时与模型（Windows / Linux / Intel Mac）
subpipecli setup-ocr

# 开启多模态批量校对
cp .env.example llm.env
subpipecli -i video.mp4 --roi 520,966,1400,1033 --color "#FFFFFF" --tolerance 14 --lang ja,en --llm-env ./llm.env
```

## 参数

| 参数 | 必填 | 默认值 | 说明 |
| :--- | :---: | :---: | :--- |
| `-i, --video <path>` | 是 | — | 输入视频文件 |
| `--roi <x1,y1,x2,y2>` | 是 | — | 单行主字幕紧框（支持 `:` 分隔） |
| `--color <#RRGGBB>` | 是 | — | 字芯填充色（十六进制） |
| `--tolerance <1..255>` | 是 | — | 单通道色差宽容度（黑白推荐 `14`，彩色推荐 `26`） |
| `--lang <code[,code...]>` | 是 | — | 按优先级排序的 OCR 语种列表（如 `ja,en`） |
| `-o, --output <path.ass>` | 否 | `<video_stem>.ass` | 输出 `.ass` 文件路径 |
| `--llm-env <path>` | 否 | — | 多模态校对 `.env` 配置文件路径 |
| `--ocr auto\|vision\|ppocr` | 否 | `auto` | OCR 后端（macOS `arm64` 默认 Vision，其余默认 PP-OCRv6） |
| `--hwaccel auto\|none` | 否 | `auto` | 硬件解码开关 |
| `--device auto\|gpu\|cpu` | 否 | `auto` | PP-OCRv6 计算设备 |
| `-h, --help` | 否 | — | 显示帮助与支持语种清单 |
| `-v, --version` | 否 | — | 显示版本 |

## 输入规范

- **`--roi`**：原视频绝对像素坐标，左上角为原点，`x1,y1,x2,y2`（满足 `0 <= x1 < x2 <= width`、`0 <= y1 < y2 <= height`），需完整包住字形高度。
- **`--color` / `--tolerance`**：取字芯内部填充色，不含描边。宽容度推荐值：纯白/纯黑 `14`，彩色 `26`。
- **`--lang`**：逗号分隔、保留优先级顺序并按首次出现去重。Apple Vision 默认开启自动语言检测。

### 支持语种

| 分组 | 代码（常用别名） | 后端 |
| :--- | :--- | :--- |
| CJK 与主流拉丁语 | `ja`（`ja-JP`/`japan`）、`zh-Hans`（`zh`/`zh-CN`/`ch`）、`zh-Hant`（`zh-TW`/`zh-HK`/`chinese_cht`）、`en`（`en-US`/`en-GB`）、`fr`、`de`、`es`、`it`、`pt`（`pt-BR`/`pt-PT`）、`nl`、`pl`、`cs`、`da`、`fi`、`sv`、`no`（`nb-NO`/`nn-NO`）、`ro`、`tr`、`id`、`ms`、`vi`（`vi-VN`/`vi-VT`） | Vision、PP-OCRv6 |
| 其他拉丁语 | `hu`、`sk`、`sl`、`hr`、`ca`、`eu`、`gl`、`is`、`lt`、`lv`、`et`、`sq`、`af`、`sw`、`tl`、`az`、`uz`、`cy`、`ga`、`mt`、`la` | PP-OCRv6 |
| 非拉丁语（macOS） | `ko`（`ko-KR`/`korean`）、`ru`、`uk`、`th`、`ar`、`hi`、`mr`、`yue-Hans`、`yue-Hant` | Vision |

## PP-OCRv6 安装

```bash
subpipecli setup-ocr [--tier small|medium] [--mirror hf|modelscope] [--out-dir <dir>] [--yes]
```

| 档位 | 参数量 | 磁盘占用（权重 + ORT） | 内存 / 显存 | Det / Rec | 推荐硬件 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `small`（默认） | ~7.7M | ~30–35 MB (+20–50 MB) | ~300–500 MB | 84.1% / 81.3% | 现代 CPU（AVX2/ARM64）或 ≥ 1 GB 显存 GPU |
| `medium` | ~34.5M | ~135–145 MB (+20–50 MB) | ~600 MB–1.2 GB | 86.2% / 83.2% | ≥ 2 GB 显存独显或 6 核以上 CPU |

运行文件（`det.onnx`、`rec.onnx`、`ppocrv6_dict.txt` 及 `libonnxruntime.dylib` / `libonnxruntime.so` / `onnxruntime.dll`）按以下顺序查找：
1. `SUBPIPECLI_OCR_DIR`
2. `${XDG_DATA_HOME:-~/.local/share}/subpipecli/ocr`（POSIX）
3. `%LOCALAPPDATA%\SubPipeCLI\ocr`（Windows）

> **ONNX Runtime 选择建议（优先 GPU 加速版）**：`setup-ocr` 会自动下载模型权重并从 `inference.yml` 的 `character_dict` 提取 `ppocrv6_dict.txt`。配置 ONNX Runtime 动态库时，**只要本机有可用 GPU，务必优先安装对应的 GPU 加速版，不要一律图省事下载纯 CPU 版**：
> - **Windows**：优先使用 **DirectML** 版（`Microsoft.ML.OnnxRuntime.DirectML`，兼容 NVIDIA / AMD / Intel 显卡且无需安装 CUDA）或 **CUDA** 版（NVIDIA 独显且已配置 CUDA/cuDNN）；仅在无可用 GPU 时回退 CPU 版。
> - **Linux**：具备 NVIDIA 显卡及 CUDA 环境时优先使用 **CUDA** 版（`onnxruntime-linux-x64-gpu`）；无 GPU 时再使用 CPU 版。
> - **macOS**：Apple Silicon（`arm64`）默认直接使用原生 Apple Vision，无需安装 PP-OCRv6 与 ONNX Runtime；如显式指定 `--ocr ppocr` 或在 Intel Mac 上运行，优先使用带 **CoreML** EP 的 ONNX Runtime。

## 多模态批量校对

通过 `.env` 文件配置（模板见 [`.env.example`](.env.example)），运行时传入 `--llm-env <path>`：

```dotenv
# 必填
SUBPIPECLI_API_PROVIDER=openai       # openai | gemini
SUBPIPECLI_API_KEY=your_api_key
SUBPIPECLI_API_MODEL=gpt-4o-mini

# 可选
SUBPIPECLI_API_BASE_URL=https://api.openai.com/v1
SUBPIPECLI_API_BATCH_SIZE=12         # 1..32
SUBPIPECLI_API_CONCURRENCY=2         # 1..16
SUBPIPECLI_API_SCOPE=all             # all | low_conf
SUBPIPECLI_API_TIMEOUT_SEC=60        # 5..600
```

- `openai`：`POST {BASE_URL}/chat/completions`
- `gemini`：`POST {BASE_URL}/models/{MODEL}:generateContent`
- 时间戳只读不可改；单批失败时保留本地 OCR 结果。
- 离线模式将空 OCR 条目以 `[#N]` 占位保留；启用 `--llm-env` 后仍为空的条目会被移除。

## 编译

依赖 C++20、FFmpeg（`libavformat`、`libavcodec`、`libavutil`）、OpenCV 4 或 5（`core`、`imgproc`、`imgcodecs`）、`libcurl` 与 `nlohmann_json`。

```bash
# CMake（Windows / Linux / macOS）
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel

# Make（macOS / Linux）
make
```

## 许可证

[GNU Affero General Public License v3.0](LICENSE)
