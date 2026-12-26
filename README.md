# Bloodwright

Bloodwright aims to run existing Playwright automation with a much smaller browser footprint. It builds on [Blood Browser](https://github.com/context-dot-dev/blood-browser), a native headless browser written in [Blood](https://github.com/anomalyco/blood). The goal is to change one or two lines at startup and keep your Playwright tests, locators, and assertions.

**Status: pre-alpha.** This repository currently contains the design and roadmap, not a released SDK. You can try the upstream CDP integration today, but Playwright and web-platform parity have not been established. Blood Browser uses unaudited TLS, and its workers are not a security sandbox. Use only trusted fixtures with no credentials; see the [security policy](SECURITY.md).

## Try it with stock Playwright

Install and start [Blood Browser](https://github.com/context-dot-dev/blood-browser) with `blood-browser serve --cdp`, then use its advertised WebSocket URL as `cdpUrl` or `cdp_url` in place of your browser launch. Keep your existing Playwright setup.

**JavaScript / TypeScript**

```ts
import { chromium } from 'playwright';
const browser = await chromium.connectOverCDP(cdpUrl);
```

**Python (sync API, with your existing Playwright instance `p`)**

```python
browser = p.chromium.connect_over_cdp(cdp_url)
```

See the [migration guide](docs/MIGRATION.md) for Java, .NET, executable overrides, and the planned package and Playwright Test integrations.

## Why start with the browser?

Blood Browser ships as a roughly **26.4 MB** native executable without Chromium. In its published crawl benchmark, upstream reports **27.9 MiB** for Blood Browser versus **964 MiB** for the Chromium-based baseline. Separately, the project's initial headless Chrome for Testing baseline measured **295.5 MiB PSS** across 12 processes for one blank tab, excluding the driver and test workers. These are different workloads and metrics, not a like-for-like Bloodwright result.

The [architecture and roadmap](docs/ARCHITECTURE.md) describe what must work before we can claim parity and how we will measure memory and latency on identical workloads.

## Contribute

Start with [CONTRIBUTING.md](CONTRIBUTING.md) and our [Code of Conduct](CODE_OF_CONDUCT.md). Bloodwright is licensed under [Apache 2.0](LICENSE).
