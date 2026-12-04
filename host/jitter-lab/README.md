# jitter-lab — host tooling for the jitter work stream

> **State on `v2` (2026-11-19).** The frame trace and its endpoints are in
> 2.0 under `/api/v2/debug/`, and `pull_frames.py`, `analyze.py`,
> `serial_logger.py` and `run_audit.py` work against it. The other tools
> still speak to 1.x endpoints that 2.0 does not have yet (`build.ps1` and
> `soak.ps1` build 1.x; `snapshot_settings.py`, `stress.py` and the
> experiment scripts use the 1.x settings, playset and upload routes). They
> are adapted when the soak is set up (M6.1). For a quick reading use
> `python -m pytest tests/device/test_timing.py --build trace-test -s`.

See `docs/jitter/README.md` for the work stream's status, rules and diagnostic builds.
All tools are plain Python 3 (system `python`, needs `pyserial` + `requests`,
both present on the laptop) or PowerShell 7.

## Facts every tool must respect

- Dev device UART: **COM5**, 115200. `serial_logger.py` opens it with DTR/RTS
  pre-set low and **does not reset the board** (verified 2026-08-28: uptime kept
  climbing across a logger start). .NET `SerialPort` and `idf.py monitor`
  without `--no-reset` DO reset it. `idf.py flash` always resets (by design).
- Device HTTP: `http://p3a-fab.local`. `GET /config` contains API keys:
  `snapshot_settings.py` redacts every `*_api_key`; nothing else reads it.
- Raw run data and the generated `report.md` go to
  `host/jitter-lab/runs/<RUN-ID>/` (gitignored). Per-run notes are not
  committed; results that matter go into `docs/jitter/REPORT.md`.
- Run IDs: `RUN-YYYYMMDD-NN` (`soak.ps1 -NewRunId` prints the next free one).
- Ring capacity is 8192 entries (~4 min of 30 fps frames + marks): the puller
  must poll at least every 2-3 minutes or rows are lost.

## Tools

| Tool | Purpose |
|------|---------|
| `build.ps1 [-Diag] [-Flash] [-FullClean] [-Port COM5] [-Extra overlay...] [-Suffix name] [-FlashOnly]` | Activates IDF, builds release (`build/`) or diag (`build-diag/`, release sdkconfig + `sdkconfig.diag.defaults`; the generated `build-diag/sdkconfig` is regenerated automatically when any source file is newer, because IDF applies defaults only at creation). `-Extra` adds overlays, `-Suffix` builds into `build-diag-<name>/`. Guards: release `sdkconfig` unchanged, P4 rev-v1.0 lines present, trace on/off as expected, wrap on in release. Prints an `ARM:` line (wrap / IDF patch presence from the map file + sha256). `-Flash` flashes the dev unit (stop any logger first: flashing needs COM5); `-FlashOnly` flashes an existing build dir with esptool and never rebuilds. **Run from PowerShell, not Git Bash**: with `MSYSTEM` set, `idf.py` refuses to build. |
| `arm_reproducer.py RUN --arm stock\|patch\|wrap` | esp-idf #19034 evaluation: checks the device's reported busy-wait variant matches the arm, uploads the bar GIF, dwell 3600 s, runs `sd_experiment.py`, restores settings. |
| `run_audit.py RUN` | Reboot classification (UART `rst:` reason + panic/deliberate markers: external vs firmware vs deliberate) and coverage gaps from puller heartbeats (laptop sleep) → `audit.md`. |
| `serial_logger.py COM5 RUN` | Persistent reset-free UART logger → `uart.log`, parsed `JTR\|` stall reports → `stalls.jsonl`, heartbeat `state.json`. Reconnects on error. |
| `pull_frames.py RUN [--every 120] [--hours N] [--once]` | Incremental `GET /api/debug/frames?since=` → `frames.csv`; `stats.jsonl`; `device.jsonl` (`/api/state`, `/api/memory`). Cursor in `pull_state.json`. |
| `snapshot_settings.py save\|restore\|set\|show RUN` | Redacted settings snapshot before a run; restore of show_fps / max_speed / brightness / rotation / dwell / active playset afterwards. |
| `analyze.py RUN` | `frames.csv` + `stalls.jsonl` → `report.md` + `summary.json`: lateness percentiles/histogram, stall list with mark attribution and UART task deltas, overrun (out-of-scope) separation. |
| `soak.py --hours N [--mix work\|stress64\|gifs\|gifs2\|gifs3] [--dwell S] [--shipped] [--format gif\|webp] [--giphy-rendition R] [--giphy-downsized on\|off] [--smooth on\|off]` | A soak against 2.0, start to report: sets the workload, runs the logger and the puller, analyzes, restores the unit. `--shipped` sets the settings that choose a GIF's file to their defaults and lists every channel again; `--format`, the two `--giphy-` options and `--smooth` then change one each. The `gifs` mix is Giphy and Klipy only, `gifs2` the same with other searches, `gifs3` the channels of both. `P3A_SOAK_KLIPY_KEY` in the environment is the Klipy key for the run (the unit's own has an hourly limit a soak reaches); the lab's is put back at the end. Keeps Windows from sleeping by itself. |
| `artworks.py` | Used by `analyze.py`: lays a run's decode overruns at a source and a format, and Giphy's and Klipy's at the size of the file played, from the scheduler's `artwork` marks and its `shown:` console lines. See "Whose the decode overruns are" below. `test_artworks.py` is its test. |
| `soak.ps1 -Start/-Status/-Stop -Run RUN` | Detached logger + puller (survive the agent session), pids in `pids.json`; `-Stop` does a final pull and runs `analyze.py`. |
| `find_port.ps1` | Read-only COM probe. **Resets the board.** Last resort. |

