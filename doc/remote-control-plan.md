# Remote control over a socket (SCPI): implementation plan

Status: implemented (revision 3). The user documentation is [remote-control.md](remote-control.md); the
tests are in `tests/remote`. Where the implementation differs from this plan, the section
"Implementation notes" at the end says how and why.

## Goal and decisions

Let a script or another program drive a running DSView over a socket, with **a socket command for every
setting a user can change in the GUI**, plus capture control (start, stop), saving to a file, and sending
small captures back over the socket.

| Decision | Choice |
|---|---|
| Transport | **Both.** TCP, plus a local socket: a Unix domain socket on Linux and macOS, a named pipe on Windows. |
| Command style | **SCPI** (IEEE 488.2 syntax, SCPI-style command tree), so pyvisa and other lab-automation tools can use it. |
| GUI | **Always running.** There is no headless mode. Every remote change goes through the same code the GUI uses and shows up in the GUI immediately. |
| Default TCP port | **5025**, the usual port for raw SCPI over a socket. It can be changed. |
| Default state | Off. Loopback only when it is turned on. |

## Ground rules

These rules apply to every command in the plan.

1. **GUI thread only.**
   - `QTcpServer`, `QLocalServer` and their sockets live on the main thread. SigSession's lifecycle messages
     already reach listeners on the main thread, because `MainWindow::trigger_message` relays them through
     `EventObject`.
   - So every command runs on the GUI thread, exactly like a button click, and needs no new locking.
   - Only two things run off the GUI thread: the existing `StoreSession` worker, and the serializer that
     `:DATA?` uses.
2. **The GUI's own code path is the source of truth.** A setter must do what the widget's handler does, in
   the same order, and finish with the same refresh. It must not write the device directly when the GUI keeps
   the value somewhere else. Several settings live in widgets rather than in the device, and the next start
   would overwrite a direct write:

   | Setting | Where the value really lives |
   |---|---|
   | Sample rate and duration | The toolbar combo boxes, read by `SamplingBar::commit_settings()` on every start. |
   | Logic trigger | The TriggerDock widgets and `LogicSignal::_trig`, committed only at capture start by `TriggerDock::try_commit_trigger()`. |
   | Collect mode, repeat interval, instant flag | SigSession fields. |
   | DSO V/div | The dial position. |

   `DeviceAgent::set_config*` refreshes nothing (`SigSession::DeviceConfigChanged()` is empty), so every
   remote setter must call the refresh the GUI path calls. The tables below name each one.
3. **No modal dialogs from remote commands.** If the GUI path would open one, the remote variant returns a
   SCPI error instead. This covers:
   - the calibration prompt, the multi-trigger warning, the "save captured data?" prompt;
   - the "advanced trigger not supported" message, "all channels disabled", too many stream channels;
   - a profile that does not match the device;
   - the decoder options dialog, the Interval dialog and the WaitingDialog.
4. **No remote changes while a GUI dialog is open.** Qt keeps handling socket events inside a modal
   dialog's nested event loop. If a remote command changed a setting under, say, an open Device Options
   dialog, clicking OK would overwrite it. So while `QApplication::activeModalWidget()` is set, commands that
   change state fail with `-200,"Execution error; GUI dialog open"`. Queries still work.
5. **Running-state rules match the GUI.** Where the GUI greys out a control during capture, the command
   returns `-221,"Settings conflict; capture running"`. Examples: the Options button, device selector, collect
   mode, logic trigger, decoders, profile menu, and the sample rate and count combos (except the DSO
   timebase). DSO V/div, coupling, probe factor, zero position, trigger level and DSO trigger settings stay
   changeable while running, as they are in the GUI.
6. **The user and remote clients are peers.** The last change wins, and every change is visible to both
   sides. A remote client can lock the GUI against edits with `:SYSTem:RWLock` (see the System table).

## Transport

| | TCP | Local socket |
|---|---|---|
| Qt class | `QTcpServer` | `QLocalServer` |
| Address | `127.0.0.1:5025`. Option `remoteBindAny` listens on all interfaces. | Linux and macOS: `$XDG_RUNTIME_DIR/dsview.sock`, or `/tmp/dsview-<uid>.sock` as fallback, created with `QLocalServer::UserAccessOption` (mode 0600). Windows: `\\.\pipe\dsview`. |
| Clients | pyvisa: `rm.open_resource("TCPIP0::127.0.0.1::5025::SOCKET", read_termination="\n", write_termination="\n")`; also `nc` and plain sockets. | Python `socket.AF_UNIX`, `socat`, a Windows pipe client. **VISA has no resource type for Unix sockets**, so pyvisa needs TCP or a `socat` bridge. |

- **One protocol on both.** Each connection is a `QIODevice`, so both transports feed the same SCPI parser.
- **Settings and command line.** `AppOptions` gets these, with a "Remote control" group in the options dialog:

  | Option | Purpose |
  |---|---|
  | `remoteTcpEnable` | Turn the TCP server on. |
  | `remoteTcpPort` | TCP port. |
  | `remoteBindAny` | Listen on all interfaces instead of loopback. |
  | `remoteLocalEnable` | Turn the local socket on. |
  | `remoteLocalName` | Local socket path or pipe name. |
  | `remoteMaxBlockBytes` | Largest block a query may return (default 64 MiB). |

  The command line gets `--remote[=PORT]`, `--remote-local[=NAME]` and `--remote-bind=ADDR`. These turn the
  servers on for this run without changing the saved settings.
- **Port or socket already taken**, for example by a second DSView instance: log a warning, show a status-bar
  message, and keep running without that server. A stale Unix socket file is removed with
  `QLocalServer::removeServer` before listening.
- **Limits.** Each connection gets an input line cap (64 KiB) and an output queue whose writes are driven by
  `bytesWritten`, so a large `:DATA?` never blocks the event loop.

## SCPI layer

### Syntax (IEEE 488.2 / SCPI-99 subset)

- **Format.**
  - Commands end with `\n`, and several can be joined with `;` on one line.
  - Matching ignores case. Each keyword has a short form (its uppercase letters) and a long form:
    `:ACQuire:SRATe` matches `:ACQ:SRAT` and `:acquire:srate`.
  - Optional nodes are written in brackets, as in `[:SELect]`.
- **Numeric suffixes.** `CHANnel<n>`, `DECoder<n>`, `CURSor<n>`, `STAGe<n>`. **Channel numbers are DSView's
  0-based channel indexes**, the same numbers shown on screen (CH0, CH1, …).
- **Parameters.**
  - Numbers can carry SI suffixes: `100M`, `1.5E6`, `20u`.
  - Booleans are `ON|OFF|1|0`.
  - Enumerations use mnemonics.
  - Strings are quoted with `"…"` or `'…'`.
  - Binary blocks use IEEE 488.2 definite length, `#<d><len><bytes>`.
