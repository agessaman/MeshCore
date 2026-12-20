"use strict";

// Local stats arrive in three optional frames. Remote status combines them.
function statusRows({remote, core = remote, radio = remote, packets = remote}) {
  const device = [], traffic = [];
  const flags = core && ["Error flags", "0x" + core.errors.toString(16)];
  if (remote) device.push(["Battery", (remote.mv/1000).toFixed(3) + " V"]);
  if (core) {
    device.push(["Uptime", Math.floor(core.uptime/3600) + " h " + Math.floor(core.uptime/60)%60 + " min"],
      ["TX queue", core.queue]);
    if (!remote) device.push(flags);
  }
  if (radio) {
    device.push(["Noise floor", radio.noise + " dBm"], ["Last RSSI", radio.rssi + " dBm"],
      ["Last SNR", radio.snr + " dB"], ["TX airtime", radio.txAir + " s"]);
    if (radio.rxAir !== undefined) device.push(["RX airtime", radio.rxAir + " s"]);
  }
  if (packets) traffic.push(["Received", packets.received], ["Sent", packets.sent],
    ["Flood RX / TX", packets.rxFlood + " / " + packets.txFlood],
    ["Direct RX / TX", packets.rxDirect + " / " + packets.txDirect]);
  if (remote) {
    traffic.push(flags);
    if (remote.directDups !== undefined) traffic.push(["Duplicates (flood / direct)",remote.floodDups + " / " + remote.directDups]);
    if (remote.rxErrors !== undefined) traffic.push(["Receive errors",remote.rxErrors]);
    if (remote.posted !== undefined) traffic.push(["Posts / pushes",remote.posted + " / " + remote.pushes]);
    return [["Device and radio",device],["Packets",traffic]];
  }
  if (packets) traffic.push(["Receive errors", packets.errors]);
  return device.concat(traffic);
}

