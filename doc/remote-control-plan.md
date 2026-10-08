# Remote control over a socket: implementation plan

Status: draft. Nothing here is implemented yet.

## Goal

Let a script or another program drive a running DSView instance over a socket:

| Command | What it does |
|---|---|
| start / stop | Start or stop a capture, the same as the Start / Single buttons. |
| save to file | Write the current capture to a `.dsl` file, or export it (CSV, VCD, ...), with no dialog. |
| fetch | Send the captured data back over the socket. Only for small captures, so there is a size cap. |

The GUI keeps working as it does today. The remote server is off by default.

## How the code works today

All of the paths below are under `DSView/pv/`.

- **Capture control.** The capture is started by `SigSession::start_capture(bool instant)` and stopped by
  `SigSession::stop_capture()`. The GUI never calls these directly. It goes through
  `SamplingBar::action_run_stop()` and `action_instant_stop()` (`toolbars/samplingbar.cpp`), which:
  - return early when `_session->is_doing_action()` is set or no device is open;
  - call `commit_settings()`, which pushes the sample rate and sample count from the toolbar combo boxes
    into the device. **The toolbar is the source of truth for capture settings.** Any value written straight
    to the device is overwritten from the combo boxes on the next start;
  - in DSO mode with `SR_CONF_ZERO` set, show a modal `MsgBox::Confirm` about calibration. A remote client
    must never reach that dialog;
  - call `_view->auto_set_max_scale()` in LOGIC mode when the session refreshes in real time.
- **Capture lifecycle events.** `SigSession` reports progress through `ISessionCallback::trigger_message()`.
  `MainWindow` relays each message through `EventObject`, a queued Qt signal, so it arrives on the **GUI
  thread**, and from there `SigSession::broadcast_msg()` passes it to every `IMessageListener`. The messages
  that matter here (`interface/icallbacks.h`):
  - `DSV_MSG_START_COLLECT_WORK`: the capture has started.
  - `DSV_MSG_COLLECT_END`: one frame has ended. In repeat mode this fires once per frame.
  - `DSV_MSG_END_COLLECT_WORK`: the device is idle again and the data is final.
  - `DSV_MSG_SAVE_COMPLETE`: a save or export has finished.
- **Save and export.** `StoreSession` (`storesession.cpp`) does the work in a `std::thread`:
  - `save_start()` writes a `.dsl` file, a zip that holds the header, decoders, session JSON and data
    chunks. It needs `_sessionDataGetter`, which `MainWindow` implements.
  - `export_start()` runs one of libsigrok's `sr_output` modules (csv, vcd, gnuplot, srzip) and writes the
    result to a `QFile` through a `QTextStream`, so the output is always text.
  - `MakeSaveFile(false)` and `MakeExportFile(false)` already build a default file name without showing a
    dialog.
  - `SetDataRange(start, end)` selects a range of samples. `(0, 0)` means the whole capture (to be
    confirmed while implementing).
  - The UI wrapper is `dialogs/StoreProgress`. It sets `session->set_saving(true)`, polls `is_busy()` on a
    timer, and broadcasts `DSV_MSG_SAVE_COMPLETE` when it closes.
- **Raw data.** `SigSession::get_snapshot(type)` returns the data:
  - `LogicSnapshot` stores 1 bit per sample per channel, in blocks (`get_block_buf`, `get_samples`).
  - `DsoSnapshot` stores 8-bit codes for each channel (`get_samples(start, end, ch)`). Turning codes into
    volts works like `SigSession::RefWave`: `mV = (hw_offset - code) * mv_per_code`.
- **Startup and configuration.** `main.cpp` parses options with `getopt_long` (`-l`, `-v`, `-s`, `-h`).
  Persistent settings live in `AppConfig::appOptions` (`config/appconfig.h`).
- **Build.** The project only links Qt Widgets, Gui and Svg (plus Core5Compat on Qt6). It does not link
  **QtNetwork** yet.
  - `qt6-base-dev` (Linux CI) and `mingw-w64-x86_64-qt6-base` (Windows CI) already ship QtNetwork.
  - The AppImage and Windows packaging steps in `.github/workflows/build.yml` copy Qt libraries by hand,
    so they must be checked to make sure `Qt6Network` is bundled.

