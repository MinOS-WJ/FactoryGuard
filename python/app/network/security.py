from __future__ import annotations

import hashlib
import hmac
import json
import os
import time
from typing import Any
from urllib.parse import urlparse

import httpx


class LlmError(RuntimeError):
    pass


async def call_llm(
    config: dict[str, Any],
    api_key: str,
    facts: dict[str, Any],
    *,
    prompt: str | None = None,
) -> str:
    """Call a provider without persisting or logging the key.

    ``prompt`` is reserved for the fixed Agent report renderer. When supplied it is
    sent verbatim and ``facts`` is not appended, preventing user chat history or
    arbitrary tool instructions from entering the model request.
    """
    base_url = config["baseUrl"].rstrip("/")
    parsed = urlparse(base_url)
    allowed_hosts = {item.strip().lower() for item in os.environ.get("FG_LLM_ALLOWED_HOSTS", "127.0.0.1,localhost").split(",") if item.strip()}
    if parsed.scheme not in {"https", "http"} or not parsed.hostname or parsed.hostname.lower() not in allowed_hosts:
        raise LlmError("LLM base_url is not in FG_LLM_ALLOWED_HOSTS")
    mode = config.get("providerMode", "responses")
    model = config["model"]
    timeout = float(config.get("timeoutSeconds", 45))
    max_tokens = int(config.get("maxOutputTokens", 1200))
    headers = {"Authorization": f"Bearer {api_key}", "Content-Type": "application/json"}
    request_prompt = prompt or (
        "你是工厂安全态势助手。只能根据给定只读事实输出中文态势摘要和文字建议，"
        "不得提出自动执行、不得输出密钥或设备凭据。事实："
        + json.dumps(facts, ensure_ascii=False, separators=(",", ":"))
    )
    async with httpx.AsyncClient(timeout=timeout, follow_redirects=False) as client:
        if mode == "chat_completions":
            response = await client.post(
                f"{base_url}/chat/completions",
                headers=headers,
                json={"model": model, "max_tokens": max_tokens, "temperature": 0.1,
                      "messages": [{"role": "user", "content": request_prompt}]},
            )
            response.raise_for_status()
            body = response.json()
            return body["choices"][0]["message"]["content"]
        response = await client.post(
            f"{base_url}/responses",
            headers=headers,
            json={"model": model, "max_output_tokens": max_tokens, "input": request_prompt},
        )
        response.raise_for_status()
        body = response.json()
        if body.get("output_text"):
            return str(body["output_text"])
        parts: list[str] = []
        for item in body.get("output", []):
            for content in item.get("content", []):
                if content.get("type") in {"output_text", "text"} and content.get("text"):
                    parts.append(str(content["text"]))
        if not parts:
            raise LlmError("provider returned no text")
        return "\n".join(parts)


def verify_hmac(raw: bytes, signature: str, secret: str, timestamp: str, tolerance_seconds: int = 300) -> bool:
    try:
        age = abs(int(time.time()) - int(timestamp))
    except (TypeError, ValueError):
        return False
    if age > tolerance_seconds:
        return False
    expected = hmac.new(secret.encode(), timestamp.encode() + b"." + raw, hashlib.sha256).hexdigest()
    return hmac.compare_digest(expected, signature)

