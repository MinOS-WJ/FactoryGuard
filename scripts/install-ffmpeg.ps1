param(
    [switch]$Force
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$zip = Join-Path $root 'vendor\downloads\ffmpeg-n9.0-latest-win64-gpl-shared-9.0.zip'
$expectedHash = '9761E7E5099D3E33503D2075C9EDA8DC6A7C297C6044E6F61D59952381C1BC49'
$destination = [IO.Path]::GetFullPath((Join-Path $root 'cpp\fg-media\ffmpeg'))
$rootFull = [IO.Path]::GetFullPath($root)
if (-not $destination.StartsWith($rootFull, [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Destination escaped repository root.'
}
if (-not (Test-Path -LiteralPath $zip)) {
    throw "FFmpeg package not found: $zip"
}
$hash = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash
if ($hash -ne $expectedHash) {
    throw "FFmpeg SHA256 mismatch. expected=$expectedHash actual=$hash"
}

$existing = @(Get-ChildItem -LiteralPath $destination -Force -ErrorAction SilentlyContinue | Where-Object Name -ne 'README.md')
if ($existing.Count -gt 0 -and -not $Force) {
    throw "Destination already contains files. Remove them manually or rerun with -Force: $destination"
}
if ($existing.Count -gt 0 -and $Force) {
    throw 'Refusing automatic recursive deletion. Clear the destination manually, then rerun without -Force.'
}

$temp = Join-Path ([IO.Path]::GetTempPath()) ("fg-ffmpeg-" + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $temp | Out-Null
try {
    Expand-Archive -LiteralPath $zip -DestinationPath $temp -Force
    $top = Get-ChildItem -LiteralPath $temp -Directory | Select-Object -First 1
    if (-not $top) { throw 'Unexpected FFmpeg archive layout.' }
    foreach ($name in @('bin','include','lib','doc')) {
        $src = Join-Path $top.FullName $name
        if (-not (Test-Path -LiteralPath $src)) { throw "Missing archive directory: $name" }
        Copy-Item -LiteralPath $src -Destination $destination -Recurse -Force
    }
    $license = Get-ChildItem -LiteralPath $top.FullName -File | Where-Object Name -like 'LICENSE*' | Select-Object -First 1
    if (-not $license) { throw 'FFmpeg LICENSE not found in archive.' }
    Copy-Item -LiteralPath $license.FullName -Destination (Join-Path $destination $license.Name) -Force
    Write-Host "FFmpeg installed to $destination" -ForegroundColor Green
} finally {
    $tempFull = [IO.Path]::GetFullPath($temp)
    $systemTemp = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
    if ($tempFull.StartsWith($systemTemp, [StringComparison]::OrdinalIgnoreCase) -and (Test-Path -LiteralPath $tempFull)) {
        Remove-Item -LiteralPath $tempFull -Recurse -Force
    }
}
