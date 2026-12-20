"use strict";

const assert = require("node:assert/strict");
const {createHash, createHmac, createCipheriv} = require("node:crypto");
const {publicChannelKey, byteLength, channelAccess, telemetryAccess, parse, cmd, hashtag, contactPath, packetHash, ReceptionTracker, remoteStatus, neighbors, acl, ownerInfo,
  aesDecrypt, hmac, cipherLength, repeatWindow, recordRepeat} = require("../webui/companion/protocol.js");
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

// Companion MyMesh.cpp:199-223, 1359-1379. Preserve everything outside
// the edit (even unused path bytes), except the optional lastmod.
const original = raw.slice();
original[34] = 0xfe;
const existing = parse(original);
const change = cmd.contact(existing,{name:"Café",type:4,favorite:true});
assert.deepEqual(change,frame("09 " + key + " 04 ff 42 12345678" + "00".repeat(60)
  + " 436166c3a9" + "00".repeat(27) + " 78563412 e0cad402 f09cb6f8"));
assert.deepEqual(existing.raw,original);
const resetPath = cmd.contact(existing,{reset:true});
assert.equal(resetPath[35],255);
assert.deepEqual(resetPath.slice(36),original.slice(36,144));
assert.equal(cmd.contact(parse(raw),{favorite:false})[34],0);
const manual = cmd.contact({key},{name:"é".repeat(15)+"!",type:3,favorite:true});
assert.deepEqual(manual,frame("09 " + key + " 03 01 ff " + "00".repeat(64) + "c3a9".repeat(15) + "21" + "00".repeat(13)));
for (const invalid of ["",key+"ab",key.slice(2),"zz".repeat(32),"00".repeat(32)]) {
  assert.throws(() => cmd.contact({key:invalid},{name:"A",type:1}));
}
for (const name of [""," ","a\0b","😀".repeat(8)]) assert.throws(() => cmd.contact(existing,{name}));
for (const type of [0,5,1.5]) assert.throws(() => cmd.contact(existing,{type}));

