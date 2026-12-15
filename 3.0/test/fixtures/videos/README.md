# 合成测试视频

本目录用于存放测试生成器产出的录像，不进入产品安装包。二进制视频默认被
Git 忽略，可用固定生成器和 `SHA256SUMS` 重建与核对。

推荐在仓库根目录执行：

```bash
source test/scripts/activate_toolchain.sh
test/simulators/generate_test_videos.sh
```

默认生成 4 个 40 秒素材：

- 1080p25 H.264 + AAC
- 1080p30 H.264 + AAC
- 1440p25 H.265 无音频
- 720p25 H.264 + G.711 A-law

以及东方红一号工程版本前八小节的机器电音 WAV。画面来自
`test/fixtures/assets/` 中的静态综合测试图，不叠加时间、频谱或动态元素。
完整生成说明见 `test/simulators/README.md`。
