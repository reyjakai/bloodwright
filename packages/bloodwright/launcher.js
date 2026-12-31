import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { constants } from 'node:fs';
import { access, mkdtemp, readdir, readFile, rm, stat } from 'node:fs/promises';
import { createConnection } from 'node:net';
import { homedir, tmpdir } from 'node:os';
import { basename, delimiter, isAbsolute, join, resolve } from 'node:path';
import { setTimeout as delay } from 'node:timers/promises';
import { loadPeer } from './playwright-peer.js';

const windows = process.platform === 'win32';
const sensitiveEnv = /(?:^|_)(?:KEY|TOKEN|SECRET|PASSWORD|PASSWD|CREDENTIALS?|AUTH|PRIVATE|COOKIE|SESSION_ID)(?:$|_)|^(?:AWS_|OPENAI_|ANTHROPIC_|GEMINI_|GITHUB_|PYPI_|DATABASE_URL$)/i;

/** @param {NodeJS.ProcessEnv} overrides */
export function browserEnvironment(overrides = {}) {
  const env = Object.fromEntries(Object.entries(process.env).filter(([name]) => !sensitiveEnv.test(name)));
  if (!windows) return { ...env, ...overrides };
  return Object.fromEntries([...Object.entries(env), ...Object.entries(overrides)]
    .map(([name, value]) => [name.toUpperCase(), value]));
}

const bloodNames = ['blood-browser'];
const chromiumNames = [
  'google-chrome', 'google-chrome-stable', 'chromium', 'chromium-browser',
  'chrome', 'microsoft-edge', 'microsoft-edge-stable', 'msedge', 'brave-browser', 'brave',
];
const chromiumLowMemoryFlags = [
  '--disable-background-networking', '--disable-component-update', '--disable-sync',
  '--disable-component-extensions-with-background-pages', '--disable-field-trial-config',
  // Also a Playwright default; cached previous pages otherwise stay resident.
  '--disable-back-forward-cache',
  // Chrome preloads an omnibox popup renderer that automation never shows.
  '--disable-features=WebUIOmniboxPopup,WebUIOmniboxAimPopup',
  // Saves a process. Linux only: elsewhere the separate network service is what gets sandboxed.
  ...(process.platform === 'linux' ? ['--enable-features=NetworkServiceInProcess2'] : []),
];
// Playwright's own Chromium switches (playwright-core chromiumSwitches.ts), so tests that pass
// under `@playwright/test` see the same timers, focus, paint, and input behavior here.
const chromiumAutomationFlags = [
  '--disable-background-timer-throttling', '--disable-backgrounding-occluded-windows',
  '--disable-renderer-backgrounding', '--disable-ipc-flooding-protection', '--disable-hang-monitor',
  '--disable-breakpad', '--disable-default-apps', '--disable-extensions', '--disable-popup-blocking',
  '--disable-prompt-on-repost', '--disable-search-engine-choice-screen', '--disable-infobars',
  '--allow-pre-commit-input', '--force-color-profile=srgb', '--metrics-recording-only',
  '--password-store=basic', '--use-mock-keychain', '--no-service-autorun',
  '--disable-features=' + [
    'AvoidUnnecessaryBeforeUnloadCheckSync', 'DestroyProfileOnBrowserClose', 'HttpsUpgrades',
    'HttpsFirstBalancedModeAutoEnable', 'LensOverlay', 'MediaRouter', 'PaintHolding',
    'SuppressFullscreenFromUnfocusedView', 'ThirdPartyStoragePartitioning',
    'AvoidCorsURLLoaderRestartOnRedirect', 'OptimizationHints', 'NetworkTimeServiceQuerying',
    'AimEnabled', 'PreconnectToSearch', 'TcpPortRandomizationWin', 'msForceBrowserSignIn',
    'msEdgeUpdateLaunchServicesPreferredVersion',
  ].join(','),
];
// Playwright's headless extras: no overlay scrollbars, software compositor (skips slow GPU process boot!), and a mouse-like hover/pointer.
const chromiumHeadlessFlags = [
  '--disable-gpu',
  '--no-pings',
  '--disable-crash-reporter',
  '--disable-domain-reliability',
  '--hide-scrollbars',
  '--blink-settings=primaryHoverType=2,availableHoverTypes=2,primaryPointerType=4,availablePointerTypes=4',
];
const featureSwitch = /^--(?:enable|disable)-features=/;
const managedFlags = new Set([
  '--remote-debugging-port', '--remote-debugging-address', '--remote-debugging-pipe',
  '--user-data-dir', '--headless', '--host', '--port', '--remote-allow-origins',
]);

