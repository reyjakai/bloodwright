import { AsyncLocalStorage, createHook } from 'node:async_hooks';
import { fork } from 'node:child_process';
import { once } from 'node:events';
import { readdir, realpath, stat } from 'node:fs/promises';
import { register } from 'node:module';
import { join, relative, resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { MessageChannel } from 'node:worker_threads';
import { launchDirect } from './direct.js';
import { operationTimeout } from './launcher.js';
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
class Skip extends Error {}
let current;
let collected = false;

function activeSuite() {
  if (!current) throw new Error('Register tests and hooks while loading a spec with bloodwright test');
  return current;
}

function suite(title, mode) {
  return { title, mode, options: {}, hooks: Object.fromEntries(hookNames.map(name => [name, []])), entries: [] };
}

function define(title, body, mode) {
  if (typeof title !== 'string' || typeof body !== 'function') throw new TypeError('Expected a test title and callback');
  activeSuite().entries.push({ title, body, mode });
}

function describe(title, body, mode) {
  if (typeof title !== 'string' || typeof body !== 'function') throw new TypeError('Expected a suite title and callback');
  const parent = activeSuite();
  const child = suite(title, mode);
  parent.entries.push(child);
  current = child;
  try {
    if (body()?.then) throw new Error('test.describe callbacks must be synchronous');
  } finally { current = parent; }
}

export function test(title, body) { define(title, body); }
test.only = (title, body) => define(title, body, 'only');
test.skip = (title, body) => {
  if (typeof title === 'string' && typeof body === 'function') return define(title, body, 'skip');
  if (!runtime.getStore()) throw new Error('Conditional test.skip is only supported inside a test or hook');
  if (title === undefined || title === true) throw new Skip(typeof body === 'string' ? body : '');
  if (title !== false) throw new TypeError('Expected a boolean skip condition');
};
test.describe = (title, body) => describe(title, body);
test.describe.skip = (title, body) => describe(title, body, 'skip');
test.describe.only = (title, body) => describe(title, body, 'only');
test.use = options => {
  const { viewport, baseURL } = options;
  for (const key of Object.keys(options)) {
    if (key !== 'viewport' && key !== 'baseURL') throw new Error('Unsupported lightweight runner fixture option: ' + key);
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
    activeSuite().hooks[hook].push(callback);
  };
}
export default test;

const specPattern = /(?:^|[.-])(?:spec|test)\.(?:[cm]?js|m?ts)$/;
async function specFiles(paths) {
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
  for (const path of paths.length ? paths : ['.']) await visit(resolve(path), true);
  return [...files];
}

let loaderPort;
async function setLoaderActive(active) {
  if (!loaderPort) {
    const { port1, port2 } = new MessageChannel();
    register('./runner-loader.js', import.meta.url, { data: { port: port2 }, transferList: [port2] });
    loaderPort = port1;
  }
  const ack = once(loaderPort, 'message');
  loaderPort.ref();
  try {
    loaderPort.postMessage(active);
    await ack;
  } finally { loaderPort.unref(); }
}

async function collect(files) {
  if (collected) throw new Error('The lightweight runner supports one run per process; start a new process to run again');
  collected = true;
  try {
    await setLoaderActive(true);
    return await importSpecs(files);
  } finally {
    if (loaderPort) await setLoaderActive(false);
  }
}

async function importSpecs(files) {
  const cases = [];
  const ids = new Set();
  for (const file of files) {
    const root = suite(relative(process.cwd(), file));
    current = root;
    try {
      await import(pathToFileURL(file).href);
    } finally { current = undefined; }
    function walk(group, parents, skipped, focused) {
      const groups = [...parents, group];
      skipped ||= group.mode === 'skip';
      focused ||= group.mode === 'only';
      for (const entry of group.entries) {
        if (entry.entries) walk(entry, groups, skipped, focused);
        else {
          const titles = [...groups.slice(1).map(group => group.title), entry.title];
          const id = JSON.stringify([file, ...titles]);
          const name = [root.title, ...titles].join(' › ');
          if (ids.has(id)) throw new Error('Duplicate test title: ' + name);
          ids.add(id);
          cases.push({
            ...entry, groups, id, skipped: skipped || entry.mode === 'skip',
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
  const scope = { signal: controller.signal, timers: timeout ? new Set() : undefined, timedOut: false };
  const timer = timeout ? setTimeout(() => {
    scope.timedOut = true;
    controller.abort(new Error('Timed out after ' + timeout + ' ms: ' + title));
    for (const pending of scope.timers) clearTimeout(pending);
  }, timeout) : undefined;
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

async function execute(cases, options) {
  const results = [];
  if (!cases.length) return results;
  const { timeout, ...launchOptions } = options;
  // Short test timeouts must not cut off browser startup; long or disabled (0) ones still apply to CDP commands.
  const client = await launchDirect({ ...launchOptions, timeout: timeout && Math.max(timeout, 30_000) });
  const remaining = new Map();
  const started = new Map();
  for (const { groups } of cases) for (const group of groups) remaining.set(group, (remaining.get(group) ?? 0) + 1);
  async function hooks(group, name, fixtures) {
    for (const hook of group.hooks[name]) await hook(fixtures);
  }
  async function run({ groups, body, name }) {
    for (const group of groups) {
      if (!started.has(group)) {
        started.set(group, null);
        try { await withTimeout(() => hooks(group, 'beforeAll', {}), timeout, group.title + ' beforeAll'); }
        catch (error) { started.set(group, { error }); }
      }
      if (started.get(group)) throw started.get(group).error;
    }
    const { browserContextId } = await client.send('Target.createBrowserContext', { disposeOnDetach: true });
    let page;
    try {
      const pageOptions = Object.assign({ timeout }, ...groups.map(group => group.options));
      page = await Page.create(client, browserContextId, pageOptions, () => runtime.getStore()?.signal);
      const fixtures = { page };
      const entered = [];
      const errors = [];
      try {
        await withTimeout(async signal => {
          for (const group of groups) {
            entered.push(group);
            await hooks(group, 'beforeEach', fixtures);
            signal.throwIfAborted();
          }
          await body(fixtures);
        }, timeout, name);
      } catch (error) {
        errors.push(error);
      } finally {
        for (const group of entered.reverse()) {
          for (const hook of group.hooks.afterEach) {
            try {
              await withTimeout(() => hook(fixtures), timeout, group.title + ' afterEach');
            } catch (error) { errors.push(error); }
          }
        }
      }
      const failed = errors.filter(error => !(error instanceof Skip));
      if (failed.length > 1) throw new Error(failed.map(errorText).join('\n'));
      if (failed.length) throw failed[0];
      if (errors.length) throw errors[0];
    } finally {
      page?.dispose();
      await client.send('Target.disposeBrowserContext', { browserContextId });
    }
  }
  timerHook.enable();
  try {
    for (const entry of cases) {
      let result;
      try { await run(entry); result = { name: entry.name, status: 'passed' }; }
      catch (error) { result = failure(entry.name, error); }
      for (const group of [...entry.groups].reverse()) {
        const count = remaining.get(group) - 1;
        remaining.set(group, count);
        if (count === 0 && started.has(group)) {
          for (const hook of group.hooks.afterAll) {
            try { await withTimeout(() => hook({}), timeout, group.title + ' afterAll'); }
            catch (error) {
              if (result.status === 'failed') result.error += '\n' + errorText(error);
              else result = failure(entry.name, error);
            }
          }
        }
      }
      results.push(result);
    }
  } finally {
    timerHook.disable();
    await client.close();
  }
  return results;
}

const workerFlag = '--bloodwright-test-worker';
function worker(files, ids, options) {
  return new Promise((resolve, reject) => {
    const child = fork(fileURLToPath(import.meta.url), [workerFlag], { execArgv: [] });
    let reply;
    child.once('message', message => { reply = message; });
    child.once('error', reject);
    child.once('exit', (code, signal) => {
      if (reply?.error) reject(new Error(reply.error));
      else if (code !== 0 || !reply?.results) reject(new Error('Test worker exited with ' + (signal ?? code)));
      else resolve(reply.results);
    });
    child.send({ files, ids, options }, (error) => {
      if (error) {
        child.kill();
        reject(error);
      }
    });
  });
}

function workerMain() {
  process.once('message', async ({ files, ids, options }) => {
    let reply;
    try {
      const cases = await collect(files);
      const byId = new Map(cases.map(entry => [entry.id, entry]));
      const selected = ids.map(id => byId.get(id));
      if (selected.some(entry => !entry || entry.skipped)) throw new Error('Worker and parent discovered different tests');
      reply = { results: await execute(selected, options) };
    } catch (error) { reply = { error: errorText(error) }; }
    process.send(reply, () => process.disconnect());
  });
}

export async function runTests(paths = [], { workers = 1, timeout, ...options } = {}) {
  if (!Number.isSafeInteger(workers) || workers < 1) throw new Error('Workers must be a positive integer');
  const files = await specFiles(paths);
  const cases = await collect(files);
  if (!cases.length) throw new Error('No tests found');
  const focused = cases.some(entry => entry.focused && !entry.skipped);
  const active = cases.filter(entry => !entry.skipped && (!focused || entry.focused));
  const execution = { ...options, timeout: operationTimeout(timeout) };
  let results = [];
  if (workers === 1) results = await execute(active, execution);
  else if (active.length) {
    const slices = Array.from({ length: Math.min(workers, active.length) }, () => []);
    active.forEach((entry, index) => slices[index % slices.length].push(entry.id));
    const batches = await Promise.allSettled(slices.map(ids => worker(files, ids, execution)));
    const error = batches.find(batch => batch.status === 'rejected');
    if (error) throw error.reason;
    results = batches.flatMap(batch => batch.value);
  }
  for (const result of results) {
    if (result.status === 'failed') console.error('FAIL ' + result.name + '\n' + result.error);
  }
  const passed = results.filter(result => result.status === 'passed').length;
  const failed = results.filter(result => result.status === 'failed').length;
  const skipped = cases.length - passed - failed;
  console.log(passed + ' passed, ' + failed + ' failed, ' + skipped + ' skipped');
  return { passed, failed, skipped };
}

if (process.send && process.argv[2] === workerFlag && process.argv[1] === fileURLToPath(import.meta.url)) workerMain();
