# Configuration

本目录只允许非敏感配置样例。真实密码、令牌、API Key、SMTP 密码和设备凭据不得提交。

源码工作区运行时环境变量见根目录 `.env.example`；二进制部署测试包使用包根 `config/runtime.env.example`，复制为包根 `.env` 后按需修改。真正启动时 `.env` 必须保持 `0600`，且不得提交：

- `FG_BOOTSTRAP_KEY_HASH`：一次性 root 初始化密钥的 SHA-256 摘要；应用不保存明文密钥。
- `FG_OPERATOR_PASSWORD`：本地测试 operator 账号口令。
- `FG_SIMULATOR_TOKEN`：外部事件模拟器写入 fg-core 本地测试入口的共享令牌。
- `FG_WEBHOOK_SECRET`：Webhook HMAC 的开发环境回退值；正式密钥由 `fg-data` 使用 AES-256-GCM 和 0600 主密钥文件保存。
- `FG_EGRESS_ALLOWED_ORIGINS`：`fg-egress` 的出站 origin 允许列表，逗号分隔；只允许协议、主机和端口；省略默认端口时可归一化为 443/80 等，例如 `https://api.deepseek.com:443`。
- `FG_COOKIE_SECURE`：生产 HTTPS 部署必须设为 `true`。
- `FG_BIN_DIR`：可选二进制目录覆盖；包内默认自动使用包根 `bin/`。
- `FG_WEB_ROOT`：可选 Vue 生产构建目录覆盖；包内默认自动使用包根 `web/dist/`。

运行期数据库、证据、HLS、日志、媒体文件和测试凭据均在 `.gitignore` 中排除；一次性 root 初始化密钥文件也不得提交。
