import assert from 'node:assert/strict';
import { execFile, spawn } from 'node:child_process';
import { once } from 'node:events';
import { mkdir, mkdtemp, readdir, readFile, rm, writeFile } from 'node:fs/promises';
import { createServer } from 'node:http';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { createInterface } from 'node:readline';
import { test } from 'node:test';
import { setTimeout as delay } from 'node:timers/promises';
import { fileURLToPath } from 'node:url';
import { promisify } from 'node:util';
import { expect, Page } from 'bloodwright-core/runner';

const exec = promisify(execFile);
const cli = fileURLToPath(new URL('../cli.js', import.meta.url));
const executablePath = process.env.BLOODWRIGHT_TEST_CHROME;
const live = { skip: !executablePath && 'Set BLOODWRIGHT_TEST_CHROME for live Chrome tests', timeout: 30_000 };

async function spec(t, source, name = 'feature.spec.ts') {
  const root = await mkdtemp(join(tmpdir(), 'bloodwright-runner-'));
  t.after(() => rm(root, { recursive: true, force: true }));
  const path = join(root, name);
  await writeFile(path, source);
  return { path, root };
}

function run(path, ...args) {
  return exec(process.execPath, [cli, 'test', path, ...args], { timeout: 20_000 });
}

test('runner synchronous matchers and negation', () => {
  expect(NaN).toBe(NaN);
  expect({ items: [1] }).toEqual({ items: [1] });
  expect([1, 2]).toContain(2);
  expect('abc').toMatch(/^a/);
  expect('abc').toHaveLength(3);
  expect(null).toBeFalsy();
  expect('abc').toBeTruthy();
  expect(1).not.toBe(2);
  assert.throws(() => expect(1).not.not.toBe(2), /toBe/);
});

test('runner resolves extensionless spec imports and runs nested steps', async (t) => {
  const { path, root } = await spec(t, `
    import assert from 'node:assert/strict';
    import { test } from '@playwright/test';
    import { value as ts } from './one';
    import { value as mts } from './two';
    import { value as js } from './three';
    import { value as mjs } from './four';
    import { value as tsIndex } from './five';
    import { value as jsIndex } from './six';
    test('steps', async () => {
      assert.deepEqual([ts, mts, js, mjs, tsIndex, jsIndex], [1, 2, 3, 4, 5, 6]);
      assert.equal(await test.step('outer', () => test.step('inner', () => 42)), 42);
      assert.equal(await test.step('no result', () => {}), undefined);
      await assert.rejects(test.step('failure', () => { throw new Error('step failed'); }), /step failed/);
    });
  `);
  await Promise.all(['five', 'six'].map(dir => mkdir(join(root, dir))));
  await Promise.all(['one.ts', 'two.mts', 'three.js', 'four.mjs', 'five/index.ts', 'six/index.js'].map((name, i) =>
    writeFile(join(root, name), 'export const value = ' + (i + 1))));
  assert.match((await run(path)).stdout, /1 passed, 0 failed, 0 skipped/);
  const missing = join(root, 'missing.spec.ts');
  await writeFile(missing, "import './does-not-exist';");
  await assert.rejects(run(missing), /Cannot find module .*does-not-exist/);
});

test('runner keeps array fixture values distinct from fixture option tuples', async (t) => {
  const { path } = await spec(t, `
    import assert from 'node:assert/strict';
    import { test as base } from '@playwright/test';
    const test = base.extend({
      statuses: ['active', 'completed'],
      empty: [],
      records: ['first', { label: 'second' }],
      nested: ['first', ['second']],
      nullable: ['first', null],
      option: [['active', 'completed'], { option: true }],
      setupTuple: [async ({ statuses }, use) => { await use(statuses.join('/')); }, {}],
    });
    test('fixture values', ({ statuses, empty, records, nested, nullable, option, setupTuple }) => {
      assert.deepEqual(statuses, ['active', 'completed']);
      assert.deepEqual(empty, []);
      assert.deepEqual(records, ['first', { label: 'second' }]);
      assert.deepEqual(nested, ['first', ['second']]);
      assert.deepEqual(nullable, ['first', null]);
      assert.deepEqual(option, statuses);
      assert.equal(setupTuple, 'active/completed');
    });
  `);
  assert.match((await run(path)).stdout, /1 passed, 0 failed, 0 skipped/);
});

test('runner overrides built-in fixtures and accepts option values', live, async (t) => {
  const { path } = await spec(t, `
    import assert from 'node:assert/strict';
    import { test as base } from '@playwright/test';
    const calls = [];
    const parent = base.extend({
      metadata: { enabled: true },
      browser: async ({ browser }, use) => {
        calls.push('browser');
        await use(browser);
      },
      context: async ({ context, browser }, use) => {
        assert.equal(context.browser(), browser);
        calls.push('context');
        await use(context);
      },
      page: async ({ page, context }, use) => {
        assert.equal(page.context(), context);
        calls.push('page');
        await page.setContent('<h1>fixture</h1>');
        await use(page);
      },
    });
    const test = parent.extend({
      page: async ({ page }, use) => {
        calls.push('child page');
        await use(page);
      },
    });
    test('nested override', async ({ page, metadata }) => {
      assert.deepEqual(calls, ['browser', 'context', 'page', 'child page']);
      assert.equal(await page.locator('h1').textContent(), 'fixture');
      assert.equal(metadata.enabled, true);
    });
  `);
  assert.match((await run(path, '--executable-path', executablePath)).stdout, /1 passed, 0 failed, 0 skipped/);
});

test('runner TodoMVC locator actions, accessible names and assertions', live, async (t) => {
  const { path } = await spec(t, `
    import assert from 'node:assert/strict';
    import { test, expect } from '@playwright/test';
    test('native locators', async ({ page }) => {
      await page.setContent('<span id="ref">Reference</span><label for="first">Label</label>'
        + '<input id="first" aria-labelledby="ref" aria-label="ARIA" placeholder="Place" title="Title">'
        + '<label>Associated<input id="second" aria-label="ARIA" placeholder="Place"></label>'
        + '<label>Label<input id="third" placeholder="Place" title="Title"></label>'
        + '<textarea id="fourth" placeholder="Place" title="  "></textarea>'
        + '<input id="fifth" title="Title"><button>Click me</button>'
        + '<input id="sixth" placeholder="Input hint" title="Input title">'
        + '<textarea id="seventh" placeholder="Textarea hint" title="Textarea title"></textarea>'
        + '<ul><li class="ready">Task 1</li><li class="pending">Task 2</li></ul>');
      for (const [name, id] of [['Reference', 'first'], ['ARIA', 'second'], ['Label', 'third'], ['Place', 'fourth'], ['Title', 'fifth']]) {
        await expect(page.getByRole('textbox', { name, exact: true })).toHaveAttribute('id', id);
      }
      for (const [title, hint, id] of [['Input title', 'Input hint', 'sixth'], ['Textarea title', 'Textarea hint', 'seventh']]) {
        await expect(page.getByRole('textbox', { name: title, exact: true })).toHaveAttribute('id', id);
        await expect(page.getByRole('textbox', { name: hint, exact: true })).toHaveCount(0);
      }
      const field = page.getByRole('textbox', { name: 'Place' });
      await expect(field).toBeEmpty();
      await field.fill(' ');
      await expect(field).not.toBeEmpty();
      await page.evaluate(() => setTimeout(() => { document.querySelector('textarea').value = ''; }, 40));
      await expect(field).toBeEmpty();
      const button = page.getByRole('button');
      await button.evaluate(el => {
        el.addEventListener('dblclick', e => { el.dataset.clicks = e.detail; });
        el.addEventListener('custom', e => { el.dataset.detail = e.detail.value; });
      });
      await button.dblclick();
      await expect(button).toHaveAttribute('data-clicks', '2');
      await button.dispatchEvent('custom', { detail: { value: 'event' } });
      await expect(button).toHaveAttribute('data-detail', 'event');
      await assert.rejects(page.locator('aside').dispatchEvent('custom', {}, { timeout: 40 }), /element not found/);
      const items = page.locator('li');
      await expect(items).toHaveClass(['ready', /pending/]);
      await expect(items).not.toHaveClass(['pending', 'ready']);
      await expect(items.first()).toHaveClass('ready');
      await expect(page.locator('aside')).toHaveClass([]);
      await assert.rejects(expect(items).toHaveClass('ready'), /Strict locator/);
      await page.evaluate(() => setTimeout(() => { document.querySelector('li').className = 'done'; }, 40));
      await expect(items).toHaveClass([/^done$/, 'pending']);
      const list = page.locator('ul');
      await expect(list).toMatchAriaSnapshot('- list:\\n  - listitem: /Task [0-9]/\\n  - listitem: "Task 2"');
      await expect(list).not.toMatchAriaSnapshot('- listitem: "Missing"');
      await expect(list).toMatchAriaSnapshot('- list:\\n  - /children: equal\\n  - listitem: "Task 1"\\n  - listitem: "Task 2"');
      await page.evaluate(() => setTimeout(() => { document.querySelector('li').textContent = 'Changed'; }, 40));
      await expect(list).toMatchAriaSnapshot('- listitem: "Changed"');
      await assert.rejects(expect(list).toMatchAriaSnapshot('- listitem: "Missing"', { timeout: 40 }), /toMatchAriaSnapshot/);
      assert.throws(() => expect(list).toMatchAriaSnapshot('invalid: template'), /Invalid ARIA snapshot/);
    });
  `);
  assert.match((await run(path, '--executable-path', executablePath)).stdout, /1 passed, 0 failed, 0 skipped/);
});

test('runner ARIA snapshots use raw link destinations', live, async (t) => {
  const { path } = await spec(t, `
    import { test, expect } from '@playwright/test';
    test('link destinations', async ({ page }) => {
      await page.setContent('<base href="https://example.invalid/"><nav>'
        + '<a href="./guide">Guide</a><a href="">Home</a><span role="link">No URL</span></nav>');
      const guide = page.getByRole('link', { name: 'Guide' });
      await expect(guide).toMatchAriaSnapshot('- link "Guide":\\n  - /url: "./guide"');
      await expect(page.locator('nav')).toMatchAriaSnapshot('- navigation:\\n'
        + '  - link "Guide":\\n    - /url: "./guide"\\n  - link "Home":\\n    - /url: ""');
      await expect(guide).not.toMatchAriaSnapshot('- link "Guide":\\n  - /url: "https://example.invalid/guide"');
      await expect(page.getByRole('link', { name: 'No URL' })).not.toMatchAriaSnapshot('- link "No URL":\\n  - /url: ""');
    });
  `);
  assert.match((await run(path, '--executable-path', executablePath)).stdout, /1 passed, 0 failed, 0 skipped/);
});

test('runner click waits for the button to settle and rechecks the hit after moving the mouse', live, async (t) => {
  const { path } = await spec(t, `
    import assert from 'node:assert/strict';
    import { test } from '@playwright/test';
    test('moving button', async ({ page }) => {
      await page.setContent('<button id="moving" style="position:absolute;top:0"><span>Click</span></button>');
      await page.evaluate(() => {
        const button = document.querySelector('#moving');
        window.clicks = [];
        let frames = 0;
        button.onclick = () => window.clicks.push(frames);
        function move() {
          button.style.top = frames++ % 2 ? '0px' : '200px';
          if (frames < 12) requestAnimationFrame(move);
        }
        requestAnimationFrame(move);
      });
      await page.locator('#moving').click();
      assert.deepEqual(await page.evaluate('window.clicks'), [12]);

      await page.setContent('<button id="covered">Click</button>');
      await page.evaluate(() => {
        const button = document.querySelector('#covered');
        window.hits = [];
        button.onclick = () => window.hits.push('button');
        button.addEventListener('mousemove', () => {
          const cover = document.createElement('aside');
          cover.style.cssText = 'position:fixed;inset:0';
          cover.onclick = () => window.hits.push('cover');
          document.body.append(cover);
          setTimeout(() => cover.remove(), 100);
        }, { once: true });
      });
      await page.locator('#covered').click();
      assert.deepEqual(await page.evaluate('window.hits'), ['button']);
    });
  `);
  const { stdout } = await run(path, '--executable-path', executablePath);
  assert.match(stdout, /1 passed, 0 failed, 0 skipped/);
});

test('runner click preserves scroll for a visible target and sends a mouse move before pressing', live, async (t) => {
  const { path } = await spec(t, `
    import assert from 'node:assert/strict';
    import { test } from '@playwright/test';
    test('visible and offscreen buttons', async ({ page }) => {
      await page.setContent('<div style="height:3000px"></div><button id="visible">Click</button>'
        + '<div style="height:3000px"></div><button id="below">Below</button>');
      await page.evaluate(() => {
        window.seen = [];
        for (const type of ['mousemove', 'mousedown', 'click']) {
          addEventListener(type, event => window.seen.push(type + ':' + event.target.id));
        }
        scrollTo(0, 2900);
      });
      await page.locator('#visible').click();
      assert.deepEqual(await page.evaluate('[scrollY, ...window.seen]'),
        [2900, 'mousemove:visible', 'mousedown:visible', 'click:visible']);
      await page.locator('#below').click();
      const [scroll, last] = await page.evaluate('[scrollY, window.seen.at(-1)]');
      assert.ok(scroll > 2900);
      assert.equal(last, 'click:below');

      await page.setContent('<div id="scroller" style="height:50px;overflow:auto">'
        + '<div style="height:200px"></div><button id="nested">Nested</button></div>');
      await page.evaluate(() => {
        document.querySelector('#nested').onclick = () => { window.nestedClicked = true; };
      });
      await page.locator('#nested').click();
      assert.ok(await page.evaluate('document.querySelector("#scroller").scrollTop > 0 && window.nestedClicked'));
    });
  `);
  const { stdout } = await run(path, '--executable-path', executablePath);
  assert.match(stdout, /1 passed, 0 failed, 0 skipped/);
});

