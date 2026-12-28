import assert from 'node:assert/strict';
import { test } from 'node:test';
import { firefox } from '../index.js';

const executablePath = process.env.BLOODWRIGHT_TEST_BIDI;

test('firefox export launches a WebDriver BiDi browser', {
  skip: !executablePath && 'Set BLOODWRIGHT_TEST_BIDI to a WebDriver BiDi browser for live BiDi tests', timeout: 30_000,
}, async () => {
  const browser = await firefox.launch({ channel: 'moz-firefox', executablePath });
  try {
    const page = await browser.newPage();
    await page.setContent('<title>BiDi</title><button onclick="this.textContent = \'Done\'">Go</button>');
    await page.getByRole('button', { name: 'Go' }).click();
    assert.equal(await page.title(), 'BiDi');
    assert.equal(await page.locator('button').textContent(), 'Done');
  } finally {
    await browser.close();
  }
});