async function setupSettings({link, device, self, firmware, $, element, readings, now, clearHistory, confirmAction, isCurrent}) {
  const {cmd} = Companion;
  const request = link.request.bind(link);
  const version = device.version;
  const number = id => $(id).valueAsNumber;
  const check = id => $(id).checked;
  const panels = $("panels");
  for (const panel of panels.children) {
    if (panel.id === "localConsole") {
      panel.hidden = version < 14;
      continue;
    }
    panel.hidden = panel.id === "observer";
    const output = panel.querySelector("output");
    output.textContent = "";
    panel.oninput = () => output.textContent = "";
  }

  // Command errors hide optional controls. Transport errors still invalidate the link.
  async function read(data, code) {
    try {
      return await request(data, code);
    } catch (error) {
      if (error.radio !== undefined || error.disabled) return null;
      throw error;
    }
  }

  let saving = false;
  function bind(id, task) {
    const el = $(id);
    const panel = el.closest(".panel, dialog");
    const result = panel.querySelector("output");
    const submit = el.tagName === "FORM";
    const button = submit ? el.querySelector("button") : el;
    el[submit ? "onsubmit" : "onclick"] = async event => {
      event.preventDefault();
      if (button.disabled || panel.hidden || !isCurrent()) return;
      if (saving) {
        result.className = "error";
        result.textContent = "Wait for the current operation to finish, then try again.";
        return;
      }
      saving = true;
      const focused = document.activeElement === button;
      button.disabled = true;
      result.className = "";
      result.textContent = "Working…";
      try {
        const message = await task();
        if (isCurrent()) result.textContent = message || "";
      } catch (error) {
        if (isCurrent()) {
          result.className = "error";
          result.textContent = error.message;
        }
      } finally {
        saving = false;
        button.disabled = id === "danger" && $("confirmReset").value !== "RESET";
        if (focused && document.activeElement === document.body) button.focus({preventScroll:true});
      }
    };
  }

  async function refresh() {
    const battery = await read(cmd.battery(), 12);
    const clock = await read(cmd.clock(), 9);
    const [core, radio, packets] = version >= 8
      ? await Promise.all([0,1,2].map(type => read(cmd.stats(type), 24))) : [];
    if (!isCurrent()) return;
    const mv = battery?.mv || core?.mv;
    $("voltage").hidden = !mv;
    $("voltage").lastElementChild.textContent = mv ? (mv/1000).toFixed(2) + " V" : "";
    $("sync").hidden = !clock;
    const voltage = ["Battery", mv ? mv + " mV" : "Unavailable"];
    readings($("details"), [
      ["Model", device.model], ["Firmware", device.firmware || firmware], ["Build", device.build],
      ["Protocol", version], ["Contact capacity", device.maxContacts], ["Channel slots", device.maxChannels],
      voltage,
      ["Storage", battery?.total ? battery.used + " of " + battery.total + " KB" : undefined],
      ["Device time", clock ? new Date(clock.time*1000).toLocaleString() : undefined]
    ].filter(([,value]) => value !== undefined && value !== ""));
    const rows = statusRows({core, radio, packets});
    readings($("stats"), rows.length ? rows : [voltage]);
    if (!battery && !core && !radio && !packets) return "Stats unavailable.";
    return "Stats updated.";
  }

  await refresh();
  const tuning = await read(cmd.tuning(), 23);
  const auto = await read(cmd.autoAdd(), 25);
  const custom = await read(cmd.variables(), 21);
  const scope = await read(cmd.scope(), 28);
  const repeat = device.repeat === undefined ? null : await read(cmd.repeatRanges(), 26);
  if (!isCurrent()) return;
  if (version >= 14) {
    // A fixed on/off response distinguishes observer builds without reading credentials.
    const probe = await read(cmd.localCli("get mqtt.packets"),29);
    if (!isCurrent()) return;
    const observer = /^> (on|off)$/.test(probe?.body);
    if (observer) setupObserver({link, $, element, readings, bind, confirmAction, isCurrent});
    setupLocalConsole({link, $, element, confirmAction, isCurrent, observer});
  }
  $("key").value = self.key;
  $("key").onclick = () => $("key").select();
  $("sensors").replaceChildren();
  $("readSensors").hidden = version < 14;
  bind("readSensors", async () => {
    const data = await request(cmd.telemetry(), 0x8b);
    readings($("sensors"), data.readings);
    return data.readings.length ? "Sensors updated." : "No sensor readings.";
  });
  bind("refresh", refresh);
  bind("sync", async () => {
    await request(cmd.time(now()));
    await refresh();
    return "Device time synced.";
  });
  $("reboot").hidden = $("danger").hidden = version < 14;
  bind("reboot", async () => {
    if (await confirmAction("Reboot the radio and log out all sessions?", "Reboot")) {
      await request(cmd.reboot());
      return "Reboot requested.";
    }
  });
  const resetButton = $("danger").querySelector("button");
  $("confirmReset").value = "";
  resetButton.disabled = true;
  $("confirmReset").oninput = () => resetButton.disabled = $("confirmReset").value !== "RESET";
  bind("danger", async () => {
    if ($("confirmReset").value === "RESET" && await confirmAction("Erase everything on this radio? This cannot be undone.", "Factory reset")) {
      $("confirmReset").value = "";
      await request(cmd.factoryReset());
      return "Factory reset requested. Check the USB console.";
    }
  });

  for (const id of ["name","lat","lon","freq","bw","sf","cr","power"]) $(id).value = self[id];
  function publicInfo() {
    $("node").textContent = self.name;
    $("advertInfo").textContent = self.name + (version < 7 ? "" : self.policy ? " · Includes position" : " · No position");
  }
  publicInfo();
  for (const id of ["local","flood"]) bind(id, async () => {
    await request(cmd.advert(id === "flood"));
    return "Advert sent.";
  });

  // Prefix fields in CMD_SET_OTHER_PARAMS must come from saved values, not edits in another panel.
  async function saveOther(changes) {
    if (Object.keys(changes).every(key => self[key] === changes[key])) return;
    const fields = ["manual","telemetry","policy","multi"];
    while (fields.length > 1 && !(fields.at(-1) in changes)) fields.pop();
    await request(cmd.other(...fields.map(key => changes[key] ?? self[key])));
    Object.assign(self, changes);
  }
  $("policy").parentElement.hidden = version < 7;
  $("policy").checked = !!self.policy;
  bind("identity", async () => {
    const name = $("name").value.trim(), lat = number("lat"), lon = number("lon");
    if (name !== self.name) {
      await request(cmd.name(name));
      self.name = name;
      publicInfo();
    }
    if (lat !== self.lat || lon !== self.lon) {
      await request(cmd.position(lat,lon));
      Object.assign(self, {lat,lon});
    }
    if (version >= 7 && !!self.policy !== check("policy")) await saveOther({policy:Number(check("policy"))});
    publicInfo();
    return "Public info saved.";
  });

  $("preset").value = "";
  $("preset").onchange = () => {
    const choice = $("preset").value;
    if (!choice) return;
    const values = choice === "current" ? self : {freq:choice, bw:62.5, sf:choice === "910.525" ? 7 : 8, cr:5};
    for (const key of ["freq","bw","sf","cr"]) $(key).value = values[key];
    $("preset").value = "";
  };
  $("power").max = self.maxPower;
  $("pathMode").parentElement.hidden = device.pathMode === undefined;
  $("pathMode").value = device.pathMode;
  $("repeatSettings").hidden = !repeat?.ranges.length;
  $("repeat").checked = !!device.repeat;
  if (repeat) $("ranges").textContent = "Allowed frequencies in MHz · " +
    repeat.ranges.map(([lo,hi]) => lo === hi ? lo : lo + "–" + hi).join(", ");
  bind("radio", async () => {
    const freq = number("freq"), bw = number("bw"), sf = number("sf"), cr = number("cr"), power = number("power");
    const enabled = repeat?.ranges.length ? check("repeat") : device.repeat;
    const pathMode = Number($("pathMode").value);
    if (freq !== self.freq || bw !== self.bw || sf !== self.sf || cr !== self.cr || enabled !== device.repeat) {
      if (enabled && !repeat?.ranges.some(([lo,hi]) => freq >= lo && freq <= hi)) {
        throw Error("Choose an allowed repeat frequency or turn off Client Repeat.");
      }
      if (version >= 9 && device.repeat === undefined) throw Error("Radio didn’t report its repeat state.");
      await request(cmd.radio(freq,bw,sf,cr,enabled));
      Object.assign(self, {freq,bw,sf,cr});
      device.repeat = enabled;
    }
    if (power !== self.power) {
      await request(cmd.power(power));
      self.power = power;
    }
    if (device.pathMode !== undefined && pathMode !== device.pathMode) {
      await request(cmd.pathMode(pathMode));
      device.pathMode = pathMode;
    }
    return "Radio saved.";
  });
  $("tuning").hidden = !tuning;
  if (tuning) {
    $("rx").value = tuning.rx;
    $("airtime").value = tuning.airtime;
    bind("tuning", async () => {
      await request(cmd.setTuning(number("rx"), number("airtime")));
      return "Tuning saved.";
    });
  }

  $("adding").hidden = version < 5 && !auto;
  $("manual").parentElement.hidden = version < 5;
  $("manual").checked = !!(self.manual & 1);
  $("manual").onchange = () => $("exceptions").hidden = !check("manual");
  $("manual").onchange();
  $("autoConfig").hidden = !auto;
  if (auto) {
    for (let i = 0; i < 5; i++) $("auto" + i).checked = !!(auto.flags & (1 << i));
    $("hops").parentElement.hidden = $("hopHint").hidden = auto.limit === undefined;
    $("hops").value = auto.limit ? auto.limit - 1 : "";
  }
  bind("adding", async () => {
    const manual = (self.manual & ~1) | Number(check("manual"));
    if (auto) {
      let flags = auto.flags & ~31;
      for (let i = 0; i < 5; i++) if (check("auto" + i)) flags |= 1 << i;
      const limit = auto.limit === undefined ? undefined : $("hops").value ? number("hops") + 1 : 0;
      if (flags !== auto.flags || limit !== auto.limit) {
        await request(cmd.setAutoAdd(flags, limit));
        Object.assign(auto, {flags, limit});
      }
    }
    if (version >= 5) await saveOther({manual});
    return "Contact settings saved.";
  });
  $("other").hidden = version < 5;
  const modes = ["base","location","environment"];
  modes.forEach((id,i) => {
    const mode = self.telemetry >> (i*2) & 3;
    $(id).replaceChildren(...["Deny","Selected contacts","Allow all"].map((name,n) => new Option(name,n)));
    if (mode === 3) $(id).add(new Option("Device value (3)",3));
    $(id).value = mode;
  });
  $("multi").parentElement.hidden = version < 7;
  $("multi").checked = !!self.multi;
  bind("other", async () => {
    const telemetry = modes.reduce((bits,id,i) => bits | Number($(id).value) << (i*2), self.telemetry & 192);
    const changes = {telemetry};
    if (version >= 7 && !!self.multi !== check("multi")) changes.multi = Number(check("multi"));
    await saveOther(changes);
    return "Preferences saved.";
  });

  $("scope").hidden = !scope;
  $("scopeName").value = scope?.name || "";
  $("scopeKey").value = scope?.key || "";
  bind("scope", async () => {
    await request(cmd.setScope($("scopeName").value.trim(), $("scopeKey").value.trim()));
    return "Default scope saved.";
  });
  $("override").hidden = version < 8;
  $("scopeMode").querySelector('[value="none"]').disabled = version < 12;
  $("scopeMode").value = "default";
  $("sessionKey").value = "";
  $("scopeMode").onchange = () => $("sessionKey").parentElement.hidden = $("scopeMode").value !== "custom";
  $("scopeMode").onchange();
  bind("override", async () => {
    const mode = $("scopeMode").value, key = $("sessionKey").value.trim();
    if (mode === "custom" && !key) throw Error("Enter a session key.");
    if (mode === "none" && version < 12) throw Error("Unscoped sending is unavailable.");
    await request(cmd.sessionScope(mode === "default" ? "" : mode === "custom" ? key : null));
    return "Session scope applied.";
  });

  $("bluetooth").hidden = device.pin === undefined;
  $("pin").value = device.pin ?? "";
  $("showPin").checked = false;
  $("showPin").onchange = () => $("pin").type = check("showPin") ? "text" : "password";
  $("showPin").onchange();
  bind("bluetooth", async () => {
    await request(cmd.pin(Number($("pin").value)));
    $("showPin").checked = false;
    $("showPin").onchange();
    return "PIN saved. Reboot to apply.";
  });
  $("custom").hidden = !custom?.variables.size;
  $("variables").replaceChildren();
  const inputs = new Map();
  for (const [key,value] of custom?.variables || []) {
    const label = element("label", key);
    const input = element("input", "");
    input.required = true;
    if (key === "gps") {
      label.textContent = "GPS (0 off, 1 on)";
      input.pattern = "[01]";
    } else if (key === "gps_interval") {
      label.textContent = "GPS interval (seconds)";
      Object.assign(input, {type:"number", min:0, max:86400});
    }
    input.value = value;
    inputs.set(key, input);
    label.append(input);
    $("variables").append(label);
  }
  bind("custom", async () => {
    for (const [key,input] of inputs) {
      if (input.disabled) continue;
      const value = input.value;
      if (value === custom.variables.get(key)) continue;
      await request(cmd.setVariable(key, value));
      const reply = await request(cmd.variables(), 21);
      const current = reply.variables.get(key);
      custom.variables.set(key, current);
      if (current !== value) {
        input.value = current ?? "";
        input.disabled = current === undefined;
        throw Error("The radio did not apply " + key + ".");
      }
    }
    return "Variables saved.";
  });

  $("endSession").onclick = () => $("logout").click();
  bind("clear", clearHistory);
  function jump(panel) {
    panel.scrollIntoView({block:"start"});
    panel.querySelector("h3").focus({preventScroll:true});
  }
  $("sections").replaceChildren();
  $("jump").replaceChildren(new Option("Jump to…", ""));
  for (const panel of panels.children) {
    if (panel.hidden) continue;
    const title = panel.querySelector("h3");
    const shortcut = element("button", title.textContent);
    title.tabIndex = -1;
    shortcut.panel = panel;
    shortcut.onclick = () => jump(panel);
    $("sections").append(shortcut);
    $("jump").add(new Option(title.textContent, panel.id));
  }
  $("jump").onchange = () => {
    if ($("jump").value) jump($($("jump").value));
    $("jump").value = "";
  };
  function highlight() {
    const top = panels.getBoundingClientRect().top + 32;
    const links = [...$("sections").children];
    const atEnd = panels.scrollTop + panels.clientHeight >= panels.scrollHeight - 1;
    let current = links[0];
    for (const button of links) {
      button.removeAttribute("aria-current");
      if (atEnd || button.panel.getBoundingClientRect().top <= top) current = button;
    }
    current?.setAttribute("aria-current", "location");
  }
  panels.onscroll = highlight;
  panels.scrollTop = 0;
  $("sections").firstChild?.setAttribute("aria-current", "location");
}