test('runner click can scroll a target out from under a fixed header', live, async (t) => {
  const { path } = await spec(t, `
    import assert from 'node:assert/strict';
    import { test } from '@playwright/test';
    test('fixed header', async ({ page }) => {
      await page.setContent('<header style="position:fixed;top:0;left:0;right:0;height:100px;z-index:1"></header>'
        + '<div style="height:1500px"></div><button id="target">Click</button>'
        + '<div style="height:1500px"></div>');
      await page.evaluate(() => {
        document.querySelector('#target').onclick = () => { window.clicked = true; };
        scrollTo(0, 1500);
      });
      assert.equal(await page.evaluate('document.elementFromPoint(20, 20).localName'), 'header');
      await page.locator('#target').click({ timeout: 1000 });
      assert.equal(await page.evaluate('window.clicked'), true);
      assert.ok(await page.evaluate('document.querySelector("#target").getBoundingClientRect().top > 100'));
    });
  `);
  const { stdout } = await run(path, '--executable-path', executablePath);
  assert.match(stdout, /1 passed, 0 failed, 0 skipped/);
});

test('runner type and press can focus a zero-size textarea but do not type into an unfocusable element', live, async (t) => {
  const { path } = await spec(t, `
    import assert from 'node:assert/strict';
    import { test } from '@playwright/test';
    test('focus', async ({ page }) => {
      await page.setContent('<textarea id="editor" style="position:absolute;width:0;height:0;padding:0;border:0;opacity:0"></textarea>'
        + '<button id="reset">Reset focus</button><div id="other">Unfocusable</div>');
      const editor = page.locator('#editor');
      await editor.press('a', { timeout: 1000 });
      await page.evaluate(() => document.querySelector('#reset').focus());
      await editor.type('bc', { timeout: 1000 });
      assert.equal(await editor.inputValue(), 'abc');
      await assert.rejects(page.locator('#other').press('z', { timeout: 100 }), /element not focusable/);
      assert.equal(await editor.inputValue(), 'abc');
    });
  `);
  const { stdout } = await run(path, '--executable-path', executablePath);
  assert.match(stdout, /1 passed, 0 failed, 0 skipped/);
});

test('runner locator timeouts distinguish missing, invisible, disabled, and covered elements', live, async (t) => {
  const { path } = await spec(t, `
    import assert from 'node:assert/strict';
    import { test } from '@playwright/test';
    test('click timeout reasons', async ({ page }) => {
      const button = page.locator('#button');
      const cases = [
        ['', /element not found/],
        ['<button id="button" style="visibility:hidden">Click</button>', /element not visible/],
        ['<button id="button" disabled>Click</button>', /element disabled/],
        ['<button id="button">Click</button><aside style="position:fixed;inset:0"></aside>',
          /element covered by <aside> at \\(.*?, .*?\\)/],
      ];
      for (const [html, reason] of cases) {
        await page.setContent(html);
        await assert.rejects(button.click({ timeout: 100 }), reason);
      }
      await page.setContent('<button id="button" style="position:absolute">Click</button>');
      await page.evaluate(() => {
        const target = document.querySelector('#button');
        const move = () => {
          target.style.top = target.style.top === '50px' ? '100px' : '50px';
          requestAnimationFrame(move);
        };
        requestAnimationFrame(move);
      });
      await assert.rejects(button.click({ timeout: 150 }), /element position not stable/);
    });
  `);
  const { stdout } = await run(path, '--executable-path', executablePath);
  assert.match(stdout, /1 passed, 0 failed, 0 skipped/);
});

test('runner pipelines independent session setup only after creating and attaching the page', async () => {
  const calls = [];
  const client = {
    on() {},
    off() {},
    send(method, params, sessionId) {
      const pending = Promise.withResolvers();
      calls.push({ method, params, sessionId, ...pending });
      return pending.promise;
    },
  };
  const opening = Page.create(client, 'context', { colorScheme: 'dark' }, () => undefined);
  assert.deepEqual(calls.map(call => call.method), ['Target.createTarget']);
  assert.equal(calls[0].params.browserContextId, 'context');
  calls[0].resolve({ targetId: 'target' });
  await Promise.resolve();
  assert.deepEqual(calls.map(call => call.method), ['Target.createTarget', 'Target.attachToTarget']);
  calls[1].resolve({ sessionId: 'session' });
  await Promise.resolve();
  const commands = calls.slice(2);
  assert.deepEqual(commands.map(call => call.method), [
    'Page.enable', 'Page.setLifecycleEventsEnabled', 'Page.getFrameTree', 'Runtime.enable',
    'Emulation.setDeviceMetricsOverride', 'Emulation.setEmulatedMedia',
  ]);
  assert(commands.every(call => call.sessionId === 'session'));
  for (const call of commands) call.resolve(call.method === 'Page.getFrameTree'
    ? { frameTree: { frame: { id: 'main', url: 'about:blank' } } } : {});
  const page = await opening;
  assert.equal(page.url(), 'about:blank');
  page.dispose();
});

test('runner caches the inspector without exposing it to page code', live, async (t) => {
  const { path } = await spec(t, `
    import assert from 'node:assert/strict';
    import { test, expect } from '@playwright/test';
    test('cached inspector', async ({ page }) => {
      let installs = 0;
      const send = page.client.send.bind(page.client);
      page.client.send = (method, params, sessionId) => {
        if (method === 'Runtime.evaluate' && params.expression.startsWith('(async function inspect(')) installs++;
        return send(method, params, sessionId);
      };
      for (const text of ['first document', 'second document']) {
        await page.goto('data:text/html,<p>' + text + '</p>');
        const globals = () => Reflect.ownKeys(globalThis).map(String);
        const before = await page.evaluate(globals);
        const paragraph = page.locator('p');
        await expect(paragraph).toHaveText(text);
        assert.equal(await paragraph.evaluate(el => el.textContent), text);
        assert.equal(await paragraph.count(), 1);
        assert.deepEqual(await page.evaluate(globals), before);
      }
      assert.equal(installs, 2);
    });
  `);
  const { stdout } = await run(path, '--executable-path', executablePath);
  assert.match(stdout, /1 passed, 0 failed, 0 skipped/);
});

test('runner click checks one frame, pipelines a simple press, and rechecks after mouse movement', live, async (t) => {
  const { path } = await spec(t, `
    import assert from 'node:assert/strict';
    import { test } from '@playwright/test';
    test('click ordering', async ({ page }) => {
      await page.setContent('<button onclick="window.clicked = true">Click</button>');
      await page.evaluate(() => {
        const native = requestAnimationFrame;
        window.framesObserved = 0;
        window.requestAnimationFrame = callback => { window.framesObserved++; return native(callback); };
      });
      const send = page.client.send.bind(page.client);
      let pressedAck, pipelined;
      page.client.send = async (method, params, sessionId) => {
        if (method !== 'Input.dispatchMouseEvent') return send(method, params, sessionId);
        if (params.type === 'mousePressed') {
          pressedAck = false;
          const response = await send(method, params, sessionId);
          pressedAck = true;
          return response;
        }
        if (params.type === 'mouseReleased') pipelined = !pressedAck;
        return send(method, params, sessionId);
      };
      const button = page.locator('button');
      await button.click();
      assert.equal(await page.evaluate('window.framesObserved'), 1);
      assert.equal(await page.evaluate('window.clicked'), true);
      assert.equal(pipelined, true);
      await button.click({ delay: 1 });
      assert.equal(pipelined, false);
      await button.click({ clickCount: 2 });
      assert.equal(pipelined, false);
      await page.setContent('<button style="position:absolute;left:150px;top:50px">Click</button>'
        + '<aside hidden style="position:fixed;inset:0" onmousedown="window.wrongTarget=true"></aside>');
      await page.evaluate(() => document.querySelector('button').addEventListener('mouseenter', () => {
        document.querySelector('aside').hidden = false;
      }));
      await assert.rejects(button.click({ timeout: 150 }), /element covered by <aside>/);
      assert.equal(await page.evaluate('window.wrongTarget'), undefined);
    });
  `);
  const { stdout } = await run(path, '--executable-path', executablePath);
  assert.match(stdout, /1 passed, 0 failed, 0 skipped/);
});

test('runner bounds a delayed locator click by its own timeout and releases the mouse', live, async (t) => {
  const { path } = await spec(t, `
    import assert from 'node:assert/strict';
    import { test } from '@playwright/test';
    test('click timeout', async ({ page }) => {
      await page.setContent('<button>Click</button>');
      await page.evaluate(() => {
        window.inputs = [];
        for (const type of ['mousedown', 'mouseup']) {
          document.addEventListener(type, event => window.inputs.push([type, event.buttons]));
        }
      });
      const button = page.locator('button');
      const start = performance.now();
      await assert.rejects(button.click({ delay: 3000, timeout: 500 }), /Timed out waiting for locator.*click/);
      assert(performance.now() - start < 2000);
      assert.deepEqual(await page.evaluate('window.inputs'), [['mousedown', 1], ['mouseup', 0]]);
      await button.click({ delay: 10, timeout: 0 });
      assert.deepEqual(await page.evaluate('window.inputs.slice(2)'), [['mousedown', 1], ['mouseup', 0]]);
    });
  `);
  const { stdout } = await run(path, '--executable-path', executablePath);
  assert.match(stdout, /1 passed, 0 failed, 0 skipped/);
});

test('runner test deadline reports a pending locator action but not a completed action', live, async (t) => {
  const { path } = await spec(t, `
    import { test } from '@playwright/test';
    test('pending action', async ({ page }) => {
      await page.locator('#missing').click({ timeout: 10_000 });
    });
    test('completed action', async ({ page }) => {
      await page.locator('#missing').waitFor({ state: 'detached' });
      await new Promise(() => {});
    });
  `);
  await assert.rejects(run(path, '--executable-path', executablePath, '--timeout', '300'), error => {
    assert.equal(error.code, 1);
    assert.match(error.stdout, /0 passed, 2 failed, 0 skipped/);
    assert.match(error.stderr, /Timed out after 300 ms: .*pending action while waiting for locator\("#missing"\)\.click\(\): element not found/);
    assert.match(error.stderr, /Timed out after 300 ms: .*completed action\n/);
    return true;
  });
});

test('runner rejects invalid workers and reports empty discovery without starting a browser', async (t) => {
  const { root } = await spec(t, 'export {};', 'helper.ts');
  await assert.rejects(run(root, '--workers', '0'), error => error.code === 1 && /positive integer/.test(error.stderr));
  await assert.rejects(run(root), error => error.code === 1 && /No tests found/.test(error.stderr));
});

test('runner loads TypeScript imports with no Playwright package in the spec tree and skips without Chrome', async (t) => {
  const { root } = await spec(t, `
    import { test, expect } from '@playwright/test';
    const title: string = 'skipped';
    test.skip(title, () => expect(false).toBeTruthy());
  `);
  const { stdout } = await run(root, '--executable-path', '/missing-browser');
  assert.equal(stdout.trim(), '0 passed, 0 failed, 1 skipped');
});

test('runner restores normal ESM imports after discovery succeeds or throws', async (t) => {
  const { path, root } = await spec(t, `
    import { test } from '@playwright/test';
    test.skip('browser not needed', () => {});
  `);
  const broken = join(root, 'broken.spec.ts');
  await writeFile(broken, 'throw new Error("broken spec");');
  for (const [file, fails] of [[path, false], [broken, true]]) {
    await exec(process.execPath, ['--input-type=module', '--eval', `
      import assert from 'node:assert/strict';
      import { runTests, test } from 'bloodwright-core/runner';
      const run = runTests([${JSON.stringify(file)}]);
      ${fails ? "await assert.rejects(run, /broken spec/);" : "await run;"}
      for (const entry of ['@playwright/test', 'bloodwright-core/test']) {
        assert.notEqual((await import(entry)).test, test);
      }
    `], { cwd: fileURLToPath(new URL('../', import.meta.url)), timeout: 10_000 });
  }
});

