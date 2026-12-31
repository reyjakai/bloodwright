<p align="center">
  <img src="docs/assets/banner.png" alt="Bloodwright v0.11.0 — Native Blood + C Browser Automation & MCP Server" width="100%">
</p>

<p align="center">
  <a href="https://github.com/reyjakai/bloodwright/releases/tag/v0.12.0"><img alt="Release: v0.12.0" src="https://img.shields.io/github/v/release/reyjakai/bloodwright?color=ef4444&label=release&style=flat-square"></a>
  <a href="https://github.com/reyjakai/bloodwright/actions/workflows/ci.yml"><img alt="CI" src="https://img.shields.io/github/actions/workflow/status/reyjakai/bloodwright/ci.yml?branch=main&style=flat-square&label=CI"></a>
  <a href="https://github.com/reyjakai/bloodwright/releases/latest"><img alt="Downloads" src="https://img.shields.io/github/downloads/reyjakai/bloodwright/total?style=flat-square&color=38bdf8"></a>
  <img alt="Native binary: 1.36 MB Blood + C" src="https://img.shields.io/badge/binary-1.36%20MB%20Blood%20%2B%20C-dc2626?style=flat-square">
  <img alt="Driver RAM: 3.38 MB idle / 4.24 MB active" src="https://img.shields.io/badge/driver%20RAM-4.24%20MB%20RSS-16a34a?style=flat-square">
  <img alt="MCP 2025-11-25" src="https://img.shields.io/badge/MCP-2025--11--25-7c3aed?style=flat-square">
  <a href="LICENSE"><img alt="Apache 2.0" src="https://img.shields.io/badge/license-Apache%202.0-3b82f6?style=flat-square"></a>
</p>

<p align="center">
  <strong>#1 across Windows, Linux, Official Playwright TodoMVC &amp; Chrome 161 CLI workloads — verified against latest Dec 30 releases (<code>Thimorrow v0.2.0</code> &amp; <code>raihankhan-rk v0.6.1</code>). 40 parallel E2E tests in 0.74 s cold (<code>--in-process</code>, 6.27&times; faster than Playwright Test, &minus;48.9% RAM) / 0.53 s warm (<code>--daemon</code>, 8.68&times;!) on Windows and 1.00 s cold (4.22&times;, &minus;50.1% RAM) / 0.76 s warm (5.53&times;) on Linux. Official Microsoft Playwright TodoMVC in 0.85 s warm (3.84&times;) / 1.19 s cold (2.74&times;). 2-slot <code>--keep-warm</code> Chrome 161 CLI hits 32.5 ms (29.8&times; vs Playwright) and 5 parallel reads in 322 ms Win / 507 ms Linux (0 errors, &minus;38.7% RSS). Sweeps 4/4 MCP workflows (33&ndash;97 ms, up to 88.5&times; faster than <code>@playwright/mcp</code> and 1.3&ndash;2.1&times; faster than <code>Thimorrow v0.2.0</code> step-fast). Plus: optional Blood Browser <code>0.1.12</code> backend tested at 19/19 parity, 28.1 ms cold start &amp; &minus;95% PSS RAM on Linux!</strong><br>
  A native <a href="https://github.com/blood-lang/blood">Blood</a> + C browser automation engine, 16-worker shared-Chrome CLI daemon, sub-second parallel E2E runner, and MCP server with full Playwright parity over CDP.
</p>

<p align="center">
  <a href="#install">Install</a> &middot;
  <a href="#benchmarks">Benchmarks</a> &middot;
  <a href="#blood-browser-vs-chromium">Blood Browser vs Chromium</a> &middot;
  <a href="#mcp-setup">MCP Setup</a> &middot;
  <a href="#playwright-parity">Playwright Parity</a> &middot;
  <a href="#build-from-source">Build from Source</a> &middot;
  <a href="#js--python-sdks">JS &amp; Python SDKs</a> &middot;
  <a href="docs/ARCHITECTURE.md">Architecture</a>
</p>

---

## Why Bloodwright?

Standard MCP browser servers (`@playwright/mcp`, Node.js wrappers) pay a massive Node.js + Playwright driver + multi-megabyte `Accessibility.getFullAXTree` + 60 Hz double-rAF tax on every single agent step.

**Bloodwright `v0.11.0`** combines a single **1.36 MB standalone native Blood + C executable** (16-worker multi-threaded daemon + 2-slot pre-warmed standby `BwSharedBrowserPool` + bounded background profile cleanup + SWAR 64-bit JSON/Base64 + 8-worker MCP server) with an **8.24&times; faster sub-second parallel E2E runner**:

