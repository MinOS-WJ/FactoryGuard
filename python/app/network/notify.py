from __future__ import annotations

import hashlib
import hmac
import json
import os
import smtplib
import ssl
import time
from email.message import EmailMessage
from typing import Any

import httpx


async def send_webhook(url: str, payload: dict[str, Any], secret: str = "") -> None:
    body = json.dumps(payload, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    headers = {"Content-Type": "application/json"}
    if secret:
        timestamp = str(int(time.time()))
        signature = hmac.new(secret.encode(), timestamp.encode() + b"." + body, hashlib.sha256).hexdigest()
        headers.update({"X-FG-Timestamp": timestamp, "X-FG-Signature": signature})
    async with httpx.AsyncClient(timeout=15, follow_redirects=False) as client:
        response = await client.post(url, content=body, headers=headers)
        response.raise_for_status()


def send_email(to: str, subject: str, text: str) -> None:
    host = os.environ["FG_SMTP_HOST"]
    port = int(os.environ.get("FG_SMTP_PORT", "587"))
    username = os.environ.get("FG_SMTP_USERNAME", "")
    password = os.environ.get("FG_SMTP_PASSWORD", "")
    sender = os.environ.get("FG_SMTP_FROM", username)
    message = EmailMessage()
    message["From"] = sender
    message["To"] = to
    message["Subject"] = subject
    message.set_content(text)
    context = ssl.create_default_context()
    if port == 465:
        with smtplib.SMTP_SSL(host, port, timeout=20, context=context) as smtp:
            if username:
                smtp.login(username, password)
            smtp.send_message(message)
    else:
        with smtplib.SMTP(host, port, timeout=20) as smtp:
            smtp.starttls(context=context)
            if username:
                smtp.login(username, password)
            smtp.send_message(message)
