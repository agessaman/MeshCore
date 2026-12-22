"use strict";

// Use a fresh companion_web_mock.py --interval 3. Optional SCREENSHOTS directory and CHECK_A11Y=1 (axe-core).
const assert = require("node:assert/strict");
const {chromium} = require("playwright");
const url = process.argv[2] || "http://127.0.0.1:8080";
const errors = [];
const screenshots = process.env.SCREENSHOTS;
if (screenshots) require("node:fs").mkdirSync(screenshots,{recursive:true});

async function login(page, wrong = false) {
  page.on("pageerror", error => errors.push(error.message));
  page.setDefaultTimeout(8000);
  await page.goto(url);
  assert.equal(await page.locator("#login code").evaluate(el => el.getClientRects().length), 1);
  if (wrong) {
    await page.fill("#password", "incorrect");
    await page.press("#password", "Enter");
    await page.getByText("Incorrect web password.").waitFor();
  }
  await page.fill("#password", "meshcore");
  await page.press("#password", "Enter");
}

async function failedUpgrade(browser, failures) {
  const page = await browser.newPage();
  await page.addInitScript(failures => {
    const Original = WebSocket;
    window.attempts = [];
    window.WebSocket = class extends Original {
      constructor(url, protocol) {
        window.attempts.push({url, protocol});
        super(url, window.attempts.length <= failures ? "wrong-protocol" : protocol);
      }
    };
  }, failures);
  const endpoints = [];
  page.on("request", request => {
    if (request.resourceType() === "fetch") endpoints.push(new URL(request.url()));
  });
  await login(page);
  const status = failures === 1 ? "Connected" : "Could not open a WebSocket to the radio.";
  await page.getByText(status, {exact:true}).waitFor();
  if (failures === 2) {
    await page.waitForSelector("#retry");
    await page.waitForTimeout(2200);
  }
  const attempts = await page.evaluate(() => window.attempts);
  assert.equal(attempts.length, 2);
  assert.equal(endpoints.filter(endpoint => endpoint.pathname === "/api/ws-ticket").length, 2);
  assert(endpoints.every(endpoint => endpoint.origin === new URL(url).origin));
  const tickets = new Set();
  for (const attempt of attempts) {
    const socket = new URL(attempt.url);
    assert.equal(socket.hostname, new URL(url).hostname);
    assert.equal(socket.protocol, "ws:");
    assert.equal(socket.pathname, "/companion");
    assert.equal(attempt.protocol, "meshcore-companion-v1");
    assert(/^[0-9a-f]{32}$/.test(socket.searchParams.get("t")));
    tickets.add(socket.searchParams.get("t"));
  }
  assert.equal(tickets.size, 2);
  await page.click("#logout");
  await page.waitForSelector("#login");
  await page.close();
}

async function reducedDevice(browser) {
  const page = await browser.newPage({colorScheme:"light"});
  await page.addInitScript(() => {
    window.framesSent = [];
    window.WebSocket = class extends WebSocket {
      constructor(...args) {
        super(...args);
        this.addEventListener("message", event => {
          const frame = new Uint8Array(event.data);
          if (frame[0] === 13) frame[1] = 5;
        });
      }
      send(data) {
        window.framesSent.push([...data]);
        // Reject optional reads and a TX power write without breaking the connection.
        if ([40,43,59,64,12].includes(data[0])) return super.send(Uint8Array.of(255));
        super.send(data);
      }
    };
  });
  await login(page);
  await page.click("[data-view=device]");
  assert(await page.locator("#discover").evaluate(el => el.hidden));
  assert.equal(await page.getAttribute("html", "data-theme"), "dark");
  for (const id of ["repeat","pathMode","multi","policy","tuning","scope","override","custom","autoConfig","danger","observer","localConsole"]) {
    assert(await page.isHidden("#" + id), id);
  }
  await page.selectOption("#base","0");
  await page.click("#other button");
  await page.getByText("Preferences saved.").waitFor();
  await page.fill("#power","0");
  await page.click("#radio button");
  await page.locator("#radio output.error").waitFor();
  const commands = await page.evaluate(() => window.framesSent);
  assert.equal(commands.find(data => data[0] === 38).length, 3);
  assert(!commands.some(data => [21,41,54,56,58,60,61,63,66].includes(data[0])));
  await page.click("#logout");
  await page.waitForSelector("#login");
  await page.close();
}

async function directories(page, shot, viewport) {
  const click = selector => page.click(selector);
  const see = (selector,text) => page.locator(selector).filter({hasText:text}).first().waitFor();
  const focus = selector => page.waitForSelector(selector + ":focus");
  const river = "#contact-" + "01".repeat(32);
  const compact = async selector => {
    const rows = await page.locator(selector + " .entry").evaluateAll(items => items.map(item => ({
      name:item.getAttribute("aria-label"), height:item.offsetHeight,
      controls:[...item.querySelectorAll("button")].every(b =>
        b.offsetWidth >= 44 && b.offsetHeight >= 44 && b.hasAttribute("aria-label"))
    })));
    assert(rows.length >= 2 && rows.every(row => row.name && row.height <= 80 && row.controls),JSON.stringify(rows));
  };
  const capture = async (directory,width,height) => {
    await viewport(width,height);
    await click("[data-view=" + directory + "]");
    await compact(directory === "contacts" ? "#people" : "#groups");
    await shot(directory + "-" + width + "-dark");
    await click("header .theme");
    await shot(directory + "-" + width + "-light");
    await click("header .theme");
  };
  await capture("contacts",1440,900);
  await see("#heardHeading","Newly heard · 1");
  await page.fill("#contactSearch","0101");
  await see("#resultCount","1 result");
  assert.equal(await page.locator("#people li").count(),1);
  await page.press("#contactSearch","Escape");
  assert.equal(await page.inputValue("#contactSearch"),"");
  await page.fill("#contactSearch","RiVe");
  await click("#clearContact");
  await focus("#contactSearch");
  await click(river + "-open");
  await click("#permit-1");
  assert(await page.isEnabled("#savePermissions"));
  await see("#contactInfo","Device denies all");
  await click(river + " .favorite");
  await focus(river + " .favorite");
  await see("#notice","added to favorites");
  assert(await page.isChecked("#permit-1"));
  await click("#undoFavorite");
  await see("#notice","Favorite change undone");
  await focus(river + " .favorite");
  await page.selectOption("#type","2");
  assert(await page.isDisabled("#clearPath"));
  await page.selectOption("#type","1");
  await click(river + "-open");
  assert(await page.isChecked("#permit-1"));
  await click("#savePermissions");
  await focus("#permit-0");
  await see("#notice","Effective access · Base.");
  assert(await page.isDisabled("#savePermissions"));
  await click("#permit-0");
  await see("#contactInfo","No telemetry replies");
  await click("#discardPermissions");
  assert(await page.isChecked("#permit-0"));
  await click("#permit-1");
  await click("#savePermissions");
  await focus("#permit-0");
  await click("#telemetrySettings");
  await focus("#other h3");
  await click("[data-view=contacts]");
  await page.selectOption("#type","");
  await shot("contact-details-1440");
  await capture("contacts",390,844);
  await page.selectOption("#type","1");
  await page.fill("#contactSearch","river");
  await click(river + "-chat");
  await click("#back");
  await focus(river + "-chat");
  await click(river + "-chat");
  await click("#chatInfo");
  await focus("#contactsTitle");
  await shot("contact-details-390");
  await click("#contactInfo .return");
  await focus(river + "-open");
  assert.equal(await page.inputValue("#type"),"1");
  assert.equal(await page.inputValue("#contactSearch"),"river");
  await page.selectOption("#type","");
  await click("#clearContact");
  await viewport(320,490);
  // Wait for the new viewport and native focus scrolling to settle.
  await page.waitForFunction(() => innerWidth === 320 && innerHeight === 490);
  await page.evaluate(() => new Promise(resolve => requestAnimationFrame(() => requestAnimationFrame(resolve))));
  await page.locator("#contacts .listing").evaluate(el => el.scrollTop = el.scrollHeight);
  const offset = await page.locator("#contacts .listing").evaluate(el => el.scrollTop);
  assert(offset > 0);
  await click("#heard .summary");
  await click("#contactInfo .return");
  assert.equal(await page.locator("#contacts .listing").evaluate(el => el.scrollTop),offset);

  await capture("channels",1440,900);
  await see("#capacity","2 of 4 slots used");
  await click("#channel-2-details");
  await shot("channel-details-1440");
  await click("#copyHashtag");
  await see("#notice","Hashtag copied");
  assert.equal(await page.evaluate(() => window.copied),"#ridge");
  await click("#newChannel");
  await shot("join-channel-1440");
  await click("#cancel");
  await focus("#newChannel");
  await click("#editChannel");
  await page.fill("#channelName","#summit");
  await shot("rename-channel-1440");
  await page.keyboard.press("Escape");
  assert(await page.isVisible("#channelEditor"));
  await click("#cancel");
  await focus("#editChannel");

  await capture("channels",390,844);
  await click("#newChannel");
  await page.fill("#channelName","#");
  await click("#saveChannel");
  await see("#nameError","Enter a channel name");
  await page.fill("#channelName","é".repeat(16));
  await see("#byteCount","33 of 31");
  await click("#cancel");
  await click("#newChannel");
  assert.equal(await page.textContent("#nameError"),"");
  await page.fill("#channelName","ridge");
  await see("#collision","Already joined");
  await click("#saveChannel");
  await focus("#channelsTitle");
  await see("#channelsTitle","#ridge");
  await shot("channel-details-390");
  await click("#channelInfo .return");
  await see("#capacity","2 of 4 slots used");
  await click("#channel-2-open");
  await page.fill("#body","Old draft");
  await click("#chatInfo");
  await click("#editChannel");
  await page.fill("#channelName","summit");
  await shot("rename-channel-390");
  await see("#saveChannel","Add as new channel");
  await click("#saveChannel");
  await see("#notice","#summit joined in slot 1");
  await click("#channelInfo .return");
  await click("#channel-2-open");
  assert.equal(await page.inputValue("#body"),"Old draft");
  await see("#log","Clear above the pass.");
  await click("#chatInfo");
  await click("#editChannel");
  await page.fill("#channelName","#trail");
  await click("#replaceChannel");
  await see("#notice","#trail joined in slot 2");
  await click("#channelChat");
  assert.equal(await page.inputValue("#body"),"");
  await see("#log","No messages yet");
  await click("#chatInfo");
  await click("#channelInfo .return");
  await click("#archived .summary");
  await see("#channelInfo","Old draft");
  await see("#channelInfo","Clear above the pass.");
  await shot("archived-390");
  await click("#channelInfo .return");
  await click("#channel-2-details");
  await click("#editChannel");
  await page.fill("#channelName","#ridge");
  await click("#replaceChannel");
  await see("#notice","#ridge joined");
  await click("#channelInfo .return");
  await click("#newChannel");
  await page.fill("#channelName","valley");
  await shot("join-channel-390");
  await click("#byKey");
  await page.fill("#channelName","#ridge");
  await page.fill("#secret","00".repeat(16));
  await click("#saveChannel");
  await see("#keyError","cannot be all zeros");
  await page.fill("#secret","AB".repeat(16));
  await see("#collision","Another channel");
  await shot("join-key-390");
  await click("#saveChannel");
  await see("#notice","#ridge joined in slot 3");
  await see("#channelInfo","Shared key · Slot 3");
  assert(await page.isHidden("#copyHashtag"));
  await click("#shareKey");
  await shot("share-key-390");
  assert.equal(await page.inputValue("#shareValue"),"");
  assert.equal(await page.evaluate(() => window.copied),"#ridge");
  await click("#copyValue");
  await see("#notice","Key copied");
  assert.equal(await page.evaluate(() => window.copied),"ab".repeat(16));
  await click("#channelInfo .return");
  await see("#capacity","4 of 4 slots used. Remove");
  assert(await page.isDisabled("#newChannel"));
  await click("#channel-1-details");
  await click("#editChannel");
  await page.fill("#channelName","crew");
  assert(await page.isDisabled("#saveChannel"));
  await click("#cancel");
  await click("#removeGroup");
  await click("#removeChannel [value=remove]");
  await see("#capacity","3 of 4 slots used");
  await click("#newChannel");
  await click("#byKey");
  await page.fill("#channelName","Other name");
  await page.fill("#secret","ab".repeat(16));
  await see("#collision","Already joined");
  await click("#saveChannel");
  await click("#removeGroup");
  await see("#removeTitle","#ridge · Shared key · Slot 3");
  assert(await page.isChecked("#keepThread"));
  await shot("remove-channel-390");
  await page.uncheck("#keepThread");
  await see("#removeHint","permanently deletes");
  await click("#removeChannel [value=cancel]");
  await focus("#removeGroup");
  await click("#removeGroup");
  await click("#removeChannel [value=remove]");
  await see("#capacity","2 of 4 slots used");
  await click("[data-view=chats]");
  await click("#threads strong:text-is('Public')");
}