- **Responses.**
  - **Only queries (`…?`) reply**: one line, or one block followed by `\n`.
  - Set commands reply nothing, as pyvisa's `write()` expects. Their errors go into the error queue.

### Execution model

- **Order.** Commands run in the order they arrive, per connection. Connections are served in turn.
- **Overlapped commands.** These start work that finishes later:
  - `:RUN`, `:SINGle`
  - `:MMEMory:STORe:*`, `:MMEMory:LOAD:DATA`
  - `:CALibration:AUTO`
  - `:DECoder<n>:APPLy`
  - `*RST`
- **Waiting for completion.** `*OPC?` replies `1` once every overlapped operation started by that connection
  has finished. `*WAI` holds the connection's later commands until then. `*OPC` sets bit 0 of the event status
  register (ESR) on completion, so a client can poll `*ESR?`. The socket cannot carry a service request (SRQ).
  - Typical script: `:SINGle;*OPC?` with `inst.timeout` set to cover the capture.
  - In repeat or loop mode, completion means one frame (`DSV_MSG_COLLECT_END`). Otherwise it means
    `DSV_MSG_END_COLLECT_WORK`.
- **Busy.** If a new overlapped command conflicts with one that is running, for example `:MMEM:STOR` during a
  capture, it fails with `-200,"Execution error; busy"`. It is not queued.
- **Errors.** Each connection has an error queue of 32 entries, read with `:SYSTem:ERRor[:NEXT]?`; entries
  look like `-221,"Settings conflict; capture running"`.

  | Code | Meaning |
  |---|---|
  | `-102` | Syntax error |
  | `-104` | Data type error |
  | `-108` | Parameter not allowed |
  | `-109` | Missing parameter |
  | `-113` | Undefined header |
  | `-200` | Execution error (busy, GUI dialog open) |
  | `-213` | Init ignored (`:RUN` while running) |
  | `-221` | Settings conflict (wrong mode, or capture running) |
  | `-222` | Data out of range |
  | `-223` | Too much data |
  | `-224` | Illegal parameter value |
  | `-230` | No data |
  | `-241` | Hardware missing |
  | `-250` | Mass storage error |
  | `-256` | File name not found |
  | `-350` | Queue overflow |
  | `-410` | Query interrupted |
  | `-420` | Query unterminated |

### Example (pyvisa)

```python
import pyvisa
inst = pyvisa.ResourceManager("@py").open_resource(
    "TCPIP0::127.0.0.1::5025::SOCKET", read_termination="\n", write_termination="\n", timeout=30000)
print(inst.query("*IDN?"))
inst.write(":SYST:MODE LOG; :ACQ:SRAT 100M; :ACQ:TIME 10m; :TRIG:CHAN0 RISE")
inst.query(":SING;*OPC?")                         # capture, wait for it to finish
inst.write(":DATA:FORM RAW; :DATA:SOUR CHAN0,CHAN1")
pre  = inst.query(":DATA:PRE?")                   # samplerate, samples, channels, trigger pos
data = inst.query_binary_values(":DATA?", datatype="B", container=bytes)
inst.write(':MMEM:STOR:DATA "/tmp/cap.dsl"'); inst.query("*OPC?")
```

## Settings coverage

### How full coverage is guaranteed

1. **Settings registry** (`pv/remote/remoteregistry.*`).
   - Each setting is one entry: SCPI header, parameter type, getter, setter, allowed modes (LOGIC, DSO,
     ANALOG, hardware, file, demo), whether it is allowed while running, and the refresh to call.
   - The parser dispatches from this table.
   - `:SYSTem:HELP:HEADers?` lists the table, so a client can discover every command.
2. **Generic device-option commands.** `:DEVice:OPTion` reaches **every** key the active driver publishes in
   `SR_CONF_DEVICE_OPTIONS`, `SR_CONF_DEVICE_SESSIONS` and (per channel) `SR_CONF_PROBE_CONFIGS`.
   - If a driver gains a key, it is reachable with no remote-code change.
   - Keys get stable mnemonics from a table in the remote module. The library's display names cannot be
     used: two keys share the name "Operation Mode", several keys (`ZERO`, `STREAM`, `TEST`, `PROBE_EN`, …)
     have no metadata entry, and `ds_get_actived_device_config_info_by_name()` is declared but never defined.
3. **Profile parity.** The `.dsc` profile written by `MainWindow::gen_config_json()` is DSView's own list of
   what a setup is.
   - `:SYSTem:SETup?` returns it, and `:SYSTem:SETup <block>` applies it, so even a field that has no
     dedicated command can be read and restored.
   - The coverage test requires a dedicated command for every field in the profile.
4. **Coverage test in CI**, using the demo device. For each mode and each device:
   - every key in `DEVICE_OPTIONS`, `DEVICE_SESSIONS` and `PROBE_CONFIGS` resolves to a command;
   - every field `gen_config_json()` emits maps to a command;
   - each setting round-trips: set it, query it, and compare with the GUI side. The GUI side is the profile
     JSON for device state, plus a debug-only `:SYSTem:DEBug:WIDGet? "<header>"` that reads the widget for
     values held only in widgets.
5. **Explicit exclusions.** The few GUI settings with no socket equivalent are listed at the end of this
   section, each with a reason. Anything not on that list must have a command.

### Command tree

Each table gives the SCPI command (`?` means it can also be queried), the GUI control it matches, how it is
applied, and its constraints. "**New:**" marks code that has to be written because no reusable,
dialog-free path exists today.

#### IEEE 488.2 common commands

| Command | Behaviour |
|---|---|
| `*IDN?` | `DreamSourceLab,<device model>,<serial or 0>,DSView <version>` |
| `*RST` | Stop the capture and load the device's default profile (`<driver><mode>.def.dsc`, the FileBar "Default" action). Overlapped. |
| `*CLS`, `*ESR?`, `*ESE[?]`, `*STB?`, `*SRE[?]` | Standard status registers. Only operation complete and the error bits are used. |
| `*OPC`, `*OPC?`, `*WAI` | See the execution model above. |
| `*TST?` | Always `0`. |

#### System, device and profiles