- **MCP Agent UX &amp; Shared-Session Attach** (`v0.12.0`) — `browser_screenshot` inside `browser_batch` emits MCP image content blocks instead of raw base64 inside JSON text; `snapshot: "diff"` inherits prior `interactive: true` mode; unified structured JSON envelopes (`url`, `title`, `snapshot`, `snapshotIsDiff`, `snapshotChanged`, `interactive`, `refsCount`) across `browser_open`, `browser_snapshot`, and fused actions plus `{ok, url}` on non-snapshot actions; actionable argument hints (`selector` &rarr; `"target"`, allowed arg lists &amp; enum hints); workspace-contained `file://` URLs inside `BLOODWRIGHT_MCP_OUTPUT_DIR` / working directory; and default-context external browser attach (`cdpUrl: "auto"`, `--cdp-url auto`, `BLOODWRIGHT_CDP_URL`, or `config.json`) sharing the user's signed-in cookies/tabs without clobbering existing tabs.
- **Single-Syscall 1-Packet RFC 6455 &amp; Pipe CDP Batching** (`v0.11.0`) — `encodeWsTextBatch` and `CDPClient.sendBatch` coalesce `DirectPage.#attach`, `Mouse.click`, `Mouse.downUp`, `DirectPage.press`, `Page.resetForRecycle`, and motion-tracker setup into a single allocated buffer, a single CSPRNG mask call, and a single `socket.write()` syscall.
- **Opt-In `--in-process` Concurrent E2E Scheduler &amp; Warm Persistent `--daemon` Test Runner** (`v0.11.0`) — keeps default `fork()` process isolation while adding `bloodwright test --workers 4 --in-process` (1 V8 isolate + 1 multiplexed WS + shared Chrome: **`0.63 s` cold / 5.55&times; faster / &minus;53.2% RAM on Windows**, **`1.00 s` cold / 4.22&times; faster / &minus;50.1% RAM on Linux**) and `bloodwright test --workers 4 --daemon` (warm persistent Node + Chrome + pre-warmed `BrowserContext`/`Page` standby slots, `?bw_run=N` ESM cache-busting, 256-bit token auth, idle auto-exit: **`0.42 s` warm / 8.24&times; on Windows**, **`0.76 s` warm / 5.53&times; on Linux**, and **Official Microsoft Playwright TodoMVC 24 TS specs in `0.85 s` — 3.84&times; faster, only sub-second runner!**).
- **2-Slot Pre-Warmed Standby Tabs inside `BwSharedBrowser` (`--keep-warm`) + Cross-Context Target Isolation** (`v0.11.0`) — default mode stays strictly cold (0 idle Chrome processes after `close`), while opt-in `--keep-warm` maintains 2 pre-attached isolated `BrowserContext` standby tabs with eager background refill and a `pending_browser_ctx` guard preventing cross-context target bleed under parallel bursts: **Chrome 161 cold-equivalent drops to `32.5 ms` Win (29.8&times; vs Playwright) / `80.5 ms` Linux (13.9&times;), form submit `54.4 ms` (23.3&times;), 200-row table `50.2 ms` (17.5&times;), and 5 parallel reads in `321.9 ms` Win (3.96&times;) / `506.9 ms` Linux (2.93&times;) with 0 errors and &minus;38.7% RSS**.
- **Bounded Background Ephemeral Profile Cleanup (`bw_async_rmdir`)** (`v0.11.0`) — a 64-slot ring queue + joinable worker thread moves Windows Defender retry loops off the synchronous `close` critical path while draining cleanly before `daemon stop` replies or MCP EOF (0 leaked temp dirs).
- **SWAR 64-Bit JSON Scanner/Serializer, Fast Job-Object Close &amp; Zero Node.js Runtime** — portable C99 8-byte SWAR string scan/escape + 4-char unrolled Base64 decode, sole-ref Job-Object teardown, starting in **~3 ms** with **3.38 MiB idle / 4.24 MiB active RSS** (**28.5&times; less driver RAM** than `@playwright/mcp`).
- **27 Native MCP Tools** — full cross-origin OOPIF &amp; iframe support (`browser_frames`, unified `@eN` refs, `--frame`), native `browser_route`/`blockAssets`, `browser_dialog`, `browser_upload`, Set-of-Mark annotated screenshots (`annotate: true`), `docStyleFlags` ARIA + FNV-1a diff, `MutationObserver` `waitPrep`, persistent `--profile` sign-in sessions, `config.json`, and Windows PowerShell-proof `eval -` / `eval --file`.

<p align="center">
  <img src="docs/assets/architecture.png" alt="Inside Bloodwright v0.11.0 — Architecture & Speed Engine (1-Packet CDP Batching, --in-process & --daemon E2E Runner, 2-Slot Standby Tabs & Async Profile Cleanup)" width="100%">
</p>

---

## Install

### Prebuilt Native Binaries (Recommended — Zero Dependencies)