async function nonObserver(browser) {
  const page = await browser.newPage();
  await page.addInitScript(() => {
    window.WebSocket = class extends WebSocket {
      send(data) {
        // A non-observer returns "Unknown command" for the capability probe.
        if (data[0] === 66 && new TextDecoder().decode(data.slice(1)) === "get mqtt.packets") {
          return super.send(Uint8Array.of(66, ...new TextEncoder().encode("unknown")));
        }
        super.send(data);
      }
    };
  });
  await login(page);
  await page.click("[data-view=device]");
  assert(await page.isHidden("#observer"));
  assert.doesNotMatch(await page.textContent("#sections"),/Observer/);
  assert.doesNotMatch(await page.textContent("#jump"),/Observer/);
  await page.fill("#localCommand","get mqtt");
  assert(await page.isHidden("#localSuggestions"));
  assert.doesNotMatch(await page.textContent("#localQuick"),/Broker/);
  assert.match(await page.textContent("#localQuick"),/Wi-Fi status/);
  await page.fill("#localCommand","set wifi.c");
  await page.press("#localCommand","Tab");
  assert.equal(await page.inputValue("#localCommand"),"set wifi.clear");
  await page.press("#localCommand","Enter");
  await page.locator("#question").filter({hasText:"set wifi.clear"}).waitFor();
  await page.keyboard.press("Escape");
  await page.fill("#localCommand","é|shutdown");
  await page.press("#localCommand","Enter");
  await page.locator("#question").filter({hasText:"Power off"}).waitFor();
  await page.keyboard.press("Escape");
  await page.selectOption("#localQuick",{label:"Change web password"});
  assert.equal(await page.getAttribute("#localCommand","type"),"password");
  await page.fill("#localCommand","short");
  await page.press("#localCommand","Enter");
  await page.locator("#localTranscript .error").filter({hasText:"8–64 UTF-8 bytes"}).waitFor();
  // Reusing the mock password still revokes the socket and requires a fresh login.
  await page.fill("#localCommand","meshcore");
  await page.press("#localCommand","Enter");
  await page.click("#approve");
  await page.waitForSelector("#login");
  await page.close();
}

async function localConsole(page, shot, viewport) {
  const input = page.locator("#localCommand");
  const log = page.locator("#localTranscript");
  const suggestions = page.locator("#localSuggestions");
  const run = async line => {
    await input.fill(line);
    await input.press("Enter");
  };
  await viewport(1440,900);
  await page.click("[data-view=device]");
  await page.click("#sections button:text-is('Local Console')");
  await page.locator("#observerInfo").waitFor();
  const initial = await page.evaluate(() => window.localFrames);
  assert.equal(initial[0],"get mqtt.packets");
  assert(initial.every(line => line.startsWith("get ")));
  await input.fill("get na");
  await input.press("Tab");
  assert.equal(await input.inputValue(),"get name");
  await input.press("Enter");
  await log.getByText("Trailhead",{exact:true}).waitFor();
  await input.press("ArrowUp");
  assert.equal(await input.inputValue(),"get name");
  await page.selectOption("#localQuick",{label:"Read radio"});
  await page.click("#localCliRun");
  await log.getByText("915.125,62.5,8,5").waitFor();
  await page.selectOption("#localQuick","0");
  await input.fill("get mqtt.st");
  await suggestions.getByText("get mqtt.status",{exact:true}).click();
  await input.press("Enter");
  await log.getByText("msgs: on, 1: analyzer-us (ok), 2: custom (disc), 3: meshrank (wait), q:2").waitFor();
  await shot("settings-console");
  await page.click("header .theme");
  await shot("settings-console-light");
  await page.click("header .theme");
  await input.fill("get wifi.");
  assert.doesNotMatch(await suggestions.textContent(),/pwd/);
  await shot("settings-console-suggestions");
  await viewport(390,844);
  await page.selectOption("#jump","localConsole");
  await input.press("Escape");
  await page.selectOption("#localQuick",{label:"Network status"});
  await page.click("#localCliRun");
  await log.getByText("ethernet: connected, IP: 127.0.0.1",{exact:true}).waitFor();
  await page.selectOption("#localQuick","0");
  await shot("settings-console-mobile");
  await run("xx|reboot");
  await page.locator("#question").filter({hasText:"Reboot"}).waitFor();
  await page.keyboard.press("Escape");
  await run("set web.password private-example");
  await page.locator("#question").filter({hasText:"disconnect all sessions"}).waitFor();
  assert.equal(await page.locator("#confirmation").count(),1);
  assert.match(await page.textContent("#question"),/Change the web password/);
  assert.doesNotMatch(await page.textContent("#question"),/private-example/);
  await page.keyboard.press("Escape");
  await run("web.password reset");
  await page.locator("#question").filter({hasText:"USB access"}).waitFor();
  await shot("settings-console-confirm");
  await page.keyboard.press("Escape");
  await run("get wifi.pwd");
  await page.click("#approve");
  await page.locator("#privateReply code").filter({hasText:"mock-wifi-secret"}).waitFor();
  await page.click("#privateReply .close");
  await page.waitForFunction(() => !document.querySelector("#privateReply code").textContent);
  await page.click("#localCliCopy");
  const copy = await page.evaluate(() => window.copied);
  assert.match(copy,/> get link.status\nethernet: connected/);
  assert.doesNotMatch(copy,/mock-wifi-secret|private-example/);
  await input.press("ArrowUp");
  assert.equal(await input.inputValue(),"get link.status");
  await run("set tx invalid");
  await log.locator(".error").filter({hasText:"Invalid setting"}).waitFor();
  await run("clear crash");
  await page.click("#approve");
  await log.getByText("OK - crash dump cleared").waitFor();
  assert.deepEqual(await page.evaluate(() => window.localFrames),
    [...initial,"get name","get radio","get mqtt.status","get link.status","get wifi.pwd","set tx invalid","clear crash"]);
  await viewport(320,700);
  assert(await page.locator("#localConsole .term").evaluate(el => el.scrollWidth === el.clientWidth));
}

