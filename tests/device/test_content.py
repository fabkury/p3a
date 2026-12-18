# SPDX-License-Identifier: Apache-2.0
"""The content task on the device: a remote channel is listed, its artworks
are downloaded into the blob store and played, a fresh listing keeps what
was already fetched, failures are told apart, and after a restart the
channel plays from its index on the card.

The source is the test hooks' own ("test"): the test says what it lists and
how a listing ends. The pictures are real files on a server that has served
them unchanged for years. When to list again and the waits after a failure
are host-tested (test_sched_refresh.c); this is the wiring.
"""
import hashlib
import http.server
import socket
import threading
import time
import urllib.request

import pytest

import lab
from test_scheduler import LOCAL_ONLY, Rig
from test_api import Api

pytestmark = pytest.mark.live

GALLERY = "https://www.gstatic.com/webp/gallery/"
PICTURES = {"a": "1.webp", "b": "2.webp", "c": "4.webp"}
# A channel of its own for every run: a channel the device has seen before has its index on the
# card and is not listed again until that is an hour old.
REMOTE = {"name": "Remote", "channels": [{"source": "test", "kind": f"run{int(time.time())}"}]}
TEST_SOURCE = 7
WEBP = 1


def items(*ids, **extra):
    listing = [{"id": i, "url": GALLERY + PICTURES[i]} for i in ids]
    return listing + [{"id": i, **({"url": u} if u else {})} for i, u in extra.items()]


@pytest.fixture(scope="module")
def rig(bring_up):
    uart = bring_up[0]
    r = Rig(uart, Api(lab.provision(uart)["ip"]))
    refs = []
    for name in PICTURES.values():
        with urllib.request.urlopen(GALLERY + name, timeout=30) as reply:
            refs.append(hashlib.sha256(reply.read()).hexdigest()[:32])
    for ref in refs:
        uart.command(f"library blob-remove {ref} {WEBP}")  # left by a run that did not finish
    r.refs = refs
    uart.command("settings set", {"dwell_s": 600})
    yield r
    uart.command("sched activate", LOCAL_ONLY)
    for ref in refs:
        uart.command(f"library blob-remove {ref} {WEBP}")
    uart.command("settings set", {"dwell_s": 30})


def channel(status):
    return status["channels"][0]


def relist(rig, what, test, timeout=60.0):
    before = channel(rig.status())["listings"]
    assert rig.uart.command(f"sched refresh {TEST_SOURCE}") == {"result": "ok"}
    return rig.wait(what, lambda s: channel(s)["listings"] > before and channel(s)["state"] != "listing" and test(s),
                    timeout=timeout)


def test_a_remote_channel_is_listed_downloaded_and_played(rig):
    assert rig.uart.command("content set", {"items": items("a", "b"), "result": "ok"}) == {"items": 2}
    before = rig.status()
    asked = rig.uart.command("content listed")["listed"]
    assert rig.uart.command("sched activate", REMOTE) == {"result": "ok"}
    status = rig.wait("both artworks downloaded and one playing",
                      lambda s: s["playset"] == "Remote" and channel(s)["available"] == 2 and s["playing"]
                      and not s["loading"] and not s["downloading"], timeout=90)
    ch = channel(status)
    assert ch["state"] == "ready" and ch["records"] == 2 and ch["source"] == "test"
    assert status["downloads"] == before["downloads"] + 2 and status["download_failures"] == before["download_failures"]
    assert status["current_source"] == "giphy" and status["current"] in ("a", "b")
    assert rig.on_panel()[2] == 1, "a real picture is on the panel"
    assert rig.uart.command("content listed")["listed"] == asked + 1, "listed once, not once per download"
    assert 3500 < ch["refresh_in_s"] <= 3600, "and again in an hour, as the source asks"


def test_a_fresh_listing_keeps_what_was_already_fetched(rig):
    before = rig.status()
    rig.uart.command("content set", {"items": items("c", "b")})
    relist(rig, "the new listing in place", lambda s: channel(s)["records"] == 2)
    status = rig.wait("the one new artwork downloaded", lambda s: channel(s)["available"] == 2 and not s["downloading"],
                      timeout=90)
    assert status["downloads"] == before["downloads"] + 1, "b was not fetched again"


