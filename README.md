<p align="center">
  <img src="docs/assets/banner.png" alt="Bloodwright v0.4.1 — Native Blood + C Browser Automation & MCP Server" width="100%">
</p>

<p align="center">
  <a href="https://github.com/reyjakai/bloodwright/releases/tag/v0.4.1"><img alt="Release: v0.4.1" src="https://img.shields.io/github/v/release/reyjakai/bloodwright?color=ef4444&label=release&style=flat-square"></a>
  <a href="https://github.com/reyjakai/bloodwright/actions/workflows/ci.yml"><img alt="CI" src="https://img.shields.io/github/actions/workflow/status/reyjakai/bloodwright/ci.yml?branch=main&style=flat-square&label=CI"></a>
  <a href="https://github.com/reyjakai/bloodwright/releases/latest"><img alt="Downloads" src="https://img.shields.io/github/downloads/reyjakai/bloodwright/total?style=flat-square&color=38bdf8"></a>
  <img alt="Native binary: 1.2 MB Blood + C" src="https://img.shields.io/badge/binary-1.2%20MB%20Blood%20%2B%20C-dc2626?style=flat-square">
  <img alt="Driver RAM: 2.70 MB idle / 3.27 MB active" src="https://img.shields.io/badge/driver%20RAM-3.27%20MB%20RSS-16a34a?style=flat-square">
  <img alt="MCP 2025-11-25" src="https://img.shields.io/badge/MCP-2025--11--25-7c3aed?style=flat-square">
  <a href="LICENSE"><img alt="Apache 2.0" src="https://img.shields.io/badge/license-Apache%202.0-3b82f6?style=flat-square"></a>
</p>

<p align="center">
  <strong>Up to 20&times; faster than <code>@playwright/mcp</code>. Up to 14.9&times; faster than <code>Thimorrow/bloodwright</code> named MCP. Up to 2.7&times; faster than <code>raihankhan-rk/bloodwright v0.4.0</code>. 1.2 MB native binary.</strong><br>
  A native <a href="https://github.com/blood-lang/blood">Blood</a> + C browser automation engine, CLI daemon, and MCP server with full Playwright parity over CDP.
</p>

<p align="center">
  <a href="#install">Install</a> &middot;
  <a href="#benchmarks">Benchmarks</a> &middot;
  <a href="#mcp-setup">MCP Setup</a> &middot;
  <a href="#playwright-parity">Playwright Parity</a> &middot;
  <a href="#build-from-source">Build from Source</a> &middot;
  <a href="#js--python-sdks">JS &amp; Python SDKs</a> &middot;
  <a href="docs/ARCHITECTURE.md">Architecture</a>
</p>

---

## Why Bloodwright?

Standard MCP browser servers (`@playwright/mcp`, Node.js wrappers) pay a massive Node.js + Playwright driver + multi-megabyte `Accessibility.getFullAXTree` tax on every single agent step.

**Bloodwright `v0.4.1`** replaces the entire driver, daemon, CDP transport, and MCP server with a single **1.2 MB standalone native Blood + C executable**:

