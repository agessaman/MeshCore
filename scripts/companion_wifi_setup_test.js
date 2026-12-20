"use strict";

// Run scripts/generate_companion_web.py first. Set CHROMIUM_PATH to use a local browser.
const assert = require("node:assert/strict");
const {readFileSync} = require("node:fs");
const {join} = require("node:path");
const {gunzipSync} = require("node:zlib");
const {chromium} = require("playwright");

async function test(browser) {
  const header = readFileSync(join(__dirname, "../examples/companion_radio/CompanionWifiSetupAsset.h"), "utf8");
  const html = gunzipSync(Buffer.from(header.match(/0x[\da-f]{2}/g).map(Number)));
  const page = await browser.newPage({viewport:{width:360,height:740}});
  const errors = [], attempts = [];
  const ssid = 'Library & <img src=x> "5"';
  const networks = [{ssid,rssi:-46,secure:true},{ssid:"Guest",rssi:-70,secure:false}];
  let scans = 0, waiting = true, state = "ready", loseStatus = false;
  page.setDefaultTimeout(8000);
  page.on("pageerror", error => errors.push(error.message));
  await page.route("**/*", route => {
    const req = route.request();
    const path = new URL(req.url()).pathname;
    if (path === "/") return route.fulfill({body:html,contentType:"text/html; charset=utf-8"});
    if (path === "/status") {
      if (loseStatus) {
        loseStatus = false;
        return route.abort();
      }
      const json = {state,networks:waiting ? null : networks,limit:31};
      waiting = false;
      if (state === "joining") state = attempts.length === 3 ? "failed" : "joined";
      if (json.state === "joined") Object.assign(json, {ip:"10.0.0.8",port:80,mdns:"meshcore_A.local"});
      return route.fulfill({json});
    }
    if (path === "/scan") {
      ++scans;
      waiting = true;
      return route.fulfill({status:202,json:{}});
    }
    if (path === "/save") {
      attempts.push({method:req.method(),url:req.url(),origin:req.headers().origin,
                     fields:Object.fromEntries(new URLSearchParams(req.postData()))});
      if (attempts.length === 1) return route.fulfill({status:401,json:{}});
      if (attempts.length === 2) return route.fulfill({status:429,json:{retry_s:5}});
      state = "joining";
      loseStatus = attempts.length === 4;
      return route.fulfill({status:202,json:{}});
    }
    errors.push(req.url());
    return route.abort();
  });
  const site = "http://192.168.4.1";
  await page.goto(site);
  await page.click("#scan");
  await page.selectOption("#nearby", ssid);
  assert.equal(scans, 1);
  assert.equal(await page.inputValue("#ssid"), ssid);
  assert.match(await page.textContent("#nearby"), /-46 dBm · Secured.*-70 dBm · Open/);
  assert.equal(await page.locator("img").count(), 0);
  assert.ok(await page.evaluate(() => document.body.scrollWidth <= innerWidth));
  assert.ok(await page.locator("#scan").evaluate(button => button.offsetHeight <= 48));
  if (process.env.SCREENSHOTS) await page.screenshot({path:join(process.env.SCREENSHOTS, "setup.png")});
  await page.fill("#password", "pass & + = %");
  await page.fill("#web", "incorrect");
  await page.press("#web", "Enter");
  await page.getByText(/Incorrect MeshCore/).waitFor();
  assert.deepEqual(attempts[0], {method:"POST",url:site + "/save",origin:site,
      fields:{ssid,password:"pass & + = %",web:"incorrect"}});
  await page.fill("#web", "web secret");
  await page.click("#save");
  await page.getByText(/in 5 seconds/).waitFor();
  await page.click("#save");
  await page.getByText(/Could not connect/).waitFor();
  assert.equal(await page.inputValue("#ssid"), ssid);
  await page.fill("#ssid", "é".repeat(16));
  await page.click("#save");
  await page.getByText(/31 bytes/).waitFor();
  assert.equal(attempts.length, 3);
  await page.fill("#ssid", "Hidden + network");
  await page.fill("#password", "");
  await page.emulateMedia({colorScheme:"dark"});
  await page.click("#save");
  await page.getByText(/Waiting for the radio/).waitFor();
  await page.getByText(/Connected\./).waitFor();
  assert.deepEqual(attempts[3].fields, {ssid:"Hidden + network",password:"",web:"web secret"});
  assert.equal(await page.inputValue("#web"), "");
  assert.deepEqual(await page.locator("a").allTextContents(), ["http://10.0.0.8/","http://meshcore_A.local/"]);
  if (process.env.SCREENSHOTS) await page.screenshot({path:join(process.env.SCREENSHOTS, "joined.png")});
  await page.reload();
  await page.locator("#result").waitFor();
  assert.deepEqual(errors, []);
  console.log("Wi-Fi setup browser checks passed");
}

(async () => {
  const browser = await chromium.launch({executablePath:process.env.CHROMIUM_PATH});
  try { await test(browser); } finally { await browser.close(); }
})().catch(error => { console.error(error); process.exitCode = 1; });
