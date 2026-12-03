from __future__ import annotations

import math

import pytest

from simulators.generate_dongfanghong_audio import (
    BEAT_SECONDS,
    BEATS_PER_MINUTE,
    DEGREE_SEMITONES,
    DO_FREQUENCY_HZ,
    ENGINEERING_PHRASE_SECONDS,
    HISTORICAL_TUNE_OSCILLATORS,
    MELODY_BEATS,
    MELODY_EVENTS,
    MELODY_PLAYBACK_CYCLES,
    MELODY_SECONDS,
    SCORE_PITCHES,
    TONE_PARTIALS,
    VIBRATO_HZ,
    degree_frequency,
    note_frequency,
    synthesize,
)


def test_melody_uses_only_the_four_historical_scale_degrees() -> None:
    assert {degree for degree, _, _ in MELODY_EVENTS} == {1, 2, 5, 6}
    assert set(SCORE_PITCHES) == {(1, 0), (2, 0), (5, 0), (6, 0), (6, -1), (1, 1)}
    assert set(DEGREE_SEMITONES) == {1, 2, 5, 6}


def test_melody_spans_the_supplied_opening_phrase() -> None:
    assert MELODY_BEATS == pytest.approx(16.0)
    assert sum(beats for _, _, beats in MELODY_EVENTS) == MELODY_BEATS
    assert MELODY_EVENTS[:3] == ((5, 0, 1.0), (5, 0, 0.5), (6, 0, 0.5))
    assert MELODY_EVENTS[-1] == (2, 0, 2.0)
    assert HISTORICAL_TUNE_OSCILLATORS == 6
    assert 3.5 <= VIBRATO_HZ <= 3.9


def test_engineering_loop_is_two_twenty_second_passes() -> None:
    assert MELODY_PLAYBACK_CYCLES == 2
    assert MELODY_BEATS * BEAT_SECONDS == pytest.approx(ENGINEERING_PHRASE_SECONDS)
    assert BEATS_PER_MINUTE == pytest.approx(48.0)
    assert MELODY_SECONDS == pytest.approx(40.0)


def test_reference_do_frequency_and_f_major_intervals() -> None:
    assert DO_FREQUENCY_HZ == pytest.approx(698.473)
    assert degree_frequency(1) == pytest.approx(DO_FREQUENCY_HZ, rel=1e-12)
    assert degree_frequency(2) == pytest.approx(784.009434, abs=0.000002)
    assert degree_frequency(5) == pytest.approx(1046.527039, abs=0.000002)
    assert degree_frequency(6) == pytest.approx(1174.686884, abs=0.000002)
    assert note_frequency(6, -1) == pytest.approx(587.343442, abs=0.000002)
    assert note_frequency(1, 1) == pytest.approx(1396.946, abs=0.001)


def _goertzel_power(samples: list[float], sample_rate: int, frequency: float) -> float:
    coefficient = 2.0 * math.cos(2.0 * math.pi * frequency / sample_rate)
    previous = 0.0
    previous_previous = 0.0
    for sample in samples:
        current = sample + coefficient * previous - previous_previous
        previous_previous, previous = previous, current
    return previous_previous**2 + previous**2 - coefficient * previous * previous_previous


def test_rendered_notes_follow_the_supplied_jianpu() -> None:
    left, _ = synthesize(21.0, 8000)
    check_indexes = {0, 2, 3, 4, 6, 11}
    rendered_pitches: set[tuple[int, int]] = set()
    note_start = 0.0
    for index, (degree, octave, beats) in enumerate(MELODY_EVENTS):
        if index not in check_indexes:
            note_start += beats * BEAT_SECONDS
            continue
        first = round((note_start + beats * BEAT_SECONDS * 0.5) * 8000)
        window = list(left[first : first + round(0.25 * 8000)])
        powers = {
            pitch: _goertzel_power(window, 8000, note_frequency(*pitch)) for pitch in SCORE_PITCHES
        }
        detected = max(powers, key=lambda pitch: powers[pitch])
        assert detected == (degree, octave)
        rendered_pitches.add(detected)
        note_start += beats * BEAT_SECONDS
    assert rendered_pitches == set(SCORE_PITCHES)


def test_timbre_uses_six_partials_with_prominent_second_harmonic() -> None:
    assert len(TONE_PARTIALS) == 6
    assert TONE_PARTIALS[0][0] == 1.0
    assert TONE_PARTIALS[1][0] == 2.0
    assert TONE_PARTIALS[1][1] > TONE_PARTIALS[2][1]


def test_synthesizer_returns_finite_stereo_audio() -> None:
    left, right = synthesize(1.25, 8000)

    assert len(left) == len(right) == 10000
    assert max(abs(sample) for sample in left) > 0.05
    assert max(abs(sample) for sample in right) > 0.05
    assert all(math.isfinite(sample) and -1.0 <= sample <= 1.0 for sample in left)
    assert all(math.isfinite(sample) and -1.0 <= sample <= 1.0 for sample in right)


def test_audio_after_the_two_song_passes_is_silent() -> None:
    left, right = synthesize(MELODY_SECONDS + 1.0, 8000)
    tail_start = round(MELODY_SECONDS * 8000)

    assert not any(left[tail_start:])
    assert not any(right[tail_start:])


def test_mono_output_has_identical_channels() -> None:
    left, right = synthesize(0.5, 8000, mono=True)

    assert left == right
    assert max(abs(sample) for sample in left) > 0.05


def test_synthesizer_is_deterministic() -> None:
    first_left, first_right = synthesize(0.5, 8000)
    second_left, second_right = synthesize(0.5, 8000)

    assert first_left == second_left
    assert first_right == second_right


def test_synthesizer_rejects_invalid_parameters() -> None:
    with pytest.raises(ValueError):
        synthesize(0, 8000)
    with pytest.raises(ValueError):
        synthesize(1.0, 7999)
    with pytest.raises(ValueError):
        degree_frequency(3)