// Install locations Playwright uses for its branded channels.
const channels = Object.fromEntries([
  ['chrome', '/opt/google/chrome/chrome', 'Google Chrome', 'Google\\Chrome', 'chrome.exe'],
  ['chrome-beta', '/opt/google/chrome-beta/chrome', 'Google Chrome Beta', 'Google\\Chrome Beta', 'chrome.exe'],
  ['chrome-dev', '/opt/google/chrome-unstable/chrome', 'Google Chrome Dev', 'Google\\Chrome Dev', 'chrome.exe'],
  ['chrome-canary', '/opt/google/chrome-canary/chrome', 'Google Chrome Canary', 'Google\\Chrome SxS', 'chrome.exe'],
  ['msedge', '/opt/microsoft/msedge/msedge', 'Microsoft Edge', 'Microsoft\\Edge', 'msedge.exe'],
  ['msedge-beta', '/opt/microsoft/msedge-beta/msedge', 'Microsoft Edge Beta', 'Microsoft\\Edge Beta', 'msedge.exe'],
  ['msedge-dev', '/opt/microsoft/msedge-dev/msedge', 'Microsoft Edge Dev', 'Microsoft\\Edge Dev', 'msedge.exe'],
  ['msedge-canary', undefined, 'Microsoft Edge Canary', 'Microsoft\\Edge SxS', 'msedge.exe'],
].map(([name, linux, mac, windowsDirectory, windowsBinary]) => [name, {
  linux,
  darwin: '/Applications/' + mac + '.app/Contents/MacOS/' + mac,
  win32: windowsDirectory + '\\Application\\' + windowsBinary,
}]));

async function findChannel(channel, env) {
  let candidates;
  if (channel === 'chromium') {
    const { chromium } = loadPeer('playwright');
    candidates = [chromium.executablePath()];
  } else {
    if (!Object.hasOwn(channels, channel)) throw new Error('Unknown browser channel: ' + channel);
    const path = channels[channel][process.platform];
    const prefixes = [
      env.LOCALAPPDATA, env.PROGRAMFILES, env['PROGRAMFILES(X86)'],
      env.HOMEDRIVE && env.HOMEDRIVE + '\\Program Files', env.HOMEDRIVE && env.HOMEDRIVE + '\\Program Files (x86)',
    ].filter(Boolean);
    candidates = !path ? [] : windows ? prefixes.map(prefix => join(prefix, path)) : [path];
  }
  for (const path of candidates) {
    if (await isExecutable(path)) return path;
  }
  throw new Error('Browser channel is not installed: ' + channel);
}

async function isExecutable(path) {
  try {
    await access(path, constants.X_OK);
    return (await stat(path)).isFile();
  } catch {
    return false;
  }
}

async function findBinary(name, env) {
  if (name.includes('/') || (windows && name.includes('\\'))) {
    const path = resolve(name);
    return await isExecutable(path) ? path : undefined;
  }
  for (const directory of (env.PATH ?? env.Path ?? '').split(delimiter).filter(isAbsolute)) {
    const path = resolve(directory, windows && !name.endsWith('.exe') ? name + '.exe' : name);
    if (await isExecutable(path)) return path;
  }
}

export async function discoverBrowser({ engine = 'auto', executablePath, channel, env = {} } = {}) {
  if (!['auto', 'blood', 'chromium'].includes(engine)) throw new Error('Unknown browser engine');
  const searchEnv = { ...process.env, ...env };
  if (channel !== undefined && executablePath === undefined) {
    if (engine === 'blood') throw new Error('Blood Browser does not have browser channels');
    return { executablePath: await findChannel(channel, searchEnv), engine: 'chromium' };
  }
  const override = executablePath ?? searchEnv.BLOODWRIGHT_BROWSER_PATH;
  if (override !== undefined) {
    const path = await findBinary(override, searchEnv);
    if (!path) throw new Error('Configured browser executable is not executable or was not found');
    const kind = /^blood-browser(?:\.exe)?$/i.test(basename(path)) ? 'blood' : 'chromium';
    return { executablePath: path, engine: engine === 'auto' ? kind : engine };
  }
  for (const kind of engine === 'auto' ? ['blood', 'chromium'] : [engine]) {
    for (const name of kind === 'blood' ? bloodNames : chromiumNames) {
      const path = await findBinary(name, searchEnv);
      if (path) return { executablePath: path, engine: kind };
    }
  }
  throw new Error('No supported browser found; install one or set BLOODWRIGHT_BROWSER_PATH');
}

