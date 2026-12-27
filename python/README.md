# Bloodwright

Bloodwright is a pre-alpha Python SDK for launching Chromium-family browsers and
attaching to Chrome DevTools Protocol (CDP) endpoints. Use the optional
Playwright adapter to keep Playwright's locators and assertions, or the direct
CDP client without installing Playwright.

## Install

Bloodwright requires Python 3.10 or later. For the Playwright adapter:

```sh
python -m pip install --pre 'bloodwright[playwright]'
```

With Chrome or Chromium installed:

```python
from bloodwright.sync_api import sync_playwright

with sync_playwright() as playwright:
    browser = playwright.chromium.launch(engine="chromium")
    browser.close()
```

Install `bloodwright` without the extra if you only need the direct CDP client.
See the [migration guide](https://github.com/raihankhan-rk/bloodwright/blob/main/docs/MIGRATION.md)
for async examples, remote endpoints, and compatibility limits.

Licensed under [Apache 2.0](https://github.com/raihankhan-rk/bloodwright/blob/main/LICENSE).
