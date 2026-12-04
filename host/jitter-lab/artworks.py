#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""artworks.py -- whose decode overruns a run's are (used by analyze.py).

A frame the decoder could not finish in time is acceptable when nothing
faster exists, and avoidable when it does. Giphy and Klipy give most
artworks as GIF and as WebP, and GIF decodes much faster, so the rule is:

    avoidable    a WebP from Giphy or Klipy
    acceptable   everything else

The firmware's trace says which artwork is on the panel with an "artwork"
mark each time one is shown (FT_MARK_ARTWORK, written by the scheduler), and
the console names it in a "shown:" line. This file reads both and tallies a
run's frames by source and format. No I/O here: analyze.py does that.

Two measures, because the renderer does not let a slow artwork fall far
behind: a frame finished after its time is presented at once and the next
is timed from there (the REBASED flag), so the artwork plays uniformly
slower and few of its frames are ever 50 ms late.

    overrun      analyze.py's: late by the warning threshold or more, and
                 explained by the producer
    behind       every frame the producer finished after its time
                 (ready_margin_us < 0) with a producer time normal for its
                 artwork. Its lateness is time the artwork lost for good, so
                 the sum over a showing is how much slower it played.
"""
from __future__ import annotations

from collections import defaultdict

# As p3a_record.h numbers them (test_artworks.py compares).
SOURCES = {0: "none", 1: "local", 2: "makapix", 3: "giphy", 4: "klipy", 5: "museum"}
FORMATS = {0: "unknown", 1: "webp", 2: "gif", 3: "png", 4: "jpeg", 5: "bmp"}

FLAG_UI, FLAG_BLACK = 8, 16
NOT_ARTWORK = "(a screen, not an artwork)"
UNMARKED = "(before the first mark)"
FOREIGN = "(not the scheduler's)"
SLOW_SHARE = 0.05         # a showing "played slow" when it lost this share of its time
MATCH_US = 50_000         # how far a console line's time may be from its mark's


def unpack(arg: int) -> tuple[int, int, int]:
    """FT_ARTWORK_ARG, taken apart: source, format, detail."""
    return arg & 0xFF, (arg >> 8) & 0xFF, (arg >> 16) & 0xFF


def label(source: int, fmt: int) -> str:
    if source == 0:
        return FOREIGN
    return f"{SOURCES.get(source, f'source {source}')} {FORMATS.get(fmt, f'format {fmt}')}"


def avoidable(source: int, fmt: int) -> bool:
    return SOURCES.get(source) in ("giphy", "klipy") and FORMATS.get(fmt) == "webp"


def showings(marks: list[dict], epoch_gen: int = 0, epoch_t: int = 0) -> list[dict]:
    """One entry per "artwork" mark, in order. `gen` is the renderer's
    generation the showing begins at: that of the last "swap" mark before it
    in the same boot (the player swaps, then reports the artwork shown), or
    None when the trace holds none, and then the showing begins at its time.
    analyze.py offsets each boot's generations by `epoch_gen` and its times by
    `epoch_t`; `gen` is offset like the frames', and `t_device` is the time as
    the device counted it, which is what its console printed."""
    out = []
    last_swap = {}  # boot -> generation
    for m in sorted(marks, key=lambda m: m["seq"]):
        if m["kind"] == "swap":
            last_swap[m["ep"]] = m["arg"]
        elif m["kind"] == "artwork":
            source, fmt, detail = unpack(m["arg"])
            gen = last_swap.get(m["ep"])
            out.append({"ep": m["ep"], "t": m["t"], "t_device": m["t"] - m["ep"] * epoch_t, "gen": None if gen is None else gen + m["ep"] * epoch_gen,
                        "source": source, "format": fmt, "detail": detail, "label": label(source, fmt),
                        "avoidable": avoidable(source, fmt), "id": None, "size": None})
    return out


def assign(frames: list[dict], shows: list[dict]) -> None:
    """Sets each frame's "show": the index of the showing it belongs to, or
    None for a frame from before the first one of its boot. A frame belongs
    to the last showing that had begun: by generation where the showing has
    one (the first frames of an artwork reach the panel a moment before its
    mark is written), by time otherwise."""
    by_ep = defaultdict(list)
    for i, s in enumerate(shows):
        by_ep[s["ep"]].append(i)

    def begun(s, f):
        return f["gen"] >= s["gen"] if s["gen"] is not None else f["t"] >= s["t"]

    at = {}  # boot -> position in by_ep[boot] of the current showing, -1 before the first
    for f in sorted(frames, key=lambda f: f["seq"]):
        mine = by_ep.get(f["ep"], [])
        k = at.get(f["ep"], -1)
        while k + 1 < len(mine) and begun(shows[mine[k + 1]], f):
            k += 1
        at[f["ep"]] = k
        f["show"] = mine[k] if k >= 0 else None


def console_lines(text: str) -> list[dict]:
    """The scheduler's "shown:" lines out of a UART log."""
    out = []
    for line in text.splitlines():
        head, sep, rest = line.partition(" shown: at=")
        if not sep:
            continue
        try:
            fields, _, ident = rest.partition(" id=")
            parts = fields.split()
            got = dict(p.split("=", 1) for p in parts[1:])
            out.append({"at": int(parts[0]), "source": int(got["source"]), "format": int(got["format"]),
                        "detail": int(got["detail"]), "size": got["size"], "id": ident.strip()})
        except (KeyError, ValueError, IndexError):
            continue  # a line cut short by a reset
    return out


