# Third-Party Notices

本项目自有源码优先采用 MIT。以下组件按其自身许可证分发，不因根目录 MIT 许可证而改变。

## FFmpeg

- 固定包：`vendor/downloads/ffmpeg-n9.0-latest-win64-gpl-shared-9.0.zip`
- SHA-256：`9761E7E5099D3E33503D2075C9EDA8DC6A7C297C6044E6F61D59952381C1BC49`
- `fg-media` 直接链接 GPL shared libav。
- `fg-media` 的二进制分发及相关组合按 GPL/version3 合规处理。
- 发布时必须附带 FFmpeg 许可证、来源、版本、修改说明和对应源码获取方式。
- FFmpeg 压缩包和解压目录不提交到 Git 历史。

## SQLite

- 版本：3.54.1（3054001）
- 来源：https://www.sqlite.org/download.html
- 来源包：`sqlite-amalgamation-3540100.zip`
- 来源包 SHA-256：`0A9C8E34352DAD46006AA82836D5383BFF9DC6BC9CE5A60553C05AA30E6AD1F9`
- 许可证：SQLite public domain
- 源码目录：`cpp/fg-data/third_party/sqlite/`

## 其他依赖

新增任何第三方库时，必须更新本文件，记录名称、版本、许可证、来源和 SHA-256。
