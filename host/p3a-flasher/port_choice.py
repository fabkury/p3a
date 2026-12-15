# SPDX-License-Identifier: Apache-2.0
"""Which serial port the flasher uses, and what it calls each one.

The board's USB-UART chip names itself "USB Single Serial", which is what a
browser shows. Windows shows the name of whatever driver it has instead
("USB-Enhanced-SERIAL CH343" with the maker's, "USB Serial Device" with its
own), so the chip is known by its numbers and shown here under the one name
the instructions use.

What a person chooses stands until that port is gone. Without a choice the
board is taken when it is the only one that could be it: flashing erases,
so between two the program asks.

No GUI and no pyserial here, so that tools/test_port_choice.py can test it.
"""
from __future__ import annotations

from dataclasses import dataclass

BOARD = (0x1A86, 0x55D3)          # the CH343 on the board's USB-UART port
BOARD_NAME = "USB Single Serial"
OTHER_VIDS = (0x303A, 0x10C4, 0x1A86, 0x0403)  # Espressif, CP210x, other WCH, FTDI: boards it could also be


@dataclass(frozen=True)
class Port:
    device: str                   # "COM5"
    description: str = ""
    vid: int | None = None
    pid: int | None = None

    @property
    def is_board(self) -> bool:
        return (self.vid, self.pid) == BOARD

    @property
    def label(self) -> str:
        if self.is_board:
            return f"{self.device} — {BOARD_NAME}"
        if self.description and self.description != "n/a":
            return f"{self.device} — {self.description}"
        return self.device


@dataclass(frozen=True)
class Choice:
    port: Port | None             # None: nothing to flash yet
    by_person: bool
    message: str


def choose(ports: list[Port], wanted: str | None) -> Choice:
    """`wanted`: the device a person picked from the list, or None."""
    for port in ports:
        if port.device == wanted:
            if port.is_board:
                return Choice(port, True, f"✓ p3a device detected on {port.device}")
            return Choice(port, True, f"Using {port.device}, as you chose")
    boards = [p for p in ports if p.is_board]
    likely = boards or [p for p in ports if p.vid in OTHER_VIDS]
    if len(likely) == 1:
        return Choice(likely[0], False, f"✓ p3a device detected on {likely[0].device}")
    if len(likely) > 1:
        return Choice(None, False, "More than one device found: choose your p3a above")
    return Choice(None, False, "Connect your p3a via USB...")
