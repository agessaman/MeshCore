"use strict";

const assert = require("node:assert/strict");
const {createHash} = require("node:crypto");
const {parse, cmd, hashtag, contactPath} = require("../webui/companion/protocol.js");
const frame = hex => Uint8Array.from(Buffer.from(hex.replace(/ /g, ""), "hex"));
const key = "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f";
const prefix = "000102030405";
const time = 0x12345678;

// MyMesh.cpp:1099-1140, signed power and microdegrees before the four preferences.
assert.deepEqual(parse(frame("05 01 f7 16 " + key + " e0cad402 f09cb6f8 01020305 b5f60d00 24f40000 08 05 4c616b65")), {
  code:5, type:1, power:-9, maxPower:22, key, lat:47.5, lon:-122.25, multi:1, policy:2,
  telemetry:3, manual:5, freq:915.125, bw:62.5, sf:8, cr:5, name:"Lake"
});

// MyMesh.cpp:172-193, fixed 64-byte path and 32-byte name.
const raw = frame("03 " + key + " 02 01 42 12345678" + "00".repeat(60) + " 526964676500" + "ff".repeat(26)
  + " 78563412 e0cad402 f09cb6f8 01000000");
assert.deepEqual(parse(raw), {code:3, key, type:2, flags:1, path:66, name:"Ridge", advert:time,
  lat:47.5, lon:-122.25, modified:1, raw});
assert.deepEqual(cmd.add(parse(raw)), frame("09" + Buffer.from(raw.slice(1)).toString("hex")));

// MyMesh.cpp:441-469 and 564-590, v3 inserts signed quarter-dB SNR and two reserved bytes.
for (const [header, id, snr] of [
  ["07 000102030405", prefix, null], ["08 04", 4, null],
  ["10 f3 0000 000102030405", prefix, -3.25], ["11 05 0000 04", 4, 1.25]
]) {
  assert.deepEqual(parse(frame(header + " ff 00 78563412 4869c3a9")), {
    code:parseInt(header,16), snr, id, path:255, type:0, time, sender:null, body:"Hié"
  });
}
assert.deepEqual(parse(frame("07 000102030405 02 02 78563412 aabbccdd 4869")), {
  code:7, snr:null, id:prefix, path:2, type:2, time, sender:"aabbccdd", body:"Hi"
});
assert.deepEqual(parse(frame("06 01 112233ff e8030000")), {code:6, flood:true, ack:0xff332211, timeout:1000});
assert.deepEqual(parse(frame("82 112233ff 41000000")), {code:130, ack:0xff332211, trip:65});

// MyMesh.cpp:1155-1222, 1284-1291 and 1449-1464.
assert.deepEqual(cmd.direct(prefix,time,"Hié"), frame("02 00 00 78563412 000102030405 4869c3a9"));
assert.deepEqual(cmd.group(4,time,"Hi","Lake"), frame("03 00 04 78563412 4869"));
assert.deepEqual(cmd.radio(915.125,62.5,8,5,true), frame("0b b5f60d00 24f40000 08 05 01"));
assert.deepEqual(cmd.name("Lake"), frame("08 4c616b65"));
assert.deepEqual(cmd.position(47.5,-122.25), frame("0e e0cad402 f09cb6f8"));
assert.deepEqual(cmd.query(), frame("16 03"));
assert.deepEqual(cmd.start(), frame("01 00000000000000 576562"));
assert.equal(hashtag("#test"), "9cd8fcf22a47333b591d96a2b848b73f");
const secret = frame(key.slice(0,32));
const channel = parse(frame("12 01 " + "00".repeat(32) + key.slice(0,32)));
assert.equal(channel.tag, createHash("sha256").update(secret).digest("hex").slice(0,32));
for (const name of ["#Café", "#" + "x".repeat(30)]) {
  assert.equal(hashtag(name), createHash("sha256").update(name).digest("hex").slice(0,32));
}
assert.throws(() => cmd.name("é".repeat(16)));
assert.throws(() => cmd.group(0,time,"x".repeat(155),"Lake"));
assert.throws(() => cmd.setChannel(0,"Test","00".repeat(16)));
assert.throws(() => parse(raw.slice(0,147)));

const info = frame("0d 0e 20 08 40e20100 " + "00".repeat(72) + " 01 02");
info.set(Buffer.from("3 Dec 2026"), 8);
info.set(Buffer.from("Mock"), 20);
info.set(Buffer.from("v1.19"), 60);
assert.deepEqual(parse(info), {code:13, version:14, maxContacts:64, maxChannels:8, pin:123456,
  build:"3 Dec 2026", model:"Mock", firmware:"v1.19", repeat:true, pathMode:2});
assert.deepEqual(parse(frame("0d 03")), {code:13, version:3});
assert.equal(parse(info.slice(0,80)).repeat, undefined);
assert.equal(parse(info.slice(0,81)).pathMode, undefined);
info[1] = 8;
assert.equal(parse(info).repeat, undefined);
assert.equal(parse(info).pathMode, undefined);

