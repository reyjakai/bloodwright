import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { chmod, mkdir, mkdtemp, readdir, readFile, rm, writeFile } from 'node:fs/promises';
import { createServer } from 'node:http';
import { tmpdir } from 'node:os';
import { join, relative } from 'node:path';
import { test } from 'node:test';
import { setTimeout as delay } from 'node:timers/promises';
import { chromium, devices } from 'bloodwright-core';
import { CDPClient, connectDirect, launchDirect } from 'bloodwright-core/direct';
import { launch } from '../launch.js';
import { browserEnvironment, discoverBrowser, launchArgs, launchBrowser, linuxGroupHasLiveProcesses } from '../launcher.js';

const executablePath = process.env.BLOODWRIGHT_TEST_CHROME;
const chromeTest = { skip: !executablePath && 'Set BLOODWRIGHT_TEST_CHROME for live Chrome tests', timeout: 30_000 };
const chromeOptions = { executablePath, engine: 'chromium', timeout: 10_000 };

async function procProfile(pid) {
  if (process.platform !== 'linux') return;
  const cmdline = await readFile('/proc/' + pid + '/cmdline', 'utf8');
  return cmdline.split('\0').find(arg => arg.startsWith('--user-data-dir='));
}

async function assertExited(pid, profile) {
  assert.throws(() => process.kill(pid, 0), { code: 'ESRCH' });
  if (!profile) return;
  const pids = (await readdir('/proc')).filter(name => /^\d+$/.test(name));
  const cmdlines = await Promise.all(pids.map(name => readFile('/proc/' + name + '/cmdline', 'utf8').catch(() => '')));
  assert.equal(cmdlines.some(cmdline => cmdline.split('\0').includes(profile)), false, 'no browser worker still uses the profile');
}

test('sanitizes inherited browser variables and preserves explicit overrides', async (t) => {
  const preserved = {
    DISPLAY: ':99', LANG: 'C.UTF-8', PATH: '/bin', HTTP_PROXY: 'http://example.org',
    XDG_RUNTIME_DIR: '/tmp/runtime', CHROME_LOG_FILE: '/tmp/chrome.log',
  };
  const names = [
    'APP_TOKEN', 'API_KEY', 'APP_PASSWORD', 'APP_PASSWD', 'APP_AUTH', 'APP_PRIVATE', 'APP_COOKIE',
    'APP_SESSION_ID', 'GOOGLE_APPLICATION_CREDENTIALS', 'AWS_REGION', 'OPENAI_ORG', 'ANTHROPIC_MODEL',
    'GEMINI_MODEL', 'GITHUB_ACTOR', 'GH_TOKEN', 'NPM_TOKEN', 'PYPI_USERNAME', 'DATABASE_URL', 'APP_SECRET',
  ];
  const synthetic = { ...preserved, ...Object.fromEntries(names.map(name => [name, 'inherited-fixture'])) };
  const originals = Object.fromEntries(Object.keys(synthetic).map(name => [name, process.env[name]]));
  t.after(() => {
    for (const [name, value] of Object.entries(originals)) {
      if (value === undefined) delete process.env[name];
      else process.env[name] = value;
    }
  });
  Object.assign(process.env, synthetic);
  const sanitized = browserEnvironment();
  for (const [name, value] of Object.entries(preserved)) assert.equal(sanitized[name], value);
  for (const name of names) assert.equal(Object.hasOwn(sanitized, name), false);

  const overrides = { APP_TOKEN: 'explicit-fixture', LANG: 'C' };
  const env = await launch({ launch: options => options.env }, {
    executablePath: process.execPath, engine: 'chromium', env: overrides,
  });
  assert.deepEqual(env, { ...sanitized, ...overrides });
  for (const [name, value] of Object.entries(synthetic)) assert.equal(process.env[name], value);
});

