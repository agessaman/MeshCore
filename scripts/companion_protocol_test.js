"use strict";

const assert = require("node:assert/strict");
const {createHash} = require("node:crypto");
const {parse, cmd, hashtag, contactPath, matchRx, remoteStatus, neighbors, acl} = require("../webui/companion/protocol.js");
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

// Companion MyMesh.cpp:820-839, 2050-2057 and the repeater and sensor control handlers.
assert.deepEqual(cmd.discover(4,time), frame("37 80 04 78563412"));
assert.deepEqual(cmd.discover(16,time,true), frame("37 81 10 78563412"));
assert.deepEqual(cmd.discover(20,0xff332211,false,time), frame("37 80 14 112233ff 78563412"));
const nearby = parse(frame("8e f5 a1 00 92 07 78563412 " + key));
assert.deepEqual(nearby, {code:142, snrIn:-2.75, rssi:-95, path:0, type:2, snrOut:1.75, tag:time, key});
const short = parse(frame("8e 0b 81 40 94 e1 112233ff 0001020304050607"));
assert.deepEqual(short, {code:142, snrIn:2.75, rssi:-127, path:64, type:4, snrOut:-7.75,
  tag:0xff332211, key:key.slice(0,16)});
for (const invalid of ["8e","8e f5 a1 00 80 04 78563412","8e f5 a1 00 82 07 78563412 " + key,
  "8e f5 a1 00 92 07 78563412 " + key.slice(2), "8e f5 a1 00 92 07 78563412 " + key + "ff"]) {
  assert.deepEqual(parse(frame(invalid)), {code:142});
}
assert.deepEqual(cmd.addNearby(nearby,"Ridge"),frame("09 " + key + " 02 00 00 " + "00".repeat(64)
  + "5269646765" + "00".repeat(39)));
assert.throws(() => cmd.addNearby(short,"Sensor"));
assert.throws(() => cmd.addNearby(nearby,"é".repeat(16)));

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
// MyMesh::handleCmdFrame and onContactResponse, including legacy and guest login.
assert.deepEqual(cmd.login(key,"pass"), frame("1a " + key + " 70617373"));
assert.deepEqual(cmd.login(key,""), frame("1a " + key));
assert.throws(() => cmd.login(key,"é".repeat(8)));
assert.deepEqual(cmd.logout(key), frame("1d " + key));
assert.deepEqual(parse(frame("85 01 " + prefix + " 78563412 03 02")), {code:133,prefix,admin:true,time,permissions:3,level:2});
assert.deepEqual(parse(frame("85 00 " + prefix)), {code:133,prefix,admin:false});
assert.equal(parse(frame("85 02 " + prefix + " 78563412 00 01")).admin,false);
assert.deepEqual(parse(frame("86 00 " + prefix)), {code:134,prefix,data:frame("")});
assert.deepEqual(cmd.status(key),frame("1b " + key));
assert.deepEqual(cmd.remoteTelemetry(key),frame("27 00 00 00 " + key));
assert.deepEqual(cmd.cli(prefix,time,"az|get tx"),frame("02 01 00 78563412 " + prefix + " 617a7c676574207478"));
assert.deepEqual(parse(frame("10 f3 0000 " + prefix + " ff 01 78563412 617a7c3e203137")),
  {code:16,snr:-3.25,id:prefix,path:255,type:1,time,sender:null,body:"az|> 17"});
assert.throws(() => cmd.cli(prefix,time,"a".repeat(161)));

// RepeaterStats and ServerStats have a shared 48-byte prefix and different tails.
const common = "100e 0201 83ff a0ff 01000000 02000000 03000000 78563412 04000000 05000000 06000000 07000000 0800 f3ff 0900 0a00";
const repeater = parse(frame("87 00 " + prefix + common + " 0b000000 0c000000"));
assert.equal(repeater.prefix,prefix);
const base = {mv:3600,queue:258,noise:-125,rssi:-96,received:1,sent:2,txAir:3,uptime:time,txFlood:4,
  txDirect:5,rxFlood:6,rxDirect:7,errors:8,snr:-3.25,directDups:9,floodDups:10};
assert.deepEqual(remoteStatus(repeater.data,false),{...base,rxAir:11,rxErrors:12});
assert.deepEqual(remoteStatus(frame(common + " 0b00 0c00"),true),{...base,posted:11,pushes:12});
assert.deepEqual(remoteStatus(frame(common),false),base);
assert.throws(() => remoteStatus(frame("01")));

// simple_repeater/MyMesh.cpp::handleRequest, six-byte prefixes and little-endian offsets.
const random = frame("11223344");
assert.deepEqual(cmd.neighbors(key,258,random),frame("32 " + key + " 06 00 0a 0201 00 06 11223344"));
assert.deepEqual(cmd.acl(key,random),frame("32 " + key + " 05 0000 11223344"));
const binary = parse(frame("8c 00 78563412 0500 0100 " + prefix + " 01010000 f3"));
assert.equal(binary.tag,time);
assert.deepEqual(neighbors(binary.data),{total:5,rows:[{prefix,age:257,snr:-3.25}]});
assert.deepEqual(neighbors(frame("00000000")),{total:0,rows:[]});
assert.deepEqual(acl(parse(frame("8c 00 78563412 " + prefix + " 83")).data),[{prefix,permissions:131}]);
assert.deepEqual(acl(frame(prefix + " 83 000000000000")),[{prefix,permissions:131}]);
assert.deepEqual(neighbors(Uint8Array.from([...binary.data,0,0,0,0,0])),{total:5,rows:[{prefix,age:257,snr:-3.25}]});
assert.throws(() => neighbors(binary.data.slice(0,-1)));
for (const bad of ["06","85 00","86","87 00","8c 00"]) assert.throws(() => parse(frame(bad)),/length/);

// logRxRaw sends an outer SNR/RSSI, then a radio packet with optional transport codes.
const payload = "0000" + "00".repeat(16);
for (const [path,hashes] of [["02 12 34",["12","34"]],["42 1234 abcd",["1234","abcd"]],["82 123456 abcdef",["123456","abcdef"]]]) {
  const {rx} = parse(frame("88 f5 a1 14 11223344 " + path + " 42 " + payload));
  const message = {path:parseInt(path,16),snr:-2.75,body:"River: Hi",id:0};
  const slot = {tag:"42ff"};
  assert.deepEqual(matchRx([rx],message,null,slot),{hashes,rssi:-95});
  assert.equal(matchRx([rx,rx],message,null,slot),undefined);
  assert.equal(matchRx([rx],message,null,{tag:"43"}),undefined);
  assert.equal(matchRx([rx],{...message,snr:null},null,slot),undefined);
  assert.equal(matchRx([rx],{...message,body:"x".repeat(12)},null,slot),undefined);
}
const dm = parse(frame("88 04 a2 09 01 ff 63 00 " + payload)).rx;
assert.deepEqual(matchRx([dm],{snr:1,path:1,id:prefix,body:"Hi"},{key:"63"}),{hashes:["ff"],rssi:-94});
for (const bad of ["88","88 00 00 15 82 ff","88 04 a1 15 c1 01020304 42","88 04 a1 16 01 ff 42"]) {
  assert.equal(parse(frame(bad + payload)).rx,undefined);
}
console.log("Companion protocol tests passed");
