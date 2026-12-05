from __future__ import annotations

import pytest

from simulators.full_flow_smoke import (
    SmokeError,
    SmokeSummary,
    cookie_header,
    count_audit_entries,
    evidence_from_incident,
    extract_hls_segments,
    parse_content_range,
    validate_hls_streams,
)


def test_extract_hls_segments_accepts_only_segment_lines() -> None:
    playlist = """#EXTM3U
#EXT-X-VERSION:3
#EXTINF:4.000,
segment-001.ts
#EXT-X-DISCONTINUITY
clip_02.m4s
../escape.ts
not-a-segment.txt
"""

    assert extract_hls_segments(playlist) == ["segment-001.ts", "clip_02.m4s"]


def test_extract_hls_segments_ignores_blank_and_comment_lines() -> None:
    assert extract_hls_segments("\n#EXTM3U\n  \n#EXTINF:1.0,\n") == []


def test_parse_content_range_accepts_valid_ranges() -> None:
    assert parse_content_range("bytes 0-0/100") == (0, 0, 100)
    assert parse_content_range("bytes 10-19/20") == (10, 19, 20)


def test_parse_content_range_rejects_invalid_ranges() -> None:
    assert parse_content_range("items 0-0/100") is None
    assert parse_content_range("bytes 1-3/100") == (1, 3, 100)
    assert parse_content_range("bytes 3-1/100") is None
    assert parse_content_range("bytes 0-100/100") is None
    assert parse_content_range("bytes 0-0/0") is None
    assert parse_content_range("bytes */100") is None


def test_validate_hls_streams_requires_video_and_aac_audio() -> None:
    validate_hls_streams(
        {
            "streams": [
                {"codec_type": "video", "codec_name": "h264"},
                {"codec_type": "audio", "codec_name": "aac"},
            ]
        },
        "first segment",
    )

    with pytest.raises(SmokeError, match="no audio stream"):
        validate_hls_streams(
            {"streams": [{"codec_type": "video", "codec_name": "h264"}]},
            "first segment",
        )
    with pytest.raises(SmokeError, match="not AAC"):
        validate_hls_streams(
            {
                "streams": [
                    {"codec_type": "video", "codec_name": "h264"},
                    {"codec_type": "audio", "codec_name": "mp3"},
                ]
            },
            "first segment",
        )


def test_cookie_header_preserves_cookie_values() -> None:
    assert cookie_header({"fg_session": "abc123", "fg_csrf": "csrf-456"}) == (
        "fg_session=abc123; fg_csrf=csrf-456"
    )


def test_evidence_from_incident_finds_matching_item() -> None:
    incident = {
        "evidence": [
            {"id": "evidence-a", "status": "QUEUED"},
            {"id": "evidence-b", "status": "READY"},
        ]
    }

    assert evidence_from_incident(incident, "evidence-b") == {
        "id": "evidence-b",
        "status": "READY",
    }
    assert evidence_from_incident(incident, "missing") is None
    assert evidence_from_incident({}, "evidence-a") is None
    assert evidence_from_incident({"evidence": "not-a-list"}, "evidence-a") is None


def test_count_audit_entries_filters_action_and_resource() -> None:
    payload = {
        "audit": [
            {"action": "EVIDENCE_DOWNLOAD", "resourceId": "ev-1"},
            {"action": "EVIDENCE_DOWNLOAD", "resourceId": "ev-2"},
            {"action": "EVIDENCE_LOOKUP", "resourceId": "ev-1"},
            {"action": "EVIDENCE_DOWNLOAD", "resourceId": "ev-1"},
            {"action": "EVIDENCE_DOWNLOAD", "resourceId": "ev-1", "result": "SUCCESS"},
        ]
    }

    assert count_audit_entries(payload, "EVIDENCE_DOWNLOAD", "ev-1") == 3
    assert count_audit_entries(payload, "EVIDENCE_DOWNLOAD", "ev-3") == 0
    assert count_audit_entries({}, "EVIDENCE_DOWNLOAD", "ev-1") == 0


def test_smoke_summary_names_verified_hls_channels_accurately() -> None:
    summary = SmokeSummary(
        channel_count=4,
        hls_channels=4,
        hls_audio_channels=4,
        incident_id="incident-1",
        evidence_id="evidence-1",
        evidence_size=1024,
        evidence_sha256="abc",
        agent_mode="rules",
        backup_id="backup-1",
    )

    payload = summary.as_dict()

    assert payload["channelCount"] == 4
    assert payload["hlsChannels"] == 4
    assert payload["hlsAudioChannels"] == 4
    assert "hlsSegments" not in payload