test('discovers Blood first, supports Chromium and explicit overrides, rejects missing paths', async (t) => {
  const dir = await mkdtemp(join(tmpdir(), 'bloodwright-unit-'));
  t.after(() => rm(dir, { recursive: true, force: true }));
  const blood = join(dir, 'blood-browser');
  const chrome = join(dir, 'google-chrome');
  for (const path of [blood, chrome]) {
    await writeFile(path, '');
    await chmod(path, 0o700);
  }
  const env = { PATH: dir, BLOODWRIGHT_BROWSER_PATH: undefined };
  assert.deepEqual(await discoverBrowser({ env }), { executablePath: blood, engine: 'blood' });
  assert.deepEqual(await discoverBrowser({ engine: 'chromium', env }), { executablePath: chrome, engine: 'chromium' });
  assert.deepEqual(await discoverBrowser({ env: { ...env, BLOODWRIGHT_BROWSER_PATH: chrome } }),
    { executablePath: chrome, engine: 'chromium' });
  assert.deepEqual(await discoverBrowser({ executablePath: blood, env: { ...env, BLOODWRIGHT_BROWSER_PATH: chrome } }),
    { executablePath: blood, engine: 'blood' });
  await assert.rejects(discoverBrowser({ executablePath: join(dir, 'missing'), env }), /not executable/);
  await assert.rejects(discoverBrowser({ env: { ...env, PATH: '' } }), /No supported browser/);
  await assert.rejects(discoverBrowser({ env: { ...env, PATH: relative(process.cwd(), dir) } }), /No supported browser/);
  await assert.rejects(discoverBrowser({ engine: 'unknown', env }), /Unknown browser engine/);
});

test('builds isolated launch flags with opt-out memory flags and rejects conflicts', () => {
  const chrome = launchArgs('chromium', '/tmp/profile', { args: ['--window-size=800,600'] });
  assert.ok(chrome.includes('--remote-debugging-port=0'));
  assert.ok(chrome.includes('--remote-debugging-address=127.0.0.1'));
  assert.ok(chrome.includes('--headless=new'));
  assert.ok(chrome.includes('--disable-background-networking'));
  assert.ok(chrome.includes('--window-size=800,600'));
  assert.ok(!launchArgs('chromium', '/tmp/profile', { lowMemory: false, headless: false }).includes('--disable-background-networking'));
  assert.ok(!launchArgs('blood', '/tmp/profile').includes('--disable-background-networking'));
  assert.ok(chrome.includes('--no-startup-window'));
  assert.ok(!chrome.includes('about:blank'));
  for (const arg of ['https://example.com', 'about:blank', '--app=https://example.com']) {
    assert.ok(!launchArgs('chromium', '/tmp/profile', { args: [arg] }).includes('--no-startup-window'), arg);
  }
  assert.equal(launchArgs('blood', '/tmp/profile').at(-1), 'about:blank');
  assert.throws(() => launchArgs('blood', '/tmp/profile', { headless: false }), /only supports headless/);
  assert.throws(() => launchArgs('chromium', '/tmp/profile', { args: ['--remote-debugging-port=9222'] }), /override/);
  for (const flag of ['-user-data-dir', ' /HEADLESS ', '--remote-allow-origins']) {
    assert.throws(() => launchArgs('chromium', '/tmp/profile', { args: [flag] }), /override/);
  }
});

const playwrightDisabled = '--disable-features=AvoidUnnecessaryBeforeUnloadCheckSync,DestroyProfileOnBrowserClose,'
  + 'HttpsUpgrades,HttpsFirstBalancedModeAutoEnable,LensOverlay,MediaRouter,PaintHolding,'
  + 'SuppressFullscreenFromUnfocusedView,ThirdPartyStoragePartitioning,AvoidCorsURLLoaderRestartOnRedirect,'
  + 'OptimizationHints,NetworkTimeServiceQuerying,AimEnabled,PreconnectToSearch,TcpPortRandomizationWin,'
  + 'msForceBrowserSignIn,msEdgeUpdateLaunchServicesPreferredVersion';

