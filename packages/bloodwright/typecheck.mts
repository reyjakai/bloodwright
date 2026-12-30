import { chromium, devices, type Browser } from 'bloodwright-core';
import { expect, test } from 'bloodwright-core/test';
import { ensureDaemon, getDaemonStatus, sendDaemonRequest, startDaemonServer, stopDaemon } from 'bloodwright-core/daemon';
import { connectDirect, launchDirect } from 'bloodwright-core/direct';
import { createMcpServer, startMcpServer, type McpOptions } from 'bloodwright-core/mcp';
import { expect as fastExpect, runTests, test as fastTest, type Page, type TestInfo } from 'bloodwright-core/runner';
import { SessionManager, type SessionSnapshot } from 'bloodwright-core/session';
import { diffSnapshots, formatAriaTree, parseRef } from 'bloodwright-core/snapshot';

export async function check(endpoint: string): Promise<Browser> {
  const cdp = await connectDirect(endpoint);
  await cdp.send<{ product: string }>('Browser.getVersion');
  cdp.on('event', (event) => event.method.toUpperCase());
  await cdp.close();
  const local = await launchDirect({ engine: 'chromium', lowMemory: false, transport: 'websocket' });
  await local.close();
  const browser = await chromium.launch({ cdpUrl: endpoint });
  await browser.newContext(devices['Desktop Chrome']);
  return browser;
}

export async function checkSession(daemonDir: string, url: string): Promise<SessionSnapshot> {
  const manager = new SessionManager();
  await manager.open({ url, engine: 'chromium' });
  const snapshot = await manager.snapshot({ diff: true });
  await manager.closeAll();
  const initial = formatAriaTree([]).lines;
  diffSnapshots(initial, snapshot.text.split('\n'));
  const ref: string | null = parseRef('@e1');
  const server = await startDaemonServer({ daemonDir, idleTimeoutMs: 0 });
  await getDaemonStatus({ daemonDir });
  await ensureDaemon({ daemonDir });
  const result = await sendDaemonRequest<SessionSnapshot>('snapshot', { ref }, { daemonDir });
  await stopDaemon({ daemonDir });
  await server.stop();
  return result;
}

export async function checkMcp(options: McpOptions, listen = false): Promise<void> {
  const server = listen ? startMcpServer(options) : createMcpServer(options);
  await server.close();
  await server.closed;
}

export async function checkLaunchOptions(): Promise<void> {
  const browser = await chromium.launch({
    channel: 'chrome', chromiumSandbox: false, ignoreDefaultArgs: ['--disable-sync'], downloadsPath: 'downloads',
    proxy: { server: 'http://127.0.0.1:8000', bypass: '.example.com', username: 'user', password: 'pass' },
  });
  await browser.close();
}

export async function checkRunner(paths: string[]): Promise<number> {
  return (await runTests(paths, { workers: 2, headless: true })).failed;
}

fastTest.describe('lightweight runner types', () => {
  fastTest.use({ viewport: null });
  fastTest.beforeEach(async ({ page }: { page: Page }) => {
    await page.setContent('<button>Run</button>');
  });
  fastTest('types', async ({ page }) => {
    await fastExpect(page.getByRole('button', { name: /Run/ }).first()).not.toBeDisabled();
    fastExpect(await page.evaluate(n => n + 1, 1)).toBe(2);
    await page.keyboard.press('Tab');
    const { result } = await page.send<{ result: { value: string } }>('Runtime.evaluate', { expression: 'document.title' });
    fastExpect(result.value.trim()).toBe('');
    await page.route('**/api/*', async (route, request) => {
      if (request.method() === 'GET') await route.fulfill({ json: { ok: true } });
      else await route.fallback();
    });
    await page.unroute('**/api/*');
    const onDlg = async (d: { accept(text?: string): Promise<void>; message(): string }) => { await d.accept(d.message()); };
    page.on('dialog', onDlg);
    page.off('dialog', onDlg);
    await page.locator('input[type=file]').setInputFiles(['a.txt'] as const);
    await page.reload({ timeout: 1_000 });
  });
});

test.use({ bloodwright: { engine: 'chromium', lowMemory: false }, channel: 'chrome' });

const extended = fastTest.extend<{ cart: number[] }, { worker: number }>({
  worker: [async ({}, use, info) => { await use(info.workerIndex); }, { scope: 'worker' }],
  cart: async ({ worker }, use) => { await use([worker]); },
});
extended.afterAll(({ worker }, info: TestInfo) => {
  fastExpect(worker).toBe(info.parallelIndex);
});
extended('extended types', ({ cart }, info) => {
  fastExpect(cart[0]).toBe(info.workerIndex);
  fastExpect(info.titlePath.at(-1)).toBe(info.title);
});

test('types', async ({ page, browser }) => {
  await expect(page.getByRole('button')).toBeVisible();
  await browser.close();
});
