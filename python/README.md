# Bloodwright

Bloodwright is a Python SDK for launching Chromium-family browsers and
attaching to Chrome DevTools Protocol (CDP) endpoints. Use the optional
Playwright adapter to keep Playwright's locators and assertions, or the direct
CDP client without installing Playwright. The current stable release is `0.2.0`.

## Install

[`bloodwright` is available on PyPI](https://pypi.org/project/bloodwright/) and requires Python 3.10 or later. For the Playwright adapter:

```sh
pip install 'bloodwright[playwright]'
# Or, in a uv project:
uv add 'bloodwright[playwright]'
```

## Playwright quickstart

With Chrome or Chromium on your PATH:

```python
from bloodwright.sync_api import sync_playwright

with sync_playwright() as p:
    browser = p.chromium.launch(engine="chromium")
    page = browser.new_page()
    page.set_content("<title>Bloodwright quickstart</title>")
    print(page.title())
    browser.close()
```

## Audio and video

Chrome blocks unmuted autoplay until the user interacts with the page. Pass `autoplay=True` to test media without that gesture, and `mute_audio=True` to silence output:

```python
browser = p.chromium.launch(engine="chromium", autoplay=True, mute_audio=True)
```

See [audio and video](https://github.com/raihankhan-rk/bloodwright/blob/main/docs/MIGRATION.md#audio-and-video) for codec and browser limits.

## Direct CDP quickstart

For raw CDP without Playwright, install the base package:

```sh
pip install bloodwright
# Or, in a uv project:
uv add bloodwright
```

With Chrome or Chromium on your PATH:

```python
from bloodwright import launch_direct

with launch_direct(engine="chromium") as cdp:
    print(cdp.send("Browser.getVersion")["product"])
```

See the [migration guide](https://github.com/raihankhan-rk/bloodwright/blob/main/docs/MIGRATION.md)
for async examples, remote endpoints, and compatibility limits.

Licensed under [Apache 2.0](https://github.com/raihankhan-rk/bloodwright/blob/main/LICENSE).