test('passes each Chromium feature switch once, with caller features taking part', () => {
  const switches = (flags, kind) => flags.filter(flag => flag.startsWith('--' + kind + '-features='));
  const flags = launchArgs('chromium', '/tmp/profile', {
    args: ['--enable-features=Caller,WebUIOmniboxPopup', '--disable-features=Translate'],
  });
  const [enabled, ...extraEnabled] = switches(flags, 'enable');
  const [disabled, ...extraDisabled] = switches(flags, 'disable');
  assert.deepEqual([extraEnabled, extraDisabled], [[], []]);
  assert.match(enabled, /CDPScreenshotNewSurface.*Caller,WebUIOmniboxPopup$/);
  assert.match(disabled, /^--disable-features=\w.*PaintHolding,.*,WebUIOmniboxAimPopup,Translate$/);

  const stock = launchArgs('chromium', '/tmp/profile', { lowMemory: false });
  assert.deepEqual(switches(stock, 'enable'), ['--enable-features=CDPScreenshotNewSurface,SkipListAccountsWithoutGaiaCookies']);
  assert.deepEqual(switches(stock, 'disable'), [playwrightDisabled]);
  assert.ok(!stock.includes('--disable-back-forward-cache'));
  assert.deepEqual(switches(launchArgs('blood', '/tmp/profile'), 'disable'), []);
});

test('matches Chromium features by name when they carry trials or parameters', () => {
  const flags = launchArgs('chromium', '/tmp/profile', {
    args: [
      '--enable-features=WebUIOmniboxPopup:param/val,Caller:a/1,CDPScreenshotNewSurface<Trial',
      '--enable-features=Caller<Study.Group:a/2',
      '--disable-features=Translate<Trial,Translate',
    ],
  });
  assert.deepEqual(flags.filter(flag => /^--(?:enable|disable)-features=/.test(flag)), [
    '--enable-features=CDPScreenshotNewSurface<Trial,SkipListAccountsWithoutGaiaCookies,'
      + (process.platform === 'linux' ? 'NetworkServiceInProcess2,' : '')
      + 'WebUIOmniboxPopup:param/val,Caller<Study.Group:a/2',
    playwrightDisabled + ',WebUIOmniboxAimPopup,Translate',
  ]);
});

test('passes Playwright automation switches so pages are not throttled or backgrounded', () => {
  const headless = launchArgs('chromium', '/tmp/profile');
  for (const flag of [
    '--disable-background-timer-throttling', '--disable-renderer-backgrounding',
    '--disable-backgrounding-occluded-windows', '--hide-scrollbars',
    '--blink-settings=primaryHoverType=2,availableHoverTypes=2,primaryPointerType=4,availablePointerTypes=4',
  ]) assert.ok(headless.includes(flag), flag);
  const headed = launchArgs('chromium', '/tmp/profile', { headless: false, lowMemory: false });
  assert.ok(headed.includes('--disable-renderer-backgrounding'));
  assert.ok(!headed.includes('--hide-scrollbars'));
  assert.ok(!launchArgs('blood', '/tmp/profile').includes('--disable-renderer-backgrounding'));
  const kept = launchArgs('chromium', '/tmp/profile', { ignoreDefaultArgs: ['--hide-scrollbars'] });
  assert.ok(!kept.includes('--hide-scrollbars') && kept.includes('--disable-renderer-backgrounding'));
  assert.ok(!launchArgs('chromium', '/tmp/profile', { ignoreDefaultArgs: true }).includes('--disable-renderer-backgrounding'));
});

test('reports invalid and unavailable direct endpoints', async (t) => {
  await assert.rejects(connectDirect('file:///tmp/browser'), /CDP URL/);
  const server = createServer((_, response) => response.writeHead(404).end());
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  t.after(() => server.close());
  await assert.rejects(connectDirect('http://127.0.0.1:' + server.address().port), /HTTP 404/);
});

test('cleans startup failures if executable exits before advertising CDP', async () => {
  await assert.rejects(launchDirect({ executablePath: process.execPath, timeout: 3000 }), /exited before/);
});

test('direct discovery rejects another authority and oversized metadata', async (t) => {
  const server = createServer((request, response) => {
    if (request.url === '/large/json/version') return response.end(' '.repeat(65_537));
    response.end(JSON.stringify({ webSocketDebuggerUrl: 'ws://example.invalid/devtools/browser/test' }));
  });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  t.after(() => server.close());
  const address = 'http://127.0.0.1:' + server.address().port;
  await assert.rejects(connectDirect(address), /different WebSocket host or port/);
  await assert.rejects(connectDirect(address + '/large'), /oversized JSON/);
});

