from __future__ import annotations

import math

import pytest

from simulators.generate_dongfanghong_audio import (
    DEGREE_SEMITONES,
    DO_FREQUENCY_HZ,
    MELODY_EVENTS,
    OSCILLATOR_PROFILE,
    degree_frequency,
    synthesize,
)


def test_melody_uses_only_the_four_historical_scale_degrees() -> None:
    assert {degree for degree, _ in MELODY_EVENTS} == {1, 2, 5, 6}
    assert set(DEGREE_SEMITONES) == {1, 2, 5, 6}


def test_melody_spans_the_supplied_opening_phrase() -> None:
    assert sum(beats for _, beats in MELODY_EVENTS) == pytest.approx(21.0)
    assert MELODY_EVENTS[0] == (5, 1.0)
    assert MELODY_EVENTS[-1] == (1, 2.0)


def test_reference_do_frequency_and_f_major_intervals() -> None:
    assert DO_FREQUENCY_HZ == pytest.approx(698.473)
    assert degree_frequency(1) == pytest.approx(DO_FREQUENCY_HZ, rel=1e-12)
    assert degree_frequency(2) == pytest.approx(784.009434, abs=0.000002)
    assert degree_frequency(5) == pytest.approx(1046.527039, abs=0.000002)
    assert degree_frequency(6) == pytest.approx(1174.686884, abs=0.000002)


def _goertzel_power(samples: list[float], sample_rate: int, frequency: float) -> float:
    coefficient = 2.0 * math.cos(2.0 * math.pi * frequency / sample_rate)
    previous = 0.0
    previous_previous = 0.0
    for sample in samples:
        current = sample + coefficient * previous - previous_previous
        previous_previous, previous = previous, current
    return previous_previous**2 + previous**2 - coefficient * previous * previous_previous


def test_rendered_notes_follow_the_supplied_jianpu() -> None:
    left, _ = synthesize(4.0, 8000)
    checks = ((0.12, 5), (0.82, 6), (1.58, 2), (2.98, 1))
    for start, expected_degree in checks:
        first = round(start * 8000)
        window = list(left[first : first + round(0.25 * 8000)])
        powers = {
            degree: _goertzel_power(window, 8000, degree_frequency(degree))
            for degree in (1, 2, 5, 6)
        }
        assert max(powers, key=powers.get) == expected_degree


def test_timbre_uses_six_oscillators_with_prominent_second_harmonic() -> None:
    assert len(OSCILLATOR_PROFILE) == 6
    assert OSCILLATOR_PROFILE[0][0] == 1.0
    assert OSCILLATOR_PROFILE[1][0] == 2.0
    assert OSCILLATOR_PROFILE[1][1] > OSCILLATOR_PROFILE[2][1]


def test_synthesizer_returns_finite_stereo_audio() -> None:
    left, right = synthesize(1.25, 8000)

    assert len(left) == len(right) == 10000
    assert max(abs(sample) for sample in left) > 0.05
    assert max(abs(sample) for sample in right) > 0.05
    assert all(math.isfinite(sample) and -1.0 <= sample <= 1.0 for sample in left)
    assert all(math.isfinite(sample) and -1.0 <= sample <= 1.0 for sample in right)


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
