<p align="center">
  <img src="docs/assets/banner.png" alt="Bloodwright v0.4.0 — Native Blood + C Browser Automation & MCP Server" width="100%">
</p>

<p align="center">
  <a href="https://github.com/reyjakai/bloodwright/releases/tag/v0.4.0"><img alt="Release: v0.4.0" src="https://img.shields.io/github/v/release/reyjakai/bloodwright?color=ef4444&label=release&style=flat-square"></a>
  <a href="https://github.com/reyjakai/bloodwright/actions/workflows/ci.yml"><img alt="CI" src="https://img.shields.io/github/actions/workflow/status/reyjakai/bloodwright/ci.yml?branch=main&style=flat-square&label=CI"></a>
  <a href="https://github.com/reyjakai/bloodwright/releases/latest"><img alt="Downloads" src="https://img.shields.io/github/downloads/reyjakai/bloodwright/total?style=flat-square&color=38bdf8"></a>
  <img alt="Native binary: ~1.1 MB Blood + C" src="https://img.shields.io/badge/binary-~1.1%20MB%20Blood%20%2B%20C-dc2626?style=flat-square">
  <img alt="Driver RAM: 2.70 MB idle / 3.27 MB active" src="https://img.shields.io/badge/driver%20RAM-3.27%20MB%20RSS-16a34a?style=flat-square">
  <img alt="MCP 2025-11-25" src="https://img.shields.io/badge/MCP-2025--11--25-7c3aed?style=flat-square">
  <a href="LICENSE"><img alt="Apache 2.0" src="https://img.shields.io/badge/license-Apache%202.0-3b82f6?style=flat-square"></a>
</p>

<p align="center">
  <strong>13×–20× faster than <code>@playwright/mcp</code>. 12×–15× faster than <code>Thimorrow/bloodwright</code> named MCP. ~1.1 MB native binary.</strong><br>
  A native <a href="https://github.com/blood-lang/blood">Blood</a> + C browser automation engine, CLI daemon, and MCP server with full Playwright parity over CDP.
</p>

<p align="center">
  <a href="#install">Install</a> ·
  <a href="#benchmarks">Benchmarks</a> ·
  <a href="#mcp-setup">MCP Setup</a> ·
  <a href="#playwright-parity">Playwright Parity</a> ·
  <a href="#build-from-source">Build from Source</a> ·
  <a href="#js--python-sdks">JS &amp; Python SDKs</a> ·
  <a href="docs/ARCHITECTURE.md">Architecture</a>
</p>

---

## Why Bloodwright?

Standard MCP browser servers (`@playwright/mcp`, Node.js wrappers) pay a massive Node.js + Playwright driver + 3 MB `Accessibility.getFullAXTree` tax on every single agent step.

**Bloodwright `v0.4.0`** replaces the entire driver, daemon, CDP transport, and MCP server with a single **~1.1 MB standalone native Blood + C executable**:

- **Zero Node.js runtime** for CLI, daemon, and MCP — starts in **~3 ms** and uses **2.70 MB idle / 3.27 MB active RSS** (**37× less driver RAM** than `@playwright/mcp`'s `121 MB`, and **2.2× less** than `Thimorrow/bloodwright`'s `7.04 MB`).
- **Slab arena JSON & single-slab ARIA snapshots** — 16 KiB bump-pointer slab arena frees entire parsed CDP JSON trees in one pass, paired with an isolated-world in-page ARIA engine (`__bw_rt`) using Blink `checkVisibility()`.
- **Pre-warmed standby Chrome pool (`--warm` / `BLOODWRIGHT_WARM=1`)** — keeps 1 headless Chromium pre-launched with an in-memory `BrowserContext` and attached tab, slashing cold open from ~140 ms to ~15 ms.
- **Single-round-trip `browser_batch` & `bloodwright run`** — run up to 64 validated actions in a single MCP call or CLI script (`bloodwright run steps.json` / `bloodwright run -`), with full URL allowlist, screenshot path containment, duplicate-key rejection, and session pinning.
- **Zero-overhead `browser_console` & `browser_network` ring buffers** — lazily allocated 256-entry circular buffers per tab capturing console messages, uncaught exceptions, HTTP statuses, and failed requests with `level` / `filter` / `clear` (`bloodwright console`, `bloodwright network`).
- **Shared-Chrome parallel E2E runner (`bloodwright test --workers 4 --share-browser`)** — runs standard `@playwright/test` suites **1.23×–1.62× faster** than Playwright Test while cutting peak RAM up to **2.34×** (`1,084 MiB` vs `2,539 MiB` on Linux; `747 MiB` vs `1,512 MiB` on Windows).
- **Full Playwright parity** — 23 MCP tools, MCP `2025-11-25`, 4-worker session pool, exact 2-rAF animation stability, Shadow DOM (`<slot>`, `>` child combinators), nested same-origin `<iframe>`s, and strict security containment.

