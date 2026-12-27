import { expect, test } from 'bloodwright-core/test';

test.use({
  launchOptions: { proxy: { server: 'http://127.0.0.1:9' } },
  proxy: { server: process.env.BLOODWRIGHT_RUNNER_BASE_URL },
});

test('overrides the launch proxy', async ({ page }) => {
  await page.goto('http://proxied.invalid/');
  await expect(page.getByRole('heading')).toHaveText('Proxied anonymous');
});
