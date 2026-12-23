<#
.SYNOPSIS
    Fetch and install offline PMTiles map tiles for MImage (any country, region, or custom bounding box).

.DESCRIPTION
    Automatically downloads Protomaps' official pmtiles.exe CLI (if missing), resolves the latest
    Protomaps daily global build, extracts only your chosen region via HTTP Range requests, and
    atomically installs it to %LOCALAPPDATA%\MImage\Map\Tiles\default.pmtiles.

.EXAMPLE
    # Interactive menu
    .\tools\FetchMapTiles.ps1

.EXAMPLE
    # Fetch Japan (zoom 0-14) and install directly into MImage
    .\tools\FetchMapTiles.ps1 -Region japan

.EXAMPLE
    # Fetch a custom bounding box (e.g. Tokyo Metro) at zoom 0-15
    .\tools\FetchMapTiles.ps1 -BBox "138.9,35.2,140.4,36.1" -MaxZoom 15

.EXAMPLE
    # Save locally without overwriting MImage's active tiles
    .\tools\FetchMapTiles.ps1 -Region uk -NoInstall
#>
[CmdletBinding()]
param(
    [string]$Region = "",
    [string]$BBox = "",
    [int]$MaxZoom = 0,
    [string]$BuildDate = "",
    [string]$OutFile = "",
    [switch]$NoInstall,
    [switch]$ListRegions
)

$ErrorActionPreference = "Stop"
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

$Presets = [ordered]@{
    "cn"        = @{ Label = "China (CN)";                    BBox = "73.4,18.0,135.2,53.7";    MaxZoom = 13 }
    "japan"     = @{ Label = "Japan";                         BBox = "122.9,24.0,153.9,45.6";   MaxZoom = 14 }
    "korea"     = @{ Label = "South Korea";                   BBox = "124.5,33.0,131.0,38.7";   MaxZoom = 14 }
    "taiwan"    = @{ Label = "Taiwan";                        BBox = "119.3,21.8,122.1,25.4";   MaxZoom = 15 }
    "hkmo"      = @{ Label = "Hong Kong & Macau";             BBox = "113.4,22.0,114.5,22.6";   MaxZoom = 15 }
    "singapore" = @{ Label = "Singapore";                     BBox = "103.55,1.15,104.10,1.50"; MaxZoom = 15 }
    "usa"       = @{ Label = "United States (Contiguous)";    BBox = "-125.0,24.4,-66.9,49.4";  MaxZoom = 13 }
    "canada"    = @{ Label = "Canada (Southern / Populated)"; BBox = "-141.0,41.6,-52.6,60.0";  MaxZoom = 12 }
    "uk"        = @{ Label = "United Kingdom & Ireland";      BBox = "-10.8,49.8,2.0,60.9";     MaxZoom = 14 }
    "europe"    = @{ Label = "Europe";                        BBox = "-11.0,34.5,35.0,71.2";    MaxZoom = 12 }
    "australia" = @{ Label = "Australia";                     BBox = "112.9,-43.7,153.7,-10.6"; MaxZoom = 13 }
    "world-low" = @{ Label = "World (Overview, Zoom 0-8)";    BBox = "-180,-85,180,85";         MaxZoom = 8  }
}

function Show-Presets {
    Write-Host ""
    Write-Host "Available region presets:" -ForegroundColor Cyan
    $i = 1
    foreach ($key in $Presets.Keys) {
        $p = $Presets[$key]
        Write-Host ("  [{0,2}] {1,-10} - {2,-30} (maxzoom={3}, bbox={4})" -f $i, $key, $p.Label, $p.MaxZoom, $p.BBox)
        $i++
    }
    Write-Host ("  [{0,2}] {1,-10} - Enter custom min_lon,min_lat,max_lon,max_lat (use https://bboxfinder.com/)" -f $i, "custom")
    Write-Host ""
}

if ($ListRegions) {
    Show-Presets
    exit 0
}