def test_an_artwork_the_source_no_longer_has_is_not_asked_for_again(rig):
    before = rig.status()
    rig.uart.command("content set", {"items": items("c", d=GALLERY + "no-such-p3a-file.webp", e=None)})
    relist(rig, "listed", lambda s: channel(s)["records"] == 3)
    status = rig.wait("both tried", lambda s: s["download_failures"] == before["download_failures"] + 2
                      and not s["downloading"], timeout=90)
    assert channel(status)["available"] == 1
    time.sleep(5)
    after = rig.status()
    assert after["download_failures"] == status["download_failures"], "gone is final"
    assert after["downloads"] == before["downloads"]


class TooLargeServer:
    """Answers every request with a Content-Length past what p3a plays, and counts the requests."""

    def __init__(self, device_ip: str):
        probe = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        probe.connect((device_ip, 80))
        ip = probe.getsockname()[0]  # this machine, as the device reaches it
        probe.close()
        self.asked = 0
        outer = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def do_GET(self):  # noqa: N802
                outer.asked += 1
                self.send_response(200)
                self.send_header("Content-Type", "image/gif")
                self.send_header("Content-Length", str(17 * 1024 * 1024))
                self.end_headers()
                self.close_connection = True  # the body never comes: the device stops at the length

            def log_message(self, *args):
                pass

        self.server = http.server.ThreadingHTTPServer(("0.0.0.0", 0), Handler)
        self.base = f"http://{ip}:{self.server.server_address[1]}"
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def close(self):
        self.server.shutdown()


def test_a_file_too_large_to_play_is_asked_for_once(rig):
    """It was asked for three times, each refusal pausing every download (10 s, then 20 s): 40
    refusals of 16 files in the 27-hour soak (D108)."""
    server = TooLargeServer(rig.api.base.removeprefix("http://"))
    try:
        before = rig.status()
        rig.uart.command("content set", {"items": items("c", big=f"{server.base}/big.gif")})
        relist(rig, "listed", lambda s: channel(s)["records"] == 2)
        status = rig.wait("the file refused for its size",
                          lambda s: s["download_failures"] == before["download_failures"] + 1
                          and not s["downloading"], timeout=90)
        assert server.asked == 1
        assert channel(status)["available"] == 1 and status["downloads"] == before["downloads"]
        time.sleep(40)  # the old rule's second and third tries came within 30 seconds
        assert server.asked == 1, "not asked for again"
        assert rig.status()["download_failures"] == status["download_failures"]
    finally:
        # The listing as the tests after this one expect it.
        rig.uart.command("content set", {"items": items("c", d=GALLERY + "no-such-p3a-file.webp", e=None)})
        relist(rig, "the listing put back", lambda s: channel(s)["records"] == 3)
        server.close()


def test_a_listing_that_fails_keeps_the_channel_playing_and_waits(rig):
    rig.uart.command("content set", {"result": "RATE_LIMITED"})
    status = relist(rig, "the refusal reported", lambda s: channel(s).get("error") == "RATE_LIMITED")
    ch = channel(status)
    assert ch["state"] == "ready" and ch["available"] == 1, "what it had stays playable"
    assert 850 < ch["refresh_in_s"] <= 900, "a rate limit waits a quarter of an hour"

    rig.uart.command("content set", {"result": "NO_KEY"})
    status = relist(rig, "the missing key reported", lambda s: channel(s).get("error") == "NO_KEY")
    assert 3500 < channel(status)["refresh_in_s"] <= 3600

    # A change of settings may be the key arriving: the channel is listed again without being asked.
    rig.uart.command("content set", {"result": "ok"})
    listings = channel(status)["listings"]
    rig.uart.command("settings set", {"dwell_s": 601})
    status = rig.wait("listed again by itself", lambda s: channel(s)["listings"] > listings
                      and channel(s)["state"] == "ready" and "error" not in channel(s), timeout=30)
    assert channel(status)["records"] == 3


def test_something_that_is_not_a_picture_is_not_kept(rig):
    before = rig.status()
    rig.uart.command("content set", {"items": items("c", f="https://example.com/")})
    relist(rig, "listed", lambda s: channel(s)["records"] == 2)
    status = rig.wait("the page was fetched and refused",
                      lambda s: s["download_failures"] > before["download_failures"] and not s["downloading"], timeout=60)
    assert channel(status)["available"] == 1 and status["downloads"] == before["downloads"]


