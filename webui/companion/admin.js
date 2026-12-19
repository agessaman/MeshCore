"use strict";

function setupAdmin({link, $, element, contacts, resolveHash, stamp}) {
  const {cmd} = Companion;
  const sessions = new Map();
  const role = bits => ["Guest", "Read only", "Read/write", "Admin"][bits & 3];
  const titles = {status:"Status", telemetry:"Telemetry", neighbours:"Neighbours", acl:"Access list"};
  const actions = [
    ["Custom command", "", "Command", "For example, get name or ver"],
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
  let current, pending, closed = false;
  let sequence = crypto.getRandomValues(new Uint16Array(1))[0];
  quick.replaceChildren(...actions.map(([label],i) => new Option(label,i)));

  function choose() {
    const [,start,label,hint] = actions[quick.value];
    $("argument").hidden = command.disabled = !label;
    $("commandLabel").textContent = label || "";
    $("commandHint").textContent = hint || "";
    command.value = "";
    command.type = start === "password " ? "password" : "text";
    command.maxLength = 157;
  }
  quick.onchange = choose;

  function select(contact) {
    $("admin").hidden = !contact;
    if (contact?.key === current?.key) return;
    current = null;
    $("remotePassword").value = "";
    quick.value = "0";
    choose();
    if (!contact) return;
    if (!sessions.has(contact.key)) sessions.set(contact.key, {key:contact.key, panel:"status", reports:{}, lines:[]});
    current = sessions.get(contact.key);
    $("remoteTarget").textContent = (contact.name || "Remote node") + " · " + contact.key.slice(0,12);
    draw();
    $("admin").scrollTop = 0;
  }

  function draw() {
    if (!current || closed) return;
    const {key,login,panel,lines,reports,error,notice} = current;
    const room = contacts.get(key)?.type === 3;
    result.className = !pending && error ? "error" : "";
    result.textContent = pending ? pending.label : error || notice || "";
    for (const button of $("admin").querySelectorAll("button")) button.disabled = !!pending;
    $("remoteLogin").hidden = !!login;
    $("remoteTools").hidden = !login;
    if (!login) {
      $("transcript").replaceChildren();
      $("reportRows").replaceChildren();
      return;
    }
    $("access").textContent = (login.admin ? "Admin" : role(login.permissions)) + " · " + key.slice(0,12);
    for (const button of panels) {
      const name = button.dataset.panel;
      button.hidden = (room && name === "neighbours") || (!login.admin && (name === "acl" || name === "cli"));
      button.setAttribute("aria-pressed", name === panel);
    }
    $("report").hidden = panel === "cli";
    $("consoleForm").hidden = panel !== "cli";
    if (panel === "cli") {
      const log = $("transcript");
      log.replaceChildren(...lines.map(([text,style]) => element("div",text,style)));
      log.scrollTop = log.scrollHeight;
      return;
    }
    const report = reports[panel];
    $("reportName").textContent = titles[panel];
    $("refreshRemote").setAttribute("aria-label","Refresh " + titles[panel].toLowerCase());
    $("reportRows").replaceChildren();
    $("moreNeighbours").hidden = !report?.more;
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
  };

  // Reserve one remote transaction across contacts without blocking local commands or message drains.
  async function send(make, expected, apply, token) {
    if (pending || !current || closed) return;
    const session = current, key = session.key, contact = contacts.get(key);
    session.error = session.notice = "";
    const name = contact.name || key.slice(0,12);
    const focus = document.activeElement;
    try {
      if ([...contacts.keys()].some(k => k !== key && k.startsWith(key.slice(0,12)))) {
        throw Error("Two contacts share this key prefix. Cannot identify replies safely.");
      }
      const data = make(key);
      if (!data) return;
      pending = {label:"Sending to " + name + "…"};
      draw();
      const sent = await link.request(data, expected === 0 ? 0 : 6);
      if (closed) return;
      if (expected != null && expected !== 0) {
        const minimum = sent.flood || contact.path === 255 ? 30 : 10 + (contact.path & 63)*2;
        const seconds = Math.min(180,Math.ceil(Math.max(sent.timeout/800, minimum)));
        pending.label = "Waiting for " + name + " · up to " + seconds + " s";
        draw();
        const frame = await new Promise((resolve,reject) => {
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
        apply(session,frame,contact);
      } else apply(session);
    } catch (error) {
      session.error = error.message;
    } finally {
      clearTimeout(pending?.timer);
      pending = null;
      draw();
      if (current === session && !closed && document.activeElement === document.body) {
        const next = session.login ? panels.find(button => button.dataset.panel === session.panel) : $("remotePassword");
        (focus?.offsetWidth ? focus : next).focus({preventScroll:true});
      }
    }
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
    const previous = more ? reports.neighbours.rows : [];
    const [make,code] = {
      status:[cmd.status,0x87], telemetry:[cmd.remoteTelemetry,0x8b],
      neighbours:[key => cmd.neighbours(key,previous.length),0x8c], acl:[cmd.acl,0x8c]
    }[panel];
    send(make,code,(session,frame,contact) => {
      const report = {time:Math.floor(Date.now()/1000)};
      if (panel === "status") report.columns = statusColumns(Companion.remoteStatus(frame.data,contact.type === 3));
      if (panel === "telemetry") report.rows = frame.readings;
      if (panel === "acl") report.rows = Companion.acl(frame.data).map(row =>
        [resolveHash(row.prefix),role(row.permissions) + " (" + row.permissions + ")"]);
      if (panel === "neighbours") {
        const {rows,total} = Companion.neighbours(frame.data);
        report.total = total;
        report.rows = previous.concat(rows.map(row => [resolveHash(row.prefix),row.snr + " dB · " + row.age + " s ago"]));
        report.more = rows.length > 0 && report.rows.length < total;
      }
      session.reports[panel] = report;
    });
  }
  $("refreshRemote").onclick = () => refresh(false);
  $("moreNeighbours").onclick = () => refresh(true);

  $("consoleForm").onsubmit = event => {
    event.preventDefault();
    if (!current?.login?.admin || pending) return;
    const [,start] = actions[quick.value];
    const value = command.disabled ? "" : command.value.trim();
    const line = start + value;
    const secret = /password|passwd|prv\.key/i.test(line);
    const restart = /^reboot\b/.test(line);
    const token = (++sequence % 1296).toString(36).padStart(2,"0") + "|";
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
      if ((restart || secret || /^set (radio |repeat off)/.test(line)) &&
        !confirm("Send " + (secret ? "this private command" : line) + " to " + $("remoteTarget").textContent + "?")) return;
      const data = cmd.cli(key.slice(0,12),Math.floor(Date.now()/1000),token + line);
      command.value = "";
      current.lines.push([secret ? "Private command" : line,"prompt"]);
      current.lines = current.lines.slice(-99);
      return data;
    }, restart ? null : "cli",(session,frame) => {
      const reply = frame?.body.slice(3).replace(/^> /,"");
      const error = /^(err|unknown|invalid|fail)/i.test(reply);
      const text = restart ? "Reboot sent. The node won’t confirm it." :
        /^password now: /i.test(reply) ? "Password changed." :
        secret ? (error ? "Private command failed." : "Private reply hidden.") : reply;
      session.lines.push([text,error ? "error" : ""]);
    },token);
  };

  return {
    select,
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
