#!/usr/bin/env python3
"""Loopback radio at http://127.0.0.1:8080. Web password meshcore, remote admin or guest.
Requires the Python cryptography package for encrypted radio packets.
"""

import argparse
import asyncio
import base64
from collections import deque
from contextlib import suppress
import hashlib
import hmac
from http import HTTPStatus
from http.cookies import SimpleCookie
import json
import math
import secrets
import struct
import time
from urllib.parse import parse_qs, urlsplit

from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

from generate_companion_web import shipped_page, compress, etag

PROTOCOL = "meshcore-companion-v1"
OK = bytes([0])
MISSING = bytes([1, 2])
INVALID = bytes([1, 6])


def now():
    return int(time.time())


def contact(seed, name, kind, hops, flags=0, prefix=b""):
    key = prefix + bytes([seed]) * (32 - len(prefix))
    return struct.pack("<32sBBB64s32sIiiI", key, kind, flags, hops, b"\x12\x34", name.encode(),
                       now() - 300, 47500000, -122250000, now())


def channel(name, key):
    return struct.pack("<32s16s", name.encode(), key)


def message(source, body, legacy=False, path=2, kind=0, timestamp=None):
    direct = isinstance(source, bytes)
    code = (7 if legacy else 16) + (0 if direct else 1)
    meta = b"" if legacy else bytes([245, 0, 0])
    target = source[:6] if direct else bytes([source])
    return bytes([code]) + meta + target + struct.pack("<BBI", path, kind, timestamp if timestamp is not None else now()) + body.encode()


def encrypted(secret, plain):
    # Utils::encryptThenMAC, with zero padding only on a partial last block.
    aes = Cipher(algorithms.AES(secret[:16]), modes.ECB()).encryptor()
    ciphertext = aes.update(plain + bytes(-len(plain) % 16)) + aes.finalize()
    return hmac.digest(secret.ljust(32, b"\0"), ciphertext, "sha256")[:2] + ciphertext


def group_payload(secret, timestamp, text):
    return hashlib.sha256(secret).digest()[:1] + encrypted(secret, timestamp + b"\0" + text)


class Remote:
    def __init__(self, room):
        self.room = room
        self.password = b"admin"
        self.role = None
        self.values = {"name": "Camp" if room else "Summit", "radio": "915.125,62.5,8,5", "tx": "17",
                       "advert.interval": "120", "flood.max": "10", "repeat": "on"}

    def cli(self, command):
        if command == "ver":
            return "> Mock 1.0"
        if command == "advert":
            return "OK - Advert sent"
        if command in ("reboot", "timeout"):
            return None
        if command.startswith("password "):
            self.password = command[9:].encode()
            return "password now: " + command[9:]
        if command.startswith("get ") and command[4:] in self.values:
            return "> " + self.values[command[4:]]
        if command.startswith("set "):
            key, _, value = command[4:].partition(" ")
            if key in self.values and value:
                self.values[key] = value
                return "OK - reboot to apply" if key == "radio" else "OK"
        return "Unknown command"

    def response(self, code, key, arg, tag):
        prefix = key[:6]
        header = struct.pack("<BBI", 0x8c, 0, tag)
        owner = (self.values["name"] + "\nTrail crew\n<radio>").encode()
        if code == 57:
            return header + pad(struct.pack("<I", now()) + owner) if not self.room else None
        if code == 26:
            if arg not in (self.password, b"guest", b""):
                return bytes([0x86, 0]) + prefix
            self.role = 3 if arg == self.password else 0
            return bytes([0x85, int(self.role == 3)]) + prefix + struct.pack("<IBB", now(), self.role, 2)
        if self.role is None:
            return None
        if code == 27:
            common = struct.pack("<HHhh8IHhHH", 4085, 1, -113, -96, 12049, 875, 502, 135780,
                                 512, 363, 8231, 3818, 0, -13, 5, 34)
            extra = struct.pack("<HH", 123, 420) if self.room else struct.pack("<II", 4506, 12)
            return bytes([0x87, 0]) + prefix + common + extra
        if code == 39:
            return bytes([0x8b, 0]) + prefix + bytes.fromhex("00 74 0198 01 67 00d7 01 68 5a")
        if not self.room and arg == b"\x07":
            return header + pad(b"Mock 1.0\n" + owner)
        if arg[:3] == bytes([5, 0, 0]) and self.role == 3:
            return header + pad(bytes([99])*6 + bytes([3]) + (b"" if self.room else bytes([1])*7))
        if not self.room and arg[:2] == bytes([6, 0]) and len(arg) == 11 and arg[5:7] == bytes([0, 6]):
            offset = int.from_bytes(arg[3:5], "little")
            entries = [struct.pack("<6sIb", bytes([i])*6, 30*i, 8-i*3) for i in range(1, 13)]
            rows = entries[offset:offset+arg[2]]
            return header + pad(struct.pack("<HH", len(entries), len(rows)) + b"".join(rows))
        return None