Download from **[GitHub Releases (`v0.12.0`)](https://github.com/reyjakai/bloodwright/releases/tag/v0.12.0)**:

| Platform | Binary | Size | Download |
| :--- | :--- | ---: | :--- |
| **Windows x64** | `bloodwright.exe` | 1.32 MiB | [Download `bloodwright.exe`](https://github.com/reyjakai/bloodwright/releases/download/v0.12.0/bloodwright.exe) |
| **Linux x64** | `bloodwright-linux-x86_64` | 1.35 MiB | [Download `bloodwright-linux-x86_64`](https://github.com/reyjakai/bloodwright/releases/download/v0.12.0/bloodwright-linux-x86_64) |
| **Checksums** | `SHA256SUMS.txt` | — | [View `SHA256SUMS.txt`](https://github.com/reyjakai/bloodwright/releases/download/v0.12.0/SHA256SUMS.txt) |

**Linux x64 quick install:**

```sh
mkdir -p ~/.local/bin
curl -fsSL https://github.com/reyjakai/bloodwright/releases/download/v0.12.0/bloodwright-linux-x86_64 -o ~/.local/bin/bloodwright
chmod +x ~/.local/bin/bloodwright
bloodwright --version
```

**Windows x64 quick install (PowerShell):**

```powershell
New-Item -ItemType Directory -Force "$env:USERPROFILE\.local\bin" | Out-Null
Invoke-WebRequest https://github.com/reyjakai/bloodwright/releases/download/v0.12.0/bloodwright.exe -OutFile "$env:USERPROFILE\.local\bin\bloodwright.exe"
& "$env:USERPROFILE\.local\bin\bloodwright.exe" --version
```

**Agent Skill:**

```sh
npx skills add reyjakai/bloodwright --skill bloodwright
```

---

## Benchmarks

<p align="center">
  <img src="docs/assets/bloodwright-v0.11.0-benchmarks.png" alt="Bloodwright v0.11.0 Head-to-Head Benchmarks vs Playwright v1.66.1, Thimorrow perf/fresh-tabs bbb3bcd, raihankhan-rk v0.5.1 ac9b434, and Blood Browser 0.1.12 vs Chromium 159" width="100%">
</p>

All arms execute the **exact same Chromium binary** (`chrome-headless-shell 158.0.8127.88` for Suites 1, 2 &amp; 4; full Chrome `161` for Suite 3; `chrome-headless-shell 159.0.8154.112` vs `blood-browser 0.1.12` for Suite 5), verified DOM state, and alternating runs per task via [`benchmarks/compare-all-bench.mjs`](benchmarks/compare-all-bench.mjs).

**Exact tested versions (Dec 30, 2026 — Windows 11 refreshed on latest `v0.12.0` / `v0.2.0` / `v0.6.1`; Linux suites on `v0.11.0`):**
- **`reyjakai/bloodwright`**: `v0.12.0` (`bc7e819`, Blood `0.0.28` + C native binary `1.32 MiB` Win; MCP batch image blocks, sticky interactive diff, unified JSON envelopes, arg hints, workspace `file://`, `cdpUrl: "auto"` default-context attach, 2-slot `--keep-warm` standby tabs, 1-packet WS/pipe batching, `--in-process` &amp; `--daemon` E2E runner)
- **`raihankhan-rk/bloodwright`**: `v0.6.1` (`23b7043`, Node `--warm` + `--share-browser` + verified action outcomes + runner route/clock/storageState; Linux table from `v0.5.1` `ac9b434`)
- **`Thimorrow/bloodwright`**: `v0.2.0` (`b9b3926`, official npm release on Blood `0.0.26` + Node `v24.24.0`, two-context ping-pong reuse `PW_TEST_REUSE_CONTEXT=1`, `--reuse-browser`, 1-rAF clicks, `BLOOD_ADAPTIVE_CLICKS=1 BLOOD_CLICK_ACK=1`; Linux table from `perf/fresh-tabs` `bbb3bcd`)
- **`Playwright`**: `v1.66.1` (`@playwright/mcp`, `playwright-core`, `@playwright/test`)
- **`Blood Browser`**: `v0.1.12` (`context-dot-dev/blood-browser`, Linux x86_64 `26.3 MiB` standalone binary vs `chrome-headless-shell 159.0.8154.112` `280.6 MiB` bundle)

### Suite 1: AI Agent / MCP Head-to-Head (Windows 11 x64, 3 alternating runs, median ms)

| Task | `@playwright/mcp` | `playwright-api` | `Thimorrow v0.2.0` named | `Thimorrow v0.2.0` step* | `Thimorrow v0.2.0` step-fast* | `RK v0.6.1` cold | `RK v0.6.1` warm | `RK v0.6.1` batch | **`v0.12.0` cold** | **`v0.12.0 --warm`** | **`v0.12.0 batch`** |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Dashboard CRUD | 2,382.9 ms | 254.8 ms | 1,671.2 ms | 133.3 ms* | 71.1 ms* | 244.3 ms | 101.2 ms | 134.0 ms | 150.4 ms | 35.2 ms | **33.1 ms (72.0&times;)** |
| E-commerce Cart | 3,432.0 ms | 300.3 ms | 2,728.7 ms | 165.9 ms* | 73.6 ms* | 265.5 ms | 112.2 ms | 180.0 ms | 158.5 ms | **38.8 ms (88.5&times;)** | 46.0 ms (74.6&times;) |
| 500-Row Enterprise SPA | 2,751.5 ms | 422.2 ms | 1,508.7 ms | 149.2 ms* | 112.7 ms* | 356.8 ms | 210.5 ms | 209.7 ms | 213.4 ms | 85.2 ms | **83.8 ms (32.8&times;)** |
| 22-Step Multi-Page Loop | 6,962.1 ms | 515.6 ms | 5,171.9 ms | 325.4 ms* | 169.3 ms* | 387.9 ms | 231.8 ms | 284.0 ms | 227.3 ms | 100.5 ms | **96.8 ms (71.9&times;)** |

### Suite 1: AI Agent / MCP Head-to-Head (Linux x86_64, 3 alternating runs, median ms — `v0.11.0`)

| Task | `@playwright/mcp` | `playwright-api` | `Thimorrow` named | `Thimorrow` step* | `Thimorrow` step-fast* | `RK v0.5.1` Node (cold / warm) | `RK v0.5.1` **Native Blood** (cold / warm / batch) | **`v0.11.0` cold** | **`v0.11.0 --warm`** | **`v0.11.0 batch`** |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Dashboard CRUD | 2,500.5 ms | 234.3 ms | 1,718.6 ms | 106.4 ms* | **49.8 ms*** | 157.8 / 133.3 ms | 372.7 / 207.4 / 277.4 ms | 115.5 ms | 80.7 ms | **52.6 ms (47.5&times;)** |
| E-commerce Cart | 3,695.1 ms | 328.1 ms | 2,844.2 ms | 152.9 ms* | **54.8 ms*** | 179.6 / 165.0 ms | 415.4 / 265.0 / 310.4 ms | 111.9 ms | **61.0 ms (60.6&times;)** | 65.8 ms |
| 500-Row Enterprise SPA | 3,190.9 ms | 439.2 ms | 1,945.6 ms | 130.4 ms* | **99.2 ms*** | 289.2 / 253.9 ms | 571.9 / 302.7 / 424.6 ms | 190.2 ms | **137.4 ms (23.2&times;)** | 164.2 ms |
| 22-Step Multi-Page Loop | 7,776.9 ms | 751.6 ms | 5,713.3 ms | 356.5 ms* | 152.0 ms* | 335.7 / 406.7 ms | 621.6 / 389.1 / 478.4 ms | 210.5 ms | **142.3 ms (54.7&times;)** | 158.7 ms |

\* *`Thimorrow` `browser_step` (`step-fast` uses `BLOOD_ADAPTIVE_CLICKS=1 BLOOD_CLICK_ACK=1`) skips initial ARIA snapshots on navigation (only observing once at the end) and uses instant `fill` instead of 60-char keystroke `type` on Enterprise. `reyjakai v0.12.0` captures full initial + diff ARIA snapshots with structured JSON envelopes and runs 60-char keystrokes, yet still beats `Thimorrow v0.2.0` `step-fast` across all 4/4 Windows workflows (by 1.34&ndash;2.15&times;).*

### Suite 2: 40-Test Sharded E2E Runner (`--workers 4`, identical `@playwright/test` specs, 100% PASS all arms)

| Runner &amp; Tested Version | Passed | Win 11 Time (Dec 30 latest) | Win 11 Peak RAM (Chromes) | Linux Time (`v0.11.0`) | Linux Peak RAM (Chromes) |
| :--- | :---: | ---: | ---: | ---: | ---: |
| **`reyjakai/bloodwright v0.12.0 --daemon` (warm)** | **40/40** | **0.53 s (8.68&times;)** | 955 MiB (11) (&minus;38%) | **0.76 s (5.53&times;)** | 1,435 MiB (13) (&minus;46%) |
| **`reyjakai/bloodwright v0.12.0 --in-process` (cold)** | **40/40** | **0.74 s (6.27&times;)** | 788 MiB (11) (&minus;48.9%) | **1.00 s (4.22&times;)** | 1,332 MiB (13) (&minus;50.1%) |
| **`reyjakai/bloodwright v0.12.0 --share-browser`** | **40/40** | 0.78 s (5.88&times;) | 967 MiB (11) (&minus;37%) | 1.07 s (3.92&times;) | 1,547 MiB (13) (&minus;42%) |
| **`reyjakai/bloodwright v0.12.0`** (isolated) | **40/40** | 0.85 s (5.42&times;) | 1,338 MiB (20) | 1.22 s (3.44&times;) | 2,312 MiB (28) |
| `Thimorrow v0.2.0` (`--reuse-browser` + two-ctx + adaptive + ack) | 40/40 | 1.58 s (2.91&times;) | ~1,812 MiB (20) | 1.38 s (3.06&times;) | 2,011 MiB (24) |
| `Thimorrow v0.2.0` (`two-ctx + adaptive + ack`) | 40/40 | 1.74 s (2.65&times;) | 1,812 MiB (20) | — | — |
| `Thimorrow v0.2.0` (`PW_TEST_REUSE_CONTEXT=1` two-ctx) | 40/40 | 2.61 s (1.77&times;) | 1,852 MiB (20) | — | — |
| `raihankhan-rk/bloodwright v0.6.1` (`--share-browser`) | 40/40 | 2.91 s (1.58&times;) | **761 MiB (7)** | 2.58 s (1.63&times;) | **1,099 MiB (9)** |
| `raihankhan-rk/bloodwright v0.6.1` (default) | 40/40 | 2.93 s (1.57&times;) | 1,200 MiB (16) | 2.63 s (1.60&times;) | 1,864 MiB (24) |
| `Thimorrow v0.2.0` (default) | 40/40 | 2.95 s (1.57&times;) | 1,716 MiB (20) | 2.30 s (1.83&times;) | 2,508 MiB (32) |
| Playwright Test `v1.66.1` (`@playwright/test`) | 40/40 | 4.61 s (1.00&times;) | 1,542 MiB (16) | 4.21 s (1.00&times;) | 2,670 MiB (24) |

### Suite 3: Full-Chrome 161 CLI &amp; Multi-Session Parallel Daemon (Same Chrome 161, Cold vs Opt-In `--keep-warm`)

| Task (Chrome 161) | Playwright `v1.66.1` | **`v0.11.0` Cold (0 idle)** | **`v0.11.0 --keep-warm`** | Speedup (Cold / Keep-Warm) |
| :--- | ---: | ---: | ---: | ---: |
| Cold start (Win 11) | 967 ms | **371.1 ms** | **32.5 ms** | **2.61&times; / 29.8&times;** |
| Cold start (Linux) | 1,122 ms | **322.6 ms** | **80.5 ms** | **3.48&times; / 13.9&times;** |
| Read `example.com` (Win 11) | 1,058 ms | **396.6 ms** | **90.0 ms** | **2.67&times; / 11.8&times;** |
| Read `example.com` (Linux) | 1,249 ms | **377.3 ms** | **115.8 ms** | **3.31&times; / 10.8&times;** |
| Fill &amp; submit form (Win 11) | 1,270 ms | **395.2 ms** | **54.4 ms** | **3.21&times; / 23.3&times;** |
| Fill &amp; submit form (Linux) | 1,220 ms | **496.0 ms** | **77.7 ms** | **2.46&times; / 15.7&times;** |
| Extract 200-row table (Win 11) | 881 ms | **384.5 ms** | **50.2 ms** | **2.29&times; / 17.5&times;** |
| Extract 200-row table (Linux) | 1,014 ms | **485.5 ms** | **75.1 ms** | **2.09&times; / 13.5&times;** |
| Multi-step click flow (Win 11) | 1,570 ms | **673.7 ms** | **351.7 ms** | **2.33&times; / 4.46&times;** |
| Multi-step click flow (Linux) | 1,567 ms | **1,019.3 ms** | **632.6 ms** | **1.54&times; / 2.48&times;** |
| Full-page screenshot (Win 11) | 1,314 ms | **553.0 ms** | **199.4 ms** | **2.38&times; / 6.59&times;** |
| Full-page screenshot (Linux) | 1,133 ms | **634.5 ms** | **246.9 ms** | **1.79&times; / 4.59&times;** |
| Wait delayed 500 ms (Win 11) | 1,712 ms | **855.4 ms** | **541.3 ms** | **2.00&times; / 3.16&times;** |
| Wait delayed 500 ms (Linux) | 1,727 ms | **968.6 ms** | **567.3 ms** | **1.78&times; / 3.04&times;** |
| **5 parallel reads (1 daemon, Win 11)** | 1,275 ms | **678.5 ms** | **321.9 ms** (0 errs) | **1.88&times; / 3.96&times;** |
| **5 parallel reads (1 daemon, Linux)** | 1,486 ms | **796.5 ms** | **506.9 ms** (0 errs) | **1.87&times; / 2.93&times; &middot; &minus;38.7% RSS** (1,248 vs 2,035 MiB; 382 PSS) |

### Suite 4: Official Microsoft Playwright TodoMVC Suite (`microsoft/playwright/examples/todomvc`, 24 TS Specs, `--workers 4`, Win 11, same Chrome 158)

| Runner &amp; Tested Branch | Passed | Median Wall Time | vs Official Playwright |
| :--- | :---: | ---: | ---: |
| **`reyjakai/bloodwright v0.11.0 --daemon` (warm)** | **24/24** | **0.85 s** *(848 ms)* | **3.84&times; faster (#1, only sub-second!)** |
| **`reyjakai/bloodwright v0.11.0 --in-process` (cold)** | **24/24** | **1.19 s** *(1,192 ms)* | **2.74&times; faster** |
| **`reyjakai/bloodwright v0.11.0 --share-browser`** | **24/24** | 1.26 s *(1,265 ms)* | 2.58&times; faster |
| `Thimorrow perf/fresh-tabs` (`bbb3bcd`, fresh-tabs + adaptive) | 24/24 | 2.09 s | 1.56&times; faster |
| `raihankhan-rk/bloodwright v0.5.1` (`--share-browser`) | 24/24 | 2.23 s | 1.46&times; faster |
| `raihankhan-rk/bloodwright v0.5.1` (default) | 24/24 | 2.35 s | 1.39&times; faster |
| `Thimorrow perf/fresh-tabs` (`bbb3bcd`, default) | 24/24 | 2.97 s | 1.10&times; faster |
| Microsoft Playwright Test `v1.66.1` | 24/24 | 3.26 s *(3,260 ms)* | 1.00&times; |

---

## Blood Browser vs Chromium

Bloodwright can drive either **Chromium/Chrome/Edge/Brave** (`--engine chromium`, default) or Yahia Bakour's standalone **[Blood Browser](https://github.com/context-dot-dev/blood-browser)** (`--engine blood`). We benchmarked **`blood-browser 0.1.12`** (`26.3 MiB` standalone binary) head-to-head against **`chrome-headless-shell 159.0.8154.112`** (`280.6 MiB` bundle) on Linux x86_64 (`palantir`, Intel i9-11900H, local fixtures, 5-run median + off-thread `/proc/<pid>/smaps_rollup` PSS sampling), both driven by `bloodwright v0.11.0`:

| Workload (`bloodwright v0.11.0`, Linux x64) | Blood Browser `0.1.12` (cold / warm) | Chromium `159` (cold / warm) | Blood Peak RSS / PSS | Chromium Peak RSS / PSS | Verdict |
| :--- | ---: | ---: | ---: | ---: | :--- |
| **Playwright Parity Evals** (`evals/parity/run.mjs`) | **19/19 PASS** (`1,555 ms` sum) | **19/19 PASS** (`2,355 ms` sum) | — | — | **100% pass on both** |
| **CLI Cold Start** (`about:blank`) | **28.1 ms** / **13.8 ms** | 129.0 ms / 21.9 ms | **32.8 / 20.2 MiB** (1 proc) | 413.7 / 392.4 MiB (7 procs) | **4.59&times; faster cold &middot; &minus;94.9% PSS** |
| **CLI Read Page** (`/article`) | **32.2 ms** / **17.3 ms** | 141.8 ms / 35.8 ms | **34.9 / 22.8 MiB** | 432.0 / 241.4 MiB | **4.40&times; faster cold &middot; &minus;90.6% PSS** |
| **CLI Extract 200-Row Table** | **36.6 ms** / **19.0 ms** | 150.8 ms / 46.2 ms | **35.5 / 23.6 MiB** | 433.3 / 357.3 MiB | **4.12&times; faster cold &middot; &minus;93.4% PSS** |
| **CLI Form Fill &amp; Submit** | **82.0 ms** / 67.3 ms | 157.8 ms / **48.6 ms** | **43.6 / 30.8 MiB** | 436.6 / 241.0 MiB | **1.92&times; cold**; Cr warm 1.38&times; |
| **CLI Full-Page Screenshot** (valid PNG) | **73.2 ms** / **58.9 ms** | 418.3 ms / 271.2 ms | **52.7 / 48.0 MiB** | 521.2 / 291.2 MiB | **5.71&times; cold / 4.60&times; warm &middot; &minus;83.5% PSS** |
| **CLI ARIA Snapshot** (`/dashboard`) | **42.8 ms** / **28.3 ms** | 143.0 ms / 35.7 ms | **43.9 / 35.9 MiB** | 433.0 / 237.9 MiB | **3.34&times; faster cold &middot; &minus;84.9% PSS** |
| **CLI 5 Parallel Reads** (1 daemon) | **48.1 ms** / **47.8 ms** | 187.8 ms / 91.5 ms | **156.9 / 71.2 MiB** (5 procs) | 806.4 / 501.8 MiB (11 procs) | **3.90&times; faster cold &middot; &minus;85.8% PSS** |
| **40-Test Parallel E2E** (`--workers 4`) | **0.96 s** (40/40 cold) | 0.91 s (`--in-process`) / **0.69 s** (`--daemon`) | **573.4 / 207.7 MiB** (4 procs) | 1,426.5 / 633.9 MiB (14 procs) | **&minus;67.2% PSS**; Cr `--daemon` 1.39&times; faster |
| **MCP Dashboard / Store / Enterprise / Warm-Loop** | 138 / 171 / **206** / 379 ms cold (`126–367 ms` warm) | 137 / 139 / 221 / 245 ms cold (**44–150 ms** warm) | **43–55 / 31–43 MiB** | 474–510 / 256–285 MiB | **&minus;85–88% PSS**; warm Blink/V8 **1.5–3.6&times; faster** |

**Honest takeaway:**
- **When to use Blood Browser (`--engine blood`):** Trusted local fixtures, internal CI, high-density Linux scraping/rendering, or low-RAM containers — **10.7&times; smaller binary (`26.3 MiB`)**, **4&ndash;6&times; faster cold starts &amp; screenshots**, **85&ndash;95% less PSS RAM**, and **19/19 parity + 40/40 E2E passing**!
- **When to use Chromium (`--engine chromium`, default):** Untrusted public web, authenticated sign-in profiles, Windows CDP (Blood Browser `v0.1.12` Windows build does not expose CDP yet — Linux/WSL only), or peak warm interactive MCP/E2E speed (where pre-warmed Blink/V8 + `--daemon` still leads by **1.4&ndash;3.6&times;**). Blood Browser uses unaudited TLS and non-sandboxed workers — never use it with untrusted pages or credentials.

### MCP Driver Memory (Linux `/proc` `VmRSS`, excluding Chrome)

| Driver | Binary Size (Linux) | Idle RSS | Active RSS | Reduction vs `@playwright/mcp` |
| :--- | ---: | ---: | ---: | ---: |
| `@playwright/mcp` (`node`) | — | 116.36 MiB | 121.05 MiB | 1.0&times; |
| `raihankhan-rk/bloodwright` (`node`) | — | 50.18 MiB | 50.88 MiB | 2.4&times; |
| `Thimorrow/bloodwright` `bbb3bcd` (`form-test`) | 5.29 MiB | 5.02 MiB | 6.99 MiB | 17.3&times; |
| **`reyjakai/bloodwright v0.11.0`** (`bloodwright`, Blood + C) | 1.35 MiB | 3.38 MiB | 4.24 MiB | **28.5&times; less RAM** |
| `raihankhan-rk/bloodwright v0.5.1` (`mcp --native`, Linux-only) | **1.21 MiB** | **2.50 MiB** | **2.81 MiB** | **43.1&times; less RAM** |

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

Or use `--keep-warm` (zero eager Chrome at startup; keeps the exact launched Chrome host warm with **2 pre-attached standby tabs** for 30 s — configurable via `BLOODWRIGHT_KEEP_ALIVE_MS` — and automatically reaps when idle):

```json
{
  "mcpServers": {
    "bloodwright": {
      "command": "bloodwright",
      "args": ["mcp", "--keep-warm"]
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

Or attach directly to your running signed-in Chrome / Edge / Brave (after enabling `chrome://inspect/#remote-debugging` or launching with `--remote-debugging-port=9222`) using `--cdp-url auto`, `BLOODWRIGHT_CDP_URL=auto`, or per-call `cdpUrl: "auto"` on `browser_open` — shares the browser's default profile/cookies without overwriting your open tabs:

```json
{
  "mcpServers": {
    "bloodwright": {
      "command": "bloodwright",
      "args": ["mcp", "--cdp-url", "auto"]
    }
  }
}
```

*(Note: `--warm` is automatically disabled whenever a persistent `--profile` or `--cdp-url` is active.)*

### CLI Quickstart

```sh
bloodwright daemon start --keep-warm
bloodwright open https://example.com --profile work --block-assets
bloodwright frames
bloodwright snapshot --interactive
bloodwright screenshot page.png --annotate
bloodwright route add "*analytics*" --abort
bloodwright route add "*/api/user" --status 200 --body '{"ok":true}' --content-type application/json
bloodwright dialog policy --accept --prompt-text "yes"
bloodwright upload "#file-input" ./report.pdf
bloodwright click @e2 --frame WacFrame_Word_0
bloodwright click --force "#covered-btn"
bloodwright click --x 240 --y 180
bloodwright eval - < script.js
bloodwright eval --file script.js
bloodwright console --level error
bloodwright network --errors
bloodwright run workflow.json --json

# Parallel E2E runner modes:
bloodwright test --workers 4 --in-process   # 0.63 s Win / 1.00 s Linux cold (-53% RAM)
bloodwright test --workers 4 --daemon       # 0.42 s Win / 0.76 s Linux warm (0.85 s TodoMVC)
bloodwright test --daemon-stop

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

See [docs/AGENTS.md](docs/AGENTS.md) and [skills/bloodwright/SKILL.md](skills/bloodwright/SKILL.md) for all **27 MCP tools**, session isolation (`--session`), environment variables (`BLOODWRIGHT_BROWSER_PATH`, `BLOODWRIGHT_PROFILE`, `BLOODWRIGHT_CONFIG`, `BLOODWRIGHT_KEEP_ALIVE_MS`, `BLOODWRIGHT_MCP_OUTPUT_DIR`), and security controls.

---

## Playwright Parity

Every optimization is verified against real `playwright-core` on the same Chromium build (**84/84** Linux core tests + **5/5** `optional-playwright`, **81/81** Windows `chrome-headless-shell` tests, **12/12** palantir tests, **24/24** Official Microsoft Playwright TodoMVC TypeScript specs, **19/19** strict Playwright parity evals on both Chromium and Blood Browser, **6/6** GitHub Actions CI jobs, and unanimous **PASS (0 Critical, 0 Major, 0 Minor)** from two independent systems-safety &amp; parity auditors):

- **Network Interception, Dialogs &amp; File Uploads**: Native `browser_route` / `page.route()` + `unroute()` (Playwright glob semantics, LIFO ordering, `abort`/`fulfill`/`fallback`, `Uint8Array` binary bodies, `blockAssets`, OOPIF support), `browser_dialog` / `page.on('dialog', ...)` (`alert`/`confirm`/`prompt`/`beforeunload`, `events.once(page, 'dialog')` deferred accept), and `browser_upload` / `locator.setInputFiles()` across Shadow DOM and OOPIFs.
- **Cross-Origin Frames &amp; OOPIFs**: Unified snapshot &amp; `@eN` refs across site-isolated OOPIFs and in-process cross-origin/`data:`/sandboxed iframes, `frames`/`browser_frames`, `--frame` targeting by index/ID/name/URL/selector, and scrolled document-coordinate hit verification with host-overlay auto-wait.
- **Selectors**: CSS, `role=` / `internal:role=` (name, regex, `disabled`, `checked`, `pressed`, `expanded`, `selected`, `level`, `include-hidden`, explicit-role override checks), `text=`, `:has-text()`, `:visible`, `data-testid=`, `xpath=`, `nth=`, `>>` chaining, `internal:control=enter-frame`, Shadow DOM descendant &amp; `>` child combinators.
- **Actionability**: Auto-wait (`attached` / `visible` / `enabled`), zero-rAF verified static click fast path backed by a zero-global CSPRNG main-world motion tracker with automatic fail-closed 2-rAF stability verification on `@keyframes`, CSS `transition`, `rAF`, `setInterval`, chained `setTimeout`, scroll, font loading, or cross-origin OOPIFs (`0%` premature clicks), deep shadow-piercing hit tests, named overlay blocker reporting, `--force` / `(x, y)` pointer actions, and sticky-header &amp; parent-over-iframe obscuration checks.
- **ARIA Snapshots &amp; Set-of-Mark**: Isolated-world traversal with composed `<slot>` projection &amp; fallback, `display: contents`, `<details>`/`<summary>`, `<optgroup>`, `<fieldset disabled>` + `<legend>` exception, `content-visibility: hidden`, Shadow DOM `accName` scoping (`el.labels`), presentational role conflict resolution, password bullet masking, line-level `--diff`, and Set-of-Mark annotated screenshots (`annotate: true`).
- **Input &amp; Security Hygiene**: Trusted `Input.dispatchMouseEvent` / `Input.dispatchKeyEvent` / `Input.insertText` (chords like `Control++`, `Numpad0`, `\t`, `\n`, emoji), `date`/`time`/`color`/`range`/`number`/`contenteditable`, zero leaked globals in main world, URL allowlist (`http`/`https`/`about:blank`), screenshot/upload directory containment with regular-file &amp; Windows DOS device checks, untrusted MCP `profile` arg rejection, persistent-profile symlink/reparse &amp; `SingletonLock` guards, `pending_browser_ctx` cross-context isolation, 1 MiB line cap, 32-item batch cap, 16 in-flight cap, stripped secret-like env vars, strict private ACLs / `0700` Unix sockets + 256-bit `timingSafeEqual` daemon tokens, and 0 orphaned browsers or leaked profiles under concurrent stress.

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

Run the full test &amp; Playwright parity suites:

```sh
cd ../packages/bloodwright
npm ci --ignore-scripts
npm test
cd ../..
node evals/parity/run.mjs --engine chromium --strict
```

---

## JS &amp; Python SDKs

This repository also includes the JS/TS (`packages/bloodwright`) and Python (`python/`) Playwright adapter and direct CDP SDKs from upstream:

- **JS/TS**: `packages/bloodwright` (`chromium`, `bloodwright-core/direct`, `bloodwright-core/test`, and the `bloodwright test` runner) — see [`packages/bloodwright/README.md`](packages/bloodwright/README.md).
- **Python**: `python/` (`sync_playwright`, `async_playwright`, `launch_direct`, `connect_direct`) — see [`python/README.md`](python/README.md) and [`docs/MIGRATION.md`](docs/MIGRATION.md).

---

## Security &amp; Limitations

- Blood Browser is optional and uses an unaudited TLS implementation without an OS security sandbox — use Chromium/Chrome/Edge/Brave (`--engine chromium`) for untrusted sites or credentials. See [`SECURITY.md`](SECURITY.md).
- `browser_eval` runs in the active page context by design; run `bloodwright mcp` only for trusted local clients.
- See [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) and [`docs/MIGRATION.md`](docs/MIGRATION.md) for architecture details and compatibility notes.

## Upstream Attribution &amp; License

Originally forked from [`raihankhan-rk/bloodwright`](https://github.com/raihankhan-rk/bloodwright) and extended with the native Blood + C CDP engine, 2-slot `--keep-warm` standby tabs, bounded background profile cleanup, SWAR 64-bit JSON/Base64, fast Job-Object close, zero-rAF motion tracker, isolated-world ARIA snapshotter, cross-origin OOPIF engine, native route/dialog/upload &amp; Set-of-Mark screenshots, persistent profiles, 1-packet WS/pipe batching, and `--in-process` / `--daemon` / `--threads` E2E runner. Licensed under [Apache 2.0](LICENSE). See [`CONTRIBUTING.md`](CONTRIBUTING.md) and [`CODE_OF_CONDUCT.md`](CODE_OF_CONDUCT.md).