def name_showings(shows: list[dict], lines: list[dict]) -> int:
    """Gives each showing the id and size of the console line written with
    its mark: the same source, format and detail, and the nearest time within
    MATCH_US. The console does not say which boot a line is from, and need
    not: the mark's time is to the microsecond. Returns how many were named."""
    by_kind = defaultdict(list)
    for ln in lines:
        by_kind[(ln["source"], ln["format"], ln["detail"])].append(ln)
    named = 0
    for s in shows:
        best = min(by_kind.get((s["source"], s["format"], s["detail"]), []), key=lambda ln: abs(ln["at"] - s["t_device"]),
                   default=None)
        if best is not None and abs(best["at"] - s["t_device"]) <= MATCH_US:
            s["id"], s["size"] = best["id"], best["size"]
            named += 1
    return named


def _blank():
    return {"showings": 0, "frames": 0, "intended_us": 0, "overrun": 0, "overrun_late_us": 0, "behind": 0, "lost_us": 0,
            "starved": 0, "slow_showings": 0, "avoidable": False}


def tally(valid: list[dict], shows: list[dict]) -> dict:
    """Counts a run's frames by class and by showing. `valid` are analyze.py's
    frames that have a lateness, each with "show" (assign), "overrun" and
    "starved" (analyze.py's classification). Returns
    {"classes": {label: counts}, "showings": [counts per showing], "total": counts}."""
    classes = defaultdict(_blank)
    per_show = [dict(_blank(), produce=[], decode=[], upscale=[], dur=[]) for _ in shows]
    for s in shows:
        classes[s["label"]]["showings"] += 1
        classes[s["label"]]["avoidable"] = s["avoidable"]
    for f in valid:
        show = f.get("show")
        if f["flags"] & (FLAG_UI | FLAG_BLACK):
            rows = [classes[NOT_ARTWORK]]
        elif show is None:
            rows = [classes[UNMARKED]]
        else:
            rows = [classes[shows[show]["label"]], per_show[show]]
            for k in ("produce", "decode", "upscale", "dur"):
                per_show[show][k].append(f[k])
        behind = f["margin"] < 0 and not f["starved"]
        for r in rows:
            r["frames"] += 1
            r["intended_us"] += f["dur"] * 1000
            if f["overrun"]:
                r["overrun"] += 1
                r["overrun_late_us"] += f["late"]
            if behind:
                r["behind"] += 1
                r["lost_us"] += max(f["late"], 0)
            elif f["margin"] < 0:
                r["starved"] += 1
    for s, c in zip(shows, per_show):
        if c["intended_us"] > 0 and c["lost_us"] >= SLOW_SHARE * c["intended_us"]:
            classes[s["label"]]["slow_showings"] += 1
    total = _blank()
    for c in classes.values():
        for k in total:
            if k != "avoidable":
                total[k] += c[k]
    return {"classes": dict(classes), "showings": per_show, "total": total}


def shares(t: dict) -> dict:
    """What part of each measure is avoidable, 0 to 1; None where the whole is 0."""
    out = {}
    for k in ("overrun", "overrun_late_us", "behind", "lost_us", "slow_showings"):
        whole = t["total"][k]
        part = sum(c[k] for c in t["classes"].values() if c["avoidable"])
        out[k] = part / whole if whole else None
    return out