test('runner rejects repeat in-process runs instead of dropping setup registrations', async (t) => {
  const { path, root } = await spec(t, 'import "./setup.mjs";');
  await writeFile(join(root, 'setup.mjs'), `
    import { test } from '@playwright/test';
    test.skip('registered by setup', () => {});
  `);
  await exec(process.execPath, ['--input-type=module', '--eval', `
    import assert from 'node:assert/strict';
    import { runTests } from 'bloodwright-core/runner';
    const paths = [${JSON.stringify(path)}];
    const listeners = () => ['SIGINT', 'SIGTERM'].map(signal => process.listeners(signal));
    const original = listeners();
    assert.deepEqual(await runTests(paths), { passed: 0, failed: 0, skipped: 1 });
    assert.deepEqual(listeners(), original);
    await assert.rejects(runTests(paths), /one run per process/);
    assert.deepEqual(listeners(), original);
  `], { cwd: fileURLToPath(new URL('../', import.meta.url)), timeout: 10_000 });
});

test('runner exercises workflow locators, hook order, and fresh contexts in a single process', live, async (t) => {
  const { path } = await spec(t, `
    import { test, expect } from '@playwright/test';
    import { test as adapterTest } from 'bloodwright-core/test';
    expect(test).toBe(adapterTest);
    expect(process.send).toBeFalsy();
    const sequence: string[] = [];
    test.use({ viewport: null });
    test.beforeAll(() => { sequence.push('all'); });
    test.afterAll(() => {
      expect(sequence).toEqual(['all', 'seed', 'nested', 'afterNested', 'afterRoot', 'seed', 'afterRoot']);
    });
    test.beforeEach(async ({ page }) => {
      sequence.push('seed');
      expect(await page.content()).not.toContain('packing');
      await page.setContent(\`<!doctype html><title>Packing</title>
        <form><label>New item <input placeholder="Suitcase"></label><button disabled>Add item</button></form>
        <ul><li><label><input type="checkbox"> Passport</label></li></ul>
        <output data-testid="status">Waiting</output>
        <script>
          const input = document.querySelector('input');
          const button = document.querySelector('button');
          input.oninput = () => button.disabled = !input.value.trim();
          document.querySelector('form').onsubmit = event => {
            event.preventDefault();
            const row = document.createElement('li');
            row.textContent = input.value.trim();
            document.querySelector('ul').append(row);
            input.value = '';
            button.disabled = true;
          };
          document.querySelector('[type=checkbox]').onchange = event => {
            const text = event.target.checked ? 'Packed' : 'Unpacked';
            setTimeout(() => document.querySelector('output').textContent = text, 25);
          };
        </script>\`);
    });
    test.afterEach(() => { sequence.push('afterRoot'); });
    test.describe('packing', () => {
      test.beforeEach(() => { sequence.push('nested'); });
      test.afterEach(() => { sequence.push('afterNested'); });
      test('packs and appends', async ({ page }) => {
        const input = page.getByPlaceholder('Suitcase');
        const button = page.getByRole('button', { name: 'Add item' });
        await expect(button).toBeDisabled();
        await input.fill('  Zoë  ');
        await expect(button).toBeEnabled();
        await input.press('Enter');
        await input.type('Boots');
        await button.click();
        await expect(input).toHaveValue('');
        await input.fill(' ABC  DEF ');
        await expect(input).toHaveValue(' ABC  DEF ');
        await expect(input).not.toHaveValue('ABC DEF', { timeout: 100 });
        await expect(input).toHaveValue(/^ ABC  DEF $/);
        await page.evaluate(() => document.querySelector('input').setAttribute('data-value', ' x  y '));
        await expect(input).toHaveAttribute('data-value', ' x  y ');
        await expect(input).not.toHaveAttribute('data-value', 'x y', { timeout: 100 });
        await expect(input).toHaveAttribute('data-value', /^ x  y $/);
        await expect(input).not.toHaveAttribute('data-missing');
        await input.fill('');
        const rows = page.locator('ul').getByRole('listitem');
        await expect(rows).toHaveCount(3);
        expect(await rows.allTextContents()).toEqual([' Passport', 'Zoë', 'Boots']);
        await expect(rows.nth(1)).toHaveText('Zoë');
        expect(await rows.last().innerText()).toBe('Boots');
        expect(await rows.first().textContent()).toContain('Passport');
        const passport = rows.filter({ hasText: /port/ }).getByLabel('Passport');
        await passport.check();
        await expect(passport).toBeChecked();
        const status = page.getByTestId('status');
        await expect(status).toHaveText('Packed');
        await expect(status).toHaveAttribute('data-testid', /stat/);
        expect(await status.getAttribute('data-testid')).toBe('status');
        await passport.uncheck();
        await expect(passport).not.toBeChecked();
        await expect(status).toContainText('packed');
        await expect(page.getByText('missing')).toBeHidden();
        const boots = page.getByText('Boots', { exact: true });
        await boots.waitFor({ state: 'visible' });
        expect(await boots.isVisible()).toBeTruthy();
        expect(await input.inputValue()).toBe('');
        await expect(page).toHaveTitle('Packing');
      });
    });
    test('navigates', async ({ page }) => {
      await page.goto('data:text/html,<title>Next</title>');
      await expect(page).toHaveURL(/^data:/);
      expect(await page.title()).toBe('Next');
      expect(await page.evaluate((n: number) => n * 2, 5)).toBe(10);
      await page.close();
    });
  `);
  const { stdout } = await run(path, '--workers', '1', '--executable-path', executablePath, '--headless');
  assert.equal(stdout.trim(), '2 passed, 0 failed, 0 skipped');
});

test('runner shards selected tests over two child processes and reports assertion failures', live, async (t) => {
  const { path } = await spec(t, `
    import { test, expect } from '@playwright/test';
    test('not focused', () => { throw new Error('unfocused test ran'); });
    test.describe.only('focused', () => {
      const works = async ({ page }) => {
        expect(process.send).toBeTruthy();
        console.log('worker=' + process.pid);
        await page.setContent('<b>works</b>');
        await expect(page.locator('b')).toBeVisible();
      };
      const fails = async ({ page }) => {
        expect(process.send).toBeTruthy();
        console.log('worker=' + process.pid);
        await expect(page.locator('b')).toHaveText('missing', { timeout: 50 });
      };
      const excluded = () => { throw new Error('skipped test ran'); };
      if (process.send) {
        test.skip('excluded', excluded);
        test('works', works);
        test('fails', fails);
      } else {
        test('works', works);
        test('fails', fails);
        test.skip('excluded', excluded);
      }
    });
  `);
  await assert.rejects(run(path, '--workers', '2', '--executable-path', executablePath), error => {
    assert.equal(error.code, 1);
    assert.match(error.stderr, /FAIL .*focused › fails/);
    assert.match(error.stderr, /toHaveText "missing"/);
    assert.match(error.stdout, /1 passed, 1 failed, 2 skipped/);
    assert.equal(new Set([...error.stdout.matchAll(/worker=(\d+)/g)].map(match => match[1])).size, 2);
    return true;
  });
});

test('runner rejects duplicate titles in the same suite before starting Chrome', async (t) => {
  const { path } = await spec(t, `
    import { test } from '@playwright/test';
    test('duplicate', () => {});
    test('duplicate', () => {});
  `);
  await assert.rejects(run(path), error => error.code === 1 && /Duplicate test title: .*duplicate/.test(error.stderr));
});

test('browser-free tests and hooks do not launch Chrome', async (t) => {
  const { path } = await spec(t, `
    import { test, expect } from '@playwright/test';
    test.beforeEach(({}, info) => expect(info.title).toBe('browser-free'));
    test('browser-free', () => expect(2 + 2).toBe(4));
  `);
  const { stdout } = await run(path, '--executable-path', '/missing-browser');
  assert.equal(stdout.trim(), '1 passed, 0 failed, 0 skipped');
});

test('extended fixtures resolve by scope and dependency and tear down after hooks', async (t) => {
  const { path } = await spec(t, `
    import { test as base, expect } from '@playwright/test';
    import { fileURLToPath } from 'node:url';
    const trace: string[] = [];
    const worker = base.extend({
      shared: [async ({}, use, info) => {
        expect(info.title).toBe('first');
        trace.push('shared+');
        await use([]);
        trace.push('shared-');
        expect(trace).toEqual([
          'shared+', 'ledger+', 'beforeAll', 'cart+first', 'auto+', 'beforeEach', 'first',
          'afterEach', 'auto-', 'cart-first', 'cart+second', 'auto+', 'beforeEach', 'second',
          'afterEach', 'auto-', 'cart-second', 'afterAll', 'ledger-', 'shared-',
        ]);
      }, { scope: 'worker' }],
    });
    const test = worker.extend({
      automatic: [async ({ cart }, use) => {
        trace.push('auto+');
        await use(cart);
        trace.push('auto-');
      }, { auto: true }],
      cart: async ({ ledger }, use, info) => {
        trace.push('cart+' + info.title);
        await use({ ledger });
        trace.push('cart-' + info.title);
      },
      ledger: [async ({ shared }, use) => {
        trace.push('ledger+');
        await use(shared);
        trace.push('ledger-');
      }, { scope: 'worker' }],
    });
    test.describe.only('cart', () => {
      test.beforeAll(({ ledger }, info) => {
        expect(info.title).toBe('first');
        expect(ledger).toEqual([]);
        trace.push('beforeAll');
      });
      test.beforeEach('setup', ({ cart: basket }) => {
        expect(Array.isArray(basket.ledger)).toBeTruthy();
        trace.push('beforeEach');
      });
      test.afterEach(({ cart }, info) => {
        expect(cart.ledger.at(-1)).toBe(info.title);
        trace.push('afterEach');
      });
      test.afterAll(({ shared }, info) => {
        expect(info.title).toBe('second');
        expect(shared).toEqual(['first', 'second']);
        trace.push('afterAll');
      });
      for (const title of ['first', 'second']) test(title, ({ cart }, info) => {
        expect(info).toEqual({
          title, titlePath: [info.titlePath[0], 'cart', title], file: fileURLToPath(import.meta.url),
          workerIndex: 0, parallelIndex: 0, retry: 0, timeout: 1500,
        });
        expect(info.titlePath[0]).toMatch(/feature\.spec\.ts$/);
        cart.ledger.push(title);
        trace.push(title);
      });
    });
    test.skip('skipped', () => { throw new Error('skipped test ran'); });
  `);
  const { stdout } = await run(path, '--executable-path', '/missing-browser', '--timeout', '1500');
  assert.equal(stdout.trim(), '2 passed, 0 failed, 1 skipped');
});

test('fixture cycles, missing use and teardown errors fail without stopping subsequent tests', async (t) => {
  const { path } = await spec(t, `
    import { test as base } from '@playwright/test';
    const test = base.extend({
      left: async ({ right }, use) => { await use(right); },
      right: async ({ left }, use) => { await use(left); },
      empty: async () => {},
      cleanup: async ({}, use) => {
        await use(1);
        throw new Error('cleanup failed');
      },
    });
    test('cycle', ({ left }) => {});
    test('empty', ({ empty }) => {});
    test('cleanup', ({ cleanup }) => {});
    test('still runs', () => {});
  `);
  await assert.rejects(run(path, '--executable-path', '/missing-browser'), error => {
    assert.equal(error.code, 1);
    assert.match(error.stderr, /Fixture dependency cycle: left -> right -> left/);
    assert.match(error.stderr, /Fixture empty did not call use\(\)/);
    assert.match(error.stderr, /cleanup failed/);
    assert.equal(error.stdout.trim(), '1 passed, 3 failed, 0 skipped');
    return true;
  });
});

test('multiple workers queue whole files with suite hooks and import only assigned files', async (t) => {
  const source = (file, count) => `
    import { test, expect } from '@playwright/test';
    import { existsSync, writeFileSync } from 'node:fs';
    import { setTimeout as delay } from 'node:timers/promises';
    const file = ${JSON.stringify(file)};
    const released = new URL('./released', import.meta.url);
    const report = (event, index) => console.log(event + ':' + file + ':' + index);
    if (process.send) report('import', process.pid);
    test.beforeAll(({}, info) => report('before', info.workerIndex));
    test.afterAll(({}, info) => report('after', info.workerIndex));
    for (let i = 0; i < ${count}; i++) test('test ' + i, async ({}, info) => {
      if (file === 'a' && i === 0) {
        for (let tries = 0; !existsSync(released) && tries < 500; tries++) await delay(10);
        expect(existsSync(released)).toBeTruthy();
      }
      if (file === 'c') writeFileSync(released, '');
      expect(process.send).toBeTruthy();
      expect(info.workerIndex).toBe(info.parallelIndex);
      report('test', info.workerIndex);
    });
  `;
  const { root } = await spec(t, source('a', 3), 'a.spec.ts');
  await writeFile(join(root, 'b.spec.ts'), source('b', 2));
  await writeFile(join(root, 'c.spec.ts'), source('c', 1));
  const { stdout } = await run(root, '--workers', '2', '--executable-path', '/missing-browser');
  const imports = [...stdout.matchAll(/^import:([abc]):(\d+)$/gm)].map(match => [match[1], match[2]]).sort();
  assert.deepEqual(imports.map(([name]) => name), ['a', 'b', 'c']);
  assert.notEqual(imports[0][1], imports[1][1]);
  assert.equal(imports[1][1], imports[2][1]);
  const counts = [0, 0];
  for (const file of ['a', 'b', 'c']) {
    const lines = stdout.split('\n').filter(line => line.split(':')[1] === file && !line.startsWith('import:'));
    const index = Number(lines[0].split(':')[2]);
    assert.equal(lines[0], 'before:' + file + ':' + index);
    assert.equal(lines.at(-1), 'after:' + file + ':' + index);
    assert(lines.slice(1, -1).every(line => line === 'test:' + file + ':' + index));
    counts[index] += lines.length - 2;
  }
  assert.deepEqual(counts, [3, 3]);
  assert.match(stdout, /6 passed, 0 failed, 0 skipped/);
});

