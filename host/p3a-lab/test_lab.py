# SPDX-License-Identifier: Apache-2.0
"""Unit tests for the parts of lab.py that need no device.

    python -m pytest host/p3a-lab/test_lab.py
"""
import json
import os

import lab


def test_ordinary_boot_log_has_no_panics():
    log = [
        "ESP-ROM:esp32p4-eco2-20240710",
        "rst:0x1 (POWERON),boot:0x30f (SPI_FAST_FLASH_BOOT)",
        "I (26) boot: ESP-IDF v5.5.4 2nd stage bootloader",
        "I (1016) esp_core_dump_flash: Found partition 'coredump' @ 220000 262144 bytes",
        "W (1047) p3a: TEST BUILD: test hooks are compiled in. Not for release.",
        "I (1062) p3a: boot complete",
        "rst:0xc (SW_CPU_RESET),boot:0x30f (SPI_FAST_FLASH_BOOT)",  # esp_restart(), deliberate
    ]
    assert lab.find_panics(log) == []


def test_crash_signatures_are_found():
    crashes = [
        "Guru Meditation Error: Core  0 panic'ed (Load access fault). Exception was unhandled.",
        "abort() was called at PC 0x4ff0abcd on core 1",
        "assert failed: sdio_rx_get_buffer sdio_drv.c:812 (*buf)",
        "E (30123) task_wdt: Task watchdog got triggered. The following tasks/users did not reset the watchdog in time:",
        "Guru Meditation Error: Core  1 panic'ed (Interrupt wdt timeout on CPU1).",
        "***ERROR*** A stack overflow in task anim_loader has been detected.",
        "rst:0x7 (TG0_WDT_HPSYS),boot:0x30f (SPI_FAST_FLASH_BOOT)",
        "rst:0xf (HP_SYS_HP_WDT_RESET),boot:0x30f (SPI_FAST_FLASH_BOOT)",
        "Rebooting...",
    ]
    for line in crashes:
        assert lab.find_panics(["I (1) ok", line]) == [line], line


def test_secret_values_skips_metadata_and_short_strings():
    secrets = {
        "_comment": "never redact this sentence",
        "wifi": {"ssid": "MyNetwork", "password": "hunter2hunter2"},
        "api_keys": {"giphy_api_key": "g" * 32, "empty": "", "short": "abc"},
        "captured": {"from": "p3a-fab.local /config"},
    }
    assert sorted(lab.secret_values(secrets)) == sorted(["hunter2hunter2", "g" * 32])


def test_project_version_reads_the_root_cmake():
    assert lab.project_version().count(".") == 2


# --- the unit's state, saved and put back -----------------------------------

NAMES = ["Mia \u00b7 Paintings", "caf\u00e9", "\u6f22\u5b57", "art \U0001F3A8"]


class FakeUnit:
    """Answers the few routes state_save() and state_restore() use, as the firmware does: raw
    UTF-8 JSON with no escapes. Keeps the bytes of every request it is sent."""

    def __init__(self):
        import http.server
        import threading
        playset = {"name": "Work mix", "channels": [
            {"id": f"{i:016x}", "source": "museum", "kind": "mia:classification", "identifier": n,
             "display_name": n, "weight": 100} for i, n in enumerate(NAMES)]}
        self.playsets = {"Work mix": playset}
        self.active = dict(playset)
        self.settings = {"brightness": 40, "device_name": "fab", "giphy_api_key": "********"}
        self.sent = []
        unit = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def answer(self, data):
                body = json.dumps({"ok": True, "data": data}, ensure_ascii=False).encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "application/json")  # no charset, as 1.x and 2.0 before D125
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def do_GET(self):
                from urllib.parse import unquote
                if self.path == "/api/v2/settings":
                    self.answer(unit.settings)
                elif self.path == "/api/v2/playsets":
                    self.answer({"playsets": [{"name": n, "channels": 4} for n in unit.playsets]})
                elif self.path.startswith("/api/v2/playsets/"):
                    self.answer(unit.playsets[unquote(self.path[17:])])
                elif self.path == "/api/v2/player/playset":
                    self.answer(unit.active)

            def do_PUT(self):
                from urllib.parse import unquote
                raw = self.rfile.read(int(self.headers["Content-Length"]))
                unit.sent.append((self.path, raw))
                body = json.loads(raw)
                if self.path.startswith("/api/v2/playsets/"):
                    unit.playsets[unquote(self.path[17:])] = body
                else:
                    unit.active = unit.playsets[body["saved"]] if "saved" in body else body
                self.answer({})

            def do_PATCH(self):
                raw = self.rfile.read(int(self.headers["Content-Length"]))
                unit.sent.append((self.path, raw))
                self.answer({"changed": []})

            def log_message(self, *args):
                pass

        self.server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.url = f"http://127.0.0.1:{self.server.server_address[1]}"
        threading.Thread(target=self.server.serve_forever, daemon=True).start()


def test_a_saved_state_comes_back_byte_for_byte_whatever_the_code_page(tmp_path):
    """Three hand-made restores in December 2026 each added a layer of cp1252 mojibake to the
    names of a playset (D125). Run in a Python whose default encoding is not UTF-8, as on the
    workstation: a save or a restore that decoded with the default would change the names."""
    import subprocess
    import sys
    from pathlib import Path
    unit = FakeUnit()
    try:
        env = {k: v for k, v in os.environ.items() if not k.startswith(("PYTHONUTF8", "LC_", "LANG"))}
        env.update({"USERPROFILE": str(tmp_path), "PYTHONUTF8": "0", "PYTHONCOERCECLOCALE": "0", "LC_ALL": "C",
                    "PYTHONPATH": str(Path(__file__).resolve().parent)})
        script = ("import lab, sys; lab.state_save('t', sys.argv[1]); "
                  "print('\\n'.join(lab.state_restore('t', sys.argv[1])).encode('ascii', 'backslashreplace').decode())")
        done = subprocess.run([sys.executable, "-c", script, unit.url], env=env, capture_output=True, timeout=60)
        assert done.returncode == 0, done.stderr.decode("utf-8", "replace")
        for _ in range(2):  # and a second round, from what the first put back
            done = subprocess.run([sys.executable, "-c", script, unit.url], env=env, capture_output=True, timeout=60)
            assert done.returncode == 0, done.stderr.decode("utf-8", "replace")
        playset = unit.playsets["Work mix"]
        assert [c["display_name"] for c in playset["channels"]] == NAMES
        assert [c["identifier"] for c in playset["channels"]] == NAMES
        assert unit.active == {"name": "Work mix", **{k: v for k, v in playset.items() if k != "name"}}
        for path, raw in unit.sent:
            raw.decode("ascii")  # sent ASCII-escaped: no client's code page can touch it on the way
        assert any(path == "/api/v2/settings" for path, _ in unit.sent)
        assert (tmp_path / ".p3a-lab" / "snapshots" / "t" / "playsets" / "00.json").read_bytes().count(
            "\u00b7".encode("utf-8")) == 2, "kept as the device's bytes"
    finally:
        unit.server.shutdown()


def test_a_snapshot_name_is_checked():
    import pytest
    for bad in ("", "Up", "a/b", "..", "x" * 41):
        with pytest.raises(lab.LabError):
            lab.state_folder(bad)
