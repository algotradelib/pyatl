"""`login()`: broker logins in the system's key store, as service `pyatl` and user `<broker>/<env>`."""

from __future__ import annotations

import getpass
import warnings
from typing import Any

from ._trade import _broker_module


def login(broker: str, env: str | None = None) -> None:
    """Asks for a broker's login and stores it in the system's key store, where `trade()` reads it.

    What is typed is not shown, and nothing is sent to the broker. A stored login is replaced.

    Parameters
    ----------
    broker : str
        One of the brokers `trade()` takes.
    env : str
        "demo" (the default where the broker has one) or "real". A broker without a demo trades real money, so its
        login is `env="real"`, written out. Where a demo account reads market data with a real login, store both.

    Raises
    ------
    ValueError
        If the broker has no such login, or a field is not in its form.
    ImportError
        Without `keyring`: `pip install "pyatl[login]"`.
    RuntimeError
        If the terminal cannot hide what is typed, or the key store fails.
    """
    try:
        import keyring
    except ImportError as error:
        raise ImportError('pyatl.login needs keyring: pip install "pyatl[login]"') from error
    brokers = _broker_module()
    env, prompts = brokers.login_prompts(broker, env)
    problem = _ask_and_store(keyring, brokers, broker, env, prompts)
    if problem is not None:
        raise problem


# The two below hold a login, so they return what to raise: their frames are in no traceback.
def _ask_and_store(keyring: Any, brokers: Any, broker: str, env: str, prompts: list[str]) -> BaseException | None:
    failed = "the login could not be read"
    try:
        with warnings.catch_warnings():
            warnings.simplefilter("error", getpass.GetPassWarning)
            answers = [getpass.getpass(f"{prompt}: ") for prompt in prompts]
        try:
            document = brokers.login_document(broker, env, answers)
        except ValueError as error:
            if type(error) is ValueError:  # the library's, which names a field and no value
                return ValueError(str(error))
            raise
        failed = "the key store did not take the login"
        keyring.set_password("pyatl", f"{broker}/{env}", document)
    except KeyboardInterrupt:
        return KeyboardInterrupt()
    except getpass.GetPassWarning:
        return RuntimeError("this terminal cannot hide what is typed: call pyatl.login in another one")
    except Exception as error:  # noqa: BLE001
        return RuntimeError(f"{failed} ({type(error).__name__})")
    return None


def stored(name: str) -> tuple[str | None, BaseException | None]:
    """The document stored as `name`, or None, and what to raise instead."""
    try:
        import keyring
        from keyring.errors import NoKeyringError
    except ImportError:
        return None, None
    try:
        return keyring.get_password("pyatl", name), None
    except NoKeyringError:
        return None, None
    except KeyboardInterrupt:
        return None, KeyboardInterrupt()
    except Exception as error:  # noqa: BLE001
        return None, RuntimeError(
            f"the key store could not be read ({type(error).__name__}): unlock it and start again"
        )
