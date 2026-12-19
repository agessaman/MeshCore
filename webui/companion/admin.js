"use strict";

function remoteCommands(room) {
  const table = [
    ["ver","Firmware version"], ["board","Board and hardware"], ["clock","Device time in UTC"],
    ["clock sync","Sync to the companion clock"], ["time ","Set time in epoch seconds"],
    ["memory","Free memory"], ["power","Power status"], ["region","Configured region"],
    ["advert","Send a flood advert"], ["advert.zerohop","Send a local advert"],
    ["neighbors","Recently heard nodes"], ["neighbor.remove ","Remove a neighbor by public key"],
    ["discover.neighbors","Ask nearby repeaters to respond"], ["discover.scopes","Collect neighbor scopes"],
    ["setperm ","Public key and permissions"], ["password ","Change admin password"],
    ["set guest.password ","Change guest password"], ["set ro.password ","Change read-only password"],
    ["tempradio ","Temporary radio settings (MHz,kHz,SF,CR,minutes)"], ["clear stats","Reset counters"],
    ["sensor list","List sensor settings"], ["sensor get ","Read a sensor setting by key"],
    ["sensor set ","Sensor key and value"], ["gps on","Enable GPS"], ["gps off","Disable GPS"],
    ["gps sync","Sync time and location"], ["gps setloc","Save GPS location"],
    ["powersaving","Power saving mode"], ["powersaving on","Enable power saving"], ["powersaving off","Disable power saving"],
    ["log start","Start packet logging"], ["log stop","Stop packet logging"], ["log erase","Erase packet logs"],
    ["get public.key","Node public key"], ["get role","Node role"], ["get freq","Frequency in MHz"],
    ["get mqtt.status","Broker connections"], ["ping","Ping the gateway"], ["ota check","Check for updates"],
    ["ota branch","Release channel"], ["ota update","Install update and restart"],
    ["reboot","Restart the node"], ["clkreboot","Reset clock and restart"],
    ["poweroff","Power off"], ["shutdown","Power off"]
  ];
  if (room) table.push(["room.post ","Post a system message"]);
  const keys = [
    ["name","Node name"], ["lat","Latitude"], ["lon","Longitude"], ["owner.info","Owner information"],
    ["radio","MHz,kHz,SF,CR"], ["tx","TX power in dBm"], ["af","Airtime factor"],
    ["dutycycle","Duty cycle percent"], ["cad","Listen before transmit","on off"],
    ["radio.rxgain","Boost RX gain","on off"], ["rxdelay","RX delay base"],
    ["txdelay","Flood TX delay"], ["direct.txdelay","Direct TX delay"], ["int.thresh","Interference threshold"],
    ["agc.reset.interval","AGC reset interval in seconds"], ["multi.acks","Extra acknowledgments"],
    ["path.hash.mode","Path hash mode","0 1 2"], ["advert.interval","Local advert interval in minutes"],
    ["flood.advert.interval","Flood advert interval in hours"], ["advert.loc","Advert location","none prefs share"],
    ["allow.read.only","Read-only access","on off"], ["adc.multiplier","Battery calibration"]
  ];
  if (!room) keys.push(["repeat","Repeat traffic","on off"], ["flood.max","Flood hop limit"],
    ["flood.max.advert","Advert hop limit"], ["flood.max.unscoped","Unscoped hop limit"],
    ["loop.detect","Loop detection","off minimal moderate strict"]);
  for (const [key,note,values] of keys) {
    table.push(["get " + key,note]);
    for (const value of (values || "").split(" ")) table.push(["set " + key + " " + value,note]);
  }
  return table;
}

