# 2.0 ideas list

Part of the [2.0 architecture review](README.md). A running list of what
2.0 should contain, kept here so the ideas and the proposed skeleton in
[target-architecture.md](target-architecture.md) stay next to each other.
Each entry says what the feature is, where it lands in the skeleton, and
what it depends on. New ideas are appended with the date they were added;
nothing here is scheduled or designed in detail yet.

## Founding changes (2026-11-06)

| # | Idea | Lands in | Notes |
|---|---|---|---|
| A | Single binary: web UI embedded, no LittleFS, no web UI OTA | `net` | See the web UI page. About 150 KB gzipped after shrinking the PWA icons. |
| B | Cache records grow from 64 to 192 bytes | `library`, `record_t` | See the storage page. Cheaper than today once the per-node hash allocations go. |
| C | Suppress repetitions (RAM-only, reset by reboot) | `player`, picker | Needs the `swap_shown` event and one pick function. |
| D | Filter aspect ratio | `player`, picker | Design in `docs/deferred/aspect-ratio-filter.md`; `width`/`height` in the record header. |

## Added 2026-11-17

### 1. Clock overlay (default off)

Draws the current time on top of whatever artwork is playing. Settings:
font style and size from a few predefined built-in choices, screen position
(top-left, top-center, top-right, and so on), text color, border color,
border opacity (alpha 1 to 255), border thickness (1 to 6 px).

**Lands in** `ui`, as one more overlay baked by the display producer beside
the FPS, processing, reaction and pin overlays (`main/display_renderer.c`
already does this per frame; in 2.0 the overlays live in `ui` and read the
screen model).

**Depends on.** Idea 3 for the fonts. SNTP sync for the time; the overlay
should hide, not show a wrong time, until the clock is trusted. The settings
schema (storage page, section 4) so the eight settings are one schema entry
each and the UI renders them without hand-written fields. Rotation: the
overlay must follow the configured screen rotation like the other overlays
do.

**Open questions.** 12 or 24 hour format and whether to show seconds (a
seconds digit forces a redraw every second even on a static artwork, which
the static-frame cache in `animation_player_render.c` currently avoids).
Whether the clock should also appear during channel messages and the info
screen.

### 2. Giphy and Klipy branding (default on)

When a Giphy or Klipy artwork is letterboxed and the band below it is at
least some minimum height, the matching logo is drawn in that band. Nothing
is drawn on artworks that fill the screen or whose band is too small. The two
logos ship as embedded image files.

**Lands in** `ui` as an overlay, with the letterbox geometry coming from the
player. The producer already knows `upscale_offset_y` and
`upscale_scaled_h` per buffer (`main/animation_player_priv.h`), so "band
height below the artwork" is `dst_h - offset_y - scaled_h` with no new
measurement. Source attribution comes from `record_t.source`, so no
path-string matching.

**Depends on.** `EMBED_FILES` for the two logos (the firmware page, item
24, already proposes replacing the hex arrays). The attribution rules of the
Giphy and Klipy partner terms decide the minimum logo size and clear space,
which in turn fix the minimum band height; check both before choosing
numbers. Rotation applies here too: "below" means below in the displayed
orientation.

**Open questions.** Whether the logo should also be drawn in a side
pillarbox when a tall artwork leaves no bottom band, or only ever at the
bottom as stated. Whether the Makapix and museum channels want a matching
discreet attribution; not asked for, noted only so the overlay is designed
with a source-to-badge table rather than two special cases.

### 3. Font refresh: VEXED pixel fonts

All on-screen text (not the web UI) moves from DejaVu Sans to one or more
pixel fonts from the VEXED collection at
`C:\Users\fab\Dropbox\PC\F\Estudo\Tecnologia\assets\pixel-fonts\vexed`
(62 families, each with TTF variants and PNG sheets). Pixel fonts are drawn
at native size or integer multiples only. The chosen fonts are embedded; no
download.

**Lands in** `ui`. This is the right moment because `main/ugfx_ui.c:36-46`
records that every `gdispOpenFont` call today silently falls back to
DejaVuSans32 through a glob-matching bug, and the whole UI was laid out
against that fallback. A font change therefore means re-verifying every
screen on the device anyway, so 2.0 should pick the fonts first and lay the
screens out once against them.

**Depends on.** A decision on the uGFX text path versus a small in-house
bitmap renderer. uGFX's font converter produces anti-aliased glyphs from
TTFs, which is the opposite of what a pixel font wants; the PNG sheets in
each VEXED family are the better source, and a glyph-sheet renderer with
integer scaling is a few hundred lines. If uGFX is kept only for text, this
is also the point to ask whether it is still worth its 54k lines of source.

