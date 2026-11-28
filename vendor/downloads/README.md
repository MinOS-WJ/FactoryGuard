# Download Cache

本目录用于存放不进入 Git 历史的固定外部依赖。

当前需要：

- `ffmpeg-n9.0-latest-win64-gpl-shared-9.0.zip`
  - SHA-256：`9761E7E5099D3E33503D2075C9EDA8DC6A7C297C6044E6F61D59952381C1BC49`

手工校验 SHA-256 后解压到 `cpp/fg-media/ffmpeg/`。

- `sqlite-amalgamation-3540100.zip`
  - SQLite 3.54.1，来源 https://www.sqlite.org/download.html
  - SHA-256：`0A9C8E34352DAD46006AA82836D5383BFF9DC6BC9CE5A60553C05AA30E6AD1F9`
  - 源码已放入 `cpp/fg-data/third_party/sqlite/`
