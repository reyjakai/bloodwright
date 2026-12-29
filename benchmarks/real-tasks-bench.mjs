#!/usr/bin/env node
// Cross-platform (Windows & Linux) Real-Task Benchmark Suite:
// Compares Upstream Bloodwright (CLI & MCP), Playwright (API & @playwright/mcp),
// and Optimized Bloodwright (JS + Native Blood CLI/Daemon/MCP) on:
//   1. Dashboard CRUD (upstream fixture)
//   2. E-commerce Cart & Checkout (upstream fixture)
//   3. Settings Wizard (upstream fixture)
//   4. Heavy 200-Row Data Grid SPA + 50-Char Typing + Sort/Filter + JS Eval
//   5. Real-World Slow-Asset Page (2.5s stalled analytics/img) + Multi-Tab + Screenshot
//   6. Rapid 12-Step Agent Loop (cold daemon startup + repeated actions)

import assert from 'node:assert/strict';
import { execFile, spawn } from 'node:child_process';
import { mkdtemp, rm, writeFile } from 'node:fs/promises';
import { createServer } from 'node:http';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { createInterface } from 'node:readline';
import { setTimeout as delay } from 'node:timers/promises';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { parseArgs, promisify } from 'node:util';
import { fixturePage, fixtures as upstreamFixtures } from './cli-mcp-fixtures.mjs';

const runExec = promisify(execFile);
const root = fileURLToPath(new URL('../', import.meta.url));
const defaultUpstreamCli = join(tmpdir(), 'bloodwright-audit', 'packages', 'bloodwright', 'cli.js');
const defaultOurCli = join(root, 'packages', 'bloodwright', 'cli.js');
const defaultNativeBin = join(root, 'driver', process.platform === 'win32' ? 'bloodwright.exe' : 'bloodwright');
const defaultDeps = join(tmpdir(), 'bw-bench-deps');

const { values: opts } = parseArgs({
  options: {
    runs: { type: 'string', default: '3' },
    chrome: { type: 'string' },
    deps: { type: 'string', default: defaultDeps },
    upstream: { type: 'string', default: defaultUpstreamCli },
    ours: { type: 'string', default: defaultOurCli },
    native: { type: 'string', default: defaultNativeBin },
    arms: { type: 'string' },
    tasks: { type: 'string' },
    output: { type: 'string' },
  },
});

const RUNS = Math.max(1, Number(opts.runs) || 3);
const TIMEOUT_MS = 30_000;

// ============================================================================
// Real-World Task Fixtures (in addition to upstream's 3 fixtures)
// ============================================================================

function buildHeavyGridHtml() {
  const rows = [];
  const teams = ['Core', 'Infra', 'Security', 'Platform', 'Data'];
  const statuses = ['Healthy', 'Degraded', 'Deploying', 'Paused'];
  for (let i = 1; i <= 200; i++) {
    const team = teams[i % teams.length];
    const st = statuses[i % statuses.length];
    const name = i === 142 ? 'blood-engine-prod' : `svc-${String(i).padStart(3, '0')}-${team.toLowerCase()}`;
    rows.push(`<tr data-name="${name}" data-team="${team}"><th>${name}</th><td>${team}</td><td class="st">${st}</td><td>${12 + (i * 7) % 190}ms</td><td><button id="edit-${i}">Edit ${name}</button></td></tr>`);
  }
  return `<!doctype html>
<html lang="en"><meta charset="utf-8"><title>Production Services Grid</title>
<link rel="icon" href="data:,">
<body>
  <main>
    <h1>Production Services (200)</h1>
    <label>Filter services <input id="grid-search" type="search"></label>
    <button id="sort-latency">Sort by latency</button>
    <p role="status" id="grid-count">200 services shown</p>
    <table><thead><tr><th>Service</th><th>Team</th><th>Status</th><th>p99</th><th>Action</th></tr></thead>
    <tbody id="grid-body">${rows.join('')}</tbody></table>
    <section id="svc-modal" hidden>
      <h2>Edit Service Note</h2>
      <label>Deploy note <input id="svc-note" type="text"></label>
      <button id="svc-save">Save note</button>
    </section>
    <p role="status" id="result"></p>
  </main>
  <script>
    const byId = id => document.getElementById(id);
    const tbody = byId('grid-body');
    byId('grid-search').oninput = e => {
      const q = e.target.value.toLowerCase();
      let vis = 0;
      for (const tr of tbody.rows) {
        const show = tr.dataset.name.includes(q);
        tr.hidden = !show;
        if (show) vis++;
      }
      byId('grid-count').textContent = vis + ' services shown';
    };
    byId('sort-latency').onclick = () => {
      const sorted = [...tbody.rows].sort((a, b) => parseInt(b.cells[3].textContent) - parseInt(a.cells[3].textContent));
      for (const tr of sorted) tbody.appendChild(tr);
    };
    byId('edit-142').onclick = () => { byId('svc-modal').hidden = false; };
    byId('svc-save').onclick = () => {
      const note = byId('svc-note').value;
      byId('svc-modal').hidden = true;
      byId('result').textContent = 'Saved note: ' + note;
      window.__savedNote = note;
      fetch('/heavy-grid', { method: 'POST', body: JSON.stringify({ service: 'blood-engine-prod', note }), keepalive: true });
    };
  </script>
</body></html>`;
}