def test_listing_and_downloading_wait_while_internal_memory_is_short(rig):
    uart = rig.uart
    uart.command("content set", {"items": items("c", "a", "b")})
    before = rig.status()
    base = uart.command("mem release")
    low = uart.command(f"mem hog {base['free'] - 52_000}")
    try:
        assert low["level"] == "low", low
        assert uart.command(f"sched refresh {TEST_SOURCE}") == {"result": "ok"}
        time.sleep(6)
        held = rig.status()
        assert channel(held)["listings"] == channel(before)["listings"], "a listing over the network is optional work"
        assert held["downloads"] == before["downloads"] and not held["downloading"]
        assert held["playing"], "what is on the card plays on"
    finally:
        assert uart.command("mem release")["level"] == "ok"
    status = rig.wait("listed and fetched once memory is back",
                      lambda s: channel(s)["listings"] > channel(before)["listings"] and channel(s)["available"] == 3
                      and not s["downloading"], timeout=90)
    assert status["downloads"] == before["downloads"] + 2


def test_a_person_can_ask_for_fresh_listings_now(rig):
    before = channel(rig.status())
    assert before["refresh_in_s"] > 3000, "not due for most of an hour"
    assert rig.api.call("POST", "/api/v2/player/refresh").status == 200
    status = rig.wait("listed again", lambda s: channel(s)["listings"] > before["listings"]
                      and channel(s)["state"] == "ready", timeout=30)
    assert channel(status)["records"] == 3
    shown = rig.api.get("/api/v2/player").data
    assert shown["channels"][0]["to_download"] == 0 and shown["downloading"] is False


def test_when_room_is_needed_the_oldest_blobs_go_and_an_artwork_that_went_is_fetched_again(rig):
    GIF, NOTHING, ALL = 2, "-", 10**12
    uart = rig.uart

    def evict(need, min_age_s, keep):
        return uart.command(f"library evict {need} {min_age_s} {keep}", timeout=120)

    def has(ref):
        return uart.command(f"library blob-has {ref} {GIF}")["has"]

    # The store emptied first of all it may lose. What stays is what eviction keeps whatever is
    # wanted: pinned artworks (the owner's own on the dev unit), and files dated after now.
    emptied = evict(ALL, 0, NOTHING)
    assert emptied["result"] == "ok"
    kept = emptied["seen"] - emptied["deleted"]
    refs = []
    for seed in (901, 902, 903):
        refs.append(uart.command(f"library blob 5000 {seed} {GIF}", timeout=30)["ref"])
        time.sleep(3)  # FAT keeps times to two seconds
    oldest, middle, newest = refs

    done = evict(1, 0, oldest)
    assert done["seen"] == kept + 3 and done["deleted"] == 1 and done["freed"] == 5000, "one byte is wanted: one blob goes"
    assert has(oldest) and not has(middle) and has(newest), "the oldest that may go, not the one that is kept"
    assert evict(ALL, 3600, NOTHING)["deleted"] == 0, "nothing younger than the minimum age goes, whatever is wanted"
    done = evict(ALL, 0, oldest)
    assert done["deleted"] == 1 and has(oldest) and not has(newest)
    assert evict(ALL, 0, NOTHING)["deleted"] == 1 and not has(oldest)

    # The channel's own artworks went with the first sweep. The index still names them: each is
    # found out when it is played, and fetched again.
    before = rig.status()
    assert channel(before)["available"] >= 1
    assert uart.command("sched next") == {"result": "ok"}
    status = rig.wait("fetched again and playing", lambda s: s["downloads"] > before["downloads"] and s["playing"]
                      and not s["loading"] and not s["downloading"], timeout=90)
    assert channel(status)["available"] >= 1


