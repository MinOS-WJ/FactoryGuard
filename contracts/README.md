# Contracts

本目录保存 Python 与 C++ 模块、Python 与浏览器之间的冻结契约。

D1 必须完成：

- `ipc-v1.md`：Windows Named Pipe / Linux Unix Domain Socket 端点、长度前缀、JSON 信封、错误码、`doctor` 字段。
- `http-api-v1.md`：登录、当前用户、频道、HLS、险情、证据、Agent、运维和权限接口。
- `permission-catalog-v1.md`：首版权限点目录和依赖规则。
- `error-codes.md`：统一错误码和 HTTP 映射。

契约变更必须通过 PR，并同步 C++、Python、前端和测试。
