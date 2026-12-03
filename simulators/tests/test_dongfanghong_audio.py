from __future__ import annotations

import math

import pytest

from simulators.generate_dongfanghong_audio import MELODY_BARS, synthesize


def test_each_melody_bar_contains_four_beats() -> None:
    assert all(math.isclose(sum(beats for _, beats in bar), 4.0) for bar in MELODY_BARS)


def test_synthesizer_returns_finite_stereo_audio() -> None:
    left, right = synthesize(1.25, 8000)

    assert len(left) == len(right) == 10000
    assert max(abs(sample) for sample in left) > 0.05
    assert max(abs(sample) for sample in right) > 0.05
    assert all(math.isfinite(sample) and -1.0 <= sample <= 1.0 for sample in left)
    assert all(math.isfinite(sample) and -1.0 <= sample <= 1.0 for sample in right)


def test_synthesizer_is_deterministic() -> None:
    first_left, first_right = synthesize(0.5, 8000)
    second_left, second_right = synthesize(0.5, 8000)

    assert first_left == second_left
    assert first_right == second_right


def test_synthesizer_rejects_invalid_duration() -> None:
    with pytest.raises(ValueError):
        synthesize(0, 8000)
