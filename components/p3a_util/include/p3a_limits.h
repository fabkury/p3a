// SPDX-License-Identifier: Apache-2.0
// Constants nobody changes: not the user (those are settings), not the build
// (that is Kconfig). One place, so that the firmware and its documentation
// cannot disagree. Add a limit here when two components need the same number.
#pragma once

// The largest artwork file the player loads and a source downloads. Files
// are read whole into PSRAM (32 MB on this board, shared with everything).
#define P3A_MAX_ARTWORK_BYTES (16 * 1024 * 1024)

// Which file of a GIF Giphy and Klipy are asked for, with "smooth playback"
// on (D106). The player never skips a frame: a file whose frames take longer
// to decode than they are meant to stay plays in slow motion. Decoding costs
// by the pixel, so a frame of this many pixels or fewer plays on time
// whatever it is. Above, most files still do, and the ones that do not are
// told from the listing: by the bytes of a frame at Giphy (which gives the
// frame count), by the bytes of the file at Klipy (which does not). Measured
// on the board, soaks of 2026-12-03 and 04 (docs/2.0/PROGRESS.md): change
// them only with a soak.
#define P3A_SMOOTH_PIXELS            (130 * 1000)
#define P3A_SMOOTH_GIPHY_FRAME_BYTES (60 * 1000)
#define P3A_SMOOTH_KLIPY_BYTES       (500 * 1000)
