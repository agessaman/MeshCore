# Companion web client and WebSocket transport

ESP32 companion builds can serve a browser client from flash and carry the
companion protocol over a WebSocket. Both are opt-in build features and are
independent of every other network feature in the firmware.

## Build flags

| Flag | Default | Meaning |
|---|---|---|
| `ENABLE_COMPANION_WS` | off | Enable the HTTP server, login and the WebSocket transport. Requires `ENABLE_WIFI_INTERFACE`. |
| `ENABLE_COMPANION_WEB_UI` | off | Embed and serve the browser client at `/`. Requires `ENABLE_COMPANION_WS`. |
| `COMPANION_HTTP_PORT` | 80 | HTTP listener: UI, login, session API. |
| `COMPANION_WS_PORT` | 8765 | WebSocket listener for companion frames. Deliberately not the TCP app port (5000). |
| `COMPANION_WS_ALLOWED_ORIGIN` | unset | Extra allowed `Origin` (exact string). The UI's own origin is always allowed. |
| `COMPANION_WS_ALLOW_ANY_ORIGIN` | 0 | Skip the Origin check (development only). |
| `COMPANION_DISABLE_TCP` | off | Do not start the TCP app interface on port 5000. Web envs set this. |
| `COMPANION_EXCLUSIVE_SESSION` | off | Only one transport owns the companion session at a time (see below). Web envs set this. |
| `COMPANION_MESH_IN_PSRAM` | off | Allocate the mesh object in PSRAM on boards that have it. |

## HTTP API (`COMPANION_HTTP_PORT`)

All JSON responses use `Content-Type: application/json` and `Cache-Control: no-store`.

- `GET /` serves the gzipped UI (when `ENABLE_COMPANION_WEB_UI`), with a strong
  `ETag` and `Cache-Control: no-cache`. A request with a matching `If-None-Match` gets 304.
- `POST /api/login`, body `application/x-www-form-urlencoded` `password=<pw>`.
  - 200 `{"ok":true}` + `Set-Cookie: mc_session=<32 hex>; Path=/; HttpOnly; SameSite=Strict`
  - 401 `{"ok":false,"error":"bad_password"}`
  - 429 `{"ok":false,"error":"locked","retry_s":N}` after 5 failures (lockout doubles, max 300 s)
- `POST /api/logout` clears the session; 200 `{"ok":true}`.
- `GET /api/session` with a valid cookie: 200
  `{"ok":true,"ws_port":8765,"ws_path":"/companion","fw":"<version>","node":"<name>"}`; else 401.
- `POST /api/ws-ticket` with a valid cookie: 200 `{"ok":true,"ticket":"<32 hex>","ttl_s":30}`; else 401.
  A ticket is single-use and expires after 30 s. At most 4 outstanding tickets.

Sessions are kept in RAM (up to 4, 24 h idle expiry, monotonic `millis()`
arithmetic that survives wraparound). A reboot logs everyone out.

## WebSocket (`COMPANION_WS_PORT`)

- URL: `ws://<host>:<ws_port>/companion?t=<ticket>`; subprotocol `meshcore-companion-v1`.
- The handshake is rejected (HTTP 401/403) unless the ticket is valid and unused and
  `Origin` equals `http://<host>` or `http://<host>:<COMPANION_HTTP_PORT>` (or the
  configured extra origin). A ticket is a separate step because cookies on a
  cross-port WebSocket handshake are not reliable across browsers.
- Each binary message is exactly one companion frame (1..176 bytes), the same bytes
  as a BLE write or notification. There is no `<`/`>` length header.
- Text messages, empty messages and frames over 176 bytes close the socket with 1003 / 1009.
- Only one WebSocket client at a time. A second connection is closed with code
  4001 (`busy`); the first is not displaced.
- When the exclusive session is held by another transport (USB, BLE, TCP), the
  WebSocket is closed with 4001 as well.

## Exclusive session

With `COMPANION_EXCLUSIVE_SESSION`, `MultiSerialInterface` routes the session to
one owner. The first valid inbound frame on a connected interface claims
ownership. While owned, frames from other interfaces are dropped before they
reach the companion, and replies and pushes go only to the owner. Ownership is
released when the owner disconnects (or its connection generation changes) and,
for USB serial, which always reports connected, after
`COMPANION_USB_IDLE_RELEASE_MS` (default 120000) without inbound frames.
Without the flag the existing broadcast behavior is unchanged.

## Web password

On first boot with `ENABLE_COMPANION_WS` a random 12-character password is
generated and stored in `/web_auth`. It stays until the owner changes or resets
it; firmware updates and preference resets do not touch it. It is printed on the
USB console at boot until the first successful login, and can always be read
from a local console.

CLI (USB console or the app's CLI command):

- `get web.password` prints it.
- `set web.password <8-64 chars>` sets it and logs out all sessions.
- `web.password reset` generates a new one and logs out all sessions.

## Security

LAN use only. Traffic is unencrypted HTTP/WS. A logged-in user has full control
of the companion, including the CLI (which can show the stored Wi-Fi password),
channel secrets and factory reset. Web environments build without private key
import/export.