- **Zero Node.js runtime** for CLI, daemon, and MCP — starts in **~3 ms** and uses **2.70 MiB idle / 3.27 MiB active RSS** (**37&times; less driver RAM** than `@playwright/mcp`'s `121 MiB`, and **2.2&times; less** than `Thimorrow/bloodwright`'s `7.04 MiB`).
- **Full cross-origin iframe & OOPIF support** (`v0.4.1`) — new `frames` / `browser_frames` tool (**24 MCP tools**), unified `snapshot` across visible site-isolated OOPIFs and in-process cross-origin/`data:`/sandboxed iframes with unified `@eN` refs, `--frame` / `frame` targeting (by index, ID, HTML `name`, URL substring, or CSS selector), and scrolled document-coordinate hit testing with transient host-overlay auto-wait.
- **Persistent sign-in profiles** (`v0.4.1`) — `--profile <name|dir>` on `open` and `mcp`, `BLOODWRIGHT_PROFILE`, and `config.json` for reusing Microsoft 365 / SSO sessions across runs (strictly blocked as an untrusted argument in MCP `browser_open`/`browser_batch`, with symlink/reparse hardening and concurrent multi-session `SingletonLock` guards).
- **Actionable diagnostics, `--force` & `(x, y)` coordinates** (`v0.4.1`) — distinct missing/hidden/disabled/detached timeout errors, exact intercepting element descriptions (`intercepted by <tag#id.cls> at (x, y)`), opt-in `--force` / `force: true`, and coordinate `click`/`hover` (`--x`, `--y`).
- **Zero-friction Windows & PowerShell UX** (`v0.4.1`) — `config.json` (`%APPDATA%\bloodwright\config.json` / `~/.config/bloodwright/config.json`), Windows `HKCU\Environment` fallback for `BLOODWRIGHT_BROWSER_PATH`, PowerShell-proof `eval -` (stdin) and `eval --file <path>` (UTF-8 BOM safe), hardened Windows Job Object + Toolhelp32 process-tree cleanup, and cwd-first `playwright-peer.js` resolution.
- **Slab arena JSON, `--warm` standby pool, `browser_batch` & ring buffers** — 16 KiB bump-pointer slab arena, isolated-world in-page ARIA engine (`__bw_rt`), pre-warmed headless Chrome pool (`--warm`), up to 64 validated actions in one `browser_batch` / `bloodwright run`, and zero-overhead `browser_console` + `browser_network` ring buffers.
- **Shared-Chrome parallel E2E runner (`bloodwright test --workers 4 --share-browser`)** — passes **40/40** standard `@playwright/test` specs while cutting peak RAM by **50% vs Playwright Test** and **35&ndash;41% vs `raihankhan-rk v0.4.0`** (`750 MiB` / `7` Chrome procs on Windows; `1,084 MiB` / `9` Chrome procs on Linux).

---

## Install

### Prebuilt Native Binaries (Recommended — Zero Dependencies)