test('direct CDP errors only use string messages and numeric codes', async () => {
  const socket = new EventTarget();
  socket.readyState = WebSocket.OPEN;
  socket.send = (data) => socket.dispatchEvent(new MessageEvent('message', {
    data: JSON.stringify({ id: JSON.parse(data).id, error: { message: 42, code: -32601 } }),
  }));
  socket.close = () => {};
  const client = new CDPClient(socket, 1000);
  await assert.rejects(client.send('Browser.getVersion'), { message: 'CDP command failed', code: -32601 });
  await client.close();
});

test('rejects unsupported Playwright launch options instead of silently dropping them', async () => {
  await assert.rejects(chromium.launch({ firefoxUserPrefs: {} }),
    /Unsupported Bloodwright launch option: firefoxUserPrefs/);
});

test('launches Chrome, evaluates over direct CDP, and closes the owned process', chromeTest, async (t) => {
  const client = await launchDirect(chromeOptions);
  t.after(() => client.close());
  const { pid } = client;
  if (process.platform === 'linux') {
    const flags = (await readFile('/proc/' + pid + '/cmdline', 'utf8')).split('\0');
    assert.ok(flags.includes('--remote-debugging-pipe'));
    assert.ok(!flags.some(flag => flag.startsWith('--remote-debugging-port')));
  }
  const profile = await procProfile(pid);
  const { targetId } = await client.send('Target.createTarget', { url: 'about:blank' });
  const { sessionId } = await client.send('Target.attachToTarget', { targetId, flatten: true });
  const { result } = await client.send('Runtime.evaluate', { expression: '2 + 2', returnByValue: true }, sessionId);
  assert.equal(result.value, 4);
  await assert.rejects(client.send('Unknown.command'), error => error.code === -32601);
  await client.close();
  await assertExited(pid, profile);
  await assert.rejects(client.send('Browser.getVersion'), /closed/);
});

test('forced WebSocket transport launches and evaluates over direct CDP', chromeTest, async (t) => {
  const client = await launchDirect({ ...chromeOptions, transport: 'websocket' });
  t.after(() => client.close());
  assert.match((await client.send('Browser.getVersion')).product, /Chrome/);
  if (process.platform === 'linux') {
    const flags = (await readFile('/proc/' + client.pid + '/cmdline', 'utf8')).split('\0');
    assert.ok(flags.includes('--remote-debugging-port=0'));
  }
});

test('launches and evaluates on a startup page over the direct CDP pipe', {
  ...chromeTest, skip: chromeTest.skip || (process.platform === 'win32' && 'Requires POSIX pipes'),
}, async (t) => {
  const url = 'data:text/html,<title>Pipe startup</title>';
  const client = await launchDirect({ ...chromeOptions, args: [url], transport: 'pipe' });
  t.after(() => client.close());
  const deadline = performance.now() + 5_000;
  let target;
  do {
    const { targetInfos } = await client.send('Target.getTargets');
    target = targetInfos.find(info => info.url === url && info.title === 'Pipe startup');
    if (target) break;
    await delay(25);
  } while (performance.now() < deadline);
  assert.ok(target, 'Chrome should open the launch URL');
  const { sessionId } = await client.send('Target.attachToTarget', { targetId: target.targetId, flatten: true });
  const { result } = await client.send('Runtime.evaluate', { expression: 'document.title', returnByValue: true }, sessionId);
  assert.equal(result.value, 'Pipe startup');
});

test('attaches via HTTP CDP discovery without stopping the external browser', chromeTest, async (t) => {
  const local = await launchBrowser(chromeOptions);
  t.after(() => local.close());
  const address = new URL(local.endpoint);
  const client = await connectDirect('http://' + address.host);
  assert.equal(client.pid, undefined);
  assert.match((await client.send('Browser.getVersion')).product, /Chrome/);
  await client.close();
  assert.doesNotThrow(() => process.kill(local.pid, 0));
  const browser = await chromium.launch({ cdpUrl: local.endpoint });
  try {
    const page = await browser.newPage(devices['Desktop Chrome']);
    await page.goto('data:text/html,<h1>Remote</h1>');
    assert.equal(await page.locator('h1').innerText(), 'Remote');
  } finally {
    await browser.close();
  }
  assert.doesNotThrow(() => process.kill(local.pid, 0));
});

