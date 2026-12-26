# Playwright parity evals

The suite uses Bloodwright's JavaScript Playwright adapter against a local fixture server. The pages and test requests never use external sites. Each case starts with a fresh browser context. The suite covers navigation, locators, computer use, routing, script injection, storage isolation, and PDF output.

Run from the repository root with Node.js 22.4 or later:

```sh
npm ci --ignore-scripts --prefix packages/bloodwright
node evals/parity/run.mjs --engine chromium --strict
node evals/parity/run.mjs --engine blood --json blood.json --markdown blood.md
```

Install Chrome or Chromium for `--engine chromium`, or Blood Browser for `--engine blood`. The runner searches PATH. To choose a particular executable, set `BLOODWRIGHT_BROWSER_PATH` to its path.

The scorecard prints to stdout. JSON includes each case's status, duration in milliseconds, and error on failure. The optional Markdown file contains the same scorecard as stdout. Create the report directories before running if you use custom paths.

A completed baseline exits 0 even if cases fail. With `--strict`, failed cases exit 1. Startup, usage, and report-writing errors exit 2. Chromium is the CI baseline. These cases measure behavior, not complete Playwright protocol coverage or comparative performance.