### Design rule that follows from this

**Do all remote work on the GUI thread.** `QTcpServer` and `QTcpSocket` deliver their signals on the thread
they live on, which is the main thread, and the session messages reach listeners on that same thread. So the
remote controller can call `SigSession`, `SamplingBar` and `StoreSession` exactly as the toolbar does, with no
new locking. The only work off the GUI thread is the existing `StoreSession` worker, and the fetch
serializer described in step 5.

## Architecture

```
QTcpServer / QLocalServer        (pv/remote/remoteserver.*)
        │  one RemoteClient per connection: line buffer, write queue
        ▼
RemoteController                 (pv/remote/remotecontroller.*)
        │  parses commands, tracks pending waits/jobs,
        │  IMessageListener → gets DSV_MSG_* on the GUI thread
        ▼
IRemoteHost  (implemented by MainWindow)
        ├─ start_capture(instant, err)   → SamplingBar non-interactive path
        ├─ stop_capture()
        ├─ status()                      → device/mode/state/rate/limit/progress
        ├─ session_data_getter()         → for .dsl saves
        └─ (phase 2) set_samplerate / set_sample_count / set_mode …
        ▼
SigSession / StoreSession / snapshots (existing)
```

- `RemoteServer` handles only the transport. Its sockets are `QIODevice`s, so TCP and local sockets
  (`QLocalServer`: a Unix socket on Linux and macOS, a named pipe on Windows) share all the protocol code.
- `RemoteController` does not touch widgets. It goes through `IRemoteHost`, a new interface in
  `interface/icallbacks.h`, so the toolbar logic stays in `SamplingBar`.
- Ownership: `MainWindow` creates the controller after `_session->add_msg_listener(this)` and destroys it
  before the session is torn down. `SigSession` can add listeners but cannot remove them, so add
  `remove_msg_listener()` and call it from the controller's destructor.

## Protocol (v1)

The protocol is plain text over TCP, so `nc` or a 10-line Python client is enough to use it.

- **Requests.** One command per line, ending in `\n`. Arguments are separated by spaces. A path that
  contains spaces is double-quoted.
- **Responses.** Exactly one JSON object per line for each request, in the order the requests arrived:
  `{"ok":true, ...}` or `{"ok":false,"error":"<code>","message":"..."}`.
- **Events.** A client that sent `subscribe` also receives `{"event":"..."}` lines between responses.
  Clients tell them apart by the `event` key.
- **Binary payloads.** These are used only by `fetch`. First comes the JSON header line
  `{"ok":true,"bytes":N,...}`, then exactly `N` raw bytes. No JSON escaping, no base64.

### Commands

| Command | Response / behaviour |
|---|---|
| `ping` | `{"ok":true,"pong":true}` |
| `version` | App version, protocol version (`1`). |
| `help` | List of commands. |
| `status` | `device`, `mode` (`logic`/`dso`/`analog`), `state` (`idle`/`running`/`saving`), `samplerate`, `samples` (limit), `captured` (sample count of last capture), `triggered`, `progress`, `collect_mode` (`single`/`repeat`/`loop`). |
| `start [instant]` | Starts a capture. Replies once `start_capture()` returns. Errors: `no_device`, `busy`, `already_running`, `calibration_required` (DSO zero flag set), `start_failed`. |
| `stop` | Stops the capture. `ok` even when idle (idempotent). |
| `wait [timeout_ms]` | Replies when the capture finishes (`DSV_MSG_END_COLLECT_WORK`), or straight away if idle. Default timeout 0 means wait with no limit. Errors: `timeout`. In repeat or loop mode it replies at the next `DSV_MSG_COLLECT_END` (one frame). |
| `capture [instant] [timeout_ms]` | Shorthand for `start` then `wait`: one round trip per capture. |
| `save [path]` | Writes a `.dsl` file of the whole capture. Replies when the write finishes, with `path` and `bytes`. If `path` is left out, it uses `MakeSaveFile(false)`, which names the file after the device, mode and time in the last save directory. |
| `export <path> [format]` | Writes the capture through an `sr_output` module. The format comes from the file extension, or from `format` (`csv`, `vcd`, `gnuplot`). |
| `fetch [format] [start=N] [end=N] [ch=0,1,...]` | Sends the data back over the socket (see below). Errors: `no_data`, `too_large`, `bad_format`. |
| `subscribe` / `unsubscribe` | Turns events on or off for this connection: `capture_started`, `frame_end`, `capture_done`, `save_done`, `device_changed`, `error`. |