assert.deepEqual(contactPath(parse(raw)), ["1234","5678"]);
const flagged = parse(raw);
flagged.flags = raw[34] = 0xfe;
const update = cmd.flags(flagged, 1, 1);
assert.equal(update.length, 144);
assert.equal(update[0], 9);
assert.equal(update[34], 0xff);
assert.equal(raw[34], 0xfe);
assert.deepEqual(update.slice(35), raw.slice(35,144));
assert.equal(cmd.flags(flagged, 14, 0).at(34), 0xf0);
assert.deepEqual(cmd.advertPath(key), frame("2a 00 " + key));
assert.deepEqual(parse(frame("16 78563412 42 abcd 1234")), {code:22, time, path:66, hashes:["abcd","1234"]});
assert.deepEqual(cmd.radio(915.125,62.5,8,5), frame("0b b5f60d00 24f40000 08 05"));
assert.deepEqual(cmd.other(5), frame("26 05"));
assert.deepEqual(cmd.other(5, 0x24, 1, 0), frame("26 05 24 01 00"));
assert.deepEqual(cmd.autoAdd(), frame("3b"));
assert.deepEqual(cmd.setAutoAdd(31, 64), frame("3a 1f 40"));
assert.deepEqual(cmd.setAutoAdd(3), frame("3a 03"));
assert.deepEqual(parse(frame("19 1f 40")), {code:25, flags:31, limit:64});
assert.equal(parse(frame("19 01")).limit, undefined);
assert.deepEqual(cmd.pathMode(2), frame("3d 00 02"));
assert.deepEqual(cmd.repeatRanges(), frame("3c"));
assert.deepEqual(parse(frame("1a b5f60d00 b6f60d00")), {code:26, ranges:[[915.125,915.126]]});
assert.deepEqual(cmd.tuning(), frame("2b"));
assert.deepEqual(cmd.setTuning(1.125, 9), frame("15 65040000 28230000"));
assert.deepEqual(parse(frame("17 65040000 28230000")), {code:23, rx:1.125, airtime:9});
assert.deepEqual(cmd.clock(), frame("05"));
assert.deepEqual(parse(frame("09 78563412")), {code:9, time});
assert.deepEqual(cmd.time(time), frame("06 78563412"));
assert.deepEqual(cmd.pin(123456), frame("25 40e20100"));
assert.deepEqual(cmd.variables(), frame("28"));
assert.deepEqual(cmd.setVariable("gps","1"), frame("29 6770733a31"));
assert.throws(() => cmd.setVariable("gps","1,other:2"));
assert.throws(() => cmd.setVariable("gps","é".repeat(88)));
assert.deepEqual(parse(Buffer.from("\x15gps:1,mode:a:b")).variables, new Map([["gps","1"],["mode","a:b"]]));
assert.equal(parse(frame("15")).variables.size, 0);
assert.deepEqual(cmd.scope(), frame("40"));
assert.deepEqual(cmd.setScope("", ""), frame("3f"));
const scope = frame("1c 6162" + "00".repeat(29) + key.slice(0,32));
assert.deepEqual(parse(scope), {code:28, name:"ab", key:key.slice(0,32)});
assert.deepEqual(parse(frame("1c")), {code:28, name:"", key:""});
scope[0] = 63;
assert.deepEqual(cmd.setScope("ab",key.slice(0,32)), scope);
assert.throws(() => cmd.setScope("x".repeat(31),key.slice(0,32)));
assert.throws(() => cmd.setScope("abc",""));
assert.deepEqual(cmd.sessionScope(""), frame("36 00"));
assert.deepEqual(cmd.sessionScope(null), frame("36 01"));
assert.deepEqual(cmd.sessionScope(key.slice(0,32)), frame("36 00 " + key.slice(0,32)));
assert.throws(() => cmd.sessionScope("00".repeat(16)));
assert.deepEqual(cmd.reboot(), frame("13 7265626f6f74"));
assert.deepEqual(cmd.factoryReset(), frame("33 7265736574"));
assert.deepEqual(parse(frame("0c 100e")), {code:12, mv:3600});
assert.deepEqual(parse(frame("0c 100e 64000000 00040000")), {code:12, mv:3600, used:100, total:1024});
for (let i = 0; i < 3; i++) assert.deepEqual(cmd.stats(i), frame("38 0" + i));
assert.deepEqual(parse(frame("18 00 100e 78563412 0102 03")), {code:24, type:0, mv:3600, uptime:time, errors:513, queue:3});
assert.deepEqual(parse(frame("18 01 83ff a0 f3 01000000 02000000")), {
  code:24, type:1, noise:-125, rssi:-96, snr:-3.25, txAir:1, rxAir:2
});
assert.deepEqual(parse(frame("18 02 01000000 02000000 03000000 04000000 05000000 06000000 07000000")), {
  code:24, type:2, received:1, sent:2, txFlood:3, txDirect:4, rxFlood:5, rxDirect:6, errors:7
});
assert.deepEqual(cmd.telemetry(), frame("27 00 00 00"));
assert.deepEqual(parse(frame("8b 00 000102030405 00 74 0187 01 67 ffec 02 88 002710 ffd8f0 000064 03 ee 11")), {
  code:139, prefix, readings:[["Voltage · 0","3.91 V"],["Temperature · 1","-2 °C"],["GPS · 2","1, -1, 1 m"],["Raw LPP","03ee11"]]
});
for (const bad of ["09","0c","0d","16 00000000 82 01","17 01","18 00","18 01","18 02","19","1a 00","1c 01","8b"]) {
  assert.throws(() => parse(frame(bad)), /length/);
}
console.log("Companion protocol tests passed");
