# Download Cache

本目录用于存放不进入 Git 历史的固定外部下载。

Ubuntu 构建不下载或解压 FFmpeg 开发包。`fg-media` 使用 Ubuntu 系统
`libav*-dev` 和 `pkg-config`；运行库由系统包管理。FFmpeg CLI 仅用于测试。

MediaMTX Linux x86_64 可执行文件放在仓库外或 `.tools/mediamtx/`，该目录不提交。

- `sqlite-amalgamation-3540100.zip`
  - SQLite 3.54.1，来源 https://www.sqlite.org/download.html
  - SHA-256：`0A9C8E34352DAD46006AA82836D5383BFF9DC6BC9CE5A60553C05AA30E6AD1F9`
  - 源码已放入 `cpp/fg-data/third_party/sqlite/`