# Interactive selection when neither -Region nor -BBox is specified
if ([string]::IsNullOrWhiteSpace($Region) -and [string]::IsNullOrWhiteSpace($BBox)) {
    Write-Host "============================================================" -ForegroundColor Cyan
    Write-Host "  MImage Offline Map Tile Fetcher (Protomaps PMTiles CLI)" -ForegroundColor Cyan
    Write-Host "============================================================" -ForegroundColor Cyan
    Show-Presets
    $keys = @($Presets.Keys)
    $choice = Read-Host "Select a number (1-$($keys.Count + 1)) or preset name (e.g. japan)"
    if ([string]::IsNullOrWhiteSpace($choice)) {
        Write-Host "Cancelled." -ForegroundColor Yellow
        exit 0
    }
    $choice = $choice.Trim().ToLowerInvariant()
    $num = 0
    if ([int]::TryParse($choice, [ref]$num)) {
        if ($num -ge 1 -and $num -le $keys.Count) {
            $Region = $keys[$num - 1]
        } elseif ($num -eq ($keys.Count + 1)) {
            $BBox = (Read-Host "Enter bbox (min_lon,min_lat,max_lon,max_lat)").Trim()
            $zInput = (Read-Host "Enter max zoom (default 14; 13 for large countries, 15 for cities)").Trim()
            if (-not [string]::IsNullOrWhiteSpace($zInput)) { $MaxZoom = [int]$zInput }
        } else {
            throw "Invalid selection: $choice"
        }
    } elseif ($choice -eq "custom") {
        $BBox = (Read-Host "Enter bbox (min_lon,min_lat,max_lon,max_lat)").Trim()
        $zInput = (Read-Host "Enter max zoom (default 14)").Trim()
        if (-not [string]::IsNullOrWhiteSpace($zInput)) { $MaxZoom = [int]$zInput }
    } elseif ($Presets.Contains($choice)) {
        $Region = $choice
    } else {
        throw "Unknown region preset: $choice (run with -ListRegions to see all presets)"
    }
}

$targetLabel = "custom"
if (-not [string]::IsNullOrWhiteSpace($Region)) {
    $key = $Region.Trim().ToLowerInvariant()
    if (-not $Presets.Contains($key)) {
        throw "Unknown region preset '$Region'. Run with -ListRegions to see supported presets."
    }
    $preset = $Presets[$key]
    if ([string]::IsNullOrWhiteSpace($BBox)) { $BBox = $preset.BBox }
    if ($MaxZoom -le 0) { $MaxZoom = $preset.MaxZoom }
    $targetLabel = $key
} else {
    if ($MaxZoom -le 0) { $MaxZoom = 14 }
}

if ($BBox -notmatch '^-?\d+(\.\d+)?,-?\d+(\.\d+)?,-?\d+(\.\d+)?,-?\d+(\.\d+)?$') {
    throw "Invalid BBox format '$BBox'. Expected: min_lon,min_lat,max_lon,max_lat (e.g. 122.9,24.0,153.9,45.6)"
}
if ($MaxZoom -lt 1 -or $MaxZoom -gt 16) {
    throw "Invalid MaxZoom '$MaxZoom'. Expected a value between 1 and 16."
}

$mimageTileDir = Join-Path $env:LOCALAPPDATA "MImage\Map\Tiles"
$toolsDir      = Join-Path $env:LOCALAPPDATA "MImage\Map\Tools"
$pmtilesExe    = Join-Path $toolsDir "pmtiles.exe"

New-Item -ItemType Directory -Force -Path $toolsDir | Out-Null

# Step 1: Ensure pmtiles.exe is installed
if (-not (Test-Path $pmtilesExe)) {
    Write-Host "[1/3] Downloading official Protomaps pmtiles.exe..." -ForegroundColor Cyan
    $req = [System.Net.HttpWebRequest]::Create("https://github.com/protomaps/go-pmtiles/releases/latest")
    $req.AllowAutoRedirect = $false
    $req.Timeout = 15000
    $resp = $req.GetResponse()
    $latestUrl = $resp.Headers["Location"]
    $resp.Close()

    if ($latestUrl -notmatch '/tag/v?([0-9]+\.[0-9]+\.[0-9]+)$') {
        throw "Could not resolve latest go-pmtiles release version from: $latestUrl"
    }
    $ver = $Matches[1]
    $zipUrl = "https://github.com/protomaps/go-pmtiles/releases/download/v$ver/go-pmtiles_${ver}_Windows_x86_64.zip"
    $zipPath = Join-Path $toolsDir "go-pmtiles_${ver}.zip"

    Write-Host "      Source: $zipUrl"
    Invoke-WebRequest -Uri $zipUrl -OutFile $zipPath -UseBasicParsing
    Expand-Archive -Path $zipPath -DestinationPath $toolsDir -Force
    Remove-Item -Path $zipPath -Force -ErrorAction SilentlyContinue

    if (-not (Test-Path $pmtilesExe)) {
        $found = Get-ChildItem -Path $toolsDir -Recurse -Filter "pmtiles.exe" | Select-Object -First 1
        if ($found) {
            Move-Item -Path $found.FullName -Destination $pmtilesExe -Force
        } else {
            throw "pmtiles.exe was not found after extracting $zipUrl"
        }
    }
    Write-Host "      Installed: $pmtilesExe" -ForegroundColor Green
} else {
    Write-Host "[1/3] Using cached pmtiles.exe: $pmtilesExe" -ForegroundColor Green
}

