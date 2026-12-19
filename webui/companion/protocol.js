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
    name: value => bytes(8, text(value, 31)),
    position: (lat, lon) => bytes(14, word(Math.round(lat * 1e6)), word(Math.round(lon * 1e6))),
    radio: (freq, bw, sf, cr, repeat) => bytes(11, word(Math.round(freq * 1000)), word(Math.round(bw * 1000)), sf, cr, Number(repeat)),
    power: dbm => bytes(12, dbm),
    manual: flags => bytes(38, flags),
    battery: () => bytes(20),
    time: seconds => bytes(6, word(seconds)),
    lookup: key => bytes(30, unhex(key, 32)),
    reset: key => bytes(13, unhex(key, 32)),
    remove: key => bytes(15, unhex(key, 32)),
    share: key => bytes(16, unhex(key, 32)),
    add: contact => bytes(9, contact.raw.slice(1))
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
      case 13: return {code, version: b[1], repeat: !!b[80]};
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
      case 6: return {code, flood:!!b[1], ack:u32(2), timeout:u32(6)};
      case 0x82: return {code, ack:u32(1), trip:u32(5)};
      case 12: return {code, mv:view.getUint16(1,true), used:u32(3), total:u32(7)};
      default: return {code};
    }
  }

  return {cmd, parse, hashtag};
})();
if (typeof module !== "undefined") module.exports = Companion;