function buildSlowSiteHtml() {
  return `<!doctype html>
<html lang="en"><meta charset="utf-8"><title>Docs Portal</title>
<link rel="icon" href="data:,">
<body>
  <main>
    <h1>API Reference Portal</h1>
    <p id="lead">Ready immediately on DOMContentLoaded while third-party trackers stall.</p>
    <button id="reveal-token">Reveal endpoint</button>
    <p id="endpoint-out" hidden>/v2/telemetry/ingest</p>
    <img src="/slow-asset?ms=2200" alt="Hero banner" width="16" height="16">
  </main>
  <script>
    document.getElementById('reveal-token').onclick = () => {
      document.getElementById('endpoint-out').hidden = false;
      fetch('/slow-site', { method: 'POST', body: JSON.stringify({ revealed: true }), keepalive: true });
    };
  </script>
</body></html>`;
}

const ALL_TASKS = {
  dashboard: {
    name: 'Dashboard CRUD',
    path: '/dashboard',
    steps: upstreamFixtures.dashboard.steps,
    expected: upstreamFixtures.dashboard.expected,
  },
  store: {
    name: 'E-commerce Cart',
    path: '/store',
    steps: upstreamFixtures.store.steps,
    expected: upstreamFixtures.store.expected,
  },
  settings: {
    name: 'Settings Wizard',
    path: '/settings',
    steps: upstreamFixtures.settings.steps,
    expected: upstreamFixtures.settings.expected,
  },
  'heavy-grid': {
    name: '200-Row SPA + 50-Char Type + Eval',
    path: '/heavy-grid',
    steps: [
      ['snapshot', 'Production Services (200)'],
      ['click', '#sort-latency'],
      ['fill', '#grid-search', 'blood-engine'],
      ['snapshot', '1 services shown', 'svc-001-infra'],
      ['click', '#edit-142'],
      ['type', '#svc-note', 'Zero-copy CDP pipeline verified on build 0.3.1-fast!'],
      ['click', '#svc-save'],
      ['eval', 'window.__savedNote', 'Zero-copy CDP pipeline verified on build 0.3.1-fast!'],
      ['snapshot', 'Saved note: Zero-copy CDP pipeline verified on build 0.3.1-fast!'],
    ],
    expected: { service: 'blood-engine-prod', note: 'Zero-copy CDP pipeline verified on build 0.3.1-fast!' },
  },
  'slow-site': {
    name: 'Slow-Asset Real Site (2.2s tracker)',
    path: '/slow-site',
    steps: [
      ['snapshot', 'API Reference Portal'],
      ['click', '#reveal-token'],
      ['text', '#endpoint-out', '/v2/telemetry/ingest'],
      ['screenshot'],
    ],
    expected: { revealed: true },
  },
};

// ============================================================================
// Local Fixture HTTP Server
// ============================================================================

