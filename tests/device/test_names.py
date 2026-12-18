# SPDX-License-Identifier: Apache-2.0
"""Names in any script go through the API and come back byte for byte, every
answer says it is UTF-8, and text that is not UTF-8 is refused (D125).

In December 2026 the names of a saved playset gained a layer of cp1252
mojibake with each hand-made restore ("Mia \u00b7 Paintings" became
"Mia \u00c3\u0192\u00e2\u20ac\u0161\u00c3\u201a\u00c2\u00b7 Paintings"). The
device was not the cause, and these tests keep it so: what it is given is what
it gives back, and it says how to read it.

Touches only its own playset and pin list, and puts the active playset back.
"""
import json
import urllib.parse

import pytest

import lab
from test_api import JSON_TYPE, Api

NAMES = ["Mia \u00b7 Paintings", "caf\u00e9", "\u6f22\u5b57", "art \U0001F3A8"]
PLAYSET = "zz names \u00e9\u00b7\u6f22"
PATH = "/api/v2/playsets/" + urllib.parse.quote(PLAYSET, safe="")


def probe() -> dict:
    return {"name": PLAYSET, "channels": [
        {"source": "museum", "kind": "mia:classification", "identifier": n, "display_name": n, "weight": 100}
        for n in NAMES]}


def names_in(raw: bytes) -> list[bytes]:
    """The display names as the bytes on the wire, without decoding the answer."""
    doc = json.loads(raw)
    return [c["display_name"].encode("utf-8") for c in doc["data"]["channels"]]


@pytest.fixture
def api(uart):
    client = Api(lab.provision(uart)["ip"])
    before = client.get("/api/v2/player/playset").data
    yield client
    client.call("DELETE", PATH)
    saved = {p["name"] for p in client.get("/api/v2/playsets").data["playsets"]}
    client.call("PUT", "/api/v2/player/playset", {"saved": before["name"]} if before.get("name") in saved else before)
    for pins in client.get("/api/v2/pins").data["lists"]:
        if pins["name"].startswith("zz names"):
            client.call("DELETE", "/api/v2/pins/" + pins["slug"])


def test_names_in_any_script_come_back_byte_for_byte(api):
    want = [n.encode("utf-8") for n in NAMES]
    # Sent raw, as browsers send it, and sent escaped, as Python's json.dumps does: the same bytes.
    for body in (json.dumps(probe(), ensure_ascii=False).encode("utf-8"), json.dumps(probe()).encode("ascii")):
        assert api.call("PUT", PATH, body, headers={"Content-Type": "application/json"}).status == 200
        reply = api.get(PATH)
        assert reply.headers["content-type"] == JSON_TYPE
        assert names_in(reply.body) == want
        assert "Mia \u00b7 Paintings".encode("utf-8") in reply.body, "raw UTF-8 on the wire, not escapes"
        assert json.loads(reply.body)["data"]["name"] == PLAYSET
    # Read and saved back three times over, as a client that edits it does: nothing gains a layer.
    for _ in range(3):
        raw = api.get(PATH).body
        assert api.call("PUT", PATH, json.dumps(json.loads(raw)["data"], ensure_ascii=False).encode("utf-8"),
                        headers={"Content-Type": "application/json"}).status == 200
    assert names_in(api.get(PATH).body) == want
    # Made active, and the active one read and put back, as soak.py does.
    assert api.call("PUT", "/api/v2/player/playset", {"saved": PLAYSET}).status == 200
    active = api.get("/api/v2/player/playset")
    assert names_in(active.body) == want
    assert api.call("PUT", "/api/v2/player/playset", active.data).status == 200
    assert names_in(api.get("/api/v2/player/playset").body) == want
    # A pin list's name too.
    name = "zz names \u00b7 \u6f22 \U0001F3A8"
    slug = api.call("POST", "/api/v2/pins", {"name": name}).data["slug"]
    listed = {p["slug"]: p["name"] for p in api.get("/api/v2/pins").data["lists"]}
    assert listed[slug] == name


def test_text_that_is_not_utf8_is_refused(api):
    # What Windows PowerShell 5.1 sends for "Mia \u00b7 Paintings" read from a file: Latin-1.
    latin1 = json.dumps(probe(), ensure_ascii=False).replace("\u00b7", "\x00MARK").encode("utf-8")
    latin1 = latin1.replace(b"\x00MARK", b"\xb7")
    reply = api.call("PUT", PATH, latin1, headers={"Content-Type": "application/json"})
    assert "not UTF-8" in reply.error(400, "INVALID_PLAYSET")
    api.get(PATH).error(404, "MISSING")
    reply = api.call("POST", "/api/v2/pins", b'{"name":"zz names \xe6\xbc\xa2\xe5\xad-"}',
                     headers={"Content-Type": "application/json"})
    assert "UTF-8" in reply.error(400, "INVALID_NAME")


def test_every_text_answer_says_it_is_utf8(api):
    assert api.get("/api/v2/status").headers["content-type"] == JSON_TYPE
    assert api.get("/api/v2/no/such/route").headers["content-type"] == JSON_TYPE
    assert api.get("/api/v2/settings/schema").headers["content-type"] == JSON_TYPE
    for page, kind in (("/", "text/html"), ("/static/api.js", "text/javascript"), ("/static/common.css", "text/css"),
                       ("/static/museum/cma-terms.json", "application/json")):
        assert api.get(page).headers["content-type"] == kind + "; charset=utf-8", page