**Open questions.** Which family or families, and at which base sizes, for
the three roles the UI has today (large status text, body text, small
labels). Whether the clock overlay (idea 1) shares the UI fonts or gets its
own set of two or three. License terms of the chosen families for embedding
in an Apache 2.0 firmware; the per-family `*-Info.md` files should state
this.

## Added 2026-11-18

### 4. A list of nearby networks on the setup page

**What it is.** The setup page asks the user to type the Wi-Fi name, as 1.x
did. A scan would let them pick it from a list, with signal strength, and
would remove the commonest setup error after a mistyped password: a
mistyped name.

**Where it lands.** `components/p3a_net`: a `GET /api/v2/wifi/scan`
answered as a job (a scan takes two to three seconds), and a list on
`static/setup/index.html` with the typed field kept as the fallback for
hidden networks.

**What it depends on.** The radio must be in access-point-plus-station mode
to scan while serving setup. That mode has not been tried through the
co-processor, including the units whose co-processor is stuck on firmware
2.7.0.

**Open questions.** Whether scanning disturbs the phones joined to the
setup network enough to matter (the radio leaves its channel briefly).
Whether to scan once when setup starts and cache the list, or on request.

## How to add an idea

Append a dated section with the same four parts: what it is, where it lands
in the skeleton, what it depends on, open questions. If an idea changes the
skeleton itself, update `target-architecture.md` in the same commit.

## Added 2026-11-23

### 5. On-screen text beyond Latin

**What it is.** The device's own screens draw ASCII and the Latin-1
accented letters; anything else appears as "?". Titles and artist names
from Makapix and the museums can be in any script. Fab raised it when
uGFX was dropped (D60) and has not decided whether it is wanted.

**Where it lands.** `tools/gen_font.py` (the `CODEPOINTS` list) and
`components/p3a_ui/fonts/`. The file format and the renderer need no
change: a font file holds any character up to U+FFFF, found by binary
search.

**What it depends on.** The font. Everyday Ample has Latin-1 and nothing
beyond it (checked in the TTF: 164 characters, none Cyrillic or Greek), so
every other script needs a second pixel font with those glyphs and a way to
fall back from one font to the other. Everyday Standard, of the same
series, has Cyrillic and the extra letters of Polish and Turkish and would
be the first candidate. Arabic and Hebrew also need right-to-left layout,
which the renderer does not do.

## Added 2026-11-25

### 6. Makapix channels without a registration

**What.** A device that is not registered with Makapix Club plays one
Makapix channel, "promoted", as in 1.x. The server lists the others to
anyone over HTTPS too: everything (`/api/v1/post/recent`), a tag
(`/api/v1/hashtags/{tag}/posts`), an artist (`/api/v1/post?owner_id=`, after
looking the artist up), what someone liked
(`/api/v1/user/u/{sqid}/reacted-posts`). An unregistered p3a could play all
of them.

**What it depends on.** A product decision: registration is how Makapix
knows its players, and "register to see more" may be wanted. Technically:
only the promoted feed accepts `fields`, so the other pages are 2 KB a
post (100 KB a page of 50); the anonymous lists hide posts with moderated
tags, where a registered player sees what its owner allowed; the
liked-posts list has no storage key (it is in the address).

## Added 2026-12-08

### 7. One TLS session for a run of downloads from the same host

**What.** Every download opens a new TLS session. Against Makapix's file
host (`vault.makapix.club`) a session costs the content task about 0.9 s of
CPU on core 0 without a pause: its certificate chain is Let's Encrypt's
ECDSA P-384 line (YE1, Root YE, ISRG Root X2), and the board's ECC unit
does P-192 and P-256 only, so the P-384 signatures are checked in
software. A channel's first fill is one session per artwork, back to back.
Measured on 2026-12-08 (ledger): windows of 0.9 s in which the content
task (priority 3) held core 0 alone, one after another. What runs below it
on that core waits: the idle task and the mDNS responder (priority 1), so
`p3a-<name>.local` answers late while a channel fills. The test console
waited too, until it moved up (same day).

