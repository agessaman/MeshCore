#!/usr/bin/env python3
"""Run a loopback companion at http://127.0.0.1:8080 with password meshcore."""

import argparse
import asyncio
import base64
from collections import deque
from contextlib import suppress
import hashlib
from http import HTTPStatus
from http.cookies import SimpleCookie
import json
import math
import secrets
import struct
import time
from urllib.parse import parse_qs, urlsplit

from generate_companion_web import shipped_page, compress, etag

PROTOCOL = "meshcore-companion-v1"
OK = bytes([0])
MISSING = bytes([1, 2])
INVALID = bytes([1, 6])


def now():
    return int(time.time())


def contact(seed, name, kind, hops):
    return struct.pack("<32sBBB64s32sIiiI", bytes([seed]) * 32, kind, 0, hops, b"", name.encode(),
                       now() - 300, 47500000, -122250000, now())


def channel(name, key):
    return struct.pack("<32s16s", name.encode(), key)


def message(source, body, legacy=False):
    direct = isinstance(source, bytes)
    code = (7 if legacy else 16) + (0 if direct else 1)
    meta = b"" if legacy else bytes([245, 0, 0])
    target = source[:6] if direct else bytes([source])
    return bytes([code]) + meta + target + struct.pack("<BBI", 2, 0, now()) + body.encode()


class Radio:
    def __init__(self):
        self.name = b"Trailhead"
        self.power = 17
        self.location = struct.pack("<ii", 47500000, -122250000)
        self.params = struct.pack("<IIBB", 915125, 62500, 8, 5)
        self.manual = 1
        self.repeat = 0
        self.clock = 0
        self.slots = [channel("Public", bytes.fromhex("8b3387e9c5cdea6ac9e5edbaa115cd72")),
                      bytes(48), channel("#ridge", hashlib.sha256(b"#ridge").digest()), bytes(48)]
        people = [contact(1, "River", 1, 2), contact(2, "Summit", 2, 255), contact(3, "Camp", 3, 1)]
        self.people = {row[:32]: row for row in people}
        self.new = contact(4, "Lookout", 1, 0)
        self.messages = deque([message(people[0], "Are you at the trailhead?", True),
                               message(0, "River: Radio check", True), message(people[2], "Camp is open."),
                               message(2, "River: Clear above the pass.")], maxlen=64)
        self.sequence = 0

    def command(self, data, writer):
        code, arg = data[0], data[1:]
        if code == 22 and len(arg) == 1:
            return [struct.pack("<4BI12s40s20sBB", 13, 14, 32, len(self.slots), 0, b"", b"Mock", b"1.0", self.repeat, 0)]
        if code == 1 and len(arg) >= 7:
            return [struct.pack("<BBbB32s", 5, 1, self.power, 22, bytes([99])*32) + self.location +
                    bytes([0, 0, 0, self.manual]) + self.params + self.name]
        if code == 4:
            return [struct.pack("<BI", 2, len(self.people)), *(bytes([3]) + row for row in self.people.values()),
                    struct.pack("<BI", 4, now())]
        if code == 10:
            return [self.messages.popleft() if self.messages else bytes([10])]
        if code == 2 and len(data) >= 14:
            if not any(key.startswith(data[7:13]) for key in self.people):
                return [MISSING]
            self.sequence += 1
            ack = self.sequence
            asyncio.get_running_loop().call_later(0.6, send_frame, writer, struct.pack("<BII", 130, ack, 600))
            return [struct.pack("<BBII", 6, 0, ack, 3000)]
        if code == 3 and len(data) >= 7 and data[2] < len(self.slots):
            return [OK]
        if code == 20:
            return [struct.pack("<BHII", 12, 3910, 112, 1024)]
        if code == 31 and len(arg) == 1:
            return [bytes([18]) + arg + self.slots[arg[0]] if arg[0] < len(self.slots) else MISSING]
        if code == 32 and len(arg) == 49 and arg[0] < len(self.slots):
            self.slots[arg[0]] = arg[1:]
        elif code in (13, 15, 16, 30):
            if arg not in self.people:
                return [MISSING]
            row = self.people[arg]
            if code == 30:
                return [bytes([3]) + row]
            if code == 13:
                self.people[arg] = row[:34] + bytes([255]) + row[35:]
            if code == 15:
                del self.people[arg]
        elif code == 9 and len(arg) == 147:
            self.people[arg[:32]] = arg
        elif code == 8 and 1 <= len(arg) <= 31:
            self.name = arg
        elif code == 14 and len(arg) == 8:
            self.location = arg
        elif code == 38 and len(arg) == 1:
            self.manual = arg[0]
        elif code == 11 and len(arg) == 11:
            self.params, self.repeat = arg[:10], arg[10]
        elif code == 12 and len(arg) == 1:
            self.power = struct.unpack("b", arg)[0]
        elif code == 6 and len(arg) == 4:
            seconds = int.from_bytes(arg, "little")
            if seconds < self.clock:
                return [INVALID]
            self.clock = seconds
        elif code != 7 or arg not in (bytes([0]), bytes([1])):
            return [INVALID]
        return [OK]

    async def pushes(self, writer, interval):
        await asyncio.sleep(1)
        if self.new[:32] not in self.people:
            if not self.manual:
                self.people[self.new[:32]] = self.new
            send_frame(writer, bytes([138]) + self.new)
        count = 0
        while True:
            await asyncio.sleep(interval)
            target = next((i for i, slot in enumerate(self.slots) if any(slot)), next(iter(self.people), None))
            if target is not None:
                count += 1
                self.messages.append(message(target, f"River: Signal check {count}"))
                send_frame(writer, bytes([131]))


