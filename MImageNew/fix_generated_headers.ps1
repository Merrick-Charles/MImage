param(
    [string]$GeneratedFilesDir = "Generated Files"
)
$GeneratedFilesDir = $GeneratedFilesDir.TrimEnd('\')
$files = @(
    "$GeneratedFilesDir\MainWindow.xaml.g.h",
    "$GeneratedFilesDir\Views\ImageGridPage.xaml.g.h",
    "$GeneratedFilesDir\Views\PreviewPage.xaml.g.h",
    "$GeneratedFilesDir\Views\MapPage.xaml.g.h"
)
foreach ($f in $files) {
    if (-not (Test-Path $f)) { continue }
    $lines = Get-Content $f
    $newLines = @()
    foreach ($line in $lines) {
        if ($line -match '^\s*using base_type = typename') { continue }
        if ($line -match '^\s*using base_type::base_type') { continue }
        if ($line -match '^\s*using class_type = typename') { continue }
        $newLine = $line -replace '::winrt::MImageNew::implementation::MainWindow_base<D,', '::winrt::Microsoft::UI::Xaml::WindowT<D,'
        $newLine = $newLine -replace '::winrt::MImageNew::implementation::\w+_base<D,', '::winrt::Microsoft::UI::Xaml::Controls::PageT<D,'
        $newLines += $newLine
    }
    if (-not ($newLines -match 'XamlTypeInfo')) {
        for ($i = 0; $i -lt $newLines.Count; $i++) {
            if ($newLines[$i] -match '^namespace winrt::MImageNew::implementation') {
                $newLines = $newLines[0..($i-1)] + '#include "XamlTypeInfo.xaml.g.h"' + '' + $newLines[$i..($newLines.Count-1)]
                break
            }
        }
    }
    [System.IO.File]::WriteAllLines($f, $newLines)
    Write-Host "Fixed: $f"
}
