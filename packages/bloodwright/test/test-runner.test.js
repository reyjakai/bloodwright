import assert from 'node:assert/strict';
import { execFile } from 'node:child_process';
import { mkdtemp, readdir, rm } from 'node:fs/promises';
import { createRequire } from 'node:module';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { test } from 'node:test';
import { fileURLToPath } from 'node:url';
import { promisify } from 'node:util';
import { startProxy } from './fixtures/proxy.js';

const executablePath = process.env.BLOODWRIGHT_TEST_CHROME;
const cli = createRequire(import.meta.url).resolve('@playwright/test/cli');
const config = fileURLToPath(new URL('./fixtures/runner/playwright.config.js', import.meta.url));

test('bloodwright-core/test runs a Playwright Test project with traces and screenshots', {
  skip: !executablePath && 'Set BLOODWRIGHT_TEST_CHROME for live Chrome tests', timeout: 90_000,
}, async (t) => {
  const output = await mkdtemp(join(tmpdir(), 'bloodwright-runner-'));
  t.after(() => rm(output, { recursive: true, force: true }));
  const env = {
    ...process.env, BLOODWRIGHT_RUNNER_OUTPUT: output, BLOODWRIGHT_RUNNER_BASE_URL: await startProxy(t),
    BLOODWRIGHT_RUNNER_PROXY_URL: await startProxy(t, { requireAuth: true }),
  };
  delete env.NODE_TEST_CONTEXT;
  const { stdout } = await promisify(execFile)(process.execPath, [cli, 'test', '-c', config], { env })
    .catch(error => assert.fail(error.stdout + error.stderr));
  assert.match(stdout, /4 passed/);
  const files = await readdir(output, { recursive: true });
  assert.ok(files.some(file => file.endsWith('trace.zip')), 'trace recorded');
  assert.ok(files.some(file => file.endsWith('.png')), 'screenshot recorded');
});
