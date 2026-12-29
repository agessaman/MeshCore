# Companion web client and WebSocket transport

ESP32 companion builds can serve a browser client from flash and carry the
companion protocol over a WebSocket. Both features are opt-in. The
[Waveshare](#waveshare-companion-with-mqtt-observer) and
[ThinkNode M7](#thinknode-m7-ethernet-companion-with-mqtt-observer)
observer builds also publish heard packets to MQTT.

## Set up Wi-Fi

On a Wi-Fi companion web build with no configured SSID, the radio starts a
temporary WPA2 network named `MeshCore-XXXX`. The four hex digits come from
the first two bytes of its public key. A saved SSID (including an open
network), an effective plain-build `WIFI_SSID` default, or `wifi.enabled 0`
on a plain build prevents automatic setup. Losing a configured network never
opens setup. The Ethernet-first ThinkNode M7 only enters setup on request so
an unplugged cable cannot interrupt normal Ethernet discovery or failover.

1. Find the setup network name and 12-character **Key** on the display or
   the USB console at 115200 baud. A display also shows **Web** for a new,
   unclaimed web password. On a headless Waveshare, first boot needs USB to
   read the two secrets. If you missed the boot output, run `wifi.setup`
   during setup to see the current network and key, then `get web.password`.
2. Join the setup network with **Key** and stay connected if the phone
   warns that it has no internet. Open [http://192.168.4.1/](http://192.168.4.1/)
   in a browser if the captive page does not open or closes early.
3. Choose a nearby 2.4 GHz network or type its name, including any spaces.
   **Rescan** updates signal strength and security. The name can use up to
   32 UTF-8 bytes on plain web builds or 31 on observers. Enter the Wi-Fi
   password (8–63 bytes) or leave it blank for an open network. Enter the
   separate **MeshCore web password** and choose **Connect and save**.
4. Stay on the setup network while the radio tries to get an address. If
   the AP changes channels, reconnect and reopen the same page. A failed
   join takes up to 25 seconds and leaves the saved credentials intact.
   Check both the name and Wi-Fi password and retry.
5. Copy the IP and `.local` addresses shown on success. The setup network
   stays up for 30 seconds before a restart. Rejoin your LAN and log in
   with the web password. DHCP can assign a different address after restart.
   On the M7, Ethernet still takes priority. Use `get link.status` there
   or `get wifi.ip` on Wi-Fi to check the current IP.

### Change networks or cancel setup

With credentials already saved, run `wifi.setup` on USB or in **Settings →
Local Console**. Have the web password handy. Copy the temporary key from the
reply before the radio restarts in ten seconds. The command is local only.
It requests one setup boot and keeps the old network until a trial succeeds.
To cancel before saving, restart the radio or wait ten minutes. Automatic
first-boot setup stays available while the radio has no credentials. A new
setup boot uses a fresh key, so you may need to forget the old network.

### What runs during setup

Setup runs before the normal station owner, MQTT, the companion UI and its
WebSocket start. The AP serves a separate gzipped page from flash on port 80.
Wildcard DNS and HTTP listen on its address. Captive GET probes redirect to
the numeric address. POST requests require that Host and its exact HTTP
Origin. Use a regular browser if the captive window omits the Origin header.
Anyone with the setup key can see the scan and connection status. Keep the
key private. The portal uses HTTP over WPA2.

The radio scans asynchronously and returns up to 16 results. It checks the
web password against `/web_auth` with the normal login throttle before
trying a network. Only a successful association with a DHCP lease and
still-valid authorization can save. Setup does not sign the browser into the
companion or stop first-boot password announcements. Plain builds store the
network in `/prefs.json` and enable Wi-Fi. Observer builds update only
`/mqtt.json` through the observer configuration store after the usual
one-time import. If the observer has preserved an unreadable or unsupported
configuration, setup stays off to protect that file.

The setup asset has a separate 4 KiB compressed budget. To test the shipped
page locally, run `python3 scripts/generate_companion_web.py`, then
`python3 scripts/generate_companion_web.py --check` and
`node scripts/companion_wifi_setup_test.js` with Playwright and Chromium
installed. Set `CHROMIUM_PATH` to select a local browser executable.

## Build flags

| Flag | Default | Meaning |
|---|---|---|
| `ENABLE_COMPANION_WS` | off | Enable the HTTP server, login and the WebSocket transport. Requires `ENABLE_WIFI_INTERFACE`. |
| `ENABLE_COMPANION_WEB_UI` | off | Embed the browser client at `/` (gzipped, at most 64 KiB of flash) and enable Wi-Fi setup. Requires `ENABLE_COMPANION_WS`. |
| `COMPANION_HTTP_PORT` | 80 | Serves the UI, login and session API. |
| `COMPANION_WS_PORT` | 8765 | WebSocket listener for companion frames. Deliberately not the TCP app port (5000). |
| `COMPANION_WS_ALLOWED_ORIGIN` | unset | Extra allowed `Origin` (exact string). The UI's own origin is always allowed. |
| `COMPANION_WS_ALLOW_ANY_ORIGIN` | 0 | Skip the Origin check (development only). |
| `COMPANION_DISABLE_TCP` | off | Do not start the TCP app interface on port 5000. Web envs set this. |
| `COMPANION_EXCLUSIVE_SESSION` | off | Only one transport owns the companion session at a time (see below). Web envs set this. |
| `COMPANION_MESH_IN_PSRAM` | off | Allocate the mesh object in PSRAM on boards that have it. |

The build compresses both pages with [zopfli](https://pypi.org/project/zopfli/) 0.4.x,
which writes standard gzip about 5% smaller than zlib. PlatformIO builds install
`zopfli==0.4.3` into their Python automatically when it is missing; running the
generator by hand needs `pip install zopfli==0.4.3`.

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

Sessions are kept in RAM (up to 4, 24 h idle expiry refreshed on authenticated
requests and while the session's WebSocket is connected, monotonic `millis()`
arithmetic that survives wraparound). A login with a full table evicts the least
recently used session. A reboot logs everyone out.
Session IDs and tickets are 128-bit random values. Wi-Fi builds use
`esp_random()` with the radio on. The Ethernet-first M7 seeds an mbedTLS
HMAC-DRBG from the hardware RNG with the early-boot entropy source enabled.
Logout, expiry and a password change revoke the session's tickets and close
its WebSocket.

Request checks (every route):

- `Host` must be one of the device's current IP, its mDNS name (`<name>.local`)
  or a configured hostname, with the listener port (port 80 omitted). Otherwise 421.
  This blocks DNS rebinding.
- Every `POST`, including login, needs an `Origin` that is the UI's own origin
  (`http://<host>` with port 80 omitted, else `http://<host>:<port>`) or
  `COMPANION_WS_ALLOWED_ORIGIN`. Missing or `null` Origin: 403. No CORS headers.
- `COMPANION_WS_ALLOW_ANY_ORIGIN` relaxes only the Origin check, never Host or auth.
- Login throttling: after 5 consecutive failures a 5 s lockout, doubling per
  further failure up to 300 s; requests during a lockout do not extend it.
  Password comparison is constant-time.
- When the WS listener is not running, `/api/session` and `/api/ws-ticket`
  return 503 `{"ok":false,"error":"ws_unavailable"}`. Without the UI, `/` is 404.
- Logs never contain URLs with tickets, cookies or passwords.

The browser client uses relative URLs for the HTTP API and
`ws://<location.hostname>:<ws_port>`, so IP and `.local` spellings are preserved.
Serving the UI over HTTPS is not supported (mixed content).

## WebSocket (`COMPANION_WS_PORT`)

- URL: `ws://<host>:<ws_port>/companion?t=<ticket>`; subprotocol `meshcore-companion-v1`.
- The handshake is rejected with HTTP 401 (the library's only rejection status)
  unless: the client offers exactly the subprotocol `meshcore-companion-v1`,
  `Origin` is the UI's origin (see request checks) or the configured extra origin,
  and the ticket is valid and unused. The ticket is consumed atomically only after
  the other checks pass, and the socket is bound to the ticket's session.
  Browsers hide the status, so the client retries a failed upgrade once with a
  fresh ticket before showing an error.
- Each binary message is exactly one companion frame (1..176 bytes), the same bytes
  as a BLE write or notification. There is no `<`/`>` length header.
- TCP chunks and continuation frames are reassembled into one bounded message.
  Text or empty messages close the socket with 1003, messages over 176 bytes with
  1009, a full receive queue with 1013.
- Only one WebSocket client at a time. A second connection is closed with code
  4001 (`busy`); the first is not displaced, and the rejected client's later data
  and disconnect events are ignored. The browser client retries every 15 s.
- TCP keepalive drops a peer that vanished without closing after about 40 s.
- No request or client pointer is kept across callbacks; client operations are
  synchronized with disconnect cleanup. Receive and send queues hold 8 frames
  each; `isWriteBusy()` reports a full send queue.
- Losing the selected network link invalidates the WebSocket peer.
  Listeners are restored on link-up without registering handlers twice.
- When the exclusive session is held by another transport (USB, BLE, TCP), the
  WebSocket is closed with 4001 as well.

## Exclusive session

With `COMPANION_EXCLUSIVE_SESSION`, `MultiSerialInterface` routes the session to
one owner. The first complete, correctly framed, non-empty inbound frame on a
connected interface claims ownership (ties go to polling order). While owned,
other interfaces' input is drained and dropped before it reaches the companion
(each gets `onSessionBusy()` once per connection generation), and replies and
pushes go only to the owner. Ownership is released when the owner disconnects,
its connection generation changes, or, for USB and hardware serial (which always
report connected), after `COMPANION_USB_IDLE_RELEASE_MS` (default 120000)
without inbound frames. Entering the USB rescue console releases ownership.

Peer changes: BLE, TCP and WS bump their connection generation on every peer
transition and discard the previous peer's receive, send and partial frames
before serving the new one, so a new peer never sees frames meant for the old one.

Session reset: `MultiSerialInterface` exposes a session generation that changes
whenever ownership is released or moves. Before dispatching the next owner's
first frame, `MyMesh` cancels contact iteration, drops unfinished signing and
other per-session request state, and resets the negotiated protocol version
(`app_target_ver`) and scope to defaults.

With no owner, `isConnected()` is false and transient pushes are dropped. The
offline message queue is device-wide and survives ownership changes; the next
owner drains it.

Without the flag the existing broadcast behavior is unchanged.

## Message history

Connecting the web client takes queued messages off the radio. Other apps
won’t receive them. The browser loads history before draining the queue and
waits for each IndexedDB write to commit before requesting the next message.
Reloading resumes a valid login session.

This browser keeps direct and channel messages, send status and unread counts
for each radio’s public key. It keeps the latest 500 messages per chat and
5,000 per radio in arrival order. Using a different address (IP or `.local`),
port or browser opens separate history. If storage is unavailable, a notice
appears and new messages last only in the current tab.

Logging out leaves history on the browser. To remove it for the connected
radio, open **Settings → Web Client**, choose **Clear message history on this
browser** and confirm.

## Chats and settings

Channels stay in slot order. Star a contact in Chats or Contacts to move it
above other contacts. The star updates the radio’s favorite flag. Reset Path
and Share Contact are in Contacts, alongside the last advert and per-contact
telemetry permissions.

In **Contacts → Contact info → Edit contact**, change the name (up to
31 UTF-8 bytes), type or favorite, or reset the outbound path to flood.
The public key stays fixed so the same chat keeps its history. The next
advert from that node replaces the stored name and type. To add a contact
manually, choose **Add contact by public key** and paste all 64 hex
characters. Manual entries start with a flood path.

**Fetch name** fills in a draft. Review it and choose **Save contact**.
For a repeater, the browser sends a single owner request and also displays
the owner’s notes. Without a login this needs a direct path. For a saved
route the browser reverses the hops for the reply. A repeater can limit
requests or be unable to use that return route. For a flood path, log in
first. Room admins and admins on older repeaters can fetch the name through
the **get name** command. Enter companion and sensor names manually.

**Discover nearby** can fetch a repeater’s name before you add it when
the companion supports requests to unknown keys (protocol 13 or later).
These requests use a temporary zero-hop slot. Some firmware keeps the
contact in that slot after saving it and skips it in the contact list
until a radio restart. This tab remembers those public keys in session
storage and checks them with the radio on reconnect. Allow the radio to
finish saving before restarting it. Removing a contact while it occupies
a temporary slot can hide another contact, so the browser defers removal
until the radio lists it normally.

Select a sender in a channel or a contact’s name above a chat to insert
`@[Name]` at the cursor. Mentions of the connected node use a stronger
highlight. Channel sender names come from the message text.

Select a message’s hop count, **Direct** or its path count to see how it
arrived. **Message ID** is the same 16-digit hexadecimal packet hash the
radio uses for duplicate detection. Paths can differ while the hash stays
the same. The browser saves up to eight distinct paths heard within 30
seconds, including signal readings and the time since the first reception.

For channel messages, the browser checks the packet MAC and matches the
decrypted timestamp, sender name and text. Direct messages are **inferred**.
The browser cannot decrypt them, so it checks the address prefixes, packet
length, route, available SNR and timing before the radio’s notification.
If several hashes fit, the browser leaves the message unlinked. Messages
queued while disconnected have no live reception logs.

Flood paths show the hops already traveled. Direct packets carry only the
hops still ahead. Several nodes can share a hash prefix. The contact’s
outbound path and the latest **Advert Path** describe separate routes.

### Sent messages and repeats

**Sent** means the radio accepted the message. For 30 seconds after that,
the browser listens for rebroadcasts. Select **heard 2 repeats** to see
the packet hash and the paths heard. The browser saves the results in
message history. It can miss repeats while disconnected or when the raw
packet would exceed the 176-byte log frame.

For channels, the browser checks the packet MAC and compares the decrypted
sender name, timestamp and message text. Anyone with the channel key can
use the same name. A repeat shows that a packet was forwarded. It doesn’t
tell you who received it.

For direct messages, **Confirmed** means the radio received an acknowledgment.
The repeat count is **inferred** from the address prefixes, packet length,
route and timing. The browser has no shared key for direct messages. A
zero-hop route has no repeaters.

If no repeat or acknowledgment arrives, choose **Resend** to send a new
copy with a fresh timestamp. **Failed** means the radio rejected the send.
**Send uncertain** means the browser lost the result. Resending can produce
a duplicate if the first copy got through.

### Remote administration

Open a Repeater or Room Server in Chats, or choose **Manage** in Contacts.
For rooms, **Chat** switches back to room messages. Enter the node’s admin
or guest password (up to 15 UTF-8 bytes). A blank password tries existing
access or an open guest login. A node may ignore an incorrect password.

Choose **Refresh** in Status, Telemetry, Neighbors (repeaters only),
About (supported repeaters) or ACL (admins only). About shows the firmware,
node name and owner info. **Load more** requests another page of neighbors.
Requests run one at a time across all nodes. Admins can send individual
commands and quick actions in Console. Reboot has no remote confirmation.
Changing the radio settings can make the node unreachable after a reboot.

The browser keeps remote logins and console results in memory until
logout, disconnect or reload. It excludes CLI replies from chat history
and hides password echoes. **Log out of node** clears the local login and
stops the companion’s connection. It leaves the remote access list intact.
The unencrypted web connection carries these commands and passwords.

### Radio and browser settings

Settings reads the connected radio’s values. Each section saves separately.
On builds with custom sensor variables, only the names the radio returns are
editable. The BLE PIN is the stored preference, which may differ from the
active PIN until reboot. A session flood scope overrides the default for
messages only. Adverts use the saved default.

The theme defaults to dark. The light/dark button stores the choice in this
browser for the current address. Change the web password from the USB console
or **Settings → Local Console**.
Reboot ends active sessions. Factory reset requires typing `RESET` and
confirming. It erases the radio’s filesystem, including its identity, contacts,
network settings and web password. Browser history is separate.

## Web password

On first boot with `ENABLE_COMPANION_WS` a random 12-character password is
generated and stored in `/web_auth`. It stays until the owner changes or resets
it: firmware updates, preference resets and the rescue `rebuild` command keep
it. Only actions that wipe the filesystem on purpose (factory reset, `erase`,
removing the file) or a filesystem that has to be reformatted at mount regenerate
it. Writes are verified before the new password takes effect; if `/web_auth`
cannot be read or written, web login stays disabled (fail closed).

A generated password is printed on the USB console at boot until the first
successful login is recorded in `/web_auth`. A password the user set is never
printed automatically. It can always be read from a local console.

CLI (USB rescue console or the app's CLI command; never accepted from the mesh,
i.e. remote admin):

- `get web.password` prints it.
- `set web.password <8-64 chars>` sets it and logs out all sessions. The command
  buffer must hold the full line; a truncated line is rejected, not applied.
- `web.password reset` generates a new one and logs out all sessions.

### Getting the password

On the Waveshare S3 LR1121 web build, connect the Tiny-Adapter to USB and open
the USB-CDC serial port at 115200 baud. Send `get web.password` followed by
Enter (CR or LF). This build leaves the binary USB interface disabled, so the
text console works immediately, even before Wi-Fi is configured. Input is not
echoed. On the Waveshare observer build, setup mode starts Wi-Fi for password
generation when there is no SSID. With an SSID, generation waits for the
observer to start Wi-Fi. The M7 can generate and reset its password without
Wi-Fi.

## Security

LAN use only. Traffic is unencrypted HTTP/WS. A logged-in user has full control
of the companion, including channel secrets and factory reset. The local CLI
can reveal stored Wi-Fi credentials and, on observers, broker passwords and
tokens. Web environments disable private key import and export. The build
fails if `ENABLE_COMPANION_WS` is combined with either.

## Waveshare companion with MQTT observer

Build the Waveshare ESP32-S3-LR1121 image with
`pio run -e Waveshare_S3_LR1121_companion_observer_web`. The beta observer
workflow publishes every `*_companion_observer_web` target with its own OTA
manifest, beside the `*_companion_observer_mqtt` builds. The stable workflow
does not, so `ota branch prod` finds no web build. Moving between a web build
and another role needs a USB flash. A Waveshare that used another role also
gets a new partition layout, which erases its settings.

### Connect

For browser setup, follow [Set up Wi-Fi](#set-up-wi-fi). To configure over USB
or check credentials carried over from a previous role, use these steps.

1. Connect the Tiny-Adapter and open the USB text console at 115200 baud.
   Check `get wifi.ssid`. The observer uses its existing `/mqtt.json`. If
   that file has no SSID, it imports a saved companion SSID and password
   from `/prefs.json` when they fit. A 32-byte SSID cannot be imported.
2. To configure or replace the network, run `set wifi.ssid <network>`
   (up to 31 bytes), then `set wifi.pwd <password>` (up to 63 bytes) and
   `reboot`. The observer owns the station and reconnects it for both
   services. It ignores the plain web build's `wifi.enabled` switch and
   `WIFI_SSID` / `WIFI_PWD` build defaults. No broker is needed to log in.
3. Once Wi-Fi starts, use `get web.password` over USB. This separate
   password lives in `/web_auth`. Automatic generation and `web.password reset`
   need the radio on. Setup mode supplies this on a fresh board.
4. Run `get wifi.ip` and open `http://<station-ip>/` on a trusted LAN.
   The companion advertises HTTP on port 80 over mDNS. The browser obtains a
   single-use ticket for port 8765. Only one WebSocket client can own the
   companion at a time. TCP 5000 is disabled. Port 80 stays reserved for
   other observer roles. The setup AP runs only during a setup boot. The
   companion has no repeater webconfig panel or OTA upload page.
5. In **Settings → Local Console**, try `get mqtt.status` and
   `get mqtt1.diag`. The browser checks `get mqtt.packets` using companion
   command 66. Either `> on` or `> off` in reply 29 enables observer commands.
   See [Companion Observer](../MQTT_IMPLEMENTATION.md#companion-observer)
   for shared settings and role-switching precautions.

### Resource limits and other boards

The Waveshare uses `companion_4MB_384K.csv`, with two 1,835,008-byte app slots
and 384 KiB of SPIFFS. The gzipped UI lives in the app. At 350 contacts,
`/contacts3` uses 53,200 bytes before filesystem overhead. The advert cache
keeps at most 100 blobs on this partition. Leave space for channels, identity,
`/web_auth`, `/mqtt.json` and temporary files during settings updates.

On PSRAM boards the companion constructs the mesh in `setup()` after PSRAM
initialization. The observer prefers PSRAM for TLS buffers. The Waveshare
allows five active brokers. Task stacks and Wi-Fi still need internal memory. Start with
one broker and check `memory` and `get mqtt.stacks` during browser use and
reconnects before adding more. The combined build limits boards without
PSRAM to one active broker.

For Heltec V4, Xiao S3 WIO or Heltec V3, build
`heltec_v4_companion_observer_web`, `Xiao_S3_WIO_companion_observer_web` or
`Heltec_v3_companion_observer_web`. Each inherits its board's
`_companion_observer_mqtt` settings and adds the shared `[esp32_observer_web]`
flags and scripts. These three configurations have only been build-tested.

## ThinkNode M7 Ethernet companion with MQTT observer

Build with `pio run -e ThinkNode_M7_companion_observer_web`. This experimental
target is also in the beta observer releases. It uses the M7's
ESP32-S3, octal PSRAM and existing 8 MB flash layout (`default_8MB.csv`).
Each application slot holds 3,342,336 bytes. SPIFFS has 1.5 MiB.

1. Connect Ethernet and power the M7 over PoE. Open its USB serial console
   at 115200 baud. A new web password prints until the first successful
   login. Use `get web.password` to read it later. The password, login
   sessions and tickets work with Wi-Fi off.
2. Run `get link.status` for the selected interface and address. Open
   `http://<address>/` on a trusted LAN. The browser uses port 8765
   for its exclusive WebSocket. Port 5000 and the legacy Ethernet companion
   transport are disabled; for the MeshCore app, flash
   `ThinkNode_M7_companion_observer_mqtt` instead. In **Settings → Local Console**, choose
   **Network status** or run `get link.diag` to inspect fallback selection.
3. Ethernet needs no Wi-Fi settings. For optional fallback, run `wifi.setup`
   for a temporary Wi-Fi-only setup boot, or use `set wifi.ssid <network>`,
   `set wifi.pwd <password>` and `reboot` on the console.
   Both network options share the observer's existing configuration and
   companion credential import rules.

`NetworkLink` controls the CH390 for MQTT and both web listeners. At boot it
allows up to eight seconds for a lease, or about 750 ms if the PHY reports
no cable. It keeps checking for a cable even when no SSID is configured.
After an Ethernet outage it gives the cable three seconds to recover
before trying configured Wi-Fi. A working Wi-Fi fallback stays selected
until Ethernet has been ready for ten seconds.

A link loss, address change or switch of interface releases the WebSocket
owner. The listeners follow the selected address and MQTT reconnects.
If you opened a numeric IP that changed, use `get link.status` and open the
new address. Browser history and login cookies are specific to the host.
The firmware keeps the same web password.

The M7 build caps MQTT at three active brokers to leave internal memory
for Ethernet, the browser, and Wi-Fi during failover. Verify `memory`,
`get mqtt.stacks` and `get mqtt.stats` under load. The pinned CH390 driver
includes the PHY read fix. [Issue #103](https://github.com/agessaman/MeshCore/issues/103)
reports USB-powered stalls and power-on resets. Test PoE and USB power
separately and capture the boot log if the serial console stops responding.