| Command | GUI equivalent | Applied through | Notes |
|---|---|---|---|
| `:SYSTem:ERRor[:NEXT]?`, `:SYSTem:ERRor:COUNt?` | — | Error queue | |
| `:SYSTem:VERSion?` | — | Returns `1999.0` | |
| `:SYSTem:HELP:HEADers?` | — | Settings registry | Block reply. |
| `:SYSTem:DEVice:LIST?` | Device selector list | `SigSession::get_device_list` | Quoted names, in selector order. |
| `:SYSTem:DEVice[:SELect] <n>[,FORCe]` / `?` | Device selector | `SamplingBar::on_device_selected` path | **New:** a variant without the "save captured data?" prompt. Without `FORCe`, unsaved captured data gives `-221`. Stopped only. |
| `:SYSTem:DEVice:INFO?` | Device type label, read-only info | `SR_CONF_USB_SPEED`, `HW_DEPTH`, `TOTAL_CH_NUM`, `VLD_CH_NUM`, `MAX_DSO_SAMPLERATE` | |
| `:SYSTem:MODE LOGic\|DSO\|ANALog` / `?` | DevMode menu in the view | `DevMode::on_mode_change` sequence: `stop_capture`, `session_save`, `switch_work_mode` | **New:** public `MainWindow::switch_mode()` that both use. Stopped only. |
| `:SYSTem:SETup?` / `:SYSTem:SETup <block>` | Load/Store profile (.dsc) | `gen_config_json` / `load_config_from_json` | **New:** non-interactive load. A device or mode mismatch gives `-221` instead of a MsgBox, and `TriggerDock::set_session` must not pop its advanced-trigger message. |
| `:SYSTem:SETup:DEFault` | Config → Default | Load `.def.dsc` | Hardware only, as in the GUI. |
| `:SYSTem:LANGuage EN\|CN\|DE` / `?` | Language menu | `MainWindow::switchLanguage` | |
| `:SYSTem:OPTion "<name>",<value>` / `? "<name>"` / `:SYSTem:OPTion:LIST?` | Application options dialog, and the options set from other dialogs | `AppConfig::appOptions`, then `SaveApp`, then the dialog's broadcast (`DSV_MSG_APP_OPTIONS_CHANGED` or `DSV_MSG_FONT_OPTIONS_CHANGED`) | A generic path to **every** `AppOptions` field, through a name table. |
| `:SYSTem:RWLock` / `:SYSTem:REMote` / `:SYSTem:LOCal` | — | Disables or re-enables the toolbars and docks, and shows "Remote" in the status bar | Optional. Ends automatically when the locking client disconnects. |

#### Acquisition (sampling toolbar)

| Command | GUI equivalent | Applied through | Notes |
|---|---|---|---|
| `:RUN` | Start | **New:** `SamplingBar::start_capture_checked(instant=false, interactive=false)`, shared with the button | Calibration pending gives `-221` instead of a dialog. The multi-trigger warning is skipped (treated as "Continue"). Overlapped. |
| `:SINGle` | Instant (labelled "Single" in DSO) | Same, with `instant=true` | Hidden in ANALOG, so `-221` there. **The logic trigger is ignored in instant mode** (current behaviour of `try_commit_trigger`). |
| `:STOP` | Stop | `SigSession::stop_capture` | No error when already stopped. |
| `:ACQuire:STATe?` | Toolbar state | `RUN`, `WAIT` (waiting for trigger), `STOP` or `SAVE` | |
| `:ACQuire:PROGress?` | Progress display | `SigSession::get_capture_status` | |
| `:TRIGger:STATus?` | — | `TD` or `WAIT` | |
| `:ACQuire:MODE SINGle\|REPeat\|LOOP` / `?` | Collect-mode menu | `SamplingBar::on_collect_mode` logic | **New:** a path that skips the Interval dialog. Same visibility rules as the GUI (LOGIC only; LOOP only in stream mode or on demo). Also sets the demo pattern as the GUI does. Stopped only. |
| `:ACQuire:REPeat:INTerval <s>` / `?` | Interval dialog (repeat on buffer-mode hardware) | `SigSession::set_repeat_intvl` | Range 0.1–10 s. Fixed at 0.1 in stream and demo mode, as in the GUI. |
| `:ACQuire:SRATe <Hz>` / `?`, `:ACQuire:SRATe:LIST?` | Sample-rate combo | **New:** `SamplingBar::select_sample_rate(hz)` picks the matching item, then runs the existing slot | A value not in the list gives `-222`. Disabled in DSO, where the timebase sets the rate, and for files. |
| `:ACQuire:TIME <s>` / `?`, `:ACQuire:TIME:LIST?` | Sample-count combo (duration; LOGIC and ANALOG) | **New:** `SamplingBar::select_duration(ns)`, then `on_samplecount_sel` | Duration is what the GUI stores; the sample count is derived from it. |
| `:ACQuire:POINts <n>` / `?`, `:ACQuire:POINts:LIST?` | Same combo, as a count | Converted to a duration at the current rate, then `select_duration` | Allowed counts are the combo entries (aligned to 1024). |
| `:ACQuire:RLE ON\|OFF` / `?` | The "(RLE)" entries of the count combo | Picks the RLE variant of the current entry | Only if `SR_CONF_RLE_SUPPORT`. |
| `:ACQuire:POINts:ACTual?` | — | Sample count of the last capture | |
| `:TIMebase:SCALe <s/div>` / `?`, `:TIMebase:SCALe:LIST?` | DSO time/div (count combo, and wheel zoom) | **New:** `SamplingBar::select_timebase(ns)`, then `commit_hori_res` | DSO only. Allowed while running non-instant, as in the GUI. |

#### Device options (Options dialog), generic

| Command | Applied through |
|---|---|
| `:DEVice:OPTion:LIST?` | Mnemonics for every key the active driver publishes in this mode. |
| `:DEVice:OPTion:VALues? <mnem>` | Allowed values: enum labels, or `min,max,step`, taken from `get_config_list` (including the `sr_list_item` pointer lists). |
| `:DEVice:OPTion <mnem>,<value>` / `? <mnem>` | **New:** `SamplingBar::apply_device_options(mutator)`. It is the post-OK half of `on_configure()`, moved out so the dialog and the remote share it: `DSV_MSG_BEGIN_DEVICE_OPTIONS` → set → `commit_settings()` if there is no data → `DSV_MSG_DEVICE_OPTIONS_UPDATED` → `update_sample_rate_list()` → test-mode combo handling → `reload()` → `DSV_MSG_END_DEVICE_OPTIONS`. Stopped only, like the Options button. |

Known mnemonics, and the dialog control each one matches:

| Mnemonic | SR_CONF key | Dialog control |
|---|---|---|
| `OPMode` | `OPERATION_MODE` | Operation Mode (DSLogic: Buffer, Stream, Internal Test; DSCope: Normal, Internal Test) |
| `PATTern` | `PATTERN_MODE` | Demo "Operation Mode" |
| `BUFFer` | `BUFFER_OPTIONS` | Stop Options |
| `THReshold` | `THRESHOLD` | 3V3 or 5V0 |
| `VTH` | `VTH` | Threshold voltage 0.0–5.0 V |
| `FILTer` | `FILTER` | Filter |
| `CHMode` | `CHANNEL_MODE` | Channel-mode radio buttons |
| `CLKType` | `CLOCK_TYPE` | Use external clock |
| `CLKEdge` | `CLOCK_EDGE` | Clock edge |
| `EXTRate` | `EXT_SAMPLERATE` | External clock rate |
| `RLESupport` | `RLE_SUPPORT` | Enable RLE compression |
| `MAXHeight` | `MAX_HEIGHT` | Max height |
| `BWLimit` | `BANDWIDTH_LIMIT` | Bandwidth limit |
| `CAPRatio` | `CAPTURE_RATIO` | Capture ratio |

