# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Alurix
"""Control an Alurix Smart Lamp Kit over USB — the HTTP API, on a cable."""

from .client import (
    AmbiguousPortError,
    LampError,
    LampSerial,
    find_ports,
)

__all__ = [
    "LampSerial",
    "LampError",
    "AmbiguousPortError",
    "find_ports",
]

__version__ = "1.0.0"