def test_after_a_restart_the_channel_plays_from_its_index_on_the_card(rig):
    rig.uart.command("content set", {"items": items("a", "b", "c")})
    relist(rig, "listed", lambda s: channel(s)["records"] == 3)
    rig.wait("all three on the card", lambda s: channel(s)["available"] == 3 and not s["downloading"], timeout=120)
    # A listing is saved at once; an index changed by downloads half a minute later. Listing again saves it now.
    relist(rig, "listed again", lambda s: channel(s)["available"] == 3)
    time.sleep(3)

    start = rig.uart.mark()
    rig.uart.command("reboot")
    rig.uart.wait_ready(since=start, timeout=30)
    # After the restart the test source has no listing: a service that cannot be reached.
    status = rig.wait("playing what it knew", lambda s: s["playing"] and not s["loading"], timeout=30)
    ch = channel(status)
    assert status["playset"] == "Remote" and ch["records"] == 3 and ch["available"] == 3
    assert status["current"] in PICTURES and status["downloads"] == 0, "nothing was fetched again"
    lab.wait_online(rig.uart)
    status = rig.wait("the listing was tried and failed", lambda s: channel(s)["listings"] >= 1, timeout=60)
    assert channel(status)["state"] == "ready" and channel(status)["available"] == 3, "and the channel plays on"


def test_a_playset_whose_blobs_all_went_starts_when_the_first_is_fetched_again(rig):
    """Found with Klipy: the index on the card said its artworks were there, the first picks
    failed, and the previous playset's artwork stayed up for a whole dwell."""
    from test_decoders import CORPUS
    uart = rig.uart
    # The test before this one restarted the device: the test source is told its listing again.
    uart.command("content set", {"items": items("a", "b", "c"), "result": "ok"})
    relist(rig, "listed", lambda s: channel(s)["records"] == 3)
    rig.wait("the channel has its artworks", lambda s: channel(s)["available"] == 3 and not s["downloading"], timeout=120)
    relist(rig, "its index saved with them", lambda s: channel(s)["available"] == 3)
    time.sleep(3)
    rig.put("zz-content-local.png", (CORPUS / "good" / "png/rgb.png").read_bytes())
    try:
        assert uart.command("sched activate", LOCAL_ONLY) == {"result": "ok"}
        uart.command("sched refresh 1")
        rig.wait("the user's file plays", lambda s: s["playing"] and not s["loading"] and s["current_source"] == "local",
                 timeout=20)
        assert uart.command("library evict 1000000000000 0 -", timeout=120)["deleted"] >= 3
        before = rig.status()
        started = time.monotonic()
        assert uart.command("sched activate", REMOTE) == {"result": "ok"}
        status = rig.wait("an artwork of the new playset is up",
                          lambda s: s["playset"] == "Remote" and s["playing"] and not s["loading"]
                          and s["current_source"] == "giphy", timeout=60)
        assert status["downloads"] > before["downloads"], "fetched again, since the store no longer had it"
        assert time.monotonic() - started < 60, "at once, not when the old artwork's ten minutes were up"
    finally:
        rig.remove("zz-content-local.png")


def test_a_very_elongated_picture_is_passed_over_unless_the_filter_is_off(rig):
    """Item D on the device. The elongated picture is a 5:1 strip cut from a museum's image by its
    IIIF server (720 by 144); the filter's limit is 4:1."""
    uart = rig.uart
    strip = "https://framemark.vam.ac.uk/collections/2016JL6674/0,0,2000,400/!720,720/0/default.jpg"
    uart.command("settings set", {"aspect_filter": True, "aspect_max_tenths": 40})
    uart.command("content set", {"items": items("a", strip=strip), "result": "ok"})
    relist(rig, "listed", lambda s: channel(s)["records"] == 2)
    rig.wait("both fetched", lambda s: channel(s)["available"] == 2 and not s["downloading"], timeout=90)
    mark = rig.api.get("/api/v2/test/log").data["next"]
    seen = set()
    for _ in range(8):
        status = rig.step("next")
        seen.add(status["current"])
    assert seen == {"a"}, "the strip is never shown"
    text = " ".join(str(line) for line in rig.api.get(f"/api/v2/test/log?since={mark}").data["lines"])
    assert "too elongated: 720x144" in text, "it was loaded, measured and passed over, not skipped by luck"
    try:
        uart.command("settings set", {"aspect_filter": False})
        for _ in range(12):
            status = rig.step("next")
            seen.add(status["current"])
            if "strip" in seen:
                break
        assert "strip" in seen, "with the filter off it plays like any other"
        assert rig.on_panel()[:2] == (720, 144)
    finally:
        uart.command("settings set", {"aspect_filter": True})


