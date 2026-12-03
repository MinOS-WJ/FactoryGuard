from __future__ import annotations

import argparse
import math
import random
import wave
from array import array
from pathlib import Path

BEATS_PER_MINUTE = 96.0
BEAT_SECONDS = 60.0 / BEATS_PER_MINUTE


def _add_motor_hum(left: array[float], right: array[float], sample_rate: int) -> None:
    phase_left = 0.0
    phase_right = 0.0
    for index in range(len(left)):
        t = index / sample_rate
        speed = 1.0 + 0.045 * math.sin(2.0 * math.pi * 0.075 * t)
        frequency = 52.0 * speed + 2.5 * math.sin(2.0 * math.pi * 0.21 * t)
        phase_left += frequency / sample_rate
        phase_right += frequency * 1.0015 / sample_rate
        hum_left = math.sin(2.0 * math.pi * phase_left) + 0.34 * math.sin(4.0 * math.pi * phase_left)
        hum_right = math.sin(2.0 * math.pi * phase_right) + 0.34 * math.sin(4.0 * math.pi * phase_right)
        left[index] += hum_left * 0.085
        right[index] += hum_right * 0.082


def _add_metal_tick(
    left: array[float],
    right: array[float],
    sample_rate: int,
    start: float,
    gain: float,
    seed: int,
) -> None:
    start_index = max(0, int(start * sample_rate))
    duration = 0.085
    count = min(int(duration * sample_rate), len(left) - start_index)
    noise = random.Random(seed)
    for offset in range(count):
        t = offset / sample_rate
        envelope = math.exp(-42.0 * t)
        ring = math.sin(2.0 * math.pi * 1450.0 * t) + 0.55 * math.sin(2.0 * math.pi * 2310.0 * t)
        strike = ring * 0.22 + noise.uniform(-1.0, 1.0) * 0.18
        left[start_index + offset] += strike * envelope * gain * 0.62
        right[start_index + offset] += strike * envelope * gain * 0.48


def _add_relay_click(
    left: array[float],
    right: array[float],
    sample_rate: int,
    start: float,
    seed: int,
    pan_right: bool,
) -> None:
    start_index = max(0, int(start * sample_rate))
    duration = 0.12
    count = min(int(duration * sample_rate), len(left) - start_index)
    noise = random.Random(seed)
    previous = 0.0
    for offset in range(count):
        t = offset / sample_rate
        raw = noise.uniform(-1.0, 1.0)
        high_pass = raw - previous * 0.92
        previous = raw
        envelope = math.exp(-34.0 * t)
        thump = math.sin(2.0 * math.pi * (120.0 + 260.0 * math.exp(-40.0 * t)) * t)
        value = (high_pass * 0.30 + thump * 0.22) * envelope
        if pan_right:
            left[start_index + offset] += value * 0.42
            right[start_index + offset] += value * 0.72
        else:
            left[start_index + offset] += value * 0.72
            right[start_index + offset] += value * 0.42


def _add_servo_sweep(
    left: array[float],
    right: array[float],
    sample_rate: int,
    start: float,
    duration: float,
    pan_right: bool,
) -> None:
    start_index = max(0, int(start * sample_rate))
    count = min(int(duration * sample_rate), len(left) - start_index)
    phase = 0.0
    for offset in range(count):
        t = offset / sample_rate
        progress = offset / max(1, count - 1)
        frequency = 360.0 + 620.0 * progress + 24.0 * math.sin(2.0 * math.pi * 7.0 * t)
        phase += frequency / sample_rate
        envelope = min(1.0, progress / 0.08, (1.0 - progress) / 0.12)
        square = 1.0 if phase % 1.0 < 0.38 else -1.0
        value = square * max(0.0, envelope) * 0.085
        if pan_right:
            left[start_index + offset] += value * 0.38
            right[start_index + offset] += value * 0.68
        else:
            left[start_index + offset] += value * 0.68
            right[start_index + offset] += value * 0.38


