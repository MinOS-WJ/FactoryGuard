param(
  [string]$Python = 'C:\Users\13871\miniconda3\envs\factoryguard\python.exe',
  [string]$NodeRoot = 'C:\Users\13871\Desktop\FG3.0\.tools\node\node-v24.22.3-win-x64',
  [string]$CMake = 'C:\Qt\Tools\CMake_64\bin\cmake.exe',
  [string]$CTest = 'C:\Qt\Tools\CMake_64\bin\ctest.exe',
  [switch]$SkipBuilds
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Split-Path -Parent $PSScriptRoot)).Path
$target = Join-Path $root 'testbuild'
if (Test-Path -LiteralPath $target) {
  $resolvedTarget = (Resolve-Path -LiteralPath $target).Path
  if (-not $resolvedTarget.StartsWith($root + '\')) { throw "unsafe test target: $resolvedTarget" }
  Remove-Item -LiteralPath $resolvedTarget -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $target | Out-Null
$env:PATH = "C:\Qt\6.8.3\mingw_64\bin;C:\Qt\Tools\mingw1310_64\bin;C:\Qt\Tools\Ninja;$NodeRoot;$env:PATH"

if (-not $SkipBuilds) {
  foreach ($module in @('fg-data','fg-ops','fg-device','fg-media')) {
    $source = Join-Path $root "cpp/$module"
    $build = Join-Path $root "cpp/$module/build"
    if (-not (Test-Path -LiteralPath (Join-Path $build 'CMakeCache.txt'))) {
      $configure = @('-S', $source, '-B', $build, '-G', 'Ninja', '-DCMAKE_PREFIX_PATH=C:/Qt/6.8.3/mingw_64')
      if ($module -eq 'fg-media') { $configure += '-DFFMPEG_ROOT=' + (Join-Path $root 'cpp/fg-media/ffmpeg') }
      & $CMake @configure
      if ($LASTEXITCODE -ne 0) { throw "configure failed: $module" }
    }
    & $CMake --build $build
    if ($LASTEXITCODE -ne 0) { throw "build failed: $module" }
    & $CTest --test-dir $build --output-on-failure
    if ($LASTEXITCODE -ne 0) { throw "ctest failed: $module" }
  }
  Push-Location (Join-Path $root 'web')
  try {
    & "$NodeRoot\npm.cmd" ci --no-audit --no-fund
    if ($LASTEXITCODE -ne 0) { throw 'npm ci failed' }
    & "$NodeRoot\npm.cmd" run build
    if ($LASTEXITCODE -ne 0) { throw 'frontend build failed' }
  } finally { Pop-Location }
}

$pyDist = Join-Path $root 'python/build/pyinstaller/factoryguard'
$pyWork = Join-Path $root 'python/build/pyinstaller-work'
$pySpec = Join-Path $root 'python/build/pyinstaller-spec'
& $Python -m PyInstaller --noconfirm --clean --onedir --contents-directory _internal --name factoryguard --distpath (Join-Path $root 'python/build/pyinstaller') --workpath $pyWork --specpath $pySpec --paths (Join-Path $root 'python') --paths $root --collect-submodules app --collect-submodules uvicorn --collect-submodules fastapi --collect-submodules starlette --collect-submodules pydantic --collect-submodules anyio --collect-submodules websockets --collect-submodules httpx --collect-submodules httpcore --collect-submodules dotenv --hidden-import simulators.rtsp_source (Join-Path $root 'python/launcher.py')
if ($LASTEXITCODE -ne 0) { throw 'PyInstaller build failed' }
Copy-Item -Path (Join-Path $pyDist '*') -Destination $target -Recurse -Force

$binRoot = Join-Path $target 'bin'
$logs = Join-Path $target 'logs'
$data = Join-Path $target 'data'
$config = Join-Path $target 'config'
$webTarget = Join-Path $target 'web/dist'
$tools = Join-Path $target 'tools'
foreach ($path in @($binRoot,$logs,$data,(Join-Path $data 'media'),$config,$webTarget,$tools)) { New-Item -ItemType Directory -Force -Path $path | Out-Null }

$qtCore = 'C:\Qt\6.8.3\mingw_64\bin\Qt6Core.dll'
$mingwDlls = @('libgcc_s_seh-1.dll','libstdc++-6.dll','libwinpthread-1.dll')
foreach ($module in @('fg-data','fg-ops','fg-device','fg-media')) {
  $dest = Join-Path $binRoot $module
  New-Item -ItemType Directory -Force -Path $dest | Out-Null
  Copy-Item -LiteralPath (Join-Path $root "cpp/$module/build/$module.exe") -Destination $dest -Force
  Copy-Item -LiteralPath $qtCore -Destination $dest -Force
  Copy-Item -LiteralPath 'C:\Qt\6.8.3\mingw_64\bin\Qt6Network.dll' -Destination $dest -Force
  foreach ($dll in $mingwDlls) { Copy-Item -LiteralPath (Join-Path 'C:\Qt\Tools\mingw1310_64\bin' $dll) -Destination $dest -Force }
}
Get-ChildItem -LiteralPath (Join-Path $root 'cpp/fg-media/build') -Filter '*.dll' | Copy-Item -Destination (Join-Path $binRoot 'fg-media') -Force
Copy-Item -LiteralPath (Join-Path $root 'cpp/fg-media/build/ffmpeg.exe') -Destination (Join-Path $binRoot 'fg-media') -Force

Copy-Item -Path (Join-Path $root 'web/dist/*') -Destination $webTarget -Recurse -Force
Copy-Item -LiteralPath (Join-Path $root '.tools/mediamtx/mediamtx.exe') -Destination (Join-Path $tools 'mediamtx.exe') -Force
Copy-Item -LiteralPath (Join-Path $root '.tools/mediamtx/mediamtx.yml') -Destination (Join-Path $tools 'mediamtx.yml') -Force
Copy-Item -LiteralPath (Join-Path $root '.tools/mediamtx/LICENSE') -Destination (Join-Path $tools 'mediamtx-LICENSE.txt') -Force -ErrorAction SilentlyContinue
if (Test-Path -LiteralPath (Join-Path $root 'videos-for-test')) {
  Copy-Item -LiteralPath (Join-Path $root 'videos-for-test') -Destination $target -Recurse -Force
} else {
  New-Item -ItemType Directory -Force -Path (Join-Path $target 'videos-for-test') | Out-Null
}
Copy-Item -LiteralPath (Join-Path $root 'LICENSE') -Destination $target -Force
Copy-Item -LiteralPath (Join-Path $root 'THIRD_PARTY_NOTICES.md') -Destination $target -Force


$provider = [ordered]@{
  name = 'FactoryGuard Test Provider'
  base_url = 'http://100.79.152.48:9931/v1'
  api_mode = 'codex_responses'
  default_model = 'Ornith-1.5-9B-Q4_K_M'
  models = @(
    [ordered]@{ id = 'Ornith-1.5-9B-Q4_K_M'; context_length = 64000 },
    [ordered]@{ id = 'Ornith-1.5-35B-Q4_K_M'; context_length = 256000 }
  )
}
$provider | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $config 'test-provider.json') -Encoding utf8

$rootPassword = [guid]::NewGuid().ToString('N') + 'Aa1!'
$operatorPassword = [guid]::NewGuid().ToString('N') + 'Bb2!'
$simulatorToken = [guid]::NewGuid().ToString('N')
$envLines = @(
  'FG_HOST=127.0.0.1',
  'FG_PORT=9995',
  'FG_LOG_LEVEL=info',
  'FG_COOKIE_SECURE=false',
  'FG_LLM_ALLOWED_HOSTS=100.79.152.48',
  "FG_ROOT_PASSWORD=$rootPassword",
  "FG_OPERATOR_PASSWORD=$operatorPassword",
  "FG_SIMULATOR_TOKEN=$simulatorToken",
  'FG_FFMPEG=bin/fg-media/ffmpeg.exe',
  'FG_MEDIAMTX=tools/mediamtx.exe',
  'FG_VIDEO_DIR=videos-for-test'
  'FG_SECRET_KEY_FILE=data/.factoryguard.key'
)
Set-Content -LiteralPath (Join-Path $target '.env') -Value $envLines -Encoding utf8
Set-Content -LiteralPath (Join-Path $data 'test-credentials.txt') -Value @("root=$rootPassword", "operator=$operatorPassword", "simulatorToken=$simulatorToken") -Encoding utf8
Copy-Item -LiteralPath (Join-Path $root 'scripts/test-template/start.ps1') -Destination $target -Force
Copy-Item -LiteralPath (Join-Path $root 'scripts/test-template/stop.ps1') -Destination $target -Force
Copy-Item -LiteralPath (Join-Path $root 'scripts/test-template/README.md') -Destination $target -Force

$version = [ordered]@{
  builtAt = (Get-Date).ToString('o')
  gitCommit = (git -C $root rev-parse --short HEAD)
  python = (& $Python --version)
  node = (& "$NodeRoot\node.exe" --version)
}
$version | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $target 'VERSION.json') -Encoding utf8
Write-Output "TEST_BUNDLE_READY=$target"
