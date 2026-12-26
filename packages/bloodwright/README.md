# bloodwright-core

Browser-agnostic, low-resource Playwright drop-in for Chrome, Chromium, Edge, Brave, [Blood Browser](https://github.com/context-dot-dev/blood-browser), or any CDP-compatible browser.

**Status: pre-alpha.** Bloodwright reuses Playwright over CDP, so you keep Playwright's locators and assertions, subject to your browser's support. Full Playwright parity has not been established.

## Install

Requires Node.js 22.4+ and an installed CDP-compatible browser.

```sh
npm install bloodwright-core
```

## Use

```ts
import { chromium } from 'bloodwright-core';

const browser = await chromium.launch({ engine: 'chromium' });
const page = await browser.newPage();
await page.goto('https://example.com');
await browser.close();
```

Omit `engine` to auto-detect a browser (Blood Browser first, then Chrome, Chromium, Edge, or Brave), set `executablePath` to select a binary, or pass `cdpUrl` to attach to a running browser.

For raw CDP without Playwright:

```ts
import { connectDirect } from 'bloodwright-core/direct';

const cdp = await connectDirect(cdpUrl);
try {
  console.log(await cdp.send('Browser.getVersion'));
} finally {
  await cdp.close();
}
```

See the [migration guide](https://github.com/raihankhan-rk/bloodwright/blob/main/docs/MIGRATION.md) and the [repository](https://github.com/raihankhan-rk/bloodwright) for more. Licensed under Apache 2.0.
