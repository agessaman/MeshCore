"use strict";

const Companion = (() => {
  const encoder = new TextEncoder();
  const decoder = new TextDecoder();
  const bytes = (...parts) => Uint8Array.from(parts.flatMap(p => typeof p === "number" ? [p] : [...p]));
  const word = n => bytes(n, n >>> 8, n >>> 16, n >>> 24);
  const hex = data => Array.from(data, b => b.toString(16).padStart(2, "0")).join("");

  function unhex(value, size) {
    if (value.length !== size * 2 || !/^[0-9a-f]+$/i.test(value)) {
      throw Error("Enter " + size * 2 + " hexadecimal characters.");
    }
    return Uint8Array.from(value.match(/../g), pair => parseInt(pair, 16));
  }

  function text(value, limit) {
    const data = encoder.encode(value);
    if (!value.trim() || value.includes("\0")) throw Error("Enter nonempty text.");
    if (data.length > limit) throw Error("Text exceeds " + limit + " UTF-8 bytes.");
    return data;
  }

  const hashtag = name => hash(text(name, 31));

  // Plain HTTP lacks SubtleCrypto. A channel name or key fits in one SHA-256 block.
  function hash(input) {
    const block = new DataView(new ArrayBuffer(64));
    new Uint8Array(block.buffer).set(input);
    block.setUint8(input.length, 128);
    block.setUint32(60, input.length * 8);
    const k = [
      0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
      0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
      0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
      0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
      0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
      0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
      0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
      0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
    ];
    const initial = [0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19];
    let [a,b,c,d,e,f,g,h] = initial;
    const rotate = (x, n) => (x >>> n) | (x << (32 - n));
    const w = new Uint32Array(64);
    for (let i = 0; i < 64; i++) {
      if (i < 16) w[i] = block.getUint32(i * 4);
      else {
        const x = w[i-15], y = w[i-2];
        w[i] = w[i-16] + (rotate(x,7) ^ rotate(x,18) ^ (x >>> 3))
          + w[i-7] + (rotate(y,17) ^ rotate(y,19) ^ (y >>> 10));
      }
      const first = h + (rotate(e,6) ^ rotate(e,11) ^ rotate(e,25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
      const second = (rotate(a,2) ^ rotate(a,13) ^ rotate(a,22)) + ((a & b) ^ (a & c) ^ (b & c));
      [a,b,c,d,e,f,g,h] = [(first + second) | 0,a,b,c,(d + first) | 0,e,f,g];
    }
    [a,b,c,d].forEach((v, i) => block.setUint32(i * 4, v + initial[i]));
    return hex(new Uint8Array(block.buffer, 0, 16));
  }

  function pathHashes(path, data) {
    const width = 1 + (path >> 6), size = (path & 63) * width;
    if (width > 3 || size > data.length || size > 64) throw Error("Invalid companion frame length.");
    const hashes = [];
    for (let i = 0; i < size; i += width) hashes.push(hex(data.slice(i,i+width)));
    return hashes;
  }

  function scopeKey(key) {
    const value = unhex(key, 16);
    if (!value.some(Boolean)) throw Error("A scope key cannot be all zeros.");
    return value;
  }

  // Cayenne LPP records use big-endian measurements and have no length field.
  function telemetry(data) {
    const formats = {
      0:[1,"Input"], 1:[1,"Output"], 2:[-2,"Analog in",100], 3:[-2,"Analog out",100],
      100:[4,"Sensor"], 101:[2,"Light",1,"lx"], 102:[1,"Presence"], 103:[-2,"Temperature",10,"°C"],
      104:[1,"Humidity",2,"%"], 113:[-2,"Acceleration",1000,"g",3], 115:[2,"Pressure",10,"hPa"],
      116:[2,"Voltage",100,"V"], 117:[2,"Current",1000,"A"], 118:[4,"Frequency",1,"Hz"],
      120:[1,"Level",1,"%"], 121:[-2,"Altitude",1,"m"], 125:[2,"Concentration",1,"ppm"],
      128:[2,"Power",1,"W"], 130:[4,"Distance",1000,"m"], 131:[4,"Energy",1000,"kWh"],
      132:[2,"Direction",1,"°"], 133:[4,"Unix time"], 134:[-2,"Rotation",100,"°/s",3],
      135:[1,"RGB",1,"",3], 136:[-3,"GPS",10000,"",3], 142:[1,"Switch"]
    };
    const readings = [];
    for (let i = 0; i < data.length;) {
      const channel = data[i], type = data[i+1];
      const [width, name, scale = 1, unit = "", count = 1] = formats[type] || [];
      const size = Math.abs(width);
      if (!width || i + 2 + size * count > data.length) {
        readings.push(["Raw LPP", hex(data.slice(i))]);
        break;
      }
      i += 2;
      const values = [];
      for (let n = 0; n < count; n++) {
        let value = width < 0 && data[i] >= 128 ? -1 : 0;
        for (let j = 0; j < size; j++) value = value * 256 + data[i++];
        values.push(type === 136 && n === 2 ? value / 100 + " m" : value / scale);
      }
      readings.push([name + " · " + channel, (values.join(", ") + " " + unit).trim()]);
    }
    return readings;
  }

  const optionalByte = value => value === undefined ? [] : [Number(value)];
  const nonce = () => crypto.getRandomValues(new Uint8Array(4));

  const cmd = {
    query: () => bytes(22, 3),
    start: () => bytes(1, new Uint8Array(7), encoder.encode("Web")),
    contacts: () => bytes(4),
    next: () => bytes(10),
    channel: index => bytes(31, index),
    setChannel(index, name, secret) {
      const field = new Uint8Array(32);
      field.set(text(name, 31));
      const key = unhex(secret, 16);
      if (!key.some(Boolean)) throw Error("A channel secret cannot be all zeros.");
      return bytes(32, index, field, key);
    },
    clearChannel: index => bytes(32, index, new Uint8Array(48)),
    direct: (prefix, time, body) => bytes(2, 0, 0, word(time), unhex(prefix, 6), text(body, 160)),
    group: (index, time, body, sender) => bytes(3, 0, index, word(time), text(body, 158 - encoder.encode(sender).length)),
    advert: flood => bytes(7, Number(flood)),
    discover: (filter, tag, prefixOnly = false, since) =>
      bytes(55, prefixOnly ? 0x81 : 0x80, filter, word(tag), since === undefined ? [] : word(since)),
    name: value => bytes(8, text(value, 31)),
    position: (lat, lon) => bytes(14, word(Math.round(lat * 1e6)), word(Math.round(lon * 1e6))),
    radio: (freq, bw, sf, cr, repeat) => bytes(11, word(Math.round(freq * 1000)), word(Math.round(bw * 1000)), sf, cr, optionalByte(repeat)),
    power: dbm => bytes(12, dbm),
    other: (manual, telemetry, policy, multi) => bytes(38, manual, optionalByte(telemetry), optionalByte(policy), optionalByte(multi)),
    tuning: () => bytes(43),
    setTuning: (rx, airtime) => bytes(21, word(Math.round(rx * 1000)), word(Math.round(airtime * 1000))),
    autoAdd: () => bytes(59),
    setAutoAdd: (flags, limit) => bytes(58, flags, optionalByte(limit)),
    repeatRanges: () => bytes(60),
    pathMode: mode => bytes(61, 0, mode),
    clock: () => bytes(5),
    stats: type => bytes(56, type),
    telemetry: () => bytes(39, 0, 0, 0),
    login: (key, password) => bytes(26, unhex(key,32), password === "" ? [] : text(password,15)),
    logout: key => bytes(29, unhex(key,32)),
    status: key => bytes(27, unhex(key,32)),
    remoteTelemetry: key => bytes(39, 0, 0, 0, unhex(key,32)),
    neighbors: (key, offset = 0, random = nonce()) =>
      bytes(50, unhex(key,32), 6, 0, 10, offset, offset >> 8, 0, 6, random),
    acl: (key, random = nonce()) => bytes(50, unhex(key,32), 5, 0, 0, random),
    cli: (prefix, time, command) => bytes(2, 1, 0, word(time), unhex(prefix,6), text(command,160)),
    pin: value => bytes(37, word(value)),
    variables: () => bytes(40),
    setVariable(name, value) {
      if (/[:,]/.test(name) || value.includes(",")) throw Error("Invalid variable format.");
      return bytes(41, text(name + ":" + value, 175));
    },
    advertPath: key => bytes(42, 0, unhex(key, 32)),
    scope: () => bytes(64),
    setScope(name, key) {
      if (!name && !key) return bytes(63);
      const field = new Uint8Array(31);
      field.set(text(name, 30));
      return bytes(63, field, scopeKey(key));
    },
    sessionScope: key => key === null ? bytes(54, 1) : bytes(54, 0, key ? scopeKey(key) : []),
    reboot: () => bytes(19, encoder.encode("reboot")),
    factoryReset: () => bytes(51, encoder.encode("reset")),
    battery: () => bytes(20),
    time: seconds => bytes(6, word(seconds)),
    lookup: key => bytes(30, unhex(key, 32)),
    reset: key => bytes(13, unhex(key, 32)),
    remove: key => bytes(15, unhex(key, 32)),
    share: key => bytes(16, unhex(key, 32)),
    add: contact => bytes(9, contact.raw.slice(1)),
    addNearby({key,type}, name) {
      const data = new Uint8Array(144);
      data.set(bytes(9, unhex(key,32), type));
      // Direct path, no flags, no advert or GPS fix. The radio sets lastmod.
      data.set(text(name,31),100);
      return data;
    },
    flags(contact, mask, value) {
      // Leave lastmod to the radio clock so incremental sync sees the change.
      const data = bytes(9, contact.raw.slice(1, 144));
      data[34] = (contact.flags & ~mask) | (value & mask);
      return data;
    }
  };

  function parse(data) {
    const b = new Uint8Array(data);
    const view = new DataView(b.buffer);
    const u32 = i => view.getUint32(i, true);
    const string = (i, end) => decoder.decode(b.subarray(i, end)).split("\0")[0];
    const code = b[0];
    function need(size) {
      if (b.length < size || b.length > 176) throw Error("Invalid companion frame length.");
    }
    need(1);
    switch (code) {
      case 1: return {code, error: b[1]};
      case 13: {
        need(2);
        const version = b[1], info = {code, version};
        if (version >= 3 && b.length >= 80) Object.assign(info, {
          maxContacts:b[2]*2, maxChannels:b[3], pin:u32(4), build:string(8,20), model:string(20,60), firmware:string(60,80)
        });
        if (version >= 9 && b.length >= 81) info.repeat = !!b[80];
        if (version >= 10 && b[81] < 3) info.pathMode = b[81];
        return info;
      }
      case 5:
        need(58);
        return {code, type:b[1], power:view.getInt8(2), maxPower:b[3], key:hex(b.slice(4,36)),
          lat:view.getInt32(36,true)/1e6, lon:view.getInt32(40,true)/1e6, multi:b[44], policy:b[45],
          telemetry:b[46], manual:b[47], freq:u32(48)/1000, bw:u32(52)/1000, sf:b[56], cr:b[57], name:string(58)};
      case 0x80: case 0x81: case 0x8f:
        need(33);
        return {code, key:hex(b.slice(1,33))};
      case 3: case 0x8a:
        need(148);
        return {code, key:hex(b.slice(1,33)), type:b[33], flags:b[34], path:b[35], name:string(100,132),
          advert:u32(132), lat:view.getInt32(136,true)/1e6, lon:view.getInt32(140,true)/1e6, modified:u32(144), raw:b};
      case 18:
        need(50);
        return {code, index:b[1], name:string(2,34), secret:hex(b.slice(34,50)), tag:hash(b.slice(34,50))};
      case 7: case 8: case 16: case 17: {
        const direct = code === 7 || code === 16;
        const start = code >= 16 ? 4 : 1;
        const offset = start + (direct ? 6 : 1);
        need(offset + 6);
        const type = b[offset+1];
        const signed = direct && type === 2;
        if (signed) need(offset + 10);
        return {code, snr:start === 4 ? view.getInt8(1)/4 : null,
          id:direct ? hex(b.slice(start,offset)) : b[start], path:b[offset], type, time:u32(offset+2),
          sender:signed ? hex(b.slice(offset+6,offset+10)) : null, body:string(offset + (signed ? 10 : 6))};
      }
      case 6: need(10); return {code, flood:!!b[1], ack:u32(2), timeout:u32(6)};
      case 0x82: return {code, ack:u32(1), trip:u32(5)};
      case 9: need(5); return {code, time:u32(1)};
      case 12:
        need(3);
        return {code, mv:view.getUint16(1,true), ...(b.length >= 11 ? {used:u32(3), total:u32(7)} : {})};
      case 21: {
        const variables = new Map();
        for (const pair of string(1).split(",")) {
          const i = pair.indexOf(":");
          if (i > 0) variables.set(pair.slice(0,i), pair.slice(i+1));
        }
        return {code, variables};
      }
      case 22: {
        need(6);
        return {code, time:u32(1), path:b[5], hashes:pathHashes(b[5], b.subarray(6))};
      }
      case 23: need(9); return {code, rx:u32(1)/1000, airtime:u32(5)/1000};
      case 24:
        need(2);
        if (b[1] === 0) {
          need(11);
          return {code, type:0, mv:view.getUint16(2,true), uptime:u32(4), errors:view.getUint16(8,true), queue:b[10]};
        }
        if (b[1] === 1) {
          need(14);
          return {code, type:1, noise:view.getInt16(2,true), rssi:view.getInt8(4), snr:view.getInt8(5)/4,
            txAir:u32(6), rxAir:u32(10)};
        }
        if (b[1] === 2) {
          need(30);
          return {code, type:2, received:u32(2), sent:u32(6), txFlood:u32(10), txDirect:u32(14),
            rxFlood:u32(18), rxDirect:u32(22), errors:u32(26)};
        }
        return {code, type:b[1]};
      case 25: need(2); return {code, flags:b[1], limit:b[2]};
      case 26: {
        const ranges = [];
        for (let i = 1; i < b.length; i += 8) {
          need(i + 8);
          ranges.push([u32(i)/1000, u32(i+4)/1000]);
        }
        return {code, ranges};
      }
      case 28:
        if (b.length === 1) return {code, name:"", key:""};
        need(48);
        return {code, name:string(1,32), key:hex(b.slice(32,48))};
      case 0x85:
        need(8);
        return {code, prefix:hex(b.slice(2,8)), admin:!!(b[1] & 1),
          ...(b.length >= 12 ? {time:u32(8), permissions:b[12], level:b[13]} : {})};
      case 0x86: case 0x87:
        need(8);
        return {code, prefix:hex(b.slice(2,8)), data:b.slice(8)};
      case 0x88:
        return {code, rx:rxPath(b)};
      case 0x8c:
        need(6);
        return {code, tag:u32(2), data:b.slice(6)};
      case 0x8e: {
        // Control pushes include unrelated traffic. Ignore malformed discovery payloads.
        if ((b[4] & 0xf0) !== 0x90 || (b.length !== 18 && b.length !== 42)) return {code};
        return {code, snrIn:view.getInt8(1)/4, rssi:view.getInt8(2), path:b[3],
          type:b[4] & 15, snrOut:view.getInt8(5)/4, tag:u32(6), key:hex(b.slice(10))};
      }
      case 0x8b:
        need(8);
        return {code, prefix:hex(b.slice(2,8)), readings:telemetry(b.slice(8))};
      default: return {code};
    }
  }

  function contactPath(contact) {
    if (contact.path >= 192 || (contact.path & 63) * (1 + (contact.path >> 6)) > 64) return [];
    return pathHashes(contact.path, contact.raw.subarray(36,100));
  }

  // Raw radio logs include unrelated and malformed packets. Keep only flood text metadata.
  function rxPath(b) {
    const header = b[3], group = header >> 2 === 5;
    if ((header & 3) > 1 || (!group && header >> 2 !== 2)) return;
    const i = header & 1 ? 4 : 8;
    const path = b[i], size = (path & 63) * (1 + (path >> 6));
    const start = i + 1 + size, length = b.length - start - (group ? 3 : 4);
    if (path >= 192 || !size || size > 64 || length < 16 || length % 16) return;
    const signed = n => n < 128 ? n : n - 256;
    return {path, hashes:pathHashes(path,b.subarray(i+1)), group, length,
      address:hex(b.slice(start,start+(group ? 1 : 2))), snr:signed(b[1])/4, rssi:signed(b[2])};
  }

  function matchRx(candidates, message, self, channel) {
    if (!message.path || message.path === 255 || message.snr == null) return;
    const group = typeof message.id === "number";
    const address = group ? channel?.tag.slice(0,2) : self.key.slice(0,2) + message.id.slice(0,2);
    const size = encoder.encode(message.body).length + (message.sender ? 9 : 5);
    const matches = candidates.filter(rx => rx.group === group && rx.address === address &&
      rx.path === message.path && rx.snr === message.snr && rx.length === Math.ceil(size/16)*16);
    if (matches.length === 1) return {hashes:matches[0].hashes, rssi:matches[0].rssi};
  }

  function remoteStatus(data, room) {
    const view = new DataView(data.buffer,data.byteOffset,data.length);
    const u16 = i => view.getUint16(i,true), i16 = i => view.getInt16(i,true), u32 = i => view.getUint32(i,true);
    if (data.length < 44) throw Error("Incomplete status response.");
    const stats = {mv:u16(0), queue:u16(2), noise:i16(4), rssi:i16(6), received:u32(8), sent:u32(12),
      txAir:u32(16), uptime:u32(20), txFlood:u32(24), txDirect:u32(28), rxFlood:u32(32), rxDirect:u32(36),
      errors:u16(40), snr:i16(42)/4};
    if (data.length >= 48) Object.assign(stats,{directDups:u16(44), floodDups:u16(46)});
    if (data.length >= 52) {
      if (room) Object.assign(stats,{posted:u16(48), pushes:u16(50)});
      else stats.rxAir = u32(48);
    }
    if (!room && data.length >= 56) stats.rxErrors = u32(52);
    return stats;
  }

  function neighbors(data) {
    const view = new DataView(data.buffer,data.byteOffset,data.length);
    if (data.length < 4) throw Error("Incomplete neighbors response.");
    const total = view.getUint16(0,true), count = view.getUint16(2,true), rows = [];
    // replies arrive AES-block padded, so ignore bytes past the counted entries
    if (count > total || data.length < 4 + count*11) throw Error("Invalid neighbor count.");
    for (let i = 4; i < 4 + count*11; i += 11) {
      rows.push({prefix:hex(data.slice(i,i+6)), age:view.getUint32(i+6,true), snr:view.getInt8(i+10)/4});
    }
    return {total, rows};
  }

  function acl(data) {
    const rows = [];
    // drop AES block padding: partial or all-zero trailing entries
    for (let i = 0; i + 7 <= data.length; i += 7) {
      if (data.subarray(i,i+7).some(b => b)) rows.push({prefix:hex(data.slice(i,i+6)), permissions:data[i+6]});
    }
    return rows;
  }
  return {cmd, parse, hashtag, contactPath, matchRx, remoteStatus, neighbors, acl};
})();
if (typeof module !== "undefined") module.exports = Companion;
