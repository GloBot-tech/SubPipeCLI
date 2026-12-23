[English](README.md) | [简体中文](README.zh-CN.md)

# SubPipeCLI

Cross-platform CLI tool for extracting frame-accurate hard-subtitles from video on Windows, Linux, and macOS. Licensed under GNU AGPLv3.

## Features

- **Minimal inputs, single ASS output**: Produces one `.ass` file (white text, black outline, centisecond floor-truncated timing tailored for frame-accurate rendering in `libass`; other subtitle renderers may exhibit unexpected frame misalignment).
- **Hardware-first decoding**: Native `AVFoundation` on macOS with `libavcodec` (`VideoToolbox` / `D3D11VA` / `CUDA` / `QSV` / `VAAPI`) and multi-threaded software fallback.
- **Dual OCR backends**: Native Apple Vision on Apple Silicon (`arm64`); dynamically loaded ONNX Runtime + PP-OCRv6 (`small` / `medium`) on Intel macOS, Windows, and Linux.
- **Frame-accurate timing**: Line-level timestamps align directly to source video frames, requiring little to no manual retiming.
- **Optional multimodal proofreading**: Batched image-based text correction via OpenAI-compatible or native Gemini APIs configured through a `.env` file.

## Scope

Targets monochrome, centered, static hard-subtitles with a consistent single-line layout. Inline multi-color text and animated or moving subtitles are out of scope. Videos that alternate between single-line and dual-line subtitles can be covered by expanding the `--roi` height, though accuracy may degrade.

## Quick Start

```bash
# White or black subtitles
subpipecli -i video.mp4 --roi 520,966,1400,1033 --color "#FFFFFF" --tolerance 14 --lang ja,en

# Colored subtitles
subpipecli -i video.mp4 --roi 520,966,1400,1033 --color "#FFE600" --tolerance 26 --lang zh-Hans,en -o out.ass

# Install PP-OCRv6 runtime and models (Windows / Linux / Intel Mac)
subpipecli setup-ocr

# Enable multimodal proofreading
cp .env.example llm.env
subpipecli -i video.mp4 --roi 520,966,1400,1033 --color "#FFFFFF" --tolerance 14 --lang ja,en --llm-env ./llm.env
```

## Options

| Flag | Required | Default | Description |
| :--- | :---: | :---: | :--- |
| `-i, --video <path>` | Yes | — | Input video file |
| `--roi <x1,y1,x2,y2>` | Yes | — | Tight box around one subtitle line (`:` also accepted) |
| `--color <#RRGGBB>` | Yes | — | Glyph interior fill color (hex) |
| `--tolerance <1..255>` | Yes | — | Per-channel color tolerance (`14` white/black, `26` colored) |
| `--lang <code[,code...]>` | Yes | — | Priority-ordered OCR language codes (e.g. `ja,en`) |
| `-o, --output <path.ass>` | No | `<video_stem>.ass` | Output ASS file path |
| `--llm-env <path>` | No | — | Path to `.env` file for multimodal proofreading |
| `--ocr auto\|vision\|ppocr` | No | `auto` | OCR backend (`auto`: Vision on macOS `arm64`, PP-OCRv6 elsewhere) |
| `--hwaccel auto\|none` | No | `auto` | Hardware decoding mode |
| `--device auto\|gpu\|cpu` | No | `auto` | PP-OCRv6 compute device |
| `-h, --help` | No | — | Show help and supported language list |
| `-v, --version` | No | — | Show version |

## Input Specification

- **`--roi`**: Absolute source-pixel corners `x1,y1,x2,y2` with top-left origin (`0 <= x1 < x2 <= width`, `0 <= y1 < y2 <= height`). Wrap the full glyph height.
- **`--color` / `--tolerance`**: Sample the interior fill color rather than the outline. Recommended `--tolerance`: `14` for pure white/black, `26` for colored text.
- **`--lang`**: Comma-separated list in priority order; duplicates are removed preserving first occurrence. Automatic language detection is enabled by default on Apple Vision.

### Supported Languages