def _add_pneumatic_hiss(
    left: array[float],
    right: array[float],
    sample_rate: int,
    start: float,
    seed: int,
) -> None:
    start_index = max(0, int(start * sample_rate))
    duration = 0.72
    count = min(int(duration * sample_rate), len(left) - start_index)
    noise = random.Random(seed)
    previous = 0.0
    for offset in range(count):
        t = offset / sample_rate
        raw = noise.uniform(-1.0, 1.0)
        high_pass = raw - previous * 0.65
        previous = raw
        envelope = math.sin(math.pi * min(1.0, t / duration)) ** 2
        value = high_pass * envelope * 0.12
        left[start_index + offset] += value * 0.75
        right[start_index + offset] += value * 0.58


def synthesize(duration: float, sample_rate: int, *, mono: bool = False) -> tuple[array[float], array[float]]:
    if duration <= 0:
        raise ValueError("duration must be positive")
    if sample_rate < 8000:
        raise ValueError("sample rate must be at least 8000")

    sample_count = round(duration * sample_rate)
    left = array("f", [0.0]) * sample_count
    right = array("f", [0.0]) * sample_count

    _add_motor_hum(left, right, sample_rate)

    tick_interval = BEAT_SECONDS / 2.0
    tick_count = int(duration / tick_interval) + 1
    for tick in range(tick_count):
        strength = 0.15 if tick % 4 else 0.25
        _add_metal_tick(left, right, sample_rate, tick * tick_interval, strength, seed=1000 + tick)

    relay_interval = BEAT_SECONDS * 2.0
    relay_count = int(duration / relay_interval) + 1
    for relay in range(relay_count):
        _add_relay_click(
            left,
            right,
            sample_rate,
            relay * relay_interval + BEAT_SECONDS * 0.25,
            seed=2000 + relay,
            pan_right=relay % 2 == 1,
        )

    servo_interval = 5.0
    servo_count = int(duration / servo_interval) + 1
    for servo in range(servo_count):
        start = servo * servo_interval + 1.1
        if start >= duration:
            break
        _add_servo_sweep(left, right, sample_rate, start, 1.35, pan_right=servo % 2 == 0)

    hiss_interval = 7.5
    hiss_count = int(duration / hiss_interval) + 1
    for hiss in range(hiss_count):
        start = hiss * hiss_interval + 3.0
        if start >= duration:
            break
        _add_pneumatic_hiss(left, right, sample_rate, start, seed=3000 + hiss)

    if mono:
        combined = array("f", ((left[index] + right[index]) * 0.5 for index in range(sample_count)))
        left = combined
        right = array("f", combined)

    peak = max(1.0e-9, max(abs(sample) for sample in left), max(abs(sample) for sample in right))
    scale = 0.89 / peak
    fade_samples = min(int(0.025 * sample_rate), sample_count // 2)
    for index in range(sample_count):
        fade = 1.0
        if index < fade_samples:
            fade = index / fade_samples
        elif index >= sample_count - fade_samples:
            fade = (sample_count - index - 1) / fade_samples
        left[index] = max(-1.0, min(1.0, left[index] * scale * fade))
        right[index] = max(-1.0, min(1.0, right[index] * scale * fade))
    return left, right


def write_wave(path: Path, left: array[float], right: array[float], sample_rate: int, *, mono: bool) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    samples = array("h")
    if mono:
        samples.extend(round(sample * 32767.0) for sample in left)
        channels = 1
    else:
        for left_sample, right_sample in zip(left, right, strict=True):
            samples.append(round(left_sample * 32767.0))
            samples.append(round(right_sample * 32767.0))
        channels = 2
    with wave.open(str(path), "wb") as output:
        output.setnchannels(channels)
        output.setsampwidth(2)
        output.setframerate(sample_rate)
        output.writeframes(samples.tobytes())


def main() -> int:
    parser = argparse.ArgumentParser(description="Generate a synthetic industrial machinery soundtrack")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--duration", type=float, default=20.0)
    parser.add_argument("--sample-rate", type=int, default=48000)
    parser.add_argument("--mono", action="store_true")
    args = parser.parse_args()

    left, right = synthesize(args.duration, args.sample_rate, mono=args.mono)
    write_wave(args.output, left, right, args.sample_rate, mono=args.mono)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
