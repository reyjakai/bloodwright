# Bloodwright

Bloodwright is an experimental, low-resource alternative to Playwright for CDP-compatible browsers. Use it with Chrome, Chromium, Edge, Brave, [Blood Browser](https://github.com/context-dot-dev/blood-browser), or a remote CDP endpoint. Blood Browser is optional: the launcher prefers it when present for its smaller footprint, then searches for Chromium-family browsers. A native driver in [Blood](https://github.com/anomalyco/blood) is planned to reduce driver overhead without requiring a particular browser.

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

## What can save memory?

Using a lighter browser and avoiding a separate driver are independent choices. Blood Browser ships as a roughly **26.4 MB** native executable without Chromium. In its published crawl benchmark, upstream reports **27.9 MiB** for Blood Browser versus **964 MiB** for the Chromium-based baseline. Separately, the project's initial headless Chrome for Testing baseline measured **295.5 MiB PSS** across 12 processes for one blank tab, excluding the driver and test workers. These are different workloads and metrics, not a like-for-like Bloodwright result or a claim that switching drivers reduces Chrome's own memory use.

The [architecture and roadmap](docs/ARCHITECTURE.md) describe what must work before we can claim parity and how we will measure memory and latency on identical workloads.

## Contribute

Start with [CONTRIBUTING.md](CONTRIBUTING.md) and our [Code of Conduct](CODE_OF_CONDUCT.md). Bloodwright is licensed under [Apache 2.0](LICENSE).