def by_artwork(shows: list[dict], per_show: list[dict]) -> list[dict]:
    """The showings added up per artwork (a showing without a name stands
    alone), slowest first by time lost."""
    groups = {}
    for i, (s, c) in enumerate(zip(shows, per_show)):
        key = (s["label"], s["id"]) if s["id"] is not None else (s["label"], f"#{i}")
        g = groups.setdefault(key, {"label": s["label"], "id": s["id"], "size": s["size"], "avoidable": s["avoidable"],
                                    "showings": 0, "frames": 0, "intended_us": 0, "behind": 0, "lost_us": 0, "overrun": 0,
                                    "produce": []})
        g["showings"] += 1
        for k in ("frames", "intended_us", "behind", "lost_us", "overrun"):
            g[k] += c[k]
        g["produce"] += c["produce"]
    return sorted(groups.values(), key=lambda g: -g["lost_us"])


# identity.giphy.file, as giphy_parse.h numbers it (test_artworks.py compares).
GIPHY_FILES = {0: "fixed_height gif", 1: "fixed_height gif", 2: "fixed_height webp", 3: "fixed_width gif", 4: "fixed_width webp",
               5: "original gif", 6: "original webp", 7: "downsized_medium", 8: "downsized"}
# identity.klipy.file, as klipy_parse.h numbers it. The mark's detail holds
# the product in its lowest bit and this above it.
KLIPY_FILES = {0: "", 1: "gif", 2: "gif small", 3: "webp", 4: "webp small"}


def file_name(source: int, detail: int) -> str:
    """Which of an artwork's files a showing's record names; "" where the source has one file, or the record names none."""
    if SOURCES.get(source) == "giphy":
        return GIPHY_FILES.get(detail, "")
    if SOURCES.get(source) == "klipy":
        return KLIPY_FILES.get(detail >> 1, "")
    return ""


# An artwork's size class, by the pixels of one frame. The panel is 720x720: 518,400.
SIZE_EDGES = ((40_000, "under 40k (200x200)"), (80_000, "40k to 80k (283x283)"), (130_000, "80k to 130k (360x360)"),
              (230_000, "130k to 230k (480x480)"), (360_000, "230k to 360k (600x600)"), (518_401, "360k to 518k (720x720)"))
SIZE_ABOVE = "over 518k"
SIZE_UNKNOWN = "size not known"


def pixels(size: str | None) -> int | None:
    """The pixels of one frame, from a "WxH" as the console prints it; None when it gives none."""
    try:
        w, h = (int(x) for x in (size or "").split("x"))
    except ValueError:
        return None
    return w * h if w > 0 and h > 0 else None


def size_class(px: int | None) -> str:
    if px is None:
        return SIZE_UNKNOWN
    return next((name for edge, name in SIZE_EDGES if px < edge), SIZE_ABOVE)