test('an idle worker takes more tests while a sibling in the same file is still running', async (t) => {
  const { root } = await spec(t, `
    import { test, expect } from '@playwright/test';
    import { existsSync } from 'node:fs';
    import { setTimeout as delay } from 'node:timers/promises';
    test('blocked', async ({}, info) => {
      const marker = new URL('./released', import.meta.url);
      for (let tries = 0; !existsSync(marker) && tries < 500; tries++) await delay(10);
      expect(existsSync(marker)).toBeTruthy();
      console.log('blocked:' + info.workerIndex);
    });
    test('independent', ({}, info) => console.log('independent:' + info.workerIndex));
  `, 'a.spec.ts');
  await writeFile(join(root, 'b.spec.ts'), `
    import { test } from '@playwright/test';
    import { writeFileSync } from 'node:fs';
    test('release', ({}, info) => {
      console.log('release:' + info.workerIndex);
      writeFileSync(new URL('./released', import.meta.url), '');
    });
  `);
  const { stdout } = await run(root, '--workers', '2');
  assert.match(stdout, /blocked:0/);
  assert.match(stdout, /independent:1/);
  assert.match(stdout, /release:1/);
  assert.match(stdout, /3 passed, 0 failed, 0 skipped/);
});

test('a serial suite keeps its entire spec on one worker in declaration order', async (t) => {
  const { root } = await spec(t, `
    import { test } from '@playwright/test';
    const report = name => ({}, info) => console.log('serial:' + name + ':' + info.workerIndex);
    test('before', report('before'));
    test.describe.serial('serial', () => {
      test('inside', report('inside'));
    });
    test('after', report('after'));
  `, 'a.spec.ts');
  await writeFile(join(root, 'b.spec.ts'), `
    import { test } from '@playwright/test';
    test('other', ({}, info) => console.log('other:' + info.workerIndex));
  `);
  const { stdout } = await run(root, '--workers', '2');
  assert.deepEqual(stdout.split('\n').filter(line => line.startsWith('serial:')),
    ['serial:before:0', 'serial:inside:0', 'serial:after:0']);
  assert.match(stdout, /other:1/);
  assert.match(stdout, /4 passed, 0 failed, 0 skipped/);
});

test('named fixture parameters still receive a page', live, async (t) => {
  const { path } = await spec(t, `
    import { test, expect } from '@playwright/test';
    test.beforeEach(async fixtures => { await fixtures.page.setContent('<title>named page</title>'); });
    test('named', async (fixtures, info) => {
      expect(info.title).toBe('named');
      await expect(fixtures.page).toHaveTitle('named page');
    });
  `);
  const { stdout } = await run(path, '--executable-path', executablePath);
  assert.equal(stdout.trim(), '1 passed, 0 failed, 0 skipped');
});

test('specs imported across worker assignments retain their own registration roots', async (t) => {
  const { root } = await spec(t, `
    import { test, expect } from '@playwright/test';
    import { value } from './b.spec.ts';
    test.describe('group', () => {
      test('same title', ({}, info) => {
        expect(info.file).toMatch(/a[.]spec[.]ts$/);
        expect(value).toBe(42);
        console.log('a:' + info.workerIndex);
      });
    });
  `, 'a.spec.ts');
  await writeFile(join(root, 'b.spec.ts'), `
    import { test, expect } from '@playwright/test';
    export const value = 42;
    test.describe('group', () => {
      test.beforeAll(({}, info) => expect(info.file).toMatch(/b[.]spec[.]ts$/));
      test('same title', ({}, info) => {
        expect(info.file).toMatch(/b[.]spec[.]ts$/);
        console.log('b:' + info.workerIndex);
      });
    });
  `);
  const { stdout } = await run(root, '--workers', '2', '--executable-path', '/missing-browser');
  assert.deepEqual(stdout.trim().split('\n').sort(), ['2 passed, 0 failed, 0 skipped', 'a:0', 'b:1']);
});

test('registration helpers from other specs inherit the calling describe hooks', async (t) => {
  const { root } = await spec(t, `
    import { test } from '@playwright/test';
    import { register } from './b.spec.ts';
    test.describe('caller', () => {
      test.beforeEach(() => { process.env.BLOODWRIGHT_HELPER_HOOK_RAN = 'yes'; });
      register();
    });
  `, 'a.spec.ts');
  await writeFile(join(root, 'b.spec.ts'), `
    import { test, expect } from '@playwright/test';
    export function register() {
      test('registered', ({}, info) => {
        expect(info.titlePath.slice(-2)).toEqual(['caller', 'registered']);
        expect(info.file).toMatch(/a[.]spec[.]ts$/);
        expect(process.env.BLOODWRIGHT_HELPER_HOOK_RAN).toBe('yes');
      });
    }
    test('own test', () => {});
  `);
  const { stdout } = await run(root, '--workers', '2', '--executable-path', '/missing-browser');
  assert.equal(stdout.trim(), '2 passed, 0 failed, 0 skipped');
});

test('automatic worker fixtures start before beforeAll, unlike automatic test fixtures', async (t) => {
  const { path } = await spec(t, `
    import { test as base, expect } from '@playwright/test';
    const events = [];
    const test = base.extend({
      worker: [async ({}, use) => { events.push('worker'); await use(); }, { scope: 'worker', auto: true }],
      attempt: [async ({}, use) => { events.push('attempt'); await use(); }, { auto: true }],
    });
    test.beforeAll(() => expect(events).toEqual(['worker']));
    test('first', () => expect(events).toEqual(['worker', 'attempt']));
    test('second', () => expect(events).toEqual(['worker', 'attempt', 'attempt']));
  `);
  const { stdout } = await run(path, '--executable-path', '/missing-browser');
  assert.equal(stdout.trim(), '2 passed, 0 failed, 0 skipped');
});

test('fixture overrides resolve their inherited version and cache it at worker scope', async (t) => {
  const { path } = await spec(t, `
    import { test as base, expect } from '@playwright/test';
    let setups = 0;
    const parent = base.extend({
      value: [async ({}, use) => { setups++; await use('base'); }, { scope: 'worker' }],
    });
    const child = parent.extend({ value: async ({ value }, use) => { await use(value + '+child'); } });
    const test = child.extend({ value: async ({ value }, use) => { await use(value + '+test'); } });
    for (const title of ['first', 'second']) test(title, ({ value }) => {
      expect(value).toBe('base+child+test');
      expect(setups).toBe(1);
    });
    parent('parent', ({ value }) => expect(value).toBe('base'));
  `);
  const { stdout } = await run(path, '--executable-path', '/missing-browser');
  assert.equal(stdout.trim(), '3 passed, 0 failed, 0 skipped');
});

test('timed-out in-process tests and workers release live timers and stop polling', live, async (t) => {
  const { path } = await spec(t, `
    import { setInterval } from 'node:timers';
    import { test, expect } from '@playwright/test';
    test('interval', async ({ page }) => {
      setInterval(() => {}, 10);
      setTimeout(() => {}, 60_000);
      await expect(page.getByText('never')).toBeVisible({ timeout: 0 });
    });
    test('second', () => {});
  `);
  for (const workers of ['1', '2']) {
    await assert.rejects(run(path, '--workers', workers, '--executable-path', executablePath, '--timeout', '200'), error => {
      assert.equal(error.code, 1);
      assert.match(error.stderr, /Timed out after 200 ms: .*interval/);
      assert.match(error.stdout, /1 passed, 1 failed, 0 skipped/);
      return true;
    });
  }
});

test('reports collected results even when browser teardown fails', live, async (t) => {
  const { path } = await spec(t, `
    import assert from 'node:assert/strict';
    import { test } from '@playwright/test';
    import { CDPClient } from ${JSON.stringify(new URL('../direct.js', import.meta.url).href)};
    const close = CDPClient.prototype.close;
    CDPClient.prototype.close = async function () {
      await close.call(this);
      throw new Error('fixture close failed');
    };
    test('uses Chrome', async ({ page }) => assert.equal(page.url(), 'about:blank'));
    test('fails separately', () => { throw new Error('fixture test failed'); });
    test.skip('skipped', () => {});
  `);
  for (const workers of ['1', '2']) {
    await assert.rejects(run(path, '--workers', workers, '--executable-path', executablePath), error => {
      assert.equal(error.code, 1);
      assert.match(error.stdout, /1 passed, 1 failed, 1 skipped/);
      assert.match(error.stderr, /FAIL .*fails separately[\s\S]*fixture test failed/);
      assert.match(error.stderr, /bloodwright: Browser teardown failed: fixture close failed/);
      return true;
    });
  }
});

test('runner signals clean up active browsers, profiles, and forked workers', {
  ...live, skip: live.skip || (process.platform === 'win32' && 'Requires POSIX signals'),
}, async (t) => {
  const { path, root } = await spec(t, `
    import { test } from '@playwright/test';
    for (const title of ['first', 'second']) {
      test(title, async ({ page }) => {
        if (process.send) {
          process.removeAllListeners('SIGINT');
          process.removeAllListeners('SIGTERM');
        }
        console.log('ready ' + process.pid + ' ' + page.client.pid);
        setInterval(() => {}, 1000);
        await new Promise(() => {});
      });
    }
  `);
  for (const workers of [1, 2]) {
    for (const [signal, code] of [['SIGINT', 130], ['SIGTERM', 143]]) {
      const profiles = await mkdtemp(join(root, 'profiles-'));
      const child = spawn(process.execPath, [cli, 'test', path, '--workers', String(workers),
        '--executable-path', executablePath], { env: { ...process.env, TMPDIR: profiles } });
      t.after(() => child.kill('SIGKILL'));
      const timeout = AbortSignal.timeout(8_000);
      const exited = once(child, 'exit', { signal: timeout });
      void exited.catch(() => {});
      const lines = createInterface({ input: child.stdout, signal: timeout });
      const processes = new Set();
      let ready = 0;
      for await (const line of lines) {
        const match = /^ready (\d+) (\d+)$/.exec(line);
        if (!match) continue;
        processes.add(Number(match[1]));
        processes.add(Number(match[2]));
        if (++ready === workers) break;
      }
      try {
        assert.equal(ready, workers);
        assert.equal((await readdir(profiles)).filter(name => name.startsWith('bloodwright-')).length, workers);
        child.kill(signal);
        assert.deepEqual(await exited, [code, null]);
        for (const pid of processes) assert.throws(() => process.kill(pid, 0), { code: 'ESRCH' });
        assert.deepEqual((await readdir(profiles)).filter(name => name.startsWith('bloodwright-')), []);
      } finally {
        for (const pid of processes) {
          try { process.kill(pid, 'SIGKILL'); }
          catch (error) { if (error.code !== 'ESRCH') throw error; }
        }
      }
    }
  }
});

test('runner force-kills a blocked worker after the IPC shutdown grace period', {
  skip: process.platform === 'win32' && 'Requires POSIX signals',
  timeout: 10_000,
}, async (t) => {
  const { path } = await spec(t, `
    import { test } from '@playwright/test';
    test('blocked worker', () => {
      console.log('ready ' + process.pid);
      Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0);
    });
  `);
  const child = spawn(process.execPath, [cli, 'test', path, '--workers', '2']);
  t.after(() => child.kill('SIGKILL'));
  const timeout = AbortSignal.timeout(7_000);
  const exited = once(child, 'exit', { signal: timeout });
  void exited.catch(() => {});
  const lines = createInterface({ input: child.stdout, signal: timeout });
  let workerPid;
  try {
    for await (const line of lines) {
      const ready = /^ready (\d+)$/.exec(line);
      if (ready) {
        workerPid = Number(ready[1]);
        break;
      }
    }
    assert.ok(workerPid);
    child.kill('SIGTERM');
    assert.deepEqual(await exited, [143, null]);
    assert.throws(() => process.kill(workerPid, 0), { code: 'ESRCH' });
  } finally {
    if (workerPid) {
      try { process.kill(workerPid, 'SIGKILL'); }
      catch (error) { if (error.code !== 'ESRCH') throw error; }
    }
  }
});