Phase 2, for configuration (see step 7): `set samplerate <hz>`, `set samples <n>`, `set mode logic|dso`,
`set collect single|repeat|loop`, `get options`.

### Rules

- **Busy guard.** One capture or store job runs at a time. A second `start`, `save` or `fetch` while one is
  running gets `{"ok":false,"error":"busy"}`. The commands are not queued.
- **Dialogs.** No remote command may open a modal dialog. Any path that would open one returns an error
  instead.
- **GUI races.** If the user presses Start or Stop in the GUI, a pending `wait` still resolves on the next
  lifecycle message, and subscribed clients see the events too.

### `fetch` formats ("send over socket for small captures")

| Format | Payload |
|---|---|
| `raw` (default) | LOGIC: for each selected channel in turn, `ceil(n/8)` bytes of bits packed LSB-first (sample 0 is bit 0 of byte 0). This is close to how `LogicSnapshot` stores data, so it is cheap to build. DSO: for each channel, `n` bytes of `uint8` codes. The JSON header carries everything needed to decode them: `samplerate`, `samples`, `channels` (index, name), `trigger_pos`, and for DSO `vdiv`, `hw_offset`, `mv_per_code` for each channel. |
| `csv`, `vcd` | Exactly what `export` would write to disk, produced into memory instead (see step 5). |

- **Size cap.** `appOptions.remoteMaxFetchBytes` (default 64 MiB). The payload size is computed **before**
  any serialization:
  - `raw` logic: `channels × ceil(n/8)`;
  - `raw` DSO: `channels × n`;
  - `csv` / `vcd`: an upper-bound estimate.

  If the payload would be bigger than the cap, the reply is `too_large`, which tells the client to use
  `save` or `export`. This keeps a 16 G-sample capture from being pushed into a socket buffer.

## Implementation steps

Each step builds and can be reviewed on its own.

1. **Build plumbing.**
   - `CMakeLists.txt`: `find_package(Qt6Network REQUIRED)` and `Qt5Network`, add `Qt6::Network` /
     `Qt5::Network` to `QT_LIBRARIES`, and add the new sources and headers to `DSView_SOURCES` /
     `DSView_HEADERS` (they need MOC).
   - `.github/workflows/build.yml`: make sure `libQt6Network.so*` and `Qt6Network.dll` end up in the
     AppImage and in the Windows zip and installer.
2. **Configuration and command-line options.**
   - `AppOptions` gets:

     | Option | Default | Notes |
     |---|---|---|
     | `remoteEnable` | false | |
     | `remotePort` | 5735 | |
     | `remoteBindAny` | false | Listen on all interfaces instead of loopback only. |
     | `remoteLocalSocket` | false | Unix socket or named pipe instead of TCP. |
     | `remoteMaxFetchBytes` | 64 MiB | |

     Load and save them in `appconfig.cpp`.
   - `main.cpp`: add `--remote[=PORT]` (`-r`), which turns the server on for this run without changing the
     saved setting, and `--remote-bind=ADDR`. Update `usage()`.
   - Later: a "Remote control" group in the app options dialog, with the strings added to `lang/*`.
3. **Transport: `pv/remote/remoteserver.{h,cpp}`.**
   - `listen()`, accept connections, and give each client a line buffer with a 64 KiB cap per line, after
     which the client is disconnected.
   - Each client has a write queue that sends large payloads in chunks driven by `bytesWritten`, so a
   multi-MB `fetch` never blocks the event loop.
   - Log every connection and disconnection with `dsv_info`.
4. **Controller with start / stop / status / wait.**
   - Add `pv/remote/remotecontroller.{h,cpp}` and the `IRemoteHost` interface, and implement it in
     `MainWindow`.
   - Refactor `SamplingBar::action_run_stop()` and `action_instant_stop()` into one function,
     `bool start_capture_checked(bool instant, bool interactive, QString *err)`. The GUI buttons call it with
     `interactive=true` and behave exactly as today. The remote calls it with `interactive=false`, and the
     calibration dialog becomes an error code instead.
   - `wait` keeps a list of pending replies that the `OnMessage(DSV_MSG_END_COLLECT_WORK / COLLECT_END)`
     handler resolves. Timeouts use a `QTimer` for each wait.
