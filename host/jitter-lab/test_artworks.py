# SPDX-License-Identifier: Apache-2.0
"""Unit tests for artworks.py: whose decode overruns a run's are.

    python -m pytest host/jitter-lab/test_artworks.py
"""
import re
from pathlib import Path

import artworks

REPO = Path(__file__).resolve().parents[2]
GIPHY, KLIPY, MAKAPIX, MUSEUM, LOCAL = 3, 4, 2, 5, 1
WEBP, GIF, PNG = 1, 2, 3


def arg(source, fmt, detail=0):
    return source | (fmt << 8) | (detail << 16)


def mark(seq, t, kind, a, ep=0):
    return {"ep": ep, "seq": seq, "t": t, "kind": kind, "arg": a}


def frame(seq, t, gen, late=0, margin=1000, dur=100, flags=0, ep=0, produce=5000, starved=False, overrun=False):
    return {"ep": ep, "seq": seq, "t": t, "gen": gen, "late": late, "margin": margin, "dur": dur, "flags": flags,
            "produce": produce, "decode": produce * 3 // 4, "upscale": produce // 4, "starved": starved, "overrun": overrun}


# --- the numbers are the firmware's -------------------------------------------------

def enum(header: str, prefix: str) -> dict:
    text = (REPO / header).read_text(encoding="utf-8")
    return {int(n): name.lower() for name, n in re.findall(rf"\b{prefix}_([A-Z0-9]+) = (\d+)", text)}


def test_sources_and_formats_are_numbered_as_the_record_numbers_them():
    assert artworks.SOURCES == enum("components/p3a_library/include/p3a_record.h", "P3A_SOURCE")
    assert artworks.FORMATS == enum("components/p3a_library/include/p3a_record.h", "P3A_FORMAT")


def test_the_mark_is_packed_as_the_firmware_packs_it():
    header = (REPO / "components/frame_trace/include/frame_trace.h").read_text(encoding="utf-8")
    macro = header[header.index("#define FT_ARTWORK_ARG"):].split("\n\n")[0]
    assert "(source)" in macro and "(format) << 8" in macro and "(detail) << 16" in macro
    assert artworks.unpack(arg(GIPHY, WEBP, 6)) == (GIPHY, WEBP, 6)
    names = (REPO / "components/frame_trace/frame_trace.c").read_text(encoding="utf-8")
    assert '[FT_MARK_ARTWORK]     = "artwork"' in names   # the kind's name in the device's CSV


def test_giphys_files_are_numbered_as_the_source_numbers_them():
    header = (REPO / "components/source_giphy/giphy_parse.h").read_text(encoding="utf-8")
    numbers = {name: int(n) for name, n in re.findall(r"\bGIPHY_FILE_([A-Z0-9_]+) = (\d+)", header)}
    table = (REPO / "components/source_giphy/giphy_parse.c").read_text(encoding="utf-8")
    files = {numbers[name]: (rendition, "webp" if file.endswith(".webp") else "gif")
             for name, rendition, file in re.findall(r'\[GIPHY_FILE_([A-Z0-9_]+)\] = \{"(\w+)", "([\w.-]+)"\}', table)}
    assert set(files) == set(artworks.GIPHY_FILES) and len(files) == 9
    for number, (rendition, fmt) in files.items():
        name = artworks.GIPHY_FILES[number]
        assert name.startswith(rendition) and (name.endswith(fmt) or rendition.startswith("downsized"))


def test_klipys_files_are_numbered_as_the_source_numbers_them_and_packed_as_the_scheduler_packs_them():
    header = (REPO / "components/source_klipy/klipy_parse.h").read_text(encoding="utf-8")
    numbers = {name.lower().replace("_", " "): int(n) for name, n in re.findall(r"\bKLIPY_FILE_([A-Z_]+) = (\d+)", header)}
    assert numbers.pop("unnamed") == 0 and artworks.KLIPY_FILES[0] == ""
    assert numbers == {name: n for n, name in artworks.KLIPY_FILES.items() if n}
    scheduler = (REPO / "components/play_scheduler/play_scheduler.c").read_text(encoding="utf-8")
    assert "(record->identity.klipy.product & 1) | (record->identity.klipy.file << 1)" in scheduler
    assert artworks.file_name(KLIPY, 1 | (2 << 1)) == "gif small"    # a sticker, its small GIF
    assert artworks.file_name(KLIPY, 0) == "" and artworks.file_name(MAKAPIX, 7) == ""
    assert artworks.file_name(GIPHY, 7) == "downsized_medium"


# --- the rule ------------------------------------------------------------------------

def test_only_a_webp_from_giphy_or_klipy_is_avoidable():
    assert artworks.avoidable(GIPHY, WEBP) and artworks.avoidable(KLIPY, WEBP)
    for source, fmt in ((GIPHY, GIF), (KLIPY, GIF), (MAKAPIX, WEBP), (LOCAL, WEBP), (MUSEUM, PNG), (0, 0), (9, WEBP)):
        assert not artworks.avoidable(source, fmt), (source, fmt)
    assert artworks.label(GIPHY, WEBP) == "giphy webp"
    assert artworks.label(0, 0) == artworks.FOREIGN
    assert artworks.label(9, 9) == "source 9 format 9"


# --- showings and their frames ------------------------------------------------------

def test_a_showing_begins_at_the_generation_of_the_swap_before_its_mark():
    marks = [mark(1, 100, "swap", 7), mark(5, 180, "artwork", arg(GIPHY, WEBP, 2)), mark(9, 900, "swap", 8),
             mark(10, 910, "swap", 9), mark(12, 950, "artwork", arg(KLIPY, GIF, 1))]
    shows = artworks.showings(marks)
    assert [(s["gen"], s["label"], s["avoidable"], s["detail"]) for s in shows] == [(7, "giphy webp", True, 2),
                                                                                  (9, "klipy gif", False, 1)]


def test_frames_presented_before_the_mark_is_written_are_the_new_artworks():
    marks = [mark(1, 100, "swap", 7), mark(5, 180, "artwork", arg(GIPHY, WEBP)), mark(20, 900, "swap", 8),
             mark(25, 990, "artwork", arg(MAKAPIX, WEBP))]
    shows = artworks.showings(marks)
    frames = [frame(2, 90, 6), frame(3, 150, 7), frame(6, 200, 7), frame(21, 950, 8), frame(26, 1000, 8)]
    artworks.assign(frames, shows)
    assert [f["show"] for f in frames] == [None, 0, 0, 1, 1]


def test_a_generation_bumped_by_a_screen_stays_with_the_artwork_under_it():
    marks = [mark(1, 100, "swap", 7), mark(2, 110, "artwork", arg(GIPHY, GIF)), mark(8, 500, "swap", 8), mark(9, 600, "swap", 9)]
    shows = artworks.showings(marks)
    frames = [frame(3, 120, 7), frame(10, 610, 9)]
    artworks.assign(frames, shows)
    assert [f["show"] for f in frames] == [0, 0]


def test_without_a_swap_mark_a_showing_begins_at_its_time():
    shows = artworks.showings([mark(5, 180, "artwork", arg(GIPHY, WEBP))])
    assert shows[0]["gen"] is None
    frames = [frame(4, 170, 3), frame(6, 190, 3)]
    artworks.assign(frames, shows)
    assert [f["show"] for f in frames] == [None, 0]


def test_each_boot_has_its_own_generations_and_times():
    eg, et = 10**6, 10**12
    marks = [mark(1, 100, "swap", 7), mark(2, 110, "artwork", arg(GIPHY, WEBP)),
             mark(10**9 + 1, et + 50, "swap", 2, ep=1), mark(10**9 + 2, et + 60, "artwork", arg(KLIPY, WEBP), ep=1)]
    shows = artworks.showings(marks, eg, et)
    assert [(s["gen"], s["t_device"]) for s in shows] == [(7, 110), (eg + 2, 60)]
    frames = [frame(3, 120, 7), frame(10**9 + 0, et + 40, eg + 1, ep=1), frame(10**9 + 3, et + 70, eg + 2, ep=1)]
    artworks.assign(frames, shows)
    assert [f["show"] for f in frames] == [0, None, 1]   # the second boot's first frame is nobody's, not the first boot's


# --- the console's lines --------------------------------------------------------------

LOG = """2026-11-30T10:00:00.000 I (1200) sched: shown: at=1200345 source=3 format=1 detail=2 size=200x113 id=l0HlBO7eyXzSZkJri
2026-11-30T10:00:30.000 I (31200) sched: shown: at=31200999 source=1 format=2 detail=0 size=64x64 id=my cat (final).gif
2026-11-30T10:00:31.000 I (31300) content: channel abc (giphy): 350 records
2026-11-30T10:01:00.000 I (61200) sched: shown: at=61200000 source=4 form"""


def test_the_console_lines_are_read_and_a_cut_one_is_passed_over():
    lines = artworks.console_lines(LOG)
    assert lines == [
        {"at": 1200345, "source": 3, "format": 1, "detail": 2, "size": "200x113", "id": "l0HlBO7eyXzSZkJri"},
        {"at": 31200999, "source": 1, "format": 2, "detail": 0, "size": "64x64", "id": "my cat (final).gif"},
    ]


def test_a_showing_is_named_by_the_line_of_its_class_nearest_in_time():
    shows = artworks.showings([mark(1, 1200350, "artwork", arg(GIPHY, WEBP, 2)),     # 5 us after its line
                               mark(2, 31200999, "artwork", arg(LOCAL, WEBP)),       # the time of a line of another format
                               mark(3, 99000000, "artwork", arg(GIPHY, WEBP, 2))])   # no line near
    assert artworks.name_showings(shows, artworks.console_lines(LOG)) == 1
    assert [(s["id"], s["size"]) for s in shows] == [("l0HlBO7eyXzSZkJri", "200x113"), (None, None), (None, None)]


# --- the tally ------------------------------------------------------------------------

def run():
    marks = [mark(1, 0, "swap", 1), mark(2, 10, "artwork", arg(GIPHY, WEBP)),
             mark(100, 10_000, "swap", 2), mark(101, 10_010, "artwork", arg(MAKAPIX, WEBP)),
             mark(200, 20_000, "swap", 3), mark(201, 20_010, "artwork", arg(GIPHY, GIF))]
    shows = artworks.showings(marks)
    frames = []
    # Giphy WebP: 10 frames of 100 ms, 6 of them 10 ms behind (60 ms of 1 s: slow), one of those an overrun.
    for i in range(10):
        behind = i < 6
        frames.append(frame(3 + i, 20 + i, 1, late=10_000 if behind else 0, margin=-9_000 if behind else 500, overrun=i == 0))
    # Makapix WebP: 10 frames, 2 of them 20 ms behind (40 ms of 1 s: not slow), one starved, one under a screen.
    for i in range(10):
        frames.append(frame(102 + i, 10_020 + i, 2, late=20_000 if i < 2 else 0, margin=-20_000 if i < 2 else 500))
    frames.append(frame(150, 10_500, 2, late=300_000, margin=-300_000, starved=True))
    frames.append(frame(151, 10_600, 2, late=80_000, margin=-80_000, flags=artworks.FLAG_UI))
    # Giphy GIF: 10 frames on time.
    for i in range(10):
        frames.append(frame(202 + i, 20_020 + i, 3))
    artworks.assign(frames, shows)
    return shows, frames


def test_frames_are_counted_by_class_and_by_showing():
    shows, frames = run()
    t = artworks.tally(frames, shows)
    gw, mw, gg = t["classes"]["giphy webp"], t["classes"]["makapix webp"], t["classes"]["giphy gif"]
    assert (gw["showings"], gw["frames"], gw["behind"], gw["lost_us"], gw["overrun"], gw["slow_showings"]) == (1, 10, 6, 60_000, 1, 1)
    assert (mw["frames"], mw["behind"], mw["lost_us"], mw["starved"], mw["slow_showings"]) == (11, 2, 40_000, 1, 0)
    assert (gg["frames"], gg["behind"], gg["lost_us"]) == (10, 0, 0)
    assert gw["avoidable"] and not mw["avoidable"] and not gg["avoidable"]
    # A frame drawn by a screen is nobody's overrun, however late.
    screen = t["classes"][artworks.NOT_ARTWORK]
    assert (screen["frames"], screen["behind"]) == (1, 1) and not screen["avoidable"]
    assert [c["behind"] for c in t["showings"]] == [6, 2, 0]
    assert t["total"]["frames"] == len(frames) and t["total"]["showings"] == 3


def test_the_avoidable_share_is_of_each_measure():
    shows, frames = run()
    sh = artworks.shares(artworks.tally(frames, shows))
    assert sh["behind"] == 6 / 9 and sh["lost_us"] == 60_000 / 180_000
    assert sh["overrun"] == 1.0 and sh["slow_showings"] == 1.0


def test_with_nothing_lost_there_is_no_share():
    shows = artworks.showings([mark(1, 0, "swap", 1), mark(2, 10, "artwork", arg(GIPHY, GIF))])
    frames = [frame(3, 20, 1)]
    artworks.assign(frames, shows)
    assert set(artworks.shares(artworks.tally(frames, shows)).values()) == {None}


def test_frames_from_before_the_first_mark_are_set_apart():
    shows = artworks.showings([mark(5, 100, "swap", 4), mark(6, 110, "artwork", arg(KLIPY, WEBP))])
    frames = [frame(1, 10, 3, late=5000, margin=-5000), frame(7, 120, 4, late=5000, margin=-5000)]
    artworks.assign(frames, shows)
    t = artworks.tally(frames, shows)
    assert t["classes"][artworks.UNMARKED]["behind"] == 1 and t["classes"]["klipy webp"]["behind"] == 1
    assert artworks.shares(t)["behind"] == 0.5


def test_the_showings_of_one_artwork_are_added_up_and_the_slowest_comes_first():
    marks = [mark(1, 0, "swap", 1), mark(2, 10, "artwork", arg(GIPHY, WEBP)), mark(10, 100, "swap", 2),
             mark(11, 110, "artwork", arg(KLIPY, GIF)), mark(20, 200, "swap", 3), mark(21, 210, "artwork", arg(GIPHY, WEBP))]
    shows = artworks.showings(marks)
    shows[0]["id"] = shows[2]["id"] = "abc"
    frames = [frame(3, 20, 1, late=1000, margin=-1000), frame(12, 120, 2, late=1500, margin=-1500),
              frame(22, 220, 3, late=1000, margin=-1000)]
    artworks.assign(frames, shows)
    arts = artworks.by_artwork(shows, artworks.tally(frames, shows)["showings"])
    assert [(g["label"], g["id"], g["showings"], g["lost_us"]) for g in arts] == [("giphy webp", "abc", 2, 2000),
                                                                               ("klipy gif", None, 1, 1500)]


# --- the report -----------------------------------------------------------------------

def test_the_report_gives_the_share_and_names_the_artworks():
    shows, frames = run()
    shows[0]["id"], shows[0]["size"] = "l0HlBO7eyXzSZkJri", "200x113"
    t = artworks.tally(frames, shows)
    text = "\n".join(artworks.report(t, shows, 1, 50, {"giphy": "webp", "klipy": "gif"}))
    assert "avoidable share of the time lost: 33.3%" in text
    assert "| giphy webp | yes | 1 | 10 |" in text
    assert "| giphy webp | yes | l0HlBO7eyXzSZkJri | 200x113 | 1 | 10 | 6 | 0.1 s | 6.0% | 5.0 |" in text
    assert "Klipy was asked for GIF" in text
    assert "1 more frames were finished late by a starved producer" in text
    s = artworks.summary(t, shows)
    assert s["marked"] and s["avoidable_share"]["lost_us"] == 0.3333


def test_a_run_without_marks_says_so():
    t = artworks.tally([frame(1, 10, 1, late=5000, margin=-5000)], [])
    text = "\n".join(artworks.report(t, [], 0, 50))
    assert "no artwork marks" in text and "|" not in text
    s = artworks.summary(t, [])
    assert s["marked"] is False and set(s["avoidable_share"].values()) == {None} and s["behind"] == 1


# --- by size --------------------------------------------------------------------------

def test_a_size_is_read_from_the_console_and_classed_by_its_pixels():
    assert artworks.pixels("200x113") == 22600 and artworks.pixels(None) is None
    assert artworks.pixels("0x0") is None and artworks.pixels("wide") is None
    assert artworks.size_class(22600).startswith("under 40k")
    assert artworks.size_class(480 * 480).startswith("230k to 360k")
    assert artworks.size_class(720 * 720).startswith("360k to 518k") and artworks.size_class(720 * 721) == artworks.SIZE_ABOVE
    assert artworks.size_class(None) == artworks.SIZE_UNKNOWN


def test_showings_are_added_up_by_size_for_giphy_and_klipy_only():
    shows, frames = run()
    shows[0]["id"], shows[0]["size"], shows[0]["detail"] = "abc", "480x480", 6
    shows[1]["id"], shows[1]["size"] = "77", "64x64"
    t = artworks.tally(frames, shows)
    rows = artworks.showing_rows(shows, t["showings"])
    assert [(r["class"], r["file"], r["pixels"], r["frames"], r["lost_us"]) for r in rows] == [
        ("giphy webp", "original webp", 230400, 10, 60_000), ("makapix webp", "", 4096, 11, 40_000), ("giphy gif", "fixed_height gif", "", 10, 0)]
    assert (rows[0]["dur_ms"], rows[0]["produce_us"], rows[0]["decode_us"], rows[0]["upscale_us"]) == (100, 5000, 3750, 1250)
    sizes = artworks.by_size(rows)
    assert [(g["source"], g["format"], g["size"], g["showings"], g["artworks"], g["lost_us"], g["slow_showings"]) for g in sizes] == [
        ("giphy", "gif", artworks.SIZE_UNKNOWN, 1, 1, 0, 0), ("giphy", "webp", "230k to 360k (600x600)", 1, 1, 60_000, 1)]
    assert [(g["file"], g["showings"], g["slow_showings"]) for g in artworks.by_file(rows)] == [
        ("giphy fixed_height gif", 1, 0), ("giphy original webp", 1, 1)]
    text = "\n".join(artworks.report_sizes(rows))
    assert "| giphy | webp | 230k to 360k (600x600) | 1 | 1 | 0.0 min | 0.1 s | 6.0% | 1 (100.0%) | 3.8 | 5.0 |" in text
    assert "| giphy original webp | 1 |" in text and "makapix" not in text


def test_a_run_with_no_giphy_or_klipy_has_no_size_section():
    shows = artworks.showings([mark(1, 0, "swap", 1), mark(2, 10, "artwork", arg(MAKAPIX, GIF))])
    frames = [frame(3, 20, 1)]
    artworks.assign(frames, shows)
    assert artworks.report_sizes(artworks.showing_rows(shows, artworks.tally(frames, shows)["showings"])) == []