| Group | Codes (common aliases) | Backends |
| :--- | :--- | :--- |
| CJK & Latin | `ja` (`ja-JP`/`japan`), `zh-Hans` (`zh`/`zh-CN`/`ch`), `zh-Hant` (`zh-TW`/`zh-HK`/`chinese_cht`), `en` (`en-US`/`en-GB`), `fr`, `de`, `es`, `it`, `pt` (`pt-BR`/`pt-PT`), `nl`, `pl`, `cs`, `da`, `fi`, `sv`, `no` (`nb-NO`/`nn-NO`), `ro`, `tr`, `id`, `ms`, `vi` (`vi-VN`/`vi-VT`) | Vision, PP-OCRv6 |
| Additional Latin | `hu`, `sk`, `sl`, `hr`, `ca`, `eu`, `gl`, `is`, `lt`, `lv`, `et`, `sq`, `af`, `sw`, `tl`, `az`, `uz`, `cy`, `ga`, `mt`, `la` | PP-OCRv6 |
| Non-Latin (macOS) | `ko` (`ko-KR`/`korean`), `ru`, `uk`, `th`, `ar`, `hi`, `mr`, `yue-Hans`, `yue-Hant` | Vision |

## PP-OCRv6 Setup

```bash
subpipecli setup-ocr [--tier small|medium] [--mirror hf|modelscope] [--out-dir <dir>] [--yes]
```

| Tier | Parameters | Disk (weights + ORT) | RAM / VRAM | Det / Rec | Hardware |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `small` (default) | ~7.7M | ~30–35 MB (+20–50 MB) | ~300–500 MB | 84.1% / 81.3% | Modern CPU (AVX2/ARM64) or GPU ≥ 1 GB |
| `medium` | ~34.5M | ~135–145 MB (+20–50 MB) | ~600 MB–1.2 GB | 86.2% / 83.2% | Discrete GPU ≥ 2 GB or 6+ core CPU |

Files (`det.onnx`, `rec.onnx`, `ppocrv6_dict.txt`, and `libonnxruntime.dylib` / `libonnxruntime.so` / `onnxruntime.dll`) are loaded from:
1. `SUBPIPECLI_OCR_DIR`
2. `${XDG_DATA_HOME:-~/.local/share}/subpipecli/ocr` (POSIX)
3. `%LOCALAPPDATA%\SubPipeCLI\ocr` (Windows)

> **ONNX Runtime Selection (GPU-First Recommended)**: `setup-ocr` automatically downloads model weights and extracts `ppocrv6_dict.txt` from `inference.yml`'s `character_dict`. When installing the ONNX Runtime shared library, **always prefer a GPU-accelerated build whenever a supported GPU is present—do not default to a CPU-only build**:
> - **Windows**: Prefer **DirectML** (`Microsoft.ML.OnnxRuntime.DirectML`, works on NVIDIA / AMD / Intel GPUs with no CUDA setup) or **CUDA** (NVIDIA GPUs with CUDA/cuDNN installed); fall back to CPU-only only when no GPU is available.
> - **Linux**: Prefer **CUDA** (`onnxruntime-linux-x64-gpu`) on NVIDIA GPUs with CUDA; fall back to CPU-only only when no GPU is available.
> - **macOS**: Apple Silicon (`arm64`) uses native Apple Vision by default (no PP-OCRv6 or ONNX Runtime needed); if explicitly running `--ocr ppocr` or on Intel Mac, prefer a **CoreML**-enabled ONNX Runtime build.

## Multimodal Proofreading

Configure API access via a `.env` file (see [`.env.example`](.env.example)) and pass `--llm-env <path>`:

```dotenv
# Required
SUBPIPECLI_API_PROVIDER=openai       # openai | gemini
SUBPIPECLI_API_KEY=your_api_key
SUBPIPECLI_API_MODEL=gpt-4o-mini

# Optional
SUBPIPECLI_API_BASE_URL=https://api.openai.com/v1
SUBPIPECLI_API_BATCH_SIZE=12         # 1..32
SUBPIPECLI_API_CONCURRENCY=2         # 1..16
SUBPIPECLI_API_SCOPE=all             # all | low_conf
SUBPIPECLI_API_TIMEOUT_SEC=60        # 5..600
```

- `openai`: `POST {BASE_URL}/chat/completions`
- `gemini`: `POST {BASE_URL}/models/{MODEL}:generateContent`
- Timestamps are read-only; failed batches retain local OCR output.
- Offline runs keep empty OCR cues as `[#N]` placeholders; with `--llm-env`, cues still empty after proofreading are omitted.

## Build

Requires C++20, FFmpeg (`libavformat`, `libavcodec`, `libavutil`), OpenCV 4 or 5 (`core`, `imgproc`, `imgcodecs`), `libcurl`, and `nlohmann_json`.

```bash
# CMake (Windows / Linux / macOS)
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel

# Make (macOS / Linux)
make
```

## License

[GNU Affero General Public License v3.0](LICENSE)
