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
| INTERNAL | 500 | no | Unexpected internal failure |

Rules:

- Authorization failures do not reveal whether an object exists.
- `VALIDATION_FAILED` is used for semantic validation failures (for example SourceType/Point/unit/range rules, risk-rule semantics, or AI context/output validation); malformed JSON or schema/type errors use `BAD_REQUEST`.
- The C++ product runtime returns stable IPC codes; `fg-core` maps them to the HTTP status and error envelope defined by `http-api-v2-draft.md`.
- Retryable errors may be retried only with the same idempotency key.
- Source Ingress authentication uses `UNAUTHORIZED` (401) for invalid/expired HMAC, timestamp or nonce failures, `FORBIDDEN` (403) for Source/Site/Area binding failures, `VALIDATION_FAILED` (422) for semantic envelope/Point/unit/range errors and `RATE_LIMITED` (429) when the per-Source limit is exceeded. Error responses and logs must not contain the Secret, full signature or full raw body.
- Credentials configured with `mtlsFingerprint` fail closed with `FORBIDDEN` until HTTP client-certificate verification is implemented; this is not an mTLS support claim.
- Logs include trace/request ids but never credentials, tokens, full media paths or secret values.