def _mid(values):
    v = sorted(values)
    return v[len(v) // 2] if v else 0


def showing_rows(shows: list[dict], per_show: list[dict]) -> list[dict]:
    """One row per showing, for showings.csv: what it was and how it played.
    The times are medians over its frames, in microseconds; `dur_ms` is the
    time a frame was meant to stay; `file` is which of the artwork's files
    the record names (Giphy, Klipy), else empty."""
    rows = []
    for s, c in zip(shows, per_show):
        px = pixels(s["size"])
        rows.append({"ep": s["ep"], "t_us": s["t"], "class": s["label"], "source": SOURCES.get(s["source"], s["source"]),
                     "format": FORMATS.get(s["format"], s["format"]), "detail": s["detail"],
                     "file": file_name(s["source"], s["detail"]),
                     "id": s["id"] or "", "size": s["size"] or "", "pixels": px if px is not None else "",
                     "frames": c["frames"], "intended_us": c["intended_us"], "behind": c["behind"], "lost_us": c["lost_us"],
                     "overrun": c["overrun"], "dur_ms": _mid(c["dur"]), "produce_us": _mid(c["produce"]),
                     "decode_us": _mid(c["decode"]), "upscale_us": _mid(c["upscale"])})
    return rows


def by_size(rows: list[dict], sources=("giphy", "klipy")) -> list[dict]:
    """The showings of the sources that offer a GIF in several sizes, added up
    by format and size class, smallest first. A showing is slow as in tally().
    `decode_us` and `produce_us` are the medians of the showings' medians."""
    groups = {}
    order = [name for _, name in SIZE_EDGES] + [SIZE_ABOVE, SIZE_UNKNOWN]
    for r in rows:
        if r["source"] not in sources or r["frames"] == 0:
            continue
        key = (r["source"], r["format"], size_class(r["pixels"] if r["pixels"] != "" else None))
        g = groups.setdefault(key, {"source": key[0], "format": key[1], "size": key[2], "showings": 0, "artworks": set(),
                                    "frames": 0, "intended_us": 0, "lost_us": 0, "slow_showings": 0, "decode": [], "produce": []})
        g["showings"] += 1
        g["artworks"].add(r["id"] or id(r))
        for k in ("frames", "intended_us", "lost_us"):
            g[k] += r[k]
        if r["intended_us"] > 0 and r["lost_us"] >= SLOW_SHARE * r["intended_us"]:
            g["slow_showings"] += 1
        g["decode"].append(r["decode_us"])
        g["produce"].append(r["produce_us"])
    out = []
    for key in sorted(groups, key=lambda k: (k[0], k[1], order.index(k[2]))):
        g = groups[key]
        out.append({**{k: g[k] for k in ("source", "format", "size", "showings", "frames", "intended_us", "lost_us", "slow_showings")},
                    "artworks": len(g["artworks"]), "decode_us": _mid(g["decode"]), "produce_us": _mid(g["produce"])})
    return out


def by_file(rows: list[dict]) -> list[dict]:
    """Giphy's and Klipy's showings added up by which of an artwork's files
    the record names (a Klipy record of before 2026-12-04 names none)."""
    groups = {}
    for r in rows:
        if r["source"] not in ("giphy", "klipy") or r["frames"] == 0:
            continue
        name = f"{r['source']} {r['file'] or '(not named)'}"
        g = groups.setdefault(name, {"file": name, "showings": 0, "intended_us": 0, "lost_us": 0, "slow_showings": 0})
        g["showings"] += 1
        g["intended_us"] += r["intended_us"]
        g["lost_us"] += r["lost_us"]
        g["slow_showings"] += r["intended_us"] > 0 and r["lost_us"] >= SLOW_SHARE * r["intended_us"]
    return sorted(groups.values(), key=lambda g: g["file"])


def report_sizes(rows: list[dict]) -> list[str]:
    """The report's section on size, as lines of Markdown; nothing when no
    showing was Giphy's or Klipy's."""
    sizes = by_size(rows)
    if not sizes:
        return []
    out = ["## Giphy and Klipy by the size of the file played\n",
           "A smaller file of the same artwork exists for most of these, so time lost here may be avoidable too. "
           "The size is the pixels of one frame; the decode and producer times are the median showing's median frame.\n",
           "| source | format | size | showings | artworks | play time | time lost | slower by | showings slow | decode ms | "
           "producer ms |\n|---|---|---|---|---|---|---|---|---|---|---|"]
    for g in sizes:
        out.append(f"| {g['source']} | {g['format']} | {g['size']} | {g['showings']} | {g['artworks']} | "
                   f"{g['intended_us'] / 60e6:.1f} min | {g['lost_us'] / 1e6:.1f} s | {_pct(g['lost_us'], g['intended_us'])} | "
                   f"{g['slow_showings']} ({_pct(g['slow_showings'], g['showings'])}) | {g['decode_us'] / 1000:.1f} | "
                   f"{g['produce_us'] / 1000:.1f} |")
    files = by_file(rows)
    if files:
        out.append("\n| the file the record names | showings | play time | time lost | slower by | showings slow |\n|---|---|---|---|---|---|")
        for g in files:
            out.append(f"| {g['file']} | {g['showings']} | {g['intended_us'] / 60e6:.1f} min | {g['lost_us'] / 1e6:.1f} s | "
                       f"{_pct(g['lost_us'], g['intended_us'])} | {g['slow_showings']} ({_pct(g['slow_showings'], g['showings'])}) |")
    out.append("")
    return out


def _pct(part, whole):
    return f"{100.0 * part / whole:.1f}%" if whole else "-"


def _share(x):
    return "-" if x is None else f"{100.0 * x:.1f}%"


def report(t: dict, shows: list[dict], named: int, warn_ms: int, asked: dict | None = None, top: int = 20) -> list[str]:
    """The report's section, as lines of Markdown."""
    out = ["## Decode overruns by source and format\n"]
    if not shows:
        out.append("_this run's firmware wrote no artwork marks: its overruns cannot be laid at a source_\n")
        return out
    out.append("Avoidable: a WebP from Giphy or Klipy (a faster file of the same artwork exists). Acceptable: the rest. "
               f"\"Overrun\" is a frame {warn_ms} ms late or more that the producer explains; \"behind\" is every frame the "
               "producer finished after its time, and the time lost is how much later the artwork ran because of them.\n")
    if asked:
        out.append("- formats asked for: " + ", ".join(f"{k} {v}" for k, v in sorted(asked.items())))
        if asked.get("klipy") == "gif":
            out.append("- Klipy was asked for GIF: a Klipy WebP here is one Klipy has no GIF of (a fallback), or one "
                       "downloaded while the setting was WebP (the format is not part of a Klipy record, so a file "
                       "already on the card keeps playing)")
    out.append(f"- showings: {len(shows)}, named from the console: {named}\n")
    out.append("| class | avoidable | showings | frames | play time | overruns | behind (of its frames) | time lost | slower by | "
               "showings slow |\n|---|---|---|---|---|---|---|---|---|---|")
    order = sorted(t["classes"].items(), key=lambda kv: (-kv[1]["lost_us"], kv[0]))
    for name, c in order:
        out.append(f"| {name} | {'yes' if c['avoidable'] else 'no'} | {c['showings']} | {c['frames']} | "
                   f"{c['intended_us'] / 60e6:.1f} min | {c['overrun']} | {c['behind']} ({_pct(c['behind'], c['frames'])}) | "
                   f"{c['lost_us'] / 1e6:.1f} s | {_pct(c['lost_us'], c['intended_us'])} | {c['slow_showings']} |")
    tot, sh = t["total"], shares(t)
    out.append("")
    out.append(f"- **avoidable share of the time lost: {_share(sh['lost_us'])}** (of {tot['lost_us'] / 1e6:.1f} s)")
    out.append(f"- avoidable share of the frames behind: {_share(sh['behind'])} (of {tot['behind']})")
    out.append(f"- avoidable share of the overruns: {_share(sh['overrun'])} by count (of {tot['overrun']}), "
               f"{_share(sh['overrun_late_us'])} by lateness")
    out.append(f"- avoidable share of the showings that played slow ({SLOW_SHARE:.0%} or more of their time lost): "
               f"{_share(sh['slow_showings'])} (of {tot['slow_showings']})")
    if tot["starved"]:
        out.append(f"- {tot['starved']} more frames were finished late by a starved producer (not a slow decode): not counted above")
    arts = [g for g in by_artwork(shows, t["showings"]) if g["lost_us"] > 0]
    if arts:
        out.append(f"\n### The artworks that lost the most time ({min(top, len(arts))} of {len(arts)})\n")
        out.append("| class | avoidable | id | size | showings | frames | behind | time lost | slower by | producer p50 ms |"
                   "\n|---|---|---|---|---|---|---|---|---|---|")
        for g in arts[:top]:
            p = sorted(g["produce"])
            out.append(f"| {g['label']} | {'yes' if g['avoidable'] else 'no'} | {g['id'] or '?'} | {g['size'] or '?'} | "
                       f"{g['showings']} | {g['frames']} | {g['behind']} | {g['lost_us'] / 1e6:.1f} s | "
                       f"{_pct(g['lost_us'], g['intended_us'])} | {p[len(p) // 2] / 1000 if p else 0:.1f} |")
    out.append("")
    return out


def summary(t: dict, shows: list[dict]) -> dict:
    """The same, for summary.json."""
    sh = shares(t) if shows else dict.fromkeys(shares(t))   # without marks nothing is known to be avoidable, or not
    return {"marked": bool(shows), "showings": len(shows), "behind": t["total"]["behind"], "lost_s": t["total"]["lost_us"] / 1e6,
            "avoidable_share": {k: (None if v is None else round(v, 4)) for k, v in sh.items()},
            "classes": {name: {k: v for k, v in c.items()} for name, c in t["classes"].items()}}
