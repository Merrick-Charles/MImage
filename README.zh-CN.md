<div align="center">

# MImage

**极速、离线、安全、私密——为 Windows 而生的原生照片管理器**

[English](README.md) · **简体中文** · [Español](README.es.md)

[![Platform](https://img.shields.io/badge/Platform-Windows%2010%2F11%20x64-0078D4?style=flat-square)](#系统要求与依赖)
[![Release](https://img.shields.io/github/v/release/Merrick-Charles/MImage?style=flat-square)](https://github.com/Merrick-Charles/MImage/releases)
[![License](https://img.shields.io/badge/License-GPL--3.0-blue.svg?style=flat-square)](LICENSE)

</div>

---

## 目录

- [核心优势](#核心优势)
- [步骤 1：下载与安装](#步骤-1下载与安装)
- [步骤 2：导入照片与日常使用](#步骤-2导入照片与日常使用)
- [步骤 3：下载和导入离线地图瓦片（可选）](#步骤-3下载和导入离线地图瓦片可选)
- [步骤 4：启用本地 AI 语义搜索（可选）](#步骤-4启用本地-ai-语义搜索可选)
- [系统要求与依赖](#系统要求与依赖)
- [从源码构建与打包](#从源码构建与打包)
- [数据目录、安全与隐私](#数据目录安全与隐私)
- [常见问题与排障](#常见问题与排障)
- [开源协议](#开源协议)

---

## 核心优势

- **原生性能，一触即达**
  - 纯原生 **C++20 + WinUI 3** 构建，轻盈跟手，告别浏览器外壳的沉重与内存焦虑。
  - **SQLite FTS5** 全文索引（文件名、拍摄参数、相机型号、标签、地点）叠加 **R-Tree** 空间索引，万张图库检索与地图范围筛选瞬间响应。
  - 虚拟化时间轴搭配 **GPU Composition** 流畅侧栏动画，可一键收起为 48px 紧凑图标栏。
  - 四级优先级任务队列（当前预览 / 当前视口 / 附近预加载 / 后台缩略图）默契协同，默认生成 `768px` 清晰缩略图与 `2400px` 极速预览（**JPEG Q92**，`PipelineVersion = 9`）。
  - 解码上限高达 **`300 MP / 单边 32768px`**：8K 与 50–64MP 原生直出；100–300MP 超大图采用 `8K` 基础层并按需叠加局部 ROI 瓦片，放大亦纤毫毕现。
- **离线地图，开箱即行**
  - 内置 `4.7 MB` 基础底图（`default.mbtiles`）与 `16.3 MB` 离线反向地理编码库（`geocoder.db`），无需联网即可按城市与区县重温每一段拍摄足迹。
  - 高清地图包（`default.pmtiles`）独立发布，升级程序无需重新下载。也可以按城市或区域提取离线瓦片，详见步骤 3。
- **进程隔离，稳如磐石**
  - 独立解码进程 **`MImageDecodeWorker.exe`** 自动接管视频、RAW、`>= 100 MiB` 大文件、伪装后缀损坏文件及异常尺寸头（`> 16384px` / `> 210 MP`），由 **Windows Job Object（3 GiB 内存硬上限 + 随主进程销毁）** 与超时机制层层守护，坏图绝不拖垮主界面。
  - 移除照片采用分级确认（单项弹层 / 多选对话框）与 **5 秒撤销栏**，仅更新本地索引，**永不触碰磁盘原图**。
  - 应用内下载会对照清单校验分片和完整文件的 **SHA-256**，并检查文件头。本地导入的分片请按步骤 3 自行核对。
- **纯粹隐私，边界清晰**
  - **零遥测、零上传。** WebView2 + MapLibre GL JS 强制执行严格 **CSP**，彻底封堵外部网络请求。
  - 唯有你主动点击 **「一键下载高清瓦片」** 时，应用才会连接 GitHub。
  - 可选本地 AI 服务仅绑定 `127.0.0.1`，每次启动由 `BCryptGenRandom` 生成随机 32 字节令牌，且仅经子进程环境变量传递。
- **广格式兼容，零依赖部署**
  - 兼容 **33 种媒体格式**：27 种图片（JPEG、PNG、HEIC/HEIF、AVIF、WebP、TIFF、BMP、GIF 及 14 种 RAW：`.dng` `.cr2` `.cr3` `.nef` `.arw` `.orf` `.rw2` `.pef` `.raf` `.3fr` `.mef` `.mrw` `.x3f` `.erf`）+ 6 种视频缩略图（`.mp4` `.mov` `.m4v` `.mkv` `.avi` `.wmv`）。
  - 自包含非打包部署，内置 Windows App SDK 2.1 与 VC++ 14.3 CRT，下载即用。

---

## 步骤 1：下载与安装

在 Windows x64 上使用 [MImage v1.1.0](https://github.com/Merrick-Charles/MImage/releases/tag/v1.1.0)，安装版和便携版任选其一。两者都包含思源黑体和基础地图。

| 下载 | 大小 | 如何选择 |
| :--- | ---: | :--- |
| [`MImage-v1.1.0-win-x64-Setup.exe`](https://github.com/Merrick-Charles/MImage/releases/download/v1.1.0/MImage-v1.1.0-win-x64-Setup.exe) | 38.64 MiB | **安装版（推荐）** · 双击运行安装向导，可选择创建桌面快捷方式。 |
| [`MImage-v1.1.0-win-x64-Portable.zip`](https://github.com/Merrick-Charles/MImage/releases/download/v1.1.0/MImage-v1.1.0-win-x64-Portable.zip) | 53.22 MiB | **便携版** · 完整解压 ZIP，保留所有 DLL 和子文件夹，双击 `MImageNew.exe`。 |
| [`SHA256SUMS.txt`](https://github.com/Merrick-Charles/MImage/releases/download/v1.1.0/SHA256SUMS.txt) | 199 B | 安装版和便携版的 SHA-256 校验清单。 |

### 使用 PowerShell 校验下载文件

本次更新沿用原版本号和文件名。在下载目录打开 PowerShell，运行对应文件的命令。结果应与下方注释中的值一致，字母大小写不限。若不一致，请先重新下载，再校验。

```powershell
Get-FileHash -Algorithm SHA256 -LiteralPath .\MImage-v1.1.0-win-x64-Setup.exe | Select-Object -ExpandProperty Hash
# cd4dc1cb2bd9f1c2086244279aa34a8ff3013fe5afdfa42ce6cbb647d86784b6

Get-FileHash -Algorithm SHA256 -LiteralPath .\MImage-v1.1.0-win-x64-Portable.zip | Select-Object -ExpandProperty Hash
# 8c1ad2de8a35213ddb664ff2699c98b92426dc8355ba519893f00cf50c90ba02
```

---

## 步骤 2：导入照片与日常使用

**界面语言** · 首次启动时，MImage 跟随 Windows 显示语言。中文系统使用简体中文，其他语言使用英文。打开 **设置 → 外观 → 界面语言**（Settings → Appearance → Language），可选 **跟随系统**、**简体中文** 或 **English**。切换后立即生效，选择会保存在本机。重新选择 **跟随系统** 即可恢复自动匹配。

1. **导入图库**：进入左侧 **「设置 → 图库 → 导入文件夹照片 → 选择文件夹」**，选中存放照片的目录。
2. **掌控后台任务**：点击左下角 **「后台任务」**，实时查看「图片预览 / 当前区域缩略图 / 附近照片预加载 / 后台生成缩略图」四级队列状态，随时可点 **「暂停生成缩略图」**。
3. **定制观感**：在 **「设置 → 外观」** 切换主题（跟随系统/浅色/深色）；在 **「设置 → 缩略图显示」** 选择「统一正方形裁切」或「保持原图比例」。
4. **漫游离线足迹**：在 **「设置 → 照片地点识别」** 开启 **「自动解析拍摄地点」**。切换到左侧 **「地图」**，点击 **「查看全部照片」** 或选中聚合点后点击 **「查看城市照片」**。
5. **安心整理**：从图库移除照片仅修改索引，不触碰原文件；误操作可在 5 秒内通过底部撤销栏一键恢复。

---

## 步骤 3：下载和导入离线地图瓦片（可选）

内置底图可以离线查看全球轮廓和照片分布。想看更细的道路、水系和建筑，可按需要选择下列方式。地图文件只影响底图，照片位置来自照片中的 GPS 信息。

| 你的需求 | 操作 |
| --- | --- |
| 使用项目发布的高清地图（**仅中国 CN 地区**） | 打开 **地图 → 一键下载高清瓦片** |
| 应用内下载慢，或要给离线电脑安装 | 下载 [分片 1][part1] 和 [分片 2][part2]，再点 **本地导入** |
| **欧洲、日本、美国等其他国家或任意城市** | 在 PowerShell 运行 **`FetchMapTiles.ps1`** 一键按区域拉取并安装（基于 [Protomaps][downloads]） |

[项目地图包 map-tiles-v1][release] 的范围为东经 73.4°–135.2°、北纬 18°–53.6°，缩放级别为 0–13。它覆盖中国及周边部分地区，范围外可能没有底图细节。完整文件约 3.07 GiB（3,292,325,542 字节，应用内标为约 3.14 GB）。下载和合并时请在系统盘预留 **至少 7 GB**。

### 在应用内下载

1. 打开 **地图**，点击提示卡上的 **一键下载高清瓦片**。应用会读取 [发布清单][manifest]，使用 Windows 的代理设置从 GitHub 下载两个分片。
2. 点击 **暂停/取消** 可保留下载进度。点击 **继续/重试下载** 即可续传。暂存目录为 `%LOCALAPPDATA%\MImage\Map\Tiles\_download\`。
3. 应用按清单核对每个分片和完整文件的 SHA-256，检查文件头，成功后清理暂存文件并刷新地图。放大到覆盖范围内的城市即可检查道路细节，之后可离线使用。

### 用浏览器下载并本地导入

1. 在 [GitHub 发布页][release] 的 **Assets** 中下载下表两个分片，或直接点击文件名。保留原名，放进同一个文件夹，无需解压。离线安装时把两个文件一起复制到目标电脑。
2. 在分片所在文件夹打开 PowerShell，运行 `Get-FileHash -Algorithm SHA256 -Path .\default.pmtiles.part1, .\default.pmtiles.part2`，逐项对照下表。**本地导入会检查文件头，但不会对照发布清单核验 SHA-256。** 只选第一个分片也可能通过文件头检查。
3. 打开 **地图 → 本地导入**，按住 **Ctrl** 同时选中两个分片，再点 **打开**。应用会自动排序、合并并刷新地图。已有完整的 `.pmtiles` 或 `.mbtiles` 文件时，只选这一个文件。不要混选多个独立地图包。

| 文件 | 字节数 | SHA-256 |
| --- | ---: | --- |
| [`default.pmtiles.part1`][part1] | 1,717,986,918 | `6918615bf1c3c6713839b42176b4dd24dd0d368a918316d25ac84d2192456db7` |
| [`default.pmtiles.part2`][part2] | 1,574,338,624 | `5e034f03323448c4c1e183d87755abf188588f1d637a7771540d9c9a77c35938` |
| 合并后 `default.pmtiles` | 3,292,325,542 | `753c2af82780bfe9046f669172e726546bc7f6cde9fec65c0c6b52a2ef70d5f0` |

如需手动合并，在分片目录打开 **命令提示符（CMD）**，确认目录中没有同名输出文件，再执行下方命令。核对合并文件的 SHA-256 后，单独导入 `default.pmtiles` 即可。

```bat
copy /-Y /B default.pmtiles.part1+default.pmtiles.part2 default.pmtiles
certutil -hashfile default.pmtiles SHA256
```

### 用 PowerShell 从 GitHub 拉取并核验分片

在装有 `curl.exe` 的 Windows 电脑上运行以下命令。文件保存到 `%USERPROFILE%\MImage-Map-v1`，中断后可重新运行。看到两行 `OK` 后，按上节第 3 步导入。若提示 `SHA-256 mismatch`，移走报错的分片，再运行一次。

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

### 拉取其他地区地图瓦片（欧洲、日本、美国或任意城市）

#### 方式 1：PowerShell 一键拉取并安装（推荐）

使用仓库自带的 [tools/FetchMapTiles.ps1](tools/FetchMapTiles.ps1)，会自动下载官方 `pmtiles.exe`、获取 Protomaps 最新每日构建、按选定区域裁切拉取、校验文件头并安全替换安装到 `%LOCALAPPDATA%\MImage\Map\Tiles\default.pmtiles`：

```powershell
# 交互式菜单（内置 cn / japan / korea / taiwan / hkmo / singapore / usa / canada / uk / europe / australia / world-low 及自定义范围）
irm https://raw.githubusercontent.com/Merrick-Charles/MImage/main/tools/FetchMapTiles.ps1 | iex
```

也可以直接带参数运行本地脚本：

```powershell
# 下载并安装欧洲地图（默认 maxzoom=12；需要更细街道可加 -MaxZoom 13）
.\tools\FetchMapTiles.ps1 -Region europe

# 下载并安装日本、英国、美国等预设地区
.\tools\FetchMapTiles.ps1 -Region japan

# 仅导出到当前目录（europe.pmtiles），不覆盖现有中国地图
.\tools\FetchMapTiles.ps1 -Region europe -NoInstall

# 自定义经纬度范围（可在 https://bboxfinder.com/ 框选）
.\tools\FetchMapTiles.ps1 -BBox "138.9,35.2,140.4,36.1" -MaxZoom 15
```

完成后重新打开 MImage 的 **「地图」** 页即可生效。

#### 方式 2：手动使用 `pmtiles.exe` 提取

以深圳及周边为例，直接从在线 PMTiles 归档提取所需范围，无需下载完整世界地图。

1. 从 [go-pmtiles 发布页][pmtiles-cli] 下载 Windows x64 版本并解压，在 `pmtiles.exe` 所在目录打开 PowerShell。
2. 打开 [Protomaps 每日构建][builds]，复制近期版本的 `.pmtiles` 文件直链。运行下方命令，按提示粘贴 HTTPS 直链。旧构建可能过期，遇到 404 时换用新链接。
3. [提取参数][extract] `--bbox` 按 **最小经度、最小纬度、最大经度、最大纬度** 排列，单位为十进制度，西经和南纬用负数。`--maxzoom=13` 控制最高缩放级别。范围越大、级别越高，下载量通常越大。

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

检查 `show` 输出的范围和缩放级别，再用 **地图 → 本地导入** 选择 `shenzhen.pmtiles`。要提取与项目包相同的矩形范围，可将参数改为 `'--bbox=73.4,18,135.2,53.6'` 并更换输出文件名。不同日期的构建内容和校验值会变化。

请使用允许离线下载的数据源，保留地图数据署名。根据 [OpenStreetMap 瓦片使用政策][osm]，请勿从 `tile.openstreetmap.org` 批量抓取离线瓦片。

### 更换地图与排查问题

- **找不到下载或导入按钮**　检测到 PMTiles 后提示卡会隐藏。若只是暂时隐藏了提示，重新进入地图页。若已有地图，退出应用，将旧 `.pmtiles` 文件移到瓦片目录外备份，再打开地图页。
- **换回内置底图**　用户目录为 `%LOCALAPPDATA%\MImage\Map\Tiles\`。本地导入会替换同格式的 `default.pmtiles` 或 `default.mbtiles`。应用优先使用 PMTiles，同格式下先查用户目录，再查程序目录的 `Map\Tiles\`。退出应用，将用户目录中的自定义地图移出再启动，即可使用随程序提供的底图。
- **导入后地图空白**　先定位到下载范围内，检查文件是否完整。局部地图只包含指定区域，多个独立地图包不会自动拼接。保留原文件，确认新地图能显示后再清理自行下载的分片。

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

## 步骤 4：启用本地 AI 语义搜索（可选）

发行包不含 Python 与模型权重；不配置 AI 可完整畅享图库、预览、相册、EXIF 检索与离线地图。如需开启**以文搜图**或**以图搜图**，按以下步骤部署 `ai_service/`。

### 1. 目录结构
将仓库中的 `ai_service/` 放到 `MImageNew.exe` 同级（或上级）目录，并按如下结构放置 `.venv-ai` 与 `models/`：

```text
MImage/
├─ MImageNew.exe
├─ ai_service/
│  ├─ server.py
│  ├─ engine.py
│  ├─ requirements.txt
│  └─ assets/
│     ├─ image-projection-weight.npy     (DINOv3 必需)
│     └─ image-projection-bias.npy       (DINOv3 必需)
├─ .venv-ai/
│  └─ Scripts/python.exe
└─ models/                               (至少放入以下任意一个)
   ├─ chinese-clip-vit-base-patch16/
   ├─ facebook-dinov3-vitb16/
   ├─ potion-multilingual-128M/
   └─ bge-reranker-base/
```

### 2. 模型清单（目录名须完全一致）

| 本地目录名 | Hugging Face 仓库 | 用途 | 权限 |
| :--- | :--- | :--- | :--- |
| `chinese-clip-vit-base-patch16` | [`OFA-Sys/chinese-clip-vit-base-patch16`](https://huggingface.co/OFA-Sys/chinese-clip-vit-base-patch16) | 中英文文搜图与混合检索（推荐首选） | 公开 |
| `facebook-dinov3-vitb16` | [`facebook/dinov3-vitb16-pretrain-lvd1689m`](https://huggingface.co/facebook/dinov3-vitb16-pretrain-lvd1689m) | 视觉相似以图搜图 | 需在 HF 同意协议 |
| `potion-multilingual-128M` | [`minishlab/potion-multilingual-128M`](https://huggingface.co/minishlab/potion-multilingual-128M) | 轻量 101 语种元数据语义匹配 | 公开 |
| `bge-reranker-base` | [`BAAI/bge-reranker-base`](https://huggingface.co/BAAI/bge-reranker-base) | 搜索结果二次精排（空闲 300s 卸载） | 公开 |

### 3. 安装环境与下载模型（PowerShell）

```powershell
# 在包含 ai_service 的 MImage 目录中打开 PowerShell。
# 1. 创建 Python 3.12 虚拟环境
py -3.12 -m venv .venv-ai
& .\.venv-ai\Scripts\python.exe -m pip install --upgrade pip

# 2. 安装 PyTorch（二选一）
# GPU (NVIDIA CUDA 12.8):
& .\.venv-ai\Scripts\pip.exe install torch==2.8.0 torchvision==0.23.0 --index-url https://download.pytorch.org/whl/cu128
# 或纯 CPU:
# & .\.venv-ai\Scripts\pip.exe install torch torchvision --index-url https://download.pytorch.org/whl/cpu

# 3. 安装服务依赖与下载工具
& .\.venv-ai\Scripts\pip.exe install -r .\ai_service\requirements.txt huggingface_hub

# 4. 下载模型（国内可选镜像：取消下行注释）
# $env:HF_ENDPOINT = "https://hf-mirror.com"

& .\.venv-ai\Scripts\huggingface-cli.exe download OFA-Sys/chinese-clip-vit-base-patch16 --local-dir .\models\chinese-clip-vit-base-patch16
& .\.venv-ai\Scripts\huggingface-cli.exe download minishlab/potion-multilingual-128M --local-dir .\models\potion-multilingual-128M
& .\.venv-ai\Scripts\huggingface-cli.exe download BAAI/bge-reranker-base --local-dir .\models\bge-reranker-base

# 如需 DINOv3（先在 Hugging Face 网页同意协议）：
& .\.venv-ai\Scripts\huggingface-cli.exe login
& .\.venv-ai\Scripts\huggingface-cli.exe download facebook/dinov3-vitb16-pretrain-lvd1689m --local-dir .\models\facebook-dinov3-vitb16
```

### 4. 启动与同步
- **推荐（应用内托管）**：打开 **「设置 → AI 搜索」** → 在 **「AI 计算设备」** 选择 `自动（GPU 优先，显存不足回退 CPU）` 或 `仅 CPU` → 点击 **「一键启动并连接」** → 点击 **「同步图库索引」** → 可选开启 **「启动时自动连接」**。
- **高级（手动启动）**：
  ```powershell
  $env:AI_SERVICE_TOKEN = & .\.venv-ai\Scripts\python.exe -c "import secrets; print(secrets.token_urlsafe(32))"
  Write-Host "连接令牌: $env:AI_SERVICE_TOKEN"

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
  移除未下载模型对应的 `--*-model-dir` 参数，随后在 **「设置 → AI 搜索 → 手动连接（高级）」** 填入 **「本地服务端口」** 与 **「本次连接令牌」**，点击 **「连接并刷新状态」**。

---

## 系统要求与依赖

- **用户环境**：Windows 10（1809 / Build 17763+）或 Windows 11 x64；地图视图依赖 Microsoft Edge WebView2 Runtime（Win11 内置；精简版 Win10 可安装[官方 Evergreen Runtime](https://go.microsoft.com/fwlink/p/?LinkId=2124703)）。
- **磁盘空间**：主程序约 `100 MB` · 下载高清瓦片临时需 `7 GB`（完成后约 `3.07 GiB`）· 可选 AI 环境与模型约 `1.5–13 GB`。
- **开发依赖**：
  - C++（[`vcpkg.json`](vcpkg.json)）：`sqlite3[rtree,fts5]`、`libraw`、`libheif`、`nlohmann-json`
  - NuGet（[`MImageNew/packages.config`](MImageNew/packages.config)）：`Microsoft.WindowsAppSDK 2.1.3`、`Microsoft.Windows.CppWinRT`、`Microsoft.Web.WebView2`、`Microsoft.Windows.ImplementationLibrary`
  - 工具链：Visual Studio 2022（C++ 桌面开发 + WinUI 3 / Windows SDK）、[Inno Setup 6](https://jrsoftware.org/isinfo.php)
  - 可选 AI（[`ai_service/requirements.txt`](ai_service/requirements.txt)）：Python 3.12、`fastapi`、`uvicorn`、`faiss-cpu`、`model2vec`、`transformers`、`Pillow`、`numpy`、`torch`/`torchvision`

---

## 从源码构建与打包

安装 Git、MSVC v143、Windows SDK 和 C++ WinUI 工具，在仓库根目录打开 VS 2022 开发者 PowerShell。

请用 Git 单独安装下方与 CI 一致的 vcpkg 版本，并为当前 Windows 用户启用 MSBuild 集成。请确保 `..\vcpkg` 是未占用的路径。仅当已集成该独立版本时，才可跳过前四条命令。Visual Studio 自带的 vcpkg 需要指定注册表基线，项目清单未设置该项。

```powershell
git clone https://github.com/microsoft/vcpkg.git ..\vcpkg
git -C ..\vcpkg checkout eae1680538b86f962455c27abca2aad0dc304a4d
..\vcpkg\bootstrap-vcpkg.bat -disableMetrics
..\vcpkg\vcpkg.exe integrate install

msbuild MImageNew.sln -restore -p:RestorePackagesConfig=true -p:VcpkgAutoBootstrap=false -p:Configuration=Release -p:Platform=x64 -m -v:minimal
```

MSBuild 根据 `MImageNew/packages.config` 将 NuGet 包恢复到 `packages/`。解码进程先编译，并根据 `MImageNew/vcpkg.json` 为两个项目恢复依赖。缺少 `wil/cppwinrt_helpers.h` 时，请检查 NuGet 恢复日志。缺少 `libraw` 或 `libheif` 时，请检查 vcpkg 集成。

编译成功后可按需打包。生成安装程序需要 Inno Setup 6。切分高清地图还需要本地文件 `MImageNew/Map/Tiles/default.pmtiles`。

```powershell
# 构建自包含 Setup.exe + Portable.zip + SHA256SUMS.txt
.\tools\PackageRelease.ps1 -Version "1.1.0" -GitHubRepo "Merrick-Charles/MImage"

# 切分本地 default.pmtiles 为 <2 GiB 分片并生成 manifest.json
.\tools\PackageMapTiles.ps1 -GitHubRepo "Merrick-Charles/MImage" -ReleaseTag "map-tiles-v1"
```

---

## 数据目录、安全与隐私

- 全部本地数据沉淀于 **`%LOCALAPPDATA%\MImage\`**：`mimage.db`（索引）、`thumbnails\`、`previews\`、`settings.ini`、`diagnostics_*.log`、`Map\Tiles\default.pmtiles` 与 `ai\`。
- **零遥测、零上传**：WebView2 地图强制 CSP 拦截一切外网请求；仅点击 **「一键下载高清瓦片」** 时访问 GitHub。
- **进程边界**：`MImageDecodeWorker.exe` 与可选 AI 服务均绑定 Windows Job Object，随主程序退出自动清理。

---

## 常见问题与排障

- **地图空白或报 WebView2 错误**：安装 [Microsoft Edge WebView2 Evergreen Runtime](https://go.microsoft.com/fwlink/p/?LinkId=2124703)。
- **高清瓦片下载慢或中断**：点击 **「暂停/取消」** 后再点 **「继续/重试下载」** 续传；或外部下载两个分片后使用 **「本地导入」**。
- **提示找不到 AI 环境**：确认 `ai_service\server.py` 与 `.venv-ai\Scripts\python.exe` 位于 `MImageNew.exe` 同级或上级目录。
- **提示未找到模型权重**：确认 `models\` 下子目录名与上表完全一致，并包含 `model.safetensors` 或 `pytorch_model.bin`。
- **查看指标与日志**：进入 **「设置 → 运行诊断」**，点击 **「刷新指标」**、**「查看详情」**、**「复制日志」** 或 **「打开文件」**。

---

## 开源协议

**[GNU General Public License v3.0 (GPL-3.0)](LICENSE)** · 第三方组件与地图数据许可声明见 **[THIRD-PARTY-NOTICES.txt](THIRD-PARTY-NOTICES.txt)**。