// ObserverCLI returns plain CSV for presets, "> value" for other reads and
// "OK" (sometimes with a warning) for writes. Never read a password or token.
function setupObserver({link, $, element, readings, bind, confirmAction, isCurrent}) {
  const panel = $("observer"), info = $("observerInfo"), refresh = $("refreshObserver");
  const dialog = $("observerEditor"), fields = $("observerFields"), result = dialog.querySelector("output");
  const save = $("saveObserver"), cancel = $("cancelObserver");
  const presets = [];
  const states = new Map([["ok","Connected"],["disc","Disconnected"],["fail","Connection failed"],
    ["wait","Needs configuration"],["invalid slot","Unavailable on this board"]]);
  let editing;
  panel.hidden = false;
  info.hidden = true;
  $("observerNetwork").textContent = "";

  async function cli(line) {
    return (await link.request(Companion.cmd.localCli(line),29)).body;
  }
  async function get(key) {
    const reply = await cli("get " + key);
    if (!reply.startsWith("> ")) throw Error("Could not read " + key + ".");
    return reply.slice(2);
  }
  async function loadPresets() {
    const names = [];
    for (;;) {
      const page = await cli("get mqtt.presets" + (names.length ? " " + names.length : ""));
      const parts = /^([\w.,-]+)(?:\.\.\. next:(\d+))?$/.exec(page);
      if (!parts) throw Error("Could not read broker presets.");
      names.push(...parts[1].split(","));
      if (!parts[2]) break;
      if (+parts[2] !== names.length || names.length > 256) throw Error("Incomplete preset list.");
    }
    // Put the virtual choices within reach even on a long list.
    for (const name of names) {
      if (name === "none" || name === "custom") presets.unshift(name);
      else presets.push(name);
    }
  }

  function statistics(stats) {
    const rows = [];
    for (const [key,label] of [["q","Queue"],["drops","Dropped / skipped"],["Outbox","Outbox (bytes)"],
      ["Free","Free heap (bytes)"],["Max","Largest block (bytes)"],["filt","Filtered packets"],
      ["badsig","Bad signatures"],["down","Disconnected"]]) {
      const value = stats.match(new RegExp("\\b" + key + "[=:]([\\d/]+)"));
      if (value) rows.push([label,value[1]]);
    }
    return rows.length ? rows : [["Bridge",stats]];
  }

  async function overview() {
    let network;
    try {
      network = await get("link.status");
    } catch {
      network = await get("wifi.status");
    }
    const status = await get("mqtt.status"), stats = await get("mqtt.stats");
    const iata = await get("mqtt.iata"), packets = await get("mqtt.packets");
    const rows = [];
    // mqtt.status can truncate mid-slot and skips disabled brokers.
    for (let i = 1; i <= 6; i++) {
      const key = "mqtt" + i + ".", name = await get(key + "preset") || "none";
      const diag = name === "none" ? "" : (await get(key + "diag")).replace(/^mqtt\d: /,"");
      const state = diag.split(",")[0];
      const label = states.get(state) || state;
      const counts = stats.match(new RegExp(" s" + i + "=(\\d+)/(\\d+)"));
      const row = element("div","","bar"), detail = element("div","","grow");
      detail.append(element("strong",name === "none" ? "Disabled" : name));
      if (state) detail.append(element("small", label + (counts ? " · " + counts[1] + " sent · " +
        counts[2] + " errors" : ""),state === "ok" ? "up" : ""));
      const button = element("button",name === "none" ? "Enable" : "Edit");
      button.setAttribute("aria-label",button.textContent + " broker " + i);
      button.onclick = () => edit(i,label + diag.slice(state.length));
      row.append(element("span",i),detail,button);
      rows.push(row);
    }
    if (!isCurrent()) return;
    $("observerNetwork").textContent = network;
    $("observerSummary").textContent = (iata || "No region") + " · Packets " + packets + " · " +
      status.replace(/^msgs: (on|off).*/,"Status $1");
    $("brokers").replaceChildren(...rows);
    readings($("observerStats"),statistics(stats));
    info.hidden = false;
  }

  // Defer these reads until Settings is opened. No extra commands during login.
  link.loadObserver = () => {
    link.loadObserver = null;
    refresh.click();
  };
  bind("refreshObserver", overview);
  $("editPublishing").onclick = () => edit(0);

  const region = {maxLength:3, pattern:"[a-zA-Z0-9]{3}", autocapitalize:"characters"};
  const secret = {type:"password",autocomplete:"new-password",placeholder:"Leave blank to keep"};
  const publishing = [
    ["origin","Observer name",{maxLength:31},"Leave blank to use the node name."],
    ["iata","IATA region code",region,"Use three letters or digits, such as SEA."],
    ["packets","Publish packets"], ["raw","Add raw frames"], ["rx","Received packets"],
    ["advert.verify","Drop bad advert signatures"],
    ["tx","Transmitted packets",["off","on","advert"]],
    ["status","Publish node status"],
    ["interval","Status interval (minutes)",{type:"number",min:1,max:60,required:true}]
  ];
  const broker = [
    ["preset","Broker preset",presets,"Choose Disabled to turn off this slot."],
    ["server","Server host or URL",{maxLength:63,required:true,autocapitalize:"off"},
      "Use mqtts:// or wss:// for TLS. A URL port overrides the port below."],
    ["port","Port",{type:"number",min:1,max:65535}],
    ["username","Username",{maxLength:31,autocapitalize:"off"}],
    ["password","Password",{...secret,maxLength:63}],
    ["token","Access token",{...secret,maxLength:47}],
    ["iata","IATA region code",region,"Leave blank to use the node’s region."],
    ["topic","Topic template",{maxLength:95,placeholder:"meshcore/{iata}/{device}/{type}",autocapitalize:"off"}],
    ["audience","JWT audience",{maxLength:63},"Leave blank for username and password."]
  ];

  function configure(inputs) {
    const name = inputs.preset.value, custom = name === "custom";
    // mqtt.presets exposes only names. These built-ins require slot credentials
    // in MQTTPresets.h, while the others supply their own authentication.
    for (const [key,visible] of Object.entries({
      server:custom, port:custom, topic:custom, audience:custom,
      username:custom || name === "inwmesh",
      password:custom || ["inwmesh","mesh-chaun14"].includes(name),
      token:name === "meshrank", iata:name !== "none" && name !== "meshrank"
    })) {
      const input = inputs[key];
      input.parentElement.hidden = input.disabled = !visible;
      if (input.type === "password") input.value = "";
    }
  }

  async function edit(slot,diag = "") {
    if (refresh.disabled || dialog.open) return;
    const prefix = "mqtt" + (slot || "") + ".";
    const inputs = {}, values = {};
    const session = editing = {prefix,inputs,values,slot};
    $("observerTitle").textContent = slot ? "Broker " + slot : "Publishing";
    $("brokerDiag").textContent = diag;
    fields.replaceChildren();
    fields.disabled = save.disabled = true;
    cancel.disabled = false;
    result.className = "";
    result.textContent = "Reading settings…";
    dialog.showModal();
    try {
      if (slot && !presets.length) await loadPresets();
      const controls = [];
      for (const [key,title,options,hint] of slot ? broker : publishing) {
        const label = element("label",title), select = Array.isArray(options);
        const input = inputs[key] = element(select ? "select" : "input","");
        input.name = key;
        if (select) {
          for (const option of options) input.add(new Option(option === "none" ? "Disabled" :
            option === "advert" ? "Own adverts only" : option,option));
        } else if (options) Object.assign(input,options);
        else {
          input.type = "checkbox";
          label.className = "check";
        }
        let value = input.type === "password" ? "" : await get(prefix + key);
        if (editing !== session || !dialog.open || !isCurrent()) return;
        if (key === "status") value = value.match(/^msgs: (on|off)/)?.[1];
        if (key === "interval") value = value.split(" ")[0];
        if (key === "preset" && !value) value = "none";
        if (key === "port" && value === "0") value = "";
        if (/^(iata|audience|topic)$/.test(key) && /^\((not set|default:)/.test(value)) value = "";
        if (key === "server" && /[@?#]/.test(value)) {
          // Never display embedded credentials, even if the slot is disabled.
          value = "";
          input.placeholder = "Enter a replacement URL";
        }
        values[key] = value;
        if (!options) {
          if (!["on","off"].includes(value)) throw Error("Unexpected publishing setting.");
          input.checked = value === "on";
          label.prepend(input);
        } else {
          if (select && !options.includes(value)) input.add(new Option(value,value));
          input.value = value;
          label.append(input);
        }
        if (hint) label.append(element("small",hint));
        controls.push(label);
      }
      if (slot) {
        inputs.preset.onchange = () => configure(inputs);
        configure(inputs);
      }
      fields.replaceChildren(...controls);
      fields.disabled = save.disabled = false;
      result.textContent = "";
      fields.querySelector("input,select").focus();
    } catch (error) {
      if (editing === session && isCurrent()) {
        result.className = "error";
        result.textContent = error.message;
      }
    }
  }

  dialog.oninput = () => result.textContent = "";
  dialog.oncancel = event => {
    if (cancel.disabled) event.preventDefault();
  };
  dialog.onclose = () => {
    if (dialog.open) return;
    editing = null;
    fields.replaceChildren();
  };
  bind("observerForm", async () => {
    const {prefix,inputs,values,slot} = editing;
    const changes = new Map();
    for (const [key,input] of Object.entries(inputs)) {
      if (input.disabled) continue;
      let value = input.type === "checkbox" ? (input.checked ? "on" : "off") : input.value;
      if (key === "iata") value = value.toUpperCase();
      if (key === "server" && (/[\s@?#]/.test(value) || value.includes("://") && !/^(mqtts?|wss?):\/\/.+/.test(value))) {
        throw Error("Enter a host or MQTT or WebSocket URL without spaces, credentials or queries.");
      }
      if (key === "port" && !value && (values.port || !inputs.server.value.includes("://"))) throw Error("Enter a port.");
      if (value === values[key]) continue;
      if (input.maxLength > 0 && Companion.byteLength(value) > input.maxLength) {
        throw Error(key + " exceeds " + input.maxLength + " UTF-8 bytes.");
      }
      changes.set(key,value);
    }
    if (!changes.size) return "No changes.";
    const writes = [];
    if (slot) {
      // Each setter reconnects immediately. Prepare new credentials before
      // activating a preset. Only a live custom preset accepts a topic.
      const move = changes.has("server") || changes.has("port");
      const passwordAuth = !inputs.password.disabled && (!inputs.audience.value || inputs.audience.disabled);
      if (passwordAuth && !changes.has("password") && (move || changes.has("preset"))) {
        if (!await confirmAction("The new broker may receive this slot’s saved password. Continue?", "Use saved password") ||
            !isCurrent() || !dialog.open) return;
      }
      // Pause a live slot if an intermediate write could send credentials to
      // the wrong destination or use the wrong port during a server change.
      if ((values.preset === "custom" && move && (changes.has("password") || changes.has("server") && changes.has("port"))) ||
          (changes.has("preset") && changes.has("password") && ["custom","inwmesh","mesh-chaun14"].includes(values.preset))) {
        writes.push(["preset","none"]);
        changes.set("preset",inputs.preset.value);
      }
    }
    for (const [key,value] of changes) if (key !== "preset" && key !== "topic") writes.push([key,value]);
    for (const key of ["preset","topic"]) if (changes.has(key)) writes.push([key,changes.get(key)]);
    fields.disabled = cancel.disabled = true;
    for (const input of fields.querySelectorAll("input[type=password]")) input.value = "";
    result.focus();
    dialog.scrollTop = dialog.scrollHeight;
    try {
      let warning = "";
      for (const [i,[key,value]] of writes.entries()) {
        result.textContent = "Saving " + (i+1) + " of " + writes.length +
          (slot || ["iata","interval"].includes(key) ? " · Restarting bridge…" : "…");
        const reply = await cli("set " + prefix + key + " " + value);
        if (!/^OK\b/.test(reply)) {
          const duplicate = key === "preset" && reply.match(/already assigned to slot (\d)/);
          // Show the radio's reason, except for secrets whose errors could echo the value.
          const reason = /not persisted/.test(reply) ? ". The radio’s storage is full" :
            inputs[key].type !== "password" && /^Err/.test(reply) ? ": " + reply.replace(/^Err(or)?\s*[-:]?\s*/,"") : "";
          throw Error((duplicate ? "Preset already in slot " + duplicate[1] : "Could not save " + key + reason) +
            (i ? ". Earlier changes were saved." : "."));
        }
        if (key === "preset" && reply.includes("(")) warning = reply.slice(reply.indexOf("("));
        if (inputs[key].type !== "password") values[key] = value;
      }
      result.textContent = "Refreshing…";
      await overview();
      if (isCurrent()) {
        dialog.close();
        panel.querySelector("output").textContent = "Saved." + (warning ? " " + warning : "");
        if (slot) $("brokers").children[slot-1].querySelector("button").focus({preventScroll:true});
      }
    } finally {
      if (isCurrent()) fields.disabled = cancel.disabled = false;
    }
  });
}

// MyMesh::handleCommand dispatches CommonRadioPrefs, CommonGpsPrefs, board
// hooks and NodeDiagCLI. USB rescue commands have a separate entry point.
function localCommands(observer) {
  const table = [
    ["ver","Firmware version"], ["board","Board and hardware"], ["memory","Free memory"],
    ["stats-radio-diag","Radio diagnostics"], ["get freq","Frequency in MHz"],
    ["get wifi.status","Wi-Fi connection"], ["get wifi.ip","Wi-Fi address"],
    ["set wifi.pwd ","Change Wi-Fi password"], ["set pin ","Change Bluetooth PIN"],
    ["get web.password","Show web password privately"], ["set web.password ","8–64 UTF-8 bytes · logs you out"],
    ["web.password reset","Generate a password · requires USB to retrieve"],
    ["gps","GPS status"], ["gps fix","Current fix"], ["gps once","Acquire one fix"],
    ["gps once -s","Acquire one fix and sync time"], ["gps on","Enable GPS"], ["gps off","Disable GPS"],
    ["gps period","Read or set the interval in seconds"], ["gps firstfix","Read or set the timeout in seconds"],
    ["gps sync","Sync the clock"], ["gps fix_stats","Fix statistics"], ["gps diag","GPS diagnostics"],
    ["gps guard","Clock protection"], ["gps guard on","Enable clock protection"],
    ["gps guard off","Disable clock protection"], ["gps guard accept","Accept GPS time"],
    ["gps fence","Read or set the radius in meters"], ["gps ref","Reference location"],
    ["set fan.lo ","Fan off temperature in °C"], ["set fan.hi ","Fan on temperature in °C"],
    ["reboot","Restart the radio"], ["poweroff","Power off"], ["shutdown","Power off"]
  ];
  const keys = [
    ["name","Node name"], ...radioKeys, ["adc.multiplier","Battery calibration"],
    ["ble.name","Bluetooth name"], ["buzzer","Buzzer","on off"], ["wifi.ssid","Wi-Fi network"],
    ["tz.offset","UTC offset in hours"], ["radio.fem.rxgain","Front-end RX gain","on off"],
    ["radio.fem.txgain","Front-end TX gain","on off"], ["fan","Cooling fan","auto on off"],
    ["ui.show_clock","Show the clock","0 1"], ["ui.auto_off_delay","Screen timeout in seconds"],
    ["ui.backlight_delay","Backlight timeout in seconds"], ["ui.backlight_on_keys","Light on keypress","0 1"],
    ["ui.backlight_on_msgs","Light on messages","0 1"], ["ui.auto_off_blank","Blank the screen","0 1"],
    ["ui.auto_off_keep_msgs","Keep messages visible","0 1"], ["ui.max_partial","Partial refresh limit"],
    ["ui.nd_name","Show node names","0 1"], ["ui.gps_action","GPS button action","once toggle"]
  ];
  if (!observer) {
    table.push(["set wifi.clear","Erase Wi-Fi settings"]);
    keys.push(["wifi.enabled","Wi-Fi at startup","0 1"]);
    return addSettings(table,keys);
  }

  // CompanionObserver delegates to ObserverCLI. Secret reads stay out of suggestions.
  table.push(["get mqtt.presets","List broker presets"], ["get mqtt.stats","MQTT statistics"],
    ["get mqtt.stacks","Task stack usage"], ["get mqtt.config.valid","Check observer settings"],
    ["get mqtt.ntp.diag","Test time servers"], ["get crash","Last crash report"],
    ["clear crash","Erase the crash report"], ["ping","Ping the gateway"],
    ["get link.status","Network status"], ["get link.diag","Network diagnostics"],
    ["get link.dns","DNS servers"], ["get link.ping","Ping results"],
    ["ota check","Check for updates"], ["ota branch","Release channel"], ["ota update","Install update and restart"],
    ["tls.bundletest ","Test a TLS host"], ["set snmp.community ","Change SNMP community"],
    ["set alert.psk ","Saved alert channel key"]);
  keys.push(["wifi.powersave","Wi-Fi power saving","none min max"], ["wifi.txpower","Wi-Fi TX power"],
    ["timezone","Time zone"], ["timezone.offset","Observer UTC offset in hours"],
    ["snmp","SNMP agent","on off"], ["radio.watchdog","Watchdog timeout in minutes"],
    ["display.flip","Flip the display","on off"], ["display.timeout","Display timeout in seconds"],
    ["mqtt.origin","Observer name"], ["mqtt.iata","Airport code"], ["mqtt.status","Broker status","on off"],
    ["mqtt.packets","Publish packets","on off"], ["mqtt.raw","Publish raw packets","on off"],
    ["mqtt.tx","Publish transmissions","on off advert"], ["mqtt.rx","Publish receptions","on off"],
    ["mqtt.advert.verify","Verify adverts","on off"], ["mqtt.breaker.interval","Retry interval in minutes"],
    ["mqtt.interval","Status interval in minutes"], ["mqtt.neighbors","Collect neighbors","auto on off"],
    ["mqtt.neighbors.interval","Collection interval in hours"], ["mqtt.ntp","Time server"],
    ["mqtt.analyzer.us","US analyzer","on off"], ["mqtt.analyzer.eu","EU analyzer","on off"],
    ["mqtt.owner","Owner public key"], ["mqtt.email","Owner email"],
    ["webconfig.autostart","Saved webconfig preference","on off"],
    ["alert","Saved alert preference","on off"], ["alert.hashtag","Saved alert channel"],
    ["alert.region","Saved alert region"], ["alert.wifi","Wi-Fi alert delay in minutes"],
    ["alert.mqtt","Broker alert delay in minutes"], ["alert.interval","Minimum alert interval in minutes"]);
  for (let i = 1; i <= 6; i++) {
    const slot = "mqtt" + i;
    table.push(["get " + slot + ".diag","Broker diagnostics"], [slot + " recover","Reconnect broker"],
      ["set " + slot + ".password ","Change broker password"], ["set " + slot + ".token ","Change broker token"]);
    for (const key of ["preset","server","port","username","topic","iata","audience","neighbors","filter"]) {
      keys.push([slot + "." + key,"Broker " + i + " " + key]);
    }
  }
  return addSettings(table,keys);
}

// The firmware recognizes a caller-supplied two-byte tag before dispatch.
function localCommand(line) {
  const command = line.replace(/^(?:[\x01-\x7f]{2}|[\u0080-\u07ff])\|/,"");
  const disconnect = /^(set web\.password |web\.password reset$)/.test(command) ? "password" :
    /^(poweroff|shutdown)$/.test(command) ? "poweroff" : command === "reboot" ? "reboot" : null;
  return {command, disconnect, tag:line.slice(0,line.length - command.length)};
}

function setupLocalConsole({link, $, element, confirmAction, isCurrent, observer}) {
  const session = {lines:[], history:[]};
  const actions = [
    ["Read name","get name"], ["Read radio","get radio"],
    observer ? ["Network status","get link.status"] : ["Wi-Fi status","get wifi.status"],
    ["Set TX power","set tx ","Power (dBm)","Use a value supported by this radio."],
    ["Change web password","set web.password ","New password","8–64 UTF-8 bytes. Changing the password logs you out."],
    ["Reboot","reboot"]
  ];
  if (observer) actions.push(["Broker status","get mqtt.status"]);
  const cli = setupConsole({
    form:$("localConsoleForm"), prefix:"local", limit:175, element, confirmAction, actions, active:isCurrent,
    isPrivate:line => /set pin |alert\.hashtag/i.test(line),
    question(line,secret,input) {
      const {command,disconnect} = localCommand(line);
      if (/^set web\.password( |$)/.test(command)) {
        const size = Companion.byteLength(command.slice(17));
        if (size < 8 || size > 64) throw Error("Use 8–64 UTF-8 bytes for the web password.");
        if (input !== input.trim()) throw Error("Remove spaces at the start or end of the password.");
      }
      if (disconnect === "password") return command === "web.password reset" ?
        "Reset the web password and disconnect all sessions? You’ll need USB access to read the new password." :
        "Change the web password and disconnect all sessions? Log in again with the new password.";
      if (disconnect === "poweroff") return "Power off this radio and disconnect all sessions?";
      if (disconnect === "reboot") return "Reboot this radio and disconnect all sessions?";
      if (secret) return command.startsWith("get ") ? "Show the private reply on this screen?" : "Send this private command to your radio?";
      const clearsSetting = /^set (ble\.name|mqtt\.origin|mqtt\d\.(iata|audience|filter)|alert\.region)$/.test(command);
      if (clearsSetting || /^(set (radio |wifi\.|mqtt\d\.preset |mqtt\.analyzer\.)|clear |erase|reset|format|rm |ota update|log erase|mqtt\d recover)/.test(command)) {
        return "Run “" + command + "” on this radio?";
      }
    },
    async send(line,secret,record) {
      const {command,tag} = localCommand(line);
      try {
        const data = Companion.cmd.localCli(line);
        record();
        cli.busy("Sending to this radio…");
        const frame = await link.request(data,29);
        if (!isCurrent() || !frame) return;
        const body = frame.body.startsWith(tag) ? frame.body.slice(tag.length) : frame.body;
        const reply = body.replace(/^>\s?/,"");
        if (secret && command.startsWith("get ") && body.startsWith("> ")) {
          const dialog = $("privateReply"), value = dialog.querySelector("code");
          value.textContent = reply;
          dialog.onclose = () => {
            value.textContent = "";
            if (isCurrent()) cli.focus();
          };
          dialog.showModal();
          return cli.reply(session,"Private reply shown separately.");
        }
        cli.reply(session,reply,secret);
      } catch (error) {
        if (isCurrent()) cli.echo(session,error.message,"error");
      } finally {
        if (isCurrent()) {
          cli.busy("");
          if (document.activeElement === document.body && matchMedia("(pointer:fine)").matches) cli.focus();
        }
      }
    }
  });
  cli.select(session,{
    title:() => "Local radio · " + $("node").textContent, table:localCommands(observer), firmware:"board and firmware",
    about:"ver / board            Firmware and hardware",
    examples:["gps                    GPS status",
      observer ? "get link.status        Active network and IP" : "get wifi.status        Wi-Fi connection"]
  });
  cli.show();
}
