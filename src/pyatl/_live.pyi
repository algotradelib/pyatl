from collections.abc import Sequence
from typing import Any

from ._core import Series, Settings

def trade(
    strategy: Any, series: Sequence[Series], settings: Settings, warmup: int, journal: str, limit_offset: str | None
) -> dict[str, Any]: ...
