"use strict";

const assert = require("node:assert/strict");
const MessageHistory = require("../webui/companion/history.js");

// Clone on both sides so a missed write cannot pass through a shared reference.
const databases = new Map();
function open(name) {
  if (!databases.has(name)) databases.set(name, new Map());
  const rows = databases.get(name);
  const store = {
    getAll: () => ({result:structuredClone([...rows.values()])}),
    put: row => rows.set(row.seq, structuredClone(row)),
    delete: seq => rows.delete(seq),
    clear: () => rows.clear()
  };
  return {close() {}, run:async change => change(store)?.result};
}

const first = "01".repeat(32), second = "01".repeat(31) + "02";
const peer = "ab".repeat(6);
async function load(key = first) {
  const history = new MessageHistory(key, assert.fail);
  await history.load(open);
  return history;
}

async function test() {
  let history = await load();
  const direct = {id:peer, time:45, body:"hello", sender:null};
  const pathInfo = {path:66, snr:-2.75, rx:{hashes:["1122","0304"],rssi:-91}, outPath:["7f"]};
  await history.append({...direct,...pathInfo});
  await history.append({...direct, id:0});
  history.chat(peer).draft = "private";
  const other = await load(second);
  assert.equal(other.chats.size, 0);
  await other.append({...direct, body:"other radio"});

  history = await load();
  await history.append({...direct, path:3, snr:4});
  assert.equal(history.chat(peer).draft, "");
  assert.equal(history.chat(peer).unread, 1);
  assert.equal(history.chat(peer).messages.length, 1);
  assert.deepEqual(history.chat(peer).messages[0],{...direct,...pathInfo,seq:1,unread:true});
  assert.equal(history.chat(0).unread, 1);
  await history.markRead(history.chat(peer));
  await history.append({...direct}, true);
  await history.append({...direct, body:"different"}, true);
  await history.append({...direct, sender:"aabbccdd"});
  await history.append({...direct, time:46});
  for (const status of ["Sent", "Confirmed", "Failed", "Sending…"]) {
    const mine = {...direct, mine:true, status:"Sending…"};
    await history.append(mine);
    await history.status(mine, status);
  }
  history = await load();
  const thread = history.chat(peer);
  assert.equal(thread.unread, 2);
  assert.equal(thread.messages.length, 8);
  assert.deepEqual(thread.messages.slice(4).map(m => m.status), ["Sent", "Confirmed", "Failed", "Send uncertain"]);
  const sent = thread.messages[4];
  sent.sentAt = 1000;
  sent.repeats = [{path:"ab.cd",hop:"cd",snr:-0.25,rssi:-87,delay:342}];
  await history.save(sent);
  await history.status(sent,"Confirmed");
  const restored = (await load()).chat(peer).messages[4];
  assert.deepEqual(restored.receptions,[{path:"ab.cd",direct:false,hop:"cd",snr:-0.25,rssi:-87,at:1342}]);
  assert.equal(restored.packetHash,undefined);
  const received = {...direct,id:2,packetHash:"AFFD4A30C2FC78E2",receptions:restored.receptions};
  await history.append(received);
  await history.append({...received,path:3});
  await history.append({...received,packetHash:"5703C48712406D4F"});
  received.receptions.push({path:"12",direct:false,at:1567,snr:3,rssi:-91});
  await history.save(received);
  const saved = (await load()).chat(2);
  assert.equal(saved.unread,2);
  assert.equal(saved.messages.length,2);
  assert.deepEqual(saved.messages[0],received);
  await history.forget(0);
  assert.equal((await load()).chats.has(0), false);
  await history.clear();
  await history.save(sent);
  await history.status(thread.messages.at(-1), "Confirmed");
  assert.equal((await load()).chats.size, 0);
  assert.equal((await load(second)).chat(peer).messages[0].body, "other radio");

  for (let i = 0; i < 501; i++) await history.append({id:0, time:501-i, body:"same"});
  history = await load();
  assert.equal(history.chat(0).messages.length, 500);
  assert.equal(history.chat(0).messages[0].time, 500);
  assert.equal(history.chat(0).unread, 500);
  for (let i = 0; i < 4501; i++) await history.append({id:1 + i % 10, time:i, body:"new"});
  history = await load();
  assert.equal(history.order.size, 5000);
  assert.equal(history.chat(0).messages[0].time, 499);
  assert.equal(history.chat(0).unread, 499);

  const third = "03".repeat(32);
  const channels = await load(third);
  await channels.append({id:0,channel:"old",time:20,body:"Original"});
  channels.chat(0).draft = "do not send to the replacement";
  await channels.archiveChannel(0,"#ridge");
  assert.equal(channels.chats.has(0),false);
  const [archived] = channels.chats.keys();
  assert.equal(channels.chat(archived).draft,"do not send to the replacement");
  assert.equal(channels.chat(archived).unread,0);
  assert.equal(channels.chat(0).draft,"");
  await channels.append({id:0,channel:"new",time:20,body:"Original"});
  await channels.append({...direct});
  await channels.labelThread(peer,"River (removed)");
  const reloaded = await load(third);
  assert.equal(reloaded.chat(archived).archived,true);
  assert.equal(reloaded.chat(archived).label,"#ridge");
  assert.equal(reloaded.chat(archived).draft,"");
  assert.equal(reloaded.chat(archived).messages[0].channel,"old");
  assert.equal(reloaded.chat(archived).messages[0].unread,false);
  assert.equal(reloaded.chat(0).messages[0].channel,"new");
  assert.equal(reloaded.chat(peer).label,"River (removed)");
  reloaded.chat(1).draft = "draft only";
  await reloaded.archiveChannel(1,"Crew");
  assert.equal(reloaded.chats.size,4);
  await reloaded.clear();
  assert.equal(reloaded.chats.size,0);
  assert.equal((await load(third)).chats.size,0);

  let failures = 0;
  const temporary = new MessageHistory("private", () => failures++);
  await temporary.load(() => { throw Error("blocked"); });
  await temporary.append({...direct});
  await temporary.append({...direct});
  assert.equal(temporary.chat(peer).unread, 1);
  assert.equal(failures, 1);
  const full = new MessageHistory("full", () => failures++);
  await full.load(open);
  full.store.run = async () => { throw Error("quota"); };
  await full.append({...direct});
  await full.append({...direct, id:4});
  assert.equal(full.order.size, 2);
  assert.equal(failures, 2);
  console.log("Companion history tests passed");
}

test().catch(error => {
  console.error(error);
  process.exitCode = 1;
});
