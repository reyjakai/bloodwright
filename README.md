![Bloodwright](docs/assets/banner.png)

<p align="center">
  <strong>Bring any CDP browser. Keep your Playwright code.</strong><br>
  Run Playwright on Chrome, Chromium, Edge, Brave, Blood Browser, or a remote CDP endpoint.
</p>

<p align="center">
  <a href="https://www.npmjs.com/package/bloodwright-core"><img alt="npm: bloodwright-core" src="https://img.shields.io/npm/v/bloodwright-core?label=bloodwright-core"></a>
  <a href="https://pypi.org/project/bloodwright/"><img alt="PyPI: bloodwright" src="https://img.shields.io/pypi/v/bloodwright?label=bloodwright"></a>
  <a href="https://pepy.tech/projects/bloodwright"><img alt="PyPI downloads: bloodwright" src="https://static.pepy.tech/badge/bloodwright"></a>
  <a href="https://www.npmjs.com/package/bloodwright-core"><img alt="npm downloads/month: bloodwright-core" src="https://img.shields.io/npm/dm/bloodwright-core"></a>
  <a href="LICENSE"><img alt="Apache 2.0 license" src="https://img.shields.io/badge/license-Apache%202.0-blue"></a>
  <img alt="Pre-alpha status" src="https://img.shields.io/badge/status-pre--alpha-b4233c">
  <img alt="Node.js 22.4+" src="https://img.shields.io/badge/Node.js-22.4%2B-3c873a">
  <img alt="Python 3.10+" src="https://img.shields.io/badge/Python-3.10%2B-3776ab">
</p>

<p align="center">
  <a href="#quickstart">Quickstart</a> ·
  <a href="#python">Python</a> ·
  <a href="#how-it-works">How it works</a> ·
  <a href="#benchmarks">Benchmarks</a> ·
  <a href="docs/MIGRATION.md">Migration</a> ·
  <a href="#where-bloodwright-loses">Tradeoffs</a> ·
  <a href="#contribute">Contribute</a>
</p>

**Pre-alpha.** Full Playwright parity and native-driver performance have not been established. Blood Browser is optional; it uses unaudited TLS, and its workers are not a security sandbox. Use it only with trusted fixtures and no credentials. See the [security policy](SECURITY.md).

## Quickstart

Install a CDP-compatible browser. With Chrome or Chromium on your PATH, `engine: 'chromium'` (Python: `engine="chromium"`) selects a Chromium-family browser even if Blood Browser is installed.

**JavaScript / TypeScript**

```sh
npm install bloodwright-core
```

```ts
import { chromium } from 'bloodwright-core';
const browser = await chromium.launch({ engine: 'chromium' });
// Run your Playwright code here.
await browser.close();
```

### Python

