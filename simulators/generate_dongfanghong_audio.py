from __future__ import annotations

import argparse
import math
import random
import wave
from array import array
from pathlib import Path

# The supplied historical reference pins middle "do" in F major to 698.473 Hz.
# The opening uses only scale degrees 1, 2, 5 and 6.
DO_FREQUENCY_HZ = 698.473
DEGREE_SEMITONES = {
    1: 0,
    2: 2,
    5: 7,
    6: 9,
}

# F-major 2/4 opening as (scale degree, beats). The first note is a one-beat
# pickup; the complete phrase spans 21 beats. This is a synthesizer rendering,
# not a copy of the original satellite recording.
MELODY_EVENTS: tuple[tuple[int, float], ...] = (
    (5, 1.0),
    (6, 1.0),
    (2, 2.0),
    (1, 1.0),
    (6, 1.0),
    (2, 2.0),
    (5, 1.0),
    (6, 1.0),
    (1, 1.0),
    (6, 1.0),
    (5, 1.0),
    (1, 1.0),
    (6, 1.0),
    (2, 2.0),
    (5, 1.0),
    (2, 1.0),
    (1, 2.0),
)

BEATS_PER_MINUTE = 84.0
BEAT_SECONDS = 60.0 / BEATS_PER_MINUTE
PHRASE_GAP_BEATS = 0.5
VIBRATO_HZ = 5.2
VIBRATO_DEPTH = 0.0042
OUTPUT_PEAK = 0.63

# Six phase-independent oscillators create a bright, metallic additive timbre.
# The strong second partial and mild circuit saturation reproduce the thickened
# "aluminium plate" character without sampling an existing performance.
OSCILLATOR_PROFILE: tuple[tuple[float, float], ...] = (
    (1.0, 0.56),
    (2.0, 0.245),
    (3.0, 0.090),
    (4.0, 0.050),
    (5.0, 0.030),
    (6.0, 0.025),
)
OSCILLATOR_PHASES: tuple[float, ...] = (0.00, 0.13, 0.31, 0.47, 0.62, 0.79)


def degree_frequency(degree: int) -> float:
    try:
        semitones = DEGREE_SEMITONES[degree]
    except KeyError as exc:
        raise ValueError(f"unsupported scale degree: {degree}") from exc
    return DO_FREQUENCY_HZ * (2.0 ** (semitones / 12.0))


def _note_envelope(t: float, duration: float) -> float:
    attack = min(0.008, duration * 0.18)
    release = min(0.045, duration * 0.25)
    if t < attack:
        rise = t / attack
    else:
        rise = 1.0
    if t > duration - release:
        fall = max(0.0, (duration - t) / release)
    else:
        fall = 1.0
    plate_decay = 0.72 + 0.28 * math.exp(-3.2 * t)
    return rise * fall * plate_decay


def _add_note(
    left: array[float],
    right: array[float],
    sample_rate: int,
    start: float,
    duration: float,
    degree: int,
) -> None:
    start_index = max(0, int(start * sample_rate))
    count = min(int(duration * sample_rate), len(left) - start_index)
    if count <= 0:
        return

    fundamental = degree_frequency(degree)
    phases = list(OSCILLATOR_PHASES)
    for offset in range(count):
        t = offset / sample_rate
        envelope = _note_envelope(t, duration)
        vibrato = 1.0 + VIBRATO_DEPTH * math.sin(2.0 * math.pi * VIBRATO_HZ * t)
        left_value = 0.0
        right_value = 0.0
        for oscillator, (ratio, gain) in enumerate(OSCILLATOR_PROFILE):
            phases[oscillator] = (phases[oscillator] + fundamental * ratio * vibrato / sample_rate) % 1.0
            partial = math.sin(2.0 * math.pi * phases[oscillator])
            pan = ((oscillator / (len(OSCILLATOR_PROFILE) - 1)) - 0.5) * 0.30
            left_value += partial * gain * (1.0 - pan)
            right_value += partial * gain * (1.0 + pan)

        # Mild nonlinearity adds the odd harmonics characteristic of a simple
        # transistor oscillator and keeps the tone from sounding like a sine.
        left_value = math.tanh(left_value * 1.25)
        right_value = math.tanh(right_value * 1.25)

        # A very short keying transient suggests relay-switched oscillator gates.
        keying = math.exp(-145.0 * t)
        click = keying * (
            math.sin(2.0 * math.pi * 2850.0 * t)
            + 0.35 * math.sin(2.0 * math.pi * 4670.0 * t)
        ) * 0.012
        left[start_index + offset] += (left_value * 0.31 + click) * envelope
        right[start_index + offset] += (right_value * 0.31 + click * 0.88) * envelope


def _add_receiver_texture(left: array[float], right: array[float]) -> None:
    noise = random.Random(0xDF00)
    previous_left = 0.0
    previous_right = 0.0
    for index in range(len(left)):
        raw_left = noise.uniform(-1.0, 1.0)
        raw_right = noise.uniform(-1.0, 1.0)
        high_left = raw_left - previous_left * 0.94
        high_right = raw_right - previous_right * 0.94
        previous_left = raw_left
        previous_right = raw_right
        left[index] += high_left * 0.0016
        right[index] += high_right * 0.0015


def synthesize(
    duration: float,
    sample_rate: int,
    *,
    mono: bool = False,
) -> tuple[array[float], array[float]]:
    if duration <= 0:
        raise ValueError("duration must be positive")
    if sample_rate < 8000:
        raise ValueError("sample rate must be at least 8000")

    sample_count = round(duration * sample_rate)
    left = array("f", [0.0]) * sample_count
    right = array("f", [0.0]) * sample_count

    phrase_beats = sum(beats for _, beats in MELODY_EVENTS)
    cycle_seconds = (phrase_beats + PHRASE_GAP_BEATS) * BEAT_SECONDS
    phrase_index = 0
    while phrase_index * cycle_seconds < duration:
        note_start = phrase_index * cycle_seconds
        for degree, beats in MELODY_EVENTS:
            if note_start >= duration:
                break
            _add_note(
                left,
                right,
                sample_rate,
                note_start,
                beats * BEAT_SECONDS,
                degree,
            )
            note_start += beats * BEAT_SECONDS
        phrase_index += 1

    _add_receiver_texture(left, right)

    if mono:
        combined = array("f", ((left[index] + right[index]) * 0.5 for index in range(sample_count)))
        left = combined
        right = array("f", combined)

    peak = max(1.0e-9, max(abs(sample) for sample in left), max(abs(sample) for sample in right))
    scale = OUTPUT_PEAK / peak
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


def write_wave(
    path: Path,
    left: array[float],
    right: array[float],
    sample_rate: int,
    *,
    mono: bool,
) -> None:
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
    parser = argparse.ArgumentParser(
        description="Generate the F-major Dongfanghong six-oscillator test soundtrack"
    )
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
