"use strict";

// Optional browser test against a freshly started companion_web_mock.py --interval 3.
const assert = require("node:assert/strict");
const {chromium} = require("playwright");
const url = process.argv[2] || "http://127.0.0.1:8080";
const errors = [];

async function login(page, wrong = false) {
  page.on("pageerror", error => errors.push(error.message));
  page.on("dialog", dialog => dialog.accept());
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
  assert.equal(await page.getAttribute("html", "data-theme"), "dark");
  for (const id of ["repeat","pathMode","multi","policy","tuning","scope","override","custom","autoConfig","danger"]) {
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
  assert(!commands.some(data => [21,41,54,56,58,60,61,63].includes(data[0])));
  await page.click("#logout");
  await page.waitForSelector("#login");
  await page.close();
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
    window.drained = [];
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
          // Simulate a different radio at the same address with the same key prefix.
          if (code === 5 && window.otherRadio) bytes[35] ^= 1;
          if (code === 18 && bytes[1] === 2 && sessionStorage.rekey) bytes[34] ^= 1;
          if ([7, 8, 10, 16, 17].includes(code)) window.drained.push(code);
        });
      }
      send(data) {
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
  await see("Confirmed");
  assert.equal(await page.locator("#log em").count(), 0);
  await page.evaluate(() => window.rejectNext = true);
  await page.fill("#body", "Second try");
  await button("Send");
  await see("Failed");
  await fits();
  await button("All chats");
  await page.fill("#filter", "");
  await click("#threads button:has-text('Public')");
  await page.fill("#body", "On my way");
  await button("Send");
  await see("Sent");
  await see("Signal check");
  await page.waitForFunction(() => window.drained.filter(code => code === 10).length >= 2);
  assert.deepEqual(await reload(), [10]);
  assert.equal(await page.textContent("#unread"), "2");
  await click("#threads strong:text-is('River')");
  await see("Are you at the trailhead?");
  await see("<em>hello</em>");
  await see("Confirmed");
  await see("Failed");
  assert.equal(await page.locator("#log .message").count(), 3);
  assert.equal(await page.locator("#log em").count(), 0);
  await button("All chats");
  await click("#threads button:has-text('Public')");
  await page.locator("#log .message").filter({hasText:"Radio check"}).getByText("River", {exact:true}).waitFor();
  await see("On my way");
  await see("Sent");
  await see("Signal check");
  await button("All chats");
  await see("Clear above the pass.");
  await page.evaluate(() => sessionStorage.rekey = "yes");
  assert.deepEqual(await reload(), [10]);
  await click("#threads strong:text-is('#ridge')");
  await see("No messages yet.");
  await button("All chats");
  await click("#threads strong:text-is('Public')");
  await see("On my way");
  await button("Contacts");
  await button("Add contact");
  const river = page.locator(".entry").filter({hasText:"River"});
  await page.selectOption("#type", "4");
  assert.equal(await page.locator("#people .entry").count(), 1);
  await see("Weather Station");
  await page.selectOption("#type", "");
  await river.locator(".favourite").click();
  await page.waitForSelector("#people .entry:first-child strong:text-is('River')");
  assert.equal(await river.locator(".favourite").getAttribute("aria-pressed"), "true");
  await river.locator("summary").click();
  assert.equal(await river.locator("input").first().isChecked(), true);
  await river.getByText("Advert Path").click();
  await river.locator("details small").filter({hasText:/[0-9]:[0-9].*12 → 34/}).waitFor();
  await river.getByText("Reset Path").click();
  await see("Path reset.");
  await river.getByText("Share Contact").click();
  await see("Contact shared");
  await page.locator(".entry").filter({hasText:"Summit"}).getByText("Remove").click();
  await page.getByText("Summit", {exact:true}).last().waitFor({state:"hidden"});
  await fits();
  await button("Channels");
  await button("Add channel");
  await button("Cancel");
  await button("Add channel");
  await page.fill("#channelName", "#test");
  await button("Save channel");
  await see("Channel saved.");
  const group = page.locator(".entry").filter({hasText:"#test"});
  await group.getByText("Edit").click();
  await page.fill("#channelName", "Crew");
  await page.fill("#secret", "00".repeat(16));
  await button("Save channel");
  await see("cannot be all zeros");
  await page.fill("#secret", "ab".repeat(16));
  await button("Save channel");
  await page.locator(".entry").filter({hasText:"Crew"}).getByText("Remove").click();
  await see("Channel removed.");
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
  assert.equal(await page.locator("#log .message").count(), 3);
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
  await see("other apps won’t get them");
  page.removeAllListeners("dialog");
  page.once("dialog", dialog => dialog.dismiss());
  await button("Clear message history on this browser");
  await click("[data-view=chats]");
  await see("Camp is open.");
  await button("Settings");
  page.once("dialog", dialog => dialog.accept());
  await button("Clear message history on this browser");
  await see("Message history cleared.");
  assert.deepEqual(await reload(), [10]);
  assert.equal(await page.textContent("#unread"), "");
  await click("#threads strong:text-is('River')");
  await see("No messages yet.");
  await click("#threads strong:text-is('Public')");
  await see("No messages yet.");
  const second = await browser.newPage();
  await second.addInitScript(() => Object.defineProperty(window, "indexedDB", {
    get() { throw new DOMException("Blocked", "SecurityError"); }
  }));
  let attempts = 0;
  second.on("websocket", () => attempts++);
  await login(second);
  await second.getByText("Another client is connected.").waitFor();
  await second.waitForTimeout(2200);
  assert.equal(attempts, 1);
  await button("Log out");
  await page.waitForSelector("#login");
  await second.click("#retry");
  await second.getByText("Connected", {exact:true}).waitFor();
  await second.getByText("Browser storage unavailable.").waitFor();
  await second.getByText("Signal check").first().waitFor();
  await second.click("#logout");
  await second.waitForSelector("#login");
  await reducedDevice(browser);
  await failedUpgrade(browser, 1);
  await failedUpgrade(browser, 2);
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
