# 2.0 testing

Part of the [2.0 work stream](README.md). 1.x was tested by hand. 2.0 is
tested by machines wherever a machine can do it, and by the agent on the dev
unit wherever that works; Fab's hands and eyes are kept for what nothing else
can check.

This page is the strategy and the conventions. The tooling it describes is
built in Phase 0 of [PLAN.md](PLAN.md); until a tool exists, its section
here is the specification for it.

## Tiers

| Tier | What | Runs on | Run by | When |
|---|---|---|---|---|
| T1 | Host unit tests | Workstation and CI | Agent, CI | Every change to logic |
| T2 | Build checks and lints | CI, and locally before a push | Agent, CI | Every push |
| T3 | Device tests | The dev unit | Agent | The smoke set and the changed area at every checkpoint; all of them at the end of every milestone |
| T4 | Web UI tests | Node, and a browser against the dev unit | Agent | Phase 5, and after any web UI change |
| T5 | Soaks | The dev unit, for hours | Agent | Phase 6, and after changes to the display pipeline, memory or SD I/O |
| T6 | Manual checks | The dev unit, a phone, a second board | Fab | Batched (D10) |

"Verified" always names its tier. A change is reported as, for example,
"host tests pass, device tests pass, awaiting manual check M1.2-a", never as
plainly done.

## A registered dev unit

The dev unit's Makapix Club registration is made by its owner typing a code
at makapix.club, and the factory-reset tests erase it with everything else.
`python host/p3a-lab/lab.py nvs save` keeps the unit's NVS partition in the
lab's private folder; the device tests' teardown writes it back when it
finds the unit unregistered. Take it again after the unit is registered
anew or moved to another Wi-Fi network. The live Makapix tests need the
registration at the moment they run: run `tests/device/test_makapix.py` by
itself for them (in a whole suite an earlier file has reset the unit, and
they skip).

## The dev unit's playsets and settings

