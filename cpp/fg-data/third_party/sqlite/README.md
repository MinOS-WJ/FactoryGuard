# SQLite 3.54.1

- 版本：3.54.1
- 版本号：3054001
- 源码日期：2026-10-16
- 来源：https://www.sqlite.org/download.html
- 来源包：`sqlite-amalgamation-3540100.zip`（仅作为本地下载缓存，不提交版本库）
- 来源包 SHA-256：`0A9C8E34352DAD46006AA82836D5383BFF9DC6BC9CE5A60553C05AA30E6AD1F9`
- 许可证：SQLite public domain，详见 `LICENSE.txt`

包含：

```text
sqlite3.c
sqlite3.h
sqlite3ext.h
shell.c
```

`fg-data` 只编译 `sqlite3.c`。`shell.c` 仅用于可选的测试命令行工具。不要使用系统 PATH 中不确定版本的 sqlite3.dll。
