#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUTPUT_DIR="${ROOT}/videos-for-test"
DURATION=20

usage() {
    cat <<'EOF'
Usage: simulators/generate_test_videos.sh [--duration SECONDS] [--output-dir DIR]

Generate privacy-safe synthetic surveillance recordings for local RTSP and media
pipeline testing. The default output directory is ignored by Git.
EOF
}

while (($# > 0)); do
    case "$1" in
        --duration)
            DURATION="${2:-}"
            shift 2
            ;;
        --output-dir)
            OUTPUT_DIR="${2:-}"
            shift 2
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "unknown argument: $1" >&2
            usage >&2
            exit 2
            ;;
    esac
done

if [[ ! ${DURATION} =~ ^[1-9][0-9]*$ ]]; then
    echo "--duration must be a positive integer number of seconds" >&2
    exit 2
fi

if ! command -v ffmpeg >/dev/null 2>&1 || ! command -v ffprobe >/dev/null 2>&1; then
    echo "ffmpeg and ffprobe are required" >&2
    exit 1
fi

for encoder in libx264 libx265 aac pcm_alaw; do
    if ! ffmpeg -hide_banner -encoders 2>/dev/null | awk '{print $2}' | grep -qx "${encoder}"; then
        echo "missing FFmpeg encoder: ${encoder}" >&2
        exit 1
    fi
done

mkdir -p "${OUTPUT_DIR}"
OUTPUT_DIR="$(cd "${OUTPUT_DIR}" && pwd)"

factory_scene() {
    local width="$1"
    local height="$2"
    local rate="$3"
    local camera="$4"
    local brightness="${5:-0.0}"
    local noise_strength="${6:-8}"

    printf '%s' \
        "color=c=0x101820:s=${width}x${height}:r=${rate}:d=${DURATION}," \
        "drawgrid=w=${width}/20:h=${height}/12:t=2:c=0x334155@0.45," \
        "drawbox=x=${width}*0.08:y=${height}*0.62:w=${width}*0.22:h=${height}*0.22:c=0x475569:t=fill," \
        "drawbox=x=${width}*0.72:y=${height}*0.50:w=${width}*0.18:h=${height}*0.34:c=0x475569:t=fill," \
        "drawbox=x=mod(t*${width}*0.09\\,${width}+${width}*0.10)-${width}*0.10:y=${height}*0.69:w=${width}*0.10:h=${height}*0.09:c=0xf59e0b:t=fill," \
        "drawbox=x=mod(t*${width}*0.04\\,${width}+${width}*0.04)-${width}*0.04:y=${height}*0.45:w=${width}*0.025:h=${height}*0.18:c=0x38bdf8:t=fill," \
        "drawbox=x=${width}*0.04:y=${height}*0.05:w=${width}*0.30:h=${height}*0.08:c=black@0.55:t=fill," \
        "drawtext=text='${camera}  SYNTHETIC FACTORY':x=${width}*0.055:y=${height}*0.07:fontsize=${height}/32:fontcolor=white," \
        "drawtext=text='%{pts\\:hms}':x=${width}*0.74:y=${height}*0.07:fontsize=${height}/32:fontcolor=0x7dd3fc:box=1:boxcolor=black@0.55:boxborderw=12," \
        "eq=brightness=${brightness}:contrast=1.08," \
        "noise=alls=${noise_strength}:allf=t+u,format=yuv420p"
}

audio_input=( -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=${DURATION}" )

echo "[1/4] H.264 + AAC, 1080p30"
ffmpeg -hide_banner -loglevel error -y \
    -f lavfi -i "$(factory_scene 1920 1080 30 CAM-01)" \
    "${audio_input[@]}" \
    -map 0:v:0 -map 1:a:0 -c:v libx264 -preset ultrafast -crf 24 \
    -profile:v high -g 60 -pix_fmt yuv420p -c:a aac -b:a 96k -ar 48000 -ac 2 \
    -shortest -movflags +faststart \
    "${OUTPUT_DIR}/synthetic-factory-h264-aac-1080p30.mp4"

echo "[2/4] H.265, 1440p25, no audio"
ffmpeg -hide_banner -loglevel error -y \
    -f lavfi -i "$(factory_scene 2560 1440 25 CAM-02)" \
    -map 0:v:0 -c:v libx265 -preset ultrafast -crf 30 -x265-params log-level=error \
    -tag:v hvc1 -pix_fmt yuv420p -an \
    "${OUTPUT_DIR}/synthetic-factory-h265-noaudio-1440p25.mp4"

echo "[3/4] H.264 + G.711 A-law, 720p25"
ffmpeg -hide_banner -loglevel error -y \
    -f lavfi -i "$(factory_scene 1280 720 25 CAM-03)" \
    -f lavfi -i "sine=frequency=880:sample_rate=8000:duration=${DURATION}" \
    -map 0:v:0 -map 1:a:0 -c:v libx264 -preset ultrafast -crf 27 \
    -profile:v main -g 50 -pix_fmt yuv420p -c:a pcm_alaw -ar 8000 -ac 1 \
    -shortest \
    "${OUTPUT_DIR}/synthetic-factory-h264-g711alaw-720p25.mkv"

echo "[4/4] H.264 + AAC low-light, 1080p25"
ffmpeg -hide_banner -loglevel error -y \
    -f lavfi -i "$(factory_scene 1920 1080 25 CAM-04 -0.24 28)" \
    -f lavfi -i "sine=frequency=220:sample_rate=48000:duration=${DURATION}" \
    -map 0:v:0 -map 1:a:0 -c:v libx264 -preset ultrafast -crf 30 \
    -profile:v high -g 50 -pix_fmt yuv420p -c:a aac -b:a 64k -ar 48000 -ac 1 \
    -shortest -movflags +faststart \
    "${OUTPUT_DIR}/synthetic-night-h264-aac-1080p25.mp4"

for video in "${OUTPUT_DIR}"/synthetic-*.{mp4,mkv}; do
    [[ -s "${video}" ]] || {
        echo "generated file is missing or empty: ${video}" >&2
        exit 1
    }
    ffprobe -v error -select_streams v:0 -show_entries stream=codec_name,width,height,r_frame_rate \
        -of default=noprint_wrappers=1 "${video}" >/dev/null
done

(
    cd "${OUTPUT_DIR}"
    sha256sum synthetic-*.mp4 synthetic-*.mkv > SHA256SUMS
)

echo "generated synthetic recordings in ${OUTPUT_DIR}"
echo "manifest: ${OUTPUT_DIR}/SHA256SUMS"
