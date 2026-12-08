# BLAZE Archive Tester

Test harness for **archive_manager** (`modules/archive_manager`) and for RTSP streaming load. The app exercises the
archive_manager read path; the tests cover its read path and its write (recording) path.

> `modules/archive_manager/` (and `modules/blaze_logger/`) is the module under test, copied from another
> project. The tester only calls its public API.
> - **Bugs are fixed in the module itself, never worked around in the tester.** The tester reports what the module
>   gets wrong (status, stats, failing tests), so that bugs stay visible.
> - Module fixes are kept in their own commits (`fix(archive_manager): ...`), each with a test in
>   `tests/test_archive_module.cpp`, so they can be sent upstream.
>
> To update it, copy the upstream folder over `modules/archive_manager/` as is:
> - All `*.cc` files are picked up automatically, using the same globs as its `CMakeLists.txt`.
> - If upstream added or removed files, run `build\update_vs_filters.ps1` so they show in their folders in
>   Solution Explorer. They build either way.
> - The extra `#define ARCHIVE_MANAGER_API` line is no longer needed. `build/Common.props` defines `ARCHIVE_MANAGER_EXPORTS`.
> - Missing upstream headers are stood in by `build/compat/`. See the README there.

## Layout

| Path | What |
|---|---|
| `core/` | `BlazeArchiveTester.Core` static lib, no UI. Wraps archive_manager / FFmpeg / RTSP client into testable pieces. Also compiles the archive_manager sources. |
| `app/` | Dear ImGui (Win32 + D3D11) application → `x64/<Config>/BlazeArchiveTester.exe` |
| `tests/` | GoogleTest suite → `x64/<Config>/BlazeArchiveTester.Tests.exe` |
| `modules/` | Modules under test, copied from upstream: `archive_manager`, `blaze_logger`. Fixes are in `fix(archive_manager): ...` commits. |
| `RTSP/` | RTSP client library (`lib/<Config>/RTSPClient[d].lib`) |
| `third_party/` | Dear ImGui v1.91.5-docking, GoogleTest v1.15.2 (only the files we build) |
| `build/Common.props` | Shared include paths, output dirs, link libs |

## Build

Open `BlazeArchiveTester.sln` in Visual Studio 2022 (x64, Debug or Release) and build the solution, or run:

```
MSBuild BlazeArchiveTester.sln -p:Configuration=Release -p:Platform=x64 -m
```