test('runner can be interrupted while waiting for browser startup with no deadline', {
  skip: process.platform === 'win32' && 'Requires POSIX signals',
  timeout: 10_000,
}, async (t) => {
  const { path, root } = await spec(t, `
    import { test } from '@playwright/test';
    test('launches', async ({ page }) => page.title());
  `);
  const wrapper = join(root, 'wrapper');
  const marker = join(root, 'pid');
  await writeFile(wrapper, `#!/usr/bin/env node
require('node:fs').writeFileSync(process.env.BROWSER_PID_FILE, String(process.pid));
setInterval(() => {}, 1000);
`, { mode: 0o700 });
  const child = spawn(process.execPath, [cli, 'test', path, '--timeout', '0', '--executable-path', wrapper], {
    env: { ...process.env, TMPDIR: root, BROWSER_PID_FILE: marker }, stdio: 'ignore',
  });
  t.after(() => child.kill('SIGKILL'));
  const timeout = AbortSignal.timeout(6_000);
  const exited = once(child, 'exit', { signal: timeout });
  void exited.catch(() => {});
  let pid;
  try {
    while (!pid) {
      pid = Number(await readFile(marker, 'utf8').catch(error => {
        if (error.code !== 'ENOENT') throw error;
        return '';
      }));
      if (!pid) await delay(20, undefined, { signal: timeout });
    }
    assert.equal((await readdir(root)).filter(name => name.startsWith('bloodwright-')).length, 1);
    child.kill('SIGTERM');
    assert.deepEqual(await exited, [143, null]);
    assert.throws(() => process.kill(pid, 0), { code: 'ESRCH' });
    assert.deepEqual((await readdir(root)).filter(name => name.startsWith('bloodwright-')), []);
  } finally {
    if (pid) {
      try { process.kill(pid, 'SIGKILL'); }
      catch (error) { if (error.code !== 'ESRCH') throw error; }
    }
  }
});

test('multiple workers isolate browsers by default and share one Chrome with --share-browser', live, async (t) => {
  const { root } = await spec(t, `
    import { test, expect } from '@playwright/test';
    test('worker a', async ({ page }) => {
      await page.setContent('<div id="a">A</div>');
      await page.evaluate(() => { window.name = 'from-a'; });
      console.log('pid:' + page.client.pid);
      await expect(page.locator('#a')).toHaveText('A');
    });
  `, 'a.spec.ts');
  await writeFile(join(root, 'b.spec.ts'), `
    import { test, expect } from '@playwright/test';
    test('worker b', async ({ page }) => {
      await page.setContent('<div id="b">B</div>');
      expect(await page.evaluate(() => window.name)).toBe('');
      console.log('pid:' + page.client.pid);
      await expect(page.locator('#b')).toHaveText('B');
    });
  `);
  const isolated = await run(root, '--workers', '2', '--executable-path', executablePath);
  const isoPids = [...isolated.stdout.matchAll(/^pid:(\d+)$/gm)].map(m => m[1]);
  assert.equal(isoPids.length, 2);
  assert.notEqual(isoPids[0], isoPids[1], 'default --workers 2 must isolate browsers for peak speed');
  assert.match(isolated.stdout, /2 passed, 0 failed, 0 skipped/);

  const shared = await run(root, '--workers', '2', '--share-browser', '--executable-path', executablePath);
  const sharedPids = [...shared.stdout.matchAll(/^pid:(\d+)$/gm)].map(m => m[1]);
  assert.equal(sharedPids.length, 2);
  assert.equal(sharedPids[0], sharedPids[1], '--share-browser must share one Chromium process with isolated contexts');
  assert.match(shared.stdout, /2 passed, 0 failed, 0 skipped/);
});

test('v0.5.0 runner pre-warmed contexts preserve isolation across viewport/colorScheme changes and keep browser-free suites browser-free', live, async (t) => {
  const { path } = await spec(t, `
    import { test, expect } from '@playwright/test';
    test('default viewport writes storage and window.name', async ({ page }) => {
      await page.goto('data:text/html,<title>T1</title><div id="v">one</div>');
      await page.evaluate(() => { window.name = 'leaked-t1'; });
      expect(await page.evaluate(() => [innerWidth, innerHeight, matchMedia('(prefers-color-scheme: dark)').matches])).toEqual([1280, 720, false]);
    });
    test.describe('custom dark mobile viewport', () => {
      test.use({ viewport: { width: 800, height: 600 }, colorScheme: 'dark' });
      test('mismatched prewarmed context is discarded cleanly', async ({ page }) => {
        await page.goto('data:text/html,<title>T2</title><div id="v">two</div>');
        expect(await page.evaluate(() => window.name)).toBe('');
        expect(await page.evaluate(() => [innerWidth, innerHeight, matchMedia('(prefers-color-scheme: dark)').matches])).toEqual([800, 600, true]);
      });
    });
    test('returns cleanly to default viewport with fresh isolated context', async ({ page }) => {
      await page.goto('data:text/html,<title>T3</title><div id="v">three</div>');
      expect(await page.evaluate(() => window.name)).toBe('');
      expect(await page.evaluate(() => [innerWidth, innerHeight, matchMedia('(prefers-color-scheme: dark)').matches])).toEqual([1280, 720, false]);
    });
  `);
  const single = await run(path, '--workers', '1', '--executable-path', executablePath);
  assert.match(single.stdout, /3 passed, 0 failed, 0 skipped/);

  const shared = await run(path, '--workers', '2', '--share-browser', '--executable-path', executablePath);
  assert.match(shared.stdout, /3 passed, 0 failed, 0 skipped/);

  const { path: noBrowserPath } = await spec(t, `
    import { test, expect } from '@playwright/test';
    test('pure math 1', () => expect(6 * 7).toBe(42));
    test('pure math 2', () => expect('blood'.length).toBe(5));
  `, 'pure.spec.ts');
  const pureRes = await run(noBrowserPath, '--workers', '2', '--share-browser', '--executable-path', '/definitely-missing-browser');
  assert.match(pureRes.stdout, /2 passed, 0 failed, 0 skipped/);

  // Regression C1 & C2: distinct baseURLs across pre-warmed contexts + early skip during eager shared-browser launch
  const { createServer } = await import('node:http');
  const srvA = createServer((req, res) => { res.writeHead(200, { 'content-type': 'text/html' }); res.end('<title>App A</title><h1 id="app">A</h1>'); });
  const srvB = createServer((req, res) => { res.writeHead(200, { 'content-type': 'text/html' }); res.end('<title>App B</title><h1 id="app">B</h1>'); });
  await Promise.all([new Promise(r => srvA.listen(0, '127.0.0.1', r)), new Promise(r => srvB.listen(0, '127.0.0.1', r))]);
  t.after(() => { srvA.close(); srvB.close(); });
  const urlA = `http://127.0.0.1:${srvA.address().port}`;
  const urlB = `http://127.0.0.1:${srvB.address().port}`;

  const { path: c1c2Path } = await spec(t, `
    import { test, expect } from '@playwright/test';
    test.describe('early skip group', () => {
      test.beforeEach(() => { test.skip(true, 'skip before page opens'); });
      test('skipped with page arg', async ({ page }) => { await page.goto(${JSON.stringify(urlA)}); });
    });
    test.describe('app A', () => {
      test.use({ baseURL: ${JSON.stringify(urlA)} });
      test('hits A1', async ({ page }) => { await page.goto('/login'); await expect(page.locator('#app')).toHaveText('A'); });
      test('hits A2', async ({ page }) => { await page.goto('/login'); await expect(page.locator('#app')).toHaveText('A'); });
    });
    test.describe('app B', () => {
      test.use({ baseURL: ${JSON.stringify(urlB)} });
      test('hits B1', async ({ page }) => { await page.goto('/login'); await expect(page.locator('#app')).toHaveText('B'); });
      test('hits B2', async ({ page }) => { await page.goto('/login'); await expect(page.locator('#app')).toHaveText('B'); });
    });
  `, 'baseurl-race.spec.ts');
  const c1c2Res = await run(c1c2Path, '--workers', '2', '--share-browser', '--executable-path', executablePath);
  assert.match(c1c2Res.stdout, /4 passed, 0 failed, 1 skipped/);
});

test('v0.6.0 runner supports page.route, dialog events, locator.setInputFiles, and zero-rAF motion safety after goto', live, async (t) => {
  const { createServer } = await import('node:http');
  const srv = createServer((req, res) => {
    if (req.url === '/api/item') {
      res.writeHead(200, { 'content-type': 'application/json' });
      res.end('{"v":"live"}');
      return;
    }
    if (req.url === '/api/bin') {
      res.writeHead(200, { 'content-type': 'application/octet-stream' });
      res.end(Buffer.from([9, 8, 7]));
      return;
    }
    res.writeHead(200, { 'content-type': 'text/html' });
    res.end(`<!doctype html><html><body>
      <div><button id="go" onclick="window.__go=(window.__go||0)+1">Go</button></div>
      <div><button id="mov" style="position:relative;left:0" onclick="window.__movDone=window.__done">Mov</button></div>
      <div><button id="tmov" style="position:relative;left:0" onclick="window.__tmovDone=window.__tdone">TMov</button></div>
      <div><button id="dlg" onclick="window.__ans=prompt('name?','def')">Dlg</button></div>
      <div><input id="up" type="file" onchange="window.__fn=[...this.files].map(f=>f.name)"></div>
      <div id="res"></div>
      <script>
        let f = 0; window.__done = false;
        window.__runMov = () => {
          f = 0; window.__done = false;
          function tick() { f++; mov.style.left = (f * 12) + 'px'; if (f < 6) requestAnimationFrame(tick); else window.__done = true; }
          requestAnimationFrame(tick);
        };
        let tf = 0; window.__tdone = false;
        window.__runTMov = () => {
          tf = 0; window.__tdone = false;
          function ttick() { tf++; tmov.style.left = (tf * 14) + 'px'; if (tf < 5) setTimeout(ttick, 12); else window.__tdone = true; }
          setTimeout(ttick, 12);
        };
        window.__fetchItem = async () => { const r = await fetch('/api/item'); res.textContent = (await r.json()).v; };
        window.__fetchBin = async () => { const r = await fetch('/api/bin'); return [...new Uint8Array(await r.arrayBuffer())]; };
      </script>
    </body></html>`);
  });
  await new Promise(r => srv.listen(0, '127.0.0.1', r));
  t.after(() => srv.close());
  const url = `http://127.0.0.1:${srv.address().port}/`;
  const upDir = await mkdtemp(join(tmpdir(), 'bw-v060-up-'));
  t.after(() => rm(upDir, { recursive: true, force: true }));
  const { path } = await spec(t, `
    import assert from 'node:assert/strict';
    import { writeFileSync } from 'node:fs';
    import { join } from 'node:path';
    import { test, expect } from '@playwright/test';
    test('v0.6.0 runner parity', async ({ page }) => {
      // Route fallback, Uint8Array binary fulfill, RegExp unroute, and throwing handler safety
      await page.route(/\\/api\\/item$/, route => route.fulfill({ json: { v: 'fallback-mock' } }));
      await page.route('**/api/item', async route => {
        assert.equal(route.request(), route.request());
        await route.fallback();
      });
      await page.route('**/api/bin', route => route.fulfill({ body: new Uint8Array([1, 2, 3, 4]), contentType: 'application/octet-stream' }));
      await page.goto(${JSON.stringify(url)});
      await page.evaluate(() => window.__fetchItem());
      await expect(page.locator('#res')).toHaveText('fallback-mock');
      assert.deepEqual(await page.evaluate(() => window.__fetchBin()), [1, 2, 3, 4]);

      await page.unroute('**/api/item');
      await page.unroute(/\\/api\\/item$/);
      await page.unroute('**/api/bin');
      await page.evaluate(() => window.__fetchItem());
      await expect(page.locator('#res')).toHaveText('live');

      // Static click + rAF animation + chained setTimeout(12ms) animation safety after goto
      await page.locator('#go').click();
      assert.equal(await page.evaluate('window.__go'), 1);

      await page.evaluate(() => window.__runMov());
      await page.locator('#mov').click();
      assert.equal(await page.evaluate('window.__movDone'), true);

      await page.evaluate(() => window.__runTMov());
      await page.locator('#tmov').click();
      assert.equal(await page.evaluate('window.__tmovDone'), true);

      // Dialog accept + defaultValue + throwing listener does not wedge page
      page.once('dialog', async d => {
        assert.equal(d.type(), 'prompt');
        assert.equal(d.message(), 'name?');
        assert.equal(d.defaultValue(), 'def');
        await d.accept('Grace');
        await assert.rejects(() => d.dismiss(), /already handled/);
      });
      await page.locator('#dlg').click();
      assert.equal(await page.evaluate('window.__ans'), 'Grace');

      page.once('dialog', () => { throw new Error('boom-in-dialog'); });
      await page.locator('#dlg').click();
      assert.equal(await page.evaluate('window.__ans'), null);

      // Deferred dialog handling via events.once(page, 'dialog') must NOT be prematurely auto-dismissed
      const { once: evOnce } = await import('node:events');
      const clickP = page.locator('#dlg').click();
      const [deferredDlg] = await evOnce(page, 'dialog');
      await deferredDlg.accept('DeferredAda');
      await clickP;
      assert.equal(await page.evaluate('window.__ans'), 'DeferredAda');

      // setInputFiles: valid file, clear [], missing file ENOENT, multiple on single input, non-file input
      const f1 = join(${JSON.stringify(upDir)}, 'up1.txt');
      const f2 = join(${JSON.stringify(upDir)}, 'up2.txt');
      writeFileSync(f1, 'hi');
      writeFileSync(f2, 'yo');
      await page.locator('#up').setInputFiles(f1);
      assert.deepEqual(await page.evaluate('window.__fn'), ['up1.txt']);
      await page.locator('#up').setInputFiles([]);
      await assert.rejects(() => page.locator('#up').setInputFiles(join(${JSON.stringify(upDir)}, 'missing.txt')), /ENOENT/);
      await assert.rejects(() => page.locator('#up').setInputFiles([f1, f2]), /Non-multiple/);
      await assert.rejects(() => page.locator('#go').setInputFiles(f1), /not an HTMLInputElement of type file/);
      await assert.rejects(() => page.locator('#up').setInputFiles(''), TypeError);

      // v0.7.0: <input> horizontal scroll preserves zero-rAF static fast path (0 rAFs observed)
      await page.evaluate(() => {
        const inp = document.createElement('input');
        inp.id = 'tiny-in'; inp.style.width = '30px';
        document.body.appendChild(inp);
        const orig = window.requestAnimationFrame;
        window.__v7Rafs = 0;
        window.requestAnimationFrame = cb => { window.__v7Rafs++; return orig(cb); };
      });
      await page.locator('#tiny-in').type('0123456789abcdefghijklmnopqrstuvwxyz0123456789');
      await page.evaluate(() => { window.__v7Rafs = 0; });
      await page.locator('#go').click();
      assert.equal(await page.evaluate('window.__go'), 2);
      assert.equal(await page.evaluate('window.__v7Rafs'), 0);

      // v0.7.0: Mouse.click pipelined fast path preserves exact event order, button validation & dialog handling
      await page.evaluate(() => {
        const b = document.getElementById('go');
        window.__mEvs = [];
        for (const t of ['mousemove', 'mousedown', 'mouseup', 'click']) {
          b.addEventListener(t, e => window.__mEvs.push(t + ':' + e.button));
        }
      });
      const box = await page.evaluate(() => {
        const r = document.getElementById('go').getBoundingClientRect();
        return { x: r.left + r.width / 2, y: r.top + r.height / 2 };
      });
      await page.mouse.click(box.x, box.y);
      assert.deepEqual(await page.evaluate('window.__mEvs'), ['mousemove:0', 'mousedown:0', 'mouseup:0', 'click:0']);
      await assert.rejects(() => page.mouse.click(box.x, box.y, { button: null }), /Invalid parameters/i);
    });

    test.describe('v0.7.0 prewarm option mismatch & context lifecycle', () => {
      test.use({ viewport: { width: 640, height: 480 }, colorScheme: 'dark' });
      test('applies dark 640x480 despite previous default prewarm', async ({ page }) => {
        await page.goto(${JSON.stringify(url)});
        const vp = await page.evaluate(() => ({
          w: window.innerWidth, h: window.innerHeight,
          dark: window.matchMedia('(prefers-color-scheme: dark)').matches,
        }));
        assert.deepEqual(vp, { w: 640, h: 480, dark: true });
      });
    });

    test.describe('v0.7.0 viewport null & multi-page context lifecycle', () => {
      test.use({ viewport: null });
      test('handles viewport:null and context.newPage() called twice', async ({ context }) => {
        const p1 = await context.newPage();
        const p2 = await context.newPage();
        assert.notEqual(p1, p2);
        await p1.goto(${JSON.stringify(url)});
        await p2.goto(${JSON.stringify(url)});
        await expect(p1.locator('#go')).toHaveText('Go');
        await expect(p2.locator('#go')).toHaveText('Go');
      });
      test('handles context.close() without calling newPage()', async ({ context }) => {
        await context.close();
      });
    });
  `, 'v060.spec.ts');
  const res = await run(path, '--executable-path', executablePath);
  assert.match(res.stdout, /4 passed, 0 failed, 0 skipped/);
});

