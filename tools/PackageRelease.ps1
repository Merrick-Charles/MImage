[CmdletBinding()]
param(
    [string]$Version = "1.1.0",
    [string]$GitHubRepo = "Merrick-Charles/MImage",
    [string]$TileReleaseTag = "map-tiles-v1",
    [string]$MSBuildPath = "",
    [switch]$SkipBuild,
    [switch]$SkipInstaller
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$repoRoot = Split-Path -Parent $PSScriptRoot
$distRoot = Join-Path $repoRoot "dist"
$stageName = "MImage-v$Version-win-x64"
$stageDir = Join-Path $distRoot $stageName
$buildOut = Join-Path $repoRoot "x64\Release\MImageNew"
$workerOut = Join-Path $repoRoot "_verify_build\decode-worker\Release\MImageDecodeWorker.exe"

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not $MSBuildPath -or -not (Test-Path $MSBuildPath)) {
    if (Test-Path $vswhere) {
        $MSBuildPath = & $vswhere -latest -requires Microsoft.Component.MSBuild -find "MSBuild\**\Bin\MSBuild.exe" | Select-Object -First 1
    }
    if (-not $MSBuildPath) {
        $msbuildCmd = Get-Command msbuild.exe -ErrorAction SilentlyContinue
        if ($msbuildCmd) { $MSBuildPath = $msbuildCmd.Source }
    }
}
if (-not $SkipBuild -and (-not $MSBuildPath -or -not (Test-Path $MSBuildPath))) {
    throw "MSBuild.exe not found. Pass -MSBuildPath explicitly."
}

