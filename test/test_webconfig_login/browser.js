// Run with Node against webui/index.html or the generator's --emit output.
const assert = require("node:assert/strict");
const crypto = require("node:crypto");
const fs = require("node:fs");
const vm = require("node:vm");

const html = fs.readFileSync(process.argv[2] || "webui/index.html", "utf8");
const script = html.split("<script>")[1].split("</script>")[0];
new vm.Script(script);
const login = script.slice(script.indexOf("function loginSha256"), script.indexOf("function doLogout"));
const nonce = "45642932870525261935930D25EABF7C";
const password = {value: "ABCDEF012345"};
const button = {};
let submit, request, entered = false;
const context = {
  TextEncoder,
  st: {},
  $(selector) {
    if (selector === "#login-form") return {addEventListener(event, fn) { submit = fn; }};
    return selector === "#login-pwd" ? password : button;
  },
  api: async () => ({nonce}),
  fetch: async (path, options) => {
    request = {path, body: JSON.parse(options.body)};
    return {status: 200, json: async () => ({ok: true})};
  },
  enterApp() { entered = true; }
};
vm.runInNewContext(login, context);

function proof(key) {
  return crypto.createHmac("sha256", key).update("WebConfig login v1:" + nonce).digest("hex").toUpperCase();
}
for (const key of ["", "password", "pāss🔒", "ABCDEF012345", "x".repeat(15), "x".repeat(65)]) {
  assert.equal(context.loginProof(key, nonce), proof(key));
}
submit({preventDefault() {}});
setImmediate(() => {
  assert.deepEqual(request, {path: "/api/login", body: {nonce, proof: proof("ABCDEF012345")}});
  assert.equal(password.value, "");
  assert.equal(button.disabled, false);
  assert.ok(entered);
});
