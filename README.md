# Bloodwright

**Bring any CDP browser.** Your Playwright code, on whichever CDP browser you choose, including a tiny one. Use Chrome, Chromium, Edge, Brave, [Blood Browser](https://github.com/context-dot-dev/blood-browser), or a remote Chrome DevTools Protocol (CDP) endpoint. Blood Browser is optional: the launcher prefers it when installed, then searches for Chromium-family browsers. Compatibility depends on the browser's CDP and web-platform support.

**Status: pre-alpha.** The JS/TS adapter is published on npm as [`bloodwright-core`](https://www.npmjs.com/package/bloodwright-core); the Python adapter is available from source. They reuse Playwright over CDP, so you can keep Playwright's locators and assertions, subject to your browser's support. Full Playwright parity and native-driver performance have not been established. Blood Browser uses unaudited TLS, and its workers are not a security sandbox. Use it only with trusted fixtures and no credentials; see the [security policy](SECURITY.md).

## Try the SDKs

Install an existing CDP-compatible browser, then install the SDK: `npm install bloodwright-core` for JS/TS, or follow the [installation instructions](docs/MIGRATION.md#install) for Python. With Chrome or Chromium on your PATH, the explicit engine selection below ensures an installed Blood Browser is not picked instead.

**JavaScript / TypeScript**

```ts
import { chromium } from 'bloodwright-core';
const browser = await chromium.launch({ engine: 'chromium' });
```

**Python (sync API)**

```python
from bloodwright.sync_api import sync_playwright
with sync_playwright() as p:
    browser = p.chromium.launch(engine="chromium")
    browser.close()
```

Omit `engine` to auto-detect a browser, specify `executablePath` / `executable_path` to select a binary, or pass `cdpUrl` / `cdp_url` to attach without launching a browser. In JavaScript, call `await browser.close()` when you're done. The [migration guide](docs/MIGRATION.md) covers Python async, Java and .NET clients, and raw CDP clients that do not use the Playwright driver.

## Where Bloodwright loses

If you already use stock Playwright with Chrome and don't need Bloodwright's browser selection, stick with stock Playwright. The JS/TS adapter still wraps `playwright-core` via `playwright` and attaches over CDP. It adds some overhead on Chrome rather than replacing Playwright's driver.

**Parity gaps:**

- The managed `chromium.launch` does not support Playwright launch options such as `downloadsPath` (`downloads_path` in Python) or `proxy`.
- Bloodwright does not manage persistent contexts. `launchPersistentContext` (`launch_persistent_context` in Python) still uses stock Playwright, as do Firefox and WebKit.
- CDP attachment is lower fidelity than Playwright's native protocol. Bloodwright does not ship a Playwright-protocol server, and a CDP URL is not a Playwright Test `connect` endpoint.
- Direct CDP bypasses Playwright, but it gives you protocol commands, not Playwright locators, auto-waiting, or assertions.

See the [migration guide](docs/MIGRATION.md#compatibility-limits) and [parity roadmap](docs/ARCHITECTURE.md).

## Benchmarks: same Chrome vs. a different browser

From source, on Chrome `156.0.8078.47` (Linux, Node 22, medians of five runs of the [benchmark harness](benchmarks/README.md)), against stock Playwright `1.66.1`:

| Bloodwright path | Time vs. stock Playwright | Total peak PSS vs. stock Playwright |
| --- | --- | --- |
| Playwright adapter | 6–26% slower | 5–7% more |
| Direct CDP | 6–47% less | 17–19% less |

These improvements are not in the published alpha yet. In a verified clean npm project, `bloodwright-core@0.1.0-alpha.0` was compared with stock Playwright `1.66.1` using the **same Chrome `156.0.8078.47` binary**. PSS (proportional set size) apportions shared memory across processes.

| Bloodwright path | Latency vs. stock Playwright | Memory vs. stock Playwright |
| --- | --- | --- |
| Playwright adapter | 19–50% slower | 47–58% more PSS |
| Direct CDP | 29% faster for the blank-tab workload | 26–30% more PSS |

The separate **8.7× faster / 5.4× lower RAM** figures come from pairing Bloodwright with **Blood Browser**, not stock Chrome. That comparison changes the browser as well as the automation setup; it is not a speed or memory gain you should expect when keeping Chrome. See the [benchmark harness](benchmarks/README.md) for workloads and measurement details.

## Contribute

Start with [CONTRIBUTING.md](CONTRIBUTING.md) and our [Code of Conduct](CODE_OF_CONDUCT.md). Bloodwright is licensed under [Apache 2.0](LICENSE).