if (-not $SkipBuild) {
    Write-Host "[1/6] Building MImageDecodeWorker (Release|x64)..." -ForegroundColor Cyan
    & $MSBuildPath (Join-Path $repoRoot "tools\DecodeWorker.vcxproj") /p:Configuration=Release /p:Platform=x64 /v:minimal
    if ($LASTEXITCODE -ne 0) { throw "DecodeWorker build failed ($LASTEXITCODE)" }

    Write-Host "[2/6] Building MImageNew Unpackaged Self-Contained (Release|x64)..." -ForegroundColor Cyan
    & $MSBuildPath (Join-Path $repoRoot "MImageNew\MImageNew.vcxproj") `
        /p:Configuration=Release `
        /p:Platform=x64 `
        /p:WindowsPackageType=None `
        /p:WindowsAppSDKSelfContained=true `
        /p:AppxPackage=false `
        /p:ExcludeHdMapTiles=true `
        /v:minimal
    if ($LASTEXITCODE -ne 0) { throw "MImageNew unpackaged build failed ($LASTEXITCODE)" }
}

if (-not (Test-Path (Join-Path $buildOut "MImageNew.exe"))) {
    throw "Missing build output: $buildOut\MImageNew.exe"
}
if (-not (Test-Path $workerOut)) {
    throw "Missing worker binary: $workerOut"
}

Write-Host "[3/6] Staging clean runtime directory: $stageDir" -ForegroundColor Cyan
New-Item -ItemType Directory -Force -Path $distRoot | Out-Null
if (Test-Path $stageDir) { Remove-Item -Recurse -Force $stageDir }
New-Item -ItemType Directory -Force -Path $stageDir | Out-Null

# Copy root runtime binaries, XAML/PRI/WinAppSDK self-contained files (excluding build artifacts & debug/duplicate files)
$excludeRootFiles = @(
    "*.pdb", "*.lib", "*.exp", "*.iobj", "*.ipdb", "*.recipe", "*.appxrecipe",
    "*.lastcodeanalysissucceeded", "AppxManifest.xml", "raw.dll", "*d.dll"
)
Get-ChildItem -Path $buildOut -File | ForEach-Object {
    $name = $_.Name
    $skip = $false
    foreach ($pat in $excludeRootFiles) {
        if ($name -like $pat) { $skip = $true; break }
    }
    if (-not $skip) {
        Copy-Item $_.FullName -Destination $stageDir -Force
    }
}

# Ensure freshest MImageDecodeWorker.exe (same PipelineVersion as MImageNew.exe)
Copy-Item $workerOut -Destination (Join-Path $stageDir "MImageDecodeWorker.exe") -Force

# Embed the merged WindowsAppSDK Self-Contained SxS manifest into MImageNew.exe
$winKitBin = "C:\Program Files (x86)\Windows Kits\10\bin"
$mtExe = Get-ChildItem $winKitBin -Recurse -Filter "mt.exe" -ErrorAction SilentlyContinue |
    Where-Object { $_.DirectoryName -match "\\x64$" } |
    Sort-Object FullName -Descending | Select-Object -First 1 -ExpandProperty FullName
$mergedManifest = Join-Path $repoRoot "MImageNew\MImageNew\x64\Release\Manifests\app.manifest"
if (-not $mtExe -or -not (Test-Path $mergedManifest)) {
    throw "Required mt.exe or merged Self-Contained manifest missing ($mergedManifest)"
}
& $mtExe -nologo -manifest $mergedManifest -outputresource:"$(Join-Path $stageDir 'MImageNew.exe');#1"
if ($LASTEXITCODE -ne 0) { throw "Failed to embed Self-Contained SxS manifest ($LASTEXITCODE)" }

# Verify embedded manifest contains WinUI 3 SxS registrations
$verifyMan = Join-Path $env:TEMP ("mimage_verify_" + [guid]::NewGuid().ToString("N") + ".manifest")
& $mtExe -nologo -inputresource:"$(Join-Path $stageDir 'MImageNew.exe');#1" -out:$verifyMan
$embeddedText = Get-Content $verifyMan -Raw
Remove-Item $verifyMan -Force -ErrorAction SilentlyContinue
if ($embeddedText -notmatch "Microsoft\.UI\.Xaml\.Application") {
    throw "Embedded manifest verification failed: Microsoft.UI.Xaml.Application not found"
}
Write-Host "  Embedded and verified Self-Contained WinRT SxS manifest in MImageNew.exe." -ForegroundColor Green

# Build full merged resources.pri (includes WinUI 3 Themes / Microsoft.UI.Xaml.Controls.pri)
$makepriExe = Get-ChildItem $winKitBin -Recurse -Filter "makepri.exe" -ErrorAction SilentlyContinue |
    Where-Object { $_.DirectoryName -match "\\x64$" } |
    Sort-Object FullName -Descending | Select-Object -First 1 -ExpandProperty FullName
$priConfig = Join-Path $repoRoot "MImageNew\MImageNew\MImageNew\x64\Release\priconfig.xml"
if (-not (Test-Path $priConfig)) {
    $priConfig = Join-Path $repoRoot "MImageNew\MImageNew\x64\Release\priconfig.xml"
}
if (-not $makepriExe -or -not (Test-Path $priConfig)) {
    throw "Required makepri.exe or priconfig.xml missing ($priConfig)"
}
$stagePri = Join-Path $stageDir "resources.pri"
& $makepriExe new /pr (Join-Path $repoRoot "MImageNew") /cf $priConfig /of $stagePri /in MImageNew /o | Out-Null
if ($LASTEXITCODE -ne 0 -or (Get-Item $stagePri).Length -lt 500000) {
    throw "Failed to generate full merged resources.pri (exit=$LASTEXITCODE)"
}
Write-Host ("  Generated full merged resources.pri ({0:N1} KB)." -f ((Get-Item $stagePri).Length / 1KB)) -ForegroundColor Green

# Copy x64 WebView2Loader.dll if present in NuGet packages
$wv2Loader = Get-ChildItem (Join-Path $repoRoot "packages") -Recurse -Filter "WebView2Loader.dll" -ErrorAction SilentlyContinue |
    Where-Object { $_.DirectoryName -match "x64" } | Select-Object -First 1
if ($wv2Loader) {
    Copy-Item $wv2Loader.FullName -Destination $stageDir -Force
}

# Copy XAML Views/*.xbf, Assets/, and any WindowsAppSDK resource/runtime subdirectories (excluding AppX & Map which we stage cleanly below)
Get-ChildItem -Path $buildOut -Directory | Where-Object { $_.Name -notin @("AppX", "Map", "obj") } | ForEach-Object {
    Copy-Item $_.FullName -Destination (Join-Path $stageDir $_.Name) -Recurse -Force
}

# Copy Windows App SDK Self-Contained native runtime payload (WinUI 3, InteractiveExperiences, Foundation, DWrite, etc.)
# C++ vcxproj does not auto-copy <None CopyToOutputDirectory> items emitted by WindowsAppSDK.SelfContained.targets.
$packagesDir = Join-Path $repoRoot "packages"
Get-ChildItem -Path $packagesDir -Directory -Filter "Microsoft.WindowsAppSDK.*" | ForEach-Object {
    $nativeDir = Join-Path $_.FullName "runtimes-framework\win-x64\native"
    if (Test-Path $nativeDir) {
        Get-ChildItem -Path $nativeDir -Recurse -File | Where-Object {
            $_.Extension -notin @(".lib", ".pdb", ".xml")
        } | ForEach-Object {
            $rel = $_.FullName.Substring($nativeDir.Length + 1)
            $dest = Join-Path $stageDir $rel
            New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dest) | Out-Null
            Copy-Item $_.FullName -Destination $dest -Force
        }
    }
}
Get-ChildItem -Path $packagesDir -Directory -Filter "Microsoft.Windows.AI.MachineLearning.*" | ForEach-Object {
    $mlNative = Join-Path $_.FullName "runtimes\win-x64\native\Microsoft.Windows.AI.MachineLearning.dll"
    if (Test-Path $mlNative) {
        Copy-Item $mlNative -Destination $stageDir -Force
    }
}

# Verify every DLL declared in WindowsAppSDK.manifest that ships in NuGet packages is present in the staged folder
$winAppManifest = Join-Path $repoRoot "MImageNew\MImageNew\x64\Release\Manifests\WindowsAppSDK.manifest"
if (Test-Path $winAppManifest) {
    [xml]$mXml = Get-Content $winAppManifest -Raw
    $requiredDlls = $mXml.SelectNodes("//*[local-name()='file']") | ForEach-Object { $_.GetAttribute("name") } | Sort-Object -Unique
    $missingDlls = @()
    foreach ($dll in $requiredDlls) {
        if (-not (Test-Path (Join-Path $stageDir $dll))) {
            # Ignore unshipped optional AI fragment entries that do not exist anywhere in NuGet packages
            $existsInPackages = Get-ChildItem -Path $packagesDir -Recurse -Filter $dll -ErrorAction SilentlyContinue | Select-Object -First 1
            if ($existsInPackages) {
                $missingDlls += $dll
            } else {
                Write-Host "  Note: optional manifest entry not shipped in NuGet: $dll" -ForegroundColor DarkGray
            }
        }
    }
    if ($missingDlls.Count -gt 0) {
        throw "Self-contained manifest verification failed! Missing DLLs in stage dir: $($missingDlls -join ', ')"
    }
    Write-Host ("  Verified all shipped WindowsAppSDK SxS manifest DLLs present ({0} checked)." -f $requiredDlls.Count) -ForegroundColor Green
}

# Copy clean Map/ folder: web assets + geocoder.db + built-in 4.7MB base MBTiles (excluding 3.14GB .pmtiles, leaflet, C++ headers)
$srcMap = Join-Path $repoRoot "MImageNew\Map"
$dstMap = Join-Path $stageDir "Map"
New-Item -ItemType Directory -Force -Path (Join-Path $dstMap "Tiles") | Out-Null
foreach ($f in @("map.html", "map.js", "geocoder.db")) {
    Copy-Item (Join-Path $srcMap $f) -Destination $dstMap -Force
}
Copy-Item (Join-Path $srcMap "vendor") -Destination (Join-Path $dstMap "vendor") -Recurse -Force
$baseMbTiles = Join-Path $srcMap "Tiles\default.mbtiles"
if (Test-Path $baseMbTiles) {
    Copy-Item $baseMbTiles -Destination (Join-Path $dstMap "Tiles\default.mbtiles") -Force
}

# Write tile-release.json pointing to the target GitHub repo and map-tiles tag
$tileConfig = [ordered]@{
    repo            = $GitHubRepo
    releaseTag      = $TileReleaseTag
    releasePageUrl  = "https://github.com/$GitHubRepo/releases/tag/$TileReleaseTag"
    manifestUrl     = "https://github.com/$GitHubRepo/releases/download/$TileReleaseTag/manifest.json"
    displaySizeText = "$([char]0x7EA6) 3.14 GB"
}
$tileConfigJson = $tileConfig | ConvertTo-Json -Depth 4
[System.IO.File]::WriteAllText((Join-Path $dstMap "tile-release.json"), $tileConfigJson, (New-Object System.Text.UTF8Encoding($false)))

# Bundle VC++ 14.3 applocal CRT DLLs so users do not need to pre-install VC++ Redistributable
$vcRedistDirs = @()
if (Test-Path $vswhere) {
    $vsInstallPath = & $vswhere -latest -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
    if ($vsInstallPath) {
        $vcRedistDirs += (Join-Path $vsInstallPath "VC\Redist\MSVC")
    }
}
$vcRedistDirs += @(
    "${env:ProgramFiles}\Microsoft Visual Studio\2022\Community\VC\Redist\MSVC",
    "${env:ProgramFiles}\Microsoft Visual Studio\2022\Professional\VC\Redist\MSVC",
    "${env:ProgramFiles}\Microsoft Visual Studio\2022\Enterprise\VC\Redist\MSVC"
)
$crtCopied = $false
foreach ($base in $vcRedistDirs) {
    if (Test-Path $base) {
        $crtDir = Get-ChildItem $base -Directory -ErrorAction SilentlyContinue |
            Sort-Object Name -Descending |
            ForEach-Object { Join-Path $_.FullName "x64\Microsoft.VC143.CRT" } |
            Where-Object { Test-Path $_ } |
            Select-Object -First 1
        if ($crtDir) {
            Copy-Item (Join-Path $crtDir "*.dll") -Destination $stageDir -Force
            Write-Host "  Bundled VC++ CRT from $crtDir" -ForegroundColor DarkGray
            $crtCopied = $true
            break
        }
    }
}
if (-not $crtCopied) {
    Write-Warning "VC143 CRT redist directory not found; target machines may need VC++ 2015-2022 Redistributable."
}

# Copy license & third-party notices
foreach ($doc in @("LICENSE", "THIRD-PARTY-NOTICES.txt")) {
    $p = Join-Path $repoRoot $doc
    if (Test-Path $p) { Copy-Item $p -Destination $stageDir -Force }
}

# Guard check: ensure 3.14GB .pmtiles & .pdb did not sneak in
$leaked = Get-ChildItem $stageDir -Recurse -File | Where-Object { $_.Extension -in @(".pmtiles", ".pdb", ".lib", ".exp") }
if ($leaked) {
    throw "Unexpected large/build files found in stage dir: $($leaked.FullName -join ', ')"
}

$stageMB = [math]::Round(((Get-ChildItem $stageDir -Recurse -File | Measure-Object Length -Sum).Sum / 1MB), 1)
Write-Host "  Staged directory total: $stageMB MB" -ForegroundColor Green

Write-Host "[4/6] Creating Portable ZIP & Symbols Archive..." -ForegroundColor Cyan
$portableZip = Join-Path $distRoot "$stageName-Portable.zip"
if (Test-Path $portableZip) { Remove-Item -Force $portableZip }
Compress-Archive -Path $stageDir -DestinationPath $portableZip -CompressionLevel Optimal

$symbolsZip = Join-Path $distRoot "$stageName-symbols.zip"
if (Test-Path $symbolsZip) { Remove-Item -Force $symbolsZip }
$pdbFiles = @(
    (Join-Path $buildOut "MImageNew.pdb"),
    (Join-Path $repoRoot "_verify_build\decode-worker\Release\MImageDecodeWorker.pdb")
) | Where-Object { Test-Path $_ }
if ($pdbFiles.Count -gt 0) {
    Compress-Archive -Path $pdbFiles -DestinationPath $symbolsZip -CompressionLevel Optimal
}

$setupExe = $null
if (-not $SkipInstaller) {
    Write-Host "[5/6] Building Inno Setup Installer..." -ForegroundColor Cyan
    $isccCandidates = @(
        "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe",
        "${env:ProgramFiles}\Inno Setup 6\ISCC.exe",
        "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe"
    )
    $iscc = $isccCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
    if (-not $iscc) {
        $cmd = Get-Command ISCC.exe -ErrorAction SilentlyContinue
        if ($cmd) { $iscc = $cmd.Source }
    }
    if (-not $iscc) {
        throw "Inno Setup 6 (ISCC.exe) not found. Install via: winget install JRSoftware.InnoSetup"
    }
    $issPath = Join-Path $repoRoot "installer\MImage.iss"
    & $iscc "/DAppVersion=$Version" "/DStageDir=$stageDir" "/DOutputDir=$distRoot" $issPath
    if ($LASTEXITCODE -ne 0) { throw "ISCC.exe failed ($LASTEXITCODE)" }
    $setupExe = Join-Path $distRoot "$stageName-Setup.exe"
}

Write-Host "[6/6] Writing SHA256SUMS.txt..." -ForegroundColor Cyan
$releaseArtifacts = @($portableZip)
if ($setupExe -and (Test-Path $setupExe)) { $releaseArtifacts = @($setupExe) + $releaseArtifacts }
$shaLines = foreach ($file in $releaseArtifacts) {
    $hash = (Get-FileHash -Path $file -Algorithm SHA256).Hash.ToLowerInvariant()
    "$hash  $(Split-Path -Leaf $file)"
}
$shaPath = Join-Path $distRoot "SHA256SUMS.txt"
[System.IO.File]::WriteAllText($shaPath, ($shaLines -join "`n") + "`n", (New-Object System.Text.UTF8Encoding($false)))

Write-Host "`nRelease artifacts ready in ${distRoot}:" -ForegroundColor Green
Get-Item ($releaseArtifacts + @($shaPath)) | Select-Object Name, @{n='MB';e={[math]::Round($_.Length/1MB, 2)}} | Format-Table -AutoSize