- **Other keys.** Any `DEVICE_SESSIONS` key not on the list is reachable through the same command, using a
  mnemonic derived from its enum name.
- **Immediate keys.** `CHMode` and `OPMode` take effect immediately in the dialog (auto-commit and
  `channel_check()`). The remote applies them the same way and then rebuilds the channel list.

#### Channels

| Command | Modes | GUI equivalent | Applied through | Notes |
|---|---|---|---|---|
| `:CHANnel:COUNt?` | all | — | `VLD_CH_NUM` / `TOTAL_CH_NUM` | |
| `:CHANnel<n>:ENABle ON\|OFF` / `?` | LOGIC, ANALOG | Channel checkboxes in the Options dialog | `probe->enabled` inside `apply_device_options` (→ `SigSession::reload`) | **New:** the dialog's checks as a reusable validator that returns errors: the stream-mode `VLD_CH_NUM` limit, and the "all channels disabled" case give `-221`. Stopped only. |
| `:CHANnel:ENABle:ALL ON\|OFF` | LOGIC, ANALOG | Enable All / Disable All | Same | In stream mode only the first `VLD_CH_NUM` channels are enabled, as in the GUI. |
| `:CHANnel<n>:ENABle ON\|OFF` / `?` | DSO | Header EN/DIS button | `DsoSignal::set_enable` | Stops and restarts a running capture itself, as the GUI does. |
| `:CHANnel<n>:LABel "<name>"` / `?` | all | Header name edit | `SigSession::set_trace_name`, then `View::header_updated` | |
| `:CHANnel<n>:COLor "#RRGGBB"` / `?` | all | Header colour dialog | `Trace::set_colour`, then repaint | |
| `:CHANnel<n>:ORDer <k>` / `?` | all | Drag in the header (`view_index`) | View trace order, as `load_channel_view_indexs` sets it | |
| `:CHANnel<n>:SCALe <V/div>` / `?`, `:CHANnel<n>:SCALe:LIST?` | DSO | V/div dial | **New:** `DsoSignal::set_vdiv(mV)`, which finds the dial index (today only the `go_vDialPre/Next` steps exist), then the existing commit, `vDial_updated` and refresh | Allowed while running. |
| `:CHANnel<n>:SCALe <V/div>` / `?` | ANALOG | ProbeOptions V/div | `SR_CONF_PROBE_VDIV` via `apply_device_options` | |
| `:CHANnel<n>:COUPling DC\|AC\|GND` / `?` | DSO, ANALOG | Header coupling button (DC/AC only); ProbeOptions in ANALOG | `DsoSignal::set_acCoupling`; ProbeOptions in ANALOG | GND is offered remotely when the driver lists it. |
| `:CHANnel<n>:PROBe 1\|10\|100` / `?` | DSO | Header ×1/×10/×100 | `DsoSignal::set_factor`, then `dso_factor_updated` | |
| `:CHANnel<n>:ZERO <0..1>` / `?` | DSO, ANALOG | Drag the zero marker | `DsoSignal::set_zero_ratio` / `AnalogSignal::set_zero_ratio` | ANALOG: stopped only (current behaviour). |
| `:CHANnel<n>:MAP:DEFault ON\|OFF`, `:MAP:UNIT "<u>"`, `:MAP:MIN <v>`, `:MAP:MAX <v>` | ANALOG | ProbeOptions map rows | `SR_CONF_PROBE_MAP_*` via `apply_device_options` | MIN, MAX and UNIT return `-221` while `MAP:DEFault` is on, as the rows are disabled in the GUI. |
| `:AUToscale` | DSO | AUTO button | `DsoSignal::auto_start` | Hardware only, while running. |

#### Logic trigger (Trigger dock and per-channel header trigger)

Logic trigger settings are kept in the GUI and committed at the next capture start, as today. They are stopped
only, and the dock is disabled in loop mode.

| Command | GUI equivalent | Applied through |
|---|---|---|
| `:TRIGger:TYPE SIMPle\|ADVanced\|SERial` / `?` | Simple/Advanced radio plus Stage/Serial tab | **New:** a TriggerDock setter. Where `adv_trigger()` would show a MsgBox (stream mode, demo), it returns `-221`. |
| `:TRIGger:POSition <pct>` / `?` | Position slider (1 to the device maximum) | Slider setter. Uses `HORIZ_TRIGGERPOS` in DSO mode, see the next table. |
| `:TRIGger:CHANnel<n> X\|LOW\|HIGH\|RISE\|FALL\|EDGE` / `?` | Click on the logic header trigger area | `LogicSignal::set_trig`, then header update |
| `:TRIGger:CHANnel:CLEar` | "Clear Trig" | All channels set to `NONTRIG` |
| `:TRIGger:ADVanced:STAGes <1..16>` / `?` | Total stages combo | **New:** setters on TriggerDock |
| `:TRIGger:ADVanced:STAGe<i>:VALue<0\|1> "<pattern>"` / `?` | Stage value line edits (characters `X01RFC`, MSB first) | Same, with the same validator |
| `:TRIGger:ADVanced:STAGe<i>:VALue<0\|1>:EXT32 "<pattern>"` | Second line edit when the device has 32 channels | Same |
| `:TRIGger:ADVanced:STAGe<i>:INVert<0\|1> ON\|OFF` | `==` / `!=` combos | Same |
| `:TRIGger:ADVanced:STAGe<i>:LOGic AND\|OR` | Logic combo | Same |
| `:TRIGger:ADVanced:STAGe<i>:CONTiguous ON\|OFF` | Contiguous checkbox | Same |
| `:TRIGger:ADVanced:STAGe<i>:COUNt <n>` | Count spinbox | Same |
| `:TRIGger:SERial:STARt\|STOP\|CLOCk "<pattern>"` (each also `:EXT32`) | Serial tab line edits | Same |
| `:TRIGger:SERial:DATA:CHANnel <n>` | Data channel combo | Same |
| `:TRIGger:SERial:DATA:VALue "<pattern>"` | Data value line edit (hex helper: `:VALue:HEX "<hex>"`) | Same |
| `:TRIGger:SERial:DATA:BITS <1..16>` | Data bits combo | Same |

#### DSO trigger (DSO trigger dock and trigger level)

These are written to the device immediately, as the dock does. They are allowed while running.

