"use strict";

(() => {
  const {cmd, parse} = Companion;
  const $ = id => document.getElementById(id);
  const main = document.querySelector("main");
  const now = () => Math.floor(Date.now() / 1000);
  const stamp = time => new Date(time * 1000).toLocaleString([], {month:"short", day:"numeric", hour:"numeric", minute:"2-digit"});
  const contacts = new Map(), discovered = new Map(), pending = new Map();
  let slots = [], self, archive, device, firmware, active, editing, link, reconnect, delay = 1, generation = 0;

  function element(tag, text, style = "") {
    const el = document.createElement(tag);
    el.textContent = text;
    el.className = style;
    return el;
  }

  function notice(message = "", error = false) {
    $("notice").textContent = message;
    $("notice").classList.toggle("error", error);
  }

  async function run(button, action) {
    if (button.disabled) return;
    button.disabled = true;
    notice();
    try {
      await action();
    } catch (error) {
      notice(error.message, true);
    } finally {
      button.disabled = false;
    }
  }

  function action(label, fn, style) {
    const button = element("button", label, style);
    button.onclick = () => run(button, fn);
    return button;
  }

  function submit(id, fn) {
    $(id).onsubmit = event => {
      event.preventDefault();
      run($(id).querySelector("button"), fn);
    };
  }

  const apiErrors = {
    bad_password:"Incorrect web password.",
    password_unavailable:"Web login is disabled. Check the radio’s USB console.",
    ws_unavailable:"The radio’s WebSocket listener is unavailable.",
    sessions_full:"All sessions are in use. Log out on another device and try again.",
    tickets_full:"Too many connection attempts. Wait 30 seconds and try again."
  };

  async function api(endpoint, body) {
    const controller = new AbortController();
    const timer = setTimeout(() => controller.abort(), 10000);
    try {
      const response = await fetch("/api/" + endpoint, {
        method:endpoint === "session" ? "GET" : "POST", body, signal:controller.signal, cache:"no-store"
      });
      const result = await response.json();
      if (!response.ok || !result.ok) {
        const message = result.retry_s ? "Too many attempts. Try again in " + result.retry_s + " seconds."
          : apiErrors[result.error] || "Session unavailable. Log in again.";
        throw Object.assign(Error(message), {status:response.status});
      }
      return result;
    } finally {
      clearTimeout(timer);
    }
  }

  // Responses have no request ID. A timeout invalidates the entire connection.
  class Link {
    constructor(socket) {
      this.socket = socket;
      this.tail = Promise.resolve();
      socket.onmessage = event => {
        if (link !== this) return;
        try {
          const frame = parse(event.data);
          if (frame.code >= 128) this.push(frame);
          else if (this.receive) this.receive(frame);
        } catch (error) {
          this.fail(error);
        }
      };
    }

    fail(error) {
      this.abort?.(error);
      this.socket.close();
    }

    request(data, ...expected) {
      const next = this.tail.then(() => new Promise((resolve, reject) => {
        if (link !== this || this.socket.readyState !== WebSocket.OPEN) {
          reject(Error("Radio disconnected."));
          return;
        }
        const rows = [];
        let timer;
        const reset = () => {
          clearTimeout(timer);
          timer = setTimeout(() => this.fail(Error("Radio timed out.")), 10000);
        };
        const finish = (error, value) => {
          clearTimeout(timer);
          this.receive = this.abort = null;
          if (error) reject(error);
          else resolve(value);
        };
        this.abort = finish;
        this.receive = frame => {
          if (frame.code === 1 || frame.code === 15) {
            const reason = ["", "Unsupported command", "Entry not found", "Radio queue or storage full",
              "Radio busy", "Storage error", "Invalid setting or earlier device time"][frame.error];
            finish(Object.assign(Error(reason || "Command rejected."), {radio:frame.error}));
          } else if (data[0] === 4 && (frame.code === 2 || frame.code === 3)) {
            if (frame.code === 3) rows.push(frame);
            reset();
          } else if (expected.length ? expected.includes(frame.code) : frame.code === 0) {
            finish(null, data[0] === 4 ? rows : frame);
          }
        };
        reset();
        this.socket.send(data);
      }));
      this.tail = next.catch(() => {});
      return next;
    }

    push(frame) {
      if (frame.code === 0x83) {
        this.drain();
      } else if (frame.code === 0x82) {
        const entry = pending.get(frame.ack);
        if (entry) {
          archive.status(entry, "Confirmed");
          pending.delete(frame.ack);
          renderChat(true);
        }
      } else if (frame.code === 0x90) {
        notice("Contact storage full. Remove a contact to make space.", true);
      } else if ([0x80,0x81,0x8a,0x8f].includes(frame.code)) {
        if (frame.code === 0x8a) discovered.set(frame.key, frame);
        this.refreshContact(frame.key).catch(error => notice(error.message, true));
      }
    }

    async refreshContact(key) {
      try {
        const contact = await this.request(cmd.lookup(key), 3);
        contacts.set(key, contact);
        discovered.delete(key);
      } catch (error) {
        if (error.radio !== 2) throw error;
        contacts.delete(key);
      }
      if (this.ready) {
        renderContacts();
        renderChat(true);
      }
    }

    async drain() {
      if (this.draining) this.waiting = true;
      if (this.draining || !this.ready) return;
      this.draining = true;
      try {
        for (;;) {
          this.waiting = false;
          const message = await this.request(cmd.next(), 7, 8, 10, 16, 17, 27);
          if (message.code === 10 && !this.waiting) break;
          if (message.body !== undefined) await append(message);
        }
      } catch (error) {
        this.fail(error);
      } finally {
        this.draining = false;
      }
    }

    async restoreHistory(key) {
      const same = archive?.key === key;
      if (same && !archive.store) return;
      const next = new MessageHistory(key, () => {
        if (archive === next) $("volatile").hidden = false;
      });
      // Another tab may have received or cleared messages while disconnected.
      await next.load();
      if (link !== this) return next.store?.close();
      if (same) {
        if (!next.store) return archive.fallback();
        for (const [id, thread] of archive.chats) {
          if (thread.draft) next.chat(id).draft = thread.draft;
        }
      } else {
        discovered.clear();
        active = undefined;
        slots = [];
        $("body").value = $("filter").value = "";
      }
      archive?.store?.close();
      archive = next;
      $("volatile").hidden = !!archive.store;
    }

    async initialize() {
      device = await this.request(cmd.query(), 13);
      self = await this.request(cmd.start(), 5);
      await this.restoreHistory(self.key);
      $("status").textContent = "Loading contacts and channels…";
      const rows = await this.request(cmd.contacts(), 4);
      contacts.clear();
      for (const row of rows) {
        contacts.set(row.key, row);
        discovered.delete(row.key);
      }
      const channels = [];
      for (let i = 0; i < 256; i++) {
        try {
          const slot = await this.request(cmd.channel(i), 18);
          channels.push(slot);
        } catch (error) {
          if (error.radio === 2) break;
          throw error;
        }
      }
      for (const [id, thread] of archive.chats) {
        if (typeof id === "number" && (thread.messages[0]?.channel ?? slots[id]?.tag) !== channels[id]?.tag) {
          forgetChannel(id);
        }
      }
      slots = channels;
      await stats();
      fillSettings();
      renderLists();
      this.ready = true;
      delay = 1;
      notice();
      $("status").textContent = "Connected";
      document.querySelector("nav").hidden = false;
      show("chats");
      this.drain();
    }
  }

  function request(...args) {
    if (!link) throw Error("Wait for the radio to reconnect.");
    return link.request(...args);
  }

  function offline() {
    document.querySelector("nav").hidden = true;
    main.querySelectorAll("section").forEach(section => section.hidden = true);
    $("editor").hidden = true;
    $("secret").value = "";
    $("retry").hidden = true;
  }

  function showError(message) {
    offline();
    $("status").textContent = message;
    $("retry").hidden = false;
  }

  function retry(code) {
    if (code === 4001) return showError("Another client is connected.");
    offline();
    $("status").textContent = "Disconnected. Retrying in " + delay + " s…";
    reconnect = setTimeout(connect, delay * 1000);
    delay = Math.min(60, delay * 2);
  }

  function upgradeFailed(retried) {
    if (!retried) connect(true);
    else showError("Could not open a WebSocket to the radio.");
  }

  async function connect(retried = false, resume = false) {
    const attempt = ++generation;
    $("login").hidden = true;
    main.hidden = false;
    offline();
    $("status").textContent = "Connecting…";
    try {
      const session = await api("session");
      if (attempt !== generation) return;
      $("node").textContent = session.node;
      firmware = session.fw;
      const {ticket} = await api("ws-ticket");
      if (attempt !== generation) return;
      const url = "ws://" + location.hostname + ":" + session.ws_port + session.ws_path + "?t=" + encodeURIComponent(ticket);
      let socket;
      try {
        socket = new WebSocket(url, "meshcore-companion-v1");
      } catch {
        return upgradeFailed(retried);
      }
      socket.binaryType = "arraybuffer";
      const current = link = new Link(socket);
      const timer = setTimeout(() => socket.close(), 12000);
      let opened = false;
      socket.onopen = () => {
        opened = true;
        clearTimeout(timer);
        current.initialize().catch(error => current.fail(error));
      };
      socket.onclose = event => {
        clearTimeout(timer);
        current.abort?.(Error("Radio disconnected."));
        if (attempt !== generation) return;
        pending.clear();
        link = null;
        if (opened || event.code === 4001) retry(event.code);
        else upgradeFailed(retried);
      };
    } catch (error) {
      if (attempt !== generation) return;
      if (error.status === 401) {
        if (!resume) return location.reload();
        main.hidden = true;
        $("login").hidden = false;
      } else if (error.status || retried) showError(error.message);
      else retry();
    }
  }

  submit("login", async () => {
    if (location.protocol !== "http:") {
      $("loginError").textContent = "Open the radio over HTTP on a trusted network.";
      return;
    }
    $("loginError").textContent = "";
    try {
      await api("login", new URLSearchParams({password:$("password").value}));
      $("password").value = "";
      connect();
    } catch (error) {
      $("loginError").textContent = error.message;
      $("password").focus();
    }
  });
  $("retry").onclick = () => connect();
  $("logout").onclick = () => run($("logout"), async () => {
    generation++;
    clearTimeout(reconnect);
    offline();
    link?.socket.close();
    link = null;
    $("status").textContent = "Logging out…";
    try {
      await api("logout");
      location.reload();
    } catch {
      $("status").textContent = "Could not end session. Try logging out again.";
    }
  });

  function show(id) {
    for (const section of main.querySelectorAll("section")) section.hidden = section.id !== id;
    for (const button of main.querySelectorAll("nav button")) {
      if (button.dataset.view === id) button.setAttribute("aria-current", "page");
      else button.removeAttribute("aria-current");
    }
    if (id === "chats") renderChat();
  }
  for (const button of main.querySelectorAll("nav button")) {
    button.onclick = () => {
      notice();
      show(button.dataset.view);
    };
  }

  const prefix = contact => contact.key.slice(0,12);
  const channelUsed = slot => slot.name || !/^0+$/.test(slot.secret);
  function targets() {
    const entries = new Map();
    for (const slot of slots.filter(channelUsed)) entries.set(slot.index, slot.name || "Channel " + slot.index);
    for (const contact of contacts.values()) entries.set(prefix(contact), contact.name || prefix(contact));
    return entries;
  }

  function append(message) {
    if (typeof message.id === "number") message.channel = slots[message.id]?.tag;
    const opened = active === message.id && !$("chats").hidden;
    const saved = archive.append(message, opened && !document.hidden);
    if (opened) renderChat(true);
    else renderThreads();
    return saved;
  }

  function renderThreads() {
    const entries = targets();
    let total = 0;
    for (const [id, thread] of archive.chats) {
      total += thread.unread;
      if (!entries.has(id) && thread.messages.length) entries.set(id, "Unknown " + id);
    }
    $("unread").textContent = total || "";
    const filter = $("filter").value.trim().toLowerCase();
    const list = $("threads");
    const focused = document.activeElement.chatId;
    list.replaceChildren();
    for (const [id, name] of entries) {
      if (!name.toLowerCase().includes(filter)) continue;
      const thread = archive.chats.get(id);
      const messages = thread?.messages;
      const item = element("button", "");
      item.chatId = id;
      const caption = element("div", "");
      const kind = typeof id === "number" ? "Channel" : "Direct";
      const preview = messages?.length ? " · " + messages[messages.length-1].body : "";
      caption.append(element("strong", name), element("small", kind + preview));
      item.append(caption);
      if (thread?.unread) item.append(element("span", thread.unread, "count"));
      if (active === id) item.setAttribute("aria-current", "true");
      item.onclick = () => openChat(id);
      list.append(item);
      if (focused === id) item.focus({preventScroll:true});
    }
    if (!list.childElementCount) list.append(element("p", filter ? "No matching chats. Try a shorter name." : "Add a channel or wait for a contact advert."));
  }

  function openChat(id) {
    active = id;
    $("body").value = id === undefined ? "" : archive.chat(id).draft;
    show("chats");
    if (!$("compose").hidden) $("body").focus();
    else if (id === undefined) $("filter").focus();
  }

  function renderChat(scroll = false) {
    const log = $("log");
    const target = targets().get(active);
    const opened = active !== undefined;
    const previous = log.scrollTop;
    const nearEnd = log.scrollHeight - log.clientHeight - previous < 50;
    $("chats").classList.toggle("open", opened);
    $("title").textContent = opened ? target || "Unknown " + active : "Choose a chat";
    $("compose").hidden = !target;
    log.replaceChildren();
    if (opened) {
      const thread = archive.chat(active);
      if (!$("chats").hidden && !document.hidden) archive.markRead(thread);
      for (const message of thread.messages) {
        const body = (message.sender ? message.sender + " · " : "") + message.body;
        const row = element("div", body, message.mine ? "message mine" : "message");
        row.append(element("small", stamp(message.time) + (message.status ? " · " + message.status : "")));
        log.append(row);
      }
      if (!thread.messages.length) log.append(element("p", "No messages yet."));
    } else {
      log.append(element("p", "Select a contact or channel to read and send messages."));
    }
    log.scrollTop = !scroll || nearEnd ? log.scrollHeight : previous;
    renderThreads();
  }

  $("filter").oninput = renderThreads;
  $("back").onclick = () => openChat(undefined);
  $("body").oninput = () => archive.chat(active).draft = $("body").value;
  document.onvisibilitychange = () => {
    if (!document.hidden && !main.hidden && !$("chats").hidden) renderChat();
  };

  submit("compose", async () => {
    const id = active, time = now(), body = $("body").value;
    const group = typeof id === "number";
    const data = group ? cmd.group(id,time,body,self.name) : cmd.direct(id,time,body);
    const message = {id, time, body, mine:true, status:"Sending…"};
    append(message);
    archive.chat(id).draft = $("body").value = "";
    try {
      const response = await request(data, group ? 0 : 6);
      archive.status(message, "Sent");
      if (response.ack) {
        pending.set(response.ack, message);
        setTimeout(() => {
          if (pending.get(response.ack) !== message) return;
          pending.delete(response.ack);
          archive.status(message, "Sent · no confirmation");
          renderChat(true);
        }, Math.max(10000, response.timeout * 2));
      }
    } catch (error) {
      archive.status(message, error.radio ? "Failed" : "Send uncertain");
      throw error;
    } finally {
      renderChat(true);
    }
  });

  function renderContacts() {
    const list = $("people");
    list.replaceChildren();
    const types = ["Unknown", "Chat", "Repeater", "Room", "Sensor"];
    for (const contact of [...discovered.values(), ...contacts.values()]) {
      const key = contact.key;
      const name = contact.name || prefix(contact);
      const count = contact.path & 63;
      const hops = contact.path === 255 ? "Path unknown" : count + (count === 1 ? " hop" : " hops");
      const last = contact.advert ? stamp(contact.advert) : "unknown";
      const row = element("div", "", "entry");
      const buttons = element("div", "", "actions");
      row.append(element("strong", name), element("small", (types[contact.type] || "Unknown") + " · " + prefix(contact)),
        element("small", "Last advert " + last + " · " + hops), buttons);
      if (contacts.has(key)) {
        buttons.append(action("Chat", () => openChat(prefix(contact))),
          action("Reset path", async () => {
            await request(cmd.reset(key));
            contact.path = 255;
            renderContacts();
            notice("Path reset.");
          }),
          action("Share", async () => {
            await request(cmd.share(key));
            notice("Contact shared with nearby nodes.");
          }),
          action("Remove", async () => {
            if (!confirm("Remove " + name + " from this radio?")) return;
            await request(cmd.remove(key));
            contacts.delete(key);
            renderLists();
          }, "danger"));
      } else {
        buttons.append(action("Add contact", async () => {
          await request(cmd.add(contact));
          await link.refreshContact(key);
        }));
      }
      list.append(row);
    }
    if (!list.childElementCount) list.append(element("p", "Waiting for nearby nodes to advertise."));
  }

  function edit(slot) {
    editing = slot;
    $("editor").hidden = false;
    $("slot").textContent = "Channel slot " + slot.index;
    $("channelName").value = slot.name;
    $("secret").value = channelUsed(slot) && !(slot.name.startsWith("#") && Companion.hashtag(slot.name) === slot.secret)
      ? slot.secret : "";
    $("channelName").focus();
  }

  function closeEditor() {
    $("editor").hidden = true;
    $("secret").value = "";
    editing = null;
  }

  function renderChannels() {
    const free = slots.find(slot => !channelUsed(slot));
    $("newChannel").disabled = !free;
    $("newChannel").onclick = () => edit(free);
    const list = $("groups");
    list.replaceChildren();
    if (!free) list.append(element("p", "All channel slots are in use."));
    for (const slot of slots.filter(channelUsed)) {
      const row = element("div", "", "entry");
      const buttons = element("div", "", "actions");
      row.append(element("strong", slot.name || "Unnamed channel"), element("small", "Slot " + slot.index), buttons);
      buttons.append(action("Chat", () => openChat(slot.index)), action("Edit", () => edit(slot)),
        action("Remove", async () => {
          if (!confirm("Remove channel " + slot.name + " from this radio?")) return;
          await changeChannel(slot.index, cmd.clearChannel(slot.index));
        }, "danger"));
      list.append(row);
    }
    if (!list.childElementCount) list.append(element("p", "Add a channel to start a group chat."));
  }

  function forgetChannel(index) {
    archive.forget(index);
    if (active === index) {
      active = undefined;
      $("body").value = "";
    }
  }

  async function changeChannel(index, data) {
    await request(data);
    const slot = await request(cmd.channel(index), 18);
    if (slots[index].secret !== slot.secret) forgetChannel(index);
    slots[index] = slot;
    closeEditor();
    renderLists();
    notice(channelUsed(slot) ? "Channel saved." : "Channel removed.");
  }

  $("cancel").onclick = closeEditor;
  submit("editor", async () => {
    const name = $("channelName").value.trim();
    let secret = $("secret").value.trim();
    if (!secret && name.startsWith("#")) secret = Companion.hashtag(name);
    await changeChannel(editing.index, cmd.setChannel(editing.index, name, secret));
  });

  function renderLists() {
    renderContacts();
    renderChannels();
    renderChat(true);
  }

  async function stats() {
    const data = await request(cmd.battery(), 12);
    $("stats").textContent = "Battery " + (data.mv ? data.mv + " mV" : "unavailable") +
      " · Storage " + data.used + " of " + data.total + " KB · Firmware " + firmware;
  }

  function fillSettings() {
    $("node").textContent = self.name;
    for (const key of ["name","lat","lon","freq","bw","sf","cr","power"]) $(key).value = self[key];
    $("manual").checked = !!(self.manual & 1);
    $("power").max = self.maxPower;
  }

  $("clear").onclick = () => run($("clear"), async () => {
    if (!confirm("Clear all messages for this radio on this browser?")) return;
    pending.clear();
    const saved = archive.clear();
    renderChat();
    await saved;
    if (archive.store) notice("Message history cleared.");
    else notice("Cleared this tab only. Browser storage unavailable.", true);
  });
  $("refresh").onclick = () => run($("refresh"), async () => {
    await stats();
    notice("Stats updated.");
  });
  $("sync").onclick = () => run($("sync"), async () => {
    await request(cmd.time(now()));
    notice("Device time synced.");
  });
  for (const id of ["local","flood"]) {
    $(id).onclick = () => run($(id), async () => {
      await request(cmd.advert(id === "flood"));
      notice("Advert sent.");
    });
  }

  submit("identity", async () => {
    const name = $("name").value.trim();
    const lat = +$("lat").value, lon = +$("lon").value;
    const manual = (self.manual & ~1) | Number($("manual").checked);
    if (name !== self.name) {
      await request(cmd.name(name));
      self.name = $("node").textContent = name;
    }
    if (lat !== self.lat || lon !== self.lon) {
      await request(cmd.position(lat, lon));
      Object.assign(self, {lat, lon});
    }
    if (manual !== self.manual) {
      await request(cmd.manual(manual));
      self.manual = manual;
    }
    notice("Node saved.");
  });

  submit("radio", async () => {
    const freq = +$("freq").value, bw = +$("bw").value, sf = +$("sf").value, cr = +$("cr").value;
    const power = +$("power").value;
    if (freq !== self.freq || bw !== self.bw || sf !== self.sf || cr !== self.cr) {
      await request(cmd.radio(freq,bw,sf,cr,device.repeat));
      Object.assign(self, {freq,bw,sf,cr});
    }
    if (power !== self.power) {
      await request(cmd.power(power));
      self.power = power;
    }
    notice("Radio saved.");
  });

  if (location.protocol === "http:" && performance.getEntriesByType("navigation")[0]?.type === "reload") {
    connect(false, true);
  }
})();