def pad(body):
    # firmware decrypts AES-ECB replies without unpadding: 4 skipped tag bytes + body fill whole blocks
    return body + bytes(-(len(body) + 4) % 16)


class Observer:
    # Two pages of real preset names, including both virtual presets.
    presets = ("analyzer-us analyzer-eu nz-analyzer meshmapper meshrank waev meshomatic "
               "cascadiamesh tennmesh nashmesh ctmesh chimesh meshat.se eastidahomesh "
               "coloradomesh dutchmeshcore-1 dutchmeshcore-2 inwmesh mesh-chaun14 "
               "westmichmesh meshsonar custom none").split()

    def __init__(self):
        self.settings = {"packets": "on", "origin": "Trailhead", "iata": "SEA", "status": "on",
                         "raw": "off", "tx": "advert", "rx": "on", "advert.verify": "on", "interval": "5"}
        self.slots = [dict(preset=name, server="", port="0", username="", password="", token="",
                           topic="", iata="", audience="")
                      for name in ("analyzer-us", "custom", "meshrank", "none", "none", "none")]
        self.slots[1].update(server="mqtts://broker.example", port="8883", username="observer",
                             password="mock-broker-secret")

    def state(self, slot):
        name = slot["preset"]
        if name == "none":
            return "not configured"
        if ((name == "meshrank" and not slot["token"]) or
                (name != "meshrank" and (slot["iata"] or self.settings["iata"]) in ("", "XXX")) or
                (name == "inwmesh" and not slot["username"]) or
                (name in ("inwmesh", "mesh-chaun14") and not slot["password"])):
            return "wait"
        if name == "custom":
            return "disc" if slot["server"] else "not configured"
        return "ok"

    def summary(self, stats):
        status, counts, down = "", "", 0
        for i, slot in enumerate(self.slots, 1):
            state = self.state(slot)
            if state != "not configured":
                status += f", {i}: {slot['preset']} ({state})"
            if state == "ok":
                counts += f" s{i}=412/0"
            elif state == "disc":
                down += 1
                counts += f" s{i}=37/2!"
        if stats:
            outage = f" down={down}" if down else ""
            return f"> Free=91816 Max=40960 q:2/32 Outbox=128 drops=0/1 filt=4{outage} |{counts}"[:159]
        return f"> msgs: {self.settings['status']}{status}, q:2"[:159]

    def command(self, line):
        verb, target, arg = (line.split(" ", 2) + [""])[:3]
        prefix, _, key = target.partition(".")
        if prefix == "mqtt":
            if verb == "get":
                if key == "presets":
                    start = int(arg) if arg.isdecimal() and len(arg) <= 3 else 0
                    if start >= len(self.presets):
                        return f"Error: preset list start must be 0-{len(self.presets) - 1}"
                    page = ""
                    for i in range(start, len(self.presets)):
                        name = self.presets[i]
                        if len(page) + 1 + len(name) >= 142:
                            return page + f"... next:{i}"
                        page += ("," if page else "") + name
                    return page
                if key in ("stats", "status"):
                    return self.summary(key == "stats")
                if key == "interval":
                    return f"> {self.settings[key]} minutes ({int(self.settings[key]) * 60000} ms)"
                if key == "origin" and not self.settings[key]:
                    return "> Trailhead"
                if key in self.settings:
                    return "> " + self.settings[key]
            elif key in self.settings:
                if key == "interval" and (not arg.isdecimal() or not 1 <= int(arg) <= 60):
                    return "Error: interval must be between 1-60 minutes"
                if key == "iata" and arg and (len(arg) != 3 or not arg.isascii() or not arg.isalnum()):
                    return "Error: IATA code must be exactly 3 letters/digits (e.g. DEN)"
                self.settings[key] = arg.upper() if key == "iata" else arg
                if key == "interval":
                    return f"OK - interval set to {arg} minutes ({int(arg) * 60000} ms), bridge restarted"
                return "OK - IATA cleared" if key == "iata" and not arg else "OK"
            return "Unknown command"
        if len(prefix) != 5 or prefix[-1] not in "123456":
            return "Unknown command"
        index = int(prefix[-1])
        slot = self.slots[index - 1]
        if verb == "get" and key == "diag":
            state = self.state(slot)
            extra = {"ok": ", no errors", "disc": ", dc:2, first_disc:83s"}.get(state, "")
            return f"> mqtt{index}: {state}{extra}"
        if key not in slot:
            return "??: " + target
        if verb == "get":
            defaults = {"topic": "(default: meshcore/{iata}/{device}/{type})", "token": "(not set)",
                        "iata": f"(not set - using mqtt.iata: {self.settings['iata'] or 'not set'})",
                        "audience": "(not set - custom slots use username/password auth)"}
            return "> " + (slot[key] or defaults.get(key, ""))
        if key == "preset":
            if arg not in self.presets:
                return "Error: unknown preset. Use 'get mqtt.presets'"
            for i, other in enumerate(self.slots, 1):
                if i != index and arg not in ("none", "custom") and other["preset"] == arg:
                    return f"Error: preset '{arg}' is already assigned to slot {i}"
        if key == "port" and (not arg.isdecimal() or not 1 <= int(arg) <= 65535):
            return "Error: port must be between 1 and 65535"
        if key == "topic" and slot["preset"] != "custom":
            return "Error: topic template only applies to custom preset slots"
        if key == "iata":
            if arg and (len(arg) != 3 or not arg.isascii() or not arg.isalnum()):
                return "Error: IATA code must be exactly 3 letters/digits (e.g. DEN)"
            arg = arg.upper()
        slot[key] = arg
        if key == "token":
            return f"OK - slot {index} token set"
        if key == "iata":
            return f"OK - slot {index} IATA: {arg}" if arg else f"OK - slot {index} IATA cleared (using mqtt.iata)"
        if key == "audience":
            return f"OK - slot {index} JWT audience: {arg}" if arg else f"OK - slot {index} JWT audience cleared (using username/password auth)"
        if key in ("preset", "topic"):
            return f"OK - slot {index} {key}: {arg}"
        return "OK"