For Python 3.10+, [Bloodwright `0.1.0a2` is available on PyPI](https://pypi.org/project/bloodwright/). Install it with the optional Playwright adapter:

```sh
pip install 'bloodwright[playwright]'
# Or, in a uv project:
uv add 'bloodwright[playwright]'
```

```python
from bloodwright.sync_api import sync_playwright

with sync_playwright() as p:
    browser = p.chromium.launch(engine="chromium")
    page = browser.new_page()
    page.set_content("<title>Bloodwright quickstart</title>")
    print(page.title())
    browser.close()
```

If you only need raw CDP, use `pip install bloodwright` or `uv add bloodwright` without the extra. See the [Python package guide](python/README.md) for a direct CDP example and the [migration guide](docs/MIGRATION.md#swap-the-import) for async Playwright.

## What's new in `0.1.0-alpha.2`

- **Playwright Test:** Swap your import to [`bloodwright-core/test`](packages/bloodwright/README.md#playwright-test) to keep the `@playwright/test` runner and use Bloodwright's Chromium fixture. Firefox and WebKit stay on stock Playwright.
- **JS/TS launch options:** Managed launches now support [`slowMo`, `channel`, `chromiumSandbox`, `ignoreDefaultArgs`, `proxy`, and `downloadsPath`](packages/bloodwright/README.md#launch-options).
- **Stateful CLI and MCP:** A local daemon keeps named sessions across CLI invocations. Use `bloodwright snapshot --diff` or set `diff: true` on the stdio MCP server's snapshot tool to return only ARIA changes since the previous snapshot of that tab. See the [agent setup guide](docs/AGENTS.md) and [CLI/MCP benchmark](benchmarks/README.md#stateful-cli-and-mcp-comparison).
- **Context parity ([#17](https://github.com/raihankhan-rk/bloodwright/issues/17)):** Managed launches without a startup page hide the implicit CDP context from `browser.contexts()` in JS/TS and `browser.contexts` in Python, matching stock Playwright. Attaching to an existing browser still exposes its contexts.

## How it works

![Playwright JS/TS, Python sync/async, or direct CDP → Bloodwright launcher or attach → the CDP browser you choose](docs/assets/architecture.png)

**Pair it with Blood Browser.** [Blood Browser](https://github.com/context-dot-dev/blood-browser) is the optional lightweight browser engine; Bloodwright is the browser-agnostic launcher and adapter. The pairing is where the biggest measured speed and memory gains come from. You can point the same automation code at Chrome, Chromium, or another CDP browser without switching APIs. Compatibility still depends on what the browser implements in CDP and on the web platform.

**Keep Playwright or go direct.** The drop-in adapter reuses Playwright over CDP. For supported workflows, a one-line import change keeps your existing APIs, locators, auto-waiting, assertions, and `@playwright/test` suites instead of making you rewrite them for another tool. When you only need protocol commands, use `bloodwright-core/direct` in JS/TS or `connect_direct` and `launch_direct` from `bloodwright` in Python (no `[playwright]` extra). Direct CDP gives you protocol-level control without running the Playwright driver.

- **Auto-detect:** Omit `engine` to prefer Blood Browser when installed, then fall back to Chrome, Chromium, Edge, or Brave.
- **Launch a specific binary:** Set `executablePath` / `executable_path`. Local Chromium-family launches use low-memory flags by default.
- **Attach to a running browser:** Pass `cdpUrl` / `cdp_url` to connect without launching anything.

The [migration guide](docs/MIGRATION.md) also covers Python async, stock Java and .NET clients, and raw CDP without the Playwright driver.

## Benchmarks

![Same Chrome from source: Playwright adapter adds time and PSS; direct CDP reduces both. Blood Browser results change both the browser and automation setup.](docs/assets/benchmarks.png)

From source, on Chrome `156.0.8078.47` (Linux, Node 22, medians of five runs of the [benchmark harness](benchmarks/README.md)), against stock Playwright `1.66.1`:

| Bloodwright path | Time vs. stock Playwright | Total peak PSS vs. stock Playwright |
| --- | --- | --- |
| Playwright adapter | 6–26% slower | 5–7% more |
| Direct CDP | 6–47% less | 17–19% less |

These improvements are not in `0.1.0-alpha.0`. In a verified clean npm project, `bloodwright-core@0.1.0-alpha.0` was compared with stock Playwright `1.66.1` using the **same Chrome `156.0.8078.47` binary**. PSS (proportional set size) apportions shared memory across processes.

| Bloodwright path | Latency vs. stock Playwright | Memory vs. stock Playwright |
| --- | --- | --- |
| Playwright adapter | 19–50% slower | 47–58% more PSS |
| Direct CDP | 29% faster for the blank-tab workload | 26–30% more PSS |

The separate **8.7× faster / 5.4× lower RAM** figures come from pairing Bloodwright with **Blood Browser**, not stock Chrome. That comparison changes the browser as well as the automation setup; it is not a speed or memory gain you should expect when keeping Chrome. See the [benchmark harness](benchmarks/README.md) for workloads and measurement details.

## Where Bloodwright loses

If you already use stock Playwright with Chrome and don't need Bloodwright's browser selection, stick with stock Playwright. The JS/TS adapter still wraps `playwright-core` via `playwright` and attaches over CDP. It adds overhead on Chrome rather than replacing Playwright's driver.

- **Launch options:** Managed `chromium.launch` rejects Playwright options it does not handle, such as `firefoxUserPrefs` or `tracesDir`. The Python package does not support `downloads_path` or `proxy`.
- **Persistent contexts and other engines:** `launchPersistentContext` (`launch_persistent_context` in Python), Firefox, and WebKit still use stock Playwright.
- **Protocol fidelity:** CDP attachment has lower fidelity than Playwright's native protocol. Bloodwright does not ship a Playwright-protocol server, and a CDP URL is not a Playwright Test `connect` endpoint.
- **Direct CDP:** You get protocol commands, not Playwright locators, auto-waiting, or assertions.

See the [compatibility limits](docs/MIGRATION.md#compatibility-limits) and [parity roadmap](docs/ARCHITECTURE.md).

## Contribute

Start with [CONTRIBUTING.md](CONTRIBUTING.md) and our [Code of Conduct](CODE_OF_CONDUCT.md). Bloodwright is licensed under [Apache 2.0](LICENSE).

## Agent Skill and MCP server

Add the Agent Skill with `npx skills add raihankhan-rk/bloodwright --skill bloodwright`. See [using Bloodwright with agents](docs/AGENTS.md) for MCP server setup.
