param(
  [string]$Python = 'C:\Users\13871\miniconda3\envs\factoryguard\python.exe',
  [string]$NodeRoot = 'C:\Users\13871\Desktop\FG3.0\.tools\node\node-v24.22.3-win-x64',
  [string]$CMake = 'C:\Qt\Tools\CMake_64\bin\cmake.exe',
  [string]$CTest = 'C:\Qt\Tools\CMake_64\bin\ctest.exe'
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
$env:PATH = "C:\Qt\6.8.3\mingw_64\bin;C:\Qt\Tools\mingw1310_64\bin;C:\Qt\Tools\Ninja;$NodeRoot;$env:PATH"

foreach ($module in @('fg-data', 'fg-ops', 'fg-device', 'fg-media')) {
  & $CMake --build "cpp/$module/build"
  if ($LASTEXITCODE -ne 0) { throw "build failed: $module" }
  & $CTest --test-dir "cpp/$module/build" --output-on-failure
  if ($LASTEXITCODE -ne 0) { throw "ctest failed: $module" }
}

& $Python -m ruff check python/app python/tests python/launcher.py simulators
if ($LASTEXITCODE -ne 0) { throw 'ruff failed' }
& $Python -m mypy python
if ($LASTEXITCODE -ne 0) { throw 'mypy failed' }
& $Python -m pytest python/tests -q
if ($LASTEXITCODE -ne 0) { throw 'pytest failed' }

Push-Location web
try {
  & "$NodeRoot\npm.cmd" ci --no-audit --no-fund
  if ($LASTEXITCODE -ne 0) { throw 'npm ci failed' }
  & "$NodeRoot\npm.cmd" run build
  if ($LASTEXITCODE -ne 0) { throw 'frontend build failed' }
} finally {
  Pop-Location
}
