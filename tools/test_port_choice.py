#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Self-test for host/p3a-flasher/port_choice.py.

    python tools/test_port_choice.py

Standard library only.
"""
from __future__ import annotations

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "host" / "p3a-flasher"))
from port_choice import Port, choose  # noqa: E402

BLUETOOTH = Port("COM3", "Standard Serial over Bluetooth link (COM3)")
BOARD = Port("COM5", "USB-Enhanced-SERIAL CH343 (COM5)", 0x1A86, 0x55D3)
BOARD_2 = Port("COM8", "USB Serial Device (COM8)", 0x1A86, 0x55D3)
ARDUINO = Port("COM6", "Silicon Labs CP210x (COM6)", 0x10C4, 0xEA60)


class PortChoice(unittest.TestCase):
    def test_the_board_has_one_name_whatever_the_driver_calls_it(self):
        self.assertEqual(BOARD.label, "COM5 — USB Single Serial")
        self.assertEqual(BOARD_2.label, "COM8 — USB Single Serial")
        self.assertEqual(ARDUINO.label, "COM6 — Silicon Labs CP210x (COM6)")
        self.assertEqual(Port("COM7").label, "COM7")
        self.assertEqual(Port("COM7", "n/a").label, "COM7")

    def test_the_board_is_chosen_by_itself(self):
        for ports in ([BLUETOOTH, BOARD], [BOARD, ARDUINO], [ARDUINO, BLUETOOTH, BOARD]):
            got = choose(ports, None)
            self.assertEqual(got.port, BOARD)
            self.assertFalse(got.by_person)

    def test_a_device_of_another_make_is_taken_only_when_alone(self):
        self.assertEqual(choose([BLUETOOTH, ARDUINO], None).port, ARDUINO)
        self.assertIsNone(choose([ARDUINO, Port("COM9", "FTDI", 0x0403, 0x6001)], None).port)

    def test_between_two_boards_the_program_asks(self):
        got = choose([BOARD, BOARD_2], None)
        self.assertIsNone(got.port)
        self.assertIn("choose", got.message)
        self.assertEqual(choose([BOARD, BOARD_2], "COM8").port, BOARD_2)

    def test_nothing_that_could_be_the_board_is_never_guessed(self):
        self.assertIsNone(choose([], None).port)
        self.assertIsNone(choose([BLUETOOTH], None).port)

    def test_what_a_person_chose_stands_until_it_is_gone(self):
        got = choose([BLUETOOTH, BOARD], "COM3")
        self.assertEqual(got.port, BLUETOOTH)
        self.assertTrue(got.by_person)
        self.assertIn("COM3", got.message)
        # Unplugged: back to choosing by itself.
        self.assertEqual(choose([BOARD], "COM3").port, BOARD)
        self.assertIsNone(choose([BLUETOOTH], "COM5").port)


if __name__ == "__main__":
    unittest.main()