| Command | GUI equivalent | Applied through |
|---|---|---|
| `:TRIGger:POSition <1..99>` / `?` | Position slider | `SR_CONF_HORIZ_TRIGGERPOS`, then `View::set_trig_pos`, then `DsoTriggerDock::update_view()` |
| `:TRIGger:SOURce AUTO\|CHAN0\|CHAN1\|AND\|OR` / `?` | Source radios | `SR_CONF_TRIGGER_SOURCE`. **New:** a non-interactive `check_trig_channel`: a disabled channel gives `-221` instead of a MsgBox. |
| `:TRIGger:SOURce:CHANnel <n>` / `?` | Channel combo, used with Auto | `SR_CONF_TRIGGER_CHANNEL` |
| `:TRIGger:SLOPe POSitive\|NEGative` / `?` | Rising/falling radios | `SR_CONF_TRIGGER_SLOPE` |
| `:TRIGger:HOLDoff <s>` / `?` | Hold-off slider and unit | `SR_CONF_TRIGGER_HOLDOFF` |
| `:TRIGger:SENSitivity <0..15>` / `?` | Noise sensitivity slider | `SR_CONF_TRIGGER_MARGIN` |
| `:CHANnel<n>:TRIGger:LEVel <0..1>` / `?` | Drag the trigger level marker | `DsoSignal::set_trig_ratio` |

After each set, `DsoTriggerDock::update_view()` resyncs the dock. **New:** block the position slider's signals
inside `update_view()`, so the resync does not write the value back to the device.

#### Protocol decoders (Protocol dock and decoder options dialog)

Decoder changes are allowed only while stopped, as in the GUI.

| Command | GUI equivalent | Applied through |
|---|---|---|
| `:DECoder:CATalog?` | Decoder search list | libsigrokdecode decoder list (ids) |
| `:DECoder:ADD "<id>"` | Add a decoder | **New:** a public `ProtocolDock::add_protocol(id)` that resolves stacked decoders like `on_add_protocol`, adds silently (no `create_popup`), keeps the dock layer in sync, and returns the index. `:DECoder:COUNt?` reports it. |
| `:DECoder<n>:DELete`, `:DECoder:CLEar` | Delete button / Delete all | **New:** `ProtocolDock::remove_protocol(index)` without the confirm dialog; `del_all_protocol()` |
| `:DECoder<n>:CHANnel "<pin>",<ch\|-1>` / `?`, `:DECoder<n>:CHANnel:LIST?` | Channel combos in the options dialog | `Decoder::set_probes`, plus `DecodeTrace::set_index_list` |
| `:DECoder<n>[:LAYer<k>]:OPTion "<opt>",<value>` / `?`, `:OPTion:LIST?` | Option widgets (`LAYer<k>` selects a stacked decoder) | `Decoder::set_option` |
| `:DECoder<n>:RANGe <start>,<end>` / `?` | Start and end cursor combos | `Decoder::set_decode_region` (sample indexes) |
| `:DECoder<n>:APPLy` | OK in the options dialog | `Decoder::commit` on each layer. **New:** a public `SigSession::redecode(index)` wrapping the private `add_decode_task` / `remove_decode_task`, as `rst_decoder` does but without the popup. Overlapped. Staged changes are also applied at the next capture. |
| `:DECoder<n>:SHOW ON\|OFF`, `:DECoder<n>:ROW<r>:SHOW ON\|OFF` | Show/hide icons in the dialog | `Decoder::show`, `DecoderStack::set_rows_gshow` |
| `:DECoder<n>:LABel "<s>"`, `:DECoder<n>:COLor "#RRGGBB"` | Trace name and colour | `set_decoder_row_label`, `set_decoder_base_colour` |
| `:DECoder<n>:FORMat HEX\|DEC\|OCT\|BIN\|ASCii` / `?` | Format combo in the dock | `AppConfig::SetProtocolFormat`, plus `DecoderStatus::m_format` |
| `:DECoder<n>:STATus?` | Progress in the dock | `get_progress`, `IsRunning`, `get_result_count` |
| `:DECoder<n>:DATA? [<rows>]` | Protocol list export | **New:** `save_proc` from `ProtocolExp` moved into a function that writes `Id,Time[ns],<rows>` CSV to a `QIODevice`. Block reply. |
| `:DECoder<n>:LIST:ROW<r>:SHOW ON\|OFF` | Row checkboxes in the protocol list viewer | `set_rows_lshow` |

#### Cursors, measurements, search

| Command | GUI equivalent | Applied through |
|---|---|---|
| `:CURSor:ADD <sample>`, `:CURSor<n>:POSition <sample>` / `?`, `:CURSor<n>:TIME?`, `:CURSor<n>:DELete`, `:CURSor:CLEar`, `:CURSor:COUNt?`, `:CURSor:SHOW ON\|OFF` | Cursors in the view and measure dock | `View::add_cursor` / `del_cursor` / `clear_cursors` / `get_cursor_samples` / `get_cm_time` / `show_cursors`. **New:** emit `cursor_update` after remote moves and clears, so the measure dock recalculates. |
| `:MEASure:DELTa? <c1>,<c2>` | Cursor distance rows | `View::get_cm_delta`, samples |
| `:MEASure:EDGes? CHAN<n>[,<c1>,<c2>]` | Edge rows (LOGIC) | `LogicSignal::edges` |
| `:DISPlay:MEASure:DISTance:ADD <c1>,<c2>`, `:DISPlay:MEASure:EDGE:ADD CHAN<n>,<c1>,<c2>`, `:DISPlay:MEASure:CLEar` | Adding rows to the measure dock | **New:** variants of `MeasureDock::add_dist_measure()` / `add_edge_measure()` that take cursor indexes, plus a setter that fills a row's cursors without the cursor popup |
| `:MEASure:FLOat ON\|OFF` / `?` | Floating-measure checkbox | `View::set_measure_en` |
| `:MEASure:SLOT<k> CHAN<n>,<type>` / `?`, `:MEASure:SLOT<k>:CLEar` | DSO measurement bar slots (DsoMeasure dialog) | `ViewStatus::set_measure` |
| `:MEASure:<type>? CHAN<n>` | DSO measurement values. Types: FREQuency, PERiod, PDUTy, NDUTy, PCOunt, RISE, FALL, PWIDth, NWIDth, BURSt, AMPLitude, VHIGh, VLOW, VRMS, VMEan, VPP, VMAX, VMIN, POVershoot, NOVershoot (`DSO_MEASURE_TYPE`) | **New:** compute on demand. Today the values exist only as a side effect of painting (`_mValid` is set in `paint_mid`, through `compute_soft_measure`), so this needs a `DsoSignal::measure_value(type)` that computes when the value is stale. |
| `:MEASure:HISTogram? CHAN<n>,VALue\|PERiod` | Histogram dialog | **New:** move `compute()` out of the dialog into the data layer. Block reply. |
| `:MEASure:PHASe\|DELay\|SKEW? CHAN<a>,CHAN<b>` | Channel-to-channel measure dialog | **New:** same extraction |
| `:SEARch:PATTern "<pattern>"` / `?` | Search dialog pattern (characters per channel) | **New:** `SearchDock::set_pattern(map)`, which skips `dialogs::Search` and updates the label (since replaced, see the end) |
| `:SEARch:NEXT?`, `:SEARch:PREVious?` | Next / previous buttons | `SearchDock::on_next` / `on_previous`. Returns the hit sample, or `-1`. |

