param()

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$results = [System.Collections.Generic.List[object]]::new()

function Add-Result {
    param(
        [string]$Name,
        [ValidateSet('PASS','FAIL','WARN')]
        [string]$Status,
        [string]$Detail
    )
    $results.Add([pscustomobject]@{ Name = $Name; Status = $Status; Detail = $Detail })
}

function Test-Tool {
    param([string]$Name)
    return Get-Command $Name -ErrorAction SilentlyContinue
}

$python = 'C:\Users\13871\miniconda3\envs\factoryguard\python.exe'
if (Test-Path -LiteralPath $python) {
    $version = & $python --version 2>&1
    Add-Result 'Python' 'PASS' "$version ($python)"
    $moduleCheck = "import importlib.util; required=['fastapi','uvicorn','pydantic','httpx','websockets','win32pipe','pytest']; optional=['aiosmtplib','ruff','mypy']; missing=[m for m in required if importlib.util.find_spec(m) is None]; missing_optional=[m for m in optional if importlib.util.find_spec(m) is None]; print('missing=' + ','.join(missing)); print('missing_optional=' + ','.join(missing_optional))"
    $moduleOutput = & $python -c $moduleCheck
    $missingLine = $moduleOutput | Where-Object { $_ -like 'missing=*' } | Select-Object -First 1
    $optionalLine = $moduleOutput | Where-Object { $_ -like 'missing_optional=*' } | Select-Object -First 1
    $missing = ($missingLine -replace '^missing=','').Trim()
    $missingOptional = ($optionalLine -replace '^missing_optional=','').Trim()
    if ($missing) { Add-Result 'Python packages' 'FAIL' "missing: $missing" } else { Add-Result 'Python packages' 'PASS' 'required packages installed' }
    if ($missingOptional) { Add-Result 'Optional Python packages' 'WARN' "missing: $missingOptional" } else { Add-Result 'Optional Python packages' 'PASS' 'installed' }
} else {
    Add-Result 'Python' 'FAIL' "not found: $python"
}

$toolPaths = @{
    Git = 'C:\Program Files\Git\cmd\git.exe'
    CMake = 'C:\Qt\Tools\CMake_64\bin\cmake.exe'
    Ninja = 'C:\Qt\Tools\Ninja\ninja.exe'
    Gxx = 'C:\Qt\Tools\mingw1310_64\bin\g++.exe'
}
foreach ($item in $toolPaths.GetEnumerator()) {
    if (Test-Path -LiteralPath $item.Value) { Add-Result $item.Key 'PASS' $item.Value } else { Add-Result $item.Key 'FAIL' "not found: $($item.Value)" }
}

$qt = 'C:\Qt\6.8.3\mingw_64'
if (Test-Path -LiteralPath $qt) { Add-Result 'Qt' 'PASS' $qt } else { Add-Result 'Qt' 'FAIL' "not found: $qt" }

$node = Test-Tool 'node'
if ($node) { Add-Result 'Node' 'PASS' (& node --version) } else { Add-Result 'Node' 'FAIL' 'node not in PATH' }
$npm = Test-Tool 'npm'
if ($npm) { Add-Result 'npm' 'PASS' (& npm --version) } else { Add-Result 'npm' 'FAIL' 'npm not in PATH; install Node.js 24 LTS with npm' }

$ffmpegZip = Join-Path $root 'vendor\downloads\ffmpeg-n9.0-latest-win64-gpl-shared-9.0.zip'
$expectedHash = '9761E7E5099D3E33503D2075C9EDA8DC6A7C297C6044E6F61D59952381C1BC49'
if (Test-Path -LiteralPath $ffmpegZip) {
    $hash = (Get-FileHash -LiteralPath $ffmpegZip -Algorithm SHA256).Hash
    if ($hash -eq $expectedHash) { Add-Result 'FFmpeg package' 'PASS' $hash } else { Add-Result 'FFmpeg package' 'FAIL' "hash mismatch: $hash" }
} else {
    Add-Result 'FFmpeg package' 'FAIL' "not found: $ffmpegZip"
}

$ffmpegRoot = Join-Path $root 'cpp\fg-media\ffmpeg'
if ((Test-Path -LiteralPath (Join-Path $ffmpegRoot 'include')) -and (Test-Path -LiteralPath (Join-Path $ffmpegRoot 'lib'))) {
    Add-Result 'FFmpeg extracted' 'PASS' $ffmpegRoot
} else {
    Add-Result 'FFmpeg extracted' 'WARN' 'run scripts/install-ffmpeg.ps1'
}

$sqliteRoot = Join-Path $root 'cpp\fg-data\third_party\sqlite'
if ((Test-Path -LiteralPath (Join-Path $sqliteRoot 'sqlite3.c')) -and (Test-Path -LiteralPath (Join-Path $sqliteRoot 'sqlite3.h'))) {
    Add-Result 'SQLite source' 'PASS' 'SQLite 3.54.1 amalgamation present'
} else {
    Add-Result 'SQLite source' 'FAIL' 'missing cpp/fg-data/third_party/sqlite/sqlite3.c'
}


$results | Format-Table -AutoSize
$failed = @($results | Where-Object Status -eq 'FAIL')
if ($failed.Count -gt 0) {
    Write-Host "Environment check failed: $($failed.Count) blocking issue(s)." -ForegroundColor Red
    exit 1
}
Write-Host 'Environment check passed with warnings allowed.' -ForegroundColor Green
