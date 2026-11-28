from __future__ import annotations

import hashlib
import hmac
import time
from pathlib import Path

from app.network.security import verify_hmac


def test_hmac_accepts_valid_signature() -> None:
    raw = b'{"channelId":"ch-1"}'
    secret = "local-test-secret"
    timestamp = str(int(time.time()))
    signature = hmac.new(secret.encode(), timestamp.encode() + b"." + raw, hashlib.sha256).hexdigest()
    assert verify_hmac(raw, signature, secret, timestamp)


def test_hmac_rejects_tampered_payload_and_stale_timestamp() -> None:
    raw = b'{"channelId":"ch-1"}'
    secret = "local-test-secret"
    timestamp = str(int(time.time()))
    signature = hmac.new(secret.encode(), timestamp.encode() + b"." + raw, hashlib.sha256).hexdigest()
    assert not verify_hmac(raw + b" ", signature, secret, timestamp)
    stale = str(int(time.time()) - 1000)
    stale_signature = hmac.new(secret.encode(), stale.encode() + b"." + raw, hashlib.sha256).hexdigest()
    assert not verify_hmac(raw, stale_signature, secret, stale)


def test_required_contracts_exist() -> None:
    root = Path(__file__).resolve().parents[2]
    for name in ("ipc-v1.md", "http-api-v1.md", "error-codes.md", "permission-catalog-v1.md"):
        assert (root / "contracts" / name).is_file()