5. **Save, export and fetch without the dialog.**
   - Add `StoreSession::SetFileName(QString)`, and `SetExportFormat(QString)` so the export module is chosen
     without going through `MakeExportFile`'s filter string.
   - Move the non-UI half of `StoreProgress` (set `set_saving(true)`, start, poll `is_busy()`, check
     `error()`, broadcast `DSV_MSG_SAVE_COMPLETE`) into a small `StoreJob` QObject, and have both the dialog
     and the remote controller use it. That keeps the saving flag and the completion broadcast consistent.
   - `export_exec()` currently writes to a `QFile` through a `QTextStream`. Change it to write to a
     `QIODevice*` sink: a `QFile` for `export`, a `QBuffer` for `fetch csv/vcd`. `srzip` can't use a sink: it
     opens and writes the file named in its `filename` option itself (`libsigrok4DSL/output/srzip.c`), so it
     stays file-only and `fetch` doesn't offer it. The `appOptions.originalData`
     flag that export reads becomes a per-job parameter, so a remote fetch does not change the user's GUI
     setting.
   - `fetch raw` builds its payload straight from the snapshot, on a worker thread (`QtConcurrent` or
     `std::thread` plus a queued signal). It holds the same data lock that the store path holds.
6. **Events.** Add `subscribe` / `unsubscribe` and pass the lifecycle `DSV_MSG_*` messages on as JSON
   events.
7. **Configuration commands (phase 2).** These must go through `SamplingBar`, by selecting the matching
   combo box entry and then the existing `on_samplerate_sel` / `on_samplecount_sel` paths, because
   `commit_settings()` reads the combo boxes on every start. Writing to the device directly would be undone
   on the next `start`.
8. **Client and docs.**
   - `tools/dsview_remote.py`: a small Python client (`capture()`, `save()`, `fetch_logic()` that returns a
     numpy array) that doubles as the integration test.
   - A README section describing the protocol.

## Testing

- **Hardware-free.** The fork ships a demo device that has LOGIC and DSO modes. The Python client can run
  `start → wait → status → fetch raw → save → export csv` against it in CI, under `xvfb-run` on Linux.
- **Unit tests.** Cover command-line parsing and argument quoting, the line-length cap, the fetch size
  estimate, and the bit-packing of `raw` logic against a known pattern. The repo has no unit-test target
  yet, so these are optional. The Python integration test covers most of it.
- **Manual checks.**
  - The GUI and a remote client are used together: press Stop in the GUI while a `wait` is pending.
  - A client disconnects in the middle of a `fetch`.
  - Two clients are connected at the same time.
  - A capture runs in repeat mode.

## Security

- The server listens on `127.0.0.1` by default and is **off unless it is turned on**. It has no
  authentication, so binding to all interfaces (`remoteBindAny`) logs a warning and is meant only for
  trusted lab networks. An optional shared token (`auth <token>` as the first command) can come later if
  remote hosts need it.
- `save` and `export` write to any path the DSView process can write to. That is acceptable for a
  loopback-only, opt-in server. If that changes, restrict writes to a configured directory.
- Line-length and fetch-size caps limit how much memory a client can make DSView allocate.

## Open questions

1. **Transport.** TCP only, or local socket only, or both? The plan supports both. Starting with TCP is the
   most portable option.
2. **Default port.** `5735` is an arbitrary choice. `5025` is the usual SCPI port, but this protocol is not
   SCPI, and using that port might confuse existing instrument tooling.
3. **SCPI-style commands.** Should the commands follow SCPI (`:RUN`, `:STOP`, `*IDN?`) so that existing
   lab-automation tools (pyvisa) can talk to DSView? The text-plus-JSON design above is simpler, and a SCPI
   front end could be added later as a second parser on the same controller.
4. **Headless mode.** Should `--remote` also be able to start DSView without its main window? Not in v1:
   the toolbar is the source of truth for capture settings, so going headless would mean moving that state
   out of `SamplingBar` first.
