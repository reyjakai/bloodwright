# Migrate from Playwright

Choose a path based on whether you want to use a locally installed browser, attach to an existing one, or try raw CDP. The Playwright SDK examples change one or two startup lines and assume your usual test setup. Compatibility depends on the selected browser's CDP and web-platform behavior.

## Install

Install the JavaScript / TypeScript package from npm (Node.js 22.4+):

```sh
npm install bloodwright-core
```

The Python package is not published yet. For Python 3.10+, install `python -m pip install './python[playwright]'` from a checkout. Omit the `[playwright]` extra if you only need the Python direct CDP client.

## Install from source

To try unreleased JavaScript changes, pack the package from a checkout with `npm pack ./packages/bloodwright`, then install the resulting tarball in your application with `npm install /path/to/bloodwright-core-<version>.tgz`.

## 1. Attach over CDP

Supply the HTTP discovery or WebSocket URL of an existing CDP-compatible browser instead of launching one. For example, Blood Browser can expose one with `blood-browser serve --cdp`. Keep debugging endpoints private and use trusted endpoints only.

| Binding | Startup line |
| --- | --- |
| JS/TS | `const browser = await chromium.connectOverCDP(cdpUrl);` |
| Python (sync) | `browser = p.chromium.connect_over_cdp(cdp_url)` |
| Java | `Browser browser = playwright.chromium().connectOverCDP(cdpUrl);` |
| .NET | `var browser = await playwright.Chromium.ConnectOverCDPAsync(cdpUrl);` |

## 2. Override the executable

Keep Playwright's Chromium launcher and point it at an installed Chromium-family executable. This path depends on the executable supporting Playwright's Chromium launch flags and pipe transport; a browser that only exposes CDP over WebSocket should use option 1 or 3.

| Binding | Startup line |
| --- | --- |
| JS/TS | `const browser = await chromium.launch({ executablePath: browserPath });` |
| Python (sync) | `browser = p.chromium.launch(executable_path=browser_path)` |
| Java | `Browser browser = playwright.chromium().launch(new BrowserType.LaunchOptions().setExecutablePath(java.nio.file.Paths.get(browserPath)));` |
| .NET | `var browser = await playwright.Chromium.LaunchAsync(new() { ExecutablePath = browserPath });` |

## 3. Swap the package import

| Binding | Import change |
| --- | --- |
| JS/TS | `import { chromium } from 'bloodwright-core';` |
| Python (sync) | `from bloodwright.sync_api import sync_playwright` |
| Python (async) | `from bloodwright.async_api import async_playwright` |
| Java and .NET | Use the stock bindings and connect over CDP or override the executable. |

In `chromium.launch`, set `engine` to `'auto'` (default), `'blood'`, or `'chromium'`. Without an override, auto mode looks for Blood Browser first, then Chrome, Chromium, Edge, or Brave on PATH. Set `executablePath` / `executable_path` or `BLOODWRIGHT_BROWSER_PATH` to use a different binary. Pass `cdpUrl` / `cdp_url` to attach to an existing browser instead; closing that connection does not shut down the remote browser. A browser started by Bloodwright uses a temporary profile and stops when you close it.

By default, local Chromium-family launches disable background networking, component updates, sync, Chrome's built-in component extensions, and Chromium's field-trial test config. Set `lowMemory: false` / `low_memory=False` to opt out. Extensions you load through `args` are unaffected.

A managed Chromium-family browser starts without a window or page, as with stock Playwright, unless `args` includes a URL or `--app=`, so raw CDP clients create their own with `Target.createTarget`. It also exits if the process that launched it dies (in Python, this requires `bash` on Linux or macOS). See [compatibility limits](#compatibility-limits) before migrating startup options beyond those shown here.

## 4. Use the Playwright protocol — planned (Phase 4)

With a compatible Bloodwright Playwright-protocol server, Playwright Test (JS/TS) would use `PW_TEST_CONNECT_WS_ENDPOINT="$ws_url" npx playwright test` without a test-code change. Set `ws_url` to the server's WebSocket endpoint. Other clients would replace their launch with the appropriate stock Playwright call:

| Binding | Startup line |
| --- | --- |
| JS/TS | `const browser = await chromium.connect(wsUrl);` |
| Python (sync) | `browser = p.chromium.connect(ws_url)` |
| Java | `Browser browser = playwright.chromium().connect(wsUrl);` |
| .NET | `var browser = await playwright.Chromium.ConnectAsync(wsUrl);` |

The Playwright-protocol endpoint is **not** a CDP URL. Match the Playwright client and server protocol versions; this repository does not yet ship a server.

## Run raw CDP without Playwright

Use these clients when you need protocol commands rather than Playwright APIs such as locators. Both support a local launch or an attach; a direct attach accepts a WebSocket or HTTP discovery URL. The direct clients do not accept custom request headers.

```ts
import { connectDirect } from 'bloodwright-core/direct';
const cdp = await connectDirect(cdpUrl);
try {
  console.log(await cdp.send('Browser.getVersion'));
} finally {
  await cdp.close();
}
```

```python
from bloodwright import connect_direct

with connect_direct(cdp_url) as cdp:
    print(cdp.send("Browser.getVersion"))
```

For local launch, use `launchDirect` / `launch_direct` with the same browser selection options. The JavaScript client emits `event` for CDP events. The synchronous Python client queues events received while waiting for a command. Both Python entry points accept `max_events` (default 256); when the queue fills, it keeps the newest events and increments `client.dropped_events`. Set `max_events=0` to count events without retaining them.

## Compatibility limits

- The managed launcher supports `headless`, `args`, `env`, `timeout`, and the browser selection options above. Other Playwright-specific launch options and persistent contexts are not managed by Bloodwright. Playwright's JavaScript Firefox and WebKit exports (and Python binding equivalents) remain stock Playwright.
- CDP attachment has lower fidelity than Playwright's native protocol. Stock Playwright supplies the locator, waiting, and assertion logic, but results still depend on the chosen browser's behavior and CDP coverage. Live CI exercises Chrome; validate your own flows on other browsers before switching.
- Review the [security limitations](../SECURITY.md) and [parity roadmap](ARCHITECTURE.md).
