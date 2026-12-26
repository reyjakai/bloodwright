from importlib import import_module
from types import ModuleType


def playwright_api(binding: str) -> ModuleType:
    try:
        return import_module(f"playwright.{binding}")
    except ModuleNotFoundError as exc:
        if exc.name != "playwright":
            raise
        raise ImportError("Install bloodwright[playwright] to use the Playwright adapter") from None
