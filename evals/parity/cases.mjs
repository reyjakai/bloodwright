import assert from 'node:assert/strict';

/** @typedef {import('../../packages/bloodwright/index.js').Browser} Browser */
/** @typedef {import('../../packages/bloodwright/index.js').Page} Page */
/** @typedef {{ browser: Browser, page: Page, origin: string }} Environment */
/** @typedef {{ name: string, run: (env: Environment) => Promise<void> }} ParityCase */
/** @typedef {{ name: string, cases: ParityCase[] }} Category */

/** @type {Category[]} */
export const categories = [
  {
    name: 'Core navigation & DOM',
    cases: [
      {
        name: 'goto, title, URL and content',
        async run({ page, origin }) {
          const url = origin + '/';
          assert.equal((await page.goto(url))?.status(), 200);
          assert.equal(await page.title(), 'Start');
          assert.equal(page.url(), url);
          assert.match(await page.content(), /<h1>Start<\/h1>/);
        },
      },
      {
        name: 'reload restores the original document',
        async run({ page, origin }) {
          await page.goto(origin + '/');
          await page.evaluate(() => { document.title = 'Changed'; });
          assert.equal(await page.title(), 'Changed');
          assert.equal((await page.reload())?.status(), 200);
          assert.equal(await page.title(), 'Start');
        },
      },
      {
        name: 'goBack and goForward traverse history',
        async run({ page, origin }) {
          await page.goto(origin + '/');
          await page.goto(origin + '/next');
          await page.goBack({ waitUntil: 'commit' });
          await page.getByRole('heading', { name: 'Start' }).waitFor();
          assert.equal(page.url(), origin + '/');
          assert.equal(await page.title(), 'Start');
          await page.goForward({ waitUntil: 'commit' });
          await page.getByRole('heading', { name: 'Next' }).waitFor();
          assert.equal(page.url(), origin + '/next');
          assert.equal(await page.title(), 'Next');
        },
      },
      {
        name: 'setContent replaces the document',
        async run({ page }) {
          await page.setContent('<title>Inline</title><main>New document</main>');
          assert.equal(await page.title(), 'Inline');
          assert.match(await page.content(), /<main>New document<\/main>/);
        },
      },
    ],
  },
  {
    name: 'Locators & auto-wait',
    cases: [
      {
        name: 'query by role, text, label and test ID',
        async run({ page, origin }) {
          await page.goto(origin + '/forms');
          assert.equal(await page.getByRole('heading', { name: 'Workspace' }).count(), 1);
          assert.equal(await page.getByText('Shipping details', { exact: true }).count(), 1);
          assert.equal(await page.getByLabel('Name', { exact: true }).count(), 1);
          assert.equal(await page.getByTestId('order-summary').innerText(), 'Ready to order');
        },
      },
      {
        name: 'fill, check and selectOption update controls',
        async run({ page, origin }) {
          await page.goto(origin + '/forms');
          const name = page.getByLabel('Name', { exact: true });
          const gift = page.getByRole('checkbox', { name: 'Gift wrap' });
          const color = page.getByRole('combobox', { name: 'Color' });
          await name.fill('Jamie');
          await gift.check();
          await color.selectOption('blue');
          assert.equal(await name.inputValue(), 'Jamie');
          assert.equal(await gift.isChecked(), true);
          assert.equal(await color.inputValue(), 'blue');
        },
      },
      {
        name: 'click waits for a delayed element',
        async run({ page, origin }) {
          await page.goto(origin + '/delayed');
          const delayed = page.getByRole('button', { name: 'Open delayed item' });
          assert.equal(await delayed.count(), 0);
          await page.getByRole('button', { name: 'Start rendering' }).click();
          await delayed.click();
          assert.equal(await page.locator('#result').innerText(), 'Opened');
        },
      },
    ],
  },
  {
    name: 'Computer use',
    cases: [
      {
        name: 'ARIA snapshot includes roles and accessible names',
        async run({ page, origin }) {
          await page.goto(origin + '/forms');
          const snapshot = await page.locator('body').ariaSnapshot();
          assert.match(snapshot, /heading "Workspace"/);
          assert.match(snapshot, /button "Submit order"/);
        },
      },
      {
        name: 'boundingBox matches fixture geometry',
        async run({ page, origin }) {
          await page.goto(origin + '/input');
          assert.deepEqual(await page.locator('#target').boundingBox(), { x: 48, y: 96, width: 144, height: 40 });
        },
      },
      {
        name: 'screenshot returns a PNG at the viewport size',
        async run({ page, origin }) {
          await page.goto(origin + '/input');
          const png = await page.screenshot({ type: 'png' });
          assert.equal(png.subarray(0, 8).toString('hex'), '89504e470d0a1a0a');
          assert.equal(png.subarray(12, 16).toString('ascii'), 'IHDR');
          assert.deepEqual([png.readUInt32BE(16), png.readUInt32BE(20)], [800, 600]);
        },
      },
      {
        name: 'keyboard input and coordinate mouse clicks change the page',
        async run({ page, origin }) {
          await page.goto(origin + '/input');
          const notes = page.locator('#notes');
          await notes.focus();
          await page.keyboard.type('draft!');
          await page.keyboard.press('Backspace');
          assert.equal(await notes.inputValue(), 'draft');
          await page.mouse.click(64, 110);
          assert.equal(await page.locator('#result').innerText(), 'Clicked');
        },
      },
    ],
  },
  {
    name: 'Network & interception',
    cases: [
      {
        name: 'route.fulfill replaces a server response',
        async run({ page, origin }) {
          await page.route('**/api/status', route => route.fulfill({ status: 202, body: 'intercepted' }));
          await page.goto(origin + '/');
          const result = await page.evaluate(async () => {
            const response = await fetch('/api/status');
            return { status: response.status, text: await response.text() };
          });
          assert.deepEqual(result, { status: 202, text: 'intercepted' });
        },
      },
      {
        name: 'route.abort rejects a browser request',
        async run({ page, origin }) {
          await page.route('**/api/status', route => route.abort());
          await page.goto(origin + '/');
          const result = await page.evaluate(() => fetch('/api/status').then(() => 'resolved', () => 'rejected'));
          assert.equal(result, 'rejected');
        },
      },
      {
        name: 'custom request headers reach the server',
        async run({ page, origin }) {
          await page.setExtraHTTPHeaders({ 'x-parity-eval': 'observed' });
          await page.goto(origin + '/');
          assert.equal(await page.evaluate(async () => (await fetch('/api/header')).text()), 'observed');
        },
      },
    ],
  },
  {
    name: 'Script injection & bridges',
    cases: [
      {
        name: 'addInitScript runs before the page script',
        async run({ page, origin }) {
          await page.addInitScript('globalThis.parityInit = "before"');
          await page.goto(origin + '/scripts');
          assert.equal(await page.locator('#init').textContent(), 'before');
        },
      },
      {
        name: 'exposeFunction returns an evaluated value',
        async run({ page, origin }) {
          /** @param {number} input */
          const double = input => input * 2;
          await page.exposeFunction('parityDouble', double);
          await page.goto(origin + '/');
          const result = await page.evaluate(() => {
            /** @type {unknown} */
            const bridge = Reflect.get(globalThis, 'parityDouble');
            if (typeof bridge !== 'function') throw new Error('parityDouble is not callable');
            return bridge(21);
          });
          assert.equal(result, 42);
        },
      },
    ],
  },
  {
    name: 'Context isolation, storage & media',
    cases: [
      {
        name: 'cookies are isolated between contexts',
        async run({ browser, page, origin }) {
          await page.context().addCookies([{ name: 'account', value: 'first', url: origin }]);
          await page.goto(origin + '/state');
          assert.equal(await page.evaluate(() => document.cookie), 'account=first');
          const other = await browser.newContext();
          try {
            const otherPage = await other.newPage();
            await otherPage.goto(origin + '/state');
            assert.equal(await otherPage.evaluate(() => document.cookie), '');
          } finally {
            await other.close();
          }
        },
      },
      {
        name: 'localStorage persists on reload and stays in its context',
        async run({ browser, page, origin }) {
          await page.goto(origin + '/state');
          await page.evaluate(() => localStorage.setItem('account', 'first'));
          await page.reload();
          assert.equal(await page.evaluate(() => localStorage.getItem('account')), 'first');
          const other = await browser.newContext();
          try {
            const otherPage = await other.newPage();
            await otherPage.goto(origin + '/state');
            assert.equal(await otherPage.evaluate(() => localStorage.getItem('account')), null);
          } finally {
            await other.close();
          }
        },
      },
      {
        name: 'PDF contains a PDF header',
        async run({ page, origin }) {
          await page.goto(origin + '/');
          assert.equal((await page.pdf()).subarray(0, 5).toString('ascii'), '%PDF-');
        },
      },
    ],
  },
];
