# fg-core

`fg-core` is the v2 browser-facing C++ process. It owns HTTP, WebSocket, SPA
static serving and the future HLS/evidence byte proxy. It must not open SQLite,
read media files or connect directly to cameras.

## Current milestone

M1 prototype only:

- Qt 6 `QHttpServer` on `127.0.0.1`, default port `9995`.
- `/health` and `/api/bootstrap/status`.
- `/ws/events` hello and ping/pong.
- Secure SPA static fallback.
- Internal CTest fixtures for Keep-Alive, byte Range, chunked streaming and
  backpressure responsiveness.
- Product HLS/evidence routes currently return `503 UNAVAILABLE` until
  `fg-media` and `fg-data` v2 clients are implemented.

## Build and test

```bash
cmake -S cpp/fg-core -B cpp/fg-core/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build cpp/fg-core/build
ctest --test-dir cpp/fg-core/build --output-on-failure
```

## Run

```bash
cpp/fg-core/build/fg-core --host 127.0.0.1 --port 9995 --web-root web/dist
```
