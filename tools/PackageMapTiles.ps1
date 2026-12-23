[CmdletBinding()]
param(
    [string]$SourceFile = "",
    [string]$GitHubRepo = "Merrick-Charles/MImage",
    [string]$ReleaseTag = "map-tiles-v1",
    [long]$PartSizeBytes = 1717986918, # ~1.6 GiB per part (safely under GitHub's 2 GiB per-asset limit)
    [string]$OutputDir = ""
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$repoRoot = Split-Path -Parent $PSScriptRoot
if (-not $SourceFile) { $SourceFile = Join-Path $repoRoot "MImageNew\Map\Tiles\default.pmtiles" }
if (-not $OutputDir) { $OutputDir = Join-Path $repoRoot "dist\$ReleaseTag" }
if (-not (Test-Path $SourceFile)) { throw "Source PMTiles file not found: $SourceFile" }

New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null
$fileInfo = Get-Item $SourceFile
$totalSize = $fileInfo.Length
$baseName = $fileInfo.Name

Write-Host "Splitting $baseName ($([math]::Round($totalSize / 1GB, 2)) GB) into $([math]::Round($PartSizeBytes / 1GB, 2)) GB parts..." -ForegroundColor Cyan

$fullSha = [System.Security.Cryptography.SHA256]::Create()
$buffer = New-Object byte[] (4 * 1024 * 1024)
$parts = @()

$inStream = [System.IO.File]::OpenRead($SourceFile)
try {
    $partIndex = 1
    $remainingTotal = $totalSize
    while ($remainingTotal -gt 0) {
        $partName = "$baseName.part$partIndex"
        $partPath = Join-Path $OutputDir $partName
        $toWrite = [Math]::Min($PartSizeBytes, $remainingTotal)
        $partSha = [System.Security.Cryptography.SHA256]::Create()
        $outStream = [System.IO.File]::Create($partPath)
        $writtenPart = [long]0
        try {
            while ($writtenPart -lt $toWrite) {
                $chunk = [int][Math]::Min($buffer.Length, $toWrite - $writtenPart)
                $read = $inStream.Read($buffer, 0, $chunk)
                if ($read -le 0) { break }
                $outStream.Write($buffer, 0, $read)
                $partSha.TransformBlock($buffer, 0, $read, $null, 0) | Out-Null
                $fullSha.TransformBlock($buffer, 0, $read, $null, 0) | Out-Null
                $writtenPart += $read
            }
            $partSha.TransformFinalBlock($buffer, 0, 0) | Out-Null
            $partHashHex = ([BitConverter]::ToString($partSha.Hash) -replace '-', '').ToLowerInvariant()
        } finally {
            $outStream.Dispose()
            $partSha.Dispose()
        }

        Write-Host ("  Created {0} ({1:N1} MB) sha256={2}..." -f $partName, ($writtenPart / 1MB), $partHashHex.Substring(0, 12)) -ForegroundColor Gray
        $parts += [ordered]@{
            name   = $partName
            url    = "https://github.com/$GitHubRepo/releases/download/$ReleaseTag/$partName"
            size   = $writtenPart
            sha256 = $partHashHex
        }
        $remainingTotal -= $writtenPart
        $partIndex++
    }
    $fullSha.TransformFinalBlock($buffer, 0, 0) | Out-Null
    $fullHashHex = ([BitConverter]::ToString($fullSha.Hash) -replace '-', '').ToLowerInvariant()
} finally {
    $inStream.Dispose()
    $fullSha.Dispose()
}

$manifest = [ordered]@{
    version   = "1"
    filename  = $baseName
    totalSize = $totalSize
    sha256    = $fullHashHex
    parts     = $parts
}
$manifestPath = Join-Path $OutputDir "manifest.json"
[System.IO.File]::WriteAllText($manifestPath, ($manifest | ConvertTo-Json -Depth 5), (New-Object System.Text.UTF8Encoding($false)))

Write-Host "`nMap tile release assets ready in ${OutputDir}:" -ForegroundColor Green
Get-ChildItem $OutputDir | Select-Object Name, @{n='MB';e={[math]::Round($_.Length/1MB, 1)}} | Format-Table -AutoSize
Write-Host "Upload command example:" -ForegroundColor Yellow
Write-Host "  gh release create $ReleaseTag `"$OutputDir\*`" --repo $GitHubRepo --title `"Offline HD Map Tiles ($ReleaseTag)`" --notes `"Offline HD PMTiles data for MImage. Download inside MImage Map page or import manually.`""