def send_frame(writer, payload, opcode=2):
    if writer.is_closing():
        return
    n = len(payload)
    length = bytes([n]) if n < 126 else struct.pack("!BH", 126, n)
    writer.write(bytes([128 | opcode]) + length + payload)


def respond(writer, status, body=b"", **headers):
    lines = [f"HTTP/1.1 {status} {HTTPStatus(status).phrase}", f"Content-Length: {len(body)}", "Connection: close"]
    lines.extend(f"{key}: {value}" for key, value in headers.items())
    writer.write(("\r\n".join(lines) + "\r\n\r\n").encode() + body)


def authority(host, port):
    return host if port == 80 else f"{host}:{port}"


def checked_host(headers, port):
    value = headers.get("host", "").lower()
    return next((host for host in ("127.0.0.1", "localhost") if value == authority(host, port)), None)


class Mock:
    def __init__(self, args):
        self.args = args
        self.radio = Radio()
        self.owner = self.owner_sid = None
        self.ws_running = False
        self.sessions = {}
        self.tickets = {}
        self.locked = self.failures = 0
        self.page = None if args.no_ui else compress(shipped_page())

    def revoke(self, sid):
        self.sessions.pop(sid, None)
        self.tickets = {key: value for key, value in self.tickets.items() if value[0] != sid}
        if self.owner and self.owner_sid == sid:
            send_frame(self.owner, struct.pack("!H", 1001), 8)
            self.owner.close()
            self.owner = self.owner_sid = None

    def expire(self):
        t = time.monotonic()
        for sid in list(self.sessions):
            if self.sessions[sid] <= t:
                self.revoke(sid)
        self.tickets = {key: value for key, value in self.tickets.items() if value[1] > t}
        return t

    async def expire_idle(self):
        while True:
            await asyncio.sleep(1)
            self.expire()

    def http(self, writer, method, path, headers, body):
        extra = {"Content-Type": "application/json", "Cache-Control": "no-store"}

        def reply(status, **fields):
            respond(writer, status, json.dumps({"ok": status == 200, **fields}).encode(), **extra)

        host = checked_host(headers, self.args.port)
        if not host:
            return reply(421, error="invalid_request")
        if method == "POST" and headers.get("origin") != "http://" + authority(host, self.args.port):
            return reply(403, error="invalid_request")
        if method == "GET" and path == "/":
            if not self.page:
                return respond(writer, 404)
            tag = etag(self.page)
            cached = headers.get("if-none-match") == tag
            return respond(writer, 304 if cached else 200, b"" if cached else self.page,
                           **{"ETag": tag, "Content-Encoding": "gzip", "Content-Type": "text/html; charset=utf-8",
                              "Cache-Control": "no-cache"})
        t = self.expire()
        cookie = SimpleCookie(headers.get("cookie", "")).get("mc_session")
        sid = cookie.value if cookie else ""
        route = method, path
        if route == ("POST", "/api/login"):
            if t < self.locked:
                return reply(429, error="locked", retry_s=math.ceil(self.locked - t))
            form = headers.get("content-type", "").split(";")[0] == "application/x-www-form-urlencoded"
            supplied = parse_qs(body.decode()).get("password", []) if form else []
            if len(supplied) != 1 or not secrets.compare_digest(supplied[0].encode(), self.args.password.encode()):
                self.failures += 1
                if self.failures >= 5:
                    wait = min(300, 5 << min(self.failures - 5, 6))
                    self.locked = t + wait
                    return reply(429, error="locked", retry_s=wait)
                return reply(401, error="bad_password")
            self.failures = 0
            if len(self.sessions) >= 4:
                return reply(429, error="sessions_full")
            sid = secrets.token_hex(16)
            self.sessions[sid] = t + 86400
            extra["Set-Cookie"] = f"mc_session={sid}; Path=/; HttpOnly; SameSite=Strict"
            return reply(200)
        if route == ("POST", "/api/logout"):
            self.revoke(sid)
            extra["Set-Cookie"] = "mc_session=; Max-Age=0; Path=/; HttpOnly; SameSite=Strict"
            return reply(200)
        if route not in (("GET", "/api/session"), ("POST", "/api/ws-ticket")):
            return reply(404)
        if not self.ws_running:
            return reply(503, error="ws_unavailable")
        if sid not in self.sessions:
            return reply(401, error="unauthorized")
        self.sessions[sid] = t + 86400
        if route == ("GET", "/api/session"):
            return reply(200, ws_port=self.args.ws_port, ws_path="/companion", fw="1.0 mock",
                         node=self.radio.name.decode(errors="replace"))
        if len(self.tickets) >= 4:
            return reply(429, error="tickets_full")
        ticket = secrets.token_hex(16)
        self.tickets[ticket] = (sid, t + 30)
        return reply(200, ticket=ticket, ttl_s=30)

    async def ws(self, reader, writer, method, path, headers):
        url = urlsplit(path)
        host = checked_host(headers, self.args.ws_port)
        if not host:
            return respond(writer, 421)
        key = headers.get("sec-websocket-key")
        if (method != "GET" or headers.get("origin") != "http://" + authority(host, self.args.port)
                or not key or url.path != "/companion" or headers.get("sec-websocket-protocol") != PROTOCOL
                or headers.get("upgrade", "").lower() != "websocket" or headers.get("sec-websocket-version") != "13"):
            return respond(writer, 401)
        t = self.expire()
        ticket = parse_qs(url.query).get("t", [""])[0]
        sid, _ = self.tickets.pop(ticket, ("", 0))
        if sid not in self.sessions:
            return respond(writer, 401)
        self.sessions[sid] = t + 86400
        digest = hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()
        accept = base64.b64encode(digest).decode()
        writer.write(("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                      f"Sec-WebSocket-Accept: {accept}\r\nSec-WebSocket-Protocol: {PROTOCOL}\r\n\r\n").encode())
        if self.owner:
            send_frame(writer, struct.pack("!H", 4001) + b"busy", 8)
            return
        self.owner, self.owner_sid = writer, sid
        pushes = asyncio.create_task(self.radio.pushes(writer, self.args.interval))
        try:
            while True:
                flags, length = await reader.readexactly(2)
                opcode = flags & 15
                size = length & 127
                if size == 126:
                    size = int.from_bytes(await reader.readexactly(2), "big")
                if not length & 128 or flags & 240 != 128:
                    send_frame(writer, struct.pack("!H", 1002), 8)
                    return
                if length & 127 == 127 or size > 176:
                    send_frame(writer, struct.pack("!H", 1009), 8)
                    return
                mask = await reader.readexactly(4)
                data = bytes(b ^ mask[i % 4] for i, b in enumerate(await reader.readexactly(size)))
                if self.owner is not writer:
                    return
                if opcode == 8:
                    send_frame(writer, data, 8)
                    return
                if opcode == 9:
                    send_frame(writer, data, 10)
                elif opcode == 10:
                    continue
                elif opcode != 2 or not size:
                    send_frame(writer, struct.pack("!H", 1003), 8)
                    return
                else:
                    for frame in self.radio.command(data, writer):
                        send_frame(writer, frame)
                await writer.drain()
        finally:
            if self.owner is writer:
                self.owner = self.owner_sid = None
            pushes.cancel()
            with suppress(asyncio.CancelledError):
                await pushes

    async def handle(self, reader, writer):
        try:
            head = await asyncio.wait_for(reader.readuntil(b"\r\n\r\n"), 10)
            start, *lines = head.decode("latin1").strip().split("\r\n")
            method, path, _ = start.split()
            headers = {}
            for line in lines:
                name, value = line.split(":", 1)
                name = name.lower()
                headers[name] = value.strip() if name not in headers else headers[name] + ", " + value.strip()
            if writer.get_extra_info("sockname")[1] == self.args.ws_port:
                await self.ws(reader, writer, method, path, headers)
            else:
                length = int(headers.get("content-length", 0))
                if not 0 <= length <= 4096:
                    return respond(writer, 400)
                body = await asyncio.wait_for(reader.readexactly(length), 10)
                self.http(writer, method, path, headers, body)
        except (ConnectionError, asyncio.IncompleteReadError, asyncio.TimeoutError, asyncio.LimitOverrunError, ValueError):
            pass
        finally:
            writer.close()
            with suppress(ConnectionError):
                await writer.wait_closed()


async def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=8080)
    parser.add_argument("--ws-port", type=int, default=8765)
    parser.add_argument("--password", default="meshcore")
    parser.add_argument("--interval", type=float, default=15)
    parser.add_argument("--no-ui", action="store_true")
    args = parser.parse_args()
    if args.ws_port == args.port:
        parser.error("Use distinct HTTP and WebSocket ports")
    if args.interval <= 0:
        parser.error("Use a positive push interval")
    mock = Mock(args)
    http = await asyncio.start_server(mock.handle, "127.0.0.1", args.port)
    try:
        ws = await asyncio.start_server(mock.handle, "127.0.0.1", args.ws_port)
    except OSError:
        print(f"Cannot listen on WebSocket port {args.ws_port}", flush=True)
        async with http:
            await http.serve_forever()
        return
    mock.ws_running = True
    print(f"Serving http://{authority('127.0.0.1', args.port)} with WebSocket port {args.ws_port}", flush=True)
    async with http, ws:
        await asyncio.gather(http.serve_forever(), ws.serve_forever(), mock.expire_idle())


if __name__ == "__main__":
    with suppress(KeyboardInterrupt):
        asyncio.run(main())