test('v0.8.0 runner zero-vsync click fail-closed safety, ping-pong recycling isolation & raw WS large frames', live, async (t) => {
  const { createServer } = await import('node:http');
  const srv = createServer((req, res) => {
    const u = new URL(req.url, 'http://127.0.0.1');
    if (u.pathname === '/hover-css') {
      res.writeHead(200, { 'content-type': 'text/html' });
      res.end(`<!doctype html><html><head><style>
        #veil { display: none; position: fixed; inset: 0; z-index: 9; }
        @media (hover: hover) { #wrap:hover #veil { display: block; } }
      </style></head><body>
        <div id="wrap"><button id="btn">Target</button><aside id="veil" onmousedown="window.__wrong=true"></aside></div>
      </body></html>`);
      return;
    }
    if (u.pathname === '/hover-inline') {
      res.writeHead(200, { 'content-type': 'text/html' });
      res.end(`<!doctype html><html><body>
        <button id="btn" onmouseenter="document.getElementById('veil').hidden=false">Target</button>
        <aside id="veil" hidden style="position:fixed;inset:0;z-index:9" onmousedown="window.__wrong=true"></aside>
      </body></html>`);
      return;
    }
    if (u.pathname === '/hover-dom0') {
      res.writeHead(200, { 'content-type': 'text/html' });
      res.end(`<!doctype html><html><body>
        <button id="btn">Target</button>
        <aside id="veil" hidden style="position:fixed;inset:0;z-index:9" onmousedown="window.__wrong=true"></aside>
        <script>document.getElementById('btn').onmouseover = () => { document.getElementById('veil').hidden = false; };</script>
      </body></html>`);
      return;
    }
    if (u.pathname === '/hover-import.css') {
      res.writeHead(200, { 'content-type': 'text/css' });
      res.end('#veil{display:none;position:fixed;inset:0;z-index:9}#wrap:hover #veil{display:block}');
      return;
    }
    if (u.pathname === '/hover-import') {
      res.writeHead(200, { 'content-type': 'text/html' });
      res.end(`<!doctype html><html><head><style>@import "/hover-import.css";</style></head><body>
        <div id="wrap"><button id="btn">Target</button><aside id="veil" onmousedown="window.__wrong=true"></aside></div>
      </body></html>`);
      return;
    }
    if (u.pathname === '/hover-adopted') {
      res.writeHead(200, { 'content-type': 'text/html' });
      res.end(`<!doctype html><html><body>
        <div id="wrap"><button id="btn">Target</button><aside id="veil" onmousedown="window.__wrong=true"></aside></div>
        <script>const s=new CSSStyleSheet();s.replaceSync('#veil{display:none;position:fixed;inset:0;z-index:9}#wrap:hover #veil{display:block}');document.adoptedStyleSheets=[s];</script>
      </body></html>`);
      return;
    }
    if (u.pathname === '/hover-shadow') {
      res.writeHead(200, { 'content-type': 'text/html' });
      res.end(`<!doctype html><html><body>
        <div id="host"><button id="btn">Target</button></div>
        <script>
          const sr = document.getElementById('host').attachShadow({ mode: 'open' });
          sr.innerHTML = '<style>#veil{display:none;position:fixed;inset:0;z-index:9}:host(:hover) #veil{display:block}</style><slot></slot><aside id="veil" onmousedown="window.__wrong=true"></aside>';
        </script>
      </body></html>`);
      return;
    }
    if (u.pathname === '/hover-desc-and-leave') {
      res.writeHead(200, { 'content-type': 'text/html' });
      res.end(`<!doctype html><html><body>
        <button id="prev">Prev</button>
        <button id="btn"><span id="inner">Target</span></button>
        <aside id="veil" hidden style="position:fixed;inset:0;z-index:9" onmousedown="window.__wrong=true"></aside>
        <script>
          document.getElementById('inner').onmouseenter = () => { document.getElementById('veil').hidden = false; };
        </script>
      </body></html>`);
      return;
    }
    if (u.pathname === '/hover-leave') {
      res.writeHead(200, { 'content-type': 'text/html' });
      res.end(`<!doctype html><html><body>
        <button id="prev">Prev</button>
        <button id="btn">Target</button>
        <aside id="veil" hidden style="position:fixed;inset:0;z-index:9" onmousedown="window.__wrong=true"></aside>
        <script>
          document.getElementById('prev').onmouseleave = () => { document.getElementById('veil').hidden = false; };
        </script>
      </body></html>`);
      return;
    }
    if (u.pathname === '/oopif-parent') {
      const port = srv.address().port;
      res.writeHead(200, { 'content-type': 'text/html' });
      res.end(`<!doctype html><html><body><iframe id="f" src="http://localhost:${port}/oopif-child?set=1"></iframe></body></html>`);
      return;
    }
    if (u.pathname === '/oopif-child') {
      res.writeHead(200, { 'content-type': 'text/html' });
      res.end(`<!doctype html><html><body><p id="c">child</p><script>
        if (location.search.includes('set=1')) { localStorage.setItem('oop_ls', 'LEAK'); sessionStorage.setItem('oop_ss', 'LEAK'); }
      </script></body></html>`);
      return;
    }
    if (u.pathname === '/self-close-pop') {
      res.writeHead(200, { 'content-type': 'text/html' });
      res.end(`<!doctype html><html><body><script>localStorage.setItem('pop_ls', 'LEAK'); window.close();</script></body></html>`);
      return;
    }
    if (u.pathname === '/popup') {
      res.writeHead(200, { 'content-type': 'text/html' });
      res.end('<!doctype html><html><body><p>Popup</p></body></html>');
      return;
    }
    res.writeHead(200, {
      'content-type': 'text/html',
      'set-cookie': 'srv=ok; Path=/',
    });
    res.end(`<!doctype html><html><body>
      <h1 id="p">${u.pathname}</h1>
      <button id="go" onclick="window.__clicks=(window.__clicks||0)+1">Go</button>
      <input id="cb" type="checkbox">
      <button id="open-pop" onclick="window.open('/popup','_blank')">Pop</button>
      <button id="open-self-close" onclick="window.open('http://localhost:${srv.address().port}/self-close-pop','_blank')">SelfClosePop</button>
    </body></html>`);
  });
  await new Promise(r => srv.listen(0, '127.0.0.1', r));
  t.after(() => srv.close());
  const base = `http://127.0.0.1:${srv.address().port}`;
  const altOrigin = `http://localhost:${srv.address().port}`;

  const { path } = await spec(t, `
    import assert from 'node:assert/strict';
    import { test, expect } from '@playwright/test';

    test('1. pollutes storage, cookies, IndexedDB, shadowed window.name, beforeunload, and verifies click() returns undefined + large WS frame', async ({ page }) => {
      await page.goto(${JSON.stringify(base + '/s1')});
      await page.goto(${JSON.stringify(base + '/s2')});
      assert.equal(await page.locator('#go').click(), undefined);
      assert.equal(await page.locator('#go').dblclick(), undefined);
      assert.equal(await page.locator('#go').hover(), undefined);
      await page.locator('#cb').check();
      await expect(page.locator('#cb')).toBeChecked();
      assert.equal(await page.evaluate('window.__clicks'), 3);

      // Verify raw RFC 6455 WS handles >65535-byte frames cleanly (127/126 extended length + multi-chunk)
      const big = 'X'.repeat(80_000);
      const echoed = await page.evaluate(s => s.length + ':' + s.slice(0, 4) + ':' + s.slice(-4), big);
      assert.equal(echoed, '80000:XXXX:XXXX');

      await page.evaluate(async () => {
        localStorage.setItem('ls_k', 'polluted');
        sessionStorage.setItem('ss_k', 'polluted');
        document.cookie = 'js_k=polluted; path=/';
        window.name = 'polluted-name';
        Object.defineProperty(window, 'name', { value: 'shadowed', writable: false });
        window.__leaked = 12345;
        window.onbeforeunload = () => 'stay';
        await new Promise((res, rej) => {
          const req = indexedDB.open('polluted_db', 1);
          req.onupgradeneeded = () => req.result.createObjectStore('s');
          req.onsuccess = () => {
            const tx = req.result.transaction('s', 'readwrite');
            tx.objectStore('s').put('v', 'k');
            tx.oncomplete = () => { req.result.close(); res(); };
          };
          req.onerror = () => rej(req.error);
        });
      });
    });

    test('2. recycled page sees 100% clean storage, cookies, IndexedDB, globals, shadowed window.name & history without beforeunload hang', async ({ page }) => {
      assert.equal(await page.evaluate(() => history.length), 1);
      assert.equal(await page.evaluate(() => window.name), '');
      assert.equal(await page.evaluate(() => typeof window.__leaked), 'undefined');
      await page.goto(${JSON.stringify(base + '/clean')});
      const state = await page.evaluate(async () => ({
        ls: localStorage.getItem('ls_k'),
        ss: sessionStorage.getItem('ss_k'),
        ck: document.cookie,
        name: window.name,
        leaked: typeof window.__leaked,
        ref: document.referrer,
        dbs: (await indexedDB.databases()).length,
      }));
      assert.deepEqual(state, {
        ls: null, ss: null, ck: 'srv=ok', name: '', leaked: 'undefined', ref: '', dbs: 0,
      });
    });

    test('3. all hover patterns (@media, @import, adoptedStyleSheets, Shadow DOM, inline, DOM0, descendant, onmouseleave) fail closed', async ({ page }) => {
      for (const route of ['/hover-css', '/hover-import', '/hover-adopted', '/hover-shadow', '/hover-inline', '/hover-dom0', '/hover-desc-and-leave']) {
        await page.goto(${JSON.stringify(base)} + route);
        await assert.rejects(page.locator('#btn').click({ timeout: 150 }), /element covered by <(aside|div)>/);
        assert.equal(await page.evaluate('window.__wrong'), undefined, 'must not click covered target on ' + route);
      }
      await page.goto(${JSON.stringify(base + '/hover-leave')});
      await page.locator('#prev').hover();
      await assert.rejects(page.locator('#btn').click({ timeout: 150 }), /element covered by <aside>/);
      assert.equal(await page.evaluate('window.__wrong'), undefined, 'must not click covered target on /hover-leave');
    });

    test('4. OOPIF cross-origin iframe & self-closing popup taint context and never leak storage', async ({ page }) => {
      await page.goto(${JSON.stringify(base + '/oopif-parent')});
      await page.waitForFunction(() => document.querySelector('#f') !== null);
    });

    test('5. self-closing cross-origin popup taints context', async ({ page }) => {
      await page.goto(${JSON.stringify(base + '/s5')});
      await page.locator('#open-self-close').click();
      await new Promise(r => setTimeout(r, 80));
    });

    test('6. post-OOPIF and post-popup test sees zero leaked cross-origin storage', async ({ page }) => {
      await page.goto(${JSON.stringify(altOrigin + '/oopif-child')});
      assert.deepEqual(await page.evaluate(() => [
        localStorage.getItem('oop_ls'),
        sessionStorage.getItem('oop_ss'),
        localStorage.getItem('pop_ls'),
      ]), [null, null, null]);
    });

    test('7. tainted page (addInitScript, emulateMedia, setViewportSize, popup) fails closed and never leaks', async ({ page }) => {
      await page.addInitScript(() => { window.__initLeak = 'leaked'; });
      await page.emulateMedia({ media: 'print', colorScheme: 'dark' });
      await page.setViewportSize({ width: 500, height: 400 });
      await page.goto(${JSON.stringify(base + '/taint')});
      assert.equal(await page.evaluate(() => window.__initLeak), 'leaked');
      await page.locator('#open-pop').click();
    });

    test('8. post-taint test receives pristine BrowserContext (no initScript, default screen 1280x720)', async ({ page }) => {
      await page.goto(${JSON.stringify(base + '/after-taint')});
      const state = await page.evaluate(() => ({
        initLeak: typeof window.__initLeak,
        w: window.innerWidth,
        h: window.innerHeight,
        print: window.matchMedia('print').matches,
      }));
      assert.deepEqual(state, { initLeak: 'undefined', w: 1280, h: 720, print: false });
    });

    test.describe('9. recycled page preserves test.use colorScheme/reducedMotion across emulateMedia', () => {
      test.use({ colorScheme: 'light', reducedMotion: 'reduce' });
      test('first media test', async ({ page }) => {
        await page.goto(${JSON.stringify(base + '/m1')});
      });
      test('second recycled media test keeps colorScheme after emulateMedia', async ({ page }) => {
        await page.goto(${JSON.stringify(base + '/m2')});
        await page.emulateMedia({ media: 'print' });
        assert.deepEqual(await page.evaluate(() => [
          matchMedia('(prefers-color-scheme: light)').matches,
          matchMedia('(prefers-reduced-motion: reduce)').matches,
          matchMedia('print').matches,
        ]), [true, true, true]);
      });
    });
  `, 'v080.spec.ts');

  const single = await run(path, '--workers', '1', '--executable-path', executablePath);
  assert.match(single.stdout, /10 passed, 0 failed, 0 skipped/);

  const shared = await run(path, '--workers', '2', '--share-browser', '--executable-path', executablePath);
  assert.match(shared.stdout, /10 passed, 0 failed, 0 skipped/);
});