function proxyArgs(proxy) {
  if (typeof proxy?.server !== 'string' || !proxy.server.trim()) throw new TypeError('Proxy server must be a non-empty string');
  const server = proxy.server.trim();
  const url = new URL(server.includes('://') ? server : 'http://' + server);
  if (url.protocol.startsWith('socks') && (proxy.username || proxy.password)) {
    throw new Error('Chromium does not support SOCKS proxy authentication');
  }
  const hosts = (proxy.bypass ?? '').split(',').map(host => host.trim()).filter(Boolean);
  const bypass = hosts.map(host => host.startsWith('.') ? '*' + host : host);
  // Chromium skips the proxy for loopback addresses unless told otherwise; match Playwright.
  const loopback = ['localhost', '127.0.0.1', '::1', '[::]', '[::1]', '<loopback>', '<-loopback>'];
  if (!hosts.some(host => loopback.includes(host))) bypass.push('<-loopback>');
  return [
    '--proxy-server=' + url.protocol + '//' + url.host,
    ...(bypass.length ? ['--proxy-bypass-list=' + bypass.join(';')] : []),
  ];
}

function mediaArgs(autoplay, muteAudio) {
  return [
    ...(autoplay ? ['--autoplay-policy=no-user-gesture-required'] : []),
    ...(muteAudio ? ['--mute-audio'] : []),
  ];
}

export function opensPage(args = []) {
  return args.some((arg) => {
    const value = arg.trim();
    return /^--?app=/.test(value) || (value !== '' && !value.startsWith('-') && !(windows && value.startsWith('/')));
  });
}

function features(flags, kind) {
  const prefix = '--' + kind + '-features=';
  return flags.filter(flag => flag.startsWith(prefix)).flatMap(flag => flag.slice(prefix.length).split(',')).filter(Boolean);
}

// Drops the field trial and parameters from `Name<Trial:key/value`.
function featureName(feature) {
  return feature.split(/[:<]/, 1)[0];
}

// Chromium reads only the last --enable-features and --disable-features, so pass each once.
function mergeFeatures(defaults, args) {
  const enabled = features(args, 'enable');
  const overridden = new Set(enabled.map(featureName));
  const merged = Object.entries({
    enable: [...features(defaults, 'enable'), ...enabled],
    disable: [...features(defaults, 'disable').filter(name => !overridden.has(featureName(name))), ...features(args, 'disable')],
  }).flatMap(([kind, names]) => names.length ? ['--' + kind + '-features=' + [...new Map(names.map(name => [featureName(name), name])).values()].join(',')] : []);
  const others = flags => flags.filter(flag => !featureSwitch.test(flag));
  return [...others(defaults), ...merged, ...others(args)];
}

