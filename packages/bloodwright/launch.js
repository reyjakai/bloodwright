import { mkdir } from 'node:fs/promises';
import { resolve } from 'node:path';
import { launchBrowser } from './launcher.js';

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
  if (cdpUrl !== undefined) return connect(cdpUrl);
  const local = await launchBrowser(options);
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
