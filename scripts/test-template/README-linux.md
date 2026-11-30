# FactoryGuard Independent TestBuild Package (Ubuntu)

- Start: `./start.sh`
- Headless service: `./start.sh` starts `./factoryguard --service` and the simulated RTSP source
- Stop: `./stop.sh`
- Accounts: `data/test-credentials.txt`
- Root initialization key: `INITIAL-ROOT-KEY.txt`
- Videos: `videos-for-test/` when supplied; otherwise synthetic testsrc2 sources are used
- LLM metadata: `config/test-provider.json`
- GUI: run `./factoryguard --launcher` in a desktop or Xvfb session

Requirements:

- Ubuntu 22.04, 24.04, or 26.04 x64 (26.04.1 validated)
- Qt 6 Base/Network runtime
- FFmpeg shared libraries
- OpenSSL 3 runtime
- `curl`

IPC uses Unix Domain Sockets under `$XDG_RUNTIME_DIR/factoryguard-$UID`.
Provider and integration secrets are encrypted by `fg-data` with a 0600 local master key.