#### Analysis (TrigBar menus)

All of these are DSO only.

| Command | GUI equivalent | Applied through |
|---|---|---|
| `:MATH:ENABle`, `:MATH:OPERation ADD\|SUB\|MUL\|DIV\|INTegral\|DIFFerential\|ABS\|SQUare\|SQRT\|LOWPass\|HIGHpass`, `:MATH:SOURce1 CHAN<n>`, `:MATH:SOURce2 CHAN<n>`, `:MATH:WIDTh <1..100000>` (all also `?`) | Math dialog | `SigSession::math_rebuild(enable, src1, src2, type, width)`, using the values the dialog's `Apply` passes |
| `:FFT:ENABle`, `:FFT:LENGth`, `:FFT:INTerval`, `:FFT:SOURce`, `:FFT:WINDow`, `:FFT:DCIGnore`, `:FFT:YAXis`, `:FFT:RANGe` (all also `?`); `:FFT:DATA?` | FFT dialog | The fields `FftOptions::accept` sets, then `calc_fft` when stopped, then `spectrum_rebuild`. `:FFT:DATA?` returns the spectrum as a block. |
| `:LISSajous:ENABle`, `:LISSajous:XSOurce`, `:LISSajous:YSOurce`, `:LISSajous:PERCent` | Lissajous dialog | `lissajous_rebuild`, plus the signal hiding the dialog does |
| `:REFerence:SAVE CHAN<n>`, `:REFerence:CLEar`, `:REFerence:COUNt?`, `:REFerence<k>:DATA?` | Reference dialog | `add_ref_wave`, `clear_ref_waves`, `get_ref_waves` |
| `:CALibration:AUTO` | Auto calibration | **New:** a `zero_adj()` variant without the modal `WaitingDialog`. Overlapped. |
| `:CALibration:MANual ON\|OFF` | Manual calibration | `SR_CONF_CALI`, then `View::check_calibration` |

#### Data, files and screenshot

| Command | GUI equivalent | Applied through |
|---|---|---|
| `:DATA:STARt <sample>` / `?`, `:DATA:STOP <sample>` / `?` | Start and end cursor combos in the save and export dialogs | `StoreSession::SetDataRange`. `0,0` means the whole capture. Also used by `:DATA?`. |
| `:DATA:ORIGinal ON\|OFF` / `?` | Original/compressed radios in the export dialog | `appOptions.originalData`, saved as the dialog saves it |
| `:MMEMory:STORe:DATA "<file.dsl>"` | Save | **New:** `StoreJob`, the non-UI half of `StoreProgress`, shared with the dialog. `StoreSession::SetFileName`. Overlapped. |
| `:MMEMory:STORe:EXPort "<file>"[,CSV\|VCD\|GNUPlot\|SRZip]` | Export | `StoreJob`. **New:** `SetExportFormat` and a `QIODevice` sink in `export_exec`. Non-LOGIC modes: CSV only, as in the GUI. |
| `:MMEMory:LOAD:DATA "<file.dsl>"[,FORCe]` | Open file | `MainWindow::on_load_file` path. Without `FORCe`, unsaved data gives `-221`. Overlapped. |
| `:MMEMory:STORe:SETup "<file.dsc>"`, `:MMEMory:LOAD:SETup "<file.dsc>"` | Config → Store / Load | `save_config_to_file` (after `DSV_MSG_STORE_CONF_PREV`), and the non-interactive `load_config_from_file` |
| `:MMEMory:STORe:IMAGe "<file.png>"`, `:HCOPy:DATA?` | Screenshot | **New:** the grab from `on_screenShot`, without the file dialog. `:HCOPy:DATA?` returns the PNG as a block. |
| `:DATA:FORMat RAW\|CSV\|VCD` / `?`, `:DATA:SOURce ALL\|CHAN<n>[,…]` / `?` | — (socket transfer) | — |
| `:DATA:PREamble?` | — | `format, mode, samplerate, samples, trigger_pos, channels…`. For DSO it adds, per channel, `vdiv`, `hw_offset` and `mv_per_code`, so raw codes can be converted to volts (`mV = (hw_offset - code) × mv_per_code`). |
| `:DATA:SIZE?` | — | Estimated bytes for `:DATA?` |
| `:DATA?` | — ("send over socket for small captures") | Definite-length block, see below. More than `remoteMaxBlockBytes` gives `-223`. |

`:DATA?` payloads:

- **RAW, LOGIC.** For each selected channel in turn, `ceil(n/8)` bytes of bits packed LSB-first: sample 0 is
  bit 0 of byte 0. This is close to how `LogicSnapshot` stores blocks, so it is cheap to build.
- **RAW, DSO.** For each channel, `n` bytes of `uint8` codes.
- **CSV and VCD.** The same output as export, written to a `QBuffer` instead of a file. SRZip is not offered,
  because that module writes its own file through its `filename` option (`libsigrok4DSL/output/srzip.c`).
- **Size check.** The size is computed before anything is serialized (`:DATA:SIZE?`). The payload is built on
  a worker thread that holds the snapshot data lock, then streamed in chunks.

#### Display and application options

| Command | GUI equivalent | Applied through |
|---|---|---|
| `:DISPlay:THEMe DARK\|LIGHT\|LATTe\|FRAPpe` / `?` | Theme menu | `MainWindow::switchTheme` |
| `:DISPlay:DOCK:TRIGger\|PROTocol\|MEASure\|SEARch ON\|OFF` / `?` | TrigBar dock buttons | `MainWindow::on_trigger` / `on_protocol` / `on_measure` / `on_search` (per-mode `DockOptions`) |
| `:DISPlay:VIEW:SCALe <s/px>` / `?`, `:DISPlay:VIEW:OFFSet <s>` / `?`, `:DISPlay:VIEW:FIT` | Horizontal zoom and scroll | `View::set_scale_offset`, `View::auto_set_max_scale` |
| `:DISPlay:DSO:SPLit ON\|OFF` / `?` | Split DSO channels | `View::set_dso_split_channels` |
| `:DISPlay:TRACe:HEIGht <factor>` / `?` | Ctrl+Shift+wheel | `View::set_trace_height_factor` |
| Everything else in `AppOptions` | Application options dialog, log dialog, export dialog | `:SYSTem:OPTion "<name>",<value>` with the same `SaveApp` and broadcast as the dialog. Data-related ones included: `swapBackBufferAlways`, `originalData`, `warnofMultiTrig`, `trigPosDisplayInMid`, `logLevel`, `ableSaveLog`, … |