**How.** Keep the connection open between downloads from one host
(`esp_http_client` keep-alive, which `http_fetch` closes after each
fetch), or resume the session (TLS 1.3 tickets: `CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS`,
off now, and `esp_tls`'s client session kept between fetches). Either
skips the certificate check on all but the first download of a run.

**What it depends on.** A change to `http_fetch` and possibly to the build
configuration, and a soak after (the jitter work measured the network
path as it is). Not a correctness problem: equal-priority tasks share the
core, and nothing above priority 3 is touched.

**Measured on 2026-12-14, and a proposal.** One small GET per host, a new
session each time, five times on the dev unit (test build, nothing else
fetching; `!fetch get`) and three from the workstation on the same LAN:

| Host | Chain | Dev unit | Workstation | The device's own share |
|---|---|---|---|---|
| `vault.makapix.club` | Let's Encrypt, P-384 | 1.86 s | 0.35 s | 1.5 s |
| `makapix.club` (the listings) | Let's Encrypt, P-384 | 1.95 s | 0.36 s | 1.6 s |
| `search.artsmia.org` | Let's Encrypt, P-384 | 1.64 s | 0.09 s | 1.55 s |
| `api.klipy.com` | Google, P-256 under a P-384 root | 0.82 s | 0.12 s | 0.7 s |
| `openaccess-api.clevelandart.org` | Google, P-256 under a P-384 root | 0.80 s | 0.09 s | 0.7 s |
| `api.harvardartmuseums.org` | Let's Encrypt, RSA | 0.52 s | 0.08 s | 0.45 s |
| `api.giphy.com` | GlobalSign, RSA | 0.47 s | 0.06 s | 0.4 s |

So a session costs the device from 0.4 s to 1.6 s by the host's chain,
and a P-384 chain costs it a second more than an RSA one. What that adds
up to, on a card new to "Work mix" (seven channels, the same day's log):
Makapix's "all" channel listed in 21 pages over 84 s, of which some 32 s
were sessions; Mia in 21 pages over 57 s, some 32 s of them sessions; and
every Makapix artwork after that costs 1.9 s before its first byte.

Proposed, in this order, each a step that can be soaked by itself:

1. **Keep the connection between requests to one host** in `http_fetch`:
   one kept `esp_http_client` handle, reused when the next fetch is to the
   same host and port, closed when it is to another, after an idle time
   (some 20 s), on any error, and when the network goes down. A request
   that fails on a kept connection is made once more on a new one, not
   counted among its attempts (the server may have closed it meanwhile).
   The TLS gate stays as it is: the kept session is the one session. No
   change to the build configuration. This covers the listings (pages of
   one channel come back to back) and a channel's downloads.
2. **Only if step 1 leaves much on the table** (the content task goes from
   host to host: a listing of one, a download from another): TLS 1.3
   session tickets (`CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS`), a ticket kept
   per host for the few hosts in use. That is a configuration change, and
   `tools/compare_sdkconfig.py` gets a listed difference.

**Decided 2026-12-14 (D115): step 1 is built**, as above with one change: a POST uses a kept connection only within 5 s and is never sent twice. Device-tested, not yet soaked (ledger). Step 2 only if step 1 leaves much.

What step 1 must be tested on: a host test of the rule (same host or not,
idle too long, after an error: pure, `fetch_keep.c`), the fetch device
tests against the LAN mirror with a server that closes kept connections,
and the jitter pass bar (3 hours), since the network path is the one the
jitter work measured. Its risks: a kept session holds some 40 KB of
internal memory between fetches (to be measured, and dropped at once when
`p3a_mem_level()` is not ok), and a half-dead kept connection costs one
read timeout before the retry.

## Added 2026-12-14

### 8. A new playset shows more than its first three artworks sooner

**Status.** Done 2026-12-18 with option B, Fab's choice (D124): the first artwork, then every new channel listed short, then 3 artworks per channel, then the full listings.

**What.** On a card new to a playset, the first artwork is on the panel
after 10 s (D99). Then the content task lists every channel in full before
it downloads again, because downloads go first only while fewer than three
artworks are playable (`SCHED_START_FLOOR`). With "Work mix" (seven
channels) that was 219 s in which the device had three artworks, all from
the first channel, and showed them in turn; the downloads started at
230 s. Measured on 2026-12-14 (ledger). With sixty channels it would be
far longer.

**How.** One of: a download between two listings while the playset has
few artworks (a floor that grows, say three per channel listed so far);
or the short listing (`SCHED_QUICK_RECORDS`) for every channel first, then
downloads, then the full listings. Both are rules in `sched_refresh.h`
(pure) and a line in the content task's loop.

**What it depends on.** Nothing new. Idea 7 shortens the same wait from
the other side.

**Open questions.** Whether three artworks for a few minutes on a brand
new playset matters enough: it happens once per playset per card.