def test_the_first_artwork_of_a_new_playset_does_not_wait_for_every_channel(rig):
    """Seen by Fab with nine followed artists: nothing was fetched until the last channel had
    been listed. While a playset has next to nothing to show, a download goes before a listing."""
    run = int(time.time())
    many = {"name": "Many", "channels": [{"source": "test", "kind": f"many{run}-{i}"} for i in range(6)]}
    # A listing that takes two seconds, as one of many pages does.
    assert rig.uart.command("content set", {"items": items("a", "b", "c"), "result": "ok", "delay_ms": 2000}) \
        == {"items": 3}
    try:
        # Nothing of it on the card: the first artwork has to be listed and fetched. (Only these
        # three: emptying the store would leave every other channel's index on the card wrong.)
        assert rig.uart.command("sched activate", LOCAL_ONLY) == {"result": "ok"}
        for ref in rig.refs:
            rig.uart.command(f"library blob-remove {ref} {WEBP}")
        before = rig.status()
        asked = rig.uart.command("content listed")["listed"]
        started = time.monotonic()
        assert rig.uart.command("sched activate", many) == {"result": "ok"}
        status = rig.wait("an artwork of the new playset is up",
                          lambda s: s["playset"] == "Many" and s["downloads"] > before["downloads"] and s["playing"]
                          and not s["loading"] and s["current_source"] == "giphy"
                          and s["shown"] > before["shown"], timeout=60)
        first = time.monotonic() - started
        listed = rig.uart.command("content listed")["listed"] - asked
        assert listed <= 2, f"shown after {listed} of 6 listings: it must not wait for all of them"
        assert sum(c["state"] == "ready" for c in status["channels"]) < 6
        # The rest are listed all the same, once the playset has something to show.
        rig.wait("every channel listed", lambda s: all(c["state"] == "ready" for c in s["channels"]), timeout=60)
        every = time.monotonic() - started
        assert rig.uart.command("content listed")["listed"] - asked == 6, "each channel once"
        assert first < every - 4, (first, every)
        print(f"first artwork after {first:.1f} s; all six channels listed after {every:.1f} s")
    finally:
        rig.uart.command("content set", {"items": items("a", "b"), "result": "ok"})


def test_every_channel_of_a_new_playset_has_artworks_before_any_is_listed_in_full(rig):
    """D124 (idea 8): on a card new to a playset, every channel is listed short (its newest few)
    and gets a few artworks before any channel is listed in full. Before, the first channel's full
    listing came straight after its short one, and then every other channel's, and the playset
    showed its first three artworks for minutes. The rules are host-tested (test_sched_refresh.c);
    this is the order the content task keeps."""
    run = int(time.time())
    # 64 records each: more than a short listing holds, so each is first listed short.
    wide = {"name": "Wide", "channels": [{"source": "test", "kind": f"wide{run}-{i}", "cache_size": 64}
                                         for i in range(4)]}
    assert rig.uart.command("content set", {"items": items("a", "b", "c"), "result": "ok", "delay_ms": 2000}) \
        == {"items": 3}
    try:
        assert rig.uart.command("sched activate", LOCAL_ONLY) == {"result": "ok"}
        for ref in rig.refs:
            rig.uart.command(f"library blob-remove {ref} {WEBP}")
        asked = rig.uart.command("content listed")["listed"]
        assert rig.uart.command("sched activate", wide) == {"result": "ok"}
        status = rig.wait("every channel listed and with its three artworks",
                          lambda s: s["playset"] == "Wide" and all(c["listings"] >= 1 and c["available"] >= 3
                                                                   for c in s["channels"]), timeout=90)
        assert [c["listings"] for c in status["channels"]] == [1, 1, 1, 1], \
            f"a full listing came before every channel had its artworks: {status['channels']}"
        # Then each is listed in full, once.
        rig.wait("every channel listed in full",
                 lambda s: all(c["listings"] >= 2 and c["state"] == "ready" for c in s["channels"]), timeout=60)
        assert rig.uart.command("content listed")["listed"] - asked == 8, "each channel short once, then in full once"
    finally:
        rig.uart.command("content set", {"items": items("a", "b"), "result": "ok"})