### Explicit exclusions (please confirm)

| Setting | Why there is no socket command |
|---|---|
| Window geometry, dock positions and sizes, toolbar layout | Window-manager layout, not a capture or analysis setting. Dock *visibility* is covered. |
| Floating (mouse-hover) measurement values | They are computed from the mouse position. The checkbox is covered (`:MEASure:FLOat`), and `:MEASure:DELTa?` / `:MEASure:EDGes?` give the same numbers for given cursors. |
| `UserHistory` (last-used directories, last export format) | These only pre-fill file dialogs. Remote commands always take an explicit path. |
| "Don't show again" flags for documentation and driver hints | They only control prompts that remote commands never show. They are still reachable through `:SYSTem:OPTion` where they are `AppOptions` fields. |

## Code structure

```
pv/remote/remoteserver.{h,cpp}     QTcpServer + QLocalServer, connections, line framing, output queues
pv/remote/scpiparser.{h,cpp}       tokenizer, header tree matching (short/long, suffixes), params, blocks
pv/remote/remoteregistry.{h,cpp}   settings table (header, type, get, set, constraints, refresh)
pv/remote/remotecontroller.{h,cpp} execution, overlapped ops / *OPC, error queues, IMessageListener
pv/remote/devicekeys.{h,cpp}       SR_CONF key ↔ mnemonic ↔ datatype table, generic :DEVice:OPTion
pv/remote/dataserializer.{h,cpp}   :DATA? RAW/CSV/VCD into a QIODevice, size estimation
```

- **Ownership.** `MainWindow` owns `RemoteController`, which gets non-owning pointers to `SigSession`,
  `SamplingBar`, the docks and `View` through a small `IRemoteHost` interface.
- **Listener cleanup.** `SigSession` has `add_msg_listener` but no way to remove one, so **new:**
  `remove_msg_listener`.

### Changes outside `pv/remote`

| Area | Change |
|---|---|
| `SamplingBar` | `start_capture_checked`; `select_sample_rate`, `select_duration` and `select_timebase`, with list getters; a collect-mode setter that skips the Interval dialog; `apply_device_options()` taken out of `on_configure()`; device select without the save prompt |
| `MainWindow` / `DevMode` | `switch_mode()`; non-interactive profile load; public wrappers for profile save and load, file open and screenshot |
| `DeviceOptions` | Channel-enable validation that returns errors instead of showing MsgBox |
| `DsoSignal` | `set_vdiv(mV)` by value; on-demand `measure_value(type)` |
| `TriggerDock` | A setter and getter for every field; a non-interactive `set_trigger_type`; `try_commit_trigger(interactive)` |
| `DsoTriggerDock` | A non-interactive channel check; block the slider's signals in `update_view()` |
| `ProtocolDock` / `SigSession` | `add_protocol(id)` returning an index; `remove_protocol(index)`; `redecode(index)`; the decoder-table export as a function |
| `StoreSession` / `StoreProgress` | `SetFileName`, `SetExportFormat`, a `QIODevice` sink, `originalData` per job; a `StoreJob` shared with the dialog |
| Histogram and ChanMeasure dialogs | `compute()` moved into the data layer |
| `SearchDock` | `set_pattern()` |
| `View` | Emit `cursor_update` after remote cursor changes |
| `AppConfig` | A name table for `AppOptions`; the remote settings |
| `CMakeLists.txt` | `Qt6Network` / `Qt5Network` and the new sources |
| `.github/workflows/build.yml` | Bundle `Qt6Network` in the AppImage and the Windows zip and installer |

Each change keeps the GUI behaviour identical: the GUI code calls the same function with `interactive=true`.

## Phases

Each phase builds, ships and passes the coverage test for the areas it includes.

1. **Transport, SCPI core and the original ask.**
   - Both servers, the parser, error queue, IEEE 488.2 common commands and `*OPC`.
   - `:RUN`, `:SINGle`, `:STOP`, `:ACQuire:STATe?`.
   - `:MMEMory:STORe:DATA` / `:EXPort`, and `:DATA?` (RAW, CSV, VCD) with `:DATA:PREamble?`.
   - Command-line options and AppOptions.
2. **Capture setup.**
   - The acquisition table; device options (generic); channels (all modes).
   - Logic trigger (simple, advanced, serial) and DSO trigger.
   - System, device and mode; profiles (`:SYSTem:SETup`, `:MMEMory:…:SETup`, `*RST`); calibration;
     `:SYSTem:RWLock`.
   - Coverage test turned on for driver keys and profile parity.
3. **Analysis.** Decoders (including `:DECoder<n>:DATA?`), cursors, measurements, search, math, FFT,
   Lissajous, reference, histogram, channel-to-channel measurement.
4. **Display and application options.** Theme, language, docks, view zoom and offset, `:SYSTem:OPTion`,
   screenshot. The coverage test then runs on everything outside the exclusions list.

## Testing