async function observerPanel(page, shot, viewport) {
  const panel = page.locator("#observer"), editor = page.locator("#observerEditor");
  const field = name => editor.locator('[name="' + name + '"]');
  const edit = async label => {
    await panel.getByRole("button",{name:label,exact:true}).click();
    await editor.locator("#saveObserver:enabled").waitFor();
  };
  const save = async () => {
    await page.click("#saveObserver");
    await editor.waitFor({state:"hidden"});
  };
  const fits = async locator => assert(await locator.evaluate(el => el.scrollWidth === el.clientWidth));
  const before = await page.evaluate(() => window.localFrames.length);
  await viewport(1440,900);
  await page.click("#sections button:text-is('Observer')");
  await panel.getByText("analyzer-us",{exact:true}).waitFor();
  assert.equal(await panel.locator("#brokers button").count(),6);
  assert.match(await panel.innerText(),/Connected · 412 sent/);
  assert.match(await panel.innerText(),/Disconnected · 37 sent/);
  assert.match(await panel.innerText(),/Needs configuration/);
  assert.match(await panel.innerText(),/ethernet: connected/);
  assert.match(await page.innerText("#observerStats"),/Queue\s+2\/32/);
  await shot("observer-desktop");
  await edit("Edit broker 1");
  assert.equal(await field("preset").inputValue(),"analyzer-us");
  // meshsonar is on the second page of the mock's preset list.
  await field("preset").selectOption("meshsonar");
  await shot("observer-preset");
  await save();
  await panel.getByText("meshsonar").waitFor();
  await edit("Edit broker 1");
  await field("preset").selectOption("none");
  await save();
  await edit("Enable broker 1");
  assert.equal(await field("preset").inputValue(),"none");
  await field("preset").selectOption("analyzer-us");
  await save();

  await viewport(390,844);
  await page.selectOption("#jump","observer");
  await fits(panel);
  await shot("observer-390");
  await edit("Edit publishing");
  assert(await field("packets").isChecked());
  await field("packets").uncheck();
  await field("iata").fill("pdx");
  await shot("observer-publishing-390");
  await save();
  await panel.getByText(/PDX · Packets off/).waitFor();
  await edit("Edit broker 2");
  await fits(editor);
  assert.equal(await field("server").inputValue(),"mqtts://broker.example");
  assert.equal(await field("port").inputValue(),"8883");
  assert.equal(await field("username").inputValue(),"observer");
  assert.equal(await field("password").getAttribute("type"),"password");
  assert.equal(await field("password").inputValue(),"");
  await shot("observer-custom-390");
  const transcript = await page.textContent("#localTranscript");
  await field("password").fill("private-broker-example");
  await field("topic").fill("test/{iata}/{device}/{type}");
  await page.click("#saveObserver");
  await editor.getByText(/Restarting bridge/).waitFor();
  assert(await page.isDisabled("#saveObserver"));
  assert.equal(await field("password").inputValue(),"");
  await shot("observer-saving-390");
  await editor.waitFor({state:"hidden"});
  await edit("Edit broker 2");
  assert.equal(await field("password").inputValue(),"");
  assert.equal(await field("topic").inputValue(),"test/{iata}/{device}/{type}");
  await page.click("#saveObserver");
  await editor.getByText("No changes.").waitFor();
  await page.click("#cancelObserver");
  assert.equal(await page.textContent("#localTranscript"),transcript);
  assert.doesNotMatch(await page.content(),/mock-broker-secret|private-broker-example/);
  const frames = await page.evaluate(start => window.localFrames.slice(start),before);
  assert(frames.some(line => /^get mqtt\.presets \d+$/.test(line)));
  assert(!frames.some(line => /^get mqtt\d\.(password|token)/.test(line)));
  assert.deepEqual(frames.filter(line => line.startsWith("set ")),[
    "set mqtt1.preset meshsonar","set mqtt1.preset none","set mqtt1.preset analyzer-us",
    "set mqtt.iata PDX","set mqtt.packets off","set mqtt2.password [private]","set mqtt2.topic test/{iata}/{device}/{type}"
  ]);
  await page.selectOption("#jump","localConsole");
  await page.click("#localCliCopy");
  assert.doesNotMatch(await page.evaluate(() => window.copied),/mock-broker-secret|private-broker-example/);
  await page.press("#localCommand","ArrowUp");
  assert.equal(await page.inputValue("#localCommand"),"clear crash");
}

