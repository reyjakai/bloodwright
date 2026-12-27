import { expect, test } from 'bloodwright-core/test';

test('runs fixtures against a Bloodwright-launched browser', async ({ browser, page }) => {
  const cdp = await browser.newBrowserCDPSession();
  const { processInfo } = await cdp.send('SystemInfo.getProcessInfo');
  if (process.platform === 'linux') {
    const { readFile } = await import('node:fs/promises');
    const pid = processInfo.find(entry => entry.type === 'browser').id;
    expect(await readFile('/proc/' + pid + '/cmdline', 'utf8')).toMatch(/--user-data-dir=[^\0]*bloodwright-[^]*--lang=en-US/);
  }
  await page.goto('/');
  await expect(page.getByRole('heading')).toHaveText('Runner');
});