export function launchArgs(engine, profile, {
  headless = true, args = [], lowMemory = true, chromiumSandbox, ignoreDefaultArgs = false, proxy,
  autoplay = false, muteAudio = false, initialUrl, executablePath,
} = {}, pipe = false) {
  if (typeof ignoreDefaultArgs !== 'boolean' && !Array.isArray(ignoreDefaultArgs)) {
    throw new TypeError('ignoreDefaultArgs must be a boolean or an array of flags');
  }
  const defaults = (flags) => ignoreDefaultArgs === true ? []
    : flags.filter(flag => !(ignoreDefaultArgs || []).includes(flag));
  if (engine === 'blood' && !headless) throw new Error('Blood Browser only supports headless launch');
  for (const arg of args) {
    const flag = arg.trim().split('=', 1)[0];
    const normalized = flag.replace(/^(?:--?|\/)/, '--').toLowerCase();
    if (managedFlags.has(normalized)) {
      throw new Error('Browser arguments must not override managed CDP, profile, or headless flags');
    }
  }
  const hasInitialUrl = typeof initialUrl === 'string' && initialUrl.length > 0 && !opensPage(args);
  const isHeadlessShell = typeof executablePath === 'string' && /chrome-headless-shell/i.test(executablePath);
  const enableFeatures = isHeadlessShell
    ? '--enable-features=SkipListAccountsWithoutGaiaCookies'
    : '--enable-features=CDPScreenshotNewSurface,SkipListAccountsWithoutGaiaCookies';
  return [
    ...(pipe ? ['--remote-debugging-pipe'] : ['--remote-debugging-address=127.0.0.1', '--remote-debugging-port=0']),
    '--user-data-dir=' + profile,
    ...(chromiumSandbox === false ? ['--no-sandbox'] : []),
    ...(proxy ? proxyArgs(proxy) : []),
    ...(engine === 'chromium' ? mediaArgs(autoplay, muteAudio) : []),
    ...(engine !== 'chromium' ? [...args, ...defaults([hasInitialUrl ? initialUrl : 'about:blank'])] : mergeFeatures(defaults([
      ...(headless ? [isHeadlessShell ? '--headless' : '--headless=new', ...chromiumHeadlessFlags] : []),
      '--no-first-run', '--no-default-browser-check',
      ...chromiumAutomationFlags,
      ...(opensPage(args) || hasInitialUrl ? [] : ['--no-startup-window']),
      '--disable-dev-shm-usage', enableFeatures,
      ...(lowMemory ? chromiumLowMemoryFlags : []),
    ]), hasInitialUrl ? [...args, initialUrl] : args)),
  ];
}

export function operationTimeout(timeout = 30_000) {
  if (!Number.isInteger(timeout) || timeout < 0 || timeout > 2_147_483_647) {
    throw new Error('Timeout must be an integer from 0 to 2147483647 milliseconds');
  }
  return timeout;
}

function localEndpoint(port, path) {
  const number = Number(port);
  if (!Number.isInteger(number) || number < 1 || number > 65535 || !/^\/devtools\/browser\/[\w-]+$/.test(path)) return;
  return 'ws://127.0.0.1:' + number + path;
}

function signalProcess(child, signal, group = false) {
  if (!child.pid) return;
  try {
    if (group && !windows) process.kill(-child.pid, signal);
    else if (child.exitCode === null && child.signalCode === null) child.kill(signal);
  } catch (error) {
    if (error.code === 'EPERM' && group && process.platform === 'darwin') return error;
    if (error.code !== 'ESRCH') throw error;
  }
}

export async function linuxGroupHasLiveProcesses(pgid, proc = '/proc') {
  const pids = (await readdir(proc)).filter(name => /^\d+$/.test(name));
  for (let i = 0; i < pids.length; i += 64) {
    const stats = await Promise.all(pids.slice(i, i + 64).map(pid =>
      readFile(join(proc, pid, 'stat'), 'utf8').catch(error => {
        if (['ENOENT', 'ESRCH', 'EACCES', 'EPERM'].includes(error.code)) return '';
        throw error;
      })));
    for (const stat of stats) {
      const [state, , group] = stat.slice(stat.lastIndexOf(')') + 2).split(' ');
      if (Number(group) === pgid && state !== 'Z' && state !== 'X') return true;
    }
  }
  return false;
}

async function groupAlive(pid) {
  try {
    process.kill(-pid, 0);
  } catch (error) {
    // Darwin can report EPERM while the last process in the group is exiting.
    if (error.code === 'EPERM' && process.platform === 'darwin') return true;
    if (error.code !== 'ESRCH') throw error;
    return false;
  }
  return process.platform !== 'linux' || linuxGroupHasLiveProcesses(pid);
}

async function groupExitsWithin(pid, ms) {
  const deadline = performance.now() + ms;
  let interval = 2;
  while (await groupAlive(pid)) {
    const remaining = deadline - performance.now();
    if (remaining <= 0) return false;
    await delay(Math.min(interval, remaining));
    interval = Math.min(50, interval * 2);
  }
  return true;
}

async function exitsWithin(exited, ms) {
  const controller = new AbortController();
  try {
    return await Promise.race([
      exited.then(() => true),
      delay(ms, false, { signal: controller.signal, ref: false }),
    ]);
  } finally {
    controller.abort();
  }
}

export function launchBrowser(options = {}, signal) {
  return launchLocal(options, false, signal);
}

export async function launchBrowserPipe(options = {}, signal) {
  if (windows) throw new Error('CDP pipe transport requires POSIX');
  return launchLocal(options, true, signal);
}

