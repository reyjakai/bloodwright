import assert from 'node:assert/strict';
import { execFile } from 'node:child_process';
import { mkdtemp, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { test } from 'node:test';
import { fileURLToPath } from 'node:url';
import { promisify } from 'node:util';
import { expect } from 'bloodwright-core/runner';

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
    assert.deepEqual(await runTests(paths), { passed: 0, failed: 0, skipped: 1 });
    await assert.rejects(runTests(paths), /one run per process/);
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

test('multiple workers balance whole files and import only their assignments', async (t) => {
  const source = (file, count) => `
    import { test, expect } from '@playwright/test';
    const file = ${JSON.stringify(file)};
    const report = (event, index) => console.log(event + ':' + file + ':' + index);
    if (process.send) report('import', process.pid);
    test.beforeAll(({}, info) => report('before', info.workerIndex));
    test.afterAll(({}, info) => report('after', info.workerIndex));
    for (let i = 0; i < ${count}; i++) test('test ' + i, ({}, info) => {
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