The device tests delete saved playsets and change settings, and the whole
suite formats the card. The session saves the saved playsets, the active one
and the settings at its start (`lab.state_save()`, into
`%USERPROFILE%\.p3a-lab\snapshots\suite-<time>\`) and puts them back at
its end. Around anything else that erases them (a flasher test, a soak by
hand), use `python host/p3a-lab/lab.py state save <name>` and
`state restore <name>`. Never put them back by hand: read with Python's
default encoding, a name in any script gains a layer of mojibake each
round (D125). Pin lists are not put back; their pins go with the card.

## The dev unit's API keys

The Giphy, Klipy and museum tests clear the keys they use (a device
without a key is one of the things they test), and the factory-reset
tests erase all four. The device tests' teardown sets them again from
`api_keys` in the lab's secrets file, over HTTP so that no key is written
into the UART log. A session that ends with the unit off the network
leaves them as the last test did.

## What runs when

Decided 2026-11-19 (D42), after the suite had grown to 18 minutes and every
checkpoint ran all of it and waited.

| When | What runs | Waited for? |
|---|---|---|
| Every checkpoint | The tree checks, the host tests, the test build, and on the dev unit the smoke set plus the test files of the area that changed, slow tests included | Yes |
| A checkpoint whose change is cross-cutting (`p3a_util`, the boot sequence, the lab, a dependency) | The above, and every device test not marked `slow` | Yes |
| The end of every milestone | Everything: all device tests, the release, test and trace builds with the build checks | Yes |
| Every push | CI: host tests under the sanitizers, both builds, the tree checks | No. The result is read before the next commit, and a failure is fixed first |

- The trace build is also made at any checkpoint that touches
  `display_renderer`.
- The device is one unit: while a long run has it, the next step's reading
  and writing go on, and nothing is flashed.
- A regression in an area a change did not touch is therefore found at the
  end of the milestone, not in the same hour. That is the price, and it is
  why a cross-cutting change runs more.

### How deep a test goes

Deep tests (every case that can be thought of, compared with an independent
reference where one exists) are kept for where a bug is likely and costly:

- bytes from a file or the network that nothing has checked yet (decoders,
  parsers);
- what is on the panel;
- boot, and anything that recovers from a failure;
- anything that writes to the SD card or to NVS.

Everything else gets one or two tests that it works and one or two that it
fails properly. No validation matrix for every field of every endpoint, no
parameter sweep without a reason. Logic that can be a host test is a host
test, which runs in seconds.

### T1 Host unit tests

What belongs here: everything that is logic and not hardware. The record
and index codecs, the framed container, the slot table and bitmap, the blob
reference counts, SWRR and the pick function, the repetition ring, the
aspect predicate, the settings schema and its validation, playset JSON and
packing, the refresh state machine, the loader pipeline against fakes, the
route matcher, the response envelope, the error mapping, each source's
listing parser fed with recorded responses.

- Location: `tests/host/`, one test file per unit, fixtures in
  `tests/host/fixtures/`.
- Tooling: Unity, CMake, CTest. A FreeRTOS stub covers what the logic layers
  touch; it grows only when a test needs it.
- Compilers: MinGW gcc on the workstation, gcc on CI. CI also runs the suite
  under AddressSanitizer and UndefinedBehaviorSanitizer; run it in WSL
  locally when chasing a memory bug.
- Rule: logic gets its host test before it first runs on the device. A bug
  found on the device in host-testable code gets a host test that fails
  first.
- Recorded responses contain no API keys; strip them when recording. They
  live in `tests/assets/sources/`, recorded with the requests the device
  makes. `make_expected.py` there reads them a second time in Python, and
  the host tests compare the C parsers against that reading; run it when
  a response is recorded again.

### T2 Build checks and lints

- The firmware builds in both configurations (release and test).
- The image is at most 90 percent of its app slot.
- The layer rule: each component's `REQUIRES` is checked against the layer
  table.
- Forbidden in project code: `__attribute__((weak))`, `WHOLE_ARCHIVE`,
  includes from `main/`, anything from `legacy/`.
- The project's Python (`host/`, `tools/`, `tests/`, `scripts/`) names an
  encoding wherever it reads, writes or pipes text (D125).
- The generated `sdkconfig` shows `CONFIG_ESP32P4_REV_MIN_FULL=1`.
- The release configuration agrees with the one 1.x shipped wherever both
  define a setting (`tools/compare_sdkconfig.py`), apart from a listed set
  of explained differences.
- A release build contains no test-hook symbols.
- A change to dependencies configures from scratch in the CI container
  (the command is in `AGENTS.md`). The workstation's caches hide failures
  that a clean machine shows.

### T3 Device tests

pytest drives the dev unit: it flashes a test build, provisions it, calls
the HTTP API and the test hooks, and asserts on responses, screenshots and
the serial log.

- Location: `tests/device/`. Lab tooling: `host/p3a-lab/`.
- Every test captures the serial log. A panic, an assert, a watchdog report
  or a boot loop fails the test whatever else it asserted.
- The fixtures refuse to talk to any device that is not the dev unit
  (checked by MAC address), because another p3a lives on the same LAN.
- Tests that reach the internet (Giphy, Klipy, museums, Makapix, GitHub) are
  marked `live` and can be deselected. A `live` failure is checked against
  the service before it is blamed on the firmware.
- Giphy and Klipy are tested with the test rig's own keys from the secrets
  file, sent over the UART. Their allowances are small (a Giphy beta key
  has 100 requests an hour; Klipy's answers state a limit of 100 without
  its period), so those tests keep 32 items per channel
  and stop a channel after a few downloads. A channel a test activates
  gets an offset of its own per run: one the device has seen keeps its
  index on the card and is not listed again for hours.
- Tests leave the unit as they found it, or say what they changed.
- A test that takes 20 seconds or more is marked `slow`. Most of them wait
  on a timer the firmware really uses (two minutes for an absent network)
  or restart the unit several times. The timers are not shortened for
  tests: a test on a shortened timer checks something that does not ship.
- A picture on the panel is compared by checksum
  (`/api/v2/test/screenshot?crc=1`); it is downloaded only on a mismatch,
  to show what differs.
- Screenshot tests compare against reference images in
  `tests/device/references/` with a small tolerance. A reference is added or
  replaced only after the agent has looked at the image, and replaced
  references are listed in the checkpoint's ledger line.

### T4 Web UI tests

- `node --test` for the shared JavaScript (`api.js`, the museum browse
  adapters, the settings renderer), with no npm dependencies.
- Page checks in a real browser against the dev unit: each page loads with
  no console errors, each control does what it says.

### T5 Soaks

- The jitter pass bar, unchanged from `docs/jitter/README.md`: on a build
  whose only difference from release is the frame trace, no in-scope
  presented-frame lateness of 100 ms or more over 3 hours under the work
  mix. The `host/jitter-lab` tools are kept for this and adapted to
  `/api/v2`.
- The memory soak: a full refresh cycle across many channels with downloads
  running, watching the DMA-pool watermark. No assert, no SD livelock.
- A multi-day run before release.

### T6 Manual checks

Things only a person can do: how the panel really looks, real fingers on
the glass, pulling power, swapping the card, the captive portal from a
phone, USB mass storage from a computer, the registration code on the
Makapix site, a real update from GitHub, the web flasher on a second board.

Each check is one line on the manual checklist in
[PROGRESS.md](PROGRESS.md), written so that Fab can do it cold: what to do,
what should happen. It carries the id of the milestone that created it. A
failed check reopens that milestone.

## The dev unit rig

### Builds

| Configuration | sdkconfig | Use |
|---|---|---|
| Release | `sdkconfig.defaults` | What ships. No test or trace code |
| Test | release plus `sdkconfig.test.defaults` | Device tests. Adds `CONFIG_P3A_TEST_HOOKS` |
| Trace | release plus `sdkconfig.trace.defaults` | The jitter pass bar |
| Diag | release plus `sdkconfig.diag.defaults` | Investigating a regression |

Overlay builds go to their own build directories with their own generated
`sdkconfig`, as in the jitter work. The dev unit normally runs the
test build.

### Test hooks

Present only when `CONFIG_P3A_TEST_HOOKS` is set. Added as milestones need
them.

| Hook | Transport | Purpose | From |
|---|---|---|---|
| Console: `version`, `reboot` | UART | Identify the unit and its firmware; restart it | M0.4 |
| Console: `task`, `errname`, `job`, `jobinfo`, `event`, `mem` | UART | Exercise the util layer: task policy, error names, job runners, event fan-out and overflow, memory pressure (including taking and returning DMA-pool memory) | M1.1 |
| Console: `storage` | UART | Report the root, health, repair counters and free space; atomic write and replace; container round trip and damage; shard paths; parent-folder creation; trip the health latch | M1.3 |
| Console: `settings`, `recovery` | UART | Read every setting (secrets masked); change settings from JSON or one at a time; report how the store loaded and the change events seen; plant an arbitrary stored blob; factory reset; read the recovery counters and report an outcome as boot code would | M1.4 |
| Console: `net`, `clock` | UART | Network status with event counts; store or forget Wi-Fi credentials; force a disconnection; resolve a name; read the clock | M1.5 |
| Console: `net setup`, `net selfdns`, `net selfhttp` | UART | The setup access point as configured; a DNS question and an HTTP GET sent to the device's own servers over loopback, as a phone on the setup network would send them | M1.5 |
| HTTP: `/api/v2/test/screenshot`, `/log`, `/clock` | HTTP | The panel as a BMP at full or reduced size; the last 256 log lines, pageable; read and set the clock | M1.5 |
| HTTP: `/api/v2/debug/frames` | HTTP | Not a test hook: the frame trace's read-out, in builds that trace (`trace`, `trace-test`). Every presented frame with how late it was and what it cost, and marks for loads, swaps and requests. `tests/device/test_timing.py` reads it | M2.1 |
| HTTP: `/api/v2/test/play` | HTTP | A file in (or a path on the card); the player plays it, and the answer says how the request ended, what is on the panel, and the player's last reports. Also stop and blanking. Pictures are compared with a frame built on the workstation, by checksum | M2.1 |
| HTTP: `/api/v2/test/decode` | HTTP | Send an image file; get back its size, frame count, and per frame a CRC, the delay and the decode time, or one frame's pixels. Used with the corpus in `tests/assets/decoders/` and Pillow as the reference | M2.1 |
| Console: `crash` | UART | Calls `abort()`, to test the crash path: panic handler, core dump to flash, restart. A test that uses it carries the `expects_crash` marker | M1.5 |
| Provisioning | UART | `lab.py provision`: the device name through `settings set`, the Wi-Fi credentials through `net join`, a restart, then waits until the unit is online. API keys go the same way (`settings set`) when the sources that need them arrive | M1.5 (name and Wi-Fi); M4 (keys) |
| Console: `lcd`, `button` | UART | Paint and present test patterns, read pixels and a CRC back, save a downscaled screenshot (`lab.py shot`), set the backlight, count BOOT presses, read the touch controller (`touch`), inspect the card and round-trip a scratch file (`sd`), report the co-processor's versions and the image carried for it (`c6`) | M1.2 |
| Screenshot | HTTP | The front buffer as an image. This is how the agent sees the screen | M1.5 |
| Clock | HTTP | Set the wall clock, for eviction, the clock overlay and certificate logic | M1.5 |
| File put and play by path | HTTP | Put a test asset on the card and play it without a playset | M2.1 |
| Touch injection | HTTP | Synthetic taps, swipes, rotations, long presses | M3.4 |
| Fault injection | HTTP | Trip the SD health latch, simulate low DMA memory, fail a fetch | When a test needs one |
| Frame trace | HTTP | The existing `/api/debug/frames` family | M2.1 |

### Provisioning

A freshly erased unit has no Wi-Fi credentials, and the captive portal
needs a person. The lab instead sends the credentials from
`%USERPROFILE%\.p3a-lab\secrets.json` to the test console over UART (D20).
It also sets the device name to `fab`, so the unit answers at
`p3a-fab.local` and not at `p3a.local`, which is another device on this LAN.
The lab reads the unit's IP address from the serial log and prefers it to
mDNS.

The secrets file is never read into a log, a test report or a commit. The
captive portal itself is a manual check.

### Serial port

The UART resets the board when opened by .NET `SerialPort` or plain
`idf.py monitor`. The lab opens it the way
`host/jitter-lab/serial_logger.py` does, which does not. Flashing needs the
port free, so the lab stops its own capture first. The USB cable is fragile:
a reset with a lost ROM banner and an "Access is denied" from the logger is
the cable, not the firmware.

### Returning to 1.x

The unit's 1.2.4 state is saved as a full flash image (see the ledger). To
put it back, write that image at offset 0 with esptool. This is for
emergencies; normal 1.x work does not need the unit to keep its old state.

## What stays manual, and why

| Area | Why a machine cannot do it |
|---|---|
| Panel appearance: colour, backlight, smoothness as seen | The screenshot hook reads the frame buffer, not the glass |
| Real touch | Injection bypasses the controller and the finger |
| Power cuts | Nothing on the rig can cut power |
| Card swaps, bad cards, small cards | Physical |
| Captive portal on a phone | Needs a second radio and a person |
| USB mass storage | Needs the second USB port cabled to a computer |
| Makapix registration and site-side actions | Needs Fab's account |
| A real GitHub release update | Fab cuts releases |
| The web flasher on a fresh board | Needs a second board |