# Step 2: Resolve Protomaps daily build URL
Write-Host "[2/3] Resolving Protomaps global build..." -ForegroundColor Cyan
if ([string]::IsNullOrWhiteSpace($BuildDate)) {
    $builds = Invoke-RestMethod -Uri "https://build-metadata.protomaps.dev/builds.json" -TimeoutSec 20
    $latestBuild = $builds[-1].key
    if ([string]::IsNullOrWhiteSpace($latestBuild)) {
        throw "Could not determine latest Protomaps build from builds.json. Pass -BuildDate YYYYMMDD manually."
    }
    $sourceUrl = "https://build.protomaps.com/$latestBuild"
} else {
    if ($BuildDate -notmatch '^\d{8}$') {
        throw "Invalid -BuildDate '$BuildDate'. Expected YYYYMMDD (e.g. 20261222)."
    }
    $sourceUrl = "https://build.protomaps.com/$BuildDate.pmtiles"
}
Write-Host "      Build:   $sourceUrl"
Write-Host "      Region:  $targetLabel (bbox=$BBox, maxzoom=$MaxZoom)"

# Step 3: Determine output path & extract
if (-not [string]::IsNullOrWhiteSpace($OutFile)) {
    $finalPath = [System.IO.Path]::GetFullPath($OutFile)
} elseif ($NoInstall) {
    $finalPath = Join-Path (Get-Location).Path "$targetLabel.pmtiles"
} else {
    New-Item -ItemType Directory -Force -Path $mimageTileDir | Out-Null
    $finalPath = Join-Path $mimageTileDir "default.pmtiles"
}

$finalDir = Split-Path -Parent $finalPath
if (-not [string]::IsNullOrWhiteSpace($finalDir)) {
    New-Item -ItemType Directory -Force -Path $finalDir | Out-Null
}
$tempPath = "$finalPath.downloading"
if (Test-Path $tempPath) {
    Remove-Item -Path $tempPath -Force
}

Write-Host "[3/3] Extracting region tiles (this may take a few minutes depending on area & zoom)..." -ForegroundColor Cyan
Write-Host "      Target:  $finalPath"
& $pmtilesExe extract $sourceUrl $tempPath "--bbox=$BBox" "--maxzoom=$MaxZoom"
if ($LASTEXITCODE -ne 0 -or -not (Test-Path $tempPath)) {
    if (Test-Path $tempPath) { Remove-Item -Path $tempPath -Force -ErrorAction SilentlyContinue }
    throw "pmtiles extract failed with exit code $LASTEXITCODE"
}

# Verify PMTiles magic header ("PMTiles") by reading only the first 7 bytes
$fs = [System.IO.File]::OpenRead($tempPath)
try {
    $magicBytes = New-Object byte[] 7
    $readCount = $fs.Read($magicBytes, 0, 7)
} finally {
    $fs.Dispose()
}
$magicText = if ($readCount -eq 7) { [System.Text.Encoding]::ASCII.GetString($magicBytes) } else { "" }
if ($magicText -ne "PMTiles") {
    Remove-Item -Path $tempPath -Force -ErrorAction SilentlyContinue
    throw "Downloaded file failed PMTiles header validation."
}

Move-Item -Path $tempPath -Destination $finalPath -Force
$sizeMB = [Math]::Round((Get-Item $finalPath).Length / 1MB, 2)

Write-Host ""
Write-Host "Done! Installed $sizeMB MB -> $finalPath" -ForegroundColor Green
if ($finalPath -eq (Join-Path $mimageTileDir "default.pmtiles")) {
    Write-Host "Reopen or refresh the Map tab in MImage to load the new offline map." -ForegroundColor Cyan
} else {
    Write-Host "You can import this file in MImage via Map -> Import Tiles, or copy it to:" -ForegroundColor Cyan
    Write-Host "  $mimageTileDir\default.pmtiles"
}