test('Playwright-compatible launch keeps locators and closes the browser it owns', chromeTest, async (t) => {
  const browser = await chromium.launch(chromeOptions);
  t.after(() => browser.close());
  const page = await browser.newPage();
  await page.goto('data:text/html,<button>Local</button>');
  assert.equal(await page.getByRole('button').innerText(), 'Local');
  const cdp = await browser.newBrowserCDPSession();
  const { processInfo } = await cdp.send('SystemInfo.getProcessInfo');
  const pid = processInfo.find(entry => entry.type === 'browser').id;
  const profile = await procProfile(pid);
  await browser.close();
  await assertExited(pid, profile);
});

test('managed Chromium exits when its parent process is killed', {
  ...chromeTest, skip: chromeTest.skip || (process.platform !== 'linux' && 'Requires Linux /proc'),
}, async (t) => {
  const script = `
    import { launchBrowser } from ${JSON.stringify(new URL('../launcher.js', import.meta.url).href)};
    const local = await launchBrowser(${JSON.stringify(chromeOptions)});
    console.log(local.pid);
  `;
  const parent = spawn(process.execPath, ['--input-type=module', '--eval', script], { stdio: ['ignore', 'pipe', 'inherit'] });
  t.after(() => parent.kill('SIGKILL'));
  const [line] = await once(parent.stdout, 'data');
  const pid = Number(line);
  const profile = await procProfile(pid);
  t.after(() => rm(profile.slice(profile.indexOf('=') + 1), { recursive: true, force: true }));
  parent.kill('SIGKILL');
  const running = () => readFile('/proc/' + pid + '/stat', 'utf8').then(stat => !/\) Z /.test(stat), () => false);
  while (await running()) await delay(50);
});

test('ignores zombies and dead processes in Linux process groups', async (t) => {
  const proc = await mkdtemp(join(tmpdir(), 'bloodwright-proc-'));
  t.after(() => rm(proc, { recursive: true, force: true }));
  const addProcess = async (pid, state, group) => {
    const path = join(proc, String(pid));
    await mkdir(path, { recursive: true });
    await writeFile(join(path, 'stat'), `${pid} (browser) renderer) ${state} 1 ${group} 25\n`);
  };
  assert.equal(await linuxGroupHasLiveProcesses(42, proc), false);
  await addProcess(43, 'Z', 42);
  await addProcess(44, 'X', 42);
  await addProcess(45, 'S', 45);
  assert.equal(await linuxGroupHasLiveProcesses(42, proc), false);
  await addProcess(46, 'S', 42);
  assert.equal(await linuxGroupHasLiveProcesses(42, proc), true);
});

test('close reaps a Unix process group even after its launcher wrapper exits', {
  skip: process.platform === 'win32' && 'Requires POSIX process groups',
  timeout: 15_000,
}, async (t) => {
  const dir = await mkdtemp(join(tmpdir(), 'bloodwright-wrapper-'));
  t.after(() => rm(dir, { recursive: true, force: true }));
  const wrapper = join(dir, 'wrapper');
  const release = join(dir, 'release');
  await writeFile(wrapper, `#!/bin/sh
sleep 60 </dev/null >/dev/null 2>&1 &
echo 'DevTools listening on ws://127.0.0.1:12345/devtools/browser/fixture' >&2
while [ ! -f "$RELEASE" ]; do sleep 0.05; done
`, { mode: 0o700 });
  const local = await launchBrowser({ executablePath: wrapper, engine: 'chromium', env: { RELEASE: release }, timeout: 5_000 });
  t.after(() => local.close());
  await writeFile(release, '');
  const running = () => {
    try {
      process.kill(local.pid, 0);
      return true;
    } catch (error) {
      if (error.code !== 'ESRCH') throw error;
      return false;
    }
  };
  const deadline = performance.now() + 5_000;
  while (running() && performance.now() < deadline) await delay(25);
  assert.equal(running(), false, 'wrapper should exit before close');
  assert.doesNotThrow(() => process.kill(-local.pid, 0), 'the wrapper left a child in its process group');
  let sawTransientError = false;
  if (process.platform === 'darwin') {
    const kill = process.kill;
    t.mock.method(process, 'kill', (pid, signal) => {
      if (pid === -local.pid && signal === 0 && !sawTransientError) {
        sawTransientError = true;
        throw Object.assign(new Error('kill EPERM'), { code: 'EPERM' });
      }
      return kill(pid, signal);
    });
  }
  await local.close();
  if (process.platform === 'linux') assert.equal(await linuxGroupHasLiveProcesses(local.pid), false);
  else {
    assert.equal(sawTransientError, true);
    assert.throws(() => process.kill(-local.pid, 0), { code: 'ESRCH' });
  }
});

