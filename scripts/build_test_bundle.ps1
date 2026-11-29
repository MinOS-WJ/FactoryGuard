param(
  [string]$Python = 'C:\Users\13871\miniconda3\envs\factoryguard\python.exe',
  [string]$NodeRoot = 'C:\Users\13871\Desktop\FG3.0\.tools\node\node-v24.22.3-win-x64',
  [string]$CMake = 'C:\Qt\Tools\CMake_64\bin\cmake.exe',
  [string]$CTest = 'C:\Qt\Tools\CMake_64\bin\ctest.exe',
  [switch]$SkipBuilds
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Split-Path -Parent $PSScriptRoot)).Path
$bundleRoot = Join-Path $root 'testbuild'
$appTarget = Join-Path $bundleRoot 'app'
$simTarget = Join-Path $bundleRoot 'rtsp-simulator'
if (Test-Path -LiteralPath $bundleRoot) {
  $resolvedTarget = (Resolve-Path -LiteralPath $bundleRoot).Path
  if (-not $resolvedTarget.StartsWith($root + '\')) { throw "unsafe test target: $resolvedTarget" }
  Remove-Item -LiteralPath $resolvedTarget -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $bundleRoot,$appTarget,$simTarget | Out-Null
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

$appDist = Join-Path $root 'python/build/pyinstaller-app/factoryguard'
$simDist = Join-Path $root 'python/build/pyinstaller-simulator/rtsp-simulator'
& $Python -m PyInstaller --noconfirm --clean --onedir --windowed --contents-directory _internal --name factoryguard `
  --distpath (Join-Path $root 'python/build/pyinstaller-app') `
  --workpath (Join-Path $root 'python/build/pyinstaller-app-work') `
  --specpath (Join-Path $root 'python/build/pyinstaller-app-spec') `
  --paths (Join-Path $root 'python') --paths $root `
  --collect-submodules app --collect-submodules uvicorn --collect-submodules fastapi `
  --collect-submodules starlette --collect-submodules pydantic --collect-submodules anyio `
  --collect-submodules websockets --collect-submodules httpx --collect-submodules httpcore `
  --collect-submodules dotenv --hidden-import simulators.rtsp_source `
  --hidden-import tkinter --hidden-import tkinter.ttk (Join-Path $root 'python/launcher.py')
if ($LASTEXITCODE -ne 0) { throw 'PyInstaller app build failed' }

& $Python -m PyInstaller --noconfirm --clean --onedir --windowed --contents-directory _internal --name rtsp-simulator `
  --distpath (Join-Path $root 'python/build/pyinstaller-simulator') `
  --workpath (Join-Path $root 'python/build/pyinstaller-simulator-work') `
  --specpath (Join-Path $root 'python/build/pyinstaller-simulator-spec') `
  --paths $root --paths (Join-Path $root 'simulators') --collect-submodules simulators `
  --hidden-import tkinter --hidden-import tkinter.ttk `
  (Join-Path $root 'simulators/rtsp_cli.py')
if ($LASTEXITCODE -ne 0) { throw 'PyInstaller simulator build failed' }

Copy-Item -Path (Join-Path $appDist '*') -Destination $appTarget -Recurse -Force
Copy-Item -Path (Join-Path $simDist '*') -Destination $simTarget -Recurse -Force
$appLib = Join-Path $appTarget 'lib'
New-Item -ItemType Directory -Force -Path $appLib | Out-Null
Copy-Item -LiteralPath (Join-Path $appTarget '_internal/_tcl_data') -Destination (Join-Path $appLib 'tcl8.6') -Recurse -Force
Copy-Item -LiteralPath (Join-Path $appTarget '_internal/_tk_data') -Destination (Join-Path $appLib 'tk8.6') -Recurse -Force
if (Test-Path -LiteralPath (Join-Path $appTarget '_internal/tcl8')) {
  Copy-Item -LiteralPath (Join-Path $appTarget '_internal/tcl8') -Destination (Join-Path $appLib 'tcl8') -Recurse -Force
}
$simLib = Join-Path $simTarget 'lib'
New-Item -ItemType Directory -Force -Path $simLib | Out-Null
Copy-Item -LiteralPath (Join-Path $simTarget '_internal/_tcl_data') -Destination (Join-Path $simLib 'tcl8.6') -Recurse -Force
Copy-Item -LiteralPath (Join-Path $simTarget '_internal/_tk_data') -Destination (Join-Path $simLib 'tk8.6') -Recurse -Force
if (Test-Path -LiteralPath (Join-Path $simTarget '_internal/tcl8')) {
  Copy-Item -LiteralPath (Join-Path $simTarget '_internal/tcl8') -Destination (Join-Path $simLib 'tcl8') -Recurse -Force
}

$binRoot = Join-Path $appTarget 'bin'
$logs = Join-Path $appTarget 'logs'
$data = Join-Path $appTarget 'data'
$config = Join-Path $appTarget 'config'
$webTarget = Join-Path $appTarget 'web/dist'
foreach ($path in @($binRoot,$logs,$data,(Join-Path $data 'media'),$config,$webTarget)) { New-Item -ItemType Directory -Force -Path $path | Out-Null }

$qtRoot = 'C:\Qt\6.8.3\mingw_64\bin'
$mingwDlls = @('libgcc_s_seh-1.dll','libstdc++-6.dll','libwinpthread-1.dll')
foreach ($module in @('fg-data','fg-ops','fg-device','fg-media')) {
  $dest = Join-Path $binRoot $module
  New-Item -ItemType Directory -Force -Path $dest | Out-Null
  Copy-Item -LiteralPath (Join-Path $root "cpp/$module/build/$module.exe") -Destination $dest -Force
  Copy-Item -LiteralPath (Join-Path $qtRoot 'Qt6Core.dll') -Destination $dest -Force
  Copy-Item -LiteralPath (Join-Path $qtRoot 'Qt6Network.dll') -Destination $dest -Force
  foreach ($dll in $mingwDlls) { Copy-Item -LiteralPath (Join-Path 'C:\Qt\Tools\mingw1310_64\bin' $dll) -Destination $dest -Force }
}
Get-ChildItem -LiteralPath (Join-Path $root 'cpp/fg-media/build') -Filter '*.dll' | Copy-Item -Destination (Join-Path $binRoot 'fg-media') -Force
Copy-Item -LiteralPath (Join-Path $root 'cpp/fg-media/build/ffmpeg.exe') -Destination (Join-Path $binRoot 'fg-media') -Force
Copy-Item -Path (Join-Path $root 'web/dist/*') -Destination $webTarget -Recurse -Force

$simReadme = @(
  'FactoryGuard RTSP Simulator',
  '',
  'Double-click rtsp-simulator.exe to open the graphical controller.',
  'Choose 1-4 channels, then click the start button. Click stop or close the window to stop all streams.',
  '',
  'RTSP URLs:',
  '  rtsp://127.0.0.1:8554/ch1',
  '  rtsp://127.0.0.1:8554/ch2',
  '  rtsp://127.0.0.1:8554/ch3',
  '  rtsp://127.0.0.1:8554/ch4',
  '',
  'The main FactoryGuard launcher starts this simulator automatically in headless mode.',
  'Do not start a second simulator while FactoryGuard is already running; port 8554 will be occupied.',
  'Runtime logs are written to this directory under logs\.'
) -join [Environment]::NewLine
Set-Content -LiteralPath (Join-Path $simTarget 'README.txt') -Value $simReadme -Encoding utf8
$simTools = Join-Path $simTarget 'tools'
$simFfmpeg = Join-Path $simTools 'ffmpeg'
$simMediamtx = Join-Path $simTools 'mediamtx'
$simVideos = Join-Path $simTarget 'videos'
foreach ($path in @($simTools,$simFfmpeg,$simMediamtx,$simVideos)) { New-Item -ItemType Directory -Force -Path $path | Out-Null }
Get-ChildItem -LiteralPath (Join-Path $root 'cpp/fg-media/ffmpeg/bin') -File | Copy-Item -Destination $simFfmpeg -Force
Copy-Item -LiteralPath (Join-Path $root '.tools/mediamtx/mediamtx.exe') -Destination (Join-Path $simMediamtx 'mediamtx.exe') -Force
Copy-Item -LiteralPath (Join-Path $root '.tools/mediamtx/mediamtx.yml') -Destination (Join-Path $simMediamtx 'mediamtx.yml') -Force
Copy-Item -LiteralPath (Join-Path $root '.tools/mediamtx/LICENSE') -Destination (Join-Path $simMediamtx 'LICENSE') -Force -ErrorAction SilentlyContinue
if (Test-Path -LiteralPath (Join-Path $root 'videos-for-test')) {
  Copy-Item -Path (Join-Path $root 'videos-for-test/*') -Destination $simVideos -Recurse -Force
}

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

$operatorPassword = [guid]::NewGuid().ToString('N') + 'Bb2!'
$simulatorToken = [guid]::NewGuid().ToString('N')
$keyBytes = New-Object byte[] 16
$rng = [Security.Cryptography.RandomNumberGenerator]::Create()
try { $rng.GetBytes($keyBytes) } finally { $rng.Dispose() }
$bootstrapKey = -join ($keyBytes | ForEach-Object { $_.ToString('x2') })
$bootstrapKeyHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($bootstrapKey))).ToLowerInvariant()
$appEnv = @(
  'FG_HOST=127.0.0.1',
  'FG_PORT=9995',
  'FG_LOG_LEVEL=info',
  'FG_COOKIE_SECURE=false',
  'FG_LLM_ALLOWED_HOSTS=100.79.152.48',
  'FG_DEVICE_SIMULATOR_FALLBACK=1',
  "FG_OPERATOR_PASSWORD=$operatorPassword",
  "FG_SIMULATOR_TOKEN=$simulatorToken",
  "FG_BOOTSTRAP_KEY_HASH=$bootstrapKeyHash",
  'FG_FFMPEG=../rtsp-simulator/tools/ffmpeg/ffmpeg.exe',
  'FG_MEDIAMTX=../rtsp-simulator/tools/mediamtx/mediamtx.exe',
  'FG_VIDEO_DIR=../rtsp-simulator/videos',
  'FG_SIMULATOR_EXE=../rtsp-simulator/rtsp-simulator.exe',
  'FG_SECRET_KEY_FILE=data/.factoryguard.key'
)
Set-Content -LiteralPath (Join-Path $appTarget '.env') -Value $appEnv -Encoding utf8
$simEnv = @(
  'FG_FFMPEG=tools/ffmpeg/ffmpeg.exe',
  'FG_MEDIAMTX=tools/mediamtx/mediamtx.exe',
  'FG_VIDEO_DIR=videos'
)
Set-Content -LiteralPath (Join-Path $simTarget '.env') -Value $simEnv -Encoding utf8
$launcherConfig = [ordered]@{ host = '127.0.0.1'; port = 9995 }
$launcherConfig | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $config 'launcher.json') -Encoding utf8
Set-Content -LiteralPath (Join-Path $data 'test-credentials.txt') -Value @('root=create on first launch', "operator=$operatorPassword", "simulatorToken=$simulatorToken") -Encoding utf8

$readme = @(
  'FactoryGuard Windows Test Build',
  '',
  '1. Double-click app\factoryguard.exe.',
  '2. The launcher starts the web service and rtsp-simulator automatically.',
  '3. On first launch, create the only root administrator in the browser.',
  '4. Use "Stop Service" in the launcher window, or close the window, to stop all services.',
  '',
  'Layout:',
  '  app\              main application and PyInstaller runtime',
  '  rtsp-simulator\   standalone automatic RTSP/ONVIF test tool',
  '  VERSION.json      build metadata',
  '',
  'The operator and simulator credentials are stored in app\data\test-credentials.txt.',
  'The one-time initialization key is stored in INITIAL-ROOT-KEY.txt and must be distributed separately.'
) -join [Environment]::NewLine
$keyNotice = @(
  'FactoryGuard 128-bit root initialization key',
  '',
  "KEY=$bootstrapKey",
  '',
  'Distribute this key separately to the management team member responsible for root initialization.',
  'The application stores only its SHA-256 hash. Delete this file after the root account is initialized.'
) -join [Environment]::NewLine
Set-Content -LiteralPath (Join-Path $bundleRoot 'INITIAL-ROOT-KEY.txt') -Value $keyNotice -Encoding utf8
Set-Content -LiteralPath (Join-Path $bundleRoot 'README.txt') -Value $readme -Encoding utf8
Copy-Item -LiteralPath (Join-Path $root 'LICENSE') -Destination $bundleRoot -Force
Copy-Item -LiteralPath (Join-Path $root 'THIRD_PARTY_NOTICES.md') -Destination $bundleRoot -Force

$version = [ordered]@{
  builtAt = (Get-Date).ToString('o')
  gitCommit = (git -C $root rev-parse --short HEAD)
  python = (& $Python --version)
  node = (& "$NodeRoot\node.exe" --version)
}
$version | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $bundleRoot 'VERSION.json') -Encoding utf8
Write-Output "TEST_BUNDLE_READY=$bundleRoot"