## Whose the decode overruns are

A frame the decoder could not finish in time is acceptable when nothing
faster exists. Giphy and Klipy give most artworks as GIF and as WebP, and
GIF decodes much faster, so the rule is: **a WebP from Giphy or Klipy is an
avoidable overrun; every other overrun is acceptable.**

In a build that traces, the scheduler writes an `artwork` mark each time an
artwork reaches the panel (source, format, and which of the source's files)
and a console line `sched: shown: at=<us> source= format= detail= size= id=`
that names it. `analyze.py` gives every frame to the showing it belongs to
and adds a section to `report.md`, "Decode overruns by source and format",
and a `decode` object to `summary.json`:

- per class (`giphy webp`, `makapix webp`, ...): showings, frames, overruns
  (the existing count: 50 ms late or more, explained by the producer),
  frames **behind** (the producer finished after the frame's time,
  `ready_margin_us < 0`, with a producer time normal for the artwork), the
  **time lost** (the lateness of those frames, which the renderer never
  takes back: it is how much slower the artwork played) and the showings
  that lost 5% or more of their time;
- the avoidable share of each of those. The one to quote is the share of
  the time lost: few frames of a slow artwork are ever 50 ms late, because
  the renderer times each frame from the one before (REBASED);
- the artworks that lost the most time, by id.

Both formats default to GIF, so on the unit's own settings the avoidable
class holds only Klipy's fallbacks (a WebP where Klipy has no GIF). The
study is two runs:

```powershell
python host/p3a-lab/lab.py flash trace
python host/jitter-lab/soak.py --hours 3                 # what a unit plays as shipped
python host/jitter-lab/soak.py --hours 3 --format webp   # what it plays when asked for WebP
```

### By the size of the file

Format is half of it. Giphy and Klipy also give an artwork in several
sizes, and p3a's defaults take a large one (Giphy's downsized-medium or
original, Klipy's largest within one and a half screens). A large GIF that
plays slow may be avoidable too. So the report has a second section,
"Giphy and Klipy by the size of the file played": showings, time lost and
median decode time by format and by the pixels of one frame, and Giphy's by
which of its files was played. `showings.csv` in the run's folder has one
row per showing (what it was, its size, its frames, the time it lost, its
median decode, upscale and producer times) for anything the report does
not add up.

What came of it is the `smooth_playback` setting (`docs/2.0/DECISIONS.md`
D106): the firmware takes the small file of a GIF whose large one would
play slow, by what the listing says. `--shipped` runs with it on, as a unit
ships; `--shipped --smooth off` is the same run without it, which is what
the rule's numbers were fitted on. A run that is to change one of those
numbers needs the listing's own facts about each artwork played (bytes,
frame count), which the device does not log: they are asked of the two
services afterwards, by id.

