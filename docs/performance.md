# Performance boundaries

The desktop and Android applications share these safeguards. Keep changes to
playback timing covered by real decoded-audio tests, not only mocked states.

## Audio

Each decoder has a dedicated DSP/output thread. Decoder callbacks enqueue audio
directly without waiting for the GUI. Gains, device routing and volume cross the
thread boundary as value snapshots. Reset generations reject queued buffers and
late results after pause, seek or a source change. Queued input and processed
output are bounded to 250 ms; an output failure disables the equalizer through a
queued GUI notification. The original muted output retains the decoder clock.
FFT runs in the worker, at most once per 33 ms, and obsolete analysis work is
skipped. Wave envelope analysis remains lightweight and visibility controlled.

The equalizer still obeys the existing license restrictions. Neither this work
nor the tests enable processing for a track that did not previously permit it.

## Progress

`ProgressStore` owns serialized file writes and a loaded JSON checkpoint. It
reads the existing checkpoint once per path, preserves independent wave slots,
and skips unchanged records. Playback checkpoints are requested every 15 seconds
and on pause, seek, session snapshots and application suspension. This allows up
to 15 seconds of progress loss after an abrupt process kill; normal shutdown and
account-clearing boundaries flush pending writes. Queue snapshots remain separate
from these small, frequent checkpoints.

## Collections and account state

Unmodified collections retain the existing native track model. Filtered and
sorted views use `CollectionModel`, with a 120 ms debounce, immutable worker
snapshots, prepared comparison keys and generation checks. Stable row slots
preserve delegates instead of resetting the entire view. Contiguous changed rows
are published in one range, avoiding thousands of GUI signals on a reverse sort.
Selection and playback
use the same published rows as the filtered view. Missing sort keys remain last,
and ties retain source order, including duplicate tracks.

Pagination retains a deduplication index and appends native rows. Incoming pages
apply presentation state only to their added suffix. Cached collections index
track positions for updates to particular likes/counts; a completed likes sync
also resolves previously unknown dislikes. Full collection snapshots and QML
selection arrays still have costs proportional to the loaded collection size.

System media and Discord use a playback-only snapshot, so hiding preview tracks
does not refilter large collections on every playback tick. Disabled Discord
presence does not subscribe to expensive full catalog snapshots.

## Artwork, waveform and comments

Artwork selects 100/300/500-pixel CDN variants from physical display size and
limits Image decoding to the displayed size. The desktop GPU path uses bounded,
asynchronous double-buffered Images, keeping the previous cover until a new one
is ready. The software renderer retains Canvas clipping because effect masks
are unavailable there. Artwork already has a disk cache; it is not duplicated.

Android notification artwork cancels obsolete requests, limits encoded input to
2 MiB and image dimensions to 4 megapixels, and decodes/scales/encodes/writes in a
worker. Generations reject late results. Waveform color changes reuse cached
levels and both geometry masks; smoothing weights are prepared once per mask.

Opening the Android player loads the initial comment page rather than silently
fetching up to 5,000 comments. Further pages remain accessible in the comments
panel. Explicit timed-comment mode retains its existing bounded timeline loading.

HLS demand reads can join an in-flight atomic segment download. Waiters share the
completed cache entry instead of aborting useful background bytes. A demand waiter
protects that download from background-policy cancellation; explicit source
interruption still releases all associated decoder reads. Atomic segment delivery
and retries remain necessary for truncated-HLS recovery.

## Verification

Build with `cmake --build --preset debug`. Run CTest in isolated settings, cache
and Secret Service directories, with a silent audio sink and
`SCRIP_HLS_TEST_PLAYLIST` pointing at a generated fMP4 fixture. The optimization
suite covers 10,000 rows, obsolete results, stable sorting, checkpoint preservation,
artwork cancellation and DSP progress while the GUI does not dispatch events.
Stream-cache tests cover two demand readers joining one partial background GET;
track-details tests verify that recoloring reuses geometry.

Use `SCRIP_PERF=1` only for diagnostic runs. Compare identical scenarios in release
builds: typing and paging a large collection during equalizer playback, repeated
seek/pause/source transitions, rapid cover changes, and Android playback with the
screen off. Functional tests do not establish battery savings or an FPS increase
on physical phones or native Windows drivers.

### Local graphics verification caveat

The Android 35 x86_64 emulator's SwiftShader renderer shows horizontal artifacts
in rounded rectangles. The same artifacts were reproduced with the unchanged
published Sange 2.0.0 APK on the same clean AVD, including after switching from
`swiftshader_indirect` to `swiftshader`. They are not evidence of a regression in
this change. The desktop RHI/OpenGL artwork path and rounded mask were separately
exercised with `QT_QUICK_BACKEND=rhi`; offscreen tests without that override select
the software scene graph. Physical Android GPU/battery measurements remain needed.

OAuth diagnostics also have a strict boundary: only recognized standard error
codes can carry bounded service descriptions. Responses with credential fields,
known session/client secrets, or inline authorization markers suppress the
description. Unknown error codes never become diagnostic text. The separate
service-details field still preserves ordinary untranslated service errors.