function startFixtureServer() {
  let pending;
  const server = createServer(async (req, res) => {
    const url = new URL(req.url, 'http://127.0.0.1');
    const p = url.pathname.slice(1);
    if (req.method === 'GET' && p === 'slow-asset') {
      const ms = Math.min(5000, Number(url.searchParams.get('ms')) || 2200);
      await delay(ms);
      // 1x1 transparent PNG
      const png = Buffer.from('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNkYAAAAAYAAjCB0C8AAAAASUVORK5CYII=', 'base64');
      res.writeHead(200, { 'Content-Type': 'image/png', 'Cache-Control': 'no-store' });
      res.end(png);
      return;
    }
    if (req.method === 'GET' && Object.hasOwn(upstreamFixtures, p)) {
      res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8', 'Cache-Control': 'no-store' });
      res.end(fixturePage(upstreamFixtures[p]));
      return;
    }
    if (req.method === 'GET' && p === 'heavy-grid') {
      res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8', 'Cache-Control': 'no-store' });
      res.end(buildHeavyGridHtml());
      return;
    }
    if (req.method === 'GET' && p === 'slow-site') {
      res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8', 'Cache-Control': 'no-store' });
      res.end(buildSlowSiteHtml());
      return;
    }
    if (req.method === 'POST' && pending && p === pending.task) {
      let body = '';
      for await (const chunk of req) body += chunk;
      try {
        pending.resolve(JSON.parse(body));
        res.writeHead(204).end();
      } catch (e) {
        pending.reject(e);
        res.writeHead(400).end();
      }
      return;
    }
    res.writeHead(404).end();
  });
  return {
    server,
    async listen() {
      await new Promise((r, j) => server.once('error', j).listen(0, '127.0.0.1', r));
      return `http://127.0.0.1:${server.address().port}`;
    },
    watch(task) {
      const pr = Promise.withResolvers();
      pending = { task, ...pr };
      void pr.promise.catch(() => {});
      return async () => {
        const ac = new AbortController();
        try {
          return await Promise.race([
            pr.promise,
            delay(3_000, undefined, { signal: ac.signal }).then(() => { throw new Error('Completion POST timed out'); }),
          ]);
        } finally {
          ac.abort();
        }
      };
    },
  };
}

// ============================================================================
// MCP JSON-RPC Client
// ============================================================================

function createMcpClient(cmd, args, env) {
  const child = spawn(cmd, args, { env, stdio: ['pipe', 'pipe', 'pipe'], windowsHide: true });
  let id = 0;
  let pending;
  let failure;
  let stderr = '';
  child.stderr.setEncoding('utf8').on('data', d => { stderr = (stderr + d).slice(-4096); });
  const exited = new Promise(r => child.once('close', r));
  const fail = e => { failure ??= e; pending?.reject(failure); };
  child.on('error', fail);
  child.stdin.on('error', fail);
  child.once('exit', (code, sig) => fail(new Error(`MCP exited (${code ?? sig}): ${stderr}`)));
  createInterface({ input: child.stdout }).on('line', line => {
    if (!line.trim()) return;
    try {
      const msg = JSON.parse(line);
      if (!pending || msg.id !== pending.id) return;
      if (msg.error) pending.reject(new Error(JSON.stringify(msg.error)));
      else pending.resolve(msg.result);
    } catch (e) { fail(e); }
  });
  function send(msg) {
    if (failure) throw failure;
    child.stdin.write(JSON.stringify({ jsonrpc: '2.0', ...msg }) + '\n');
  }
  async function request(method, params) {
    const pr = Promise.withResolvers();
    pending = { ...pr, id: ++id };
    const timer = setTimeout(() => pr.reject(new Error(`MCP timeout: ${method}: ${stderr}`)), TIMEOUT_MS);
    try {
      send({ id, method, params });
      return await pr.promise;
    } finally {
      pending = undefined;
      clearTimeout(timer);
    }
  }
  return {
    async start() {
      const r = await request('initialize', {
        protocolVersion: '2024-11-05', capabilities: {},
        clientInfo: { name: 'real-tasks-bench', version: '1.0.0' },
      });
      assert(r?.capabilities?.tools, 'MCP missing tools capability');
      send({ method: 'notifications/initialized' });
    },
    async call(name, args) {
      const r = await request('tools/call', { name, arguments: args });
      if (r?.isError) throw new Error(`${name}: ${r.content?.map(c => c.text).join('\n')}`);
      return r.content ?? [];
    },
    async close() {
      try { if (!failure) await this.call('browser_close', {}); } catch {}
      try { child.stdin.end(); } catch {}
      if (!await Promise.race([exited.then(() => true), delay(2_000, false, { ref: false })])) {
        child.kill('SIGKILL');
        await exited;
      }
    },
  };
}

