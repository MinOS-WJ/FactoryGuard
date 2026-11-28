# FactoryGuard Independent TestBuild Package (Ubuntu)

- Start: `./start.sh`
- URL: `http://127.0.0.1:9995`
- Stop: `./stop.sh`
- Accounts: `data/test-credentials.txt`
- Videos: `videos-for-test/`
- LLM metadata: `config/test-provider.json`

Requirements:

- Ubuntu 22.04 or 24.04 x64
- Qt 6 Base/Network runtime
- FFmpeg shared libraries
- OpenSSL 3 runtime
- `curl`

IPC uses Unix Domain Sockets under `$XDG_RUNTIME_DIR/factoryguard-$UID`.
Provider and integration secrets are encrypted by `fg-data` with a 0600 local master key.
