# Configuration

本目录只允许非敏感配置样例。真实密码、令牌、API Key、SMTP 密码和设备凭据不得提交。

运行时环境变量见根目录 `.env.example`：

- `FG_ROOT_PASSWORD` / `FG_OPERATOR_PASSWORD`：首次初始化或本地演示账号口令。
- `FG_SIMULATOR_TOKEN`：外部事件模拟器进入 Python Gateway 的本地测试令牌。
- `FG_WEBHOOK_SECRET`：Webhook HMAC 的开发环境回退值；正式密钥由 `fg-data` DPAPI 保存。
- `FG_LLM_ALLOWED_HOSTS`：LLM 域名允许列表，逗号分隔。
- `FG_COOKIE_SECURE`：生产 HTTPS 部署必须设为 `true`。

运行期数据库、证据、HLS、日志和 `bootstrap-*-password.txt` 均在 `.gitignore` 中排除。