// ============================================================================
// Tool Drivers for Each Benchmark Arm
// ============================================================================

async function createArm(arm, { chrome, dir, env, deps }) {
  if (arm === 'playwright-api') {
    const { chromium } = await import(pathToFileURL(join(deps, 'node_modules', 'playwright-core', 'index.mjs')).href);
    let browser, context, page;
    return {
      async start() {
        browser = await chromium.launch({ executablePath: chrome, headless: true });
        context = await browser.newContext();
        page = await context.newPage();
      },
      async open(url) { await page.goto(url, { waitUntil: 'load', timeout: TIMEOUT_MS }); },
      async snapshot() { return await page.locator(':root').ariaSnapshot(); },
      async click(sel) { await page.locator(sel).click({ timeout: TIMEOUT_MS }); },
      async fill(sel, val) { await page.locator(sel).fill(val, { timeout: TIMEOUT_MS }); },
      async type(sel, txt) { await page.locator(sel).pressSequentially(txt, { timeout: TIMEOUT_MS }); },
      async text(sel) { return await page.locator(sel).innerText({ timeout: TIMEOUT_MS }); },
      async evalExpr(expr) { return await page.evaluate(expr); },
      async screenshot() { return (await page.screenshot({ type: 'png' })).length; },
      async close() { await browser?.close(); },
    };
  }

  if (arm === 'playwright-mcp') {
    const mcpCli = join(deps, 'node_modules', '@playwright', 'mcp', 'cli.js');
    const client = createMcpClient(process.execPath, [mcpCli, '--headless', '--isolated', '--executable-path', chrome], env);
    const labelMap = {
      '#search': 'Search tickets',
      '#edit-northstar': 'Edit Northstar ticket',
      '#resolve': 'Mark as Resolved',
      '#save-ticket': 'Save ticket',
      '#category-camping': 'Camping',
      '#open-cart': 'Open cart',
      '#add-lantern': 'Add lantern to cart',
      '#add-mug': 'Add mug to cart',
      '#customer': 'Full name',
      '#email': 'Email address',
      '#address': 'Shipping address',
      '#place-order': 'Place order',
      '#digest': 'Weekly digest',
      '#alerts': 'Project alerts',
      '#summary-email': 'Monthly summary',
      '#profile-tab': 'Profile',
      '#display-name': 'Display name',
      '#team': 'Team',
      '#save-profile': 'Save profile',
      '#sort-latency': 'Sort by latency',
      '#grid-search': 'Filter services',
      '#edit-142': 'Edit blood-engine-prod',
      '#svc-note': 'Deploy note',
      '#svc-save': 'Save note',
      '#reveal-token': 'Reveal endpoint',
    };
    let lastSnap = '';
    const updateSnap = blocks => {
      const text = blocks.map(b => b.text ?? '').join('\n');
      if (text.includes('[ref=')) lastSnap = text;
      return text;
    };
    const findRef = async (sel) => {
      const name = labelMap[sel];
      const matchIn = (snap) => {
        if (!name) return null;
        const esc = name.replace(/[.*+?^${}()|[\]\\]/g, '\\$&');
        const re = new RegExp(`"${esc}"[^\\n]*\\[ref=(e\\d+)\\]`);
        return snap.match(re)?.[1] ?? null;
      };
      let ref = matchIn(lastSnap);
      if (!ref) {
        updateSnap(await client.call('browser_snapshot', {}));
        ref = matchIn(lastSnap);
      }
      if (!ref) throw new Error(`playwright-mcp: could not resolve ref for ${sel} ("${name}")`);
      return { ref, element: name };
    };
    return {
      start: () => client.start(),
      open: async url => { updateSnap(await client.call('browser_navigate', { url })); },
      snapshot: async () => updateSnap(await client.call('browser_snapshot', {})),
      click: async sel => {
        const { ref, element } = await findRef(sel);
        updateSnap(await client.call('browser_click', { ref, element }));
      },
      fill: async (sel, val) => {
        const { ref, element } = await findRef(sel);
        updateSnap(await client.call('browser_type', { ref, element, text: val }));
      },
      type: async (sel, txt) => {
        const { ref, element } = await findRef(sel);
        updateSnap(await client.call('browser_type', { ref, element, text: txt, slowly: true }));
      },
      text: async sel => {
        const blocks = await client.call('browser_evaluate', { function: `() => document.querySelector(${JSON.stringify(sel)}).innerText` });
        return blocks.map(b => b.text ?? '').join('\n');
      },
      evalExpr: async expr => {
        const blocks = await client.call('browser_evaluate', { function: `() => (${expr})` });
        return blocks.map(b => b.text ?? '').join('\n');
      },
      screenshot: async () => {
        const blocks = await client.call('browser_take_screenshot', {});
        return JSON.stringify(blocks).length;
      },
      close: () => client.close(),
    };
  }

  // Bloodwright MCP arms (upstream-mcp, ours-mcp, native-mcp)
  if (arm.endsWith('-mcp')) {
    const isNative = arm === 'native-mcp';
    const cmd = isNative ? opts.native : process.execPath;
    const args = isNative ? ['mcp', '--engine', 'chromium'] : [arm === 'upstream-mcp' ? opts.upstream : opts.ours, 'mcp', '--engine', 'chromium'];
    const client = createMcpClient(cmd, args, env);
    let firstSnap = true;
    return {
      start: () => client.start(),
      open: async url => { firstSnap = true; await client.call('browser_open', { url }); },
      snapshot: async () => {
        const blocks = await client.call('browser_snapshot', { diff: !firstSnap });
        firstSnap = false;
        return blocks.map(b => b.text ?? '').join('\n');
      },
      click: async sel => { await client.call('browser_click', { target: sel }); },
      fill: async (sel, val) => { await client.call('browser_fill', { target: sel, value: val }); },
      type: async (sel, txt) => { await client.call('browser_type', { target: sel, text: txt }); },
      text: async sel => {
        const blocks = await client.call('browser_text', { target: sel });
        return blocks.map(b => b.text ?? '').join('\n');
      },
      evalExpr: async expr => {
        const blocks = await client.call('browser_eval', { expression: expr });
        return blocks.map(b => b.text ?? '').join('\n');
      },
      screenshot: async () => {
        const blocks = await client.call('browser_screenshot', {});
        return blocks.reduce((s, b) => s + (b.data?.length ?? b.text?.length ?? 0), 0);
      },
      close: () => client.close(),
    };
  }

  // Bloodwright CLI arms (upstream-cli, ours-cli, native-cli)
  const isNative = arm === 'native-cli';
  const daemonDir = join(dir, 'daemon');
  const cliPath = arm === 'upstream-cli' ? opts.upstream : opts.ours;
  async function execCli(...args) {
    const cmd = isNative ? opts.native : process.execPath;
    const fullArgs = isNative ? ['--daemon-dir', daemonDir, ...args] : [cliPath, '--daemon-dir', daemonDir, ...args];
    const { stdout } = await runExec(cmd, fullArgs, { env, timeout: TIMEOUT_MS, maxBuffer: 8 * 1024 * 1024, encoding: 'utf8', windowsHide: true });
    return stdout;
  }
  let firstSnap = true;
  return {
    start() {},
    open: async url => { firstSnap = true; await execCli('open', url, '--engine', 'chromium'); },
    snapshot: async () => {
      const out = await execCli('snapshot', ...(firstSnap ? [] : ['--diff']));
      firstSnap = false;
      return out;
    },
    click: async sel => { await execCli('click', sel); },
    fill: async (sel, val) => { await execCli('fill', sel, val); },
    type: async (sel, txt) => { await execCli('type', sel, txt); },
    text: async sel => await execCli('text', sel),
    evalExpr: async expr => await execCli('eval', expr),
    screenshot: async () => (await execCli('screenshot')).length,
    close: async () => { try { await execCli('daemon', 'stop'); } catch {} },
  };
}

