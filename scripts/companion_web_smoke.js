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
  if (wrong) {
    await page.fill("#password", "incorrect");
    await page.press("#password", "Enter");
    await page.getByText("Incorrect web password.").waitFor();
  }
  await page.fill("#password", "meshcore");
  await page.press("#password", "Enter");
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
    window.WebSocket = class extends Original {
      constructor(...args) {
        super(...args);
        window.mockSocket = this;
      }
    };
  });
  await login(page, true);
  await page.getByText("Connected", {exact:true}).waitFor();
  await see("Camp is open.");
  await fits();
  await page.fill("#filter", "river");
  await click("#threads button");
  await see("Are you at the trailhead?");
  await page.fill("#body", "<em>hello</em>");
  await button("Send");
  await see("Confirmed");
  assert.equal(await page.locator("#log em").count(), 0);
  await fits();
  await button("All chats");
  await page.fill("#filter", "");
  await click("#threads button:has-text('Public')");
  await page.fill("#body", "On my way");
  await button("Send");
  await see("Sent");
  await see("Signal check");
  await button("Contacts");
  await button("Add contact");
  const river = page.locator(".entry").filter({hasText:"River"});
  await river.getByText("Reset path").click();
  await see("Path reset.");
  await river.getByText("Share").click();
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
  await button("Device");
  await fits();
  await button("Refresh stats");
  await see("Stats updated.");
  await button("Zero-hop");
  await see("Advert sent.");
  await button("Flood");
  await see("Advert sent.");
  await button("Sync time");
  await see("Device time synced.");
  for (const [key, value] of Object.entries({name:"<b>Test</b>", lat:"42", lon:"-110", freq:"915.25",
      bw:"125", sf:"9", cr:"6", power:"-3"})) await page.fill("#" + key, value);
  await click("#manual");
  await button("Save node");
  await see("Node saved.");
  await button("Save radio");
  await see("Radio saved.");
  await page.setViewportSize({width:1280,height:800});
  await page.emulateMedia({colorScheme:"light"});
  await page.evaluate(() => window.mockSocket.close());
  await see("Disconnected");
  await page.getByText("Connected", {exact:true}).waitFor();
  assert.equal(tickets.length, 2);
  assert.notEqual(tickets[0], tickets[1]);
  await fits();
  await button("Device");
  assert.equal(await page.inputValue("#power"), "-3");
  assert.equal(await page.inputValue("#lat"), "42");
  assert.equal(await page.isChecked("#manual"), false);
  assert.equal(await page.textContent("#node"), "<b>Test</b>");
  const second = await browser.newPage();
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
  await second.click("#logout");
  await second.waitForSelector("#login");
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
