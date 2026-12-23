<div align="center">

# MImage

**Fast by nature. Private by design. A native Windows photo manager.**

**English** · [简体中文](README.zh-CN.md) · [Español](README.es.md)

[![Platform](https://img.shields.io/badge/Platform-Windows%2010%2F11%20x64-0078D4?style=flat-square)](#system-requirements--dependencies)
[![Release](https://img.shields.io/github/v/release/Merrick-Charles/MImage?style=flat-square)](https://github.com/Merrick-Charles/MImage/releases)
[![License](https://img.shields.io/badge/License-GPL--3.0-blue.svg?style=flat-square)](LICENSE)

| Native C++20 / WinUI 3 | 300 MP / 8K ROI Viewer | 100% Offline Map & Geocoder | 3 GiB Process Isolation | Zero Telemetry · Non-Destructive |
| :---: | :---: | :---: | :---: | :---: |

</div>

---

## Table of Contents

- [Core Strengths](#core-strengths)
- [Step 1: Download & Install](#step-1-download--install)
- [Step 2: Import Photos & Daily Use](#step-2-import-photos--daily-use)
- [Step 3: Download and Import Offline Map Tiles (Optional)](#step-3-download-and-import-offline-map-tiles-optional)
- [Step 4: Enable Local AI Semantic Search (Optional)](#step-4-enable-local-ai-semantic-search-optional)
- [System Requirements & Dependencies](#system-requirements--dependencies)
- [Building & Packaging from Source](#building--packaging-from-source)
- [Data, Safety & Privacy](#data-safety--privacy)
- [Troubleshooting](#troubleshooting)
- [License](#license)

---

## Core Strengths

- **Native Performance Without Compromise**
  - Written in pure **C++20 and WinUI 3**—responsive from the first frame, with zero browser-shell overhead.
  - **SQLite FTS5** full-text search (filename, camera metadata, tags, location) paired with an **R-Tree** spatial index keeps large libraries and map queries instantaneous.
  - Virtualized timeline grouping and **GPU Composition** sidebar animations (collapsible to a sleek 48 px icon rail) stay fluid at scale.
  - Four-tier priority scheduler (preview / current viewport / nearby preload / background thumbnails) generates crisp `768 px` thumbnails and `2400 px` previews (**JPEG Q92**, `PipelineVersion = 9`).
  - Decodes up to **`300 MP / 32768 px` per side**: 8K and 50–64 MP photos load natively, while 100–300 MP images pair an `8K` base layer with on-demand ROI tiles as you zoom in.
- **100% Offline Maps Out of the Box**
  - Ships with a **`4.7 MB` built-in base map** (`default.mbtiles`) and **`16.3 MB` offline reverse geocoder** (`geocoder.db`) so you can browse photo footprints by city and district immediately—no internet required.
  - The HD map (`default.pmtiles`) is distributed separately and survives app upgrades. Step 3 also explains how to download a single city or region.
- **Process-Isolated Safety & Non-Destructive Library**
  - **`MImageDecodeWorker.exe`** isolates videos, RAWs, files `>= 100 MiB`, malformed headers, fake-extension files, and extreme dimensions (`> 16384 px` / `> 210 MP`) inside a **Windows Job Object (3 GiB memory cap, kill-on-close)** with timeouts—a corrupt file never takes down the UI.
  - Tiered removal confirmation (single-item flyout / multi-select dialog) and a **5-second Undo bar**; removing photos updates only the local index and **never deletes original files on disk**.
  - In-app downloads check the **SHA-256** of each part and the assembled map against the manifest and validate the header. For local imports, check the hashes in Step 3.
- **Uncompromising Privacy**
  - **Zero telemetry. Zero uploads.** WebView2 + MapLibre GL JS enforces a strict **CSP** blocking all external network traffic.
  - GitHub is contacted only when you explicitly click **Download HD Tiles**.
  - The optional local AI sidecar binds exclusively to `127.0.0.1`, authenticating with a per-launch random 32-byte `BCryptGenRandom` token passed solely via environment variable.
- **Broad Format Support & Self-Contained Deployment**
  - Supports **33 media formats**: 27 image formats (JPEG, PNG, HEIC/HEIF, AVIF, WebP, TIFF, BMP, GIF, and 14 RAW formats: `.dng` `.cr2` `.cr3` `.nef` `.arw` `.orf` `.rw2` `.pef` `.raf` `.3fr` `.mef` `.mrw` `.x3f` `.erf`) + 6 video formats for thumbnailing (`.mp4` `.mov` `.m4v` `.mkv` `.avi` `.wmv`).
  - Unpackaged self-contained build bundling Windows App SDK 2.1 and VC++ 14.3 CRT—ready to run with no admin rights or extra runtimes.

---

## Step 1: Download & Install

Choose **one** [MImage v1.1.0](https://github.com/Merrick-Charles/MImage/releases/tag/v1.1.0) download for Windows x64. The installer and portable build include the same app, fonts and base map.

| Download | Size | Which one should I use? |
| :--- | ---: | :--- |
| [`MImage-v1.1.0-win-x64-Setup.exe`](https://github.com/Merrick-Charles/MImage/releases/download/v1.1.0/MImage-v1.1.0-win-x64-Setup.exe) | 38.64 MiB | **Installer (recommended)** · Run the wizard. A desktop shortcut is optional. |
| [`MImage-v1.1.0-win-x64-Portable.zip`](https://github.com/Merrick-Charles/MImage/releases/download/v1.1.0/MImage-v1.1.0-win-x64-Portable.zip) | 53.22 MiB | **Portable** · Extract the entire ZIP and open `MImageNew.exe`. Keep the DLLs and subfolders together. |
| [`SHA256SUMS.txt`](https://github.com/Merrick-Charles/MImage/releases/download/v1.1.0/SHA256SUMS.txt) | 199 B | SHA-256 checksums for both downloads. |

### Verify your download with PowerShell

These files were refreshed under the same version number. In the download folder, run the command for your file. If the result differs from the value below it, download the file again before opening it.

```powershell
Get-FileHash -Algorithm SHA256 -LiteralPath .\MImage-v1.1.0-win-x64-Setup.exe | Select-Object -ExpandProperty Hash
# cd4dc1cb2bd9f1c2086244279aa34a8ff3013fe5afdfa42ce6cbb647d86784b6

Get-FileHash -Algorithm SHA256 -LiteralPath .\MImage-v1.1.0-win-x64-Portable.zip | Select-Object -ExpandProperty Hash
# 8c1ad2de8a35213ddb664ff2699c98b92426dc8355ba519893f00cf50c90ba02
```

---

## Step 2: Import Photos & Daily Use

**Interface language** · On first launch, MImage follows the Windows display language. It uses Simplified Chinese for Chinese and English for all other languages. Go to **Settings → Appearance → Language** (设置 → 外观 → 界面语言) and choose **Follow system**, **简体中文** or **English**. Changes take effect immediately and are saved locally. Select **Follow system** to match Windows again.

1. **Import your library**: Open **Settings → Library → Import Folder** → click **Choose Folder** and pick your photo directory.
2. **Track background tasks**: Click **Background Tasks** at bottom-left to view the four priority queues in real time or click **Pause Thumbnails** anytime.
3. **Customize the view**: Switch light/dark/system themes under **Settings → Appearance**, and choose square crop or original aspect ratio under **Thumbnail Display**.
4. **Explore offline locations**: Enable **Settings → Location Recognition → Identify locations**. Open **Map** to click **View All Photos** or pick a cluster and click **View City Photos**.
5. **Organize safely**: Removing items updates only the index; click the bottom Undo bar within 5 seconds to restore.

---

## Step 3: Download and Import Offline Map Tiles (Optional)

The bundled map shows world outlines and photo locations offline. For more detail, choose a download below. The basemap supplies roads, water and buildings. Photo locations come from GPS metadata.

| What you need | What to do |
| --- | --- |
| The MImage HD map (**China / CN**) | Open **Map → Download HD Tiles** |
| A manual download or installation on an offline PC | Download [part 1][part1] and [part 2][part2], then choose **Import Tiles** |
| **Other countries, Europe, USA, Japan, or any city** | Run **`FetchMapTiles.ps1`** in PowerShell (auto-fetches & installs from [Protomaps][downloads]) |

The [map-tiles-v1 release][release] covers China and parts of neighboring regions (73.4°–135.2° E, 18°–53.6° N, zoom 0–13). Detail may be unavailable outside these bounds. The archive is 3,292,325,542 bytes (about 3.07 GiB, shown as ~3.14 GB in the app). Allow **at least 7 GB free** on the system drive during download and assembly.

### Download in MImage

1. Open **Map** and click **Download HD Tiles** on the map card. MImage reads the [release manifest][manifest] and downloads both parts from GitHub using the Windows proxy settings.
2. Click **Pause/Cancel** to save progress and **Resume/Retry** to continue. Temporary files are kept in `%LOCALAPPDATA%\MImage\Map\Tiles\_download\`.
3. MImage checks the SHA-256 of each part and the finished archive against the manifest, checks the header, removes temporary files and refreshes the map. Zoom in on a city within the coverage area to check street detail. You can now use the map offline.

### Download in a browser and import locally

1. Download both parts from **Assets** on the [GitHub release page][release] or use the file links below. Keep the original names in one folder. No extraction is needed. For an offline PC, copy both files to that machine.
2. Open PowerShell in that folder and run `Get-FileHash -Algorithm SHA256 -Path .\default.pmtiles.part1, .\default.pmtiles.part2`. Compare each hash with the table. **Local import checks the header but does not compare hashes against the release manifest.** The first part alone may pass the header check.
3. Choose **Map → Import Tiles**, hold **Ctrl** to select both parts together and click **Open**. MImage orders and joins the parts and refreshes the map. If you already have a complete `.pmtiles` or `.mbtiles` archive, select just that file. Never select multiple independent maps together.

| File | Bytes | SHA-256 |
| --- | ---: | --- |
| [`default.pmtiles.part1`][part1] | 1,717,986,918 | `6918615bf1c3c6713839b42176b4dd24dd0d368a918316d25ac84d2192456db7` |
| [`default.pmtiles.part2`][part2] | 1,574,338,624 | `5e034f03323448c4c1e183d87755abf188588f1d637a7771540d9c9a77c35938` |
| Merged `default.pmtiles` | 3,292,325,542 | `753c2af82780bfe9046f669172e726546bc7f6cde9fec65c0c6b52a2ef70d5f0` |

To merge manually, open **Command Prompt (CMD)** in the folder containing the parts. Make sure the output filename is unused, then run the following commands. Compare the resulting SHA-256 with the table and import only `default.pmtiles`.

```bat
copy /-Y /B default.pmtiles.part1+default.pmtiles.part2 default.pmtiles
certutil -hashfile default.pmtiles SHA256
```

### Download and check both parts with PowerShell

Run this on Windows with `curl.exe` available. Files go to `%USERPROFILE%\MImage-Map-v1`. Run it again to resume an interrupted transfer. After two `OK` lines, follow step 3 above. If you see `SHA-256 mismatch`, move the affected file out of the folder and rerun the commands.

```powershell
$base = 'https://github.com/Merrick-Charles/MImage/releases/download/map-tiles-v1'
$dir = Join-Path $HOME 'MImage-Map-v1'
New-Item -ItemType Directory -Force -Path $dir -ErrorAction Stop | Out-Null
$json = curl.exe -fsSL --retry 3 "$base/manifest.json"
if ($LASTEXITCODE -ne 0) { throw 'Manifest download failed' }
$manifest = ($json -join "`n") | ConvertFrom-Json -ErrorAction Stop
foreach ($n in 1, 2) {
    $name = "default.pmtiles.part$n"
    $file = Join-Path $dir $name
    $part = @($manifest.parts | Where-Object { $_.name -eq $name })
    if ($part.Count -ne 1 -or $part[0].sha256 -notmatch '^[a-f0-9]{64}$') {
        throw "Invalid manifest entry: $name"
    }
    if (!(Test-Path -LiteralPath $file) -or (Get-Item -LiteralPath $file).Length -lt $part[0].size) {
        curl.exe -fL --retry 3 -C - -o $file "$base/$name"
        if ($LASTEXITCODE -ne 0) { throw "Download failed: $name" }
    }
    if ((Get-FileHash -LiteralPath $file -Algorithm SHA256 -ErrorAction Stop).Hash -ne $part[0].sha256) {
        throw "SHA-256 mismatch: $file"
    }
    Write-Output "OK $file"
}
```

### Extract tiles for other regions (Europe, Japan, USA, or any city)

#### Option 1: One-Command PowerShell Fetcher (Recommended)

Use [tools/FetchMapTiles.ps1](tools/FetchMapTiles.ps1) to automatically download the official `pmtiles.exe`, resolve the latest Protomaps daily build, extract your chosen region via HTTP Range requests, validate the header, and install it directly into `%LOCALAPPDATA%\MImage\Map\Tiles\default.pmtiles`:

```powershell
# Interactive menu (cn, japan, korea, taiwan, hkmo, singapore, usa, canada, uk, europe, australia, world-low, custom)
irm https://raw.githubusercontent.com/Merrick-Charles/MImage/main/tools/FetchMapTiles.ps1 | iex
```

Or run the script directly with parameters:

```powershell
# Download and install Europe (default maxzoom=12; add -MaxZoom 13 for finer street detail)
.\tools\FetchMapTiles.ps1 -Region europe

# Download and install Japan, UK, USA, etc.
.\tools\FetchMapTiles.ps1 -Region japan

# Save to current folder without replacing your active MImage tiles
.\tools\FetchMapTiles.ps1 -Region europe -NoInstall

# Extract a custom bounding box (pick coordinates at https://bboxfinder.com/)
.\tools\FetchMapTiles.ps1 -BBox "138.9,35.2,140.4,36.1" -MaxZoom 15
```

Reopen or refresh the **Map** tab in MImage after completion.

#### Option 2: Manual extraction with `pmtiles.exe`

This example downloads the area around Shenzhen from a remote archive without fetching the full world map.

1. Get the Windows x64 build from [go-pmtiles releases][pmtiles-cli], unpack it and open PowerShell in the folder containing `pmtiles.exe`.
2. Copy the direct HTTPS link to a recent `.pmtiles` file from [Protomaps daily builds][builds]. Paste it when prompted below. Older builds expire, so use a newer link if you get a 404.
3. The [extract command][extract] takes `--bbox` in **west longitude, south latitude, east longitude, north latitude** order, in decimal degrees. Use negative values for west and south. `--maxzoom=13` limits detail. Larger areas and higher zoom levels generally need more data.

```powershell
& {
    $source = Read-Host 'Protomaps HTTPS URL (.pmtiles)'
    .\pmtiles.exe extract $source .\shenzhen.pmtiles '--bbox=113.75,22.40,114.65,22.90' --maxzoom=13
    if ($LASTEXITCODE -ne 0) { throw 'Extraction failed' }
    .\pmtiles.exe verify .\shenzhen.pmtiles
    if ($LASTEXITCODE -ne 0) { throw 'Invalid PMTiles archive' }
    .\pmtiles.exe show .\shenzhen.pmtiles
}
```

Check the bounds and zoom levels in the `show` output, then select `shenzhen.pmtiles` under **Map → Import Tiles**. To cover the same rectangle as the MImage release, use `'--bbox=73.4,18,135.2,53.6'` with a different output name. Builds from different dates will have different contents and hashes.

Use sources that permit offline downloads and retain the data attribution. The [OpenStreetMap tile policy][osm] prohibits bulk downloads from `tile.openstreetmap.org`.

### Switch maps and troubleshoot

- **Missing download or import buttons** — The card hides when MImage finds a PMTiles archive. If you dismissed it, reopen **Map**. To replace an existing map, close MImage and move the old `.pmtiles` outside the tile folder as a backup, then reopen **Map**.
- **Restore the built-in map** — Local import replaces `default.pmtiles` or `default.mbtiles` of the same format in `%LOCALAPPDATA%\MImage\Map\Tiles\`. PMTiles takes precedence over MBTiles. Within each format, the user folder takes precedence over `Map\Tiles\` in the application folder. Close MImage, move custom archives out of the user folder and restart to use the bundled map.
- **Blank map after import** — Check the file and navigate to a location within its bounds. Regional archives only cover the extracted area. Independent maps do not combine automatically. Keep your original files until you have confirmed the map works.

[release]: https://github.com/Merrick-Charles/MImage/releases/tag/map-tiles-v1
[manifest]: https://github.com/Merrick-Charles/MImage/releases/download/map-tiles-v1/manifest.json
[part1]: https://github.com/Merrick-Charles/MImage/releases/download/map-tiles-v1/default.pmtiles.part1
[part2]: https://github.com/Merrick-Charles/MImage/releases/download/map-tiles-v1/default.pmtiles.part2
[pmtiles-cli]: https://github.com/protomaps/go-pmtiles/releases/latest
[builds]: https://maps.protomaps.com/builds/
[extract]: https://docs.protomaps.com/pmtiles/cli#extract
[downloads]: https://docs.protomaps.com/basemaps/downloads
[osm]: https://operations.osmfoundation.org/policies/tiles/

---

## Step 4: Enable Local AI Semantic Search (Optional)

Release packages do not bundle Python or AI model weights; gallery browsing, previews, albums, EXIF search, and offline maps work completely without AI. To enable text-to-image and visual similarity search, deploy `ai_service/` locally.

### 1. Directory Layout
Place `ai_service/` beside `MImageNew.exe` (or in a parent directory) along with `.venv-ai` and `models/`:

```text
MImage/
├─ MImageNew.exe
├─ ai_service/
│  ├─ server.py
│  ├─ engine.py
│  ├─ requirements.txt
│  └─ assets/
│     ├─ image-projection-weight.npy     (required for DINOv3)
│     └─ image-projection-bias.npy       (required for DINOv3)
├─ .venv-ai/
│  └─ Scripts/python.exe
└─ models/                               (at least one model)
   ├─ chinese-clip-vit-base-patch16/
   ├─ facebook-dinov3-vitb16/
   ├─ potion-multilingual-128M/
   └─ bge-reranker-base/
```

### 2. Supported Models (Exact Folder Names)

| Local Folder Name | Hugging Face Repo | Purpose | Access |
| :--- | :--- | :--- | :--- |
| `chinese-clip-vit-base-patch16` | [`OFA-Sys/chinese-clip-vit-base-patch16`](https://huggingface.co/OFA-Sys/chinese-clip-vit-base-patch16) | Text-to-image & hybrid semantic search (recommended start) | Public |
| `facebook-dinov3-vitb16` | [`facebook/dinov3-vitb16-pretrain-lvd1689m`](https://huggingface.co/facebook/dinov3-vitb16-pretrain-lvd1689m) | Visual similarity search | Accept license on HF |
| `potion-multilingual-128M` | [`minishlab/potion-multilingual-128M`](https://huggingface.co/minishlab/potion-multilingual-128M) | Lightweight 101-language metadata embeddings | Public |
| `bge-reranker-base` | [`BAAI/bge-reranker-base`](https://huggingface.co/BAAI/bge-reranker-base) | Optional second-stage reranker (unloads after 300 s idle) | Public |

### 3. Setup & Download Commands (PowerShell)

```powershell
# Open PowerShell in the MImage folder that contains ai_service.
# 1. Create a Python 3.12 virtual environment
py -3.12 -m venv .venv-ai
& .\.venv-ai\Scripts\python.exe -m pip install --upgrade pip

# 2. Install PyTorch (choose GPU or CPU)
# NVIDIA GPU (CUDA 12.8):
& .\.venv-ai\Scripts\pip.exe install torch==2.8.0 torchvision==0.23.0 --index-url https://download.pytorch.org/whl/cu128
# CPU-only:
# & .\.venv-ai\Scripts\pip.exe install torch torchvision --index-url https://download.pytorch.org/whl/cpu

# 3. Install service dependencies and Hugging Face CLI
& .\.venv-ai\Scripts\pip.exe install -r .\ai_service\requirements.txt huggingface_hub

# 4. Download models
& .\.venv-ai\Scripts\huggingface-cli.exe download OFA-Sys/chinese-clip-vit-base-patch16 --local-dir .\models\chinese-clip-vit-base-patch16
& .\.venv-ai\Scripts\huggingface-cli.exe download minishlab/potion-multilingual-128M --local-dir .\models\potion-multilingual-128M
& .\.venv-ai\Scripts\huggingface-cli.exe download BAAI/bge-reranker-base --local-dir .\models\bge-reranker-base

# DINOv3 (accept license on Hugging Face first)
& .\.venv-ai\Scripts\huggingface-cli.exe login
& .\.venv-ai\Scripts\huggingface-cli.exe download facebook/dinov3-vitb16-pretrain-lvd1689m --local-dir .\models\facebook-dinov3-vitb16
```

### 4. Launch & Sync
- **Recommended (Managed)**: Open **Settings → AI Search** → pick compute device (`Auto` or `CPU`) → click **Start & Connect** → click **Sync Library Index** → optionally toggle **Auto-connect on launch**.
- **Advanced (Manual)**:
  ```powershell
  $env:AI_SERVICE_TOKEN = & .\.venv-ai\Scripts\python.exe -c "import secrets; print(secrets.token_urlsafe(32))"
  Write-Host "Token: $env:AI_SERVICE_TOKEN"

  & .\.venv-ai\Scripts\python.exe -m ai_service.server `
    --catalog-id "my-catalog" `
    --sidecar "$env:LOCALAPPDATA\MImage\ai\my-catalog\index.db" `
    --clip-model-dir .\models\chinese-clip-vit-base-patch16 `
    --potion-model-dir .\models\potion-multilingual-128M `
    --bge-model-dir .\models\bge-reranker-base `
    --model-dir .\models\facebook-dinov3-vitb16 `
    --projection-dir .\ai_service\assets `
    --device auto --port 38780
  ```
  Omit flags for models you did not download, then enter the port and token under **Manual connection (advanced)**.

---

## System Requirements & Dependencies

- **OS**: Windows 10 (1809 / Build 17763+) or Windows 11 x64; Microsoft Edge WebView2 Runtime for map view (pre-installed on Windows 11; [Evergreen Runtime](https://go.microsoft.com/fwlink/p/?LinkId=2124703)).
- **Disk**: ~`100 MB` (app) · `7 GB` free for the HD map download (`3.07 GiB` installed) · `1.5–13 GB` for optional AI models.
- **Developer Dependencies**:
  - C++ ([`vcpkg.json`](vcpkg.json)): `sqlite3[rtree,fts5]`, `libraw`, `libheif`, `nlohmann-json`
  - NuGet ([`MImageNew/packages.config`](MImageNew/packages.config)): `Microsoft.WindowsAppSDK 2.1.3`, `Microsoft.Windows.CppWinRT`, `Microsoft.Web.WebView2`, `Microsoft.Windows.ImplementationLibrary`
  - Toolchain: Visual Studio 2022 (Desktop development with C++ + WinUI 3 / Windows SDK), [Inno Setup 6](https://jrsoftware.org/isinfo.php)
  - Optional AI ([`ai_service/requirements.txt`](ai_service/requirements.txt)): Python 3.12, `fastapi`, `uvicorn`, `faiss-cpu`, `model2vec`, `transformers`, `Pillow`, `numpy`, `torch`/`torchvision`

---

## Building & Packaging from Source

Install Git, MSVC v143, the Windows SDK and the C++ WinUI tools. Open Developer PowerShell for VS 2022 in the repository root.

Use the standalone Git checkout of vcpkg shown below. These commands set up the same revision as CI and enable MSBuild integration for your Windows account. Choose an unused folder for `..\vcpkg`. Skip setup only if this standalone revision is already integrated. The copy bundled with Visual Studio requires a registry baseline that this project does not specify.

```powershell
git clone https://github.com/microsoft/vcpkg.git ..\vcpkg
git -C ..\vcpkg checkout eae1680538b86f962455c27abca2aad0dc304a4d
..\vcpkg\bootstrap-vcpkg.bat -disableMetrics
..\vcpkg\vcpkg.exe integrate install

msbuild MImageNew.sln -restore -p:RestorePackagesConfig=true -p:VcpkgAutoBootstrap=false -p:Configuration=Release -p:Platform=x64 -m -v:minimal
```

MSBuild restores the NuGet packages from `MImageNew/packages.config` into `packages/`. The decode worker builds first and restores `MImageNew/vcpkg.json` for both projects. If `wil/cppwinrt_helpers.h` is missing, check the NuGet restore output. If `libraw` or `libheif` is missing, check vcpkg integration.

Optional packaging after a successful build. Inno Setup 6 is required for the installer. Splitting map tiles also requires a local `MImageNew/Map/Tiles/default.pmtiles`.

```powershell
# Build self-contained Setup.exe + Portable.zip + SHA256SUMS.txt
.\tools\PackageRelease.ps1 -Version "1.1.0" -GitHubRepo "Merrick-Charles/MImage"

# Split local default.pmtiles into <2 GiB parts + manifest.json
.\tools\PackageMapTiles.ps1 -GitHubRepo "Merrick-Charles/MImage" -ReleaseTag "map-tiles-v1"
```

---

## Data, Safety & Privacy

- All local data resides under **`%LOCALAPPDATA%\MImage\`**: `mimage.db`, `thumbnails\`, `previews\`, `settings.ini`, `diagnostics_*.log`, `Map\Tiles\default.pmtiles`, and `ai\`.
- **Zero telemetry and zero uploads**: WebView2 enforces a strict CSP blocking all external requests; GitHub is contacted only when you click **Download HD Tiles**.
- **Process boundaries**: Both `MImageDecodeWorker.exe` and the optional AI sidecar are bound to Windows Job Objects and terminate cleanly when MImage exits.

---

## Troubleshooting

- **Blank map or WebView2 error**: Install [Microsoft Edge WebView2 Evergreen Runtime](https://go.microsoft.com/fwlink/p/?LinkId=2124703).
- **Slow or interrupted HD map download**: Click **Pause/Cancel** and **Resume/Retry**, or download both parts externally and use **Import Tiles**.
- **AI environment not found**: Verify `ai_service\server.py` and `.venv-ai\Scripts\python.exe` exist next to `MImageNew.exe` (or in a parent folder).
- **Model weights not found**: Confirm folder names inside `models\` match the table above and contain `model.safetensors` or `pytorch_model.bin`.
- **Metrics & logs**: Open **Settings → Diagnostics** to refresh live metrics, inspect details, copy, or open log files.

---

## License

**[GNU General Public License v3.0 (GPL-3.0)](LICENSE)** · Third-party software and map data attributions in **[THIRD-PARTY-NOTICES.txt](THIRD-PARTY-NOTICES.txt)**.
