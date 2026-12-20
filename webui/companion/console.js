"use strict";

const radioKeys = [
  ["radio","MHz,kHz,SF,CR"], ["tx","TX power in dBm"], ["af","Airtime factor"],
  ["dutycycle","Duty cycle percent"], ["cad","Listen before transmit","on off"],
  ["radio.rxgain","Boost RX gain","on off"], ["rxdelay","RX delay base"],
  ["txdelay","Flood TX delay"], ["direct.txdelay","Direct TX delay"], ["int.thresh","Interference threshold"],
  ["agc.reset.interval","AGC reset interval in seconds"], ["multi.acks","Extra acknowledgments"],
  ["path.hash.mode","Path hash mode","0 1 2"]
];

function addSettings(table, keys) {
  for (const [key,note,values] of keys) {
    table.push(["get " + key,note]);
    for (const value of (values || "").split(" ")) table.push(["set " + key + " " + value,note]);
  }
  return table;
}

function setupConsole({form, prefix = "", limit, element, confirmAction, actions, active, question, send, isPrivate}) {
  const fields = {};
  const content = document.getElementById("consoleTemplate").content.cloneNode(true);
  for (const field of content.querySelectorAll("[id]")) {
    fields[field.id] = field;
    if (prefix) field.id = prefix + field.id[0].toUpperCase() + field.id.slice(1);
  }
  form.replaceChildren(content);
  const {quick, command, transcript:log, suggestions, cliStatus:status} = fields;
  command.setAttribute("aria-describedby",fields.commandHint.id);
  command.maxLength = limit;
  actions = [
    ["Quick actions", "", "Command", "Tab to complete · ↑ ↓ for history · Esc to dismiss"],
    ["Change name", "set name ", "Node name", "Up to 31 UTF-8 bytes"],
    ["Change radio", "set radio ", "MHz, kHz, SF, CR", "For example, 915.125,62.5,8,5. Reboot to apply."],
    ...actions
  ];
  const nearEnd = () => log.scrollTop + log.clientHeight >= log.scrollHeight - 24;
  const privateLine = line => /password|passwd|prv\.key|\.pwd|\.pass|\.secret|\.token|\.psk|snmp\.community/i.test(line) || isPrivate?.(line);
  let current, config, pending = false, matches = [], selected = -1, position = -1, draft = "";
  quick.replaceChildren(...actions.map(([label],i) => new Option(label,i)));

  function choose() {
    const pinned = nearEnd();
    const [,start,label,hint] = actions[quick.value];
    fields.commandPrefix.textContent = start;
    command.disabled = !!pending || !label;
    command.setAttribute("aria-label",label || "Command");
    command.placeholder = start ? label || "" : "type a command";
    fields.commandHint.textContent = hint || "Press run to send this command.";
    command.value = draft = "";
    command.type = privateLine(start) ? "password" : "text";
    if (start) {
      for (const attr of ["role","aria-controls","aria-autocomplete","aria-expanded"]) command.removeAttribute(attr);
    } else {
      command.setAttribute("role","combobox");
      command.setAttribute("aria-controls",suggestions.id);
      command.setAttribute("aria-autocomplete","list");
    }
    position = -1;
    hideSuggestions();
    if (pinned) log.scrollTop = log.scrollHeight;
  }
  quick.onchange = () => {
    choose();
    (command.disabled ? fields.cliRun : command).focus();
  };

  function select(session, options) {
    current = session;
    config = options;
    log.replaceChildren();
    status.textContent = "";
    quick.value = "0";
    for (const option of quick.options) option.hidden = !!config?.hide?.(actions[option.value][1]);
    choose();
  }

  function busy(text) {
    pending = !!text;
    for (const button of form.querySelectorAll("button")) button.disabled = pending;
    quick.disabled = pending;
    command.disabled = pending || !actions[quick.value][2];
    consoleStatus(text);
  }

  function consoleStatus(text) {
    const pinned = nearEnd();
    status.textContent = text;
    if (pinned) log.scrollTop = log.scrollHeight;
  }

  function echo(session, text, style) {
    session.lines.push([text,style]);
    if (session.lines.length > 400) session.lines.shift();
    if (session !== current || form.hidden) return;
    const atEnd = nearEnd();
    log.append(element("div",text,style));
    if (log.childElementCount > 400) log.firstChild.remove();
    if (atEnd) log.scrollTop = log.scrollHeight;
  }

  function showConsole() {
    log.replaceChildren(...current.lines.map(([text,style]) => element("div",text,style)));
    if (!current.lines.length) {
      echo(current,"MeshCore · " + config.title(),"sys");
      echo(current,"Type help for a summary, or a prefix and Tab to complete.","sys");
    }
    log.scrollTop = log.scrollHeight;
  }

  function help() {
    echo(current,"help","prompt");
    echo(current,[
      config.about,
      "get <key>              Read a setting",
      "set <key> <value>      Change a setting",
      ...config.examples,
      "clear                  Clear this console"
    ].join("\n"),"reply");
    echo(current,config.table.length + " completions. Available commands depend on the " + config.firmware + ".","sys");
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
  fields.cliHelp.onclick = help;
  fields.cliClear.onclick = clear;
  fields.cliCopy.onclick = async () => {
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
          fields.cliCopy.focus();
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
    matches = config.table.filter(([line]) => line.startsWith(query));
    const count = matches.length ? query.length : 0;
    if (!count && !/^set\s+\S+\s/.test(query)) {
      const parts = query.trim().split(/\s+/);
      matches = config.table.filter(([line]) => parts.every(part => line.includes(part)));
    }
    if (!matches.length || (matches.length === 1 && matches[0][0] === query)) return hideSuggestions();
    for (const [i,[line,note]] of matches.entries()) {
      const row = element("div",""), label = element("b","");
      row.id = suggestions.id + "-" + i;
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

  form.onsubmit = async event => {
    event.preventDefault();
    if (!current || pending || !active()) return;
    hideSuggestions();
    const [,start] = actions[quick.value];
    const value = command.disabled ? "" : command.value.trim();
    const line = start + value;
    const secret = privateLine(line);
    if (["help","?","clear","cls"].includes(line)) {
      command.value = "";
      position = -1;
      return line === "help" || line === "?" ? help() : clear();
    }
    const session = current;
    try {
      const prompt = question(line,secret,command.value);
      if (prompt && (!await confirmAction(prompt,"Send command") || session !== current || pending || !active())) return;
      if (line.length < 2 || line.endsWith(" ")) throw Error("Enter a command or value.");
      const size = Companion.byteLength(value);
      if (privateLine(start) && command.value !== value) throw Error("Remove spaces at the start or end of the password.");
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
      // Record only after the transport has validated and built the frame.
      send(line,secret,() => {
        command.value = draft = "";
        position = -1;
        if (!secret && current.history.at(-1) !== line) {
          current.history.push(line);
          if (current.history.length > 60) current.history.shift();
        }
        echo(current,secret ? "Private command" : line,"prompt");
      });
    } catch (error) {
      echo(session,error.message,"error");
    }
  };

  function reply(session, text, secret) {
    const error = /^\s*(err|unknown|invalid|fail)/i.test(text);
    if (secret) text = error ? "Private command failed." : "Private reply hidden.";
    echo(session,text || "No output.",error ? "error" : "reply");
  }

  return {select, show:showConsole, busy, echo, reply, reset:() => select(current,config),
    focus:(fallback = quick) => (command.disabled ? fallback : command).focus({preventScroll:true})};
}