def test_a_new_playset_of_live_channels_has_an_artwork_from_each_within_a_minute(rig):
    """D124 on real services: five channels the device has never seen (a fresh offset each) all
    have an artwork on the card within 60 s of the playset's activation (Fab, 2026-12-18). Makapix
    "all" is left out on purpose: its newest post can be a file of megabytes, which alone takes
    over a minute, and the test would then measure what was posted last."""
    run = 100 + int(time.time()) % 2000
    channels = [("giphy", "trending", ""), ("klipy", "gif:trending", ""), ("makapix", "promoted", ""),
                ("museum", "vam:category", "THES48903"), ("museum", "wellcome:workType", "k")]
    live = {"name": "Live", "channels": [{"source": src, "kind": kind, "identifier": ident, "offset": run + i}
                                         for i, (src, kind, ident) in enumerate(channels)]}
    assert rig.uart.command("sched activate", LOCAL_ONLY) == {"result": "ok"}
    rig.wait("no download in flight", lambda s: not s["downloading"], timeout=120)
    started = time.monotonic()
    assert rig.uart.command("sched activate", live) == {"result": "ok"}
    firsts = {}
    deadline = started + 60
    while time.monotonic() < deadline and len(firsts) < len(channels):
        status = rig.status()
        for i, c in enumerate(status["channels"]):
            if c["available"] >= 1 and i not in firsts:
                firsts[i] = round(time.monotonic() - started, 1)
        time.sleep(0.5)
    print("first artwork per channel, seconds:", {channels[i][1]: t for i, t in sorted(firsts.items())})
    missing = [channels[i][1] for i in range(len(channels)) if i not in firsts]
    assert not missing, f"no artwork after 60 s from {missing}: {rig.status()['channels']}"
    assert rig.uart.command("sched activate", LOCAL_ONLY) == {"result": "ok"}


def test_the_index_of_a_channel_not_played_for_two_months_is_dropped(rig):
    """The content task drops, once per boot, the index files of channels no playset has played
    for 60 days. Here a file is dated back and the same sweep is asked for by hand."""
    day = 86400
    run = int(time.time())
    gone = {"name": "Gone", "channels": [{"source": "test", "kind": f"gone{run}"}]}
    stays = {"name": "Stays", "channels": [{"source": "test", "kind": f"stays{run}"}]}
    uart = rig.uart
    assert uart.command("content set", {"items": items("a"), "result": "ok"}) == {"items": 1}

    def played(playset) -> str:
        assert uart.command("sched activate", playset) == {"result": "ok"}
        status = rig.wait("listed", lambda s: s["playset"] == playset["name"] and channel(s)["state"] == "ready"
                          and channel(s)["records"] == 1, timeout=60)
        channel_id = channel(status)["id"]
        deadline = time.monotonic() + 30
        while not uart.command(f"sched has-index {channel_id}")["found"] and time.monotonic() < deadline:
            time.sleep(0.5)
        assert uart.command(f"sched has-index {channel_id}") == {"found": True}, "its index is on the card"
        return channel_id

    assert uart.command("clock")["set"], "nothing is judged old without a date"
    old = played(gone)
    active = played(stays)
    assert old != active

    # Not yet two months: it stays.
    assert uart.command(f"sched age-index {old} {59 * day}") == {"result": "ok"}
    uart.command("sched sweep")
    assert uart.command(f"sched has-index {old}") == {"found": True}

    # Two months and a day, both: the one no playset plays goes, the active playset's stays.
    assert uart.command(f"sched age-index {old} {61 * day}") == {"result": "ok"}
    assert uart.command(f"sched age-index {active} {61 * day}") == {"result": "ok"}
    assert uart.command("sched sweep")["dropped"] >= 1
    assert uart.command(f"sched has-index {old}") == {"found": False}
    assert uart.command(f"sched has-index {active}") == {"found": True}, "whatever its age"
    assert channel(rig.status())["state"] == "ready"

    # A channel that comes back is listed afresh.
    asked = uart.command("content listed")["listed"]
    assert uart.command("sched activate", gone) == {"result": "ok"}
    rig.wait("listed again", lambda s: s["playset"] == "Gone" and channel(s)["state"] == "ready"
             and channel(s)["records"] == 1, timeout=60)
    assert uart.command("content listed")["listed"] == asked + 1
    assert uart.command("sched age-index no-such-channel 5") == {"found": False}


