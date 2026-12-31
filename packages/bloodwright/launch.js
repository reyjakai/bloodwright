import { mkdir, mkdtemp, rm } from 'node:fs/promises';
import { join, resolve } from 'node:path';
import { browserEnvironment, discoverBrowser, launchArgs, launchBrowser, operationTimeout, opensPage, resolveAutoCdpUrl } from './launcher.js';

const supportedOptions = new Set([
  'engine', 'executablePath', 'channel', 'cdpUrl', 'headless', 'args', 'ignoreDefaultArgs', 'chromiumSandbox',
  'lowMemory', 'autoplay', 'muteAudio', 'env', 'timeout', 'slowMo', 'headers', 'proxy', 'downloadsPath',
]);

// Chromium only takes proxy credentials per context, never from the command line.
// Playwright Test creates reused contexts through `_newContextForReuse` instead of `newContext`.
function defaultContextProxy(browser, proxy, useProxy) {
  for (const method of ['newContext', '_newContextForReuse']) {
    const create = browser[method].bind(browser);
    browser[method] = (options = {}) => create({ ...options, proxy: options.proxy ?? useProxy() ?? proxy });
  }
}

// CDP attachment exposes the browser's default context, which Playwright's own launch does not.
function hideDefaultContext(browser) {
  const [defaultContext] = browser.contexts();
  const contexts = browser.contexts.bind(browser);
  browser.contexts = () => contexts().filter(context => context !== defaultContext);
}

// Flags Playwright's own launch sets: the pipe transport, profile, headless mode, and startup window.
const pipeManaged = /^--(?:remote-debugging-(?:address|port)|user-data-dir|headless|no-startup-window)(?:=|$)/;

// Playwright's own launch talks CDP over a pipe. Attaching over a WebSocket made Chromium page loads with
// hundreds of ES modules ~1.5x slower, so local Chromium launches go through it with Bloodwright's flags.
function pipeOptions(executablePath, options) {
  const { headless = true, chromiumSandbox, ignoreDefaultArgs, muteAudio = false, lowMemory = true } = options;
  const args = launchArgs('chromium', '', { ...options, chromiumSandbox: true, proxy: undefined })
    .filter(flag => !pipeManaged.test(flag));
  return {
    executablePath,
    headless,
    args,
    // Playwright mutes headless audio and disables the back/forward cache, which Bloodwright leaves to
    // `muteAudio` and `lowMemory`.
    ignoreDefaultArgs: [
      ...(Array.isArray(ignoreDefaultArgs) ? ignoreDefaultArgs : []),
      ...(muteAudio ? [] : ['--mute-audio']),
      ...(lowMemory ? [] : ['--disable-back-forward-cache']),
    ],
    chromiumSandbox: chromiumSandbox !== false,
    env: browserEnvironment(options.env),
    timeout: operationTimeout(options.timeout),
    slowMo: options.slowMo,
    proxy: options.proxy,
    downloadsPath: options.downloadsPath,
  };
}

export async function launchTrackedChromium(browserType, executablePath, options, profileDir) {
  const directory = await mkdtemp(join(profileDir, 'chromium-' + process.pid + '-'));
  const remove = () => rm(directory, { recursive: true, force: true, maxRetries: 3 });
  try {
    const artifactsDir = join(directory, 'artifacts');
    await mkdir(artifactsDir, { mode: 0o700 });
    const context = await browserType.launchPersistentContext(join(directory, 'profile'), {
      ...pipeOptions(executablePath, options), artifactsDir,
    });
    return { context, remove };
  } catch (error) {
    await remove();
    throw error;
  }
}

export async function launch(browserType, options = {}, { useProxy = () => undefined } = {}) {
  for (const key of Object.keys(options)) {
    if (!supportedOptions.has(key)) throw new TypeError('Unsupported Bloodwright launch option: ' + key);
  }
  const { cdpUrl, timeout, slowMo, headers, proxy, downloadsPath } = options;
  const connectOptions = { timeout, slowMo, headers };
  if (downloadsPath !== undefined) {
    // connectOverCDP has no downloadsPath option; downloads are written to its artifacts directory.
    connectOptions.artifactsDir = resolve(downloadsPath);
    await mkdir(connectOptions.artifactsDir, { recursive: true });
  }
  const connect = async (endpoint) => {
    const browser = await browserType.connectOverCDP(endpoint, connectOptions);
    if (proxy) defaultContextProxy(browser, proxy, useProxy);
    return browser;
  };
  if (cdpUrl !== undefined) {
    return connect(cdpUrl === 'auto' ? await resolveAutoCdpUrl() : cdpUrl);
  }
  const { executablePath, engine } = await discoverBrowser(options);
  const { args, ignoreDefaultArgs } = options;
  // A startup page needs the browser's default context, which only CDP attachment exposes.
  const startupPage = opensPage(args) || ignoreDefaultArgs === true
    || (Array.isArray(ignoreDefaultArgs) && ignoreDefaultArgs.includes('--no-startup-window'));
  if (engine === 'chromium' && !startupPage) return browserType.launch(pipeOptions(executablePath, options));
  const local = await launchBrowser({ ...options, executablePath, engine });
  try {
    const browser = await connect(local.endpoint);
    // A startup page lives in the default context, so it has to stay reachable.
    if (!local.startupPage) hideDefaultContext(browser);
    browser.once('disconnected', () => { void local.close().catch(() => {}); });
    const close = browser.close.bind(browser);
    browser.close = async (...args) => {
      try {
        await close(...args);
      } finally {
        await local.close();
      }
    };
    return browser;
  } catch (error) {
    await local.close();
    throw error;
  }
}

export function withBloodwright(browserType) {
  return new Proxy(browserType, {
    get(target, property) {
      if (property === 'launch') return (options) => launch(target, options);
      const value = Reflect.get(target, property, target);
      return typeof value === 'function' ? value.bind(target) : value;
    },
  });
}
