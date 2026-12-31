import { AsyncLocalStorage, createHook } from 'node:async_hooks';
import { fork } from 'node:child_process';
import { once } from 'node:events';
import { readFileSync } from 'node:fs';
import { readdir, realpath, stat } from 'node:fs/promises';
import * as nodeModule from 'node:module';
import { extname, join, relative, resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { isMainThread, MessageChannel, parentPort, Worker, workerData } from 'node:worker_threads';
import { launchDirect } from './direct.js';
import { discoverBrowser, launchBrowser, operationTimeout } from './launcher.js';
import { Page } from './runner-page.js';

export { expect, Locator, Page } from './runner-page.js';

const hookNames = ['beforeEach', 'afterEach', 'beforeAll', 'afterAll'];
const runtime = new AsyncLocalStorage();
const timerHook = createHook({
  init(id, type, _trigger, timer) {
    if (type !== 'Timeout') return;
    const scope = runtime.getStore();
    if (!scope) return;
    if (scope.timedOut) timer.unref();
    else scope.timers?.add(timer);
  },
});
let timerHookRefs = 0;
function acquireTimerHook() {
  if (++timerHookRefs === 1) timerHook.enable();
}
function releaseTimerHook() {
  if (timerHookRefs > 0 && --timerHookRefs === 0) timerHook.disable();
}
const clientDiscoverPromises = new WeakMap();
function ensureClientDiscover(client) {
  let promise = clientDiscoverPromises.get(client);
  if (!promise) {
    promise = client.send('Target.setDiscoverTargets', { discover: true }).then(
      () => true,
      () => {
        if (clientDiscoverPromises.get(client) === promise) clientDiscoverPromises.delete(client);
        return false;
      },
    );
    clientDiscoverPromises.set(client, promise);
  }
  return promise;
}
class Skip extends Error {}
let current;
let specRoots;
let collected = false;
let activeCacheBust = '';
let daemonRunCounter = 0;

function callingSpec() {
  const previous = Error.prepareStackTrace;
  try {
    Error.prepareStackTrace = (_, stack) => stack;
    const { stack } = new Error();
    for (const frame of stack) {
      const source = frame.getFileName();
      if (specRoots.has(source)) return specRoots.get(source);
    }
  } finally {
    Error.prepareStackTrace = previous;
  }
}

function activeSuite() {
  if (!current) throw new Error('Register tests and hooks while loading a spec with bloodwright test');
  return current.isRoot ? callingSpec() ?? current : current;
}

function suite(title, mode) {
  return { title, mode, options: {}, hooks: Object.fromEntries(hookNames.map(name => [name, []])), entries: [] };
}

function define(title, body, mode, fixtures) {
  if (typeof title !== 'string' || typeof body !== 'function') throw new TypeError('Expected a test title and callback');
  activeSuite().entries.push({ title, body, mode, fixtures });
}

function describe(title, body, mode) {
  if (typeof title !== 'string' || typeof body !== 'function') throw new TypeError('Expected a suite title and callback');
  const parent = activeSuite();
  const previous = current;
  const child = suite(title, mode);
  parent.entries.push(child);
  current = child;
  try {
    if (body()?.then) throw new Error('test.describe callbacks must be synchronous');
  } finally { current = previous; }
}

function createTest(fixtures = new Map()) {
  function test(title, body) { define(title, body, undefined, fixtures); }
  test.only = (title, body) => define(title, body, 'only', fixtures);
  test.step = async (title, body) => {
    const pending = runtime.getStore()?.pendingSteps;
    const step = { label: title };
    pending?.add(step);
    try { return await body(); }
    finally { pending?.delete(step); }
  };
  test.skip = (title, body) => {
    if (typeof title === 'string' && typeof body === 'function') return define(title, body, 'skip', fixtures);
    if (!runtime.getStore()) throw new Error('Conditional test.skip is only supported inside a test or hook');
    if (title === undefined || title === true) throw new Skip(typeof body === 'string' ? body : '');
    if (title !== false) throw new TypeError('Expected a boolean skip condition');
  };
  test.describe = (title, body) => describe(title, body);
  test.describe.skip = (title, body) => describe(title, body, 'skip');
  test.describe.only = (title, body) => describe(title, body, 'only');
  test.describe.serial = (title, body) => describe(title, body, 'serial');
  test.use = options => {
    const { viewport, baseURL, colorScheme, reducedMotion } = options;
    for (const key of Object.keys(options)) {
      if (!['viewport', 'baseURL', 'colorScheme', 'reducedMotion'].includes(key)) {
        throw new Error('Unsupported lightweight runner fixture option: ' + key);
      }
    }
    if (![undefined, null, 'light', 'dark', 'no-preference'].includes(colorScheme)) {
      throw new TypeError('colorScheme must be light, dark, no-preference, or null');
    }
    if (![undefined, null, 'reduce', 'no-preference'].includes(reducedMotion)) {
      throw new TypeError('reducedMotion must be reduce, no-preference, or null');
    }
    if (viewport !== undefined && viewport !== null
        && !['width', 'height'].every(key => Number.isInteger(viewport[key]) && viewport[key] > 0)) {
      throw new TypeError('viewport must contain positive integer width and height, or be null');
    }
    if (baseURL !== undefined) new URL(baseURL);
    Object.assign(activeSuite().options, options);
  };
  for (const hook of hookNames) {
    test[hook] = (title, body) => {
      const callback = typeof title === 'function' ? title : body;
      if (typeof callback !== 'function') throw new TypeError('Expected a callback for ' + hook);
      activeSuite().hooks[hook].push({ callback, fixtures });
    };
  }
  test.extend = definitions => {
    const extended = new Map(fixtures);
    for (const [name, value] of Object.entries(definitions)) {
      const inherited = fixtures.get(name);
      const options = Array.isArray(value) && value[1];
      const isTuple = Array.isArray(value) && value.length === 2 && options
        && typeof options === 'object' && !Array.isArray(options)
        && (typeof value[0] === 'function'
          || ['option', 'scope', 'auto', 'box', 'timeout', 'title'].some(key => Object.hasOwn(options, key)));
      const [valueOrSetup, { scope = inherited?.scope ?? (name === 'browser' ? 'worker' : 'test'), auto = inherited?.auto ?? false } = {}] =
        isTuple ? value : [value];
      const setup = typeof valueOrSetup === 'function' ? valueOrSetup : async ({}, use) => use(valueOrSetup);
      if (!['test', 'worker'].includes(scope)) {
        throw new TypeError('Invalid lightweight runner fixture: ' + name);
      }
      extended.set(name, { setup, scope, auto, inherited });
    }
    return createTest(extended);
  };
  return test;
}
export const test = createTest();
export default test;

const specPattern = /(?:^|[.-])(?:spec|test)\.(?:[cm]?js|m?ts)$/;
async function specFiles(paths, cwd = process.cwd()) {
  const files = new Set();
  const seen = new Set();
  async function visit(path, explicit = false) {
    const info = await stat(path);
    if (info.isDirectory()) {
      path = await realpath(path);
      if (seen.has(path)) return;
      seen.add(path);
      const entries = await readdir(path, { withFileTypes: true });
      for (const entry of entries.sort((a, b) => a.name.localeCompare(b.name))) {
        if (entry.name.startsWith('.') || entry.name === 'node_modules') continue;
        if (entry.isDirectory() || entry.isFile() && specPattern.test(entry.name)) await visit(join(path, entry.name));
      }
    } else if (info.isFile() && (explicit || specPattern.test(path))) {
      files.add(await realpath(path));
    }
  }
  for (const path of paths.length ? paths : ['.']) await visit(resolve(cwd, path), true);
  return [...files];
}

const runnerUrl = new URL('./runner.js', import.meta.url).href;
const specExtensions = ['.ts', '.mts', '.js', '.mjs', '/index.ts', '/index.js'];
const missingModuleCodes = new Set(['ERR_MODULE_NOT_FOUND', 'ERR_UNSUPPORTED_DIR_IMPORT']);
let syncLoaderHook;
let loaderPort;

function applyCacheBust(resolved) {
  if (!activeCacheBust || !resolved?.url?.startsWith('file:')) return resolved;
  if (resolved.url === runnerUrl || resolved.url.includes('/node_modules/')) return resolved;
  const u = new URL(resolved.url);
  if (!u.searchParams.has('bw_run')) {
    u.searchParams.set('bw_run', activeCacheBust);
    return { ...resolved, url: u.href };
  }
  return resolved;
}

async function setLoaderActive(active, cacheBust = '') {
  activeCacheBust = active ? cacheBust : '';
  if (typeof nodeModule.registerHooks === 'function') {
    if (active) {
      if (!syncLoaderHook) {
        syncLoaderHook = nodeModule.registerHooks({
          resolve(specifier, context, nextResolve) {
            if (specifier === '@playwright/test' || specifier === 'bloodwright-core/test') {
              return { url: runnerUrl, shortCircuit: true };
            }
            if (/^\.\.?\//.test(specifier) && context.parentURL?.startsWith('file:')) {
              const parent = new URL(context.parentURL);
              parent.search = '';
              parent.hash = '';
              const url = new URL(specifier, parent);
              if (!extname(url.pathname)) {
                try { return applyCacheBust(nextResolve(specifier, context)); }
                catch (error) {
                  if (!missingModuleCodes.has(error.code)) throw error;
                  for (const extension of specExtensions) {
                    const candidate = new URL(url);
                    candidate.pathname = candidate.pathname.replace(/\/$/, '') + extension;
                    try { return applyCacheBust(nextResolve(candidate.href, context)); }
                    catch (cause) { if (!missingModuleCodes.has(cause.code)) throw cause; }
                  }
                  throw error;
                }
              }
              return applyCacheBust(nextResolve(specifier, context));
            }
            return nextResolve(specifier, context);
          },
          load(url, context, nextLoad) {
            if (url.startsWith('file:') && /\.(?:ts|mts)$/.test(new URL(url).pathname) && !context.conditions?.includes('require')) {
              const [major, minor] = process.versions.node.split('.').map(Number);
              if (major === 22 && minor < 7) throw new Error('TypeScript specs require Node.js 22.7 or later');
              const clean = new URL(url);
              clean.search = '';
              clean.hash = '';
              return { format: 'module-typescript', source: readFileSync(clean, 'utf8'), shortCircuit: true };
            }
            return nextLoad(url, context);
          },
        });
      }
    } else if (syncLoaderHook) {
      syncLoaderHook.deregister();
      syncLoaderHook = undefined;
    }
    return;
  }
  if (!loaderPort) {
    const { port1, port2 } = new MessageChannel();
    nodeModule.register('./runner-loader.js', import.meta.url, { data: { port: port2 }, transferList: [port2] });
    loaderPort = port1;
  }
  const ack = once(loaderPort, 'message');
  loaderPort.ref();
  try {
    loaderPort.postMessage({ active, cacheBust: activeCacheBust });
    await ack;
  } finally { loaderPort.unref(); }
}

async function collect(files, { reuseProcess = false, cacheBust = '', cwd = process.cwd() } = {}) {
  if (!reuseProcess) {
    if (collected) throw new Error('The lightweight runner supports one run per process; start a new process to run again');
    collected = true;
  }
  return collectSpecs(files, createSpecRoots(files, cacheBust, cwd), cacheBust);
}

async function collectSpecs(files, roots, cacheBust = '') {
  try {
    specRoots = roots;
    await setLoaderActive(true, cacheBust);
    return await importSpecs(files, cacheBust);
  } finally {
    specRoots = undefined;
    if (loaderPort || syncLoaderHook) await setLoaderActive(false, '');
  }
}

function createSpecRoots(knownFiles, cacheBust = '', cwd = process.cwd()) {
  const roots = new Map();
  const suffix = cacheBust ? '?bw_run=' + cacheBust : '';
  for (const file of knownFiles) {
    const root = { ...suite(relative(cwd, file)), isRoot: true };
    const href = pathToFileURL(file).href;
    roots.set(href, root);
    if (suffix) roots.set(href + suffix, root);
    roots.set(file, root);
  }
  return roots;
}

async function importSpecs(files, cacheBust = '') {
  const cases = [];
  const ids = new Set();
  const suffix = cacheBust ? '?bw_run=' + cacheBust : '';
  try {
    for (const file of files) {
      current = specRoots.get(file);
      await import(pathToFileURL(file).href + suffix);
    }
  } finally {
    current = undefined;
  }
  for (const file of files) {
    const root = specRoots.get(file);
    function walk(group, parents, skipped, focused) {
      root.wholeFile ||= group.mode === 'serial' || group.hooks.beforeAll.length > 0 || group.hooks.afterAll.length > 0;
      const groups = [...parents, group];
      skipped ||= group.mode === 'skip';
      focused ||= group.mode === 'only';
      for (const entry of group.entries) {
        if (entry.entries) walk(entry, groups, skipped, focused);
        else {
          const titles = [...groups.slice(1).map(group => group.title), entry.title];
          const id = JSON.stringify([file, ...titles]);
          const titlePath = [root.title, ...titles];
          const name = titlePath.join(' › ');
          if (ids.has(id)) throw new Error('Duplicate test title: ' + name);
          ids.add(id);
          cases.push({
            ...entry, groups, id, file, titlePath, skipped: skipped || entry.mode === 'skip',
            focused: focused || entry.mode === 'only', name,
          });
        }
      }
    }
    walk(root, [], false, false);
  }
  return cases;
}

async function withTimeout(fn, timeout, title) {
  const controller = new AbortController();
  const scope = {
    signal: controller.signal, timers: timeout ? new Set() : undefined, timedOut: false,
    pendingSteps: timeout ? new Set() : undefined,
  };
  let remaining = timeout;
  let timer, startedAt;
  function expire() {
    scope.timedOut = true;
    const pending = [...scope.pendingSteps].map(step => step.label + (step.reason ? ': ' + step.reason : ''));
    const detail = pending.length ? ' while waiting for ' + pending.join('; ') : '';
    controller.abort(new Error('Timed out after ' + timeout + ' ms: ' + title + detail));
    for (const pending of scope.timers) clearTimeout(pending);
  }
  function arm() {
    startedAt = performance.now();
    timer = setTimeout(expire, Math.max(0, remaining));
  }
  scope.withoutDeadline = async operation => {
    if (!timeout) return operation();
    clearTimeout(timer);
    remaining -= performance.now() - startedAt;
    try { return await operation(); }
    finally { arm(); }
  };
  if (timeout) arm();
  let abort;
  const canceled = new Promise((_, reject) => {
    abort = () => reject(controller.signal.reason);
    controller.signal.addEventListener('abort', abort, { once: true });
  });
  try { return await Promise.race([canceled, runtime.run(scope, fn, controller.signal)]); }
  finally {
    clearTimeout(timer);
    scope.timers = undefined;
    controller.signal.removeEventListener('abort', abort);
    controller.abort();
  }
}

const errorText = error => error?.stack ?? String(error);
function failure(name, error) {
  return error instanceof Skip ? { name, status: 'skipped' }
    : { name, status: 'failed', error: errorText(error) };
}

const parameterNames = new WeakMap();
function fixtureNames(callback) {
  if (parameterNames.has(callback)) return parameterNames.get(callback);
  const source = Function.prototype.toString.call(callback).replace(/\/\*[\s\S]*?\*\/|\/\/[^\n]*/g, '').trim();
  const match = /^[^(=]*\(\s*(?:\{([^{}]*)\}\s*(?=[,)])|\))/.exec(source);
  const named = /^(?:async\s+)?[$\w]+\s*=>/.test(source) || /^[^(=]*\(\s*[$\w]+\s*(?=[,)])/.test(source);
  if (!match && !named) throw new Error('Unsupported fixture callback parameters');
  const names = match ? (match[1] ?? '').split(',').map(part => part.trim()).filter(Boolean).map(part => {
    const binding = /^([$\w]+)(?:\s*:\s*[$\w]+)?$/.exec(part);
    if (!binding) throw new Error('Unsupported fixture binding: ' + part);
    return binding[1];
  }) : null;
  parameterNames.set(callback, names);
  return names;
}

function deferred() {
  let resolve, reject;
  const promise = new Promise((yes, no) => { resolve = yes; reject = no; });
  return { promise, resolve, reject };
}

function startFixture(name, setup, deps, info) {
  const ready = deferred();
  const released = deferred();
  let used = false;
  let stopped = false;
  let phase = runtime.getStore();
  const scope = {
    get signal() { return phase.signal; },
    get timers() { return phase.timers; },
    get timedOut() { return phase.timedOut; },
    get pendingSteps() { return phase.pendingSteps; },
  };
  const done = Promise.resolve().then(() => runtime.run(scope, setup, deps, async value => {
    if (used || stopped) throw new Error('Fixture ' + name + ' called use after setup or more than once');
    used = true;
    ready.resolve(value);
    await released.promise;
  }, info)).then(() => {
    if (!used) throw new Error('Fixture ' + name + ' did not call use()');
  });
  done.catch(error => ready.reject(error));
  return {
    value: ready.promise,
    async close() {
      stopped = true;
      phase = runtime.getStore();
      released.resolve();
      if (used) await done;
    },
  };
}

function checkErrors(errors) {
  const failed = errors.filter(error => !(error instanceof Skip));
  if (failed.length > 1) throw new Error(failed.map(errorText).join('\n'));
  if (failed.length) throw failed[0];
  if (errors.length) throw errors[0];
}

async function withSignalCleanup(run, worker = false) {
  const controller = new AbortController();
  const cleanups = [];
  let stopping;
  function stop(signal, exitCode) {
    if (stopping) return;
    controller.abort();
    stopping = (async () => {
      const results = await Promise.allSettled(cleanups.map(async cleanup => cleanup(signal)));
      for (const result of results) {
        if (result.status === 'rejected') console.error('Shutdown failed: ' + closeErrorText(result.reason));
      }
      process.exit(exitCode);
    })();
  }
  const interrupt = () => stop('SIGINT', 130);
  const terminate = () => stop('SIGTERM', 143);
  function onMessage(message) {
    if (message?.type !== 'shutdown') return;
    if (message.signal === 'SIGINT') interrupt();
    else if (message.signal === 'SIGTERM') terminate();
  }
  process.on('SIGINT', interrupt);
  process.on('SIGTERM', terminate);
  if (worker) process.on('message', onMessage);
  try {
    return await run({ signal: controller.signal, cleanups });
  } finally {
    await stopping;
    process.off('SIGINT', interrupt);
    process.off('SIGTERM', terminate);
    if (worker) process.off('message', onMessage);
  }
}

const closeErrorText = error => error?.message ?? String(error);

let activeWorkerIpc = null;
let pushedSharedBrowser = null;
let sharedBrowserWaiters = [];

function createProcessIpc() {
  return {
    send(message, cb) { process.send(message, cb); },
    onMessage(fn) { process.on('message', fn); },
    offMessage(fn) { process.off('message', fn); },
    onceDisconnect(fn) { process.once('disconnect', fn); },
    offDisconnect(fn) { process.off('disconnect', fn); },
    isConnected() { return Boolean(process.connected); },
  };
}

function createThreadIpc(port) {
  let closed = false;
  port.once('close', () => { closed = true; });
  return {
    send(message, cb) {
      if (closed) { cb?.(new Error('Parent port closed')); return; }
      try { port.postMessage(message); cb?.(null); }
      catch (error) { cb?.(error); }
    },
    onMessage(fn) { port.on('message', fn); },
    offMessage(fn) { port.off('message', fn); },
    onceDisconnect(fn) { port.once('close', fn); },
    offDisconnect(fn) { port.off('close', fn); },
    isConnected() { return !closed; },
  };
}

function handleSharedBrowserPush(message) {
  let outcome = null;
  if (message?.type === 'browserReady') {
    outcome = { ok: true, value: { endpoint: message.endpoint, pid: message.pid, fallback: false } };
  } else if (message?.type === 'browserFallback') {
    outcome = { ok: true, value: { fallback: true } };
  } else if (message?.type === 'browserError') {
    outcome = { ok: false, error: new Error(message.error || 'Failed to acquire shared browser') };
  }
  if (!outcome) return;
  pushedSharedBrowser = outcome;
  const waiters = sharedBrowserWaiters.splice(0);
  for (const w of waiters) w(outcome);
}

function requestSharedBrowser(signal) {
  signal?.throwIfAborted();
  if (pushedSharedBrowser) {
    return pushedSharedBrowser.ok
      ? Promise.resolve(pushedSharedBrowser.value)
      : Promise.reject(pushedSharedBrowser.error);
  }
  const ipc = activeWorkerIpc;
  if (!ipc) return Promise.resolve({ fallback: true });
  return new Promise((resolve, reject) => {
    let settled = false;
    function cleanup() {
      const idx = sharedBrowserWaiters.indexOf(onOutcome);
      if (idx !== -1) sharedBrowserWaiters.splice(idx, 1);
      ipc.offDisconnect(onDisconnect);
      signal?.removeEventListener('abort', onAbort);
    }
    function onOutcome(outcome) {
      if (settled) return;
      settled = true;
      cleanup();
      if (outcome.ok) resolve(outcome.value);
      else reject(outcome.error);
    }
    function onAbort() {
      if (settled) return;
      settled = true;
      cleanup();
      reject(signal.reason);
    }
    function onDisconnect() {
      if (settled) return;
      settled = true;
      cleanup();
      reject(new Error('Parent IPC channel disconnected while acquiring shared browser'));
    }
    sharedBrowserWaiters.push(onOutcome);
    ipc.onceDisconnect(onDisconnect);
    signal?.addEventListener('abort', onAbort, { once: true });
    ipc.send({ type: 'acquireBrowser' }, error => {
      if (error && !settled) {
        settled = true;
        cleanup();
        reject(error);
      }
    });
  });
}

function entryNeedsBrowser(entry) {
  function checkName(name, fixtures, seen, chain = []) {
    if (!name) return false;
    const previous = chain.at(-1);
    const definition = previous?.name === name ? previous.definition.inherited : fixtures.get(name);
    if (!definition) return name === 'browser' || name === 'context' || name === 'page';
    if (chain.some(item => item.definition === definition)) return false;
    if (seen.has(definition)) return false;
    seen.add(definition);
    let deps;
    try { deps = fixtureNames(definition.setup); } catch { return false; }
    if (!deps) return false;
    return deps.some(dep => checkName(dep, fixtures, seen, [...chain, { name, definition }]));
  }
  function checkCallback(cb, fixtures, seen) {
    let names;
    try { names = fixtureNames(cb); } catch { return false; }
    const targetNames = names ?? ['page', ...fixtures.keys()];
    return targetNames.some(name => checkName(name, fixtures, seen));
  }
  function checkAuto(fixtures, seen, scopeFilter = null) {
    for (const [name, definition] of fixtures) {
      if (definition.auto && (!scopeFilter || definition.scope === scopeFilter) && checkName(name, fixtures, seen)) {
        return true;
      }
    }
    return false;
  }
  const entrySeen = new Set();
  if (checkAuto(entry.fixtures, entrySeen) || checkCallback(entry.body, entry.fixtures, entrySeen)) return true;
  for (const group of entry.groups) {
    for (const kind of hookNames) {
      for (const hook of group.hooks[kind]) {
        const merged = hook.fixtures === entry.fixtures || !hook.fixtures.size
          ? entry.fixtures : new Map([...hook.fixtures, ...entry.fixtures]);
        const hookSeen = merged === entry.fixtures ? entrySeen : new Set();
        if (checkAuto(merged, hookSeen, 'worker') || checkCallback(hook.callback, merged, hookSeen)) return true;
      }
    }
  }
  return false;
}

async function execute(units, options, workerIndex, shutdown, eagerBrowser = false, initialPageOptions = null, sharedRuntime = null) {
  const results = [];
  const { timeout, sharedBrowser, ...launchOptions } = options;
  const externalClient = Boolean(sharedRuntime?.getClient);
  let ownsClient = !externalClient;
  let browser;
  let attachedClient;
  const prewarmedQueue = [];
  let closingBrowser = false;
  const pendingDisposals = new Set();
  const disposalErrors = [];
  const ownedContexts = new Set();
  const primaryTargets = new Map();
  const taintedContexts = new Set();
  let discoverEnabled = false;
  const onTargetCreated = ({ method, params }) => {
    if (method !== 'Target.targetCreated') return;
    const info = params?.targetInfo;
    const ctxId = info?.browserContextId;
    if (!ctxId || !ownedContexts.has(ctxId)) return;
    const primary = primaryTargets.get(ctxId);
    if (!primary) {
      if (info.type === 'page') primaryTargets.set(ctxId, info.targetId);
      else taintedContexts.add(ctxId);
    } else if (info.targetId !== primary) {
      // Any secondary target (OOPIF, self-closing popup, service/shared worker) permanently taints this context.
      taintedContexts.add(ctxId);
    }
  };
  const trackBrowserTargets = client => {
    attachedClient = client;
    client.on('event', onTargetCreated);
    return ensureClientDiscover(client).then(
      ok => { discoverEnabled = ok; },
      () => { discoverEnabled = false; },
    );
  };
  const getBrowser = () => browser ??= (async () => {
    const launchTimeout = timeout && Math.max(timeout, 30_000);
    let client;
    if (externalClient) {
      client = await sharedRuntime.getClient();
    } else if (sharedBrowser && activeWorkerIpc) {
      const acquired = await requestSharedBrowser(shutdown.signal);
      if (!acquired.fallback) {
        client = await launchDirect({ cdpUrl: acquired.endpoint, sharedPid: acquired.pid, timeout: launchTimeout }, shutdown.signal);
      }
    }
    if (!client) {
      ownsClient = true;
      client = await launchDirect({ ...launchOptions, timeout: launchTimeout }, shutdown.signal);
    }
    if (launchOptions.engine !== 'blood' && !/(?:^|[\\/])blood-browser(?:\.exe)?$/i.test(launchOptions.executablePath ?? '')) {
      // Pipeline Target.setDiscoverTargets in parallel with initial BrowserContext/Page creation (0 extra startup RTT).
      // Recycling checks discoverEnabled at test close, failing closed if this hasn't resolved yet.
      void trackBrowserTargets(client);
    }
    return client;
  })();
  if (eagerBrowser && !shutdown.signal.aborted) {
    void getBrowser().then(() => {
      if (initialPageOptions && !closingBrowser && !shutdown.signal.aborted && !sharedRuntime?.hasWarmSlot?.()) {
        startPrewarmContext(initialPageOptions, 1);
      }
    }, () => {});
  }
  function sameEmulationOptions(a, b) {
    if (!a || !b) return false;
    if (a.colorScheme !== b.colorScheme || a.reducedMotion !== b.reducedMotion) return false;
    if (a.viewport === b.viewport) return true;
    if (!a.viewport || !b.viewport) return false;
    return a.viewport.width === b.viewport.width && a.viewport.height === b.viewport.height;
  }
  function samePageOptions(a, b) {
    if (!sameEmulationOptions(a, b)) return false;
    return a.timeout === b.timeout && a.baseURL === b.baseURL;
  }
  function wrapContext(client, browserContextId, pageOptions = {}, prewarmedPage = null) {
    const pages = new Set();
    let readyPage = prewarmedPage;
    let closing;
    let pageCreations = prewarmedPage ? 1 : 0;
    let userClosed = false;
    const context = {
      browser: () => browserValue,
      _client: client,
      _browserContextId: browserContextId,
      _canRecycle: () => !closing && !userClosed && pageCreations === 1 && pages.size === 1,
      async newPage() {
        if (readyPage) {
          const page = readyPage;
          readyPage = null;
          return page;
        }
        pageCreations++;
        const page = await Page.create(
          client, browserContextId, {
            timeout, sharedBrowser: !!sharedBrowser,
            engine: launchOptions.engine, executablePath: launchOptions.executablePath,
            ...pageOptions,
          }, () => runtime.getStore(),
        );
        pages.add(page);
        page.context = () => context;
        return page;
      },
      close() {
        userClosed = true;
        return closing ??= (async () => {
          readyPage = null;
          ownedContexts.delete(browserContextId);
          primaryTargets.delete(browserContextId);
          taintedContexts.delete(browserContextId);
          for (const page of pages) page.dispose();
          await client.send('Target.disposeBrowserContext', { browserContextId });
        })();
      },
    };
    if (readyPage) {
      pages.add(readyPage);
      readyPage.context = () => context;
    }
    return context;
  }
  const browserValue = {
    async newContext(pageOptions = {}) {
      const client = await getBrowser();
      const { browserContextId } = await client.send('Target.createBrowserContext', { disposeOnDetach: true });
      ownedContexts.add(browserContextId);
      return wrapContext(client, browserContextId, pageOptions);
    },
  };
  async function queueDispose(ctx) {
    if (!ctx) return;
    const gate = pendingDisposals.size >= 3 ? Promise.race(pendingDisposals) : null;
    let p;
    p = (async () => {
      try {
        await ctx.close();
      } catch (error) {
        disposalErrors.push(error);
      } finally {
        pendingDisposals.delete(p);
      }
    })();
    pendingDisposals.add(p);
    if (gate) await gate;
  }
  function startPrewarmContext(nextPageOptions = null, targetDepth = 1, warmRenderer = false) {
    if (!browser || closingBrowser || shutdown.signal.aborted) return;
    const cap = Math.min(2, Math.max(1, targetDepth));
    while (prewarmedQueue.length < cap) {
      const allowPage = launchOptions.headless !== false && Boolean(nextPageOptions);
      const promise = (async () => {
        const client = await getBrowser();
        const { browserContextId } = await client.send('Target.createBrowserContext', { disposeOnDetach: true });
        ownedContexts.add(browserContextId);
        if (!allowPage || closingBrowser || shutdown.signal.aborted) {
          return { client, browserContextId, page: null, pageOptions: null };
        }
        try {
          const page = await Page.create(
            client, browserContextId, {
              timeout, sharedBrowser: !!sharedBrowser,
              engine: launchOptions.engine, executablePath: launchOptions.executablePath,
              ...nextPageOptions,
            }, () => runtime.getStore(),
          );
          // Background slots pre-install motion tracker + isolated world + warm FontCache/LayoutNG.
          // Initial i=0 slot skips blocking here because page.goto() pipelines addScriptToEvaluateOnNewDocument with Page.navigate (0 extra RTTs).
          if (warmRenderer) await Promise.all([page.prewarmMotionTracker(), page.prewarmRenderer()]);
          return { client, browserContextId, page, pageOptions: nextPageOptions };
        } catch {
          return { client, browserContextId, page: null, pageOptions: null };
        }
      })();
      promise.catch(() => {});
      prewarmedQueue.push(promise);
    }
  }
  function queueRecycleContext(ctx, oldPage, nextPageOptions, forWarmReturn = false) {
    const client = ctx._client;
    const browserContextId = ctx._browserContextId;
    const desc = oldPage.recycleDescriptor();
    oldPage.dispose();
    const promise = (async () => {
      try {
        if ((!forWarmReturn && closingBrowser) || shutdown.signal.aborted) {
          await client.send('Target.disposeBrowserContext', { browserContextId }).catch(() => {});
          return null;
        }
        const { frameId } = await Page.resetForRecycle(
          client, browserContextId, desc.targetId, desc.sessionId, desc.frameId, desc.origins,
        );
        if ((!forWarmReturn && closingBrowser) || shutdown.signal.aborted || taintedContexts.has(browserContextId)) {
          ownedContexts.delete(browserContextId);
          primaryTargets.delete(browserContextId);
          taintedContexts.delete(browserContextId);
          await client.send('Target.disposeBrowserContext', { browserContextId }).catch(() => {});
          return null;
        }
        const freshPage = Page.fromSession(
          client, desc.targetId, desc.sessionId, frameId, {
            timeout, sharedBrowser: !!sharedBrowser,
            engine: launchOptions.engine, executablePath: launchOptions.executablePath,
            ...nextPageOptions,
          }, () => runtime.getStore(), desc.motionEv, desc.motionPromise, desc.isoWorld, desc.isoInstalled,
        );
        if (!desc.motionPromise) void freshPage.prewarmMotionTracker();
        return { client, browserContextId, page: freshPage, pageOptions: nextPageOptions };
      } catch {
        // Fail closed: dispose the entire BrowserContext so no state can ever leak.
        ownedContexts.delete(browserContextId);
        primaryTargets.delete(browserContextId);
        taintedContexts.delete(browserContextId);
        await client.send('Target.disposeBrowserContext', { browserContextId }).catch(() => {});
        return null;
      }
    })();
    promise.catch(() => {});
    prewarmedQueue.push(promise);
  }
  function takePrewarmedContext(pageOptions) {
    if (!prewarmedQueue.length) return null;
    const promise = prewarmedQueue.shift();
    return promise.then(async entry => {
      if (!entry) return null;
      const { client, browserContextId, page, pageOptions: warmOpts } = entry;
      if (page && sameEmulationOptions(warmOpts, pageOptions)) {
        page.options = { ...page.options, timeout: pageOptions.timeout, baseURL: pageOptions.baseURL };
        return wrapContext(client, browserContextId, pageOptions, page);
      }
      if (page) {
        page.dispose();
        await client.send('Target.closeTarget', { targetId: page.targetId }).catch(() => {});
      }
      return wrapContext(client, browserContextId, pageOptions, null);
    });
  }
  async function drainPrewarmAndDisposals() {
    closingBrowser = true;
    // On clean exit of a per-worker shared-browser process/thread (non-external client), every context was created
    // with disposeOnDetach: true, so closing the worker's WebSocket immediately disposes all spare contexts inside
    // Chromium without paying extra sequential Target.disposeBrowserContext RTTs!
    // When sharing an external long-lived CDPClient (--in-process or --daemon), the WS stays open so we MUST
    // either return clean standby slots to the daemon warm pool or explicitly dispose them.
    if (sharedBrowser && ownsClient && !shutdown.signal.aborted && !pendingDisposals.size && !disposalErrors.length) {
      const batch = prewarmedQueue.splice(0);
      for (const promise of batch) {
        void promise.then(entry => entry?.page?.dispose(), () => {});
      }
      ownedContexts.clear();
      primaryTargets.clear();
      taintedContexts.clear();
      return;
    }
    while (prewarmedQueue.length || pendingDisposals.size) {
      if (prewarmedQueue.length) {
        const batch = prewarmedQueue.splice(0);
        await Promise.allSettled(batch.map(async promise => {
          try {
            const entry = await promise;
            if (!entry) return;
            const { client, browserContextId, page } = entry;
            ownedContexts.delete(browserContextId);
            primaryTargets.delete(browserContextId);
            taintedContexts.delete(browserContextId);
            if (!shutdown.signal.aborted && page && sharedRuntime?.returnWarmSlot?.(entry)) {
              return;
            }
            page?.dispose();
            await client.send('Target.disposeBrowserContext', { browserContextId });
          } catch {
            // Ignore speculative prewarm failure if the spare context was never used.
          }
        }));
      }
      if (pendingDisposals.size) await Promise.allSettled([...pendingDisposals]);
    }
  }
  let closeError;
  let closeBrowserPromise;
  const closeBrowser = () => (closeBrowserPromise ??= (async () => {
    await drainPrewarmAndDisposals();
    if (attachedClient) {
      attachedClient.off('event', onTargetCreated);
      attachedClient = undefined;
    }
    const client = await browser?.catch(error => {
      if (shutdown.signal.aborted && error !== shutdown.signal.reason) throw error;
    });
    if (ownsClient) await client?.close();
    if (disposalErrors.length) {
      throw new Error(disposalErrors.map(closeErrorText).join('; '));
    }
  })());
  shutdown.cleanups.push(closeBrowser);
  const workerCache = new Map();
  const workerInstances = [];
  const remaining = new Map();
  const started = new Map();

  async function tearDown(instances, errors, title) {
    for (const instance of instances.reverse()) {
      try { await withTimeout(() => instance.close(), timeout, title + ' fixture teardown'); }
      catch (error) { errors.push(error); }
    }
  }

  function testScope(entry, info, canPrewarmNext = false, syncDispose = false, nextPageOptions = null) {
    const cache = new Map();
    const instances = [];
    let context, opening, page;
    let directContextRequested = false;
    let usedCustomBrowserOrContext = false;

    const pageOptions = Object.assign({ timeout }, ...entry.groups.map(group => group.options));
    function getContext(browserFixture, canPrewarm) {
      return opening ??= runtime.getStore().withoutDeadline(() => runtime.exit(async () => {
        shutdown.signal.throwIfAborted();
        if (canPrewarm) {
          while (prewarmedQueue.length) {
            const hit = await takePrewarmedContext(pageOptions);
            if (hit) {
              context = hit;
              // Keep 1 standby slot ready while this test runs; ping-pong recycling refills the 2nd slot on close.
              if (canPrewarmNext && prewarmedQueue.length < 1 && !sharedRuntime?.hasWarmSlot?.()) {
                startPrewarmContext(nextPageOptions, 1, true);
              }
              return context;
            }
          }
          if (sharedRuntime?.takeWarmSlot) {
            await getBrowser();
            const warm = await sharedRuntime.takeWarmSlot(pageOptions);
            if (warm) {
              const { client, browserContextId, page: warmPage, pageOptions: warmOpts } = warm;
              ownedContexts.add(browserContextId);
              if (warmPage && sameEmulationOptions(warmOpts, pageOptions)) {
                if (warmPage.targetId) primaryTargets.set(browserContextId, warmPage.targetId);
                warmPage.options = { ...warmPage.options, timeout: pageOptions.timeout, baseURL: pageOptions.baseURL };
                context = wrapContext(client, browserContextId, pageOptions, warmPage);
              } else {
                if (warmPage) {
                  warmPage.dispose();
                  await client.send('Target.closeTarget', { targetId: warmPage.targetId }).catch(() => {});
                }
                context = wrapContext(client, browserContextId, pageOptions, null);
              }
              if (canPrewarmNext && prewarmedQueue.length < 1 && !sharedRuntime?.hasWarmSlot?.()) {
                startPrewarmContext(nextPageOptions, 1, true);
              }
              return context;
            }
          }
        }
        context = await browserFixture.newContext(pageOptions);
        if (canPrewarm && canPrewarmNext && prewarmedQueue.length < 1 && !sharedRuntime?.hasWarmSlot?.()) {
          startPrewarmContext(nextPageOptions, 1, true);
        }
        return context;
      }));
    }

    async function resolveFixture(name, fixtures, chain = [], worker = false) {
      const previous = chain.at(-1);
      const definition = previous?.name === name ? previous.definition.inherited : fixtures.get(name);
      runtime.getStore().signal.throwIfAborted();
      if (!definition) {
        if (name === 'browser') {
          await runtime.getStore().withoutDeadline(() => runtime.exit(getBrowser));
          return { instance: browserValue, value: browserValue };
        }
        if (name === 'context' || name === 'page') {
          if (worker) throw new Error('Worker fixture cannot depend on test fixture: ' + name);
          if (name === 'context') {
            if (!chain.length || chain.at(-1).name !== 'page' || chain.at(-1).definition !== null) {
              directContextRequested = true;
            }
            const { value } = await resolveFixture('browser', fixtures, chain);
            const base = await getContext(value, value === browserValue && !fixtures.has('browser'));
            return { instance: base, value: base };
          }
          const { value } = await resolveFixture('context', fixtures, [...chain, { name: 'page', definition: null }]);
          page ??= await runtime.getStore().withoutDeadline(() => runtime.exit(() => value.newPage()));
          return { instance: page, value: page };
        }
        if (previous?.name === name) {
          throw new Error('Fixture dependency cycle: ' + [...chain.map(item => item.name), name].join(' -> '));
        }
        throw new Error('Unknown fixture: ' + name);
      }
      if (name === 'browser' || name === 'context') usedCustomBrowserOrContext = true;
      if (worker && definition.scope !== 'worker') throw new Error('Worker fixture cannot depend on test fixture: ' + name);
      if (chain.some(item => item.definition === definition)) {
        throw new Error('Fixture dependency cycle: ' + [...chain.map(item => item.name), name].join(' -> '));
      }
      const isWorker = definition.scope === 'worker';
      const dependencies = [];
      const args = [];
      const names = fixtureNames(definition.setup);
      if (!names) throw new Error('Fixture setup must destructure its dependencies: ' + name);
      for (const dep of names) {
        const { instance, value } = await resolveFixture(dep, fixtures, [...chain, { name, definition }], isWorker);
        dependencies.push(instance);
        args.push([dep, value]);
      }
      runtime.getStore().signal.throwIfAborted();
      const table = isWorker ? workerCache : cache;
      let entries = table.get(definition);
      if (!entries) table.set(definition, entries = []);
      let instance = entries.find(record => record.dependencies.every((dep, index) => dep === dependencies[index]))?.instance;
      if (!instance) {
        instance = startFixture(name, definition.setup, Object.fromEntries(args), info);
        entries.push({ dependencies, instance });
        (isWorker ? workerInstances : instances).push(instance);
      }
      return { instance, value: await instance.value };
    }

    return {
      async auto(scope, fixtures = entry.fixtures) {
        for (const [name, definition] of fixtures) {
          if (definition.scope === scope && definition.auto) await resolveFixture(name, fixtures);
        }
      },
      async invoke(callback, fixtures = entry.fixtures) {
        const args = [];
        const names = fixtureNames(callback) ?? ['page', ...fixtures.keys()];
        for (const name of names) args.push([name, (await resolveFixture(name, fixtures)).value]);
        runtime.getStore().signal.throwIfAborted();
        return callback(Object.fromEntries(args), info);
      },
      async close(errors) {
        await tearDown(instances, errors, entry.name);
        await opening?.catch(() => {});
        if (context) {
          const ctxId = context._browserContextId;
          const wantWarmReturn = Boolean(sharedRuntime?.wantsWarmSlot?.());
          const recycleNextOptions = nextPageOptions ?? (wantWarmReturn ? pageOptions : null);
          const canRecycle = discoverEnabled && launchOptions.headless !== false && (canPrewarmNext || wantWarmReturn) && !syncDispose
            && !errors.length && !shutdown.signal.aborted && !directContextRequested && !usedCustomBrowserOrContext
            && !entry.fixtures.has('browser') && !entry.fixtures.has('context')
            && context._canRecycle?.() && page?.isRecyclable?.()
            && !taintedContexts.has(ctxId)
            && recycleNextOptions && sameEmulationOptions(pageOptions, recycleNextOptions)
            && prewarmedQueue.length < 2;
          if (canRecycle) {
            queueRecycleContext(context, page, recycleNextOptions, wantWarmReturn);
          } else if (canPrewarmNext && !syncDispose && !errors.length && !shutdown.signal.aborted) {
            await queueDispose(context);
          } else {
            try { await context.close(); }
            catch (error) { errors.push(error); }
          }
        }
      },
    };
  }

  function hookFixtures(entry, fixtures) {
    return fixtures === entry.fixtures || !fixtures.size ? entry.fixtures : new Map([...fixtures, ...entry.fixtures]);
  }

  function invokeHook(scope, entry, { callback, fixtures }) {
    return scope.invoke(callback, hookFixtures(entry, fixtures));
  }

  async function allHooks(entry, info, group, kind) {
    if (!group.hooks[kind].length) return;
    const scope = testScope(entry, info);
    const errors = [];
    for (const hook of group.hooks[kind]) {
      try { await withTimeout(() => invokeHook(scope, entry, hook), timeout, group.title + ' ' + kind); }
      catch (error) {
        errors.push(error);
        if (kind === 'beforeAll') break;
      }
    }
    await scope.close(errors);
    checkErrors(errors);
  }

  async function run(entry, info, canPrewarmNext = false, syncDispose = false, nextPageOptions = null) {
    const { groups, body, name } = entry;
    const scope = testScope(entry, info, canPrewarmNext, syncDispose, nextPageOptions);
    await withTimeout(async () => {
      await scope.auto('worker');
      for (const group of groups) {
        for (const kind of hookNames) {
          for (const hook of group.hooks[kind]) {
            if (hook.fixtures !== entry.fixtures) await scope.auto('worker', hookFixtures(entry, hook.fixtures));
          }
        }
      }
    }, timeout, name + ' worker fixture setup');
    for (const group of groups) {
      if (!started.has(group)) {
        started.set(group, null);
        try { await allHooks(entry, info, group, 'beforeAll'); }
        catch (error) { started.set(group, { error }); }
      }
      if (started.get(group)) throw started.get(group).error;
    }
    const entered = [];
    const errors = [];
    try {
      await withTimeout(async signal => {
        await scope.auto('test');
        for (const group of groups) {
          entered.push(group);
          for (const hook of group.hooks.beforeEach) {
            await invokeHook(scope, entry, hook);
            signal.throwIfAborted();
          }
        }
        await scope.invoke(body);
      }, timeout, name);
    } catch (error) {
      errors.push(error);
    } finally {
      for (const group of entered.reverse()) {
        for (const hook of group.hooks.afterEach) {
          try { await withTimeout(() => invokeHook(scope, entry, hook), timeout, group.title + ' afterEach'); }
          catch (error) { errors.push(error); }
        }
      }
      await scope.close(errors);
    }
    checkErrors(errors);
  }
  acquireTimerHook();
  try {
    for await (const cases of units) {
      for (const { groups } of cases) for (const group of groups) remaining.set(group, (remaining.get(group) ?? 0) + 1);
      for (let i = 0; i < cases.length; i++) {
        const entry = cases[i];
        shutdown.signal.throwIfAborted();
        const nextEntry = cases[i + 1];
        const moreAfterUnit = Number(cases.moreRemaining ?? (cases.hasMore ? 1 : 0));
        const canPrewarmNext = nextEntry ? entryNeedsBrowser(nextEntry) : moreAfterUnit > 0;
        let nextPageOptions = null;
        if (canPrewarmNext && launchOptions.headless !== false) {
          if (nextEntry) {
            if (!nextEntry.fixtures.has('browser') && !nextEntry.fixtures.has('context')) {
              nextPageOptions = Object.assign({ timeout }, ...nextEntry.groups.map(group => group.options));
            }
          } else if (moreAfterUnit > 0 && !entry.fixtures.has('browser') && !entry.fixtures.has('context')) {
            nextPageOptions = Object.assign({ timeout }, ...entry.groups.map(group => group.options));
          }
        }
        const willRunAfterAll = entry.groups.some(group => remaining.get(group) === 1 && group.hooks.afterAll.length > 0);
        const info = {
          workerIndex, parallelIndex: workerIndex, title: entry.title, titlePath: [...entry.titlePath],
          file: entry.file, retry: 0, timeout,
        };
        let result;
        const began = performance.now();
        try { await run(entry, info, canPrewarmNext, willRunAfterAll, nextPageOptions); result = { name: entry.name, status: 'passed' }; }
        catch (error) { result = failure(entry.name, error); }
        const duration = Math.round(performance.now() - began);
        for (const group of [...entry.groups].reverse()) {
          const count = remaining.get(group) - 1;
          remaining.set(group, count);
          if (count === 0 && started.has(group)) {
            try { await allHooks(entry, info, group, 'afterAll'); }
            catch (error) {
              if (result.status === 'failed') result.error += '\n' + errorText(error);
              else result = failure(entry.name, error);
            }
          }
        }
        results.push({ ...result, duration });
      }
    }
    const errors = [];
    await tearDown(workerInstances, errors, 'Worker');
    if (errors.length) {
      const last = results.at(-1);
      const details = errors.map(errorText).join('\n');
      if (last.status === 'failed') last.error += '\n' + details;
      else Object.assign(last, { status: 'failed', error: details });
    }
  } finally {
    releaseTimerHook();
    try { await closeBrowser(); }
    catch (error) { closeError = closeErrorText(error); }
    const idx = shutdown.cleanups.indexOf(closeBrowser);
    if (idx !== -1) shutdown.cleanups.splice(idx, 1);
  }
  return { results, closeError };
}

const workerFlag = '--bloodwright-test-worker';

async function workerExitedWithin(child, timeout) {
  if (!child.pid || child.exitCode !== null || child.signalCode !== null) return true;
  try {
    await once(child, 'exit', { signal: AbortSignal.timeout(timeout) });
    return true;
  } catch (error) {
    if (error.name === 'AbortError') return false;
    throw error;
  }
}

function worker(nextUnit, knownFiles, options, workerIndex, shutdown, onAcquireBrowser, unitInfo, initialReserved = 0) {
  const loadedFiles = new Set();
  return new Promise((resolve, reject) => {
    const child = fork(fileURLToPath(import.meta.url), [workerFlag], { execArgv: [] });
    shutdown.cleanups.push(async signal => {
      if (child.connected) child.send({ type: 'shutdown', signal }, () => {});
      if (await workerExitedWithin(child, 2500)) return;
      child.kill('SIGKILL');
      if (!await workerExitedWithin(child, 500)) throw new Error('Test worker did not exit: ' + child.pid);
    });
    let reply;
    let browserPushed = false;
    function send(message) {
      child.send(message, error => {
        if (error && !shutdown.signal.aborted) {
          child.kill();
          reject(error);
        }
      });
    }
    function pushSharedBrowser() {
      if (browserPushed || !onAcquireBrowser) return;
      browserPushed = true;
      Promise.resolve().then(() => onAcquireBrowser()).then(
        result => {
          if (!child.connected) return;
          if (result?.fallback) child.send({ type: 'browserFallback' }, () => {});
          else child.send({ type: 'browserReady', endpoint: result.endpoint, pid: result.pid }, () => {});
        },
        error => {
          if (child.connected) child.send({ type: 'browserError', error: closeErrorText(error) }, () => {});
        },
      );
    }
    child.on('message', message => {
      if (message?.type === 'acquireBrowser' && onAcquireBrowser) {
        pushSharedBrowser();
        return;
      }
      if (message.type !== 'ready') reply = message;
      else if (!shutdown.signal.aborted) send({ type: 'unit', unit: nextUnit(0, loadedFiles) ?? null });
    });
    child.once('error', reject);
    child.once('exit', (code, signal) => {
      if (reply?.error) reject(new Error(reply.error));
      else if (code !== 0 || !reply?.results) reject(new Error('Test worker exited with ' + (signal ?? code)));
      else resolve(reply);
    });
    const firstUnit = nextUnit(initialReserved, loadedFiles);
    const info = unitInfo?.(firstUnit) ?? { needsBrowser: false, initialPageOptions: null };
    send({
      type: 'init',
      unit: firstUnit, knownFiles, options, workerIndex,
      eagerBrowser: info.needsBrowser,
      initialPageOptions: info.initialPageOptions,
    });
    if (info.needsBrowser && onAcquireBrowser) pushSharedBrowser();
  });
}

function workerThread(nextUnit, knownFiles, options, workerIndex, shutdown, onAcquireBrowser, unitInfo, initialReserved = 0) {
  const loadedFiles = new Set();
  const firstUnit = nextUnit(initialReserved, loadedFiles);
  const info = unitInfo?.(firstUnit) ?? { needsBrowser: false, initialPageOptions: null };
  // Match child_process.fork() JSON IPC behavior: drop non-serializable extra option fields cleanly
  let safeOptions;
  try { safeOptions = JSON.parse(JSON.stringify(options)); }
  catch { safeOptions = options; }
  return new Promise((resolve, reject) => {
    let exited = false;
    const thread = new Worker(new URL('./runner.js', import.meta.url), {
      workerData: {
        bloodwrightWorker: true,
        unit: firstUnit,
        knownFiles,
        options: safeOptions,
        workerIndex,
        eagerBrowser: info.needsBrowser,
        initialPageOptions: info.initialPageOptions,
      },
      execArgv: [],
    });
    const threadExited = new Promise(done => {
      thread.once('exit', () => { exited = true; done(); });
    });
    shutdown.cleanups.push(async signal => {
      if (exited) return;
      try { thread.postMessage({ type: 'shutdown', signal }); } catch {}
      const ctrl = new AbortController();
      const timer = setTimeout(() => ctrl.abort(), 2500);
      timer.unref?.();
      const done = await Promise.race([
        threadExited.then(() => true),
        new Promise(r => ctrl.signal.addEventListener('abort', () => r(false), { once: true })),
      ]);
      clearTimeout(timer);
      if (done) return;
      await thread.terminate();
    });
    let reply;
    let threadError;
    let hasThreadError = false;
    let browserPushed = false;
    function pushSharedBrowser() {
      if (browserPushed || !onAcquireBrowser) return;
      browserPushed = true;
      Promise.resolve().then(() => onAcquireBrowser()).then(
        result => {
          if (exited) return;
          try {
            if (result?.fallback) thread.postMessage({ type: 'browserFallback' });
            else thread.postMessage({ type: 'browserReady', endpoint: result.endpoint, pid: result.pid });
          } catch {}
        },
        error => {
          if (exited) return;
          try { thread.postMessage({ type: 'browserError', error: closeErrorText(error) }); } catch {}
        },
      );
    }
    thread.on('message', message => {
      if (message?.type === 'acquireBrowser' && onAcquireBrowser) {
        pushSharedBrowser();
        return;
      }
      if (message?.type !== 'ready') reply = message;
      else if (!shutdown.signal.aborted && !exited) {
        try { thread.postMessage({ type: 'unit', unit: nextUnit(0, loadedFiles) ?? null }); } catch {}
      }
    });
    thread.once('error', error => {
      hasThreadError = true;
      threadError = error;
      console.error(errorText(error));
    });
    thread.once('exit', code => {
      if (hasThreadError) {
        reject(threadError instanceof Error ? threadError : new Error(String(threadError)));
      } else if (reply?.error) reject(new Error(reply.error));
      else if (code !== 0 || !reply?.results) reject(new Error('Test worker exited with ' + code));
      else resolve(reply);
    });
    if (info.needsBrowser && onAcquireBrowser) pushSharedBrowser();
  });
}

function nextWorkerUnit(signal) {
  signal?.throwIfAborted();
  const ipc = activeWorkerIpc;
  return new Promise((resolve, reject) => {
    function cleanup() {
      ipc.offMessage(onMessage);
      ipc.offDisconnect(onDisconnect);
      signal?.removeEventListener('abort', onAbort);
    }
    function onAbort() {
      cleanup();
      reject(signal.reason);
    }
    function onDisconnect() {
      cleanup();
      reject(new Error('Parent IPC channel disconnected while waiting for next test unit'));
    }
    function onMessage(message) {
      if (message?.type !== 'unit') return;
      cleanup();
      resolve(message.unit);
    }
    ipc.onMessage(onMessage);
    ipc.onceDisconnect(onDisconnect);
    signal?.addEventListener('abort', onAbort, { once: true });
    ipc.send({ type: 'ready' }, error => {
      if (error) {
        cleanup();
        reject(error);
      }
    });
  });
}

async function* workerUnits(unit, knownFiles, { signal }) {
  const roots = createSpecRoots(knownFiles);
  const loaded = new Map();
  while (unit) {
    const { file, ids } = unit;
    let byId = loaded.get(file);
    if (!byId) {
      const cases = await collectSpecs([file], roots);
      byId = new Map(cases.map(entry => [entry.id, entry]));
      loaded.set(file, byId);
    }
    const selected = ids.map(id => byId.get(id));
    if (selected.some(entry => !entry || entry.skipped)) throw new Error('Worker and parent discovered different tests');
    selected.hasMore = Boolean(unit.hasMore);
    selected.moreRemaining = Number(unit.moreRemaining ?? (unit.hasMore ? 1 : 0));
    yield selected;
    signal.throwIfAborted();
    unit = await nextWorkerUnit(signal);
  }
}

function workerMain() {
  activeWorkerIpc = createProcessIpc();
  activeWorkerIpc.onMessage(handleSharedBrowserPush);
  const onInit = async message => {
    if (message?.type !== 'init') return;
    process.off('message', onInit);
    const { unit, knownFiles, options, workerIndex, eagerBrowser, initialPageOptions } = message;
    await withSignalCleanup(async shutdown => {
      let reply;
      try {
        reply = await execute(workerUnits(unit, knownFiles, shutdown), options, workerIndex, shutdown, Boolean(eagerBrowser), initialPageOptions ?? null);
      } catch (error) { reply = { error: errorText(error) }; }
      if (shutdown.signal.aborted || !process.connected) return;
      await new Promise(resolve => process.send(reply, () => {
        if (process.connected) process.disconnect();
        resolve();
      }));
    }, true);
  };
  process.on('message', onInit);
}

async function threadWorkerMain() {
  activeWorkerIpc = createThreadIpc(parentPort);
  activeWorkerIpc.onMessage(handleSharedBrowserPush);
  const { unit, knownFiles, options, workerIndex, eagerBrowser, initialPageOptions } = workerData;
  const controller = new AbortController();
  const cleanups = [];
  let stopping;
  const onShutdown = message => {
    if (message?.type !== 'shutdown' || stopping) return;
    controller.abort();
    stopping = (async () => {
      const results = await Promise.allSettled(cleanups.map(async cleanup => cleanup(message.signal)));
      for (const result of results) {
        if (result.status === 'rejected') console.error('Shutdown failed: ' + closeErrorText(result.reason));
      }
      parentPort.close();
      process.exit(message.signal === 'SIGINT' ? 130 : 143);
    })();
  };
  parentPort.on('message', onShutdown);
  let reply;
  try {
    reply = await execute(
      workerUnits(unit, knownFiles, { signal: controller.signal }),
      options, workerIndex, { signal: controller.signal, cleanups },
      Boolean(eagerBrowser), initialPageOptions ?? null,
    );
  } catch (error) {
    reply = { error: errorText(error) };
  } finally {
    await stopping;
    parentPort.off('message', onShutdown);
    activeWorkerIpc.offMessage(handleSharedBrowserPush);
  }
  if (!controller.signal.aborted && activeWorkerIpc.isConnected()) {
    parentPort.postMessage(reply);
    parentPort.close();
  }
}

function workUnits(active) {
  const byFile = new Map();
  for (const entry of active) {
    let entries = byFile.get(entry.file);
    if (!entries) byFile.set(entry.file, entries = []);
    entries.push(entry);
  }
  return [...byFile.values()].flatMap(entries => entries[0].groups[0].wholeFile
    ? [{ file: entries[0].file, ids: entries.map(entry => entry.id) }]
    : entries.map(({ file, id }) => ({ file, ids: [id] })))
    .sort((a, b) => b.ids.length - a.ids.length);
}

function titleFilter(grep) {
  if (grep === undefined) return () => true;
  const literal = typeof grep === 'string' && /^\/(.*)\/([a-z]*)$/.exec(grep);
  const pattern = literal ? new RegExp(literal[1], literal[2])
    : typeof grep === 'string' ? new RegExp(grep, 'i') : new RegExp(grep);
  return entry => {
    pattern.lastIndex = 0;
    return pattern.test(entry.titlePath.join(' '));
  };
}

async function* inProcessUnits(firstUnit, takeUnit, byId, shutdown) {
  let unit = firstUnit;
  while (unit) {
    const selected = unit.ids.map(id => byId.get(id));
    selected.hasMore = Boolean(unit.hasMore);
    selected.moreRemaining = Number(unit.moreRemaining ?? (unit.hasMore ? 1 : 0));
    yield selected;
    shutdown.signal.throwIfAborted();
    unit = takeUnit(0);
  }
}

export async function createWarmSlot(client, options = {}) {
  const { browserContextId } = await client.send('Target.createBrowserContext', { disposeOnDetach: true });
  const pageOptions = {
    timeout: options.timeout ?? 30_000,
    viewport: options.viewport,
    colorScheme: options.colorScheme,
    reducedMotion: options.reducedMotion,
    baseURL: options.baseURL,
  };
  try {
    const page = await Page.create(
      client, browserContextId, {
        timeout: pageOptions.timeout,
        sharedBrowser: true,
        engine: options.engine,
        executablePath: options.executablePath,
        viewport: pageOptions.viewport,
        colorScheme: pageOptions.colorScheme,
        reducedMotion: pageOptions.reducedMotion,
      }, () => runtime.getStore(),
    );
    await Promise.all([page.prewarmMotionTracker(), page.prewarmRenderer()]);
    return { client, browserContextId, page, pageOptions };
  } catch (error) {
    await client.send('Target.disposeBrowserContext', { browserContextId }).catch(() => {});
    throw error;
  }
}

export async function disposeWarmSlot(slot) {
  if (!slot) return;
  try { slot.page?.dispose(); } catch {}
  try {
    await slot.client.send('Target.disposeBrowserContext', { browserContextId: slot.browserContextId });
  } catch {}
}

export async function runTests(paths = [], { workers = 1, timeout, grep, durations = false, ...options } = {}) {
  return withSignalCleanup(shutdown => run(paths, workers, timeout, titleFilter(grep), durations, options, shutdown));
}

export async function runTestsInDaemon(paths = [], { workers = 1, timeout, grep, durations = false, ...options } = {}, daemonCtx = {}) {
  const controller = new AbortController();
  const cleanups = [];
  const onParentAbort = () => controller.abort(daemonCtx.signal?.reason);
  if (daemonCtx.signal) {
    if (daemonCtx.signal.aborted) controller.abort(daemonCtx.signal.reason);
    else daemonCtx.signal.addEventListener('abort', onParentAbort, { once: true });
  }
  const shutdown = { signal: controller.signal, cleanups };
  try {
    return await run(paths, workers, timeout, titleFilter(grep), durations, options, shutdown, {
      reuseProcess: true,
      cacheBust: String(++daemonRunCounter),
      cwd: daemonCtx.cwd ?? process.cwd(),
      sharedRuntime: daemonCtx.sharedRuntime ?? null,
    });
  } finally {
    daemonCtx.signal?.removeEventListener('abort', onParentAbort);
    if (cleanups.length) {
      await Promise.allSettled(cleanups.splice(0).map(fn => fn()));
    }
  }
}

async function run(paths, workers, timeout, matchesTitle, durations, options, shutdown, internal = {}) {
  if (!Number.isSafeInteger(workers) || workers < 1) throw new Error('Workers must be a positive integer');
  const cwd = internal.cwd ?? process.cwd();
  const files = await specFiles(paths, cwd);
  const cases = (await collect(files, {
    reuseProcess: Boolean(internal.reuseProcess),
    cacheBust: internal.cacheBust ?? '',
    cwd,
  })).filter(matchesTitle);
  if (!cases.length) throw new Error('No tests found');
  const focused = cases.some(entry => entry.focused && !entry.skipped);
  const active = cases.filter(entry => !entry.skipped && (!focused || entry.focused));
  const {
    shareBrowser: wantShareBrowser = false,
    isolateBrowsers = false,
    threads = false,
    inProcess = false,
    ...launchOptions
  } = options;
  const execution = { ...launchOptions, timeout: operationTimeout(timeout) };
  const daemonRuntime = internal.sharedRuntime ?? null;
  let reports = [];
  let sharedCloseError;
  if (active.length && workers === 1) {
    const first = active[0];
    const suiteNeedsBrowser = active.some(entryNeedsBrowser);
    let initialPageOptions = null;
    if (suiteNeedsBrowser && first && execution.headless !== false && entryNeedsBrowser(first)
        && !first.fixtures.has('browser') && !first.fixtures.has('context')) {
      initialPageOptions = Object.assign({ timeout: execution.timeout }, ...first.groups.map(group => group.options));
    }
    const canShare = !isolateBrowsers && !execution.cdpUrl && execution.transport !== 'pipe';
    const useDaemon = Boolean(daemonRuntime?.getClient) && inProcess && canShare;
    const singleExec = useDaemon ? { ...execution, sharedBrowser: true } : execution;
    reports = [await execute([active], singleExec, 0, shutdown, suiteNeedsBrowser, initialPageOptions, useDaemon ? daemonRuntime : null)];
  } else if (active.length) {
    const units = workUnits(active);
    const workerCount = Math.min(workers, units.length);
    const canShare = !isolateBrowsers && !execution.cdpUrl && execution.transport !== 'pipe';
    const useDaemon = Boolean(daemonRuntime?.getClient) && inProcess && canShare;
    const shareBrowser = !useDaemon && (wantShareBrowser || inProcess) && canShare && workerCount > 1;
    let sharedBrowserPromise;
    let sharedClientPromise;
    let sharedClosePromise;
    const closeSharedBrowser = () => (sharedClosePromise ??= (async () => {
      const client = await sharedClientPromise?.catch(() => undefined);
      if (client) await client.close().catch(() => {});
      const launched = await sharedBrowserPromise?.catch(() => undefined);
      if (launched && !launched.fallback) await launched.close();
    })());
    if (shareBrowser) shutdown.cleanups.push(closeSharedBrowser);
    const acquireShared = shareBrowser ? () => (sharedBrowserPromise ??= (async () => {
      const discovered = await discoverBrowser(execution);
      const isBlood = discovered.engine === 'blood';
      const extraArgs = isBlood ? [...(execution.args ?? []), '--no-startup-window'] : execution.args;
      const extraEnv = isBlood && process.platform === 'linux'
        ? { BLOOD_BROWSER_PAGE_FORK: '1', ...(execution.env ?? {}) }
        : execution.env;
      return launchBrowser(
        { ...execution, executablePath: discovered.executablePath, engine: discovered.engine,
          args: extraArgs, env: extraEnv,
          timeout: execution.timeout && Math.max(execution.timeout, 30_000) },
        shutdown.signal,
      );
    })()) : undefined;
    const acquireSharedClient = (inProcess && shareBrowser) ? () => (sharedClientPromise ??= (async () => {
      const launched = await acquireShared();
      if (!launched || launched.fallback) return null;
      const launchTimeout = execution.timeout && Math.max(execution.timeout, 30_000);
      return launchDirect({ cdpUrl: launched.endpoint, sharedPid: launched.pid, timeout: launchTimeout }, shutdown.signal);
    })()) : undefined;
    const byId = new Map(active.map(entry => [entry.id, entry]));
    const unitInfo = unit => {
      if (!unit) return { needsBrowser: false, initialPageOptions: null };
      const entries = unit.ids.map(id => byId.get(id)).filter(Boolean);
      const needsBrowser = entries.some(entryNeedsBrowser);
      const first = entries[0];
      let initialPageOptions = null;
      if (needsBrowser && first && execution.headless !== false && entryNeedsBrowser(first)
          && !first.fixtures.has('browser') && !first.fixtures.has('context')) {
        initialPageOptions = Object.assign({ timeout: execution.timeout }, ...first.groups.map(group => group.options));
      }
      return { needsBrowser, initialPageOptions };
    };
    const suiteNeedsBrowser = active.some(entryNeedsBrowser);
    if (shareBrowser && suiteNeedsBrowser) {
      if (acquireSharedClient) void acquireSharedClient().catch(() => {});
      else void acquireShared().catch(() => {});
    }
    const workerExec = (shareBrowser || useDaemon) ? { ...execution, sharedBrowser: true } : execution;
    const pendingUnits = [...units];
    const claimedFiles = new Set();
    const takeUnit = (reserved = 0, loadedFiles = null) => {
      if (!pendingUnits.length) return undefined;
      let idx = -1;
      if (loadedFiles && loadedFiles.size) {
        idx = pendingUnits.findIndex(u => loadedFiles.has(u.file));
      }
      if (idx === -1) {
        idx = pendingUnits.findIndex(u => !claimedFiles.has(u.file));
      }
      if (idx === -1) idx = 0;
      const [unit] = pendingUnits.splice(idx, 1);
      claimedFiles.add(unit.file);
      loadedFiles?.add(unit.file);
      const moreRemaining = Math.max(0, pendingUnits.length - reserved);
      return { ...unit, hasMore: moreRemaining > 0, moreRemaining };
    };
    try {
      if (inProcess) {
        const slotRuntime = useDaemon ? daemonRuntime : (acquireSharedClient ? { getClient: acquireSharedClient } : null);
        const batches = await Promise.allSettled(Array.from({ length: workerCount }, (_, index) => {
          const firstUnit = takeUnit(workerCount - 1 - index);
          const info = unitInfo(firstUnit);
          return execute(
            inProcessUnits(firstUnit, takeUnit, byId, shutdown),
            workerExec, index, shutdown, info.needsBrowser, info.initialPageOptions, slotRuntime,
          );
        }));
        const error = batches.find(batch => batch.status === 'rejected');
        if (error) throw error.reason;
        reports = batches.map(batch => batch.value);
      } else {
        const spawnWorker = threads ? workerThread : worker;
        const batches = await Promise.allSettled(Array.from({ length: workerCount },
          (_, index) => spawnWorker(takeUnit, files, workerExec, index, shutdown, acquireShared, unitInfo, workerCount - 1 - index)));
        const error = batches.find(batch => batch.status === 'rejected');
        if (error) throw error.reason;
        reports = batches.map(batch => batch.value);
      }
    } finally {
      if (shareBrowser) {
        try { await closeSharedBrowser(); }
        catch (error) { sharedCloseError = closeErrorText(error); }
        const idx = shutdown.cleanups.indexOf(closeSharedBrowser);
        if (idx !== -1) shutdown.cleanups.splice(idx, 1);
      }
    }
  }
  shutdown.signal.throwIfAborted();
  const results = reports.flatMap(report => report.results);
  for (const { name, status, duration, error } of results) {
    const line = { passed: 'PASS ', failed: 'FAIL ', skipped: 'SKIP ' }[status] + name
      + (durations ? ' (' + duration + ' ms)' : '');
    if (status === 'failed') console.error(line + '\n' + error);
    else if (durations) console.log(line);
  }
  const passed = results.filter(result => result.status === 'passed').length;
  const failed = results.filter(result => result.status === 'failed').length;
  const skipped = cases.length - passed - failed;
  console.log(passed + ' passed, ' + failed + ' failed, ' + skipped + ' skipped');
  const closeErrors = reports.filter(report => report.closeError !== undefined)
    .map(report => report.closeError.replace(/\s*\n\s*/g, ' '));
  if (sharedCloseError !== undefined) closeErrors.push(sharedCloseError.replace(/\s*\n\s*/g, ' '));
  if (closeErrors.length) throw new Error('Browser teardown failed: ' + closeErrors.join('; '));
  return { passed, failed, skipped };
}

const threadWorkerGuard = Symbol.for('bloodwright.threadWorkerStarted');
if (!isMainThread && workerData?.bloodwrightWorker === true && !globalThis[threadWorkerGuard]) {
  globalThis[threadWorkerGuard] = true;
  void threadWorkerMain();
} else if (process.send && process.argv[2] === workerFlag && process.argv[1] === fileURLToPath(import.meta.url)) {
  workerMain();
}
