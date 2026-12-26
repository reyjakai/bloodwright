# Migrate from Playwright

Bloodwright is a Phase 1 scaffold. The first two paths below use **stock Playwright and upstream Blood Browser**; the remaining paths are planned. These recipes change one or two startup lines, not the rest of the test. They assume your usual Playwright setup and, where needed, an endpoint URL or an absolute executable path.

## 1. Attach to Blood Browser over CDP — try today

Start Blood Browser with `blood-browser serve --cdp` and supply the advertised WebSocket URL in place of the launch call.

| Binding | Startup line |
| --- | --- |
| JS/TS | `const browser = await chromium.connectOverCDP(cdpUrl);` |
| Python (sync) | `browser = p.chromium.connect_over_cdp(cdp_url)` |
| Java | `Browser browser = playwright.chromium().connectOverCDP(cdpUrl);` |
| .NET | `var browser = await playwright.Chromium.ConnectOverCDPAsync(cdpUrl);` |

## 2. Override the executable — try today

Keep Playwright's Chromium launcher and point it at the installed Blood Browser binary.

| Binding | Startup line |
| --- | --- |
| JS/TS | `const browser = await chromium.launch({ executablePath: bloodBrowserPath });` |
| Python (sync) | `browser = p.chromium.launch(executable_path=blood_browser_path)` |
| Java | `Browser browser = playwright.chromium().launch(new BrowserType.LaunchOptions().setExecutablePath(java.nio.file.Paths.get(bloodBrowserPath)));` |
| .NET | `var browser = await playwright.Chromium.LaunchAsync(new() { ExecutablePath = bloodBrowserPath });` |

## 3. Swap the package import — planned (Phase 2)

| Binding | Import change |
| --- | --- |
| JS/TS | `import { chromium } from 'bloodwright';` |
| Python (sync) | `from bloodwright.sync_api import sync_playwright` |
| Java and .NET | No dedicated package planned in Phase 2; keep the stock bindings and use the browser or protocol options. |

The planned wrappers would manage Blood Browser startup and expose Playwright's API. These imports do not work from this scaffold.

## 4. Use the Playwright protocol — planned (Phase 4)

With a compatible Bloodwright Playwright-protocol server, Playwright Test (JS/TS) would use `PW_TEST_CONNECT_WS_ENDPOINT="$ws_url" npx playwright test` without a test-code change. Set `ws_url` to the server's WebSocket endpoint. Other clients would replace their launch with the appropriate stock Playwright call:

| Binding | Startup line |
| --- | --- |
| JS/TS | `const browser = await chromium.connect(wsUrl);` |
| Python (sync) | `browser = p.chromium.connect(ws_url)` |
| Java | `Browser browser = playwright.chromium().connect(wsUrl);` |
| .NET | `var browser = await playwright.Chromium.ConnectAsync(wsUrl);` |

The Playwright-protocol endpoint is **not** a CDP URL. Match the Playwright client and server protocol versions; this repository does not yet ship a server.

## Compatibility limits

- These routes target the Chromium automation surface. They do not replace Playwright's Firefox or WebKit engines, and CDP attachment has lower fidelity than Playwright's native protocol.
- Stock Playwright supplies the locator, waiting, and assertion logic, but results still depend on Blood Browser's DOM, CSS, layout, JavaScript, and CDP support. Validate your own flows before switching.
- For now, use trusted fixtures on a local debugging endpoint. Review the [security limitations](../SECURITY.md) and [parity roadmap](ARCHITECTURE.md).
