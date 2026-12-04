# Jitter Work Stream — Final Report

Standalone summary of the jitter work stream: what the stalls were, what
caused them, what was changed, and the evidence. Written 2026-08-30.
`README.md` holds the open follow-up (esp-idf #19034), the diagnostic builds
and the lab tooling. Per-run notes and the working journal were retired from
the tree; they remain in git history before the 2026-10 docs cleanup.

## 1. Problem and pass bar

p3a occasionally froze an animation for ~100–500 ms and then resumed, on any
artwork, sporadically, under the normal workload (Makapix + Giphy/Klipy +
museum channels, Wi-Fi up). Out of scope by decision: uniform slowdown on
artworks the chip cannot decode in time (producer overrun), and 60 Hz
quantization judder.

Pass bar (Fab, 2026-08-28): **no presented-frame lateness ≥ 100 ms during a
multi-hour soak on the normal workload.** Warning tier 50 ms.

## 2. Result in one table

Same playset ("Work mix"), same device (dev unit `p3a-fab.local`, COM5),
in-scope stalls per hour as reported by `host/jitter-lab/analyze.py`
(overrun frames excluded):

| Build | Fixes | Run | Hours | Stalls ≥100 ms | /h | Warns | p99 lateness |
|---|---|---|---|---|---|---|---|
| unfixed | — | RUN-20260828-06 | 0.85 | 32 | 37.7 | 22 | 145 ms* |
| fix 1 | aligned SD DMA buffers | RUN-20260829-01 | 0.64 | 5 | 7.8 | 4 | |
| fixes 1–2 | + aligned psram_alloc | RUN-20260829-07 | 1.84 | 5 | 2.7 | 2 | |
| fixes 1–3 | + band-stealing upscale | RUN-20260829-10 | 0.96 | 3 | 3.1 | 1 | |
| fixes 1–5 | + paced cache flush, verify batches | RUN-20260829-11 | 4.63 | 2 | 0.43 | 1 | |
| fixes 1–6 | + POSIX read() artwork loads | RUN-20260829-12 | 12.07 | 7 (all `ota_check`) | 0.58 | | |
| fixes 1–7b + Phase 6 | + networking on core 0, re-baseline | RUN-20260830-03 | 3.75 | 1 | 0.27 | 1 | 41 ms |
| fixes 1–8 + Phase 6 | + yielding SD idle wait | RUN-20260830-05 | 2.70 | **0** | **0** | **0** | 37.6 ms |
| Phase 7: release config + trace | same code, no diag scheduler | RUN-20260830-06 | 3.06 | **0** | **0** | **0** | 36.7 ms |
| **p3a 2.0** (`v2`, release config + trace) | the same fixes, carried into the rebuilt firmware | RUN-20261125-02 | 3.03 | **0** | **0** | **0** | 47.5 ms |
| **p3a 2.0**, 63 channels | the playset shape that livelocked 1.x's card | RUN-20261126-01 | 3.02 | **0** | **0** | **0** | 41.0 ms |
| **p3a 2.0**, the long run | the work mix for more than a day | RUN-20261128-01 | 27.01 | **0** | **0** | **0** | 53.7 ms |

\* p99 in the unfixed run is dominated by the overrun sawtooth that Phase 6
later removed; the stall column is the comparable number.

The 2.0 row (2026-11-26) is not the same playset: 1.x's "Work mix" was a
playset on the dev unit whose contents were never written down. 2.0's is
defined in `host/jitter-lab/soak.py` (the card, Makapix promoted, two Giphy
and two Klipy channels, two museums, all downloading). Its p99 is higher
because that mix contained a few animations whose frames take about 100 ms
to decode against a 30 ms frame time: 801 overrun frames of 50 to 158 ms,
out of scope by this report's definition, and still counted in the
percentile. Sixty other frames were stills drawn again mid-dwell, which
2.0's renderer does not present while unchanged; the analyzer now names
them and does not judge them (nothing was moving).

Run IDs refer to raw captures kept on the lab laptop
(`host/jitter-lab/runs/`, not committed).

## 3. What the stalls were

The frame trace (`components/frame_trace`, Kconfig `P3A_FRAME_TRACE`, default
off) records, per presented frame, when it was due, when it hit the panel, and
how long its decode and upscale took, plus span marks for SD reads/writes,
flash ops, NVS commits, downloads, cache refreshes, HTTP requests and MQTT
receives. The analyzer separates **producer-bound** frames (the frame was not
ready in time because the artwork is too heavy: out of scope) from **in-scope
stalls** (the frame was late although the pipeline should have kept up).

Two independent mechanisms were found:

### 3.1 SD command storms slow both cores (the dominant family)

Signature: a single frame whose **upscale** time balloons from ~14 ms to
50–780 ms while decode is unchanged, or a decode that runs 3–4× slower for a
few hundred ms, always overlapping bursts of SD activity by another task
(`download_mgr`, `event_bus`, `anim_loader`).

Root physics (H3c, RUN-20260830-03/04): after every SD write, IDF's
`sdmmc_wait_for_idle()` polls CMD13 (SEND_STATUS) **without yielding** for up
to 100 ms until the card reports ready. This card is busy 1–45 ms per block, so
each write is followed by hundreds of back-to-back SD commands. During such a
storm, decode and upscale on **both** cores run 3–50× slower (measured; the
exact hardware reason, presumably the SD host's DMA/AHB traffic and interrupt
load, was not pinned down further). Substituting a yielding wait (one CMD13 per
FreeRTOS tick) turns the on-demand reproducer from 6–9 anomalies / 535 ms into
0 / 18 ms.

Everything that multiplied the number of SD commands multiplied the exposure:

- **Bounce path (H3b).** The ESP32-P4 SD host DMAs directly to PSRAM only when
  the buffer address and size are both 128-byte (cache-line) aligned; otherwise
  it bounces 512 B per command. `http_fetch`'s 32 KB download chunk and the
  loader's file buffer both failed the check: 64 commands per 32 KB write,
  ~1000 per 500 KB artwork read.
- **stdio sector reads.** newlib's stdio buffer is 512 B
  (`CONFIG_FATFS_VFS_FSTAT_BLKSIZE=0`), so `fread()` fetched one sector per SD
  command regardless of the request size: a 4.6 MB artwork was 9523 reads
  over 5.6 s. `setvbuf(_IONBF)` did not help (newlib then reads through a
  1-byte buffer).
- **Back-to-back cache saves** (`channel_cache_flush_all`: temp file + rename +
  FAT/directory updates per cache) and the **LAI verify sweep** (batches of 16
  `stat()` = 170–209 directory reads per ~100 ms).

### 3.2 Priority inheritance drags a network task onto the render core

Signature (RUN-20260829-12, the overnight run): lateness 600–700 ms with the
frame ready 164 ms **early**, i.e. the consumer itself was preempted. The
periodic OTA check (`ota_check`, prio 3, unpinned) inherits priority 18 from
lwIP's `tcpip` task while holding a socket/TLS lock and, unpinned, lands on
core 1 and runs above the consumer (prio 6). Reproduced 3/3 with
`POST /ota/check`; 0/3 after the fix.

### 3.3 Not the cause (tested and closed)

- PSRAM bandwidth saturation (H4): memcpy/CRC streams over 64 KB–1 MB on
  either core at prio 4/6, busy-spin controls, cache-sync provocations: no
  stalls.
- Flash/NVS writes (H1): forced NVS commits produced nothing measurable.
- Logging (H5): a log flood adds ~18 % upscale drag but no stalls.
- Interrupts-off windows on core 0 (H6) do not cause lateness but drop panel
  frames (one-frame blue flash); found in my own diagnostics
  (`uxTaskGetSystemState` once per second) and removed. Release code was not
  observed doing it.

## 4. What changed

All fixes are on `main` (`8cf28935`); each is its own commit whose message
names its before/after runs.

| # | Commit (main) | Change |
|---|---|---|
| 1 | `6ca1e7c5` | `http_fetch` chunk and `loader_service` file buffer 128-byte aligned (address and size): SD DMA goes straight to PSRAM |
| 2 | `a2650d2e` | `psram_malloc/calloc` 128-byte aligned (`PSRAM_ALLOC_ALIGN`), so every PSRAM buffer that reaches FATFS qualifies |
| 3 | `69ba412f` | CPU upscale: work-stealing 24-row bands from one atomic counter instead of a fixed top/bottom split (a stalled core costs one band, not half the frame) |
| 4 | `30805a68` | `channel_cache_flush_all`: 300 ms gap between dirty-cache saves |
| 5 | `4f389697` | LAI verify sweep: batches of 4 `stat()` with 40 ms pauses |
| 6 | `944dd73a` | Artwork loads and pinned-artwork copies via POSIX `read()` (whole-cluster transfers); channel cache loads get a file-sized aligned stdio buffer |
| 7 | `a61c3c69` | lwIP `tcpip` pinned to core 0 (`CONFIG_LWIP_TCPIP_TASK_AFFINITY_CPU0=y`, the only functional release `sdkconfig` change; the other diff is the `# CONFIG_P3A_FRAME_TRACE is not set` menu lines) and `ota_check` pinned to core 0 |
| 7b | `24164cb3` | Every networking/SD/event task and the HTTP server pinned to core 0 (32 call sites) |
| 8 | `8cf28935` | New always-on component `sd_idle_wait`: link-time `--wrap` of `sdmmc_wait_for_idle` that yields one tick between CMD13 polls. Removes the root physics; fixes 1–6 remain as command-count reductions |

Landed with the final merge of `feat/jitter` (`f65f1dd4`, 2026-08-30):

- **Phase 6 catch-up policy** (`main/display_renderer.c`): a frame that is
  late because the producer is late re-baselines the playhead to now (uniform
  slowdown) instead of accumulating toward the 250 ms resync and snapping;
  frames ready in time but presented late keep the catch-up path. On
  producer-bound artworks: 0 resyncs, p99 lateness 245 → 41 ms, no periodic
  skip.
- **Diagnostics**, all behind `CONFIG_P3A_FRAME_TRACE` (default off, zero
  code/data in release): frame ring + span marks, stall detector with
  per-generation EMA gating, UART `JTR|` reporter, `/api/debug/frames*`
  endpoints, FPS-overlay worst-lateness readout, dev-only provocation
  endpoints (`P3A_FRAME_TRACE_DEV_ENDPOINTS`), `sdkconfig.diag.defaults` and
  `sdkconfig.trace.defaults` overlays.
- **Host lab** `host/jitter-lab/`: reset-free UART logger, HTTP frame puller
  (reboot-aware), analyzer, run comparator, soak orchestrator, settings
  snapshot/restore (keys redacted), experiment and stress scripts.

## 5. Verification

- **A/B pairs** for every fix (same playset, same probes), see §2.
- **On-demand reproducers**: `sd_experiment.py` (bounce vs aligned vs internal
  buffers, 512 B vs 32 KB writes), `provoke_experiment.py` (cache sync,
  memory streams, spins, log floods), `POST /ota/check` ×3.
- **Stress** (`stress.py`, RUN-20260830-02): rapid swaps, playset switches,
  a web-UI polling storm, OTA checks, forced refreshes, uploads: 0 stalls in
  all six phases; the uploads' residual sub-100 ms hiccups became fix 9.
- **Overnight**: 12 h clean apart from the OTA class that became fix 7.
- **Phase 7** (release `sdkconfig` + `sdkconfig.trace.defaults`, no FreeRTOS
  run-time stats, no dev endpoints): RUN-20260830-06, 3.06 h, 146 901 valid
  frames: 0 stalls, 0 warns, p99 36.7 ms, max 79.8 ms. **The pass bar is met
  on a build whose only delta from release is `CONFIG_P3A_FRAME_TRACE=y`.**
  Closed by Fab 2026-08-30 17:13.

## 6. Residuals and follow-ups

- **Fix 9** (landed 2026-08-30 evening, `6dae17cc`): `/upload` writes through
  a 64 KB aligned PSRAM stdio buffer; upload-phase producer anomalies 11 -> 2
  (RUN-20260830-07/08 upload A/B).
- **Upstream**: reported to Espressif 2026-08-31 as
  [esp-idf #19034](https://github.com/espressif/esp-idf/issues/19034)
  (no-yield CMD13 poll in `sdmmc_wait_for_idle()`, reproducer numbers,
  suggested patch, PR offered). Environment as reported: ESP-IDF v5.5.4,
  ESP32-P4 rev v1.0 on the Waveshare ESP32-P4-WIFI6-Touch-LCD-4B, SDMMC
  slot 0, 4-bit bus, `SDMMC_FREQ_HIGHSPEED` (40 MHz, no DDR), FATFS via
  `esp_vfs_fat_sdmmc_mount`, FreeRTOS tick 1000 Hz, TOPESEL 32 GB microSDHC
  UHS-I Class 10 (busy 1-45 ms after a single-block write). In stock v5.5.4
  the loop is in `components/sdmmc/sdmmc_common.c` (lines 431-459) and only
  starts calling `vTaskDelay(1)` after `yield_delay_us = 100 * 1000`.
  Espressif's patch was evaluated against fix 8 on 2026-09-02/03
  (`espressif-patch/README.md`); its v2 (back-off capped at one tick) tested
  OK and p3a keeps fix 8 until an IDF release carries it.
- **Unexplained pair** in RUN-20260829-10 (#3/#4: 257/234 ms with no SD
  activity; consumer vsync wait 143 ms while the UART reporter printed). Not
  seen again after fix 7/7b.
- The exact hardware reason a CMD13 storm slows both cores stays open; the
  fix does not depend on it.
- **Whose the decode overruns are, and which are avoidable** (four compact
  soaks, 2026-12-03 and 04, RUN-20261203-01 to RUN-20261204-02). A decode
  overrun is out of scope only when nothing faster exists, and Giphy and
  Klipy give a GIF in several sizes and as WebP. On the shipped defaults
  (GIF, the large file) about a quarter of their showings lost 5% or more
  of their time; the 200-pixel file of the same artwork lost none. WebP
  costs 3.2 times GIF's decode time a pixel. The firmware now takes the smaller
  file by what the listing says (bytes a frame for Giphy, bytes for Klipy:
  the `smooth_playback` setting, `docs/2.0/DECISIONS.md` D106). With it,
  RUN-20261204-03, the play time lost fell from 6.8% to 0.9% for Giphy and
  from 10.8% to 2.3% for Klipy's GIFs: `docs/2.0/PROGRESS.md`, session log,
  2026-12-04. The tooling: `host/jitter-lab/README.md`, "Whose the decode
  overruns are".
- Phase 4 leftover: a `cpu0_critical` provoke (H6) was never built; H6 is
  glass-only and Fab's eyes are the detector.

## 7. How to re-run

`README.md` §Diagnostic builds and §Lab tooling. Short form: `host/jitter-lab/build.ps1 [-Diag]
[-Flash]`, `soak.ps1 -Start -Run <id> -DeviceHost http://p3a-fab.local`,
`analyze.py <id>`, `compare_runs.py A B`. Tooling refuses any device whose
hostname is not `p3a-fab`.