function setupAdmin({link, $, element, contacts, resolveHash, stamp, confirmAction}) {
  const {cmd} = Companion;
  const sessions = new Map();
  const role = bits => ["Guest", "Read only", "Read/write", "Admin"][bits & 3];
  const titles = {status:"Status", telemetry:"Telemetry", neighbors:"Neighbors", acl:"Access list", about:"About"};
  const actions = [
    ["Quick actions", "", "Command", "Tab to complete · ↑ ↓ for history · Esc to dismiss"],
    ["Change name", "set name ", "Node name", "Up to 31 UTF-8 bytes"],
    ["Change radio", "set radio ", "MHz, kHz, SF, CR", "For example, 915.125,62.5,8,5. Reboot to apply."],
    ["Set TX power", "set tx ", "Power (dBm)", "Use a value supported by the remote radio."],
    ["Set advert interval", "set advert.interval ", "Minutes", "60–240 in steps of 2, or 0 to turn off"],
    ["Set flood limit", "set flood.max ", "Maximum hops", "0–64"],
    ["Enable repeat", "set repeat on"],
    ["Disable repeat", "set repeat off"],
    ["Change admin password", "password ", "New password", "Up to 15 UTF-8 bytes"],
    ["Send advert", "advert"],
    ["Reboot", "reboot"]
  ];
  const quick = $("quick"), command = $("command"), result = $("remoteResult");
  const panels = [...$("remotePanels").children];
  const log = $("transcript"), suggestions = $("suggestions"), status = $("cliStatus");
  const nearEnd = () => log.scrollTop + log.clientHeight >= log.scrollHeight - 24;
  const privateLine = line => /password|passwd|prv\.key|\.pwd|\.pass|\.secret|\.token|\.psk|snmp\.community/i.test(line);
  let table, matches = [], selected = -1, position = -1, draft = "";
  let current, pending, closed = false;
  let sequence = crypto.getRandomValues(new Uint16Array(1))[0];
  const nextToken = () => (++sequence % 1296).toString(36).padStart(2,"0") + "|";
  quick.replaceChildren(...actions.map(([label],i) => new Option(label,i)));

  function choose() {
    const pinned = nearEnd();
    const [,start,label,hint] = actions[quick.value];
    $("commandPrefix").textContent = start;
    command.disabled = !!pending || !label;
    command.setAttribute("aria-label",label || "Command");
    command.placeholder = start ? label || "" : "type a command";
    $("commandHint").textContent = hint || "Press run to send this command.";
    command.value = draft = "";
    command.type = start === "password " ? "password" : "text";
    if (start) {
      for (const attr of ["role","aria-controls","aria-autocomplete","aria-expanded"]) command.removeAttribute(attr);
    } else {
      command.setAttribute("role","combobox");
      command.setAttribute("aria-controls","suggestions");
      command.setAttribute("aria-autocomplete","list");
    }
    position = -1;
    hideSuggestions();
    if (pinned) log.scrollTop = log.scrollHeight;
  }
  quick.onchange = () => {
    choose();
    (command.disabled ? $("cliRun") : command).focus();
  };

  function select(contact) {
    $("admin").hidden = !contact;
    if (contact) $("remoteTarget").textContent = (contact.name || "Remote node") + " · " + contact.key.slice(0,12);
    if (contact?.key === current?.key) return;
    current = null;
    log.replaceChildren();
    status.textContent = "";
    $("remotePassword").value = "";
    quick.value = "0";
    choose();
    if (!contact) return;
    const room = contact.type === 3;
    table = remoteCommands(room);
    for (const option of quick.options) option.hidden = room && /^set (repeat|flood)/.test(actions[option.value][1]);
    if (!sessions.has(contact.key)) sessions.set(contact.key, {key:contact.key, panel:"status", reports:{}, lines:[], history:[]});
    current = sessions.get(contact.key);
    draw();
    if (current.panel === "cli") showConsole();
    $("admin").scrollTop = 0;
  }

  function draw() {
    if (!current || closed) return;
    const {key,login,panel,reports,error,notice} = current;
    const room = contacts.get(key)?.type === 3;
    result.className = !pending && error ? "error" : "";
    result.textContent = pending ? pending.label : error || notice || "";
    for (const button of $("admin").querySelectorAll("button")) button.disabled = !!pending;
    $("remoteLogin").hidden = !!login;
    $("remoteTools").hidden = !login;
    if (!login) {
      $("consoleForm").hidden = true;
      $("transcript").replaceChildren();
      $("reportRows").replaceChildren();
      return;
    }
    $("access").textContent = (login.admin ? "Admin" : role(login.permissions)) + " · " + key.slice(0,12);
    for (const button of panels) {
      const name = button.dataset.panel;
      button.hidden = (room && name === "neighbors") || (name === "about" && (room || !(login.level >= 2))) ||
        (!login.admin && (name === "acl" || name === "cli"));
      button.setAttribute("aria-pressed", name === panel);
    }
    $("report").hidden = panel === "cli";
    $("consoleForm").hidden = panel !== "cli";
    if (panel === "cli") {
      quick.disabled = !!pending;
      command.disabled = !!pending || !actions[quick.value][2];
      consoleStatus(pending?.label || "");
      return;
    }
    const report = reports[panel];
    $("reportName").textContent = titles[panel];
    $("refreshRemote").setAttribute("aria-label","Refresh " + titles[panel].toLowerCase());
    $("reportRows").replaceChildren();
    $("moreNeighbors").hidden = !report?.more;
    $("reportTime").textContent = report ? "Updated " + stamp(report.time) +
      (report.total !== undefined ? " · " + report.rows.length + " of " + report.total : "") +
      (report.columns || report.rows.length ? "" : " · No entries") :
      "Choose Refresh to request " + titles[panel].toLowerCase() + " from this node.";
    if (!report) return;
    for (const [heading,rows] of report.columns || [["",report.rows]]) {
      const column = element("div","");
      if (heading) column.append(element("h4",heading));
      const list = element("dl","");
      for (const [label,value] of rows) list.append(element("dt",label),element("dd",value));
      column.append(list);
      $("reportRows").append(column);
    }
  }

  for (const button of panels) button.onclick = () => {
    current.panel = button.dataset.panel;
    current.error = current.notice = "";
    draw();
    if (current.panel === "cli") {
      showConsole();
      if (matchMedia("(pointer:fine)").matches) (command.disabled ? quick : command).focus();
    }
  };

  // Reserve one remote transaction across contacts without blocking local commands or message drains.
  async function exchange(contact, make, expected, token, progress) {
    if (pending) throw Error("Wait for the current remote request to finish.");
    if (closed) throw Error("Radio disconnected.");
    const {key} = contact;
    const name = contact.name || key.slice(0,12);
    if ([...contacts.keys()].some(k => k !== key && k.startsWith(key.slice(0,12)))) {
      throw Error("Two contacts share this key prefix. Cannot identify replies safely.");
    }
    const data = make(key);
    pending = {label:"Sending to " + name + "…"};
    try {
      progress?.(pending.label);
      draw();
      const sent = await link.request(data, expected === 0 ? 0 : 6);
      if (closed) throw Error("Radio disconnected.");
      if (expected != null && expected !== 0) {
        const minimum = sent.flood || contact.path === 255 ? 30 : 10 + (contact.path & 63)*2;
        const seconds = Math.min(180,Math.ceil(Math.max(sent.timeout/800, minimum)));
        pending.label = "Waiting for " + name + " · up to " + seconds + " s";
        progress?.(pending.label);
        draw();
        return await new Promise((resolve,reject) => {
          pending.reject = reject;
          pending.timer = setTimeout(() => reject(Error("No reply after " + seconds + " s. Check the path and access, then try again.")), seconds*1000);
          pending.receive = frame => {
            if (token) {
              if (frame.type === 1 && frame.id === key.slice(0,12) && frame.body?.startsWith(token)) resolve(frame);
            } else if (expected === 0x8c) {
              if (frame.code === expected && frame.tag === sent.ack) resolve(frame);
            } else if (frame.prefix === key.slice(0,12)) {
              if (frame.code === expected) resolve(frame);
              else if (expected === 0x85 && frame.code === 0x86) reject(Error("Login rejected. Check the password and try again."));
            }
          };
        });
      }
    } finally {
      clearTimeout(pending.timer);
      pending = null;
      if (progress) draw();
    }
  }

  async function send(make, expected, apply, token) {
    if (pending || !current || closed) return;
    const session = current, contact = contacts.get(session.key);
    session.error = session.notice = "";
    const focus = document.activeElement;
    try {
      const frame = await exchange(contact,make,expected,token);
      if (!closed) apply(session,frame,contact);
    } catch (error) {
      session.error = error.message;
      if (token) echo(session,error.message,"error");
    } finally {
      draw();
      if (current === session && !closed && document.activeElement === document.body) {
        const next = session.login ? panels.find(button => button.dataset.panel === session.panel) : $("remotePassword");
        if (token && !command.disabled && matchMedia("(pointer:fine)").matches) command.focus({preventScroll:true});
        else (focus?.offsetWidth ? focus : next).focus({preventScroll:true});
      }
    }
  }

  async function fetchName(contact, progress) {
    const login = sessions.get(contact.key)?.login;
    if (login && (contact.type === 3 || !(login.level >= 2))) {
      if (!login.admin) throw Error("This node requires an admin login to read its name.");
      const token = nextToken();
      const frame = await exchange(contact, key =>
        cmd.cli(key.slice(0,12),Math.floor(Date.now()/1000),token + "get name"), "cli", token, progress);
      if (!frame.body.startsWith(token + "> ")) throw Error("The node did not return a name.");
      return {name:frame.body.slice(token.length + 2)};
    }
    if (contact.type !== 2) throw Error("Log in as an admin to fetch a room name.");
    const frame = await exchange(contact, login ? cmd.owner : () => cmd.anonOwner(contact), 0x8c, null, progress);
    return Companion.ownerInfo(frame.data,!login);
  }

  $("remoteLogin").onsubmit = event => {
    event.preventDefault();
    send(key => {
      const password = $("remotePassword").value;
      $("remotePassword").value = "";
      return cmd.login(key,password);
    }, 0x85, (session,login) => {
      session.login = login;
      session.panel = "status";
    });
  };
  $("remoteLogout").onclick = () => send(cmd.logout,0,session => {
    session.login = null;
    session.reports = {};
    session.lines = [];
    session.history = [];
    session.notice = "Login forgotten here. The node’s access list is unchanged.";
    if (current === session) choose();
  });

  function statusColumns(s) {
    const radio = [
      ["Battery", (s.mv/1000).toFixed(3) + " V"], ["Uptime", Math.floor(s.uptime/3600) + " h " + Math.floor(s.uptime/60)%60 + " min"],
      ["TX queue",s.queue], ["Noise floor",s.noise + " dBm"], ["Last RSSI",s.rssi + " dBm"], ["Last SNR",s.snr + " dB"],
      ["TX airtime",s.txAir + " s"]
    ];
    if (s.rxAir !== undefined) radio.push(["RX airtime",s.rxAir + " s"]);
    const packets = [["Received",s.received], ["Sent",s.sent], ["Flood RX / TX",s.rxFlood + " / " + s.txFlood],
      ["Direct RX / TX",s.rxDirect + " / " + s.txDirect], ["Error flags","0x" + s.errors.toString(16)]];
    if (s.directDups !== undefined) packets.push(["Duplicates (flood / direct)",s.floodDups + " / " + s.directDups]);
    if (s.rxErrors !== undefined) packets.push(["Receive errors",s.rxErrors]);
    if (s.posted !== undefined) packets.push(["Posts / pushes",s.posted + " / " + s.pushes]);
    return [["Device and radio",radio],["Packets",packets]];
  }

  function refresh(more) {
    const {panel,reports} = current;
    const previous = more ? reports.neighbors.rows : [];
    const [make,code] = {
      status:[cmd.status,0x87], telemetry:[cmd.remoteTelemetry,0x8b], about:[cmd.owner,0x8c],
      neighbors:[key => cmd.neighbors(key,previous.length),0x8c], acl:[cmd.acl,0x8c]
    }[panel];
    send(make,code,(session,frame,contact) => {
      const report = {time:Math.floor(Date.now()/1000)};
      if (panel === "status") report.columns = statusColumns(Companion.remoteStatus(frame.data,contact.type === 3));
      if (panel === "telemetry") report.rows = frame.readings;
      if (panel === "about") {
        const {firmware,name,owner} = Companion.ownerInfo(frame.data);
        report.rows = [["Firmware",firmware], ["Name",name], ["Owner info",owner || "None provided"]];
      }
      if (panel === "acl") report.rows = Companion.acl(frame.data).map(row =>
        [resolveHash(row.prefix),role(row.permissions) + " (" + row.permissions + ")"]);
      if (panel === "neighbors") {
        const {rows,total} = Companion.neighbors(frame.data);
        report.total = total;
        report.rows = previous.concat(rows.map(row => [resolveHash(row.prefix),row.snr + " dB · " + row.age + " s ago"]));
        report.more = rows.length > 0 && report.rows.length < total;
      }
      session.reports[panel] = report;
    });
  }
  $("refreshRemote").onclick = () => refresh(false);
  $("moreNeighbors").onclick = () => refresh(true);

  function consoleStatus(text) {
    const pinned = nearEnd();
    status.textContent = text;
    if (pinned) log.scrollTop = log.scrollHeight;
  }

  function echo(session, text, style) {
    session.lines.push([text,style]);
    if (session.lines.length > 400) session.lines.shift();
    if (session !== current || session.panel !== "cli") return;
    const atEnd = nearEnd();
    log.append(element("div",text,style));
    if (log.childElementCount > 400) log.firstChild.remove();
    if (atEnd) log.scrollTop = log.scrollHeight;
  }

  function showConsole() {
    log.replaceChildren(...current.lines.map(([text,style]) => element("div",text,style)));
    if (!current.lines.length) {
      echo(current,"MeshCore · " + (contacts.get(current.key).type === 3 ? "Room Server" : "Repeater") +
        " · " + $("remoteTarget").textContent,"sys");
      echo(current,"Type help for a summary, or a prefix and Tab to complete.","sys");
    }
    log.scrollTop = log.scrollHeight;
  }

  function help() {
    echo(current,"help","prompt");
    echo(current,[
      "ver / board / clock    Firmware, hardware and time",
      "get <key>              Read a setting",
      "set <key> <value>      Change a setting",
      "advert                 Send a flood advert",
      contacts.get(current.key).type === 3 ? "room.post <text>       Post a system message" :
        "neighbors              Show nearby nodes",
      "clear                  Clear this console"
    ].join("\n"),"reply");
    echo(current,table.length + " completions. Available commands depend on the remote firmware.","sys");
    log.scrollTop = log.scrollHeight;
    command.focus();
  }
  function clear() {
    current.lines = [];
    status.textContent = "";
    hideSuggestions();
    showConsole();
    command.focus();
  }
  $("cliHelp").onclick = help;
  $("cliClear").onclick = clear;
  $("cliCopy").onclick = async () => {
    const session = current;
    const text = session.lines.map(([line,style]) => (style === "prompt" ? "> " : "") + line).join("\n");
    try {
      if (navigator.clipboard?.writeText) await navigator.clipboard.writeText(text);
      else {
        // Radios serve plain HTTP, where the async clipboard API may be unavailable.
        const field = element("textarea",text,"sr");
        document.body.append(field);
        try {
          field.select();
          if (!document.execCommand("copy")) throw Error();
        } finally {
          field.remove();
          $("cliCopy").focus();
        }
      }
      if (session === current && !pending) consoleStatus("Console copied.");
    } catch {
      if (session === current && !pending) consoleStatus("Copy unavailable. Select the output to copy it.");
    }
  };

  function hideSuggestions() {
    matches = [];
    selected = -1;
    suggestions.hidden = true;
    suggestions.replaceChildren();
    if (quick.value === "0") command.setAttribute("aria-expanded","false");
    command.removeAttribute("aria-activedescendant");
  }

  function suggest() {
    hideSuggestions();
    position = -1;
    const query = command.value.trimStart().toLowerCase();
    if (!query || quick.value !== "0") return;
    matches = table.filter(([line]) => line.startsWith(query));
    const count = matches.length ? query.length : 0;
    if (!count && !/^set\s+\S+\s/.test(query)) {
      const parts = query.trim().split(/\s+/);
      matches = table.filter(([line]) => parts.every(part => line.includes(part)));
    }
    if (!matches.length || (matches.length === 1 && matches[0][0] === query)) return hideSuggestions();
    for (const [i,[line,note]] of matches.entries()) {
      const row = element("div",""), label = element("b","");
      row.id = "suggest-" + i;
      row.setAttribute("role","option");
      row.setAttribute("aria-selected","false");
      label.append(element("strong",line.slice(0,count)),line.slice(count));
      row.append(label,element("small",note));
      row.onclick = () => accept(line);
      suggestions.append(row);
    }
    suggestions.hidden = false;
    suggestions.scrollTop = 0;
    command.setAttribute("aria-expanded","true");
  }

  function accept(line) {
    command.value = line;
    command.focus();
    suggest();
  }
  suggestions.onmousedown = event => event.preventDefault();
  command.onblur = hideSuggestions;
  command.onpaste = event => {
    if (/[\r\n]/.test(event.clipboardData?.getData("text").trim())) {
      event.preventDefault();
      consoleStatus("Paste one command at a time.");
    }
  };
  command.oninput = () => {
    status.textContent = "";
    suggest();
  };
  command.onkeydown = event => {
    if (event.isComposing) return;
    const key = event.key;
    if (key === "Escape") {
      if (suggestions.hidden) {
        command.value = "";
        position = -1;
      }
      hideSuggestions();
    } else if (key === "Tab" && matches.length && !event.shiftKey) {
      let common = matches[0][0];
      for (const [line] of matches) while (!line.startsWith(common)) common = common.slice(0,-1);
      const next = selected >= 0 ? matches[selected][0] :
        common.length > command.value.length ? common : matches[0][0];
      accept(next);
    } else if (key === "Enter" && selected >= 0) {
      accept(matches[selected][0]);
    } else if ((key === "ArrowUp" || key === "ArrowDown") && quick.value === "0") {
      const step = key === "ArrowDown" ? 1 : -1;
      if (matches.length) {
        const rows = suggestions.children;
        rows[selected]?.setAttribute("aria-selected","false");
        selected = selected < 0 ? (step > 0 ? 0 : rows.length - 1) : (selected + step + rows.length) % rows.length;
        rows[selected].setAttribute("aria-selected","true");
        command.setAttribute("aria-activedescendant",rows[selected].id);
        rows[selected].scrollIntoView({block:"nearest"});
      } else if (current.history.length) {
        if (position < 0) {
          if (step > 0 || privateLine(command.value)) return;
          draft = command.value;
          position = current.history.length;
        }
        position = Math.max(0,position + step);
        if (position === current.history.length) position = -1;
        command.value = position < 0 ? draft : current.history[position];
        command.setSelectionRange(command.value.length,command.value.length);
      }
    } else if (key.toLowerCase() === "l" && event.ctrlKey) clear();
    else return;
    event.preventDefault();
  };

  $("consoleForm").onsubmit = async event => {
    event.preventDefault();
    if (!current?.login?.admin || pending) return;
    hideSuggestions();
    const [,start] = actions[quick.value];
    const value = command.disabled ? "" : command.value.trim();
    const line = start + value;
    const secret = privateLine(line);
    const restart = /^(reboot|clkreboot|poweroff|shutdown)/.test(line);
    if (["help","?","clear","cls"].includes(line)) {
      command.value = "";
      position = -1;
      return line === "help" || line === "?" ? help() : clear();
    }
    if (restart || secret || /^(set (radio |repeat off|freq |wifi\.ssid )|tempradio |ota update|log erase|setperm )/.test(line)) {
      const session = current;
      const question = "Send " + (secret ? "this private command" : line) + " to " + $("remoteTarget").textContent + "?";
      if (!await confirmAction(question,"Send command") || closed || session !== current || pending) return;
    }
    const token = nextToken();
    send(key => {
      if (line.length < 2 || line.endsWith(" ")) throw Error("Enter a command or value.");
      const size = new TextEncoder().encode(value).length;
      if (/^password /.test(line) && new TextEncoder().encode(line.slice(9)).length > 15) throw Error("Password exceeds 15 UTF-8 bytes.");
      if (start === "password " && command.value !== value) throw Error("Remove spaces at the start or end of the password.");
      if (start === "set name " && size > 31) throw Error("Name exceeds 31 UTF-8 bytes.");
      if (start === "set radio ") {
        const [freq,bw] = value.split(",").map(Number);
        if (!/^\d+(\.\d+)?,\d+(\.\d+)?,([5-9]|1[0-2]),[5-8]$/.test(value) ||
          freq < 150 || freq > 2500 || bw < 7 || bw > 500) throw Error("Check frequency, bandwidth, SF and coding rate.");
      }
      if (["set tx ","set flood.max ","set advert.interval "].includes(start)) {
        const n = Number(value);
        if (!/^-?\d+$/.test(value) || (start === "set tx " ? n < -128 || n > 127 :
          start === "set flood.max " ? n < 0 || n > 64 : n !== 0 && (n < 60 || n > 240 || n % 2))) {
          throw Error("Check the value and try again.");
        }
      }
      const data = cmd.cli(key.slice(0,12),Math.floor(Date.now()/1000),token + line);
      command.value = draft = "";
      position = -1;
      if (!secret && current.history.at(-1) !== line) {
        current.history.push(line);
        if (current.history.length > 60) current.history.shift();
      }
      echo(current,secret ? "Private command" : line,"prompt");
      return data;
    }, restart ? null : "cli",(session,frame) => {
      const reply = frame?.body.slice(3).replace(/^>\s?/,"");
      const error = /^\s*(err|unknown|invalid|fail)/i.test(reply);
      const text = restart ? (/^(poweroff|shutdown)/.test(line) ? "Shutdown" : "Reboot") + " sent. The node won’t confirm it." :
        /^password now: /i.test(reply) ? "Password changed." :
        secret ? (error ? "Private command failed." : "Private reply hidden.") : reply || "No output.";
      echo(session,text,error ? "error" : "reply");
    },token);
  };

  return {
    select, fetchName,
    loginFor:key => sessions.get(key)?.login,
    forget(key) {
      if (current?.key === key) select(null);
      sessions.delete(key);
    },
    receive:frame => pending?.receive?.(frame),
    close() {
      if (closed) return;
      closed = true;
      pending?.reject?.(Error("Radio disconnected."));
      sessions.clear();
      select(null);
      $("transcript").replaceChildren();
      $("reportRows").replaceChildren();
    }
  };
}