---

## Install

### Prebuilt Native Binaries (Recommended — Zero Dependencies)

Download from **[GitHub Releases (`v0.4.0`)](https://github.com/reyjakai/bloodwright/releases/tag/v0.4.0)**:

| Platform | Binary | Size | Download |
| :--- | :--- | ---: | :--- |
| **Windows x64** | `bloodwright.exe` | 1.09 MiB | [Download `bloodwright.exe`](https://github.com/reyjakai/bloodwright/releases/download/v0.4.0/bloodwright.exe) |
| **Linux x64** | `bloodwright-linux-x86_64` | 1.08 MiB | [Download `bloodwright-linux-x86_64`](https://github.com/reyjakai/bloodwright/releases/download/v0.4.0/bloodwright-linux-x86_64) |
| **Checksums** | `SHA256SUMS.txt` | — | [View `SHA256SUMS.txt`](https://github.com/reyjakai/bloodwright/releases/download/v0.4.0/SHA256SUMS.txt) |

**Linux x64 quick install:**

```sh
mkdir -p ~/.local/bin
curl -fsSL https://github.com/reyjakai/bloodwright/releases/download/v0.4.0/bloodwright-linux-x86_64 -o ~/.local/bin/bloodwright
chmod +x ~/.local/bin/bloodwright
bloodwright --version
```

**Windows x64 quick install (PowerShell):**

```powershell
New-Item -ItemType Directory -Force "$env:USERPROFILE\.local\bin" | Out-Null
Invoke-WebRequest https://github.com/reyjakai/bloodwright/releases/download/v0.4.0/bloodwright.exe -OutFile "$env:USERPROFILE\.local\bin\bloodwright.exe"
& "$env:USERPROFILE\.local\bin\bloodwright.exe" --version
```

**Agent Skill:**

```sh
npx skills add reyjakai/bloodwright --skill bloodwright
```

---

## Benchmarks

<p align="center">
  <img src="docs/assets/benchmarks-v0.4.0.png" alt="Bloodwright v0.4.0 Head-to-Head Benchmarks vs Playwright, Thimorrow/bloodwright, and raihankhan-rk/bloodwright" width="100%">
</p>

All arms execute the **exact same `chrome-headless-shell` binary**, verified DOM state, and 3 alternating runs per task via [`benchmarks/compare-all-bench.mjs`](benchmarks/compare-all-bench.mjs).

### Suite 1: AI Agent / MCP Head-to-Head (Linux x86_64, median ms)

| Task | `@playwright/mcp` | `Thimorrow` named | `Thimorrow` `browser_step` | `raihankhan-rk` MCP | `playwright-api` | **`v0.4.0` cold** | **`v0.4.0 --warm`** | **`v0.4.0 batch`** |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Dashboard CRUD | 2,569.3 ms | 1,704.6 ms | 155.1 ms | 230.9 ms | 321.5 ms | 281.8 ms | 191.0 ms | **140.4 ms** |
| E-commerce Cart | 3,527.5 ms | 2,760.6 ms | 205.6 ms | 245.0 ms | 342.5 ms | 319.4 ms | **200.3 ms** | 201.7 ms |
| 500-Row Enterprise Table + 60-Char Type | 3,171.2 ms | 1,804.8 ms | FAILED | 586.3 ms | 562.7 ms | 327.4 ms | 270.0 ms | **243.4 ms** |
| Warm 18-Step Multi-Page Agent Loop | 7,564.8 ms | 5,471.5 ms | FAILED | 444.7 ms | 687.0 ms | 512.1 ms | 440.9 ms | **429.0 ms** |

### Suite 1: AI Agent / MCP Head-to-Head (Windows 11 x64, median ms)

| Task | `@playwright/mcp` | `Thimorrow` named | `Thimorrow` `browser_step` | `raihankhan-rk` MCP | `playwright-api` | **`v0.4.0` cold** | **`v0.4.0 --warm`** | **`v0.4.0 batch`** |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Dashboard CRUD | 2,346.3 ms | 1,634.5 ms | 133.5 ms | 208.3 ms | 243.3 ms | 223.3 ms | 120.6 ms | **117.6 ms** |
| E-commerce Cart | 3,425.3 ms | 2,700.2 ms | 206.9 ms | 240.6 ms | 278.8 ms | 283.2 ms | 190.6 ms | **181.3 ms** |
| 500-Row Enterprise Table + 60-Char Type | 2,634.6 ms | 1,421.0 ms | FAILED | 416.9 ms | 361.6 ms | 239.6 ms | **150.1 ms** | 155.8 ms |
| Warm 18-Step Multi-Page Agent Loop | 6,862.9 ms | 5,072.5 ms | FAILED | 361.0 ms | 488.7 ms | 450.7 ms | **350.2 ms** | 351.8 ms |

### Suite 2: 40-Test Sharded E2E Runner (`--workers 4`, identical `@playwright/test` specs)

| Runner | Passed | Linux Time | Linux Peak RAM | Win 11 Time | Win 11 Peak RAM |
| :--- | ---: | ---: | ---: | ---: | ---: |
| Playwright Test (`@playwright/test`) | 40/40 | 7.22 s | 2,539.3 MiB | 4.03 s | 1,511.8 MiB |
| Thimorrow's Bloodwright (default & `--reuse-browser`) | 0/40 FAIL* | ~8.5 s | ~1,600 MiB | ~7.3 s | 1,570 MiB |
| **`reyjakai/bloodwright v0.4.0`** (default) | **40/40** | **4.46 s** | 1,817.7 MiB | 3.47 s | 1,128.6 MiB |
| **`reyjakai/bloodwright v0.4.0 --share-browser`** | **40/40** | 4.74 s | **1,084.3 MiB** | **3.29 s** | **746.5 MiB** |

\* *Thimorrow's Bloodwright failed all 40 tests in `probe.verifyChecked` (`Error: Element is not attached to the DOM`) when checkbox `onchange` re-rendered the task list.*

### MCP Driver Memory (Linux `/proc` `VmRSS`, excluding Chrome)

| Driver | Idle RSS | Active RSS | Reduction vs `@playwright/mcp` |
| :--- | ---: | ---: | ---: |
| `@playwright/mcp` (`node`) | 116.36 MiB | 121.05 MiB | 1.0× |
| `raihankhan-rk/bloodwright` (`node`) | 50.18 MiB | 50.88 MiB | 2.4× |
| `Thimorrow/bloodwright` (`form-test`, spawns Chrome eagerly) | 5.07 MiB | 7.04 MiB | 17.2× |
| **`reyjakai/bloodwright v0.4.0` (`bloodwright`, Blood + C)** | **2.70 MiB** | **3.27 MiB** | **37.0× less RAM** |

---

## MCP Setup

Works out of the box with **GitHub Copilot**, **T3 Code**, **Claude Code**, **Cursor**, and any MCP `2024-11-05` / `2025-03-26` / `2025-11-25` client:

```json
{
  "mcpServers": {
    "bloodwright": {
      "command": "bloodwright",
      "args": ["mcp", "--warm"]
    }
  }
}
```

*(Omit `"--warm"` to launch Chromium lazily on the first `browser_open` call instead of keeping 1 standby headless browser warm.)*

### CLI Quickstart

```sh
bloodwright open https://example.com --engine chromium
bloodwright snapshot --interactive
bloodwright click @e2
bloodwright console --level error
bloodwright network --errors
bloodwright run workflow.json --json
bloodwright close
```

See [docs/AGENTS.md](docs/AGENTS.md) and [skills/bloodwright/SKILL.md](skills/bloodwright/SKILL.md) for all 20 tools, session isolation (`--session`), environment variables (`BLOODWRIGHT_BROWSER_PATH`, `BLOODWRIGHT_MCP_OUTPUT_DIR`), and security controls.

---

## Playwright Parity

Every optimization is verified against real `playwright-core` on the same Chromium build (**27/27** integration & parity tests + **19/19** strict Playwright parity evals + independent differential & systems-safety audits):

- **Selectors**: CSS, `role=` / `internal:role=` (name, regex, `disabled`, `checked`, `pressed`, `expanded`, `selected`, `level`, `include-hidden`, explicit-role override checks), `text=`, `:has-text()`, `:visible`, `data-testid=`, `xpath=`, `nth=`, `>>` chaining, `internal:control=enter-frame`, Shadow DOM descendant & `>` child combinators.
- **Actionability**: Auto-wait (`attached` / `visible` / `enabled`), exact 2-rAF animation stability (`0%` premature clicks across CSS `@keyframes`, `transition`, `rAF`, and `setInterval`), deep shadow-piercing hit tests, sticky-header & parent-over-iframe obscuration checks.
- **ARIA Snapshots**: Isolated-world traversal with composed `<slot>` projection & fallback, `display: contents`, `<details>`/`<summary>`, `<optgroup>`, `<fieldset disabled>` + `<legend>` exception, `content-visibility: hidden`, Shadow DOM `accName` scoping (`el.labels`), presentational role conflict resolution, password bullet masking, and line-level `--diff`.
- **Input & Dialogs**: Trusted `Input.dispatchMouseEvent` / `Input.dispatchKeyEvent` / `Input.insertText` (chords like `Control++`, `Numpad0`, `\t`, `\n`, emoji), `date`/`time`/`color`/`range`/`number`/`contenteditable`, automatic `beforeunload` accept & `alert`/`confirm`/`prompt` dismiss.
- **Security & Hygiene**: Isolated world undetectable from main world, URL allowlist (`http`/`https`/`about:blank`), screenshot directory containment with symlink checks, 1 MiB line cap, 32-item batch cap, 16 in-flight cap, stripped secret-like env vars, strict private ACLs / `0700` Unix sockets, and 0 orphaned browsers or leaked profiles under concurrent stress.

---

## Build from Source

Requires the [Blood toolchain](https://github.com/blood-lang/blood) (`v0.0.26+`) and a C compiler (`clang` / `gcc`):

```sh
git clone https://github.com/reyjakai/bloodwright.git
cd bloodwright/driver
blood check
blood test
blood build bloodwright.main --release --opt=3 --lto=thin -o bloodwright
```

Run the full test & Playwright parity suites:

```sh
cd ../packages/bloodwright
npm ci --ignore-scripts
npm test
cd ../..
node evals/parity/run.mjs --engine chromium --strict
```

---

## JS & Python SDKs

This repository also includes the JS/TS (`packages/bloodwright`) and Python (`python/`) Playwright adapter and direct CDP SDKs from upstream:

- **JS/TS**: `packages/bloodwright` (`chromium`, `bloodwright-core/direct`, `bloodwright-core/test`, and the `bloodwright test` runner) — see [`packages/bloodwright/README.md`](packages/bloodwright/README.md).
- **Python**: `python/` (`sync_playwright`, `async_playwright`, `launch_direct`, `connect_direct`) — see [`python/README.md`](python/README.md) and [`docs/MIGRATION.md`](docs/MIGRATION.md).

---

## Security & Limitations

- Blood Browser is optional and uses an unaudited TLS implementation without an OS security sandbox — use Chromium/Chrome/Edge/Brave (`--engine chromium`) for untrusted sites or credentials. See [`SECURITY.md`](SECURITY.md).
- `browser_eval` runs in the active page context by design; run `bloodwright mcp` only for trusted local clients.
- See [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) and [`docs/MIGRATION.md`](docs/MIGRATION.md) for architecture details and compatibility notes.

## Upstream Attribution & License

Originally forked from [`raihankhan-rk/bloodwright`](https://github.com/raihankhan-rk/bloodwright) and extended with the native Blood + C CDP engine, isolated-world ARIA snapshotter, syscall batching, and Windows OVERLAPPED IPC. Licensed under [Apache 2.0](LICENSE). See [`CONTRIBUTING.md`](CONTRIBUTING.md) and [`CODE_OF_CONDUCT.md`](CODE_OF_CONDUCT.md).