// Repeater MyMesh.cpp:231-246, 506-509. Direct return paths reverse
// whole hashes. Both replies arrive as tagged binary pushes.
assert.deepEqual(cmd.owner(key),frame("32 " + key + " 07"));
assert.deepEqual(cmd.anonOwner({key}),frame("39 " + key + " 02 00"));
assert.deepEqual(cmd.anonOwner(existing),frame("39 " + key + " 02 42 5678 1234"));
assert.deepEqual(cmd.anonOwner({...existing,path:0x82}),frame("39 " + key + " 02 82 780000 123456"));
assert.deepEqual(cmd.anonOwner({...existing,path:0x40}),frame("39 " + key + " 02 00"));
for (const path of [255,0xc0,0x96]) assert.throws(() => cmd.anonOwner({...existing,path}));
assert.throws(() => cmd.anonOwner(short));
const anon = parse(frame("8c 00 78563412 0000ffff 52c3ad640a410a42" + "00".repeat(16)));
assert.equal(anon.tag,time);
assert.deepEqual(ownerInfo(anon.data,true),{name:"Ríd",owner:"A\nB",firmware:undefined});
assert.deepEqual(ownerInfo(frame("312e300a52696467650a0000")),{firmware:"1.0",name:"Ridge",owner:""});
assert.deepEqual(ownerInfo(frame("76320a540a416c6578")),{firmware:"v2",name:"T",owner:"Alex"});
for (const invalid of ["","01020304","010203040a41","01020304ff0a41","010203044100420a43"]) {
  assert.throws(() => ownerInfo(frame(invalid),true));
}
assert.throws(() => ownerInfo(frame("76320a54")));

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
assert.deepEqual(cmd.localCli("set name Río"), frame("42 736574206e616d652052c3ad6f"));
assert.deepEqual(parse(frame("1d 78787c3e2052c3ad6f")), {code:29, body:"xx|> Río"});
assert.equal(parse(frame("1d")).body,"");
assert.equal(cmd.localCli("a".repeat(175)).length,176);
for (const invalid of ["x","x\0y","get name\nreboot","é".repeat(88)]) assert.throws(() => cmd.localCli(invalid));
assert.deepEqual(cmd.query(), frame("16 03"));
assert.deepEqual(cmd.start(), frame("01 00000000000000 576562"));
assert.equal(hashtag("#test"), "9cd8fcf22a47333b591d96a2b848b73f");
assert.equal(publicChannelKey,Buffer.from("izOH6cXN6mrJ5e26oRXNcg==","base64").toString("hex"));
assert.equal(channelAccess({name:"#ridge",secret:publicChannelKey}),"Public");
assert.equal(channelAccess({name:"Public",secret:"ab".repeat(16)}),"Shared key");
assert.equal(channelAccess({name:"#ridge",secret:"ab".repeat(16)}),"Shared key");
assert.equal(channelAccess({name:"#ridge",secret:hashtag("#ridge")}),"Hashtag");
assert.equal(byteLength("#" + "é".repeat(15)),31);
for (const invalid of ["#", "# ", "ridge", "#" + "é".repeat(16)]) assert.throws(() => hashtag(invalid));
assert.deepEqual(telemetryAccess(0,14),[false,false,false]);
assert.deepEqual(telemetryAccess(0b101000,14),[false,false,false]);
assert.deepEqual(telemetryAccess(0b010101,12),[false,false,false]);
assert.deepEqual(telemetryAccess(0b010101,6),[true,true,false]);
assert.deepEqual(telemetryAccess(0b100110,0),[true,false,true]);
assert.deepEqual(telemetryAccess(0b111111,14),[false,false,false]);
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
assert.deepEqual(contactPath({path:0}), []);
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
  assert.deepEqual(rx.hashes,hashes);
  assert.equal(rx.packetHash,"5703C48712406D4F");
  assert.equal(rx.snr,-2.75);
  assert.equal(rx.rssi,-95);
}
// Python golden values for Packet.cpp:41-49. The MCU stores a two-byte
// path_len, despite sending only one byte over the air.
// hashlib.sha256(bytes([t]) + (struct.pack("<H", path) if t == 9 else b"")
//                + payload).digest()[:8].hex().upper()
const trace = frame("78563412 01020304 00 abcd");
assert.equal(packetHash(9,trace,0),"6D43D090F502A264");
assert.equal(packetHash(9,trace,1),"460760BD2B3D63D1");
assert.equal(packetHash(9,trace,2),"D92901B41B38CD80");
assert.equal(packetHash(2,frame("63001234"+"ff".repeat(160))),"6DA211739AB734F1");
const dm = parse(frame("88 04 a2 09 01 ff 63 00 " + payload)).rx;
assert.equal(dm.packetHash,"910C8D9B95C8E8B7");
for (const bad of ["88","88 00 00 15 82 ff","88 04 a1 15 c1 01020304 42","88 04 a1 56 01 ff 42","88 04 a1 0d 01 ff 42"]) {
  assert.equal(parse(frame(bad + payload)).rx,undefined);
}
// FIPS 197 Appendix C.1, RFC 4231 case 1.
assert.deepEqual(aesDecrypt(secret,frame("69c4e0d86a7b0430d8cdb78070b4c55a")),frame("00112233445566778899aabbccddeeff"));
assert.deepEqual(hmac(new Uint8Array(20).fill(11),Buffer.from("Hi There")),
  frame("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));

// Reference for BaseChatMesh::sendGroupMessage and Utils::encryptThenMAC.
// Encrypt only the final partial block with zero padding, without PKCS padding.
function groupPacket(body, type = 0, lastPad = 0) {
  const plain = Buffer.concat([frame("78563412"),Buffer.from([type]),Buffer.from("Lake: " + body)]);
  const expected = Buffer.concat([plain,Buffer.alloc((16-plain.length%16)%16,lastPad)]);
  const aes = createCipheriv("aes-128-ecb",secret,null).setAutoPadding(false);
  const encrypted = Buffer.concat([aes.update(expected),aes.final()]);
  const mac = createHmac("sha256",Buffer.concat([secret,Buffer.alloc(16)])).update(encrypted).digest();
  assert.deepEqual(aesDecrypt(secret,encrypted),Uint8Array.from(expected));
  assert.deepEqual(hmac(secret,encrypted),Uint8Array.from(mac));
  return Uint8Array.from(Buffer.concat([frame("88 f5 a1 15 42 1234 abcd be"),mac.subarray(0,2),encrypted]));
}

const body = "Check in, café ☕";
const golden = frame("88 f5 a1 15 42 1234 abcd be d2f5 03182bc73f724432c9b475983c7e4c04 cc9c157450b801b570fe7f7f0518cee2");
assert.deepEqual(groupPacket(body),golden);
const sent = {id:1,fromName:"Lake",time,body,channel:channel.tag,sentAt:1234,receptions:[]};
const self = {key:"63".repeat(32)};
const listen = (data, m = sent, delay = 753) =>
  recordRepeat([m],parse(data).rx,self,[null,channel],m.sentAt + delay);
for (const change of [{time:time+1},{fromName:"Lake "},{body:body+"!"},{channel:"be00"}]) {
  assert.equal(listen(golden,{...sent,...change}),undefined);
}
for (const i of [9,10,11,12,43]) {
  const bad = golden.slice();
  bad[i] ^= 1;
  assert.equal(listen(bad),undefined);
}
assert.equal(listen(groupPacket(body,1)),undefined);
assert.equal(listen(groupPacket(body,0,1)),undefined);
assert.equal(listen(golden,sent,-1),undefined);
assert.equal(listen(golden,sent,repeatWindow),undefined);
assert.deepEqual(sent.receptions,[]);
assert.equal(listen(golden),sent);
assert.equal(sent.packetHash,"AFFD4A30C2FC78E2");
assert.deepEqual(sent.receptions,[{path:"1234.abcd",hop:"abcd",direct:false,snr:-2.75,rssi:-95,at:1987}]);
const another = golden.slice();
another[1] = 21;
assert.equal(listen(another),undefined);
another[5] ^= 1;
assert.equal(listen(another,sent,repeatWindow-1),sent);
assert.equal(sent.receptions.length,2);
const scoped = Uint8Array.of(136,0,0,20,1,2,3,4,129,1,2,3,...golden.slice(9));
assert.equal(listen(scoped),sent);
assert.equal(sent.receptions.at(-1).hop,"010203");
for (const n of [5,6,44,45,46,53,117,149]) {
  const m = {...sent,body:"x".repeat(n),packetHash:undefined,receptions:[]};
  assert.equal(listen(groupPacket(m.body),m),m);
}
assert.equal(cipherLength({...sent,body:"x".repeat(150)}),176);
assert.throws(() => parse(groupPacket("x".repeat(150))),/length/);
const zero = Uint8Array.of(136,0,0,21,0,...golden.slice(9));
assert.equal(parse(zero).rx.packetHash,sent.packetHash);
assert.equal(listen(zero),undefined);

// A repeated TXT_MSG is inferred from the two address bytes and block count.
// Do not confuse the incoming direction, same-size concurrent sends or ACKs.
const direct = {id:prefix,body:"é".repeat(5),sentAt:1000,flood:true,receptions:[]};
const echo = frame("88 04 a2 09 01 ff 00 63 " + payload);
const sameSize = {...direct,body:"hello",receptions:[]};
assert.equal(recordRepeat([direct,sameSize],parse(echo).rx,self,[],1900),undefined);
assert.equal(listen(frame("88 04 a2 09 01 ff 63 00 " + payload),direct),undefined);
assert.equal(listen(echo,{...direct,body:"é".repeat(6)}),undefined);
assert.equal(listen(echo,direct),direct);
assert.equal(direct.packetHash,"B16693F5E5D6530B");
assert.equal(listen(echo,direct),undefined);
echo[5] = 1;
const anotherSend = {...sameSize,body:"Hi",receptions:[]};
assert.equal(recordRepeat([sameSize,anotherSend,direct],parse(echo).rx,self,[],1900),direct);
echo[9] = 1;
assert.equal(listen(echo,direct),undefined);
assert.equal(recordRepeat([direct,sameSize],parse(echo).rx,self,[],1900),sameSize);
assert.equal(direct.receptions.length,2);
assert.equal(sameSize.receptions.length,1);

// A routed DM carries only the remaining suffix, including a final zero-hop leg.
const routed = {id:prefix,body:"Hi",sentAt:1000,flood:false,outPath:["1234","5678"],receptions:[]};
assert.equal(listen(echo,routed),undefined);
for (const path of ["42 12345678","41 1234","01 ab"]) {
  assert.equal(listen(frame("88 04 a2 0a " + path + " 00 63 " + payload),routed),undefined);
}
assert.equal(listen(frame("88 04 a2 0a 41 5678 00 63 " + payload),routed),routed);
const lastLeg = frame("88 04 a2 0b 11223344 40 00 63 " + payload);
assert.equal(listen(lastLeg,routed),routed);
assert.equal(listen(lastLeg,routed),undefined);
assert.deepEqual(routed.receptions.map(r => r.hop),["1234","5678"]);
assert.equal(listen(lastLeg,{...routed,outPath:[],receptions:[]}),undefined);
assert.equal(routed.packetHash,direct.packetHash);

// A valid MAC alone is insufficient. The channel frame includes "sender: text".
const slots = [null,channel];
const groupMessage = {id:1,time,body:"Lake: " + body,snr:-2.75,path:66,type:0};
const dmMessage = {id:prefix,time,body:"Hi",path:1,snr:1,type:0};
function receive(message, packets, delay = 10, channels = slots) {
  const tracker = new ReceptionTracker();
  tracker.synced();
  for (const packet of packets) tracker.log(packet,channels,1000);
  tracker.waiting(1000 + delay);
  const result = {...message};
  tracker.match(result,self,channels,1100 + delay);
  return result;
}
const initial = parse(golden).rx;
assert.equal(initial.packetHash,"AFFD4A30C2FC78E2");
for (const change of [{time:time+1},{body:"Lark: "+body},{body:"Lake: "+body+"!"},{id:0}]) {
  assert.equal(receive({...groupMessage,...change},[initial]).packetHash,undefined);
}
for (const i of [9,10,11,12,43]) {
  const corrupt = golden.slice();
  corrupt[i] ^= 1;
  assert.equal(receive(groupMessage,[parse(corrupt).rx]).packetHash,undefined);
}
assert.equal(receive(groupMessage,[initial],0,[null,{...channel,secret:"00".repeat(16)}]).packetHash,undefined);
assert.equal(receive(groupMessage,[parse(groupPacket(body,4)).rx]).packetHash,undefined);
assert.equal(receive({...groupMessage,snr:null},[initial]).packetHash,initial.packetHash);

// Before the queue drains, after a notification and after the message has
// been saved. Duplicate paths, unrelated traffic and old logs don't count.
const tracker = new ReceptionTracker();
const offline = {...groupMessage};
tracker.match(offline,self,slots,0);
assert(offline.offline);
tracker.synced();
tracker.log(initial,slots,100);
tracker.log(parse(zero).rx,slots,132);
tracker.waiting(150);
tracker.log(parse(scoped).rx,slots,200);
const incoming = {...groupMessage};
tracker.match(incoming,self,slots,220);
assert.equal(incoming.packetHash,initial.packetHash);
assert.equal(tracker.log(parse(another).rx,slots,333),incoming);
assert.equal(tracker.log(initial,slots,350),undefined);
assert.equal(tracker.log(parse(groupPacket("else")).rx,slots,351),undefined);
assert.deepEqual(incoming.receptions.map(r => [r.path,r.at]),
  [["1234.abcd",100],["",132],["010203",200],["1334.abcd",333]]);
assert(!incoming.receptions.some(r => "payload" in r));
assert.equal(tracker.log({...initial,hashes:["11"]},slots,100+repeatWindow),undefined);
assert.equal(offline.packetHash,undefined);
const late = {...groupMessage};
tracker.waiting(40000);
tracker.match(late,self,slots,40001);
assert.equal(tracker.log(initial,slots,40002),late);
for (let i = 0; i < 10; i++) {
  const copy = golden.slice();
  copy[5] = i;
  tracker.log(parse(copy).rx,slots,40003+i);
  listen(copy);
}
assert.equal(late.receptions.length,8);
assert.equal(sent.receptions.length,8);

// Match an incoming DM only to a unique candidate hash preceding its
// waiting push. Other routes may have any SNR, path length or width.
const otherRoute = parse(frame("88 09 97 08 12340000 42 0123 4567 63 00 " + payload)).rx;
const otherDM = parse(frame("88 04 a2 09 01 ff 63 00 0100 " + "00".repeat(16))).rx;
const linked = receive(dmMessage,[otherRoute,dm,dm]);
assert.equal(linked.packetHash,dm.packetHash);
assert.deepEqual(linked.receptions.map(r => r.path),["0123.4567","ff"]);
for (const change of [{path:2},{path:255},{snr:2},{id:"ab"},{body:"é".repeat(6)}]) {
  assert.equal(receive({...dmMessage,...change},[dm]).packetHash,undefined);
}
assert.equal(receive(dmMessage,[{...dm,address:"6400"}]).packetHash,undefined);
assert.equal(receive(dmMessage,[dm,otherDM]).packetHash,undefined);
assert.equal(receive(dmMessage,[dm],5000).packetHash,undefined);
assert.equal(receive({...dmMessage,sender:"01020304",body:"12345678"},[dm]).packetHash,undefined);
const finalLeg = parse(frame("88 04 a2 0b 11223344 40 63 00 " + payload)).rx;
assert.equal(receive({...dmMessage,path:255},[finalLeg]).packetHash,dm.packetHash);
assert.equal(receive({...dmMessage,path:255},[{...finalLeg,hashes:["ab"]}]).packetHash,undefined);
const burst = new ReceptionTracker();
burst.synced();
burst.waiting(100);
burst.log(dm,slots,100);
burst.waiting(100);
burst.log(otherDM,slots,100);
burst.waiting(100);
const empty = {...dmMessage}, one = {...dmMessage}, two = {...dmMessage};
burst.match(empty,self,slots,101);
burst.match(one,self,slots,102);
burst.match(two,self,slots,103);
assert.equal(empty.packetHash,undefined);
assert.equal(one.packetHash,dm.packetHash);
assert.equal(two.packetHash,otherDM.packetHash);
assert.equal(burst.log(otherRoute,slots,200),one);
assert.equal(burst.log(otherRoute,slots,201),undefined);
assert.equal(burst.log(finalLeg,slots,202),one);
assert.deepEqual(one.receptions.map(r => r.direct),[false,false,true]);
// A CLI or data notification also ends the preceding DM candidate interval.
const skipped = new ReceptionTracker();
skipped.synced();
skipped.log(dm,slots,10);
skipped.waiting(11);
skipped.waiting(12);
skipped.match({code:27},self,slots,15);
const lost = {...dmMessage};
skipped.match(lost,self,slots,16);
assert.equal(lost.packetHash,undefined);
console.log("Companion protocol tests passed");
