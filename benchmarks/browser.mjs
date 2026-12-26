import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { launchDirect } from '../packages/bloodwright/direct.js';

/** @typedef {import('./workloads.mjs').Page} Page */
/** @typedef {import('../packages/bloodwright/direct.js').CDPClient} CDPClient */
/** @typedef {'stock' | 'adapter' | 'direct'} Driver */
/** @typedef {'chromium' | 'blood'} Engine */
/** @typedef {{ driver: Driver, engine: Engine, executablePath: string }} Configuration */
/** @typedef {{ page: Page, version: string, close: () => Promise<void> }} Session */

const timeout = 5_000;
const viewport = { width: 800, height: 600 };
const requireFromSdk = createRequire(new URL('../packages/bloodwright/package.json', import.meta.url));

/** @param {CDPClient} client @param {string} sessionId @returns {Page} */
function directPage(client, sessionId) {
  return {
    async navigate(url) {
      /** @type {(event: import('../packages/bloodwright/direct.js').CDPEvent) => void} */
      let listener = () => {};
      /** @type {NodeJS.Timeout | undefined} */
      let timer;
      try {
        const loaded = new Promise((resolve, reject) => {
          listener = event => {
            if (event.sessionId === sessionId && event.method === 'Page.loadEventFired') resolve(undefined);
          };
          client.on('event', listener);
          timer = setTimeout(() => reject(new Error(`Page load timed out: ${url}`)), timeout);
        });
        const [navigation] = await Promise.all([
          /** @type {Promise<{ errorText?: string }>} */ (client.send('Page.navigate', { url }, sessionId)),
          loaded,
        ]);
        assert(!navigation.errorText, navigation.errorText);
      } finally {
        clearTimeout(timer);
        client.off('event', listener);
      }
    },
    async evaluate(expression) {
      const { result, exceptionDetails } = await client.send('Runtime.evaluate', {
        expression, returnByValue: true, awaitPromise: true,
      }, sessionId);
      assert(!exceptionDetails, JSON.stringify(exceptionDetails));
      return /** @type {any} */ (result).value;
    },
    async click(x, y) {
      for (const type of ['mousePressed', 'mouseReleased']) {
        await client.send('Input.dispatchMouseEvent', { type, x, y, button: 'left', clickCount: 1 }, sessionId);
      }
    },
    async insertText(text) { await client.send('Input.insertText', { text }, sessionId); },
    async screenshot() {
      const { data } = await client.send('Page.captureScreenshot', { format: 'png' }, sessionId);
      assert.equal(typeof data, 'string');
      return Buffer.from(/** @type {string} */ (data), 'base64');
    },
    async accessibility() {
      /** @type {{ nodes: { name?: { value?: string } }[] }} */
      const { nodes } = await client.send('Accessibility.getFullAXTree', {}, sessionId);
      return nodes.map(node => node.name?.value ?? '');
    },
  };
}

/** @param {Configuration} configuration @returns {Promise<Session>} */
export async function openBrowser({ driver, engine, executablePath }) {
  const args = engine === 'chromium' ? ['--no-sandbox'] : [];
  const options = { engine, executablePath, args, timeout };
  if (driver === 'direct') {
    const client = await launchDirect(options);
    try {
      const { product } = await client.send('Browser.getVersion');
      const { browserContextId } = await client.send('Target.createBrowserContext');
      const { targetId } = await client.send('Target.createTarget', { url: 'about:blank', browserContextId });
      const { sessionId } = await client.send('Target.attachToTarget', { targetId, flatten: true });
      if (typeof product !== 'string' || typeof sessionId !== 'string') throw new Error('Invalid CDP startup response');
      await client.send('Page.enable', {}, sessionId);
      await client.send('Emulation.setDeviceMetricsOverride', {
        ...viewport, deviceScaleFactor: 1, mobile: false,
      }, sessionId);
      return { page: directPage(client, sessionId), version: product.split('/').at(-1) ?? product, close: () => client.close() };
    } catch (error) {
      await client.close();
      throw error;
    }
  }

  const browser = driver === 'stock'
    ? await (/** @type {typeof import('../packages/bloodwright/index.js')} */ (requireFromSdk('playwright'))).chromium.launch({
      executablePath, args, timeout,
    })
    : await (await import('../packages/bloodwright/index.js')).chromium.launch(options);
  try {
    const page = await browser.newPage({ viewport, deviceScaleFactor: 1 });
    page.setDefaultTimeout(timeout);
    return {
      version: browser.version(),
      close: () => browser.close(),
      page: {
        async navigate(url) { await page.goto(url); },
        evaluate: expression => page.evaluate(expression),
        click: (x, y) => page.mouse.click(x, y),
        insertText: text => page.keyboard.insertText(text),
        screenshot: () => page.screenshot({ type: 'png' }),
        async accessibility() { return (await page.locator('body').ariaSnapshot()).split('\n'); },
      },
    };
  } catch (error) {
    await browser.close();
    throw error;
  }
}