async function launchLocal(options, pipeTransport, signal) {
  const timeout = operationTimeout(options.timeout);
  signal?.throwIfAborted();
  const browser = await discoverBrowser(options);
  signal?.throwIfAborted();
  const profile = await mkdtemp(join(tmpdir(), 'bloodwright-'));
  let child;
  let startupPage;
  try {
    signal?.throwIfAborted();
    // Chromium exits when this pipe closes, so it cannot outlive a killed or crashed parent.
    const lifecyclePipe = browser.engine === 'chromium' && !pipeTransport;
    const flags = launchArgs(browser.engine, profile, { ...options, executablePath: browser.executablePath }, pipeTransport);
    // Blood Browser's own `about:blank` does not count; only a page the caller asked for does.
    startupPage = browser.engine === 'chromium' ? !flags.includes('--no-startup-window') : opensPage(options.args);
    child = spawn(browser.executablePath, lifecyclePipe ? ['--remote-debugging-pipe', ...flags] : flags, {
      env: browserEnvironment(options.env),
      stdio: ['ignore', 'ignore', 'pipe', ...(lifecyclePipe || pipeTransport ? ['pipe', 'pipe'] : [])],
      detached: !windows,
      windowsHide: true,
    });
  } catch (error) {
    await rm(profile, { recursive: true, force: true });
    throw error;
  }
  let spawnError;
  const exited = new Promise(resolve => {
    function finish() {
      for (const stream of child.stdio) stream?.destroy();
      resolve();
    }
    child.once('exit', finish);
    child.on('error', error => {
      spawnError = error;
      if (!child.pid) finish();
    });
  });
  let stderr = '';
  let advertised;
  let announce;
  const announced = new Promise((resolve) => { announce = resolve; });
  const pipes = child.stdio.slice(3);
  for (const stream of pipes) {
    stream.on('error', () => {});
    if (!pipeTransport) stream.resume();
  }
  child.stderr.setEncoding('utf8');
  child.stderr.on('data', (chunk) => {
    if (advertised) return;
    stderr = (stderr + chunk).slice(-4096);
    const match = /DevTools listening on ws:\/\/(?:127\.0\.0\.1|localhost):(\d+)(\/devtools\/browser\/[\w-]+)\s/.exec(stderr);
    if (match) advertised = localEndpoint(match[1], match[2]);
    if (advertised) announce();
  });
  let cleanup;
  const gracefulClose = browser.engine === 'blood' && windows && !pipeTransport;
  function close(graceful = false) {
    return cleanup ??= (async () => {
      try {
        if (pipeTransport) for (const stream of pipes) stream.destroy();
        if (child.pid && !windows) {
          const termError = signalProcess(child, 'SIGTERM', true);
          if (!await groupExitsWithin(child.pid, 4000)) {
            const killError = signalProcess(child, 'SIGKILL', true);
            if (!await groupExitsWithin(child.pid, 4000)) {
              throw killError ?? termError ?? new Error('Browser process group did not exit');
            }
          }
        } else {
          for (const stream of pipes) stream.destroy();
          if (!graceful || !await exitsWithin(exited, 60)) {
            signalProcess(child, 'SIGTERM');
            if (!await exitsWithin(exited, 4000)) signalProcess(child, 'SIGKILL');
          }
        }
        if (!await exitsWithin(exited, 4000)) throw new Error('Browser did not exit');
      } finally {
        await rm(profile, { recursive: true, force: true, maxRetries: 20, retryDelay: 5 });
      }
    })();
  }
  const deadline = timeout ? performance.now() + timeout : Infinity;
  try {
    if (pipeTransport) {
      await once(child, 'spawn');
      signal?.throwIfAborted();
      const [pipeIn, pipeOut] = pipes;
      return { pid: child.pid, pipeIn, pipeOut, close, startupPage, gracefulClose: false };
    }
    let nextPortCheck = 0;
    while (performance.now() < deadline) {
      signal?.throwIfAborted();
      if (spawnError) throw spawnError;
      if (child.exitCode !== null || child.signalCode !== null) {
        throw new Error('Browser exited before its DevTools endpoint was ready');
      }
      if (advertised) return { endpoint: advertised, pid: child.pid, close, startupPage, gracefulClose };
      const now = performance.now();
      if (now >= nextPortCheck) {
        nextPortCheck = now + 25;
        const activePort = await readFile(join(profile, 'DevToolsActivePort'), 'utf8').catch(error => {
          if (error.code !== 'ENOENT' && error.code !== 'EBUSY' && error.code !== 'EACCES' && error.code !== 'EPERM') {
            throw error;
          }
          return '';
        });
        const [port, path = ''] = activePort.trim().split(/\r?\n/);
        const endpoint = localEndpoint(port, path) ?? advertised;
        if (endpoint) return { endpoint, pid: child.pid, close, startupPage, gracefulClose };
      }
      const poll = new AbortController();
      await Promise.race([
        announced,
        delay(Math.max(0, Math.min(25, deadline - performance.now())), undefined, { signal: poll.signal }),
      ]);
      poll.abort();
    }
    throw new Error('Timed out waiting for the browser DevTools endpoint');
  } catch (error) {
    await close();
    throw error;
  }
}