The executables are written to `x64\<Config>\`, next to the FFmpeg / OpenSSL DLLs that are already there.

## Using the tester

Panels can be docked anywhere. **View > Reset layout** restores the default layout.

- **Archive File**: opens one `.dat` file and lists every packet in a virtualized table. Shift-click or Shift-arrows selects a range, and Ctrl+C copies it as TSV. You can also export the table to TSV.
- **Frame Preview**: decodes the selected frame from its GOP. A **HW / SW** selector picks the pipeline:
  - **HW (GPU only)**: D3D11VA decoding on the app's D3D11 device. The decoder surface is copied on the GPU and converted from NV12/P010 to RGB by a pixel shader, so it never goes through CPU memory. If the codec or GPU has no D3D11VA support, the frame is decoded with SW and a warning says so.
  - **SW (CPU)**: FFmpeg software decoding and CPU color conversion.

  Both pipelines pick BT.601 or BT.709 and limited or full range from the stream. The tabs show:
  - **Details**: the record's fields.
  - **Payload text**: metadata as text. The **정렬** button re-indents XML/JSON with tabs.
  - **Hex**: a hex viewer with Offset | Hex | ASCII columns that shows the whole payload. You can:
    - select with the mouse or keyboard
    - search by hex bytes or text, with every match highlighted
    - go to an offset
    - copy as hex, ASCII or a C array
    - read u8/u16/u32 values at the cursor

    **별도 창으로** opens the hex viewer in its own dockable window.
- **Timeline and playback** (under the Frame Preview picture, for the Archive Reader channel):
  - **Timeline 갱신** (Archive Reader > ArchiveManager API) finds the oldest and newest recording file of the channel on all drives. The timeline spans that range.
  - Click the timeline to show the frame at that time, or the nearest recording when there is none. Dragging shows the local time and epoch, and scrubs live: the I-frame under the mouse is shown while dragging, and the exact frame on release.
  - **▶ Play** reads forward with `GetNextData`, one call at a time, and decodes every frame once.
  - **◀ Reverse** reads with `GetPrevData`, which returns a whole GOP. The GOP is decoded in one pass and shown newest first.
  - **|< -1 / +1 >|** step one frame. **- / +** change the speed (1/8x to 16x). When decoding cannot keep up, the actual speed is shown.
  - **Meta boxes** draws ONVIF bounding boxes from the metadata stream.
  - **Playback stats** shows call and decode timings, and the **archive_manager findings** of the session.
    - Findings are results that break the read API contract: a frame repeated or going back, `GetPrevData` data that is
      not older or `null` while older recordings exist, `Seek(Prev)` failing inside the recorded range, or a GOP without
      its I-frame. Playback stops with `stopped: ... (archive_manager)`. Nothing is worked around.
    - The player reads the way the API is designed: `Seek(Prev)` → `GetStreamGop(Target)` → `GetNextData` forward, and
      `GetStreamGop(Target)` → `GetPrevData` backward.
    - `Seek(Prev)` positions at the frame at or before the time, so `GetNextData` right after it starts there (usually a
      P-frame). The frames from its I-frame come from `GetStreamGop(Target)`, and `GetNextData` continues after them.

  - **Shared position with Archive Reader**: the timeline and the ArchiveManager API point at the same time.
    - When the timeline moves (click, drag, step, playback), the **Time** field follows it, unless you are typing in it.
    - When a record from an API result is shown (Seek+Read, GetNextData, table row, ...), the timeline marker moves to it,
      and **▶ / ◀ / step** continue from there.

  The player uses its own `ReaderObject`s, so it never moves the reader used by the panel. With HW decode, D3D11VA decodes each frame, which is copied to compact NV12 (P010 for 10-bit) and converted on the GPU when shown.
- **File Analysis**: checks the loaded file for errors and warnings, such as:
  - timestamps going backwards
  - duplicate timestamps
  - gaps larger than the threshold
  - a first frame that is not an I-frame
  - zero-sized packets
  - codec or resolution changes

  It also shows GOP statistics. Click an issue to jump to that record.
- **Archive Reader**: calls the read API through `ArchiveManager::getInstance()`, the same entry point the server uses. The available calls are:
  - Seek Next / Seek Prev
  - Seek+Read N frames, with checks on the result
  - GetNextData / GetPrevData
  - GetStreamGop / GetStreamChunk
  - GetRecordTime / GetArchiveSize

  **Profile** is Primary, Secondary or Tertiary. There is no Auto: the caller above archive_manager chooses the
  profile and always passes a recording profile, and the tester does the same.

  Under **Low level** there are calls with no `ArchiveManager` equivalent: `FileSearcher::GetNearestFileNames`, and opening one `.dat` file with `ReaderObject`. Every call is kept in a history list with its result, records, files and time ranges.

  The tester only calls `AddDevice`, `SetSavePath` and the read API. It never creates a recording session, so it never writes to or deletes from the archive.
- **RTSP Load Test**: opens N sessions from a URL template or from a CSV host list (`ip,port` per line).
  - **Stream**: transport UDP / TCP (interleaved) / multicast. **Live**, or **Playback** (ONVIF replay: `Require: onvif-replay`, `Range: clock=<start>-[<end>]`, scale).
  - **Load**: ramp-up in connects per second, a limit on connections in progress, and optional **reconnect** of failed or dropped sessions after a delay.
  - **Per session**: state, codec and size, fps / average fps / Mbps, key-frame interval and GOP length, RTP loss / reorder / duplicates (from RTP sequence numbers, per track), media timestamp gaps and backward jumps, jitter, idle time, connect and first-frame time, connects / drops and recovery time.
    - Frames are pictures. The RTSP library calls back once per H.264 / H.265 NAL unit (parameter sets, SEI, every
      slice), so the callbacks are joined into pictures by timestamp and first slice (`PictureSplitter`).
    - fps and Mbps use the stream's media timestamps over whole GOPs (key frame to key frame, at least 4 s, updated at
      every key frame). Arrival jitter, from the network or from the receive threads of many sessions, does not move
      them, and the large key frames do not make Mbps swing. Pictures the server leaves out still lower fps. Delivery
      problems show in jitter and idle time. Before the first window, and for GOPs over 10 s, a sliding window of up to
      4 s is used.
  - **Aggregate**: total fps, Mbps and playing sessions over the last 10 minutes.
  - **Live preview**: selecting a session row shows its live picture in the Frame Preview.
    - Each picture is decoded once, in order, on its own thread (`LivePlayer`: `StreamDecoder`, HW on a D3D11
      device of its own).
    - It is shown on a clock driven by the media timestamps, 100 ms behind the newest picture, so jitter does not
      show as stutter. After a stall the clock waits instead of rushing through the late pictures, and the latency
      built up is caught up at 1.05x.
    - Showing another record, or using the timeline, ends it.
  - **Export CSV** writes the per-session results, also after Stop.

  The RTSP library in `RTSP/` is used as is. The tester code is layered so that new RTSP tests can reuse it:
  - `tester/rtsp_probe.h`: pure measurement (RTP header and sequence tracking, key frames, pictures, frame statistics, pacing).
  - `tester/rtsp_session.h`: one session (connect / measure / close), usable on its own.
  - `tester/rtsp_load_test.h`: runs many sessions.
  - `tester/live_feed.h`, `tester/live_player.h`: whole pictures of one session, and their decoder thread.

  The data tests `RtspLive.*` connect to `RTSP_TEST_URL` (optional `RTSP_TEST_TRANSPORT=0/1/2`):
  - receiving video
  - decoding every picture of the live feed
  - fps that does not move for 20 s
- **Log**: shows BlazeLogger output (archive_manager and the tester), with level and text filters.

The app icon is generated by `python app/res/make_icon.py [slices|ring|solid]` (Pillow) into `app/res/app.ico`. The default is `slices`.

Settings are saved to `settings.ini` next to the exe, and the window layout to `imgui.ini`.

### RTSP credentials

Passwords are never stored in `settings.ini` or in the source. Put `{user}:{password}@` in the URL template and set the
password in an environment variable before starting the tester. The default variable is `RTSP_TESTER_PASSWORD`, and you can change its name in the panel.

```
setx RTSP_TESTER_PASSWORD "<password>"
```

If the variable is not set, the credentials part is removed from the URL.

## Tests

```
x64\Release\BlazeArchiveTester.Tests.exe
```

Unit tests need no data. The archive regression tests are skipped unless these environment variables are set:

| Variable | Example |
|---|---|
| `ARCHIVE_TEST_FILE` | `D:\...\20261123001004700_primary.dat` |
| `ARCHIVE_TEST_BASE` | `/Hanwha Vision/BLAZE server/Archive/<id>/<id>` |
| `ARCHIVE_TEST_DRIVES` | `D:,E:` |
| `ARCHIVE_TEST_CHANNEL` | channel / session UUID |
| `ARCHIVE_TEST_TIME` | `1795393230000` or `2026-11-23 00:20:30Z` |
| `ARCHIVE_TEST_PROFILE` | `1` (primary, default) / `2` (secondary) |

`ArchiveModule.FramesPast2GiBAreReadable` records a 2.1 GB file into the temp folder. It runs only with
`ARCHIVE_TEST_LARGE_FILE=1`; `FileEndsBeforeIndexOffsetsOverflow` checks the same with a small limit by default.

## Adding a new test

- **UI test**: derive from `Panel` (`app/src/app_context.h`), implement `Name()` and `Draw()`, and register it in
  `App::App()` (`app/src/app.cpp`). Put the logic in `core/` (`BlazeArchiveTester.Core`), so that it can also be unit tested.
- **archive_manager test**: build the recordings it needs with `tests/archive_fixture.h` (files in the reader's on-disk
  format, in a temp folder: gaps, one-frame files, several drives, growing files) and call the `ArchiveManager` API, as
  `tests/test_archive_module.cpp` does. These tests run everywhere, without archive data.
  - Write path: record with `DirectWriter` (runs `IOWorker` on the test thread, so the test decides when data is
    written and which time the worker sees, and collects the write results) or with `ArchiveManager::PushDataGroup`,
    then read back with `ReadVideo` and check every payload with `Intact`.
  - Disk errors: `WriteBlocker` makes the recorder's writes to a file fail from an offset on (byte-range lock).
- **Automated test**: add a `TEST(...)` to `tests/`. If the test needs real data, read the location from an
  environment variable and `GTEST_SKIP()` when the variable is not set.
- After adding or removing source files, run `powershell -ExecutionPolicy Bypass -File build\update_vs_filters.ps1`
  to refresh the Solution Explorer folders (`*.vcxproj.filters`). The folder rules are at the top of that script.
