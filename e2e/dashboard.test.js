// Whole tasks in a real browser, against the running system: what is clicked in the
// dashboard has to change what visitors get. Run by scripts/e2e-test.ps1. Everything
// that a test changes is changed back.
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { readFileSync } from "node:fs";
import { createRequire } from "node:module";
import { after, before, test } from "node:test";
import { fileURLToPath } from "node:url";
import { chromium } from "playwright-core";

const root = fileURLToPath(new URL("..", import.meta.url));
const env = Object.fromEntries(
  readFileSync(`${root}/.env`, "utf8").split(/\r?\n/).filter((line) => /^\w+=/.test(line)).map((line) => [line.slice(0, line.indexOf("=")), line.slice(line.indexOf("=") + 1)]),
);
const DASHBOARD = "https://localhost:8090";
const SITE = "http://127.0.0.1:8080";
const compose = (...args) => execFileSync("docker", ["compose", "--project-directory", root, "--progress", "quiet", ...args], { stdio: "pipe" });

let browser;
let context;
let page;
let problems = [];

const site = async (path = "/") => {
  const response = await fetch(SITE + path);
  await response.arrayBuffer();
  return response.headers;
};
async function until(what, condition, seconds = 30) {
  const end = Date.now() + seconds * 1000;
  while (!(await condition())) {
    if (Date.now() > end) assert.fail(`not within ${seconds} s: ${what}`);
    await new Promise((resolve) => setTimeout(resolve, 200));
  }
}
const open = (path) => page.goto(DASHBOARD + path);
const heading = (name) => page.getByRole("heading", { name, exact: true, level: 1 });
async function login(target, email, password) {
  await target.getByLabel("Email address").fill(email);
  await target.getByLabel("Password").fill(password);
  await target.getByRole("button", { name: "Log in" }).click();
}
async function saveSettings() {
  await page.getByRole("button", { name: "Save changes" }).click();
  await page.getByRole("dialog").getByRole("button", { name: "Save changes" }).click();
  await page.getByText("You have unsaved changes.").waitFor({ state: "hidden" });
}
async function setEdgeState(action) {
  await open("/edges");
  await page.getByRole("button", { name: "Actions for edge-1" }).click();
  await page.getByRole("menuitem", { name: action }).click();
  await page.getByRole("dialog").getByRole("button", { name: action }).click();
  await page.getByRole("dialog").waitFor({ state: "hidden" });
}

before(async () => {
  browser = await chromium.launch({ channel: process.env.E2E_BROWSER ?? "msedge" });
  context = await browser.newContext({ ignoreHTTPSErrors: true, viewport: { width: 1440, height: 900 } });
  page = await context.newPage();
  page.on("pageerror", (error) => problems.push(error.message));
  page.on("console", (message) => {
    // The browser reports every refused request; the pages handle them.
    if (message.type() === "error" && !message.text().startsWith("Failed to load resource")) problems.push(message.text());
  });
});
after(() => browser?.close());

test("logging in leads to the page that was wanted", async () => {
  await open("/configuration");
  await login(page, env.CDN_ADMIN_EMAIL, "certainly wrong");
  await page.getByText("Wrong email address or password.").waitFor();
  await login(page, env.CDN_ADMIN_EMAIL, env.CDN_ADMIN_PASSWORD);
  await heading("Configuration").waitFor();
  await page.reload();
  await heading("Configuration").waitFor();
  const cookies = await context.cookies();
  assert.equal(cookies.length, 1);
  assert.ok(cookies[0].httpOnly && cookies[0].secure && cookies[0].sameSite === "Strict");
});

test("requests of visitors appear without a reload", async () => {
  await open("/logs?period=15m");
  const mark = `e2e-${Date.now()}`;
  await site(`/?${mark}`);
  await page.getByLabel("Address contains").fill(mark);
  await until("the request is in the log", async () => {
    await page.getByRole("button", { name: "Search" }).click();
    return (await page.getByRole("cell", { name: new RegExp(mark) }).count()) >= 2;  // Router and edge.
  });
  await open("/");
  const sending = setInterval(() => void site(), 50);
  try {
    await until("the diagram shows traffic", async () => /[1-9]\d*(\.\d)?\/s now/.test(await page.getByText(/\/s now/).innerText()));
  } finally {
    clearInterval(sending);
  }
});

test("clearing the cache makes edges ask the origin again", async () => {
  for (let i = 0; i < 4; i++) await site("/css/style.css");
  assert.equal((await site("/css/style.css")).get("x-cache"), "HIT");
  await open("/cache");
  await page.getByLabel("What", { exact: true }).selectOption("path");
  await page.getByLabel("Path", { exact: true }).fill("/css/");
  await page.getByRole("button", { name: "Clear…" }).click();
  await page.getByRole("dialog").getByRole("button", { name: "Clear cache" }).click();
  await page.getByRole("region", { name: "Last clearings" }).last().getByRole("row").nth(1).getByText("Done on all edges").waitFor();
  assert.equal((await site("/css/style.css")).get("x-cache"), "MISS");
});

test("a header set in the dashboard reaches visitors", async () => {
  await open("/configuration");
  await page.getByRole("button", { name: "Add header" }).click();
  await page.getByLabel("Name", { exact: true }).last().fill("X-E2E");
  await page.getByLabel("Value", { exact: true }).last().fill("works");
  await saveSettings();
  await until("the header is there", async () => (await site()).get("x-e2e") === "works");
  await page.getByRole("button", { name: "Remove header X-E2E" }).click();
  await saveSettings();
  await until("the header is gone", async () => !(await site()).has("x-e2e"));
});

