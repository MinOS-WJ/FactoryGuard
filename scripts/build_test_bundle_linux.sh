#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TARGET="$ROOT/testbuild-linux"
PYTHON="${PYTHON:-python3}"
CMAKE="${CMAKE:-cmake}"
MEDIAMTX_BIN="${MEDIAMTX_BIN:-$ROOT/.tools/mediamtx/mediamtx-linux-x86_64}"
FFMPEG_BIN="${FFMPEG_BIN:-$(command -v ffmpeg || true)}"

if [[ ! -x "$MEDIAMTX_BIN" ]]; then
  echo "MediaMTX Linux binary not found: $MEDIAMTX_BIN" >&2
  echo "Set MEDIAMTX_BIN to the Ubuntu x86_64 MediaMTX executable." >&2
  exit 2
fi
if [[ -z "$FFMPEG_BIN" || ! -x "$FFMPEG_BIN" ]]; then
  echo "FFmpeg not found. Install ffmpeg or set FFMPEG_BIN." >&2
  exit 2
fi

rm -rf "$TARGET"
mkdir -p "$TARGET"/{bin,data/media,config,logs,tools,web/dist}

for module in fg-data fg-ops fg-device fg-media; do
  "$CMAKE" -S "$ROOT/cpp/$module" -B "$ROOT/cpp/$module/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="${CMAKE_PREFIX_PATH:-/usr}"
  "$CMAKE" --build "$ROOT/cpp/$module/build"
  ctest --test-dir "$ROOT/cpp/$module/build" --output-on-failure
  mkdir -p "$TARGET/bin/$module"
  cp "$ROOT/cpp/$module/build/$module" "$TARGET/bin/$module/$module"
done

cd "$ROOT/web"
npm ci --no-audit --no-fund
npm run build
cd "$ROOT"
cp -a "$ROOT/web/dist/." "$TARGET/web/dist/"

"$PYTHON" -m PyInstaller --noconfirm --clean --onedir --contents-directory _internal \
  --name factoryguard \
  --distpath "$ROOT/python/build/pyinstaller" \
  --workpath "$ROOT/python/build/pyinstaller-work" \
  --specpath "$ROOT/python/build/pyinstaller-spec" \
  --paths "$ROOT/python" --paths "$ROOT" \
  --collect-submodules app --collect-submodules uvicorn --collect-submodules fastapi \
  --collect-submodules starlette --collect-submodules pydantic --collect-submodules anyio \
  --collect-submodules websockets --collect-submodules httpx --collect-submodules httpcore \
  --collect-submodules dotenv --hidden-import simulators.rtsp_source \
  "$ROOT/python/launcher.py"
cp -a "$ROOT/python/build/pyinstaller/factoryguard/." "$TARGET/"

cp "$MEDIAMTX_BIN" "$TARGET/tools/mediamtx"
chmod +x "$TARGET/tools/mediamtx"
cp "$ROOT/.tools/mediamtx/mediamtx.yml" "$TARGET/tools/mediamtx.yml"
cp "$ROOT/.tools/mediamtx/LICENSE" "$TARGET/tools/mediamtx-LICENSE.txt" 2>/dev/null || true
if [[ -d "$ROOT/videos-for-test" ]]; then cp -a "$ROOT/videos-for-test" "$TARGET/"; fi
cp "$ROOT/LICENSE" "$ROOT/THIRD_PARTY_NOTICES.md" "$TARGET/"

ROOT_PASSWORD="$("$PYTHON" -c 'import secrets; print(secrets.token_urlsafe(24))')"
OPERATOR_PASSWORD="$("$PYTHON" -c 'import secrets; print(secrets.token_urlsafe(24))')"
SIMULATOR_TOKEN="$("$PYTHON" -c 'import secrets; print(secrets.token_hex(16))')"
cat >"$TARGET/.env" <<ENV
FG_HOST=127.0.0.1
FG_PORT=9995
FG_LOG_LEVEL=info
FG_COOKIE_SECURE=false
FG_LLM_ALLOWED_HOSTS=100.79.152.48
FG_ROOT_PASSWORD=$ROOT_PASSWORD
FG_OPERATOR_PASSWORD=$OPERATOR_PASSWORD
FG_SIMULATOR_TOKEN=$SIMULATOR_TOKEN
FG_FFMPEG=$FFMPEG_BIN
FG_MEDIAMTX=tools/mediamtx
FG_VIDEO_DIR=videos-for-test
FG_SECRET_KEY_FILE=data/.factoryguard.key
ENV
printf 'root=%s\noperator=%s\nsimulatorToken=%s\n' "$ROOT_PASSWORD" "$OPERATOR_PASSWORD" "$SIMULATOR_TOKEN" >"$TARGET/data/test-credentials.txt"
chmod 600 "$TARGET/data/test-credentials.txt" "$TARGET/.env"

cat >"$TARGET/config/test-provider.json" <<'JSON'
{
  "name": "FactoryGuard Test Provider",
  "base_url": "http://100.79.152.48:9931/v1",
  "api_mode": "codex_responses",
  "default_model": "Ornith-1.5-9B-Q4_K_M",
  "models": [
    {"id": "Ornith-1.5-9B-Q4_K_M", "context_length": 64000},
    {"id": "Ornith-1.5-35B-Q4_K_M", "context_length": 256000}
  ]
}
JSON
cp "$ROOT/scripts/test-template/start.sh" "$TARGET/start.sh"
cp "$ROOT/scripts/test-template/stop.sh" "$TARGET/stop.sh"
cp "$ROOT/scripts/test-template/README-linux.md" "$TARGET/README.md"
chmod +x "$TARGET/start.sh" "$TARGET/stop.sh"
printf 'TEST_BUNDLE_READY=%s\n' "$TARGET"
