"use strict";

(() => {
  const {cmd, parse} = Companion;
  const $ = id => document.getElementById(id);
  const main = document.querySelector("main");
  const now = () => Math.floor(Date.now() / 1000);
  const stamp = time => new Date(time * 1000).toLocaleString([], {month:"short", day:"numeric", hour:"numeric", minute:"2-digit"});
  const contacts = new Map(), discovered = new Map(), pending = new Map();
  let slots = [], self, archive, device, firmware, active, editing, link, reconnect, delay = 1, generation = 0;
  let roomChat = false;

  function element(tag, text, style = "") {
    const el = document.createElement(tag);
    el.textContent = text;
    el.className = style;
    return el;
  }

  const paths = {
    dish:"M4 5a10 10 0 0 0 14 14L4 5Zm6 12-3 5h10M11 12l4-4m-1 0a1 1 0 1 1 2 0 1 1 0 1 1-2 0m1-5a5 5 0 0 1 5 5m-5-8a8 8 0 0 1 8 8",
    chats:"M4 4h13v11H9l-5 4V4Zm16 4h1v13l-5-3h-4",
    people:"M12 8a4 4 0 1 1-8 0 4 4 0 1 1 8 0ZM1 21v-1a7 6 0 0 1 14 0v1m1-17a4 4 0 0 1 0 8m2 3q5 1 5 6",
    hash:"M10 3 6 21M18 3l-4 18M4 9h17M3 15h17",
    settings:"M3 6h4m4 0h10M3 12h11m4 0h3M3 18h6m4 0h8M7 4h4v4H7zm7 6h4v4h-4zm-5 6h4v4H9z",
    logout:"M10 3H4v18h6m-1-9h12m-5-5 5 5-5 5",
    battery:"M2 6h17v12H2zM22 10v4M5 9v6m3-6v6m3-6v6",
    sun:"M17 12a5 5 0 1 1-10 0 5 5 0 1 1 10 0ZM12 1v2m0 18v2M1 12h2m18 0h2M4 4l2 2m12 12 2 2M4 20l2-2M18 6l2-2",
    moon:"M21 14A9 9 0 0 1 10 3a9 9 0 1 0 11 11Z",
    search:"M17 10a7 7 0 1 1-14 0 7 7 0 1 1 14 0Zm-2 5 6 6",
    back:"M20 12H4l7-7m-7 7 7 7", send:"M3 3l18 9-18 9 3-9-3-9Zm3 9h15",
    plus:"M4 12h16M12 4v16", close:"M6 6l12 12M18 6 6 18", clock:"M21 12a9 9 0 1 1-18 0 9 9 0 1 1 18 0ZM12 7v5l3 2",
    refresh:"M21 4v6h-6m6 0A9 9 0 1 0 20 16",
    star:"m12 2 3 6.5 7 1-5 5 1.2 7-6.2-3.4-6.2 3.4 1.2-7-5-5 7-1Z",
    person:"M16 8a4 4 0 1 1-8 0 4 4 0 1 1 8 0ZM4 21a8 6 0 0 1 16 0Z",
    tower:"m8 21 4-12 4 12M9 18h6M8 5q-4 4 0 8M5 2q-7 7 0 14M16 5q4 4 0 8m3-11q7 7 0 14M11 9h2",
    room:"M3 4h18v7H3zM3 14h18v7H3zM7 7.5h1m-1 10h1",
    sensor:"M10 14V5a3 3 0 1 1 6 0v9a5 5 0 1 1-6 0ZM13 17V8M4 5h2m-2 4h2m-2 4h2"
  };
  function icon(name) {
    const svg = document.createElementNS("http://www.w3.org/2000/svg", "svg");
    const path = document.createElementNS(svg.namespaceURI, "path");
    path.setAttribute("d", paths[name]);
    svg.setAttribute("viewBox", "0 0 24 24");
    svg.setAttribute("aria-hidden", "true");
    svg.append(path);
    return svg;
  }
  for (const el of document.querySelectorAll("[data-icon]")) el.prepend(icon(el.dataset.icon));
  function setTheme(theme) {
    document.documentElement.dataset.theme = theme;
    const next = theme === "light" ? "dark" : "light";
    for (const button of document.querySelectorAll(".theme")) {
      button.title = "Switch to " + next + " mode";
      button.setAttribute("aria-label", button.title);
      button.replaceChildren(icon(next === "light" ? "sun" : "moon"));
      if (!button.classList.contains("plain")) button.append(button.title);
      button.onclick = () => {
        setTheme(next);
        try { localStorage.setItem("theme", next); } catch {}
      };
    }
  }
  setTheme(document.documentElement.dataset.theme);

  const dirtyDialogs = new WeakSet();
  let pressedOutside;
  function backdrop(event) {
    const dialog = event.target;
    if (!(dialog instanceof HTMLDialogElement) || !dialog.open) return;
    const rect = dialog.getBoundingClientRect();
    if (event.clientX < rect.left || event.clientX > rect.right ||
        event.clientY < rect.top || event.clientY > rect.bottom) return dialog;
  }
  document.addEventListener("pointerdown", event => pressedOutside = backdrop(event), true);
  document.addEventListener("pointercancel", () => pressedOutside = null, true);
  document.addEventListener("click", event => {
    const dialog = pressedOutside;
    pressedOutside = null;
    if (!dialog || backdrop(event) !== dialog || dirtyDialogs.has(dialog)) return;
    if (dialog.requestClose) dialog.requestClose();
    else dialog.close();
  }, true);
  document.addEventListener("input", event => {
    const dialog = event.target.closest("dialog");
    if (dialog && event.target.form) dirtyDialogs.add(dialog);
  });
  document.addEventListener("cancel", event => {
    if (dirtyDialogs.has(event.target)) event.preventDefault();
  }, true);
  document.addEventListener("close", event => dirtyDialogs.delete(event.target), true);

  function confirmAction(message, label) {
    const dialog = $("confirmTemplate").content.firstElementChild.cloneNode(true);
    dialog.querySelector("h2").textContent = message;
    dialog.querySelector(".danger").textContent = label;
    document.body.append(dialog);
    return new Promise(resolve => {
      dialog.onclose = () => {
        dialog.remove();
        resolve(dialog.returnValue === "yes");
      };
      dialog.showModal();
    });
  }

  function notice(message = "", error = false) {
    $("notice").textContent = message;
    $("notice").classList.toggle("error", error);
  }

  async function run(button, action) {
    if (button.disabled) return;
    const focused = document.activeElement === button;
    button.disabled = true;
    notice();
    try {
      await action();
    } catch (error) {
      notice(error.message, true);
    } finally {
      button.disabled = false;
      if (focused && document.activeElement === document.body) button.focus({preventScroll:true});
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
      run($(id).querySelector("button.primary"), fn);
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
      this.rx = new Companion.ReceptionTracker();
      this.watching = new Set();
      socket.onmessage = event => {
        if (link !== this) return;
        try {
          const frame = parse(event.data);
          if (frame.code === 0x8b && frame.prefix === self?.key.slice(0,12)) this.receive?.(frame);
          else if (frame.code >= 128) this.push(frame);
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
          this.receive = this.abort = this.restart = null;
          if (error) reject(error);
          else resolve(value);
        };
        this.abort = finish;
        this.receive = frame => {
          if (frame.code === 1 || frame.code === 15) {
            const reason = ["", "Unsupported command", "Entry not found", "Radio queue or storage full",
              "Radio busy", "Storage error", "Invalid setting or earlier device time"][frame.error];
            finish(Object.assign(Error(reason || "Command rejected."), {radio:frame.error, disabled:frame.code === 15}));
          } else if (data[0] === 4 && (frame.code === 2 || frame.code === 3)) {
            if (frame.code === 3) rows.push(frame);
            reset();
          } else if (expected.length ? expected.includes(frame.code) : frame.code === 0) {
            finish(null, data[0] === 4 ? rows : frame);
          }
        };
        reset();
        this.socket.send(data);
        // Reboot has no reply and factory reset disables the transport before replying.
        if (data[0] === 19 || data[0] === 51) this.restart = () => {
          finish(null);
          return data[0];
        };
      }));
      this.tail = next.catch(() => {});
      return next;
    }

    track(message) {
      const remaining = message.sentAt + Companion.repeatWindow - Date.now();
      if (message.outPath?.length !== 0 && remaining > 0 && remaining <= Companion.repeatWindow) {
        this.watching.add(message);
        setTimeout(() => {
          if (link === this && this.watching.delete(message)) refreshDelivery(message);
        },remaining);
      }
      if (message.ack && message.status === "Sent") {
        const wait = message.ackUntil - Date.now();
        if (wait <= 0) return archive.status(message,"Sent · no confirmation");
        pending.set(message.ack,message);
        setTimeout(() => {
          if (link !== this || pending.get(message.ack) !== message) return;
          pending.delete(message.ack);
          archive.status(message,"Sent · no confirmation");
          refreshDelivery(message);
        },wait);
      }
    }

    push(frame) {
      if (frame.code === 0x88) {
        if (!frame.rx) return;
        const at = Date.now();
        const message = Companion.recordRepeat(this.watching,frame.rx,self,slots,at) ||
          this.rx.log(frame.rx,slots,at);
        if (message && archive.order.has(message)) {
          archive.save(message);
          refreshPath(message);
        }
      } else if (frame.code === 0x83) {
        this.rx.waiting(Date.now());
        this.drain();
      } else if (frame.code === 0x82) {
        const entry = pending.get(frame.ack);
        if (entry) {
          archive.status(entry, "Confirmed");
          pending.delete(frame.ack);
          refreshDelivery(entry);
        }
      } else if (frame.code === 0x8e) {
        receiveNearby(frame);
      } else if (frame.code === 0x90) {
        notice("Contact storage full. Remove a contact to make space.", true);
      } else if ([0x80,0x81,0x8a,0x8f].includes(frame.code)) {
        if (frame.code === 0x8a) discovered.set(frame.key, frame);
        this.refreshContact(frame.key).catch(error => notice(error.message, true));
      } else this.admin?.receive(frame);
    }

    async lookup(key) {
      try {
        const contact = await this.request(cmd.lookup(key), 3);
        if (contact.key !== key) throw Error("The radio returned a different public key.");
        return contact;
      } catch (error) {
        if (error.radio !== 2) throw error;
      }
    }

    async refreshContact(key) {
      const contact = await this.lookup(key);
      const previous = contacts.get(key);
      // CMD_SEND_ANON_REQ may leave a type-zero scratch entry visible by key.
      if (previous && previous.type !== contact?.type) this.admin?.forget(key);
      if (contact?.type) {
        contacts.set(key, contact);
        discovered.delete(key);
      } else contacts.delete(key);
      if (this.ready) {
        renderContacts();
        renderChat(true);
      }
    }

    rememberSlots() {
      try {
        if (this.promoted.size) sessionStorage.setItem(this.slotStorage, [...this.promoted].join(","));
        else sessionStorage.removeItem(this.slotStorage);
      } catch {}
    }

    async drain() {
      if (this.draining) this.waiting = true;
      if (this.draining || !this.ready) return;
      this.draining = true;
      try {
        for (;;) {
          this.waiting = false;
          const message = await this.request(cmd.next(), 7, 8, 10, 16, 17, 27);
          if (message.code === 10) {
            if (this.waiting) continue;
            this.rx.synced();
            break;
          }
          this.rx.match(message,self,slots,Date.now());
          if (message.body === undefined) continue;
          if (message.type === 1 && typeof message.id === "string") {
            this.admin.receive(message);
            continue;
          }
          const contact = messageContact(message);
          if (contact) {
            if (typeof message.id === "number") message.contactKey = contact.key;
            message.outPath = storedPath(contact);
          }
          await append(message);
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
        $("clearFilter").hidden = true;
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
      // Firmware 13+ can update an anonymous slot in place. GET_CONTACTS
      // skips these slots until a radio restart. Recheck only their keys.
      this.slotStorage = "contactSlots-" + self.key;
      this.promoted = new Set();
      let keys = [];
      try { keys = sessionStorage.getItem(this.slotStorage)?.split(",") || []; } catch {}
      for (const key of keys.slice(0,8)) {
        if (!/^[0-9a-f]{64}$/.test(key) || contacts.has(key)) continue;
        await this.refreshContact(key);
        if (contacts.has(key)) this.promoted.add(key);
      }
      this.rememberSlots();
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
      const at = Date.now();
      for (const message of archive.order) {
        if (message.sentAt) this.track(message);
        else if (message.packetHash && at - message.receptions[0].at < Companion.repeatWindow) {
          this.rx.track(message,message.receptions[0].at);
        }
      }
      this.admin = setupAdmin({link:this, $, element, contacts, resolveHash, stamp, confirmAction});
      await setupSettings({link:this, device, self, firmware, $, element, clearHistory, confirmAction, isCurrent:() => link === this});
      if (link !== this) return;
      $("discover").hidden = device.version < 8;
      renderLists();
      this.ready = true;
      delay = 1;
      notice();
      $("status").textContent = "Connected";
      $("status").classList.add("online");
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
    for (const dialog of document.querySelectorAll("dialog[open]")) dialog.close();
    link?.admin?.close();
    $("status").classList.remove("online");
    $("voltage").hidden = true;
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
        current.admin?.close();
        const restart = current.restart?.();
        if (!restart) current.abort?.(Error("Radio disconnected."));
        if (attempt !== generation) return;
        pending.clear();
        link = null;
        if (restart === 51) showError("Reset requested. Check the USB console before reconnecting.");
        else if (opened || event.code === 4001) retry(event.code);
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
  const managed = contact => contact?.type === 2 || contact?.type === 3;
  function storedPath(contact) {
    const hashes = Companion.contactPath(contact);
    if (hashes.length || (contact.path < 192 && !(contact.path & 63))) return hashes;
  }
  const channelUsed = slot => slot.name || !/^0+$/.test(slot.secret);
  function targets() {
    const entries = new Map();
    for (const slot of slots.filter(channelUsed)) entries.set(slot.index, slot.name || "Channel " + slot.index);
    for (const contact of [...contacts.values()].sort(byFavorite)) entries.set(prefix(contact), contact.name || prefix(contact));
    return entries;
  }

  function append(message) {
    if (typeof message.id === "number") message.channel = slots[message.id]?.tag;
    const opened = active === message.id && !$("chats").hidden && $("admin").hidden;
    const saved = archive.append(message, opened && !document.hidden);
    if (opened) renderChat(true);
    else renderThreads();
    return saved;
  }

  const types = ["Unknown", "Companion", "Repeater", "Room Server", "Sensor"];
  const favorite = contact => !!(contact.flags & 1);
  const byFavorite = (a,b) => Number(favorite(b)) - Number(favorite(a));
  const timeFormat = new Intl.DateTimeFormat([], {hour:"numeric", minute:"2-digit"});
  const dateFormat = new Intl.DateTimeFormat([], {month:"short", day:"numeric", year:"numeric"});
  const timeOnly = time => timeFormat.format(time*1000);
  const day = time => dateFormat.format(time*1000);
  const hops = path => (path & 63) + ((path & 63) === 1 ? " hop" : " hops");
  const route = contact => contact.path === 255 ? "Path unknown" : hops(contact.path);
  function badge(type) {
    const channel = type === "channel";
    const name = channel ? "Channel" : types[type] || types[0];
    const mark = element("span", "", "badge role-" + type);
    mark.title = name;
    mark.append(icon(channel ? "hash" : ["person","person","tower","room","sensor"][type] || "person"),
      element("span", name, "sr"));
    return mark;
  }

  function renderThreads() {
    const entries = targets();
    const byId = new Map([...contacts.values()].map(c => [prefix(c), c]));
    let total = 0;
    for (const [id, thread] of archive.chats) {
      total += thread.unread;
      if (!entries.has(id) && thread.messages.length) entries.set(id, "Unknown " + id);
    }
    $("unread").textContent = total || "";
    const filter = $("filter").value.trim().toLowerCase();
    const today = day(now());
    const list = $("threads");
    const focused = document.activeElement.chatId;
    list.replaceChildren();
    for (const group of [true,false]) {
      const rows = [...entries].filter(([id,name]) => (typeof id === "number") === group && name.toLowerCase().includes(filter));
      if (!rows.length) continue;
      const heading = element("h3", group ? "Channels" : "Contacts");
      heading.append(element("span", rows.length));
      list.append(heading);
      for (const [id,name] of rows) {
        const contact = byId.get(id);
        const type = group ? "channel" : contact?.type || 0;
        const thread = archive.chats.get(id);
        const last = thread?.messages.at(-1);
        const item = element("button", "");
        item.chatId = id;
        const caption = element("span", "", "grow");
        const top = element("span", "", "line");
        const title = element("strong", name);
        top.append(title);
        if (contact && favorite(contact)) {
          const star = icon("star");
          star.classList.add("star");
          top.append(star, element("span", "Favorite", "sr"));
        }
        const preview = last ? (last.mine ? "You · " : "") + last.body :
          contact ? types[type] + " · " + route(contact) : "No messages yet";
        const bottom = element("span", "", "line");
        bottom.append(element("small", preview));
        if (last) {
          const stampText = day(last.time) === today ? timeOnly(last.time) : day(last.time);
          top.append(element("time", stampText));
        }
        if (thread?.unread) bottom.append(element("span", thread.unread, "count"));
        caption.append(top,bottom);
        item.append(badge(type),caption);
        if (active === id) item.setAttribute("aria-current", "true");
        item.onclick = () => openChat(id);
        list.append(item);
        if (focused === id) item.focus({preventScroll:true});
      }
    }
    if (!list.childElementCount) list.append(element("p", filter ? "No matching chats. Try a shorter name." : "Add a channel or wait for a contact advert."));
  }

  function openChat(id) {
    active = id;
    roomChat = false;
    $("body").value = id === undefined ? "" : archive.chat(id).draft;
    show("chats");
    if (!matchMedia("(pointer:coarse)").matches) {
      if (!$("admin").hidden) {
        $("admin").querySelector('form:not([hidden]) input, [aria-pressed="true"]')?.focus();
      } else if (!$("compose").hidden) $("body").focus();
      else if (id === undefined) $("filter").focus();
    }
  }

  function mention(name, style) {
    const button = element("button", name, "inline " + style);
    button.title = "Mention " + name;
    button.setAttribute("aria-label", button.title);
    button.onclick = () => {
      const input = $("body");
      const start = input.selectionStart, end = input.selectionEnd;
      const before = start && !/\s/.test(input.value[start-1]) ? " " : "";
      const after = /[\s.,!?:;)]/.test(input.value[end] || "") ? "" : " ";
      input.setRangeText(before + "@[" + name + "]" + after,start,end,"end");
      input.oninput();
      input.focus();
    };
    return button;
  }

  function messageText(text) {
    const body = element("div","");
    let offset = 0;
    for (const match of text.matchAll(/@\[([^\]\r\n]+)\]/g)) {
      const mine = match[1].toLowerCase() === self.name.toLowerCase();
      body.append(text.slice(offset,match.index),element("span","@" + match[1],mine ? "mention own" : "mention"));
      offset = match.index + match[0].length;
    }
    body.append(text.slice(offset));
    return body;
  }

  function messageContact(message) {
    if (message.contactKey) return contacts.get(message.contactKey);
    const group = typeof message.id === "number";
    const split = message.body.indexOf(": ");
    if (group && split <= 0) return;
    const matches = [...contacts.values()].filter(c => group ? c.name === message.body.slice(0,split) : prefix(c) === message.id);
    if (matches.length === 1) return matches[0];
  }

  function hashNames(hash) {
    const matches = [self,...contacts.values(),...discovered.values()].filter(c => c.key.startsWith(hash));
    const names = matches.map(c => c.name || prefix(c));
    return names.length > 1 ? "Ambiguous · " + names.join(" / ") : names[0];
  }

  function resolveHash(hash) {
    const name = hashNames(hash);
    return name ? name + " · " + hash : hash;
  }

  function pathList(hashes) {
    if (!hashes.length) return element("small","Zero Hop");
    const list = element("ol","");
    for (const hash of hashes) {
      const item = element("li","");
      item.append(element("code",hash),element("span",hashNames(hash) || "Unknown node"));
      list.append(item);
    }
    return list;
  }

  function pathLabel(message) {
    const count = message.receptions?.length;
    if (count > 1) return count + " paths" + (typeof message.id === "string" ? " (inferred)" : "");
    return message.path === 255 ? "Direct" : hops(message.path);
  }

  function heardRoute({path,hop,direct}, mine) {
    const route = element("div","","heardRoute"), hashes = path ? path.split(".") : [];
    if (direct && mine) {
      route.append("Via " + (hop ? resolveHash(hop) : "unknown node"));
      if (hashes.length) route.append(" → ");
    } else if (direct && hashes.length) route.append("Remaining route · ");
    else if (!hashes.length) route.append(direct ? "Final leg · no hops left" : "No repeaters");
    for (const [i,hash] of hashes.entries()) {
      if (i) route.append(" → ");
      route.append(element("code",hash), " ", element("span",hashNames(hash) || "Unknown node"));
    }
    return route;
  }

  function renderReceptions(message, box = element("div","","received")) {
    const rows = message.receptions, group = typeof message.id === "number";
    if (!rows?.length) {
      if (message.rx) {
        box.append(element("h3","Saved path"),pathList(message.rx.hashes),
          element("small","Inferred from packet details and arrival time. No packet hash was saved."));
      } else {
        box.append(element("p",message.offline ? "Received while disconnected; no path data" :
          "No matching RX log for this message."));
      }
      return box;
    }

    let list = box.querySelector(".receptions");
    if (!list) {
      const heading = element("h3","");
      heading.setAttribute("aria-live","polite");
      box.replaceChildren(heading);
      if (message.packetHash) {
        const id = element("small","Message ID · ");
        id.append(element("code",message.packetHash,"packetHash"));
        box.append(id);
      }
      if (!group) {
        box.append(element("small",message.mine
          ? "Inferred from address prefixes, packet length, route and timing. Only an acknowledgment confirms delivery."
          : "Inferred from address prefixes, packet length, route and timing. The radio omits the packet hash from the direct message."));
      }
      list = element("ol","","receptions");
      box.append(list);
      if (group && message.mine) box.append(element("small","A repeat shows forwarding. It doesn’t confirm delivery."));
    }
    // Keep the live heading, other routes and any fetched advert in place.
    box.querySelector("h3").textContent = "Heard via " + rows.length + (rows.length === 1 ? " path" : " paths");
    for (let i = list.childElementCount; i < rows.length; i++) {
      const {direct,snr,rssi,at} = rows[i];
      const item = element("li",""), title = element("div","","bar");
      title.append(element("strong",direct ? "Direct" : "Flood","grow"),
        element("small",i ? "+" + ((at-rows[0].at)/1000).toFixed(2) + " s" : "First heard"));
      item.append(title,heardRoute(rows[i],message.mine),element("small","SNR " + snr + " dB · RSSI " + rssi + " dBm"));
      list.append(item);
    }
    return box;
  }

  function viewPath(message, sender) {
    const box = $("pathInfo"), contact = messageContact(message);
    const summary = [message.path === 255 ? "Direct" : hops(message.path)];
    if (message.snr != null) summary.push("Final SNR " + message.snr + " dB");
    if (message.rx) summary.push("RSSI " + message.rx.rssi + " dBm");
    box.replaceChildren(element("p",(sender || contact?.name || message.id) + " → " + self.name),
      element("small",summary.join(" · ")),renderReceptions(message));
    const out = message.outPath || (contact && storedPath(contact));
    if (out || contact) {
      const name = contact?.name || sender || message.id;
      box.append(element("h3","Other routes · " + name));
      if (typeof message.id === "number") box.append(element("small","Contact matched by sender name only."));
      if (out) box.append(element("small",message.outPath ? "Outbound path when saved" : "Current outbound path"),pathList(out));
      if (contact) {
        const info = element("div","");
        info.setAttribute("role","status");
        const button = action("Advert Path",async () => {
          try {
            const data = await request(cmd.advertPath(contact.key),22);
            info.replaceChildren(element("small","Last advert · " + stamp(data.time)),pathList(data.hashes));
          } catch (error) {
            info.textContent = error.radio === 2 ? "No recent advert path." : error.message;
          }
        });
        box.append(button,info);
      }
    }
    openPath(message,"Message path");
  }

  function openPath(message, title) {
    const dialog = $("pathView");
    $("pathTitle").textContent = title;
    pathMessage = message;
    dialog.onclose = () => {
      if (dialog.open) return;
      pathMessage = null;
      // Only restore focus if a live update replaced the original button.
      // The close event can run after the user has moved to the composer.
      if (document.activeElement === document.body || dialog.contains(document.activeElement)) {
        $("log").querySelector('[data-seq="' + message.seq + '"] .path')?.focus({preventScroll:true});
      }
    };
    dialog.showModal();
    dialog.scrollTop = 0;
  }
  $("closePath").onclick = () => $("pathView").close();

  let pathMessage;
  function refreshPath(message) {
    if (pathMessage === message && $("pathView").open) {
      renderReceptions(message,$("pathInfo").querySelector(".received"));
    }
    if (message.mine) return refreshDelivery(message);
    if (message.id !== active) return;
    const button = $("log").querySelector('[data-seq="' + message.seq + '"] .path');
    if (button) button.textContent = pathLabel(message);
  }

  function delivery(meta, message) {
    const {status,receptions:repeats,id} = message;
    meta.replaceChildren(timeOnly(message.time) + " · " + status);
    let retry = status === "Failed" || status === "Send uncertain";
    if (repeats?.length) {
      const label = "heard " + repeats.length + (repeats.length === 1 ? " repeat" : " repeats");
      const button = element("button",label + (typeof id === "string" ? " (inferred)" : ""),"inline path");
      button.setAttribute("aria-haspopup","dialog");
      button.title = "View repeat details";
      button.onclick = () => {
        $("pathInfo").replaceChildren(renderReceptions(message));
        openPath(message,"Heard repeats");
      };
      meta.append(" · ",button);
    } else if (repeats) {
      const listening = link?.watching.has(message);
      meta.append(listening ? " · listening for repeats…" : " · no repeats heard");
      retry = !listening && status !== "Confirmed";
    } else if (message.sentAt) {
      // A zero-hop DM has no repeater. Oversize packets get no RX log.
      if (message.outPath?.length !== 0) meta.append(" · too long to track repeats");
      retry = status !== "Confirmed" && !link?.watching.has(message) &&
        (typeof id === "number" || status === "Sent · no confirmation");
    }
    if (retry && !$("compose").hidden) {
      meta.append(" · ",action("Resend",() => send(id,message.body,true),"inline resend"));
    }
  }

  // Update just the affected bubble so new repeats don't rebuild the chat log.
  function refreshDelivery(message) {
    if (!archive.order.has(message)) return;
    if (message.id !== active) return;
    const log = $("log"), meta = log.querySelector('[data-seq="' + message.seq + '"] small');
    if (!meta) return;
    const nearEnd = log.scrollHeight - log.clientHeight - log.scrollTop < 50;
    const focused = meta.contains(document.activeElement);
    delivery(meta,message);
    if (focused) meta.querySelector("button")?.focus({preventScroll:true});
    if (nearEnd) log.scrollTop = log.scrollHeight;
  }

  function renderChat(scroll = false) {
    const log = $("log");
    const target = targets().get(active);
    const opened = active !== undefined;
    const contact = [...contacts.values()].find(c => prefix(c) === active);
    const admin = managed(contact) && !(roomChat && contact.type === 3);
    const previous = log.scrollTop;
    const nearEnd = log.scrollHeight - log.clientHeight - previous < 50;
    $("chats").classList.toggle("open", opened);
    $("chatBar").hidden = !opened;
    $("compose").hidden = !target || admin;
    log.hidden = admin;
    link?.admin?.select(admin ? contact : null);
    const focused = document.activeElement;
    const messageFocus = focused.closest(".message")?.dataset.seq;
    log.replaceChildren();
    if (opened) {
      const group = typeof active === "number";
      $("title").textContent = target || "Unknown " + active;
      if (contact?.name && !admin) {
        const restore = $("title").contains(document.activeElement);
        $("title").replaceChildren(mention(contact.name,"contactName"));
        if (restore) $("title").firstChild.focus({preventScroll:true});
      }
      $("route").textContent = group ? "Channel · Slot " + active :
        contact ? types[contact.type] + " · " + route(contact) : "Contact unavailable";
      const actions = $("chatActions");
      const focus = [...actions.children].indexOf(document.activeElement);
      actions.replaceChildren();
      if (contact) actions.append(starButton(contact));
      if (contact?.type === 3) actions.append(action(admin ? "Chat" : "Manage",() => {
        roomChat = admin;
        renderChat();
        if (roomChat) $("body").focus();
      }));
      if (target) actions.append(action(group ? "Channel info" : "Contact info", () => {
        $("type").value = "";
        renderContacts();
        show(group ? "channels" : "contacts");
        const row = $(group ? "channel-" + active : "contact-" + contact.key);
        if (contact) row.querySelector("details").open = true;
        row.focus();
      }));
      if (focus >= 0) actions.children[focus]?.focus({preventScroll:true});
      if (admin) return renderThreads();
      const thread = archive.chat(active);
      if (!$("chats").hidden && !document.hidden) archive.markRead(thread);
      const today = day(now());
      let date;
      for (const message of thread.messages) {
        const sent = day(message.time);
        if (sent !== date) {
          log.append(element("div", sent === today ? "Today" : sent, "date"));
          date = sent;
        }
        const row = element("div", "", message.mine ? "message mine" : "message");
        row.dataset.seq = message.seq;
        const split = group && !message.mine ? message.body.indexOf(": ") : -1;
        const sender = split > 0 ? message.body.slice(0,split) : message.sender;
        if (sender) row.append(split > 0 && target ? mention(sender,"sender") : element("strong",sender));
        row.append(messageText(split > 0 ? message.body.slice(split+2) : message.body));
        const meta = element("small",timeOnly(message.time));
        if (message.status) delivery(meta,message);
        if (message.path !== undefined) {
          const path = element("button",pathLabel(message),"inline path");
          path.title = "View message path";
          path.setAttribute("aria-haspopup","dialog");
          path.onclick = () => viewPath(message,group ? sender : contact?.name);
          meta.append(" · ",path);
        }
        if (message.snr != null) meta.append(" · SNR " + message.snr + " dB");
        row.append(meta);
        log.append(row);
        if (row.dataset.seq === messageFocus) row.querySelector(focused.classList.contains("sender") ? ".sender" : ".path, .resend")?.focus({preventScroll:true});
      }
      if (!thread.messages.length) log.append(element("p", "No messages yet."));
    } else {
      const empty = element("div", "", "empty");
      empty.append(icon("chats"), element("h2", "Choose a chat"), element("p", "Select a channel or contact to read and send messages."));
      log.append(empty);
    }
    log.scrollTop = !scroll || nearEnd ? log.scrollHeight : previous;
    renderThreads();
  }

  $("filter").oninput = () => { $("clearFilter").hidden = !$("filter").value; renderThreads(); };
  $("clearFilter").onclick = () => { $("filter").value = ""; $("filter").oninput(); $("filter").focus(); };
  $("filter").onkeydown = event => { if (event.key === "Escape" && $("filter").value) { event.preventDefault(); $("clearFilter").onclick(); } };
  $("back").onclick = () => openChat(undefined);
  $("body").oninput = () => archive.chat(active).draft = $("body").value;
  document.onvisibilitychange = () => {
    if (!document.hidden && !main.hidden && !$("chats").hidden) renderChat();
  };

  submit("compose", () => send(active,$("body").value));

  async function send(id, body, resend = false) {
    const group = typeof id === "number";
    const thread = archive.chat(id);
    // Same-second copies otherwise produce identical packets and ACKs.
    let time = now();
    for (const prior of thread.messages) {
      if (prior.mine && prior.body === body && prior.time >= time) time = prior.time + 1;
    }
    const data = group ? cmd.group(id,time,body,self.name) : cmd.direct(id,time,body);
    const message = {id, time, body, mine:true, status:"Sending…"};
    if (group) message.fromName = self.name;
    else {
      const contact = messageContact(message);
      if (contact) message.outPath = storedPath(contact);
    }
    append(message);
    if (resend) {
      $("log").scrollTop = $("log").scrollHeight;
      $("log").focus({preventScroll:true});
    } else thread.draft = $("body").value = "";
    try {
      const response = await request(data, group ? 0 : 6);
      if (!archive.order.has(message)) return;
      message.sentAt = Date.now();
      if (!group) {
        message.flood = response.flood;
        if (response.flood) delete message.outPath;
        message.ack = response.ack;
        message.ackUntil = message.sentAt + Math.max(10000,response.timeout * 2);
      }
      // logRxRaw caps the entire push at 176 bytes, including the header.
      if (message.outPath?.length !== 0 && Companion.cipherLength(message) <= 160) message.receptions = [];
      archive.status(message,"Sent");
      link.track(message);
    } catch (error) {
      archive.status(message,error.radio != null || error.disabled ? "Failed" : "Send uncertain");
      throw error;
    } finally {
      refreshDelivery(message);
    }
  }

  const updating = new Set();
  async function changeContact(key, make) {
    if (updating.has(key)) throw Error("Wait for the contact update to finish.");
    const current = link;
    updating.add(key);
    try {
      const latest = await current.lookup(key);
      if (latest?.type && !contacts.has(key)) {
        // The user can rediscover a promoted key from another tab. Distinguish
        // it from a normal contact added while this dialog was open.
        const listed = await current.request(cmd.contacts(),4);
        if (!listed.some(row => row.key === key)) {
          current.promoted.add(key);
          current.rememberSlots();
        }
        await current.refreshContact(key);
      }
      const data = make(latest?.type ? latest : undefined);
      if (data) {
        // Promoted slots bypass the normal capacity check. The next boot
        // loads all saved records into the regular table, which must fit.
        if (!latest?.type && (latest || current.promoted.size) && device.maxContacts && contacts.size >= device.maxContacts) {
          throw Error("Contact storage full. Remove a contact to make space.");
        }
        await current.request(data);
        if (latest?.type === 0) {
          current.promoted.add(key);
          current.rememberSlots();
        }
      }
      await current.refreshContact(key);
      if (!contacts.has(key)) throw Error("Contact could not be saved.");
      return contacts.get(key);
    } finally {
      updating.delete(key);
    }
  }

  function updateFlags(key, mask, value) {
    return changeContact(key, latest => {
      if (!latest) throw Error("Contact no longer available.");
      return cmd.flags(latest,mask,value);
    });
  }

  function starButton(contact) {
    const on = favorite(contact);
    const label = (on ? "Remove from favorites" : "Add to favorites") + " · " + (contact.name || prefix(contact));
    const button = action("", () => updateFlags(contact.key, 1, on ? 0 : 1), "plain favorite");
    button.title = label;
    button.setAttribute("aria-label", label);
    button.setAttribute("aria-pressed", on);
    button.append(icon("star"));
    return button;
  }

  function outPath(contact) {
    const path = storedPath(contact);
    return "Outbound path · " + (contact.path === 255 ? "Flood" :
      !path ? "Invalid path" : path.join(" → ") || "Direct (zero hops)");
  }

  const contactEditor = $("contactEditor"), contactKey = $("contactKey"), contactName = $("contactName");
  const contactType = $("contactType"), fetchName = $("fetchName"), saveContact = $("saveContact");
  const ownerInfo = $("ownerInfo"), contactError = $("contactError");
  for (let i = 1; i < types.length; i++) contactType.add(new Option(types[i],i));
  $("newContact").onclick = () => editContact();
  $("cancelContact").onclick = () => contactEditor.close();
  $("contactForm").oninput = () => contactError.textContent = "";

  function editContact(original, nearbyFrame, onSaved) {
    const current = link, source = original || nearbyFrame;
    const base = original || discovered.get(source?.key) || {path:nearbyFrame ? 0 : 255};
    const key = () => source?.key || contactKey.value.trim().toLowerCase();
    const validKey = value => /^[0-9a-f]{64}$/.test(value) && !/^0+$/.test(value) && value !== self.key;
    const activeEditor = () => link === current && contactEditor.open && fetchName.onclick === fetchDraft;
    let fetchedName;
    notice();
    $("contactHeading").textContent = original ? "Edit contact" : source ? "Add contact" : "Add contact by public key";
    contactKey.value = source?.key || "";
    contactKey.readOnly = !!source;
    contactName.value = base.name || "";
    contactType.value = source?.type || 1;
    $("contactFavorite").checked = !!original && favorite(original);
    $("contactPath").textContent = outPath(base);
    $("resetPath").checked = false;
    $("resetPath").parentElement.hidden = base.path === 255;
    $("contactFields").disabled = saveContact.disabled = $("cancelContact").disabled = false;
    ownerInfo.textContent = contactError.textContent = "";

    function options() {
      const login = current.admin.loginFor(key());
      const repeater = contactType.value === "2";
      const room = contactType.value === "3" && original?.type === 3 && login?.admin;
      fetchName.hidden = !repeater && !room;
      const unavailable = !original && device.version < 13 ? "Save this contact first on this radio." :
        !login && original?.path === 255 ? "Log in to fetch a name over a flood path." :
        !login && device.version < 8 ? "This radio does not support anonymous requests." :
        login && !login.admin && !(login.level >= 2) ? "Log in as an admin to read this node’s name." : "";
      fetchName.disabled = !validKey(key()) || !!unavailable;
      $("fetchHelp").textContent = !repeater ? "" : unavailable ||
        (!login && !original ? "Name lookup only works for repeaters within direct radio range." : "");
    }

    async function fetchDraft() {
      if (fetchName.disabled || fetchName.hidden || $("contactFields").disabled) return;
      contactError.textContent = ownerInfo.textContent = "";
      $("contactFields").disabled = saveContact.disabled = true;
      try {
        const saved = contacts.get(key());
        if (!original && saved) throw Error("This key is already saved. Edit the existing contact.");
        const contact = {...saved, key:key(), type:Number(contactType.value)};
        const result = await current.admin.fetchName(contact, label => {
          if (activeEditor()) ownerInfo.textContent = label;
        });
        if (!activeEditor()) return;
        contactName.value = fetchedName = result.name;
        $("fetchHelp").textContent = "";
        dirtyDialogs.add(contactEditor);
        ownerInfo.textContent = [
          result.firmware && "Firmware · " + result.firmware,
          result.owner !== undefined && "Owner info · " + (result.owner || "None provided"),
          "Review the name before saving."
        ].filter(Boolean).join("\n");
      } catch (error) {
        if (!activeEditor()) return;
        ownerInfo.textContent = "";
        contactError.textContent = error.message;
      } finally {
        if (activeEditor()) {
          $("contactFields").disabled = saveContact.disabled = false;
          contactName.focus();
        }
      }
    }

    contactKey.oninput = contactType.onchange = event => {
      if (event.target === contactKey && contactName.value === fetchedName) contactName.value = "";
      ownerInfo.textContent = contactError.textContent = "";
      options();
    };
    fetchName.onclick = fetchDraft;
    $("contactForm").onsubmit = async event => {
      event.preventDefault();
      if (saveContact.disabled) return;
      const id = key(), type = Number(contactType.value), name = contactName.value;
      const star = $("contactFavorite").checked, reset = $("resetPath").checked;
      contactError.textContent = "";
      $("contactFields").disabled = saveContact.disabled = $("cancelContact").disabled = true;
      dirtyDialogs.add(contactEditor);
      try {
        if (!validKey(id)) throw Error("Enter another node’s nonzero public key using 64 hex characters.");
        if (!original && [...contacts.values()].some(c => prefix(c) === id.slice(0,12) && c.key !== id)) {
          throw Error("Another contact shares this key prefix. The radio can’t address them separately.");
        }
        const saved = await changeContact(id, latest => {
          if (original && !latest) throw Error("Contact no longer available.");
          if (!original && latest) throw Error("This key is already saved. Edit the existing contact.");
          const changes = {reset};
          if (!original || type !== original.type) changes.type = type;
          if (!original || name !== original.name) changes.name = name;
          if (!original || star !== favorite(original)) changes.favorite = star;
          return cmd.contact(latest || discovered.get(id) || {key:id,path:base.path}, changes);
        });
        if (!activeEditor()) return;
        contactEditor.close();
        notice("Contact saved.");
        if (onSaved) return onSaved(saved);
        if (!$("contact-" + id)) {
          $("type").value = "";
          renderContacts();
        }
        $("contact-" + id).focus();
      } catch (error) {
        if (!activeEditor()) return;
        $("contactFields").disabled = saveContact.disabled = $("cancelContact").disabled = false;
        contactError.textContent = error.message;
        contactError.scrollIntoView({block:"nearest"});
        (validKey(id) ? contactName : contactKey).focus({preventScroll:true});
      }
    };
    options();
    contactEditor.showModal();
    (source ? contactName : contactKey).focus();
    if (nearbyFrame) fetchDraft();
  }

  function contactDetails(contact) {
    const box = element("details", "");
    const edit = element("button","Edit contact");
    edit.setAttribute("aria-haspopup","dialog");
    edit.onclick = () => editContact(contact);
    box.append(element("summary", "Contact info"), edit, element("small", "Public Key"), element("code", contact.key),
      element("small",outPath(contact)));
    if (contact.lat || contact.lon) box.append(element("small", "Position · " + contact.lat + ", " + contact.lon));
    const result = element("small", "");
    box.append(action("Advert Path", async () => {
      try {
        const data = await request(cmd.advertPath(contact.key), 22);
        result.textContent = stamp(data.time) + " · " + (data.hashes.join(" → ") || "Zero Hop");
      } catch (error) {
        if (error.radio !== 2) throw error;
        result.textContent = "No recent advert path.";
      }
    }), result);
    if (device.version < 5) return box;
    box.append(element("h4", "Telemetry permissions"));
    const flags = element("div", "", "actions");
    for (const [i,name] of ["Base","Location","Environment"].entries()) {
      const label = element("label", name, "check");
      const input = element("input", "");
      input.type = "checkbox";
      input.checked = !!(contact.flags & (2 << i));
      label.prepend(input);
      flags.append(label);
    }
    box.append(flags, action("Save permissions", async () => {
      const bits = [...flags.querySelectorAll("input")].reduce((n,el,i) => el.checked ? n | (2 << i) : n, 0);
      await updateFlags(contact.key, 14, bits);
      notice("Permissions saved.");
    }));
    return box;
  }

  function renderContacts() {
    const list = $("people"), filter = $("type").value;
    const focused = document.activeElement;
    const parent = focused.closest("#people .entry");
    const old = new Map([...list.children].map(row => [row.id, row]));
    list.replaceChildren();
    const saved = [...contacts.values()].sort(byFavorite);
    for (const contact of [...saved, ...discovered.values()]) {
      const key = contact.key;
      if (filter === "fav" ? !favorite(contact) : filter && Number(filter) !== contact.type) continue;
      const name = contact.name || prefix(contact);
      const last = contact.advert ? stamp(contact.advert) : "unknown";
      const row = element("div", "", "entry");
      row.id = "contact-" + key;
      row.tabIndex = -1;
      const heading = element("div", "", "bar");
      const summary = element("div", "", "grow");
      const title = element("strong", name);
      if (managed(contact) && contacts.has(key)) {
        const button = element("button",name,"inline");
        button.onclick = () => openChat(prefix(contact));
        title.replaceChildren(button);
      }
      summary.append(title, element("small", (types[contact.type] || "Unknown") + " · " + route(contact)));
      heading.append(badge(contact.type), summary);
      const buttons = element("div", "", "actions");
      row.append(heading, element("small", "Last advert · " + last + " · " + prefix(contact)), buttons);
      if (contacts.has(key)) {
        heading.append(starButton(contact));
        buttons.append(action(managed(contact) ? "Manage" : "Chat", () => openChat(prefix(contact)), "primary"),
          action("Reset Path", async () => {
            await request(cmd.reset(key));
            await link.refreshContact(key);
            notice("Path reset.");
          }),
          action("Share Contact", async () => {
            await request(cmd.share(key));
            notice("Contact shared with nearby nodes.");
          }),
          action("Remove", async () => {
            // Removing an entry from the reserved prefix shifts an unrelated
            // contact into that prefix, hiding it from the radio's iterator.
            if (link.promoted.has(key)) throw Error("This contact is still in a temporary slot. Use Reboot in Settings before removing it.");
            if (!await confirmAction("Remove " + name + " from this radio?", "Remove")) return;
            await request(cmd.remove(key));
            link.admin.forget(key);
            contacts.delete(key);
            renderLists();
          }, "danger"));
        const previous = old.get(row.id)?.querySelector("details");
        const details = previous?.contact === contact ? previous : contactDetails(contact);
        details.contact = contact;
        details.open = !!previous?.open;
        row.append(details);
      } else {
        buttons.append(action("Add contact", () =>
          changeContact(key, latest => latest ? null : cmd.add(contact)), "primary"));
      }
      list.append(row);
      if (parent?.id === row.id) {
        const target = focused.isConnected ? focused : focused.classList.contains("favorite") ? row.querySelector(".favorite") : row;
        target.focus({preventScroll:true});
      }
    }
    if (!list.childElementCount) list.append(element("p", filter ? "No matching contacts." : "Waiting for nearby nodes to advertise."));
  }
  $("type").onchange = renderContacts;

  const nearby = $("nearby"), scanStatus = $("scanStatus");
  const scanButtons = [...$("discoverTypes").children];
  const scanDuration = 5000;
  let scan;

  function endScan() {
    clearTimeout(scan?.timer);
    scan = null;
    for (const button of scanButtons) button.disabled = false;
  }
  nearby.onclose = () => {
    if (!nearby.open) endScan();
  };
  $("closeNearby").onclick = () => nearby.close();
  $("discover").onclick = () => {
    endScan();
    $("found").replaceChildren();
    scanStatus.textContent = "";
    nearby.showModal();
  };
  for (const button of scanButtons) button.onclick = async () => {
    if (scan) return;
    const tag = crypto.getRandomValues(new Uint32Array(1))[0];
    const mask = Number(button.dataset.mask);
    const current = scan = {tag, mask, until:0, results:new Map()};
    $("found").replaceChildren();
    $("closeNearby").focus({preventScroll:true});
    for (const option of scanButtons) option.disabled = true;
    scanStatus.className = "";
    scanStatus.textContent = "Sending request…";
    try {
      await request(cmd.discover(mask,tag));
      if (scan !== current) return;
      scanStatus.textContent = "Listening for nearby " + (mask === 20 ? "nodes" : button.textContent.toLowerCase()) + "…";
      current.until = performance.now() + scanDuration;
      current.timer = setTimeout(() => {
        const count = current.results.size;
        scanStatus.textContent = count ? count + (count === 1 ? " node replied." : " nodes replied.") :
          "No replies. Try again closer to the node.";
        endScan();
      },scanDuration);
    } catch (error) {
      if (scan !== current) return;
      endScan();
      scanStatus.className = "error";
      scanStatus.textContent = error.message;
    }
  };

  function saveNearby(frame) {
    const {key,type} = frame;
    return changeContact(key, latest => {
      // An advert may have added this contact since the response arrived.
      if (latest) return;
      const advert = discovered.get(key);
      const name = types[type] + " " + key.slice(0,8);
      return advert ? cmd.add(advert) : cmd.addNearby(frame,name);
    });
  }

  function nearbyRow(frame) {
    const {key,type} = frame;
    const row = element("div","","nearbyRow"), info = element("div","","grow");
    const name = element("strong",key.slice(0,16),"mono"), action = element("button","Add contact");
    const signal = element("small",""), time = element("small",""), error = element("small","","error");
    error.setAttribute("role","alert");
    info.append(name,time,signal,error);
    const buttons = element("div","","buttons");
    buttons.append(action);
    row.append(badge(type),info,buttons);
    $("found").append(row);

    function showContact(contact) {
      name.className = "";
      name.textContent = contact.name || prefix(contact);
      action.textContent = "Open";
      action.setAttribute("aria-label","Open " + name.textContent);
      action.onclick = () => {
        nearby.close();
        openChat(prefix(contact));
      };
    }
    const matches = [...contacts.values()].filter(c => c.key.startsWith(key));
    if (type === 2 && key.length === 64 && (device.version >= 13 || contacts.has(key))) {
      const fetch = element("button","Fetch name");
      fetch.setAttribute("aria-haspopup","dialog");
      fetch.setAttribute("aria-label","Fetch name for " + key.slice(0,16));
      fetch.onclick = () => editContact(contacts.get(key),frame, contact => {
        showContact(contact);
        action.focus();
      });
      buttons.append(fetch);
    }
    if (matches.length === 1) showContact(matches[0]);
    else if (key.length !== 64) action.replaceWith(element("small","Prefix only"));
    else {
      action.setAttribute("aria-label","Add contact " + name.textContent);
      action.onclick = async () => {
        action.disabled = true;
        error.textContent = "";
        try {
          showContact(await saveNearby(frame));
        } catch (err) {
          error.textContent = err.message;
        } finally {
          action.disabled = false;
          if (document.activeElement === document.body || document.activeElement === nearby) action.focus();
        }
      };
    }
    return {time,signal};
  }

  function receiveNearby(frame) {
    const {tag,key,type,path,snrIn,snrOut} = frame;
    if (!scan || !nearby.open || tag !== scan.tag || performance.now() >= scan.until ||
        ![2,4].includes(type) || !(scan.mask & (1 << type)) || (path & 63) ||
        self.key.startsWith(key) || /^0+$/.test(key)) return;
    if (!scan.results.has(key)) scan.results.set(key,nearbyRow(frame));
    const {time,signal} = scan.results.get(key);
    time.textContent = types[type] + " · " + new Date().toLocaleTimeString();
    signal.textContent = "SNR in " + snrIn + " dB · out " + snrOut + " dB";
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
      row.id = "channel-" + slot.index;
      row.tabIndex = -1;
      row.append(element("strong", slot.name || "Unnamed channel"), element("small", "Slot " + slot.index), buttons);
      buttons.append(action("Chat", () => openChat(slot.index)), action("Edit", () => edit(slot)),
        action("Remove", async () => {
          if (!await confirmAction("Remove channel " + slot.name + " from this radio?", "Remove")) return;
          await changeChannel(slot.index, cmd.clearChannel(slot.index));
        }, "danger"));
      list.append(row);
    }
    if (!list.childElementCount) list.append(element("p", "Add a channel to start a group chat."));
  }

  function forgetChannel(index) {
    for (const message of link.watching) {
      if (message.id === index) link.watching.delete(message);
    }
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

  async function clearHistory() {
    if (!await confirmAction("Clear all messages for this radio on this browser?", "Clear history")) return;
    pending.clear();
    link.watching.clear();
    link.rx = new Companion.ReceptionTracker();
    link.rx.synced();
    const saved = archive.clear();
    renderChat();
    await saved;
    if (!archive.store) throw Error("Cleared this tab only. Browser storage unavailable.");
    return "Message history cleared.";
  }

  if (location.protocol === "http:" && performance.getEntriesByType("navigation")[0]?.type === "reload") {
    connect(false, true);
  }
})();