test('v0.9.0 runner persistent isolated-world inspector, smart :hover CSS analysis, pipelined dblclick & scoped storage wipe', live, async (t) => {
  const { createServer } = await import('node:http');
  const srv = createServer((req, res) => {
    res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
    if (req.url === '/paint-hover') {
      res.end(`<!doctype html><html><head><style>
        #paint-btn { color: #111; background-color: #eee; padding: 8px 16px; }
        #paint-btn:hover { color: #fff; background-color: #c00; cursor: pointer; }
        #dbl-btn { padding: 8px 16px; }
      </style></head><body>
        <button id="paint-btn" data-testid="paint-btn" onclick="window.__paintClicks=(window.__paintClicks||0)+1">Paint Hover</button>
        <button id="dbl-btn" ondblclick="window.__dbls=(window.__dbls||0)+1">Double Click</button>
      </body></html>`);
      return;
    }
    if (req.url === '/layout-hover') {
      res.end(`<!doctype html><html><head><style>
        .row { width: 240px; height: 40px; position: relative; background: #eee; }
        .row .del { display: none; position: absolute; right: 4px; top: 4px; }
        .row:hover .del { display: block; }
        .wrap { width: 420px; height: 50px; position: relative; background: #f5f5f5; }
        #shift-btn { position: relative; left: 0; padding: 8px 16px; }
        .wrap:hover #shift-btn { left: 260px; }
        .wrap-var { width: 420px; height: 50px; position: relative; background: #f5f5f5; }
        #var-btn { padding: 8px 16px; --offset: 0px; transform: translateX(var(--offset)); }
        .wrap-var:hover #var-btn { --offset: 260px; }
        .wrap-veil { width: 200px; height: 50px; position: relative; background: #f5f5f5; }
        .wrap-veil .veil { display: none; position: absolute; inset: 0; background: rgba(0,0,0,0.2); z-index: 10; }
        .wrap-veil:hover .veil { display: block; }
        .nest-wrap { width: 200px; height: 50px; position: relative; background: #f5f5f5; }
        .nest-wrap .nveil { display: none; position: absolute; inset: 0; z-index: 10; }
        .nest-wrap:hover { color: red; .nveil { display: block; } }
        #hover-menu { width: 160px; height: 30px; background: #ddd; }
        #hover-menu:hover { height: 180px; }
        #svg-box:hover #svg-rect { fill: none; }
      </style></head><body>
        <div class="row"><button class="del" onclick="window.__delClicked=true">Del</button></div>
        <div class="wrap" style="margin-top:16px"><button id="shift-btn" onclick="window.__shiftClicked=true">Shift</button></div>
        <div class="wrap-var" style="margin-top:16px"><button id="var-btn" onclick="window.__varClicked=true">VarShift</button></div>
        <div class="wrap-veil" style="margin-top:16px"><button id="veil-btn" onclick="window.__veilClicked=true">Veiled</button><div class="veil"></div></div>
        <div class="nest-wrap" style="margin-top:16px"><button id="nest-btn" onclick="window.__nestClicked=true">Nested</button><div class="nveil"></div></div>
        <div id="hover-menu" style="margin-top:16px">Menu</div>
        <button id="after-menu" onclick="window.__afterMenuClicked=true">After Menu</button>
        <svg id="svg-box" width="80" height="40"><style>.svg-style-secret{fill:red}</style><rect id="svg-rect" width="80" height="40" fill="red" onclick="window.__svgClicked=true"/></svg>
      </body></html>`);
      return;
    }
    res.end(`<!doctype html><html><body>
      <div id="storage-page">Storage Test</div>
      <script>
        window.__writeAll = async () => {
          localStorage.setItem('k', 'leaked');
          sessionStorage.setItem('s', 'leaked');
          document.cookie = 'c=leaked; Path=/';
          const c = await caches.open('bw-test-cache');
          await c.put('/x', new Response('leaked'));
          await new Promise((resolve, reject) => {
            const req = indexedDB.open('bw-test-db', 1);
            req.onupgradeneeded = () => req.result.createObjectStore('s');
            req.onsuccess = () => {
              const tx = req.result.transaction('s', 'readwrite');
              tx.objectStore('s').put('leaked', 'k');
              tx.oncomplete = () => { req.result.close(); resolve(); };
            };
            req.onerror = () => reject(req.error);
          });
        };
        window.__readAll = async () => {
          const cacheKeys = await caches.keys();
          const idbVal = await new Promise((resolve) => {
            const req = indexedDB.open('bw-test-db', 1);
            req.onupgradeneeded = () => req.result.createObjectStore('s');
            req.onsuccess = () => {
              const tx = req.result.transaction('s', 'readonly');
              const g = tx.objectStore('s').get('k');
              g.onsuccess = () => { req.result.close(); resolve(g.result ?? null); };
              g.onerror = () => { req.result.close(); resolve(null); };
            };
            req.onerror = () => resolve(null);
          });
          return {
            ls: localStorage.getItem('k'),
            ss: sessionStorage.getItem('s'),
            cookie: document.cookie,
            cacheCount: cacheKeys.length,
            idbVal,
          };
        };
      </script>
    </body></html>`);
  });
  await new Promise(r => srv.listen(0, '127.0.0.1', r));
  t.after(() => srv.close());
  const base = `http://127.0.0.1:${srv.address().port}`;

  const { path } = await spec(t, `
    import assert from 'node:assert/strict';
    import { test, expect } from '@playwright/test';

    test('1. isolated-world inspector leaves zero page globals, paint-only :hover & pipelined dblclick work', async ({ page }) => {
      await page.goto(${JSON.stringify(base + '/paint-hover')});
      await page.getByTestId('paint-btn').click();
      await page.getByRole('button', { name: 'Double Click' }).dblclick();
      const res = await page.evaluate(() => ({
        paintClicks: window.__paintClicks,
        dbls: window.__dbls,
        bwGlobals: Object.getOwnPropertyNames(window).filter(k => k.toLowerCase().includes('bloodwright') || k.startsWith('__bw')),
      }));
      assert.deepEqual(res, { paintClicks: 1, dbls: 1, bwGlobals: [] });
    });

    test('2. layout-mutating and CSS-var :hover rules fail closed cleanly', async ({ page }) => {
      await page.goto(${JSON.stringify(base + '/layout-hover')});
      await page.locator('.row').hover();
      await page.locator('.del').click();
      assert.equal(await page.evaluate(() => window.__delClicked), true);

      // Shifting :hover and CSS-var :hover rules MUST fail closed (no pipelined press at stale coords):
      // Attempt 1 detects the hover-induced shift on hit-recheck; Attempt 2 tracks to the new position and hits!
      await page.locator('#shift-btn').click();
      assert.equal(await page.evaluate(() => window.__shiftClicked), true);
      await page.locator('#var-btn').click();
      assert.equal(await page.evaluate(() => window.__varClicked), true);
      // Hover-triggered full overlay & CSS Nesting :hover overlay block clicks cleanly!
      await assert.rejects(() => page.locator('#veil-btn').click({ timeout: 250 }), /Timed out|intercepted|covered/i);
      assert.equal(await page.evaluate(() => window.__veilClicked ?? false), false);
      await assert.rejects(() => page.locator('#nest-btn').click({ timeout: 250 }), /Timed out|intercepted|covered/i);
      assert.equal(await page.evaluate(() => window.__nestClicked ?? false), false);
      // Un-hovering an expanded #hover-menu above #after-menu must NOT miss #after-menu!
      await page.locator('#hover-menu').hover();
      await page.locator('#after-menu').click();
      assert.equal(await page.evaluate(() => window.__afterMenuClicked), true);
      // SVG fill:none on :hover changes visiblePainted hit-testing -> must fail closed!
      await assert.rejects(() => page.locator('#svg-rect').click({ timeout: 250 }), /Timed out|intercepted|covered/i);
      assert.equal(await page.evaluate(() => window.__svgClicked ?? false), false);
      // Prototype key in getByRole and SVG lowercase <style> in getByText
      assert.equal(await page.getByRole('toString').count(), 0);
      assert.equal(await page.getByText('.svg-style-secret').count(), 0);
    });

    test('3. writes localStorage, sessionStorage, cookies, CacheStorage and IndexedDB', async ({ page }) => {
      await page.goto(${JSON.stringify(base + '/storage')});
      await page.evaluate(() => window.__writeAll());
      const after = await page.evaluate(() => window.__readAll());
      assert.equal(after.ls, 'leaked');
      assert.equal(after.ss, 'leaked');
      assert.match(after.cookie, /c=leaked/);
      assert.equal(after.cacheCount, 1);
      assert.equal(after.idbVal, 'leaked');
    });

    test('4. recycled page sees zero leaked storage across all storage types', async ({ page }) => {
      await page.goto(${JSON.stringify(base + '/storage')});
      const clean = await page.evaluate(() => window.__readAll());
      assert.deepEqual(clean, { ls: null, ss: null, cookie: '', cacheCount: 0, idbVal: null });
    });
  `, 'v090.spec.ts');

  const single = await run(path, '--workers', '1', '--executable-path', executablePath);
  assert.match(single.stdout, /4 passed, 0 failed, 0 skipped/);

  const shared = await run(path, '--workers', '2', '--share-browser', '--executable-path', executablePath);
  assert.match(shared.stdout, /4 passed, 0 failed, 0 skipped/);
});