- **CI integration test.** A pyvisa-py test suite, under `xvfb-run`, runs against the demo device in LOGIC,
  DSO and ANALOG. It covers:
  - the coverage checks described above;
  - a round-trip of every registry entry;
  - `:SINGle;*OPC?` → `:DATA?` decoding (RAW bits checked against the demo's known pattern);
  - save, export and reload of a `.dsl`;
  - decoder add, apply and `:DATA?`;
  - error codes for running-state and modal-dialog conflicts.
- **Both transports.** The same suite runs over TCP and over the local socket, using a tiny raw-socket
  backend.
- **Unit tests.** A small Qt Test target for the SCPI parser (short and long forms, suffixes, `;` chains,
  quoting, blocks, SI suffixes) and the RAW bit packing.
- **Manual checks.**
  - The user and a remote client at the same time: press Stop during `*OPC?`, have a dialog open during a
    set.
  - Real DSLogic and DSCope hardware, because the demo driver does not publish every key.
  - Two DSView instances, to check the port-in-use handling.

## Security

- The servers are **off** by default. TCP binds to loopback. The local socket is 0600, or limited to the
  current user on a Windows pipe.
- There is no authentication. `remoteBindAny` logs a warning and is meant for trusted lab networks only. An
  optional `:SYSTem:COMMunicate:AUTH "<token>"` can come later if remote hosts need it.
- `:MMEMory:*` can read and write any path DSView can. That is acceptable for a loopback-only, opt-in server.
  If that changes, restrict it to a configured directory.
- Line-length, queue and block-size limits keep a client from making DSView allocate unbounded memory.

## Decisions on the open questions

These were taken as proposed, as no other answer came:

1. **Channel numbering** is 0-based (`CHANnel0` = CH0, as on screen). Stages, decoders, decoder layers and rows
   are 0-based too. Cursors, measure dock rows, DSO measurement slots and reference waveforms are 1-based,
   because the GUI numbers them from 1 (Cursor1, Measure1, …).
2. **Exclusions** are the list above, with additions (see below).
3. **No `*LRN?`.** `:SYSTem:SETup?` returns the profile JSON, and `:SYSTem:SETup <block>` applies it.

## Implementation notes

What differs from the plan, and why.

**Structure.**

- There is no single settings table. Each area registers its commands in its own file
  (`pv/remote/commands_*.cpp`) through a small `CommandRegistry`; `:SYSTem:HELP:HEADers?` lists them all, with
  their parameters. The coverage checks run against the device's keys and the profile instead (next point).
- Coverage is checked in the integration tests rather than by a debug-only widget query:
  `:DEVice:KEYS?` must map every key the driver publishes for each mode (and names each key as profiles do),
  and every field of a profile must have a command. A new driver key or profile field without one fails CI.
- The save and export dialogs are unchanged. `StoreJob` does what `StoreProgress` does, without the dialog,
  and the remote commands use it.
- The parser has no separate Qt Test target. The Python suite tests it through the socket (`test_protocol.py`),
  and DSView runs on Qt's offscreen platform instead of under `xvfb-run`.

**Protocol.**

- SCPI multipliers: `M` is milli, `MA` is mega, `MHZ` is megahertz. `100M` is therefore 0.1, not 100 million.
- Structured replies (`:DATA:PREamble?`, `:SYSTem:DEVice:INFO?`, `:MEASure:HISTogram?`, `:FFT:PREamble?`,
  `:REFerence<n>:PREamble?`) are one line of JSON.
- `:ACQuire:RLE?` is a query only: RLE follows from the selected length, as in the GUI.
- A continuous DSO or ANALOG `:RUN` counts as complete for `*OPC` after one frame; `*OPC` after a capture
  also waits for the decoders to finish with its data.
- `*RST` loads the device's default profile, as File > Default does. Without one (the demo device in LOGIC and
  ANALOG mode) it fails with `-221`.
- `:DECoder<n>` settings are staged until `:DECoder<n>:APPLy`, like the decoder options dialog until OK.
  `APPLy` always decodes again, even when nothing changed.
- The search uses one command per channel (`:SEARch:CHANnel<n>`), like the search dock.
- `:DATA:SIZE?`, `:DATA:PREamble?` and `:DATA?` refuse the same requests: CSV and VCD take every enabled
  channel, and outside LOGIC mode the whole capture.
- `:SYSTem:LOCal` releases the GUI lock from any connection, so a second client can recover a GUI that a hung
  script locked.
- A command that takes no parameters refuses extra ones with `-108`.
- The block-size option is `remoteMaxBlockMB`, in megabytes (default 64).
- A port or socket that is already taken is logged, and the title bar shows only the servers that listen.
- `:SYSTem:OPTion` also reaches the two "don't show again" flags (`showDocuments`, `showDriverHint`), which
  live in the user history rather than in `AppOptions`.

**Additions.**

- `:DECoder<n>:ORDer`; `:CHANnel<n>:ORDer` orders channels and decoders together, as dragging in the header
  does.
- `:DISPlay:VIEW:SCALe:RANGe?` and `:DISPlay:VIEW:WIDTh?`, so a client can work out what the view shows.
- `:HCOPy:DATA?` takes an optional format (PNG, JPEG, BMP).
- Changing the remote options (from the dialog or with `:SYSTem:OPTion`) restarts the servers but keeps open
  connections.

**More exclusions.**

| Setting | Why |
|---|---|
| Renaming DSO channels | DSView finds a DSO channel's profile settings by its name, so a renamed channel no longer loads them. `:CHANnel<n>:LABel` works in LOGIC and ANALOG mode. |
| Font families (`[FontOptions]`) | Not editable in the GUI either. |

**Fixes found on the way** (all reachable from the GUI too):

- The demo driver divided by zero at low sample rates with captures over 500 MB (random pattern), which
  crashed DSView.
- The analog channel unit (`map_unit`) pointed into freed memory after it was set (demo, DSLogic and file
  drivers).

**Changes after use on a test rig** (a DSLogic driven by scripts over SSH):

- A failed capture (overflow, hardware error) ends the operations waiting for it with an error, and the message
  box only appears when no client was waiting. A capture that ends with no data unless a client stopped it is
  an error too: another DSView had taken the device.
- Started with `--remote` and the port taken, DSView exits with code 2 before opening a device. The start-up
  hints are skipped, and `:SYSTem:DIALog?` / `:SYSTem:DIALog:CLOSe` read and close a dialog nobody can see.
- Rate and length values between two listed ones round up to the next one instead of failing.
- Setting a device option to its current value does nothing instead of asking the driver.
- Stream mode: a channel change is refused only if it adds channels over the limit, operation and channel mode
  changes keep the chosen channels, and a capture with too many channels on is refused.

**Changes after merging Schildkroet's master** (which brought its own control interface, `pv/control`):

- Both interfaces share the toolbar and dock helpers. `SamplingBar` keeps one set: `sample_rate_choices()`,
  `duration_choices()`, `select_sample_rate()` and `select_duration()` (which now commit the setting to the
  device outside a capture), `select_device()`, and `apply_device_options(allow_zero_adj)`; the remote
  interface's wrapper with the options messages is `change_device_options()`. `StoreSession::SetExportTarget()`
  replaces `SetFileName()` and `SetExportFormat()`.
- The trigger dock no longer shows message boxes, so its prompt switch is gone. `:TRIGger:TYPE` uses the dock's
  three-way mode (`set_control_mode()`), and refuses with the dock's own reason.
- The search bar was rewritten (events, states, buses, conditions). `:SEARch:CHANnel<n>` edits the first
  pattern of the new query, `:SEARch:QUERy` takes the whole query as JSON, and `:SEARch:NEXT?` / `PREVious?`
  run the new search engine on a worker thread.
- `:SYSTem:OPTion` gained the new application options, with a colour type; `warnofMultiTrig` went away with
  the warning it controlled.
- The decoder list export and `:DECoder<n>:DATA?` share one table writer, which now takes the separator and
  sample range of the export dialog.

**Not tested.** The demo device covers almost everything, but these need hardware and were only checked for
their error paths: calibration (DSCope), the DSO trigger settings, `:CHANnel<n>:AUTO`, and the 32-channel
(`:EXT32`) trigger fields.