Download from **[GitHub Releases (`v0.4.1`)](https://github.com/reyjakai/bloodwright/releases/tag/v0.4.1)**:

| Platform | Binary | Size | Download |
| :--- | :--- | ---: | :--- |
| **Windows x64** | `bloodwright.exe` | 1.18 MiB | [Download `bloodwright.exe`](https://github.com/reyjakai/bloodwright/releases/download/v0.4.1/bloodwright.exe) |
| **Linux x64** | `bloodwright-linux-x86_64` | 1.17 MiB | [Download `bloodwright-linux-x86_64`](https://github.com/reyjakai/bloodwright/releases/download/v0.4.1/bloodwright-linux-x86_64) |
| **Checksums** | `SHA256SUMS.txt` | — | [View `SHA256SUMS.txt`](https://github.com/reyjakai/bloodwright/releases/download/v0.4.1/SHA256SUMS.txt) |

**Linux x64 quick install:**

```sh
mkdir -p ~/.local/bin
curl -fsSL https://github.com/reyjakai/bloodwright/releases/download/v0.4.1/bloodwright-linux-x86_64 -o ~/.local/bin/bloodwright
chmod +x ~/.local/bin/bloodwright
bloodwright --version
```

**Windows x64 quick install (PowerShell):**

```powershell
New-Item -ItemType Directory -Force "$env:USERPROFILE\.local\bin" | Out-Null
Invoke-WebRequest https://github.com/reyjakai/bloodwright/releases/download/v0.4.1/bloodwright.exe -OutFile "$env:USERPROFILE\.local\bin\bloodwright.exe"
& "$env:USERPROFILE\.local\bin\bloodwright.exe" --version
```

**Agent Skill:**

```sh
npx skills add reyjakai/bloodwright --skill bloodwright
```

---

## Benchmarks

<p align="center">
  <img src="docs/assets/bloodwright-v0.4.1-benchmarks.png" alt="Bloodwright v0.4.1 Head-to-Head Benchmarks vs Playwright v1.66.1, Thimorrow/bloodwright ec84778, and raihankhan-rk/bloodwright v0.4.0" width="100%">
</p>

All arms execute the **exact same `chrome-headless-shell` binary**, verified DOM state, and 3 alternating runs per task via [`benchmarks/compare-all-bench.mjs`](benchmarks/compare-all-bench.mjs).

**Exact tested versions (Dec 29, 2026):**
- **`reyjakai/bloodwright`**: `v0.4.1` (`7aed58b`, Blood `0.0.26` + C native binary, `1.2 MB`)
- **`raihankhan-rk/bloodwright`**: `v0.4.0` (`07fca3a`, latest Node.js CDP with PR #64 `browser_batch` & PR #62 runner optimizations)
- **`Thimorrow/bloodwright`**: `main` (`ec84778`, bleeding-edge rebuilt on Blood `0.0.26` with PR #88 faster clicks & PR #89)
- **`Playwright`**: `v1.66.1` (`@playwright/mcp`, `playwright-core`, `@playwright/test`)

### Suite 1: AI Agent / MCP Head-to-Head (Windows 11 x64, median ms)

| Task | `@playwright/mcp` `v1.66.1` | `Thimorrow` `ec84778` named | `Thimorrow` `ec84778` step* | `raihankhan-rk` `v0.4.0` MCP | `raihankhan-rk` `v0.4.0` batch | `playwright-api` `v1.66.1` | **`v0.4.1` cold** | **`v0.4.1 --warm`** | **`v0.4.1 batch`** |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Dashboard CRUD | 2,344.4 ms | 1,650.7 ms | 106.1 ms* | 213.8 ms | 263.9 ms | 229.8 ms | 210.5 ms | **117.3 ms** | 120.4 ms |
| E-commerce Cart | 3,420.7 ms | 2,719.9 ms | 147.5 ms* | 246.5 ms | 294.1 ms | 282.8 ms | 284.4 ms | 185.6 ms | **182.4 ms** |
| 500-Row Enterprise Table + 60-Char Type | 2,656.3 ms | 1,395.6 ms | FAILED | 411.1 ms | 435.7 ms | 359.4 ms | 247.5 ms | **151.4 ms** | 151.9 ms |
| 24-Step Multi-Page Agent Loop | 6,866.5 ms | 5,090.2 ms | FAILED | **347.0 ms** | 403.4 ms | 505.8 ms | 449.3 ms | 349.0 ms | 352.0 ms |

### Suite 1: AI Agent / MCP Head-to-Head (Linux x86_64, median ms)

| Task | `@playwright/mcp` `v1.66.1` | `Thimorrow` `ec84778` named | `Thimorrow` `ec84778` step* | `raihankhan-rk` `v0.4.0` MCP | `raihankhan-rk` `v0.4.0` batch | `playwright-api` `v1.66.1` | **`v0.4.1` cold** | **`v0.4.1 --warm`** | **`v0.4.1 batch`** |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Dashboard CRUD | 2,431.7 ms | 1,697.1 ms | 119.2 ms* | 204.7 ms | 263.3 ms | 295.0 ms | 231.1 ms | 132.8 ms | **132.3 ms** |
| E-commerce Cart | 3,520.4 ms | 2,775.5 ms | 162.1 ms* | 238.4 ms | 278.1 ms | 326.2 ms | 300.1 ms | 198.0 ms | **197.0 ms** |
| 500-Row Enterprise Table + 60-Char Type | 3,068.9 ms | 1,749.6 ms | FAILED | 599.6 ms | 668.6 ms | 591.5 ms | 311.0 ms | 268.0 ms | **261.6 ms** |
| 24-Step Multi-Page Agent Loop | 7,317.5 ms | 5,453.8 ms | FAILED | 492.4 ms | 458.8 ms | 644.3 ms | 540.9 ms | 457.2 ms | **437.5 ms** |

\* *`Thimorrow` `browser_step` skips initial ARIA snapshots on navigation (only observing once at the end) and fails (`action failed`) on both the 500-row Enterprise and 24-step Multi-Page tasks.*

### Suite 2: 40-Test Sharded E2E Runner (`--workers 4`, identical `@playwright/test` specs)

| Runner & Tested Version | Passed | Win 11 Time | Win 11 Peak RAM (Chromes) | Linux Time | Linux Peak RAM (Chromes) |
| :--- | :---: | ---: | ---: | ---: | ---: |
| **`reyjakai/bloodwright v0.4.1 --share-browser`** | **40/40** | 2.99 s | **759 MiB (7)** | 3.84 s | **1,084 MiB (9)** |
| **`reyjakai/bloodwright v0.4.1`** (isolated) | **40/40** | 3.08 s | 1,143 MiB (16) | 3.78 s | 1,821 MiB (24) |
| `raihankhan-rk/bloodwright v0.4.0` (`07fca3a`) | 40/40 | **2.84 s** | 1,164 MiB (16) | **3.47 s** | 1,834 MiB (24) |
| Playwright Test `v1.66.1` (`@playwright/test`) | 40/40 | 4.05 s | 1,538 MiB (16) | 11.97 s&dagger; | 2,535 MiB (24) |
| `Thimorrow/bloodwright` `ec84778` (std & `--reuse-browser`) | 0/40 FAIL&ddagger; | — | — | — | — |

&dagger; *Transient host CPU load occurred during the Linux Playwright Test run (uncontended baseline on the same host was ~5.9&ndash;7.2 s).* &ddagger; *Thimorrow's runner fails 0/40 in `probe.verifyChecked` (`Error: Element is not attached to the DOM`) when checkbox `onchange` re-renders the list.*

### Suite 3: Official Microsoft Playwright TodoMVC Suite (`microsoft/playwright/examples/todomvc`, 24 TS Specs, `--workers 4`, Win 11)

| Runner & Tested Version | Passed | Median Wall Time | vs Official Playwright |
| :--- | :---: | ---: | ---: |
| **`reyjakai/bloodwright v0.4.1 --share-browser`** | **24/24** | **2.26 s** | **1.44&times; faster (#1)** |
| **`reyjakai/bloodwright v0.4.1`** (isolated) | **24/24** | **2.33 s** | **1.39&times; faster** |
| `raihankhan-rk/bloodwright v0.4.0` (`07fca3a`) | 24/24 | 2.35 s | 1.38&times; faster |
| `Thimorrow/bloodwright` `ec84778` (fair config) | 24/24 | 3.03 s | 1.07&times; faster |
| Microsoft Playwright Test `v1.66.1` (video off) | 24/24 | 3.25 s | 1.00&times; |

### MCP Driver Memory (Linux `/proc` `VmRSS`, excluding Chrome)

| Driver | Idle RSS | Active RSS | Reduction vs `@playwright/mcp` |
| :--- | ---: | ---: | ---: |
| `@playwright/mcp` (`node`) | 116.36 MiB | 121.05 MiB | 1.0&times; |
| `raihankhan-rk/bloodwright` (`node`) | 50.18 MiB | 50.88 MiB | 2.4&times; |
| `Thimorrow/bloodwright` (`form-test`, spawns Chrome eagerly) | 5.07 MiB | 7.04 MiB | 17.2&times; |
| **`reyjakai/bloodwright v0.4.1` (`bloodwright`, Blood + C)** | **2.70 MiB** | **3.27 MiB** | **37.0&times; less RAM** |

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

For persistent sign-in sessions (e.g., Microsoft 365 / SSO):

```json
{
  "mcpServers": {
    "bloodwright": {
      "command": "bloodwright",
      "args": ["mcp", "--profile", "work"]
    }
  }
}
```

*(Note: `--warm` is automatically disabled whenever a persistent `--profile` is active.)*

### CLI Quickstart

```sh
bloodwright open https://example.com --profile work
bloodwright frames
bloodwright snapshot --interactive
bloodwright click @e2 --frame WacFrame_Word_0
bloodwright click --force "#covered-btn"
bloodwright click --x 240 --y 180
bloodwright eval - < script.js
bloodwright eval --file script.js
bloodwright console --level error
bloodwright network --errors
bloodwright run workflow.json --json
bloodwright close
```

Optional persistent defaults in `%APPDATA%\bloodwright\config.json` (Windows) or `~/.config/bloodwright/config.json` (Linux/macOS):

```json
{
  "browserPath": "C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe",
  "profile": "work",
  "engine": "chromium",
  "timeout": 15000
}
```

See [docs/AGENTS.md](docs/AGENTS.md) and [skills/bloodwright/SKILL.md](skills/bloodwright/SKILL.md) for all 24 MCP tools, session isolation (`--session`), environment variables (`BLOODWRIGHT_BROWSER_PATH`, `BLOODWRIGHT_PROFILE`, `BLOODWRIGHT_CONFIG`, `BLOODWRIGHT_MCP_OUTPUT_DIR`), and security controls.

---

## Playwright Parity

Every optimization is verified against real `playwright-core` on the same Chromium build (**58/58** Linux tests, **55/55** Windows `chrome-headless-shell` tests, **7/7** full site-isolated Microsoft Edge OOPIF tests, **19/19** strict Playwright parity evals, and unanimous PASS from independent systems-safety & security audits):

- **Cross-Origin Frames & OOPIFs**: Unified snapshot & `@eN` refs across site-isolated OOPIFs and in-process cross-origin/`data:`/sandboxed iframes, `frames`/`browser_frames`, `--frame` targeting by index/ID/name/URL/selector, and scrolled document-coordinate hit verification with host-overlay auto-wait.
- **Selectors**: CSS, `role=` / `internal:role=` (name, regex, `disabled`, `checked`, `pressed`, `expanded`, `selected`, `level`, `include-hidden`, explicit-role override checks), `text=`, `:has-text()`, `:visible`, `data-testid=`, `xpath=`, `nth=`, `>>` chaining, `internal:control=enter-frame`, Shadow DOM descendant & `>` child combinators.
- **Actionability**: Auto-wait (`attached` / `visible` / `enabled`), exact 2-rAF animation stability (`0%` premature clicks across CSS `@keyframes`, `transition`, `rAF`, and `setInterval`) with throttled-OOPIF fallback, deep shadow-piercing hit tests, named overlay blocker reporting, `--force` / `(x, y)` pointer actions, and sticky-header & parent-over-iframe obscuration checks.
- **ARIA Snapshots**: Isolated-world traversal with composed `<slot>` projection & fallback, `display: contents`, `<details>`/`<summary>`, `<optgroup>`, `<fieldset disabled>` + `<legend>` exception, `content-visibility: hidden`, Shadow DOM `accName` scoping (`el.labels`), presentational role conflict resolution, password bullet masking, and line-level `--diff`.
- **Input & Dialogs**: Trusted `Input.dispatchMouseEvent` / `Input.dispatchKeyEvent` / `Input.insertText` (chords like `Control++`, `Numpad0`, `\t`, `\n`, emoji), `date`/`time`/`color`/`range`/`number`/`contenteditable`, automatic `beforeunload` accept & `alert`/`confirm`/`prompt` dismiss (including OOPIF dialogs).
- **Security & Hygiene**: Isolated world undetectable from main world, URL allowlist (`http`/`https`/`about:blank`), screenshot directory containment with symlink checks, untrusted MCP `profile` arg rejection, persistent-profile symlink/reparse & `SingletonLock` guards, 1 MiB line cap, 32-item batch cap, 16 in-flight cap, stripped secret-like env vars, strict private ACLs / `0700` Unix sockets, and 0 orphaned browsers or leaked profiles under concurrent stress.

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

Originally forked from [`raihankhan-rk/bloodwright`](https://github.com/raihankhan-rk/bloodwright) and extended with the native Blood + C CDP engine, isolated-world ARIA snapshotter, cross-origin OOPIF engine, persistent profiles, syscall batching, and Windows OVERLAPPED IPC. Licensed under [Apache 2.0](LICENSE). See [`CONTRIBUTING.md`](CONTRIBUTING.md) and [`CODE_OF_CONDUCT.md`](CODE_OF_CONDUCT.md).