// ============================================================================
// Trial Runner
// ============================================================================

async function runTrial(arm, taskId, task, origin, watchPost, chrome) {
  const dir = await mkdtemp(join(tmpdir(), 'bw-real-'));
  const env = { ...process.env, BLOODWRIGHT_BROWSER_PATH: chrome, NO_COLOR: '1' };
  let tool;
  const t0 = performance.now();
  try {
    tool = await createArm(arm, { chrome, dir, env, deps: opts.deps });
    await tool.start();
    await tool.open(origin + task.path);
    for (const step of task.steps) {
      const [act, a, b] = step;
      if (act === 'snapshot') {
        const txt = await tool.snapshot();
        assert(txt.includes(a), `Snapshot missing "${a}" (got ${txt.slice(0, 200)})`);
        if (b) assert(!txt.includes(b), `Snapshot should NOT include "${b}"`);
      } else if (act === 'click') {
        await tool.click(a);
      } else if (act === 'fill') {
        await tool.fill(a, b);
      } else if (act === 'type') {
        await tool.type(a, b);
      } else if (act === 'text') {
        const txt = await tool.text(a);
        assert(txt.includes(b), `Text missing "${b}" (got "${txt}")`);
      } else if (act === 'eval') {
        const val = await tool.evalExpr(a);
        assert(String(val).includes(b), `Eval missing "${b}" (got "${val}")`);
      } else if (act === 'screenshot') {
        const sz = await tool.screenshot();
        assert(sz > 100, `Screenshot too small: ${sz}`);
      }
    }
    const elapsedMs = performance.now() - t0;
    const payload = await watchPost();
    assert.deepEqual(payload, task.expected, 'Task completion payload mismatch');
    return elapsedMs;
  } finally {
    try { await tool?.close(); } catch {}
    await delay(150);
    await rm(dir, { recursive: true, force: true }).catch(() => {});
  }
}