The study's runs are compact: Giphy and Klipy only, 15 s an artwork, three
hours, about 700 showings.

```powershell
python host/jitter-lab/soak.py --hours 3 --mix gifs --dwell 15 --shipped                 # as shipped
python host/jitter-lab/soak.py --hours 3 --mix gifs --dwell 15 --shipped --smooth off    # every large file
python host/jitter-lab/soak.py --hours 3 --mix gifs --dwell 15 --shipped --format webp   # the same, as WebP
python host/jitter-lab/soak.py --hours 3 --mix gifs --dwell 15 --shipped --giphy-downsized off   # Giphy's 200-pixel files
```

A run made by firmware older than the mark says so in its report and
counts nothing by class.

## Device endpoints added by the diag build (`CONFIG_P3A_FRAME_TRACE`)

```
GET  /api/v2/debug/frames?since=<seq>    CSV; last line "#next,<seq>"
GET  /api/v2/debug/frames/stats          JSON aggregates, histogram, kind names, config
POST /api/v2/debug/frames/reset          restart aggregates (ring kept)
POST /api/v2/debug/mark?arg=<n>          user marker (run boundaries)
```

On `v2` these are in `components/p3a_net/net_trace_api.c`, in builds made
with `lab.py build trace` or `build trace-test`. The 1.x `provoke` endpoint
was not carried over; it is in the history of `main` if a stall has to be
provoked again.

UART report format (one block per stall, rate-limited 1 per 5 s):

```
JTR|STALL seq=<seq> t_us=<present> lateness_ms=<n> margin_ms=<n> dur_ms=<n> flags=0x..
JTR|F <seq> <t_us> <lateness_us> <margin_us> <produce_us> <decode_us> <upscale_us> <free_wait_us> <vsync_wait_us> <dur_ms> <qd> <flags> <gen>
JTR|M <seq> <t_us> <kind> <phase> <arg> <core> <task_tag>
JTR|T window_us=<n> tasks=<n>            then one line per task that used >= 0.5 % of the window:
JTR|T <name> core=<0|1|any> prio=<p> run_us=<delta> state=<s>    (core = pinned affinity; 'any' = unpinned; prio may be temporarily inherited)
JTR|END
```

Caveat: `JTR|T` deltas compare the current task list with the reporter's
last periodic snapshot (≤ 1 s old); a task that was created and deleted inside
the window (e.g. the `cpu1` provoke hog) does not appear. Persistent culprits do.

## Invoking builds from an agent session

Never pipe `build.ps1` / `idf.py` through `Select-Object -First N`: PowerShell
stops the upstream pipeline once N objects have passed, which kills the build
mid-way (it happened 2026-08-29 with cmake's "Performing Test ... Failed" lines
matching an `error|failed` filter). Redirect the full output to a log file and
grep it afterwards, or use `Select-Object -Last N`.

## Typical session

```powershell
pwsh host/jitter-lab/build.ps1 -Diag -Flash            # needs COM5 free
$run = pwsh host/jitter-lab/soak.ps1 -NewRunId
pwsh host/jitter-lab/soak.ps1 -Start -Run $run -Hours 4 -Note "baseline, Work mix"
pwsh host/jitter-lab/soak.ps1 -Status -Run $run
pwsh host/jitter-lab/soak.ps1 -Stop -Run $run            # final pull + analyze -> runs/$run/report.md
python host/jitter-lab/snapshot_settings.py restore $run
```