class Radio:
    def __init__(self, password="meshcore"):
        self.observer = Observer()
        self.password = password
        self.revoked = False
        self.name = b"Trailhead"
        self.power = 17
        self.location = struct.pack("<ii", 47500000, -122250000)
        self.params = struct.pack("<IIBB", 915125, 62500, 8, 5)
        self.manual = 1
        self.repeat = 0
        self.clock_offset = -30
        self.start = time.monotonic()
        self.path_mode = 0
        self.pin = 0
        self.multi, self.policy, self.telemetry = 0, 0, 1
        self.tuning = struct.pack("<II", 0, 1000)
        self.auto = bytes([4, 0])
        self.variables = {b"gps": b"1", b"gps_interval": b"60"}
        self.scope = self.override = b""
        self.restarting = False
        self.slots = [channel("Public", bytes.fromhex("8b3387e9c5cdea6ac9e5edbaa115cd72")),
                      bytes(48), channel("#ridge", hashlib.sha256(b"#ridge").digest()), bytes(48)]
        people = [contact(1, "River", 1, 2, 2), contact(2, "Summit", 2, 255),
                  contact(3, "Camp", 3, 1, 1), contact(5, "Weather Station", 4, 0, prefix=b"\x03\x03")]
        self.people = {row[:32]: row for row in people}
        # Last advert routes remain available independently of outbound resets.
        self.adverts = self.people.copy()
        self.anon_slots = set()
        self.remotes = {row[:32]: Remote(row[32] == 3) for row in people if row[32] in (2, 3)}
        ridge = bytes.fromhex("a5719eec38106b43") * 4
        self.remotes[ridge] = Remote(False)
        self.remotes[ridge].values["name"] = "Ridge"
        self.nearby = [(people[1][:32], 2, -11, 7), (people[3][:32], 4, 22, 15),
                       (ridge, 2, -32, -25), (bytes.fromhex("6ba141d37c84ac02") * 4, 4, 5, -3)]
        self.new = contact(4, "Lookout", 1, 0)
        self.adverts[self.new[:32]] = self.new
        self.messages = deque([message(people[0], "Are you at the trailhead?", True),
                               message(0, "River: Radio check, @[Trailhead] and @[Camp].", True), message(people[2], "Camp is open."),
                               message(2, "River: Clear above the pass.")], maxlen=64)
        self.sequence = 0
        self.echo_count = 0
        self.live_dm = people[0][:32]

    def echoes(self, writer, data, peer=None):
        # Cycle through 1, 2, 3, 0 repeats so quiet sends are reproducible.
        self.echo_count = (self.echo_count + 1) % 4
        timestamp = data[3:7]
        if peer:
            # A mock-only shared secret. The web client never gets this key.
            secret = hashlib.sha256(peer[:32] + bytes([99])*32).digest()
            payload = peer[:1] + bytes([99]) + encrypted(secret, timestamp + data[2:3] + data[13:])
        else:
            secret = self.slots[data[2]][32:]
            payload = group_payload(secret, timestamp, self.name + b": " + data[7:])
        for i in range(self.echo_count):
            if peer and peer[34] != 255:
                # Direct forwarding removes one address from the path at each hop.
                count, width = peer[34] & 63, 1 + (peer[34] >> 6)
                if i >= count:
                    break
                path = bytes([peer[34]-i-1]) + peer[35+(i+1)*width:35+count*width]
                header = 0x0a
            else:
                hops = [bytes([2])*3, bytes.fromhex("a5719e"), bytes.fromhex("6ba141")]
                path = bytes([(self.path_mode << 6) | (i+1)]) + b"".join(
                    hop[:self.path_mode+1] for hop in hops[:i+1])
                header = 0x09 if peer else 0x15
            frame = struct.pack("<BbbB", 0x88, 15-i*13, -87-i*8, header) + path + payload
            if len(frame) <= 176:
                asyncio.get_running_loop().call_later(0.35 + i*0.55, send_frame, writer, frame)

    def local_cli(self, data):
        data = data.lstrip(b" ")
        tag = b""
        if len(data) > 4 and data[2:3] == b"|":
            tag, data = data[:3], data[3:]
        line = data.decode(errors="replace")
        freq, bw, sf, cr = struct.unpack("<IIBB", self.params)
        replies = {
            "ver": "1.0 mock (Build: 3 Dec 2026)", "board": "ESP32 Mock",
            "get name": "> " + self.name.decode(errors="replace"), "get tx": f"> {self.power}",
            "get radio": f"> {freq / 1000:g},{bw / 1000:g},{sf},{cr}",
            "get link.status": "> ethernet: connected, IP: 127.0.0.1",
            "get wifi.status": "> n/a (ethernet selected; use get link.status)", "get wifi.ip": "> 127.0.0.1",
            "get wifi.pwd": "> mock-wifi-secret", "get web.password": "> " + self.password,
            "clear crash": "OK - crash dump cleared"
        }
        reply = replies.get(line, "Unknown command")
        if line in ("reboot", "shutdown", "poweroff"):
            self.restarting = True
            return []
        if line.startswith(("get mqtt", "set mqtt")):
            reply = self.observer.command(line)
        elif line == "web.password reset" or line.startswith("set web.password "):
            password = secrets.token_hex(6) if line == "web.password reset" else line[17:]
            if 8 <= len(password.encode()) <= 64:
                self.password = password
                self.revoked = True
                return []
            reply = "Error: web.password must be 8-64 characters"
        elif line.startswith("set name ") and 0 < len(data[9:]) <= 31:
            self.name = data[9:]
            reply = "OK"
        elif line.startswith("set tx "):
            try:
                self.power = max(-128, min(127, int(line[7:])))
                reply = "OK"
            except ValueError:
                return [INVALID]
        return [bytes([29]) + tag + reply.encode()]

    def command(self, data, writer):
        code, arg = data[0], data[1:]
        if code == 66 and len(arg) >= 2:
            return self.local_cli(arg)
        if code == 22 and len(arg) == 1:
            return [struct.pack("<4BI12s40s20sBB", 13, 14, 32, len(self.slots), self.pin,
                                b"3 Dec 2026", b"ESP32 Mock", b"1.0 mock", self.repeat, self.path_mode)]
        if code == 1 and len(arg) >= 7:
            return [struct.pack("<BBbB32s", 5, 1, self.power, 22, bytes([99])*32) + self.location +
                    bytes([self.multi, self.policy, self.telemetry, self.manual]) + self.params + self.name]
        if code == 4:
            rows = [row for key, row in self.people.items() if key not in self.anon_slots]
            return [struct.pack("<BI", 2, len(rows)), *(bytes([3]) + row for row in rows),
                    struct.pack("<BI", 4, now())]
        if code == 10:
            return [self.messages.popleft() if self.messages else bytes([10])]
        if code == 55 and len(arg) in (6, 10) and arg[0] in (0x80, 0x81):
            flags, mask, tag = struct.unpack_from("<BBI", arg)
            since = int.from_bytes(arg[6:], "little")
            for i, (key, kind, inbound, outbound) in enumerate(self.nearby):
                if mask & (1 << kind) and now() - 300 >= since:
                    header = struct.pack("<BbbBBbI", 0x8e, inbound, -92-i, 0, 0x90 | kind, outbound, tag)
                    response = header + (key[:8] if flags & 1 else key)
                    asyncio.get_running_loop().call_later(0.25 + i * 0.35, send_frame, writer, response)
            return [OK]
        if code in (26, 27, 29, 50, 57) or (code == 39 and len(arg) == 35):
            key = arg[3:] if code == 39 else arg[:32]
            remote = self.remotes.get(key)
            if code == 57 and key not in self.people:
                # A temporary type-zero slot is visible to lookup but skipped
                # by GET_CONTACTS even after a subsequent in-place update.
                self.anon_slots.add(key)
                self.people[key] = key + bytes(111) + struct.pack("<I", now())
            if key not in self.people or (not remote and code != 57):
                return [MISSING]
            if code == 29:
                remote.role = None
                return [OK]
            self.sequence += 1
            tag = int.from_bytes(key[:4], "little") if code == 26 else self.sequence
            row = self.people[key]
            route = row[34]
            if code == 57:
                width, count = 1 + (route >> 6), route & 63
                hops = [row[35+i*width:35+(i+1)*width] for i in range(count)]
                if route == 255 or arg[32:] != bytes([2, route if count else 0]) + b"".join(reversed(hops)):
                    remote = None
            response = remote.response(code, key, arg[32:], tag) if remote else None
            if response:
                asyncio.get_running_loop().call_later(0.25, send_frame, writer, response)
            return [struct.pack("<BBII", 6, int(route == 255), tag, 3000)]
        if code == 2 and len(data) >= 14:
            key = next((key for key in self.people if key.startswith(data[7:13])), None)
            if not key:
                return [MISSING]
            if data[1] == 1:
                remote = self.remotes.get(key)
                if not remote or remote.role != 3:
                    return [INVALID]
                command = data[13:].decode(errors="replace")
                tag = command[:3] if command[2:3] == "|" else ""
                reply = remote.cli(command[len(tag):])
                if reply:
                    def deliver():
                        self.messages.append(message(key, tag + reply, path=255, kind=1))
                        send_frame(writer, bytes([0x83]))
                    asyncio.get_running_loop().call_later(0.25, deliver)
                return [struct.pack("<BBII", 6, 0, 0, 3000)]
            self.sequence += 1
            ack = self.sequence
            self.echoes(writer, data, self.people[key])
            asyncio.get_running_loop().call_later(0.6, send_frame, writer, struct.pack("<BII", 130, ack, 600))
            return [struct.pack("<BBII", 6, int(self.people[key][34] == 255), ack, 3000)]
        if code == 3 and len(data) >= 7 and data[2] < len(self.slots):
            self.echoes(writer, data)
            return [OK]
        if code == 5:
            return [struct.pack("<BI", 9, now() + self.clock_offset)]
        if code == 39 and arg == bytes(3):
            return [bytes([139, 0]) + bytes([99])*6 + bytes.fromhex("00 74 0187 00 67 00d2 01 68 69")]
        if code == 56 and len(arg) == 1:
            if arg[0] == 0:
                return [struct.pack("<BBHIHB", 24, 0, 3910, int(time.monotonic() - self.start), 0, 0)]
            if arg[0] == 1:
                return [struct.pack("<BBhbbII", 24, 1, -117, -92, -11, 18, 92)]
            if arg[0] == 2:
                return [struct.pack("<BB7I", 24, 2, 64, 17, 9, 8, 52, 12, 1)]
            return [INVALID]
        if code == 43:
            return [bytes([23]) + self.tuning]
        if code == 40:
            return [bytes([21]) + b",".join(k + b":" + v for k, v in self.variables.items())]
        if code == 42 and len(arg) == 33:
            row = self.adverts.get(arg[1:])
            if not row or row[34] == 255:
                return [MISSING]
            size = (row[34] & 63) * (1 + (row[34] >> 6))
            return [struct.pack("<BIB", 22, now() - 300, row[34]) + row[35:35+size]]
        if code == 59:
            return [bytes([25]) + self.auto]
        if code == 60:
            return [struct.pack("<B6I", 26, 433000, 433000, 869495, 869495, 918000, 918000)]
        if code == 64:
            return [bytes([28]) + self.scope]
        if code == 20:
            return [struct.pack("<BHII", 12, 3910, 112, 1024)]
        if code == 31 and len(arg) == 1:
            return [bytes([18]) + arg + self.slots[arg[0]] if arg[0] < len(self.slots) else MISSING]
        if code == 32 and len(arg) == 49 and arg[0] < len(self.slots):
            name, secret = arg[1:33], arg[33:]
            if any(arg[1:]) and (not any(secret) or name[-1] or not name[0]):
                return [INVALID]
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
                self.anon_slots.discard(arg)
        elif code == 9 and len(arg) in (143, 147):
            self.people[arg[:32]] = arg if len(arg) == 147 else arg + struct.pack("<I", now())
        elif code == 8 and 1 <= len(arg) <= 31:
            self.name = arg
        elif code == 14 and len(arg) == 8:
            self.location = arg
        elif code == 38 and 1 <= len(arg) <= 4:
            self.manual = arg[0]
            if len(arg) > 1:
                self.telemetry = arg[1] & 63
            if len(arg) > 2:
                self.policy = arg[2]
            if len(arg) > 3:
                self.multi = arg[3]
        elif code == 21 and len(arg) == 8:
            self.tuning = arg
        elif code == 37 and len(arg) == 4:
            pin = int.from_bytes(arg, "little")
            if pin != 0 and not 100000 <= pin <= 999999:
                return [INVALID]
            self.pin = pin
        elif code == 41 and b":" in arg:
            key, value = arg.split(b":", 1)
            if key not in self.variables or not value.isdigit():
                return [INVALID]
            if int(value) > (1 if key == b"gps" else 86400):
                return [INVALID]
            self.variables[key] = value
        elif code == 58 and len(arg) in (1, 2):
            self.auto = arg if len(arg) == 2 else arg + self.auto[1:]
        elif code == 61 and len(arg) == 2 and not arg[0] and arg[1] < 3:
            self.path_mode = arg[1]
        elif code == 63 and len(arg) in (0, 47):
            if arg and (not arg[0] or arg[30]):
                return [INVALID]
            self.scope = arg
        elif code == 54 and (arg in (bytes([1]), bytes([0])) or len(arg) == 17 and not arg[0]):
            self.override = arg
        elif (code == 19 and arg == b"reboot") or (code == 51 and arg == b"reset"):
            if code == 51:
                self.__init__(self.password)
            self.people = {key: row for key, row in self.people.items() if row[32]}
            self.anon_slots.clear()
            self.restarting = True
            return []
        elif code == 11 and len(arg) == 11:
            freq, bw, sf, cr, repeat = struct.unpack("<IIBBB", arg)
            if repeat and freq not in (433000, 869495, 918000):
                return [INVALID]
            if not (150000 <= freq <= 2500000 and 7000 <= bw <= 500000 and 5 <= sf <= 12 and 5 <= cr <= 8):
                return [INVALID]
            self.params, self.repeat = arg[:10], arg[10]
        elif code == 12 and len(arg) == 1:
            self.power = struct.unpack("b", arg)[0]
        elif code == 6 and len(arg) == 4:
            seconds = int.from_bytes(arg, "little")
            if seconds < now() + self.clock_offset:
                return [INVALID]
            self.clock_offset = seconds - now()
        elif code != 7 or arg not in (bytes([0]), bytes([1])):
            return [INVALID]
        return [OK]

    async def pushes(self, writer, interval):
        await asyncio.sleep(1)
        if self.new[:32] not in self.people:
            if not (self.manual & 1) or self.auto[0] & (1 << self.new[32]):
                self.people[self.new[:32]] = self.new
            send_frame(writer, bytes([138]) + self.new)
        count = 0
        while True:
            await asyncio.sleep(interval)
            timestamp = now()
            stamp = struct.pack("<I", timestamp)
            loop = asyncio.get_running_loop()
            # The raw logs precede their waiting pushes. Deliver a second
            # path later, without another queue entry or notification.
            target = next((i for i, slot in enumerate(self.slots) if any(slot)), None)
            peer = self.live_dm if target is not None else next(iter(self.people), None)
            if peer in self.people:
                self.live_dm = None
                body = "I can hear you from the ridge."
                secret = hashlib.sha256(peer + bytes([99])*32).digest()
                payload = bytes([99]) + peer[:1] + encrypted(secret, stamp + b"\0" + body.encode())
                send_frame(writer, bytes.fromhex("88 f5 a1 09 02 02 12") + payload)
                self.messages.append(message(peer, body, timestamp=timestamp))
                send_frame(writer, bytes([131]))
                loop.call_later(0.25, send_frame, writer, bytes.fromhex("88 07 a6 09 01 02") + payload)
            if target is not None:
                count += 1
                body = f"River: Signal check {count}"
                payload = group_payload(self.slots[target][32:], stamp, body.encode())
                send_frame(writer, bytes.fromhex("88 f5 a1 15 43 0202 a4be 0303") + payload)
                self.messages.append(message(target, body, path=0x43, timestamp=timestamp))
                send_frame(writer, bytes([131]))
                loop.call_later(0.15, send_frame, writer, bytes.fromhex("88 09 a7 15 01 12") + payload)
                late = bytes.fromhex("88 e4 98 14 12340000 42 0202 3412") + payload
                loop.call_later(0.50, send_frame, writer, late)
                loop.call_later(0.60, send_frame, writer, late)  # same route, still one path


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
        self.radio = Radio(args.password)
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
            if len(supplied) != 1 or not secrets.compare_digest(supplied[0].encode(), self.radio.password.encode()):
                self.failures += 1
                if self.failures >= 5:
                    wait = min(300, 5 << min(self.failures - 5, 6))
                    self.locked = t + wait
                    return reply(429, error="locked", retry_s=wait)
                return reply(401, error="bad_password")
            self.failures = 0
            if len(self.sessions) >= 4:
                self.revoke(min(self.sessions, key=self.sessions.get))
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
        self.radio.override = b""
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
                    if self.radio.restarting or self.radio.revoked:
                        if self.radio.restarting:
                            self.radio.start = time.monotonic()
                        self.radio.restarting = self.radio.revoked = False
                        for session in list(self.sessions):
                            self.revoke(session)
                        return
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
