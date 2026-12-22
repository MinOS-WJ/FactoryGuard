# Error Codes v1

| Code | HTTP | Retryable | Meaning |
| --- | ---: | --- | --- |
| BAD_REQUEST | 400/413/415 | no | Invalid parameters/schema (400), oversized body (413), or unsupported media type (415) |
| VALIDATION_FAILED | 422 | no | Semantic validation failed |
| UNAUTHORIZED | 401 | no | Missing, invalid or expired session |
| FORBIDDEN | 403 | no | Permission or data-scope denial |
| NOT_FOUND | 404 | no | Object not found or hidden by authorization |
| CONFLICT | 409 | no | State/version/idempotency conflict |
| RATE_LIMITED | 429 | yes | Request limit exceeded |
| TIMEOUT | 504 | yes | Downstream IPC or network timeout |
| UNAVAILABLE | 503 | yes | Required module unavailable |
| UPSTREAM_REJECTED | 502 | no | Upstream Provider rejected the request or returned a non-2xx/oversized response |
| UPSTREAM_REDIRECT_REJECTED | 502 | no | Upstream Provider attempted a redirect that is not followed |
| UPSTREAM_INVALID_RESPONSE | 502 | no | Upstream Provider response could not be parsed or validated |
| PROVIDER_OUTPUT_TRUNCATED | 502 | no | Upstream model exhausted its output budget before returning final text |
| EMPTY_LLM_CONTENT | 502 | no | Upstream model returned no final text content (for example reasoning-only output) |
| PROVIDER_PROBE_REJECTED | 502 | no | Provider connectivity probe did not return the required `OK` marker |
| INTERNAL | 500 | no | Unexpected internal failure |

Rules:

- Authorization failures do not reveal whether an object exists.
- `VALIDATION_FAILED` is used for semantic validation failures (for example SourceType/Point/unit/range rules, risk-rule semantics, or AI context/output validation); malformed JSON or schema/type errors use `BAD_REQUEST`.
- The C++ product runtime returns stable IPC codes; `fg-core` maps them to the HTTP status and error envelope defined by `http-api-v2-draft.md`.
- Retryable errors may be retried only with the same idempotency key.
- When an Agent report or natural-language answer falls back to rules after an attempted LLM call, the HTTP response remains `200` with `mode=rules` or `generatedBy=rules` and may include a sanitized `degradation` object whose `code` is one of the Provider/upstream codes above. Natural-dialogue validation failure uses `LLM_DIALOGUE_INVALID`; report validation failure uses `LLM_REPORT_INVALID`. The `message` must be a fixed safe explanation and must not contain an API key, prompt, raw upstream response body, or internal IPC details.
- Source Ingress authentication uses `UNAUTHORIZED` (401) for invalid/expired HMAC, timestamp or nonce failures, `FORBIDDEN` (403) for Source/Site/Area binding failures, `VALIDATION_FAILED` (422) for semantic envelope/Point/unit/range errors and `RATE_LIMITED` (429) when the per-Source limit is exceeded. Error responses and logs must not contain the Secret, full signature or full raw body.
- Phase 2 telemetry/RiskRule routes use `BAD_REQUEST` for unsupported/repeated query parameters or client identity injection, `VALIDATION_FAILED` for rule semantics/two-source binding or invalid retention inputs, `CONFLICT` for duplicate telemetry/standard-event keys with different content or existing rule IDs, `FORBIDDEN` for Site/Area scope denial, and retryable `UNAVAILABLE` for persistence failures. `fg-core` must not expose IPC details in these errors.
- Credentials configured with `mtlsFingerprint` fail closed with `FORBIDDEN` until HTTP client-certificate verification is implemented; this is not an mTLS support claim.
- Logs include trace/request ids but never credentials, tokens, full media paths or secret values.