test("settings that nodes would refuse are explained", async () => {
  await open("/configuration");
  await page.getByRole("button", { name: "Add header" }).click();
  await page.getByLabel("Name", { exact: true }).last().fill("Content-Length");
  await page.getByRole("button", { name: "Save changes" }).click();
  await page.getByRole("dialog").getByRole("button", { name: "Save changes" }).click();
  await page.getByRole("alert").getByText(/cannot set Content-Length/).first().waitFor();
  await page.getByRole("button", { name: "Discard" }).click();
});

test("an edge in maintenance gets no visitors", async () => {
  await setEdgeState("Start maintenance");
  await until("only the other edge answers", async () => {
    const answers = await Promise.all(Array.from({ length: 6 }, () => site()));
    return answers.every((headers) => !headers.get("via").includes("edge-1"));
  });
  await setEdgeState("Enable");
  await until("it is back", async () => (await site()).get("via").includes("edge-1"));
});

test("a failed edge is reported at once, and visitors notice nothing", async () => {
  await open("/edges");
  const row = page.getByRole("row", { name: /edge-1/ });
  await row.getByText("Online").waitFor();
  compose("kill", "edge1");
  try {
    for (let i = 0; i < 20; i++) assert.equal((await fetch(SITE)).status, 200);
    await row.getByText("Offline").waitFor({ timeout: 20_000 });  // Without a reload.
  } finally {
    compose("start", "edge1");
  }
  await row.getByText("Online").waitFor({ timeout: 40_000 });
});

test("a new viewer chooses a password and sees only what the role allows", async () => {
  const email = `e2e-${Date.now()}@example.com`;
  await open("/settings?section=users");
  await page.getByRole("button", { name: "Add user" }).click();
  await page.getByLabel("Name", { exact: true }).fill("E2E viewer");
  await page.getByLabel("Email address").fill(email);
  await page.getByRole("dialog").getByRole("button", { name: "Add user" }).click();
  const link = await page.getByLabel("Link", { exact: true }).innerText();
  await page.getByRole("button", { name: "Close" }).click();

  const other = await browser.newContext({ ignoreHTTPSErrors: true });
  try {
    const theirs = await other.newPage();
    await theirs.goto(link);
    await theirs.getByLabel("New password").fill("a long password");
    await theirs.getByLabel("The same again").fill("a long password");
    await theirs.getByRole("button", { name: "Save password" }).click();
    await login(theirs, email, "a long password");
    await theirs.getByRole("heading", { name: "Overview" }).waitFor();
    assert.equal(await theirs.getByRole("link", { name: "Logs" }).count(), 0);
    await theirs.goto(`${DASHBOARD}/edges`);
    await theirs.getByRole("cell", { name: /edge-1/ }).first().waitFor();
    assert.equal(await theirs.getByRole("button", { name: "Add edge" }).count(), 0);

    const row = page.getByRole("row", { name: new RegExp(email) });
    await row.getByRole("button", { name: "Delete" }).click();
    await page.getByLabel(`Type ${email} to confirm`).fill(email);
    await page.getByRole("dialog").getByRole("button", { name: "Delete" }).click();
    await row.waitFor({ state: "hidden" });
    await theirs.getByRole("heading", { name: "Log in to CDN control" }).waitFor({ timeout: 40_000 });
  } finally {
    await other.close();
  }
});

test("every page works for everybody: no errors, no overflow, accessible in both themes", async () => {
  const axe = createRequire(import.meta.url).resolve("axe-core/axe.min.js");
  const source = readFileSync(axe, "utf8");
  const edge = await page.evaluate(async () => (await (await fetch("/api/edges")).json()).data[0].id);
  const pages = ["/", "/analytics", "/edges", `/edges/${edge}`, "/origins", "/cache", "/routing", "/configuration", "/logs", "/settings", "/settings?section=keys", "/settings?section=users", "/settings?section=system", "/settings?section=audit", "/nowhere"];
  const found = [];
  for (const colorScheme of ["light", "dark"]) {
    await page.emulateMedia({ colorScheme, reducedMotion: "reduce" });
    for (const path of pages) {
      await open(path);
      await page.locator("h1").waitFor();
      await page.getByRole("status", { name: "Loading" }).first().waitFor({ state: "detached" }).catch(() => {});
      // Not as a script of the page: its policy rightly forbids that.
      await page.evaluate(source);
      const { violations } = await page.evaluate(() => globalThis.axe.run(document, { runOnly: ["wcag2a", "wcag2aa", "wcag21a", "wcag21aa"] }));
      for (const { id, nodes } of violations) found.push(`${colorScheme} ${path} ${id}: ${nodes[0].target} (${nodes.length}) ${nodes[0].failureSummary.split("\n")[1] ?? ""}`);
      if (colorScheme === "light") {
        await page.setViewportSize({ width: 360, height: 740 });
        await page.waitForTimeout(500);  // Charts adapt to the new width.
        const excess = await page.evaluate(() => document.documentElement.scrollWidth - innerWidth);
        if (excess > 0) found.push(`${path} is ${excess} px too wide on a phone`);
        await page.setViewportSize({ width: 1440, height: 900 });
      }
    }
  }
  assert.deepEqual(found, []);
});

test("logging out ends the session", async () => {
  await page.emulateMedia({ colorScheme: null, reducedMotion: null });
  await open("/");
  const [cookie] = await context.cookies();
  await page.getByRole("button", { name: "Administrator" }).click();
  await page.getByRole("menuitem", { name: "Log out" }).click();
  await page.getByRole("heading", { name: "Log in to CDN control" }).waitFor();
  await context.addCookies([cookie]);
  assert.equal(await page.evaluate(async () => (await fetch("/api/auth/me")).status), 401);
  assert.deepEqual(problems, []);
});