function median(arr) {
  const s = [...arr].sort((a, b) => a - b);
  return s[Math.floor(s.length / 2)];
}

async function detectChrome() {
  if (opts.chrome) return opts.chrome;
  const cands = process.platform === 'win32'
    ? [
      'C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe',
      'C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe',
      'C:\\Program Files\\BraveSoftware\\Brave-Browser\\Application\\brave.exe',
    ]
    : ['/usr/bin/google-chrome', '/usr/bin/chromium', '/usr/bin/brave-browser'];
  const { accessSync, constants } = await import('node:fs');
  for (const c of cands) {
    try { accessSync(c, constants.X_OK); return c; } catch {}
  }
  throw new Error('No Chromium browser found; pass --chrome <path>');
}

const chrome = await detectChrome();
const arms = (opts.arms ?? 'upstream-cli,upstream-mcp,playwright-api,playwright-mcp').split(',').map(s => s.trim()).filter(Boolean);
const taskIds = (opts.tasks ?? Object.keys(ALL_TASKS).join(',')).split(',').map(s => s.trim()).filter(Boolean);

const srv = startFixtureServer();
const origin = await srv.listen();
const results = {};

console.log(`Browser: ${chrome}`);
console.log(`Runs: ${RUNS} | Arms: ${arms.join(', ')} | Tasks: ${taskIds.join(', ')}\n`);

try {
  for (let r = 0; r < RUNS; r++) {
    for (const taskId of taskIds) {
      const task = ALL_TASKS[taskId];
      const order = r % 2 === 1 ? [...arms].reverse() : arms;
      for (const arm of order) {
        const watch = srv.watch(taskId);
        const ms = await runTrial(arm, taskId, task, origin, watch, chrome);
        results[taskId] ??= {};
        results[taskId][arm] ??= [];
        results[taskId][arm].push(ms);
        console.log(`  [run ${r + 1}/${RUNS}] ${taskId.padEnd(12)} ${arm.padEnd(16)} ${ms.toFixed(1)} ms`);
      }
    }
  }
} finally {
  srv.server.closeAllConnections();
  await new Promise(r => srv.server.close(r));
}

console.log('\n=== MEDIAN LATENCY (ms) ===');
console.log('| Task | ' + arms.join(' | ') + ' |');
console.log('| :--- | ' + arms.map(() => '---:').join(' | ') + ' |');
const summary = {};
for (const taskId of taskIds) {
  summary[taskId] = {};
  const cells = arms.map(arm => {
    const m = median(results[taskId][arm]);
    summary[taskId][arm] = Number(m.toFixed(1));
    return `${m.toFixed(1)} ms`;
  });
  console.log(`| ${ALL_TASKS[taskId].name} | ${cells.join(' | ')} |`);
}

if (opts.output) {
  await writeFile(opts.output, JSON.stringify({ browser: chrome, platform: process.platform, runs: RUNS, summary, raw: results }, null, 2) + '\n');
}