function tcpListening(port, timeoutMs = 150) {
  return new Promise((done) => {
    const socket = createConnection({ host: '127.0.0.1', port });
    const finish = (ok) => {
      clearTimeout(timer);
      socket.destroy();
      done(ok);
    };
    const timer = setTimeout(() => finish(false), timeoutMs);
    socket.once('connect', () => finish(true));
    socket.once('error', () => finish(false));
  });
}

async function probeDevToolsPortFile(filePath) {
  const raw = await readFile(filePath, 'utf8').catch(() => '');
  if (!raw) return undefined;
  const [portStr = '', wsPath = ''] = raw.trim().split(/\r?\n/);
  const port = Number(portStr.trim());
  if (!Number.isInteger(port) || port < 1 || port > 65535) return undefined;
  if (!await tcpListening(port, 150)) return undefined;
  const trimmedPath = wsPath.trim();
  if (trimmedPath.startsWith('/devtools/')) return `ws://127.0.0.1:${port}${trimmedPath}`;
  return `http://127.0.0.1:${port}`;
}

export async function resolveAutoCdpUrl(env = process.env) {
  const candidates = [];
  if (env.BLOODWRIGHT_DEVTOOLS_PORT_FILE) candidates.push(env.BLOODWRIGHT_DEVTOOLS_PORT_FILE);
  if (process.platform === 'win32' && env.LOCALAPPDATA) {
    candidates.push(
      join(env.LOCALAPPDATA, 'Google', 'Chrome', 'User Data', 'DevToolsActivePort'),
      join(env.LOCALAPPDATA, 'Microsoft', 'Edge', 'User Data', 'DevToolsActivePort'),
      join(env.LOCALAPPDATA, 'BraveSoftware', 'Brave-Browser', 'User Data', 'DevToolsActivePort'),
      join(env.LOCALAPPDATA, 'Chromium', 'User Data', 'DevToolsActivePort'),
    );
  } else if (process.platform === 'darwin') {
    const home = env.HOME || homedir();
    candidates.push(
      join(home, 'Library', 'Application Support', 'Google', 'Chrome', 'DevToolsActivePort'),
      join(home, 'Library', 'Application Support', 'Microsoft Edge', 'DevToolsActivePort'),
      join(home, 'Library', 'Application Support', 'BraveSoftware', 'Brave-Browser', 'DevToolsActivePort'),
      join(home, 'Library', 'Application Support', 'Chromium', 'DevToolsActivePort'),
    );
  } else {
    const base = env.XDG_CONFIG_HOME || join(env.HOME || homedir(), '.config');
    candidates.push(
      join(base, 'google-chrome', 'DevToolsActivePort'),
      join(base, 'chromium', 'DevToolsActivePort'),
      join(base, 'microsoft-edge', 'DevToolsActivePort'),
      join(base, 'BraveSoftware', 'Brave-Browser', 'DevToolsActivePort'),
    );
  }
  for (const file of candidates) {
    const endpoint = await probeDevToolsPortFile(file);
    if (endpoint) return endpoint;
  }
  if (await tcpListening(9222, 200)) return 'http://127.0.0.1:9222';
  throw new Error(
    'No running local browser with remote debugging found (checked Chrome/Edge/Brave DevToolsActivePort and 127.0.0.1:9222). ' +
    'Enable remote debugging in chrome://inspect/#remote-debugging, launch Chrome with --remote-debugging-port=9222, or start bloodwright mcp with --profile <name>.',
  );
}