test('v0.10.0 runner --threads browser-free parity: worker fixtures, skip, failures, uncaught throws (Error & primitive), and CLI validation', async (t) => {
  // 1. Browser-free fast path + test.skip + test.extend worker fixture
  const { path: purePath } = await spec(t, `
    import { isMainThread } from 'node:worker_threads';
    import { test as base, expect } from '@playwright/test';
    const test = base.extend({
      workerVal: [async ({}, use) => { await use('w-ok'); }, { scope: 'worker' }],
    });
    test('pure thread 1', ({ workerVal }) => { expect(isMainThread).toBe(false); expect(workerVal).toBe('w-ok'); });
    test('pure thread 2', ({ workerVal }) => { expect(isMainThread).toBe(false); expect(workerVal).toBe('w-ok'); });
    test('skipped thread', () => { test.skip(true, 'nope'); });
  `, 'pure-threads.spec.ts');
  const pureRes = await run(purePath, '--workers', '2', '--share-browser', '--threads', '--executable-path', '/definitely-missing-browser');
  assert.match(pureRes.stdout, /2 passed, 0 failed, 1 skipped/);

  // 2. Assertion failures report cleanly with exit code 1
  const { path: failPath } = await spec(t, `
    import { test, expect } from '@playwright/test';
    test('pass one', () => expect(1).toBe(1));
    test('fail one', () => expect(1).toBe(2));
  `, 'fail-threads.spec.ts');
  const failRes = await run(failPath, '--workers', '2', '--threads', '--executable-path', '/definitely-missing-browser').catch(e => e);
  assert.equal(failRes.code, 1);
  assert.match(failRes.stdout, /1 passed, 1 failed, 0 skipped/);
  assert.match(failRes.stderr, /FAIL .*fail one/);

  // 3. Uncaught non-Error throw in worker thread must NOT crash cli.js with TypeError
  const { path: primPath } = await spec(t, `
    import { test } from '@playwright/test';
    test('prim throw', async () => {
      setTimeout(() => { throw 'oops_primitive'; }, 10);
      await new Promise(r => setTimeout(r, 200));
    });
    test('sibling', () => {});
  `, 'prim-threads.spec.ts');
  const primRes = await run(primPath, '--workers', '2', '--threads', '--executable-path', '/definitely-missing-browser').catch(e => e);
  assert.equal(primRes.code, 1);
  assert.match(primRes.stderr, /oops_primitive/);
  assert.doesNotMatch(primRes.stderr, /Cannot read properties of undefined/);

  // 4. Uncaught Error in worker thread preserves stack trace on stderr
  const { path: errPath } = await spec(t, `
    import { test } from '@playwright/test';
    test('uncaught err', async () => {
      setTimeout(() => { throw new Error('BOOM_THREAD_STACK'); }, 10);
      await new Promise(r => setTimeout(r, 200));
    });
    test('sibling', () => {});
  `, 'err-threads.spec.ts');
  const errRes = await run(errPath, '--workers', '2', '--threads', '--executable-path', '/definitely-missing-browser').catch(e => e);
  assert.equal(errRes.code, 1);
  assert.match(errRes.stderr, /BOOM_THREAD_STACK/);
  assert.match(errRes.stderr, /err-threads\.spec\.ts/);

  // 5. CLI rejects --threads on non-test subcommands
  const badFlag = await exec(process.execPath, [cli, 'open', 'https://example.com', '--threads']).catch(e => e);
  assert.equal(badFlag.code, 1);
  assert.match(badFlag.stderr, /--threads is not valid for open/);
});

test('v0.10.0 runner --threads mode executes in worker_threads with Chrome isolation and --share-browser', live, async (t) => {
  const { root } = await spec(t, `
    import { isMainThread, threadId } from 'node:worker_threads';
    import { test, expect } from '@playwright/test';
    test('thread worker a', async ({ page }) => {
      expect(isMainThread).toBe(false);
      await page.setContent('<div id="a">A</div>');
      await page.evaluate(() => { window.name = 'from-thread-a'; });
      console.log('tid:' + threadId + ' pid:' + page.client.pid);
      await expect(page.locator('#a')).toHaveText('A');
    });
  `, 'ta.spec.ts');
  await writeFile(join(root, 'tb.spec.ts'), `
    import { isMainThread, threadId } from 'node:worker_threads';
    import { test, expect } from '@playwright/test';
    test('thread worker b', async ({ page }) => {
      expect(isMainThread).toBe(false);
      await page.setContent('<div id="b">B</div>');
      expect(await page.evaluate(() => window.name)).toBe('');
      console.log('tid:' + threadId + ' pid:' + page.client.pid);
      await expect(page.locator('#b')).toHaveText('B');
    });
  `);

  // 1. --threads --share-browser: runs in two distinct worker threads sharing 1 Chrome with isolated BrowserContexts
  const shared = await run(root, '--workers', '2', '--share-browser', '--threads', '--executable-path', executablePath);
  const sharedMatches = [...shared.stdout.matchAll(/^tid:(\d+) pid:(\d+)$/gm)];
  assert.equal(sharedMatches.length, 2);
  assert.notEqual(sharedMatches[0][1], sharedMatches[1][1], '--threads must run across distinct worker threads');
  assert.equal(sharedMatches[0][2], sharedMatches[1][2], '--threads --share-browser must share one Chrome process');
  assert.match(shared.stdout, /2 passed, 0 failed, 0 skipped/);

  // 2. --threads without --share-browser: isolated browsers per worker thread
  const isolated = await run(root, '--workers', '2', '--threads', '--executable-path', executablePath);
  const isoMatches = [...isolated.stdout.matchAll(/^tid:(\d+) pid:(\d+)$/gm)];
  assert.equal(isoMatches.length, 2);
  assert.notEqual(isoMatches[0][2], isoMatches[1][2], '--threads without --share-browser must isolate browsers');
  assert.match(isolated.stdout, /2 passed, 0 failed, 0 skipped/);
});

test('v0.11.0 runner --in-process executes concurrently in one Node process over a single shared Chrome with full isolation', live, async (t) => {
  const { root } = await spec(t, `
    import { isMainThread, threadId } from 'node:worker_threads';
    import { test, expect } from '@playwright/test';
    test('inproc a', async ({ page }) => {
      expect(isMainThread).toBe(true);
      expect(threadId).toBe(0);
      await page.setContent('<div id="a">InProc-A</div>');
      await page.evaluate(() => { window.name = 'from-inproc-a'; });
      console.log('node:' + process.pid + ' chrome:' + page.client.pid);
      await expect(page.locator('#a')).toHaveText('InProc-A');
    });
    test('inproc a2', async ({ page }) => {
      await page.setContent('<button id="b" onclick="this.textContent=\\'done\\'">go</button>');
      expect(await page.evaluate(() => window.name)).toBe('');
      await page.locator('#b').click();
      await expect(page.locator('#b')).toHaveText('done');
    });
  `, 'ip-a.spec.ts');
  await writeFile(join(root, 'ip-b.spec.ts'), `
    import { isMainThread, threadId } from 'node:worker_threads';
    import { test, expect } from '@playwright/test';
    test.describe.serial('serial group', () => {
      let seq = 0;
      test.beforeAll(() => { seq = 10; });
      test('inproc b1', async ({ page }) => {
        expect(isMainThread).toBe(true);
        expect(threadId).toBe(0);
        seq += 1;
        expect(seq).toBe(11);
        await page.setContent('<div id="b">InProc-B</div>');
        expect(await page.evaluate(() => window.name)).toBe('');
        console.log('node:' + process.pid + ' chrome:' + page.client.pid);
        await expect(page.locator('#b')).toHaveText('InProc-B');
      });
      test('inproc b2', () => {
        seq += 1;
        expect(seq).toBe(12);
      });
    });
  `);

  // 1. --in-process shares one Node PID and one Chrome PID while isolating BrowserContexts & serial suites
  const res = await run(root, '--workers', '2', '--in-process', '--executable-path', executablePath);
  assert.match(res.stdout, /4 passed, 0 failed, 0 skipped/);
  const matches = [...res.stdout.matchAll(/^node:(\d+) chrome:(\d+)$/gm)];
  assert.equal(matches.length, 2);
  assert.equal(matches[0][1], matches[1][1], '--in-process must stay in one Node process');
  assert.equal(matches[0][2], matches[1][2], '--in-process must share one Chrome by default');

  // 2. --in-process --isolate-browsers launches separate Chrome instances per slot
  const iso = await run(root, '--workers', '2', '--in-process', '--isolate-browsers', '--executable-path', executablePath);
  assert.match(iso.stdout, /4 passed, 0 failed, 0 skipped/);
  const isoMatches = [...iso.stdout.matchAll(/^node:(\d+) chrome:(\d+)$/gm)];
  assert.equal(isoMatches.length, 2);
  assert.equal(isoMatches[0][1], isoMatches[1][1]);
  assert.notEqual(isoMatches[0][2], isoMatches[1][2], '--in-process --isolate-browsers must isolate Chrome processes');

  // 3. CLI rejects v0.11.0 test-only flags on non-test commands
  for (const flag of ['--in-process', '--daemon', '--daemon-stop', '--daemon-status']) {
    const bad = await exec(process.execPath, [cli, 'open', 'https://example.com', flag]).catch(e => e);
    assert.equal(bad.code, 1);
    assert.match(bad.stderr, new RegExp(flag + ' is not valid for open'));
  }
});

test('v0.11.0 runner --daemon keeps Node & Chrome warm across runs, cache-busts edited specs/helpers, isolates storage, and stops cleanly', live, async (t) => {
  const daemonDir = await mkdtemp(join(tmpdir(), 'bw-v011-td-'));
  t.after(async () => {
    await exec(process.execPath, [cli, '--daemon-dir', daemonDir, 'test', '--daemon-stop']).catch(() => {});
    await rm(daemonDir, { recursive: true, force: true }).catch(() => {});
  });

  const srv = createServer((req, res) => {
    res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
    res.end('<!doctype html><html><body><h1 id="t">DaemonPage</h1><button id="btn" onclick="localStorage.setItem(\'k\',\'dirty\');this.textContent=\'clicked\'">click</button></body></html>');
  });
  await new Promise(r => srv.listen(0, '127.0.0.1', r));
  t.after(() => srv.close());
  const base = `http://127.0.0.1:${srv.address().port}`;

  const { root } = await spec(t, `
    import { test, expect } from '@playwright/test';
    import { label } from './helper.ts';
    test('daemon run', async ({ page }) => {
      await page.goto(${JSON.stringify(base)});
      expect(await page.evaluate(() => localStorage.getItem('k'))).toBeNull();
      await page.locator('#btn').click();
      await expect(page.locator('#btn')).toHaveText('clicked');
      console.log('HELPER:' + label + ' CHROME:' + page.client.pid);
    });
  `, 'daemon-a.spec.ts');
  await writeFile(join(root, 'helper.ts'), 'export const label: string = "v1";\n');

  // 1. First run boots the warm test daemon
  const run1 = await exec(process.execPath, [cli, '--daemon-dir', daemonDir, 'test', root, '--workers', '2', '--daemon', '--executable-path', executablePath]);
  assert.match(run1.stdout, /1 passed, 0 failed, 0 skipped/);
  assert.match(run1.stdout, /HELPER:v1 CHROME:(\d+)/);
  const chrome1 = /CHROME:(\d+)/.exec(run1.stdout)[1];

  // 2. --daemon-status reports running daemon with runsServed=1
  const st1 = JSON.parse((await exec(process.execPath, [cli, '--daemon-dir', daemonDir, '--json', 'test', '--daemon-status'])).stdout);
  assert.equal(st1.running, true);
  assert.equal(st1.runsServed, 1);

  // 3. Edit relative helper.ts between runs -> cache-busting reloads helper.ts AND reuses the SAME warm Chrome PID with ZERO leaked localStorage!
  await writeFile(join(root, 'helper.ts'), 'export const label: string = "v2";\n');
  const run2 = await exec(process.execPath, [cli, '--daemon-dir', daemonDir, 'test', root, '--workers', '2', '--daemon', '--executable-path', executablePath]);
  assert.match(run2.stdout, /1 passed, 0 failed, 0 skipped/);
  assert.match(run2.stdout, /HELPER:v2 CHROME:(\d+)/);
  const chrome2 = /CHROME:(\d+)/.exec(run2.stdout)[1];
  assert.equal(chrome2, chrome1, '--daemon must reuse the warm Chrome process across runs');

  // 4. --daemon-stop shuts down cleanly and --daemon-status reports running=false
  const stopped = JSON.parse((await exec(process.execPath, [cli, '--daemon-dir', daemonDir, '--json', 'test', '--daemon-stop'])).stdout);
  assert.equal(stopped.stopped, true);
  const stAfter = JSON.parse((await exec(process.execPath, [cli, '--daemon-dir', daemonDir, '--json', 'test', '--daemon-status'])).stdout);
  assert.equal(stAfter.running, false);
});
