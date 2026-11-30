#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TARGET="$ROOT/testbuild-linux"
PYTHON="${PYTHON:-python3}"
CMAKE="${CMAKE:-cmake}"
MEDIAMTX_BIN="${MEDIAMTX_BIN:-$ROOT/.tools/mediamtx/mediamtx-linux-x86_64}"
FFMPEG_BIN="${FFMPEG_BIN:-$(command -v ffmpeg || true)}"
MEDIAMTX_CONFIG="${MEDIAMTX_CONFIG:-$(dirname "$MEDIAMTX_BIN")/mediamtx.yml}"
MEDIAMTX_LICENSE="${MEDIAMTX_LICENSE:-$(dirname "$MEDIAMTX_BIN")/LICENSE}"
TEST_LLM_BASE_URL="${TEST_LLM_BASE_URL:-}"
TEST_LLM_MODEL="${TEST_LLM_MODEL:-}"
TEST_LLM_API_MODE="${TEST_LLM_API_MODE:-codex_responses}"
TEST_LLM_ALLOWED_HOSTS="${TEST_LLM_ALLOWED_HOSTS:-127.0.0.1,localhost}"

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
  --hidden-import tkinter --hidden-import tkinter.ttk \
  "$ROOT/python/launcher.py"
cp -a "$ROOT/python/build/pyinstaller/factoryguard/." "$TARGET/"

cp "$MEDIAMTX_BIN" "$TARGET/tools/mediamtx"
chmod +x "$TARGET/tools/mediamtx"
cp "$MEDIAMTX_CONFIG" "$TARGET/tools/mediamtx.yml"
cp "$MEDIAMTX_LICENSE" "$TARGET/tools/mediamtx-LICENSE.txt" 2>/dev/null || true
if [[ -d "$ROOT/videos-for-test" ]]; then cp -a "$ROOT/videos-for-test" "$TARGET/"; fi
cp "$ROOT/LICENSE" "$ROOT/THIRD_PARTY_NOTICES.md" "$TARGET/"

BOOTSTRAP_KEY="$("$PYTHON" -c 'import secrets; print(secrets.token_hex(16))')"
BOOTSTRAP_KEY_HASH="$("$PYTHON" -c 'import hashlib,sys; print(hashlib.sha256(sys.argv[1].encode()).hexdigest())' "$BOOTSTRAP_KEY")"
OPERATOR_PASSWORD="$("$PYTHON" -c 'import secrets; print(secrets.token_urlsafe(24))')"
SIMULATOR_TOKEN="$("$PYTHON" -c 'import secrets; print(secrets.token_hex(16))')"
cat >"$TARGET/.env" <<ENV
FG_HOST=127.0.0.1
FG_PORT=9995
FG_LOG_LEVEL=info
FG_COOKIE_SECURE=false
FG_LLM_ALLOWED_HOSTS=$TEST_LLM_ALLOWED_HOSTS
FG_BOOTSTRAP_KEY_HASH=$BOOTSTRAP_KEY_HASH
FG_DEVICE_SIMULATOR_FALLBACK=1
FG_OPERATOR_PASSWORD=$OPERATOR_PASSWORD
FG_SIMULATOR_TOKEN=$SIMULATOR_TOKEN
FG_FFMPEG=$FFMPEG_BIN
FG_MEDIAMTX=tools/mediamtx
FG_VIDEO_DIR=videos-for-test
FG_SECRET_KEY_FILE=data/.factoryguard.key
ENV
printf 'root=create on first launch\noperator=%s\nsimulatorToken=%s\n' "$OPERATOR_PASSWORD" "$SIMULATOR_TOKEN" >"$TARGET/data/test-credentials.txt"
printf 'FactoryGuard 128-bit root initialization key\n\nKEY=%s\n\nDistribute this key separately. Delete this file after root initialization.\n' "$BOOTSTRAP_KEY" >"$TARGET/INITIAL-ROOT-KEY.txt"
chmod 600 "$TARGET/data/test-credentials.txt" "$TARGET/INITIAL-ROOT-KEY.txt" "$TARGET/.env"

if [[ -n "$TEST_LLM_BASE_URL" || -n "$TEST_LLM_MODEL" ]]; then
  if [[ -z "$TEST_LLM_BASE_URL" || -z "$TEST_LLM_MODEL" ]]; then
    echo "Set both TEST_LLM_BASE_URL and TEST_LLM_MODEL, or neither." >&2
    exit 2
  fi
  "$PYTHON" - "$TARGET/config/test-provider.json" "$TEST_LLM_BASE_URL" "$TEST_LLM_MODEL" "$TEST_LLM_API_MODE" <<'PY'
import json
import sys
from pathlib import Path

target, base_url, model, api_mode = sys.argv[1:]
Path(target).write_text(
    json.dumps(
        {
            "name": "FactoryGuard Test Provider",
            "base_url": base_url,
            "api_mode": api_mode,
            "default_model": model,
            "models": [{"id": model}],
        },
        ensure_ascii=False,
        indent=2,
    )
    + "\n",
    encoding="utf-8",
)
PY
fi
cp "$ROOT/scripts/test-template/start.sh" "$TARGET/start.sh"
cp "$ROOT/scripts/test-template/stop.sh" "$TARGET/stop.sh"
cp "$ROOT/scripts/test-template/README-linux.md" "$TARGET/README.md"
chmod +x "$TARGET/start.sh" "$TARGET/stop.sh"
printf 'TEST_BUNDLE_READY=%s\n' "$TARGET"