async function passTwo(page) {
  const click = selector => page.click(selector);
  const shot = async name => {
    if (process.env.CHECK_A11Y) {
      if (!await page.evaluate(() => !!window.axe)) await page.addScriptTag({path:require.resolve("axe-core/axe.min.js")});
      const issues = await page.evaluate(async () => {
        const report = await axe.run({runOnly:{type:"tag",values:["wcag2a","wcag2aa","wcag21aa","wcag22aa"]}});
        return report.violations.map(issue => [issue.id,issue.nodes.map(n => n.target.join(" "))]);
      });
      if (issues.length) errors.push([name,issues]);
    }
    if (screenshots) {
      await page.mouse.move(0,0);
      await page.screenshot({path:screenshots + "/" + name + ".png"});
    }
  };
  const viewport = async (width,height) => {
    await page.setViewportSize({width,height});
    const bounds = await page.locator("main").evaluate(el => {
      const {x,y,width} = el.getBoundingClientRect();
      return {x,y,width, radius:parseFloat(getComputedStyle(el).borderRadius),
        fits:document.body.scrollWidth <= innerWidth && document.body.scrollHeight <= innerHeight};
    });
    assert(bounds.fits);
    if (width >= 1440) {
      assert(bounds.radius > 0 && bounds.x > 0 && bounds.y > 0 && bounds.width <= 1440);
      assert.equal(bounds.width + bounds.x*2,width);
    } else assert.deepEqual(bounds,{x:0,y:0,width,radius:0,fits:true});
    assert(await page.locator("#log").evaluate(el => parseFloat(getComputedStyle(el).paddingLeft) <= 24));
  };
  const first = page.locator("#log .message").first();
  assert.equal(await first.locator(".mention.own").textContent(),"@Trailhead");
  assert.equal(await first.locator(".mention:not(.own)").textContent(),"@Camp");
  await page.fill("#body","Hi all, loud and clear.");
  await page.locator("#body").evaluate(input => input.setSelectionRange(3,6));
  await first.locator(".sender").press("Enter");
  assert.equal(await page.inputValue("#body"),"Hi @[River], loud and clear.");
  assert(await page.locator("#body").evaluate(el => document.activeElement === el));
  await page.fill("#body","");
  await first.locator(".sender").click();
  await page.keyboard.type("Loud and clear. I can hear you from the pass.");
  await page.press("#body","Enter");
  const reply = page.locator("#log .mine").filter({hasText:"Loud and clear."});
  await reply.locator(".mention").waitFor();
  await reply.getByRole("button",{name:/heard/}).click();
  const path = page.locator("#pathView");
  await path.getByRole("heading",{name:"Heard repeats"}).waitFor();
  await path.locator("li").nth(2).waitFor();
  await path.getByRole("heading",{name:"Heard via 3 paths"}).waitFor();
  assert.match(await path.locator(".packetHash").textContent(),/^[0-9A-F]{16}$/);
  assert.deepEqual(await path.locator(".receptions code").allTextContents(),["02","02","a5","02","a5","6b"]);
  await path.getByText("Summit",{exact:true}).first().waitFor();
  await path.getByText("SNR 3.75 dB · RSSI -87 dBm").waitFor();
  await path.getByText(/^\+\d+\.\d{2} s$/).first().waitFor();
  await viewport(320,700);
  assert(await path.evaluate(el => el.scrollWidth === el.clientWidth));
  await shot("repeats-mobile");
  await page.keyboard.press("Escape");
  await reply.locator(".path:focus").waitFor();
  assert.match(await reply.textContent(),/Sent · heard 3 repeats/);

  // The fourth accepted send receives no echoes. Let the window expire
  // while running the other checks and resend after returning to Public.
  await page.fill("#body","Can anyone hear me?");
  await page.press("#body","Enter");
  const quiet = page.locator("#log .mine").filter({hasText:"Can anyone hear me?"}).first();
  await quiet.getByText(/listening for repeats/).waitFor();
  assert.equal(await quiet.getByRole("button",{name:"Resend"}).count(),0);
  await viewport(390,844);
  await shot("mobile");
  await viewport(1280,800);
  await viewport(1440,900);
  await shot("desktop-dark-1440");
  await click("header .theme");
  await shot("desktop-light");
  await reply.locator(".path").click();
  await shot("repeats-light");
  await click("#closePath");
  await click("header .theme");
  await viewport(2560,1440);
  await shot("desktop-dark-2560");
  await viewport(1440,900);
  const live = page.locator("#log .message").filter({hasText:"Signal check"}).first();
  if (!/^(\d+ hops?|Direct) · \d+ paths$/.test(await live.locator(".path").textContent()))
    throw Error("Path label should show hops and path count: " + await live.locator(".path").textContent());
  await live.locator(".path").click();
  await path.getByRole("heading",{name:"Message path"}).waitFor();
  await path.getByRole("heading",{name:"Heard via 3 paths"}).waitFor();
  assert.match(await path.locator(".packetHash").textContent(),/^[0-9A-F]{16}$/);
  assert.doesNotMatch(await path.textContent(),/Inferred|Likely route|no message ID/);
  const routes = path.locator(".receptions li");
  assert.equal(await routes.count(),3);
  assert.deepEqual(await routes.first().locator("code").allTextContents(),["0202","a4be","0303"]);
  assert.deepEqual(await routes.last().locator("code").allTextContents(),["0202","3412"]);
  await routes.first().getByText("First heard").waitFor();
  await routes.last().getByText(/^\+\d+\.\d{2} s$/).waitFor();
  await routes.last().getByText("SNR -7 dB · RSSI -104 dBm").waitFor();
  await path.getByText("Summit",{exact:true}).first().waitFor();
  await path.getByText("Ambiguous · Camp / Weather Station").waitFor();
  await path.getByText("Final SNR -2.75 dB").waitFor();
  await shot("path-view");
  const rect = await path.boundingBox();
  await page.mouse.click(rect.x+8,rect.y+18);
  assert(await path.isVisible());
  await page.mouse.move(rect.x+45,rect.y+40);
  await page.mouse.down();
  await page.mouse.move(5,5,{steps:10});
  await page.mouse.up();
  assert(await path.isVisible());
  await page.mouse.click(5,5);
  await path.waitFor({state:"hidden"});
  await click("header .theme");
  await viewport(390,844);
  await live.locator(".path").click();
  assert(await path.evaluate(el => el.scrollWidth === el.clientWidth));
  await shot("path-channel-light");
  await page.keyboard.press("Escape");
  await viewport(1440,900);
  await click("header .theme");
  assert(await path.isHidden());
  await page.evaluate(() => {
    const dialog = document.createElement("dialog"), form = document.createElement("form");
    dialog.id = "dirty";
    form.append(document.createElement("input"));
    dialog.append(form);
    document.body.append(dialog);
    dialog.showModal();
  });
  await page.fill("#dirty input","unsaved");
  await page.mouse.click(5,5);
  await page.keyboard.press("Escape");
  assert(await page.isVisible("#dirty"));
  assert.equal(await page.inputValue("#dirty input"),"unsaved");
  await page.locator("#dirty").evaluate(dialog => {
    dialog.close();
    dialog.remove();
  });
  await click("#threads strong:text-is('River')");
  await click("#title button");
  assert.equal(await page.inputValue("#body"),"@[River] ");
  await page.fill("#body","");
  await page.locator("#log .mine").getByRole("button",{name:"heard 1 repeat (inferred)"}).click();
  await path.getByText(/Inferred from/).waitFor();
  await path.locator(".receptions").getByText("Direct",{exact:true}).waitFor();
  assert.match(await path.locator(".packetHash").textContent(),/^[0-9A-F]{16}$/);
  assert.match(await path.locator(".heardRoute").textContent(),/Via 12 → 34/);
  await shot("repeats-direct");
  await click("#closePath");
  await shot("repeats-direct-chat");
  const incoming = page.locator("#log .message:not(.mine)");
  await incoming.filter({hasText:"from the ridge"}).locator(".path").click();
  await path.getByRole("heading",{name:"Heard via 2 paths"}).waitFor();
  await path.getByText(/Inferred from address prefixes/).waitFor();
  assert.match(await path.locator(".packetHash").textContent(),/^[0-9A-F]{16}$/);
  assert.deepEqual(await routes.locator("code").allTextContents(),["02","12","02"]);
  await shot("path-dm");
  await click("#closePath");
  await incoming.filter({hasText:"trailhead?"}).locator(".path").click();
  await path.getByText("Received while disconnected; no path data").waitFor();
  assert.equal(await path.locator(".packetHash").count(),0);
  await shot("path-offline");
  await path.getByText("Outbound path when saved").waitFor();
  await click("#pathInfo button");
  await path.getByText(/Last advert/).waitFor();
  await click("#closePath");

  const loginRemote = async password => {
    await page.fill("#remotePassword",password);
    await page.press("#remotePassword","Enter");
    await page.waitForSelector("#remoteTools");
    assert.equal(await page.inputValue("#remotePassword"),"");
  };
  const editActive = async () => {
    await click("#chatActions button:text-is('Contact info')");
    await click("#editContact");
  };
  await click("#threads strong:text-is('Summit')");
  await page.fill("#remotePassword","wrong");
  await page.press("#remotePassword","Enter");
  await page.locator("#remoteResult.error").filter({hasText:"rejected"}).waitFor();
  await loginRemote("admin");
  assert.equal(await page.locator("#reportRows dd").count(),0);
  await click("#refreshRemote");
  assert(await page.isDisabled("#remoteLogout"));
  await page.locator("#reportRows").getByText("4.085 V").waitFor();
  await page.locator("#reportRows").getByText("-3.25 dB").waitFor();
  await shot("repeater-admin");
  await click("header .theme");
  await shot("repeater-light");
  await click("[data-panel=about]");
  assert.equal(await page.locator("#reportRows dd").count(),0);
  await click("#refreshRemote");
  await page.locator("#reportRows").getByText("Mock 1.0").waitFor();
  assert.deepEqual(await page.locator("#reportRows dd").allTextContents(),["Mock 1.0","Summit","Trail crew\n<radio>"]);
  await shot("repeater-about-light");
  await click("header .theme");
  await shot("repeater-about");
  await click("[data-panel=telemetry]");
  await click("#refreshRemote");
  await page.locator("#reportRows").getByText("21.5 °C").waitFor();
  await click("[data-panel=neighbors]");
  await click("#refreshRemote");
  await page.evaluate(() => {
    const unrelated = Uint8Array.of(0x8c,0,255,255,255,255,0,0,0,0);
    window.mockSocket.dispatchEvent(new MessageEvent("message",{data:unrelated.buffer}));
  });
  await page.locator("#reportTime").filter({hasText:"10 of 12"}).waitFor();
  await click("#moreNeighbors");
  await page.locator("#reportTime").filter({hasText:"12 of 12"}).waitFor();
  await click("[data-panel=acl]");
  await click("#refreshRemote");
  await page.locator("#reportRows").getByText("Admin (3)").waitFor();
  await click("[data-panel=cli]");
  assert(await page.locator("#command").evaluate(el => el === document.activeElement));
  await page.fill("#command","get na");
  await page.press("#command","Tab");
  assert.equal(await page.inputValue("#command"),"get name");
  await page.press("#command","Enter");
  assert(await page.isDisabled("#command"));
  assert(await page.isDisabled("#cliRun"));
  await page.locator("#transcript").getByText("Summit",{exact:true}).waitFor();
  await page.fill("#command","draft");
  await page.press("#command","ArrowUp");
  assert.equal(await page.inputValue("#command"),"get name");
  await page.press("#command","ArrowDown");
  assert.equal(await page.inputValue("#command"),"draft");
  await page.fill("#command","set repeat ");
  await page.press("#command","ArrowDown");
  await page.press("#command","Enter");
  assert.equal(await page.inputValue("#command"),"set repeat on");
  await page.press("#command","Escape");
  await page.fill("#command","get ");
  assert.equal(await page.locator("#suggestions").getByText("get acl",{exact:true}).count(),0);
  await page.press("#command","Escape");
  assert(await page.isHidden("#suggestions"));
  await page.selectOption("#quick",{label:"Set TX power"});
  await page.fill("#command","15");
  await page.press("#command","Enter");
  await page.locator("#transcript").getByText("OK",{exact:true}).waitFor();
  await page.selectOption("#quick","0");
  await page.fill("#command","get tx");
  await page.press("#command","Enter");
  await page.locator("#transcript").getByText("15",{exact:true}).waitFor();
  await shot("repeater-console");
  await click("header .theme");
  await shot("repeater-console-light");
  await click("header .theme");
  await page.fill("#command","get r");
  await shot("console-suggestions");
  await page.locator("#suggestions b").filter({hasText:/^get radio$/}).click();
  assert.equal(await page.inputValue("#command"),"get radio");
  await page.press("#command","Enter");
  await page.locator("#transcript").getByText("915.125,62.5,8,5").waitFor();
  await viewport(390,844);
  await shot("mobile-console");
  await viewport(320,700);
  assert(await page.locator("#consoleForm .term").evaluate(el => el.scrollWidth === el.clientWidth));
  await viewport(390,844);
  await click("#cliHelp");
  await page.locator("#transcript").getByText(/completions/).waitFor();
  await page.evaluate(() => {
    Object.defineProperty(navigator,"clipboard",{configurable:true,value:{writeText:async text => window.copied = text}});
  });
  await click("#cliCopy");
  await page.locator("#cliStatus").filter({hasText:"Console copied."}).waitFor();
  assert.match(await page.evaluate(() => window.copied),/> get name\nSummit/);
  await click("#cliClear");
  assert.equal(await page.locator("#transcript .prompt").count(),0);
  await page.press("#command","ArrowUp");
  assert.equal(await page.inputValue("#command"),"get radio");
  await page.evaluate(() => {
    const timer = window.setTimeout;
    window.setTimeout = (fn,ms,...args) => {
      if (ms !== 30000) return timer(fn,ms,...args);
      window.setTimeout = timer;
      return timer(fn,250,...args);
    };
  });
  await page.fill("#command","timeout");
  await page.press("#command","Enter");
  await page.locator("#transcript .error").filter({hasText:"No reply after 30 s"}).waitFor();
  assert(await page.isEnabled("#remoteLogout"));
  await page.fill("#command","unknown");
  await page.press("#command","Enter");
  await page.locator("#transcript .error:text-is('Unknown command')").waitFor();
  for (const [label,value,expected] of [
    ["Change name","Ridge","set name Ridge"],
    ["Change radio","915.125,62.5,8,5","set radio 915.125,62.5,8,5"],
    ["Set advert interval","120","set advert.interval 120"],
    ["Set flood limit","5","set flood.max 5"],
    ["Enable repeat","","set repeat on"],
    ["Disable repeat","","set repeat off"],
    ["Send advert","","advert"],
    ["Reboot","","reboot"]
  ]) {
    await page.selectOption("#quick",{label});
    if (value) await page.fill("#command",value);
    await click("#cliRun");
    if (["Change radio","Disable repeat","Reboot"].includes(label)) await click("#approve");
    await page.waitForFunction(expected => {
      const lines = document.getElementById("transcript").children;
      return lines[lines.length-2]?.textContent === expected && /^(OK|Reboot sent)/.test(lines[lines.length-1].textContent);
    },expected);
  }
  await page.selectOption("#quick",{label:"Change admin password"});
  assert(await page.locator("#transcript").evaluate(el => el.scrollHeight - el.clientHeight - el.scrollTop < 2));
  await page.fill("#command","private-example");
  await page.press("#command","Enter");
  assert(!(await page.textContent("#question")).includes("private-example"));
  await shot("confirmation");
  await page.mouse.click(5,5);
  assert.equal(await page.inputValue("#command"),"private-example");
  await page.locator("#confirmation").waitFor({state:"detached"});
  await page.press("#command","Enter");
  await click("#approve");
  await page.locator("#transcript").getByText("Password changed.").waitFor();
  await page.evaluate(() => {
    Object.defineProperty(navigator,"clipboard",{value:undefined});
    document.execCommand = command => {
      const field = document.activeElement;
      window.copied = field.value.slice(field.selectionStart,field.selectionEnd);
      return command === "copy";
    };
  });
  await click("#cliCopy");
  const copied = await page.evaluate(() => window.copied);
  assert.match(copied,/> Private command\nPassword changed\./);
  assert(!copied.includes("private-example"));
  await page.selectOption("#quick","0");
  await page.press("#command","ArrowUp");
  assert.equal(await page.inputValue("#command"),"reboot");
  assert(!(await page.textContent("body")).includes("private-example"));
  assert(await page.evaluate(() => !JSON.stringify(localStorage).includes("private-example") &&
    !JSON.stringify(sessionStorage).includes("private-example")));
  assert(await page.evaluate(async () => {
    const db = await new Promise(resolve => {
      const request = indexedDB.open("MeshCore-" + "63".repeat(32));
      request.onsuccess = () => resolve(request.result);
    });
    const rows = await new Promise(resolve => {
      const request = db.transaction("messages").objectStore("messages").getAll();
      request.onsuccess = () => resolve(request.result);
    });
    db.close();
    return rows.length > 0 && rows.every(row => row.type !== 1 && !row.body.includes("private-example"));
  }));
  await click("#remoteLogout");
  await loginRemote("private-example");
  await click("#remoteLogout");
  await loginRemote("guest");
  assert(await page.isHidden("[data-panel=cli]"));
  assert(await page.isHidden("[data-panel=acl]"));
  assert(await page.isVisible("[data-panel=about]"));
  await editActive();
  await click("#fetchName");
  await page.locator("#ownerInfo").filter({hasText:"Mock 1.0"}).waitFor();
  assert.equal(await page.inputValue("#contactName"),"Ridge");
  assert.equal(await page.locator("#ownerInfo radio").count(),0);
  assert.equal(await page.evaluate(() => window.ownerRequests.at(-1)[0]),50);
  await shot("fetch-guest-mobile");
  await click("#cancelContact");
  await click("[data-view=chats]");
  assert.equal(await page.textContent("#title"),"Summit");
  await click("#remoteLogout");
  await click("#back");
  await click("#threads strong:text-is('Camp')");
  await page.locator("#log").getByText("Camp is open.").waitFor();
  await click("#chatActions button:text-is('Manage')");
  await loginRemote("admin");
  assert(await page.isHidden("[data-panel=neighbors]"));
  assert(await page.isHidden("[data-panel=about]"));
  await editActive();
  await page.fill("#contactName","Draft");
  await click("#fetchName");
  await page.locator("#ownerInfo").filter({hasText:"Review"}).waitFor();
  assert.equal(await page.inputValue("#contactName"),"Camp");
  await click("#cancelContact");
  await click("[data-view=chats]");
  await click("#refreshRemote");
  await page.locator("#reportRows").getByText("123 / 420").waitFor();
  await shot("mobile-room");
  await click("[data-panel=cli]");
  await page.fill("#command","room.");
  await page.press("#command","Tab");
  assert.equal(await page.inputValue("#command"),"room.post ");
  await page.press("#command","ArrowUp");
  assert.equal(await page.inputValue("#command"),"room.post ");
  assert.equal(await page.locator("#transcript .prompt").count(),0);
  await click("#remoteLogout");
  await click("#chatActions button:text-is('Chat')");
  await page.locator("#log").getByText("Camp is open.").waitFor();
  await click("#back");
  await click("#threads strong:text-is('Public')");
  await quiet.getByText(/Sent · no repeats heard/).waitFor({timeout:32000});
  await quiet.scrollIntoViewIfNeeded();
  await shot("repeats-quiet");
  await page.fill("#body","Keep this draft");
  await quiet.getByRole("button",{name:"Resend"}).click();
  const retry = page.locator("#log .mine").last();
  await retry.getByRole("button",{name:"heard 1 repeat",exact:true}).waitFor();
  assert.match(await retry.textContent(),/Can anyone hear me\?/);
  assert.equal(await page.inputValue("#body"),"Keep this draft");
  const [original,resend] = await page.evaluate(() => window.sentGroups.slice(-2));
  assert.deepEqual(original.slice(7),resend.slice(7));
  assert.notDeepEqual(original.slice(3,7),resend.slice(3,7));
  assert(await retry.evaluate(el => el.getBoundingClientRect().bottom <= document.getElementById("log").getBoundingClientRect().bottom));
  await page.fill("#body","");
  await shot("repeats-resent");
  await directories(page,shot,viewport);

  await click("[data-view=contacts]");
  const editor = page.locator("#contactEditor");
  const contact = seed => page.locator("#contact-" + seed.repeat(32));
  const edit = async row => {
    if (!await row.isVisible()) await click("#contactInfo .return");
    await row.locator(".summary").click();
    await click("#editContact");
  };
  const save = async () => {
    await click("#saveContact");
    await editor.waitFor({state:"hidden"});
  };
  await edit(contact("01"));
  assert(await page.locator("#contactKey").evaluate(el => el.readOnly));
  assert(await page.isHidden("#fetchName"));
  assert.match(await page.textContent("#contactPath"),/12 → Unknown · 34/);
  await page.fill("#contactName","é".repeat(16));
  await click("#saveContact");
  await page.locator("#contactError").filter({hasText:"31 UTF-8 bytes"}).waitFor();
  await page.fill("#contactName","River <b>West</b>");
  await page.check("#contactFavorite");
  await page.keyboard.press("Escape");
  assert(await editor.isVisible());
  await shot("edit-contact-mobile");
  // The lookup at Save sees an updated advert and flags that weren't in the editor.
  await page.evaluate(() => window.changeOnLookup = true);
  await save();
  const written = await page.evaluate(() => window.contactWrites.at(-1));
  assert.equal(written.length,144);
  assert.equal(written[34],0x83);
  assert.equal(written[99],0xda);
  assert.deepEqual(written.slice(132,136),[0x78,0x56,0x34,0x12]);
  assert.equal(await contact("01").locator("strong").textContent(),"River <b>West</b>");
  assert.equal(await contact("01").locator("strong b").count(),0);
  assert.equal(await contact("01").locator(".favorite").getAttribute("aria-pressed"),"true");
  assert(await page.isChecked("#permit-0"));
  await page.locator("#contactInfo").getByText(/Position · 47.5, -122.25/).waitFor();
  await click("#contactChat");
  await page.locator("#log").getByText("Are you at the trailhead?").waitFor();
  await editActive();
  await page.fill("#contactName","River");
  await page.uncheck("#contactFavorite");
  await save();
  await edit(contact("02"));
  assert(await page.isDisabled("#fetchName"));
  assert.match(await page.textContent("#fetchHelp"),/flood/);
  await click("#cancelContact");
  await click("#contactInfo .return");
  await click("header .theme");
  await click("#newContact");
  await page.fill("#contactName","North trail");
  for (const key of ["abc","00".repeat(32),"63".repeat(32),"01".repeat(32)]) {
    await page.fill("#contactKey",key);
    await click("#saveContact");
    await page.locator("#contactError").filter({hasText:/64 hex|already saved/}).waitFor();
  }
  await page.fill("#contactKey","AB".repeat(32));
  await shot("add-contact-light");
  await viewport(320,700);
  assert(await editor.evaluate(el => el.scrollWidth === el.clientWidth));
  await viewport(390,844);
  await save();
  await page.locator("#contactsTitle").filter({hasText:"North trail"}).waitFor();
  await edit(contact("ab"));
  await page.selectOption("#contactType","4");
  await save();
  await page.locator("#contactInfo").getByText("Sensor",{exact:true}).last().waitFor();
  await click("#removeContact");
  await click("#approve");
  await contact("ab").waitFor({state:"detached"});
  await click("#newContact");
  await page.fill("#contactKey","cd".repeat(32));
  await page.selectOption("#contactType","2");
  await page.fill("#contactName","Manual name");
  await page.evaluate(() => {
    const timer = window.setTimeout;
    window.setTimeout = (fn,ms,...args) => {
      if (ms !== 10000 || !document.getElementById("ownerInfo").textContent.startsWith("Waiting")) {
        return timer(fn,ms,...args);
      }
      window.setTimeout = timer;
      return timer(fn,500,...args);
    };
  });
  await click("#fetchName");
  await page.locator("#ownerInfo").filter({hasText:"Waiting"}).waitFor();
  await page.evaluate(() => {
    const wrongTag = Uint8Array.of(0x8c,0,255,255,255,255,0,0,0,0,65,10,66);
    window.mockSocket.dispatchEvent(new MessageEvent("message",{data:wrongTag.buffer}));
  });
  await page.locator("#contactError").filter({hasText:"No reply after 10 s"}).waitFor();
  assert.equal(await page.inputValue("#contactName"),"Manual name");
  assert(await page.isEnabled("#fetchName"));
  await click("#cancelContact");
  await click("header .theme");
  await click("#discover");
  const found = page.locator("#found");
  assert.deepEqual(await page.evaluate(() => window.scans),[]);
  const dialogY = (await page.locator("#nearby").boundingBox()).y;
  await click("[data-mask='20']");
  await found.getByText("Summit",{exact:true}).waitFor();
  assert(await page.isDisabled("[data-mask='4']"));
  await found.getByText("Your radio · -2.75 dB Their radio · 1.75 dB").waitFor();
  await found.getByText("Weather Station").waitFor();
  await found.getByText("6ba141d37c84ac02").waitFor();
  assert.equal((await page.locator("#nearby").boundingBox()).y,dialogY);
  await shot("discover-mobile");
  await viewport(1440,900);
  await page.getByText("4 nodes replied.").waitFor();
  await shot("discover-results");
  assert.deepEqual(await page.evaluate(() => window.scans.map(f => f.slice(0,3))),[[55,128,20]]);
  const inject = () => page.evaluate(() => {
    const tag = window.scans.at(-1).slice(3);
    for (const [type,bytes,key] of [[2,tag,Array(8).fill(161)], [2,tag,Array(8).fill(161)],
      [2,[tag[0]^1,...tag.slice(1)],Array(32).fill(21)], [4,tag,Array(32).fill(59)]]) {
      const frame = Uint8Array.of(142,1,160,0,144|type,253,...bytes,...key);
      window.mockSocket.dispatchEvent(new MessageEvent("message",{data:frame.buffer}));
    }
  });
  await inject();
  assert.equal(await found.locator(".nearbyRow").count(),4);
  const fetchRidge = found.getByRole("button",{name:"Fetch name for a5719eec38106b43"});
  const writes = await page.evaluate(() => window.contactWrites.length);
  await fetchRidge.click();
  assert(await page.isDisabled("#saveContact"));
  await page.locator("#ownerInfo").filter({hasText:"Trail crew"}).waitFor();
  assert.equal(await page.inputValue("#contactName"),"Ridge");
  assert.equal(await page.evaluate(() => window.contactWrites.length),writes);
  const owner = await page.evaluate(() => window.ownerRequests.at(-1));
  assert.deepEqual(owner,[57,...Buffer.from("a5719eec38106b43".repeat(4),"hex"),2,0]);
  await shot("fetch-discovered");
  await click("#cancelContact");
  assert.equal(await page.evaluate(() => window.contactWrites.length),writes);
  await fetchRidge.click();
  await page.locator("#ownerInfo").filter({hasText:"Trail crew"}).waitFor();
  await page.fill("#contactName","Ridge West");
  await save();
  await found.getByRole("button",{name:"View contact · Ridge West"}).waitFor();
  assert.equal(await page.evaluate(() => window.contactWrites.at(-1)[35]),0);
  await click("[data-mask='4']");
  await page.locator("#scanStatus").filter({hasText:/Listening/}).waitFor();
  await inject();
  await found.getByText("Prefix only").waitFor();
  await found.getByText("Ridge West").waitFor();
  assert.equal(await found.locator(".nearbyRow").count(),3);
  assert.equal(await found.getByText("Add contact").count(),0);
  await page.keyboard.press("Escape");
  const ridge = page.locator("#people .entry").filter({hasText:"Ridge West"});
  await edit(ridge);
  await click("#fetchName");
  await page.locator("#ownerInfo").filter({hasText:"Trail crew"}).waitFor();
  await page.check("#resetPath");
  await shot("edit-repeater");
  await save();
  await page.locator("#contactInfo").getByText("Outbound path · Unknown (flood)").waitFor();
  await click("#removeContact");
  await page.locator("#notice").filter({hasText:"temporary slot"}).waitFor();
  assert(await page.isHidden("#confirmation"));
  await click("#discover");
  await click("[data-mask='16']");
  await found.getByText("6ba141d37c84ac02").waitFor();
  assert.equal(await found.locator(".nearbyRow").count(),2);
  assert.deepEqual(await page.evaluate(() => window.scans.map(f => f[2])),[20,4,16]);
  await found.getByRole("button",{name:"View contact · Weather Station"}).click();
  await page.locator("#contactsTitle").filter({hasText:"Weather Station"}).waitFor();
  await click("header .theme");
  await click("[data-view=contacts]");
  await click("#discover");
  await found.getByText("6ba141d37c84ac02").waitFor();
  await page.locator("#rescan").waitFor();
  await click("[data-mask='20']");
  await found.getByText("6ba141d37c84ac02").waitFor();
  await shot("discover-light");
  await found.getByRole("button",{name:"Add contact 6ba141d37c84ac02"}).click();
  await found.getByRole("button",{name:"View contact · Sensor 6ba141d3"}).waitFor();
  await found.getByText("Added to contacts").waitFor();
  await viewport(320,700);
  assert(await page.locator("#nearby").evaluate(el => el.scrollWidth === el.clientWidth));
  await page.mouse.click(5,5);
  assert(await page.isHidden("#nearby"));
  const sensor = page.locator("#people .entry").filter({hasText:"Sensor 6ba141d3"});
  await sensor.locator(".summary").click();
  await click("#removeContact");
  await click("#approve");
  await sensor.waitFor({state:"detached"});
  await click("header .theme");
  await localConsole(page, shot, viewport);
  await observerPanel(page, shot, viewport);
  await click("[data-view=chats]");
  await viewport(390,844);
}

