import { expect, test } from 'bloodwright-core/test';

test.use({
  reuseContext: true,
  launchOptions: { proxy: { server: process.env.BLOODWRIGHT_RUNNER_PROXY_URL, username: 'user', password: 'pass' } },
});

test('applies launch proxy credentials to a reused context', async ({ page }) => {
  await page.goto('http://proxied.invalid/');
  await expect(page.getByRole('heading')).toHaveText('Proxied user:pass');
});
