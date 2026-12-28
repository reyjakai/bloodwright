from functools import cache
from importlib import import_module
from types import ModuleType


def playwright_api(binding: str) -> ModuleType:
    try:
        return import_module(f"playwright.{binding}")
    except ModuleNotFoundError as exc:
        if exc.name != "playwright":
            raise
        raise ImportError("Install bloodwright[playwright] to use the Playwright adapter") from None


@cache
def _managed_browser(browser_class: type) -> type:
    class ManagedBrowser(browser_class):
        @property
        def contexts(self):
            return [context for context in super().contexts if context not in self._hidden_contexts]

    return ManagedBrowser


def hide_default_context(browser) -> None:
    """Hide the context CDP attachment exposes, which Playwright's own launch does not."""
    browser._hidden_contexts = browser.contexts
    browser.__class__ = _managed_browser(type(browser))