async function test(browser) {
  const page = await browser.newPage({viewport:{width:375,height:812}, colorScheme:"dark"});
  const click = selector => page.click(selector);
  const button = label => page.getByRole("button", {name:label, exact:true}).click();
  const see = text => page.getByText(text).filter({visible:true}).first().waitFor();
  const fits = async () => assert(await page.evaluate(() => document.body.scrollWidth <= innerWidth));
  const tickets = [];
  page.on("websocket", socket => tickets.push(socket.url()));
  await page.addInitScript(() => {
    const Original = WebSocket;
    const put = IDBObjectStore.prototype.put;
    // A loopback origin has SubtleCrypto, unlike a radio's HTTP LAN address.
    Object.defineProperty(crypto,"subtle",{value:undefined});
    window.drained = [];
    window.sentGroups = [];
    window.scans = [];
    window.ownerRequests = [];
    window.contactWrites = [];
    window.localFrames = [];
    let commits = 0;
    IDBObjectStore.prototype.put = function(...args) {
      this.transaction.addEventListener("complete", () => commits++);
      return put.apply(this, args);
    };
    window.WebSocket = class extends Original {
      constructor(...args) {
        super(...args);
        window.mockSocket = this;
        this.addEventListener("message", event => {
          const bytes = new Uint8Array(event.data);
          const code = bytes[0];
          if (code === 3 && bytes[1] === 1 && window.changeOnLookup) {
            window.changeOnLookup = false;
            bytes[34] |= 0x80;
            bytes[99] = 0xda;
            bytes.set([0x78,0x56,0x34,0x12],132);
          }
          // Simulate a different radio at the same address with the same key prefix.
          if (code === 5 && window.otherRadio) bytes[35] ^= 1;
          if (code === 18 && bytes[1] === 2 && sessionStorage.rekey) bytes[34] ^= 1;
          if ([7, 8, 10, 16, 17].includes(code)) window.drained.push(code);
        });
      }
      send(data) {
        if (data[0] === 66) {
          const line = new TextDecoder().decode(data.slice(1));
          window.localFrames.push(line.replace(/^(set mqtt\d+\.(?:password|token) ).*/,"$1[private]"));
          // Hold a slot write for a typical synchronous bridge restart.
          if (line.startsWith("set mqtt2.password ")) return setTimeout(() => super.send(data),5200);
        }
        if (data[0] === 55) window.scans.push([...data]);
        if (data[0] === 57 || data[0] === 50 && data[33] === 7) window.ownerRequests.push([...data]);
        if (data[0] === 9) window.contactWrites.push([...data]);
        if (data[0] === 3) window.sentGroups.push([...data]);
        // An unknown contact prefix makes the mock reject the send.
        if (data[0] === 2 && window.rejectNext) {
          window.rejectNext = false;
          data[7] = 255;
        }
        // Pause before the third dequeue so the test can reload mid-drain.
        if (data[0] === 10 && !sessionStorage.paused && window.drained.length === 2) {
          sessionStorage.paused = "yes";
          window.pausedAt = commits;
          return;
        }
        super.send(data);
      }
    };
  });
  const reload = async () => {
    await page.reload();
    await page.waitForFunction(() => window.drained.includes(10));
    return page.evaluate(() => window.drained);
  };
  await login(page, true);
  await page.getByText("Connected", {exact:true}).waitFor();
  await page.waitForFunction(() => window.pausedAt !== undefined);
  assert.deepEqual(await page.evaluate(() => window.drained), [7, 8]);
  assert.equal(await page.evaluate(() => window.pausedAt), 2);
  assert.equal(await page.getAttribute("html", "data-theme"), "dark");
  await click("header .theme");
  assert.equal(await page.getAttribute("html", "data-theme"), "light");
  assert.deepEqual(await reload(), [16, 17, 10]);
  assert.equal(await page.getAttribute("html", "data-theme"), "light");
  await click("header .theme");
  const threads = page.locator("#threads");
  assert.deepEqual(await threads.locator("h3").allTextContents(), ["Channels2","Contacts4"]);
  assert.deepEqual(await threads.locator("strong").allTextContents(), ["Public","#ridge","Camp","River","Summit","Weather Station"]);
  assert.deepEqual(await threads.locator(".badge").allTextContents(),
    ["Channel","Channel","Room Server","Companion","Repeater","Sensor"]);
  assert.equal(await page.textContent("#unread"), "4");
  await see("River: Radio check");
  await see("Camp is open.");
  await fits();
  await page.fill("#filter", "river");
  await click("#threads button");
  await see("Are you at the trailhead?");
  await page.fill("#body", "<em>hello</em>");
  await button("Send");
  await see("Confirmed · heard 1 repeat (inferred)");
  assert.equal(await page.locator("#log em").count(), 0);
  await page.evaluate(() => window.rejectNext = true);
  await page.fill("#body", "Second try");
  await button("Send");
  await see("Failed");
  await fits();
  await button("All chats");
  assert.equal(await page.isVisible("#clearFilter"), true);
  await click("#clearFilter");
  assert.equal(await page.inputValue("#filter"), "");
  assert.equal(await page.isVisible("#clearFilter"), false);
  await click("#threads button:has-text('Public')");
  await page.fill("#body", "On my way");
  await button("Send");
  await see("Sent · heard 2 repeats");
  await see("Signal check");
  // The two waiting notifications share a drain. One more copy arrives
  // after the queue is empty and must update the open dialog and IndexedDB.
  const live = page.locator("#log .message").filter({hasText:"Signal check"}).first();
  if (!/^(\d+ hops?|Direct) · \d+ paths$/.test(await live.locator(".path").textContent()))
    throw Error("Path label should show hops and path count: " + await live.locator(".path").textContent());
  await live.locator(".path").click();
  await page.locator("#pathView").getByRole("heading",{name:"Heard via 3 paths"}).waitFor();
  const packetHash = await page.locator("#pathView .packetHash").textContent();
  await click("#closePath");
  await page.waitForFunction(() => window.drained.filter(code => code === 10).length >= 2);
  assert.deepEqual(await reload(), [10]);
  assert.equal(await page.textContent("#unread"), "3");
  await click("#threads strong:text-is('River')");
  await see("Are you at the trailhead?");
  await see("<em>hello</em>");
  await see("Confirmed · heard 1 repeat (inferred)");
  const failed = page.locator("#log .mine").filter({hasText:"Failed"});
  await failed.getByRole("button",{name:"Resend"}).waitFor();
  assert.doesNotMatch(await failed.textContent(),/repeat/);
  assert.equal(await page.locator("#log .message").count(), 4);
  assert.equal(await page.locator("#log em").count(), 0);
  await button("All chats");
  await click("#threads button:has-text('Public')");
  await page.locator("#log .message").filter({hasText:"Radio check"}).getByText("River", {exact:true}).waitFor();
  await see("On my way");
  await see("Sent · heard 2 repeats");
  await see("Signal check");
  await live.locator(".path").click();
  await page.locator("#pathView").getByRole("heading",{name:"Heard via 3 paths"}).waitFor();
  assert.equal(await page.locator("#pathView .packetHash").textContent(),packetHash);
  await click("#closePath");
  await passTwo(page);
  await button("Back to contacts");
  await page.locator("#contactsTitle").filter({hasText:"River"}).waitFor();
  await page.evaluate(() => sessionStorage.rekey = "yes");
  assert.deepEqual(await reload(), [10]);
  await page.locator("#threads strong:text-is('Ridge')").waitFor();
  assert.equal(await page.locator("#threads strong").filter({hasText:"cdcdcdcdcdcd"}).count(),0);
  await click("#threads strong:text-is('#ridge')");
  await see("No messages yet.");
  await button("All chats");
  await click("#threads strong:text-is('Public')");
  await see("On my way");
  // On a phone, tapping Chats inside a thread returns to the thread list.
  await click("[data-view=chats]");
  await page.locator("#chats aside").waitFor({state:"visible"});
  assert.equal(await page.isVisible("#log"),false);
  await click("#threads strong:text-is('Public')");
  await see("On my way");
  await click("[data-view=channels]");
  await click("#archived .summary");
  await see("Clear above the pass.");
  await click("[data-view=contacts]");
  await click("#heard .link");
  await see("Lookout added to contacts");
  await click("#contactInfo .return");
  const river = page.locator("#people .entry").filter({hasText:"River"});
  await page.selectOption("#type", "4");
  assert.equal(await page.locator("#people .entry").count(), 1);
  await see("Weather Station");
  await page.selectOption("#type", "");
  assert.equal(await river.locator(".favorite").getAttribute("aria-pressed"), "false");
  await river.locator(".favorite").click();
  await page.locator("#notice").filter({hasText:"River added to favorites."}).waitFor();
  await river.locator(".favorite:focus").waitFor();
  assert.equal(await river.locator(".favorite").getAttribute("aria-pressed"), "true");
  await river.locator(".summary").click();
  assert(await page.isChecked("#permit-0"));
  await click("#advertPath");
  await see("Last advert path · Unknown · 12 → Unknown · 34");
  await click("#clearPath");
  await click("#approve");
  await see("Path reset for River");
  assert(await page.isDisabled("#clearPath"));
  await click("#broadcastContact");
  await see("Anyone in direct radio range");
  await click("#approve");
  await see("Broadcast River to nearby nodes");
  await click("#contactInfo .return");
  await page.locator("#people .entry").filter({hasText:"Summit"}).locator(".summary").click();
  await click("#removeContact");
  await click("#approve");
  await see("Summit removed from contacts");
  await fits();
  await button("Settings");
  await fits();
  await button("Refresh stats");
  await see("Stats updated.");
  await button("Read sensors");
  await see("21 °C");
  await button("Zero Hop");
  await see("Advert sent.");
  await button("Flood");
  await see("Advert sent.");
  await button("Sync time");
  await see("Device time synced.");
  for (const [key, value] of Object.entries({name:"<b>Test</b>", lat:"42", lon:"-110", freq:"915.25",
      bw:"125", sf:"9", cr:"6", power:"-3"})) await page.fill("#" + key, value);
  await click("#policy");
  await page.selectOption("#base","2");
  await page.selectOption("#location","1");
  await page.selectOption("#environment","2");
  await click("#multi");
  await button("Save public info");
  await see("Public info saved.");
  await button("Save preferences");
  await see("Preferences saved.");
  await click("#auto4");
  await page.fill("#hops","0");
  await click("#manual");
  await button("Save contact settings");
  await see("Contact settings saved.");
  await page.selectOption("#pathMode","2");
  await click("#repeat");
  await button("Save radio");
  await see("Choose an allowed repeat frequency");
  await click("#repeat");
  await button("Save radio");
  await see("Radio saved.");
  await page.fill("#rx", "2.375");
  await page.fill("#airtime", "4.125");
  await button("Save tuning");
  await see("Tuning saved.");
  await page.fill("#pin", "321654");
  await button("Save PIN");
  await see("PIN saved.");
  await page.locator("#variables input").first().fill("0");
  await button("Save variables");
  await see("Variables saved.");
  await page.fill("#scopeName", "Coast");
  await page.fill("#scopeKey", "ab".repeat(16));
  await button("Save scope");
  await see("Default scope saved.");
  await page.selectOption("#scopeMode", "none");
  await button("Apply scope");
  await see("Session scope applied.");
  await page.fill("#confirmReset", "RESET");
  assert(await page.isEnabled("#danger button"));
  await click("#danger button");
  await page.mouse.click(5,5);
  assert.equal(await page.inputValue("#confirmReset"),"RESET");
  await page.fill("#confirmReset", "reset");
  assert(await page.isDisabled("#danger button"));
  await fits();
  await page.setViewportSize({width:1280,height:800});
  await page.emulateMedia({colorScheme:"light"});
  const reconnect = async other => {
    await page.evaluate(other => {
      window.otherRadio = other;
      window.mockSocket.close();
    }, other);
    await see("Disconnected");
    await page.getByText("Connected", {exact:true}).waitFor();
  };
  await reconnect(false);
  assert.equal(await page.getAttribute("html", "data-theme"), "dark");
  assert.deepEqual((await threads.locator("strong").allTextContents()).slice(0,4), ["Public","#ridge","River","Camp"]);
  await see("On my way");
  await reconnect(true);
  assert.equal(await page.textContent("#unread"), "");
  await click("#threads strong:text-is('River')");
  await see("No messages yet.");
  await page.fill("#body", "Other radio");
  await button("Send");
  await see("Confirmed");
  await reconnect(false);
  await click("#threads strong:text-is('River')");
  await see("Are you at the trailhead?");
  assert.equal(await page.locator("#log .message").count(), 4);
  assert.equal(tickets.length, 7);
  assert.equal(new Set(tickets).size, tickets.length);
  await fits();
  await button("Settings");
  for (const [id,value] of Object.entries({power:"-3", freq:"915.25", bw:"125", sf:"9", cr:"6", pathMode:"2",
      rx:"2.375", airtime:"4.125", hops:"0", base:"2", location:"1", environment:"2", pin:"321654",
      scopeName:"Coast", scopeKey:"ab".repeat(16), scopeMode:"default", confirmReset:""})) {
    assert.equal(await page.inputValue("#"+id), value, id);
  }
  assert.equal(await page.locator("#variables input").first().inputValue(), "0");
  for (const id of ["multi","policy","auto2","auto4"]) assert(await page.isChecked("#"+id));
  assert.equal(await page.inputValue("#lat"), "42");
  assert.equal(await page.isChecked("#manual"), false);
  assert.equal(await page.textContent("#node"), "<b>Test</b>");
  await page.fill("#localCommand","xx|get name");
  await page.press("#localCommand","Enter");
  await page.locator("#localTranscript").getByText("<b>Test</b>",{exact:true}).waitFor();
  assert.equal(await page.locator("#localTranscript b").count(),0);
  await see("other apps won’t get them");
  await button("Clear message history on this browser");
  await page.keyboard.press("Escape");
  await click("[data-view=chats]");
  await see("Camp is open.");
  await button("Settings");
  await button("Clear message history on this browser");
  await click("#approve");
  await see("Message history cleared.");
  assert.deepEqual(await reload(), [10]);
  assert.equal(await page.textContent("#unread"), "");
  await click("#threads strong:text-is('River')");
  await see("No messages yet.");
  await click("#threads strong:text-is('Public')");
  await see("No messages yet.");
  await click("[data-view=channels]");
  await click("#channel-0-details");
  await click("#removeGroup");
  await click("#removeChannel [value=remove]");
  await click("#restorePublic");
  await click("#saveChannel");
  await see("Public joined in slot 0");
  await click("[data-view=chats]");
  const second = await browser.newPage();
  await second.addInitScript(() => {
    Object.defineProperty(window, "indexedDB", {
      get() { throw new DOMException("Blocked", "SecurityError"); }
    });
    window.WebSocket = class extends WebSocket {
      constructor(...args) {
        super(...args);
        this.addEventListener("message",event => {
          if (new Uint8Array(event.data)[0] === 0x82) event.stopImmediatePropagation();
        });
      }
      send(data) {
        if (window.dropSend && data[0] === 3) {
          window.dropSend = false;
          return this.close();
        }
        super.send(data);
      }
    };
  });
  let attempts = 0;
  second.on("websocket", () => attempts++);
  await login(second);
  await second.getByText("Another client is connected.").waitFor();
  await second.waitForTimeout(2200);
  assert.equal(attempts, 1);
  await button("Log out");
  await page.waitForSelector("#login");
  // The busy page takes over by itself once the slot is free.
  await second.getByText("Connected", {exact:true}).waitFor({timeout:20000});
  await second.getByText("Browser storage unavailable.").waitFor();
  await second.getByText("Signal check").first().waitFor();
  // River's route has been reset. Inferred flood repeats cannot confirm a DM.
  await second.click("#threads strong:text-is('River')");
  await second.fill("#body","Any news?");
  await second.press("#body","Enter");
  const unconfirmed = second.locator("#log .mine");
  await unconfirmed.getByText(/Sent · no confirmation · heard 3 repeats \(inferred\)/).waitFor({timeout:15000});
  assert.equal(await unconfirmed.locator(".resend").count(),0);
  await second.click("#threads strong:text-is('Public')");
  await second.fill("#body","x".repeat(147));
  await second.press("#body","Enter");
  await second.getByText(/too long to track repeats/).waitFor();
  await second.evaluate(() => window.dropSend = true);
  await second.fill("#body","Still there?");
  await second.press("#body","Enter");
  const uncertain = second.locator("#log .mine").filter({hasText:"Send uncertain"});
  await uncertain.getByRole("button",{name:"Resend"}).click();
  assert.doesNotMatch(await uncertain.textContent(),/repeat/);
  await second.locator("#log .mine").last().getByRole("button",{name:"heard 1 repeat",exact:true}).waitFor();
  await second.click("#logout");
  await second.waitForSelector("#login");
  await reducedDevice(browser);
  await failedUpgrade(browser, 1);
  await failedUpgrade(browser, 2);
  await nonObserver(browser);
  assert.deepEqual(errors, []);
  console.log("Companion browser smoke test passed");
}

(async () => {
  const browser = await chromium.launch({executablePath:process.env.CHROMIUM});
  try {
    await test(browser);
  } finally {
    await browser.close();
  }
})().catch(error => {
  console.error(error, errors);
  process.exitCode = 1;
});
