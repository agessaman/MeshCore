"use strict";

function openMessages(name) {
  return new Promise((resolve, reject) => {
    const open = indexedDB.open(name, 1);
    open.onupgradeneeded = () => open.result.createObjectStore("messages", {keyPath:"seq"});
    open.onerror = open.onblocked = reject;
    open.onsuccess = () => {
      const db = open.result;
      const close = () => db.close();
      db.onversionchange = close;
      const run = change => new Promise((done, fail) => {
        const tx = db.transaction("messages", "readwrite");
        const request = change(tx.objectStore("messages"));
        // A successful request can still be rolled back before commit.
        tx.oncomplete = () => done(request?.result);
        tx.onabort = fail;
      });
      resolve({close, run});
    };
  });
}

class MessageHistory {
  constructor(key, unavailable) {
    this.key = key;
    this.unavailable = unavailable;
    this.chats = new Map();
    this.order = new Set();
    this.seq = 0;
  }

  async load(open = openMessages) {
    try {
      this.store = await open("MeshCore-" + this.key);
      for (const message of await this.store.run(s => s.getAll())) {
        if (message.status === "Sending…") message.status = "Send uncertain";
        // Old sent records measured delay from send time and only kept the
        // forwarding hop separately for display. Keep the v1 store readable.
        if (message.repeats) {
          message.receptions = message.repeats.slice(0,8).map(({delay,...row}) => ({
            ...row, direct:message.flood === false, at:message.sentAt + delay
          }));
          delete message.repeats;
        }
        this.insert(message);
      }
    } catch {
      this.fallback();
    }
  }

  fallback() {
    this.store?.close();
    this.store = null;
    this.unavailable();
  }

  write(change) {
    return this.store?.run(change).catch(() => this.fallback());
  }

  chat(id) {
    if (!this.chats.has(id)) this.chats.set(id, {messages:[], unread:0, draft:""});
    return this.chats.get(id);
  }

  insert(message) {
    this.seq = message.seq;
    this.order.add(message);
    const thread = this.chat(message.id);
    if (message.label) thread.label = message.label;
    if (message.archived) thread.archived = true;
    thread.messages.push(message);
    if (message.unread) thread.unread++;
  }

  append(message, visible) {
    const {id, time, sender, body} = message;
    const {messages} = this.chat(id);
    if (!message.mine && messages.some(m => !m.mine && (message.packetHash && m.packetHash
      ? message.packetHash === m.packetHash
      : m.time === time && m.sender === sender && m.body === body))) return;
    message.seq = this.seq + 1;
    message.unread = !message.mine && !visible;
    this.insert(message);

    // Use arrival order because sender clocks can disagree.
    let oldest;
    if (messages.length > 500) oldest = messages[0];
    else if (this.order.size > 5000) oldest = this.order.values().next().value;
    if (oldest) {
      this.order.delete(oldest);
      const thread = this.chat(oldest.id);
      thread.messages.shift();
      if (oldest.unread) thread.unread--;
      if (!thread.messages.length && !thread.draft) this.chats.delete(oldest.id);
    }
    return this.write(s => {
      s.put(message);
      if (oldest) s.delete(oldest.seq);
    });
  }

  markRead(thread) {
    if (!thread.unread) return;
    const changed = thread.messages.filter(m => m.unread);
    for (const m of changed) m.unread = false;
    thread.unread = 0;
    return this.write(s => changed.forEach(m => s.put(m)));
  }

  save(message) {
    if (this.order.has(message)) return this.write(s => s.put(message));
  }

  status(message, status) {
    message.status = status;
    return this.save(message);
  }

  // Keep a readable identity even when a contact disappears or a slot is
  // reused. Label every row so normal history eviction cannot erase it.
  labelThread(id, label) {
    const thread = this.chats.get(id);
    if (!thread) return;
    thread.label = label;
    for (const message of thread.messages) message.label = label;
    return this.write(s => thread.messages.forEach(m => s.put(m)));
  }

  archiveChannel(index, label) {
    const thread = this.chats.get(index);
    if (!thread) return;
    this.chats.delete(index);
    if (!thread.messages.length && !thread.draft) return;
    // Slot numbers and contact prefixes never use this namespace. Drafts
    // stay in memory, just as they do for active chats.
    let id = "archive-" + index + "-" + this.seq;
    while (this.chats.has(id)) id += "-";
    this.chats.set(id, thread);
    thread.archived = true;
    thread.unread = 0;
    for (const message of thread.messages) {
      Object.assign(message, {id, archived:true, unread:false});
    }
    return this.labelThread(id, label);
  }

  forget(id) {
    const thread = this.chats.get(id);
    if (!thread) return;
    this.chats.delete(id);
    for (const m of thread.messages) this.order.delete(m);
    return this.write(s => thread.messages.forEach(m => s.delete(m.seq)));
  }

  clear() {
    for (const [id, thread] of this.chats) {
      if (thread.archived || !thread.draft) this.chats.delete(id);
      else {
        thread.messages = [];
        thread.unread = 0;
      }
    }
    this.order.clear();
    return this.write(s => s.clear());
  }
}

if (typeof module !== "undefined") module.exports = MessageHistory;