def test_two_playsets_hold_the_same_channel_at_different_sizes(rig):
    """A channel may say, in a playset, how many artworks it holds and how often it is listed
    (D100). Its index on the card is one: the playset that wants less plays the start of it, the
    one that wants more has it listed deeper, and neither makes the other fetch anything twice."""
    kind = f"sized{int(time.time())}"
    small = {"name": "Small", "channels": [{"source": "test", "kind": kind, "cache_size": 2, "refresh_s": 120}]}
    large = {"name": "Large", "channels": [{"source": "test", "kind": kind, "cache_size": 5, "refresh_s": 7200}]}
    six = items("a", "b", "c", d=GALLERY + PICTURES["a"], e=GALLERY + PICTURES["b"], f=GALLERY + PICTURES["c"])
    assert rig.uart.command("content set", {"items": six, "result": "ok"}) == {"items": 6}
    try:
        asked = rig.uart.command("content listed")["listed"]
        assert rig.uart.command("sched activate", small) == {"result": "ok"}
        status = rig.wait("the first two listed and fetched",
                          lambda s: s["playset"] == "Small" and channel(s)["available"] == 2
                          and channel(s)["state"] == "ready" and not s["downloading"], timeout=90)
        ch = channel(status)
        assert (ch["records"], ch["capacity"], ch["refresh_s"]) == (2, 2, 120), "its own size and interval"
        assert 0 < ch["refresh_in_s"] <= 120
        assert rig.uart.command("content listed")["listed"] == asked + 1

        # The larger playset finds two where the source had more: it lists again at once, to its own depth.
        assert rig.uart.command("sched activate", large) == {"result": "ok"}
        status = rig.wait("five listed and fetched",
                          lambda s: s["playset"] == "Large" and channel(s)["records"] == 5
                          and channel(s)["available"] == 5 and not s["downloading"], timeout=120)
        ch = channel(status)
        assert (ch["capacity"], ch["refresh_s"]) == (5, 7200)
        assert rig.uart.command("content listed")["listed"] == asked + 2
        # A listing is saved at once; an index changed by downloads half a minute later. Listing again saves it now.
        relist(rig, "listed again", lambda s: channel(s)["available"] == 5)
        time.sleep(3)
        asked = rig.uart.command("content listed")["listed"]
        fetched = rig.status()["downloads"]

        # Back and forth: each finds what it wants in the one file, and nothing is listed or fetched.
        for playset, records in ((small, 2), (large, 5), (small, 2), (large, 5)):
            assert rig.uart.command("sched activate", playset) == {"result": "ok"}
            status = rig.wait(f"{playset['name']} plays from the card",
                              lambda s: s["playset"] == playset["name"] and channel(s)["state"] == "ready"
                              and channel(s)["records"] == records and s["playing"] and not s["loading"], timeout=30)
            assert channel(status)["available"] == records and channel(status)["listings"] == 0
            time.sleep(2)
        assert rig.uart.command("content listed")["listed"] == asked
        assert rig.status()["downloads"] == fetched

        # The smaller one lists (its turn came, or it was asked): the file keeps what the larger one fetched.
        assert rig.uart.command("sched activate", small) == {"result": "ok"}
        rig.wait("Small is in place", lambda s: s["playset"] == "Small" and channel(s)["state"] == "ready")
        relist(rig, "the smaller playset listed", lambda s: channel(s)["records"] == 2)
        time.sleep(3)
        assert rig.uart.command("sched activate", large) == {"result": "ok"}
        status = rig.wait("the larger one listed again and has all five without fetching",
                          lambda s: s["playset"] == "Large" and channel(s)["listings"] >= 1
                          and channel(s)["state"] == "ready" and channel(s)["records"] == 5, timeout=60)
        assert channel(status)["available"] == 5 and rig.status()["downloads"] == fetched
    finally:
        rig.uart.command("sched activate", LOCAL_ONLY)
        rig.uart.command("content set", {"items": items("a", "b"), "result": "ok"})
