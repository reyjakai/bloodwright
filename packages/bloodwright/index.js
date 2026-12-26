import { chromium as playwrightChromium } from 'playwright';
import { launchBrowser } from './launcher.js';

export * from 'playwright';
export { CDPClient, connectDirect, launchDirect } from './direct.js';

const supportedOptions = new Set([
  'engine', 'executablePath', 'cdpUrl', 'headless', 'args', 'lowMemory',
  'env', 'timeout', 'slowMo', 'headers',
]);

async function launch(options = {}) {
  for (const key of Object.keys(options)) {
    if (!supportedOptions.has(key)) throw new TypeError('Unsupported Bloodwright launch option: ' + key);
  }
  const { cdpUrl, timeout, slowMo, headers } = options;
  const connectOptions = { timeout, slowMo, headers };
  if (cdpUrl !== undefined) return playwrightChromium.connectOverCDP(cdpUrl, connectOptions);
  const local = await launchBrowser(options);
  try {
    const browser = await playwrightChromium.connectOverCDP(local.endpoint, connectOptions);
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

export const chromium = new Proxy(playwrightChromium, {
  get(target, property) {
    if (property === 'launch') return launch;
    const value = Reflect.get(target, property, target);
    return typeof value === 'function' ? value.bind(target) : value;
  },
});
