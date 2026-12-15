# fg-core

`fg-core` is the v2 browser-facing C++ process. It owns HTTP, WebSocket, SPA
static serving and the future HLS/evidence byte proxy. It must not open SQLite,
read media files or connect directly to cameras.

## Current migration status

The process is no longer an M1-only fixture. It already has HTTP/WebSocket
routes and UDS clients for the main browser flows, but the product cutover is
still incomplete. The authoritative status table is
`docs/architecture/FactoryGuard_智守3.0_纯C++实现状态.md`.

- Qt 6 `QHttpServer` on `127.0.0.1`, default port `9995`.
- `/health` and `/api/bootstrap/status`.
- `/ws/events` hello and ping/pong.
- Secure SPA static fallback.
- Bootstrap/login/session, channel/device, incident, HLS and evidence proxy
  routes backed by Unix Domain Socket calls.
- Internal CTest fixtures for Keep-Alive, byte Range, chunked streaming and
  backpressure responsiveness.
- HLS and evidence use the existing fg-media/fg-data Unix sockets. The current
  implementation buffers each proxied object before returning it; strict
  streaming/backpressure remains a target, not a completed claim.
- User write routes, site-scope writes, ops routes and aggregated seven-process
  health are implemented.
- `factoryguard-core.sock` provides typed v2 `ping`, `version.get`, `doctor.get`
  and supervisor-only `shutdown`; the runtime directory is `0700` and the
  socket is `0600` with `SO_PEERCRED` validation.
- Fixed-snapshot Agent routes, system integrity/backup routes and the formal
  seven-process manifest are still being closed.

## Build and test

```bash
cmake -S cpp/fg-core -B cpp/fg-core/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build cpp/fg-core/build
ctest --test-dir cpp/fg-core/build --output-on-failure
```

## Run

```bash
cpp/fg-core/build/fg-core --host 127.0.0.1 --port 9995 --web-root web/dist --run-dir "${FG_RUN_DIR:-/tmp/factoryguard-$UID}"
```