test('close does not wait for stderr and DevTools pipes inherited by a detached helper', {
  skip: process.platform === 'win32' && 'Requires POSIX process groups',
  timeout: 10_000,
}, async (t) => {
  const dir = await mkdtemp(join(tmpdir(), 'bloodwright-stderr-'));
  const wrapper = join(dir, 'wrapper');
  const pidFile = join(dir, 'helper');
  t.after(async () => {
    const pid = Number(await readFile(pidFile, 'utf8').catch(() => ''));
    if (pid) {
      try { process.kill(pid); }
      catch (error) { if (error.code !== 'ESRCH') throw error; }
    }
    await rm(dir, { recursive: true, force: true });
  });
  await writeFile(wrapper, `#!/usr/bin/env node
const { spawn } = require('node:child_process');
const { writeFileSync } = require('node:fs');
const helper = spawn(process.execPath, ['-e', 'setTimeout(() => {}, 15000)'], {
  detached: true, stdio: ['ignore', 'ignore', 2, 3, 4],
});
helper.unref();
writeFileSync(process.env.HELPER_PID_FILE, String(helper.pid));
console.error('DevTools listening on ws://127.0.0.1:12345/devtools/browser/fixture');
setTimeout(() => {}, 10000);
`, { mode: 0o700 });
  const script = `
    import { launchBrowser } from ${JSON.stringify(new URL('../launcher.js', import.meta.url).href)};
    const local = await launchBrowser(${JSON.stringify({
      executablePath: wrapper, engine: 'chromium', env: { HELPER_PID_FILE: pidFile }, timeout: 3_000,
    })});
    await local.close();
  `;
  const launcher = spawn(process.execPath, ['--input-type=module', '--eval', script], { stdio: 'inherit' });
  t.after(() => launcher.kill('SIGKILL'));
  assert.deepEqual(await once(launcher, 'exit', { signal: AbortSignal.timeout(7_000) }), [0, null]);
  const helper = Number(await readFile(pidFile, 'utf8'));
  assert.doesNotThrow(() => process.kill(helper, 0));
});

test('Darwin close tolerates transient EPERM but reports persistent signal denial', {
  skip: process.platform === 'win32' && 'Requires POSIX process groups',
  timeout: 10_000,
}, async (t) => {
  const dir = await mkdtemp(join(tmpdir(), 'bloodwright-eperm-'));
  t.after(() => rm(dir, { recursive: true, force: true }));
  const wrapper = join(dir, 'wrapper');
  await writeFile(wrapper, `#!/bin/sh
echo 'DevTools listening on ws://127.0.0.1:12345/devtools/browser/fixture' >&2
exec sleep 10
`, { mode: 0o700 });
  const platform = Object.getOwnPropertyDescriptor(process, 'platform');
  const kill = process.kill;
  const options = { executablePath: wrapper, engine: 'chromium', timeout: 3_000 };
  for (const transient of [true, false]) {
    const local = await launchBrowser(options);
    const denial = Object.assign(new Error('kill EPERM'), { code: 'EPERM' });
    const denied = [];
    const mockKill = t.mock.method(process, 'kill', (pid, signal) => {
      if (pid !== -local.pid || signal === 0) return kill(pid, signal);
      denied.push(signal);
      if (transient) kill(pid, signal);
      throw denial;
    });
    let now = performance.now();
    const clock = transient ? undefined : t.mock.method(performance, 'now', () => now += 5_000);
    Object.defineProperty(process, 'platform', { ...platform, value: 'darwin' });
    try {
      if (transient) await local.close();
      else await assert.rejects(local.close(), error => error === denial);
    } finally {
      Object.defineProperty(process, 'platform', platform);
      mockKill.mock.restore();
      clock?.mock.restore();
      try { kill(-local.pid, 'SIGKILL'); }
      catch (error) { if (error.code !== 'ESRCH') throw error; }
    }
    assert.deepEqual(denied, transient ? ['SIGTERM'] : ['SIGTERM', 'SIGKILL']);
  }
});
