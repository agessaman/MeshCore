"use strict";

const assert = require("node:assert/strict");
const {createHash} = require("node:crypto");
const {parse, cmd, hashtag} = require("../webui/companion/protocol.js");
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
console.log("Companion protocol tests passed");
