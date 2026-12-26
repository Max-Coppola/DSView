# Remote control (SCPI)

DSView can be driven by a script or another program over a socket. The commands follow SCPI (IEEE 488.2
syntax), so lab-automation tools such as pyvisa work with it, and a plain socket works too.

The window stays open the whole time. A remote command goes through the same code as the matching control in
the GUI, so the window always shows the current state, and you can keep using the GUI alongside a script.

## Turning it on

The servers are off by default.

- **Options dialog.** Open **Display > Options** in the toolbar. In **Remote control (SCPI)**:

  | Setting | Default | |
  |---|---|---|
  | TCP server | off | Listens on `127.0.0.1`. |
  | TCP port | 5025 | The usual port for SCPI over a raw socket. |
  | Accept other hosts | off | Listen on every interface. There is no authentication: use it on trusted networks only. |
  | Local socket | off | See below for the path. |
  | Local socket name | default | A path (Unix) or pipe name (Windows). |
  | Largest data transfer | 64 MB | The largest block a query returns (`:DATA?`, `:DECoder<n>:DATA?`). |

  Changes apply when you press OK. Connections that are already open stay open.
- **Command line.** These turn the servers on for one run, without changing the saved settings:

  ```
  DSView --remote [PORT]            TCP server (the saved port, 5025 by default)
  DSView --remote-local[=NAME]      local socket
  DSView --remote-bind=ADDRESS      listen on ADDRESS instead of 127.0.0.1
  ```

  Started this way, DSView skips its start-up hints (the Document window and the driver note), since a script
  may run it where nobody can close them. If the port or socket is taken, most likely by another DSView, it
  prints a message and exits with code 2 before it opens a device, so it cannot take the analyser away from
  the instance that is already running.

When a server is listening, the title bar shows it, for example `DSView (Remote: 127.0.0.1:5025, dsview.sock)`.

The local socket is `$XDG_RUNTIME_DIR/dsview.sock` on Linux, or `/tmp/dsview-<uid>.sock` when that variable is
not set. On Windows it is the named pipe `\\.\pipe\dsview`. Only the user running DSView can connect to it.

## Connecting

pyvisa (with the pyvisa-py backend, or NI-VISA):

```python
import pyvisa

rm = pyvisa.ResourceManager("@py")
inst = rm.open_resource("TCPIP0::127.0.0.1::5025::SOCKET",
                        read_termination="\n", write_termination="\n", timeout=60000)
print(inst.query("*IDN?"))
```

VISA has no resource type for Unix sockets, so pyvisa needs the TCP server (or a `socat` bridge).

A plain socket:

```python
import socket

s = socket.create_connection(("127.0.0.1", 5025))          # or socket.AF_UNIX to the local socket
f = s.makefile("rb")
s.sendall(b"*IDN?\n")
print(f.readline().decode())
```

From a shell: `nc 127.0.0.1 5025`, or `socat - UNIX-CONNECT:$XDG_RUNTIME_DIR/dsview.sock`.

## A first script

With the demo device, choose its random pattern first (`:DEVice:OPTion PATTERN,"random"`): its protocol
patterns play a recording at a fixed sample rate.

```python
import json
import pyvisa

inst = pyvisa.ResourceManager("@py").open_resource(
    "TCPIP0::127.0.0.1::5025::SOCKET", read_termination="\n", write_termination="\n", timeout=60000)

inst.write(":SYSTem:MODE LOGIC")
inst.write(":ACQuire:SRATe 10MHZ;TIME 0.01")      # 10 MHz for 10 ms
inst.write(":TRIGger:CHANnel0 RISE")
inst.write(":SINGle")
inst.query("*OPC?")                                # waits for the capture

inst.write(":DATA:FORMat RAW;SOURce CHAN0,CHAN1")
pre = json.loads(inst.query(":DATA:PREamble?"))
data = inst.query_binary_values(":DATA?", datatype="B", container=bytes)

n = pre["samples"]
plane = (n + 7) // 8                               # bytes per channel
ch0 = data[:plane]
bits = [(ch0[k // 8] >> (k % 8)) & 1 for k in range(n)]

inst.write(':MMEMory:STORe:DATA "/tmp/capture.dsl"')
inst.query("*OPC?")                                # waits for the save
print(inst.query(":SYSTem:ERRor?"))                # 0,"No error"
```

## Conventions

**Syntax.**

- A command ends with a newline (`\n` or `\r\n`). Several can share a line, separated by `;`.
- Keywords have a short form (the upper-case letters) and a long form, in any case: `:ACQuire:SRATe`,
  `:ACQ:SRAT` and `:acq:srate` are the same. Keywords in brackets are optional: `:SYSTem:ERRor[:NEXT]?`.
- After a `;`, a header without a leading `:` continues the previous one's path: `:ACQ:SRAT 1E6;TIME 0.1`
  sets `:ACQ:TIME`.
- Only queries (ending in `?`) reply. A reply is one line, or one binary block followed by `\n`. Several
  queries on one line reply on one line, separated by `;`.

**Numbering.**

| Item | First | |
|---|---|---|
| Channels (`CHANnel<n>`, `CHAN<n>` parameters) | 0 | As on screen: CH0, CH1, … |
| Advanced trigger stages (`STAGe<n>`) | 0 | |
| Decoders (`DECoder<n>`), their layers and rows | 0 | Decoder 0 is the first one in the protocol dock. |
| Cursors (`CURSor<n>`) | 1 | As the GUI names them: Cursor1, … |
| Measure dock rows (`:MEASure:DISTance<n>`, `:MEASure:EDGE<n>`) | 1 | |
| DSO measurement slots (`:MEASure:SLOT<n>`) | 1 | Measure1 … Measure10 of the measurement bar. |
| Reference waveforms (`REFerence<n>`) | 1 | |

**Parameters.**

- Numbers: `10000000`, `1E7`, `#H989680`, or with a unit and multiplier: `10MHZ`, `100US`. As in SCPI, `M` means
  milli and `MA` means mega; `MHZ` is megahertz.
- Booleans: `ON`, `OFF`, `1`, `0`. Queries reply `1` or `0`.
- Choices: a mnemonic, in short or long form (`SINGle`, `SING`). Queries reply the short form.
- Strings: `"text"` or `'text'`; double a quote to include it (`"a""b"`). String replies are quoted the same
  way.
- Binary data: IEEE 488.2 definite-length blocks, `#<digits><length><bytes>`.
- Structured information (`:DATA:PREamble?`, `:SYSTem:DEVice:INFO?`, `:MEASure:HISTogram?`, `:FFT:PREamble?`,
  `:REFerence<n>:PREamble?`) is returned as one line of JSON.

## Waiting for completion

Some commands start work that finishes later: `:RUN`, `:SINGle`, saves and exports (`:MMEMory:STORe:…`),
`:MMEMory:LOAD:DATA`, `:DECoder<n>:APPLy`, `:CALibration:AUTO`, and the capture the demo device starts when you
choose one of its protocol patterns. Queries that build large replies (`:DATA?`, `:DECoder<n>:DATA?`,
`:SEARch:NEXT?`) also run in the background, and the connection waits for their reply before it reads the next
command.

- `*OPC?` replies `1` once everything this connection started has finished. A capture counts as finished when
  the decoders are done with its data too. Set the client timeout to cover the capture.
- `*WAI` holds this connection's later commands until then.
- `*OPC` sets bit 0 of the event status register when everything has finished; poll it with `*ESR?`.
- A run that goes on until `:STOP` (a DSO or ANALOG `:RUN`, LOGIC loop mode) counts as finished as soon as it
  has started. In repeat mode a capture counts as finished after one frame.
- A capture that fails (data overflow, hardware or USB error, not enough memory) ends what waits for it with
  an error instead of a message box. So does a capture that ends with no data although nobody stopped it,
  which is what happens when another program has taken the device.

## Errors and status

Set commands reply nothing; their errors go to the connection's error queue (32 entries). Read it with
`:SYSTem:ERRor?` (oldest first) or `:SYSTem:ERRor:ALL?`.

A query that fails gives no reply at all, as SCPI requires, so a client without a timeout waits forever. Always
set a timeout, and after one expires read `:SYSTem:ERRor:ALL?` to see why. Over a slow link (an SSH tunnel, for
example) the timeout has to cover the whole of a large `:DATA?` transfer; if that is too slow, save the capture
with `:MMEMory:STORe:DATA` and copy the file instead.

| Code | Meaning | Typical cause |
|---|---|---|
| -102 | Syntax error | |
| -104 | Data type error | A number where a string is needed, or the reverse. |
| -108 | Parameter not allowed | Too many parameters. |
| -109 | Missing parameter | |
| -113 | Undefined header | Unknown command, or a query form that does not exist. |
| -114 | Header suffix out of range | `:DECoder5:…` with three decoders, `:CHANnel20:…` on a 16-channel device. |
| -200 | Execution error | A GUI dialog is open (the message names it), DSView is busy reading or saving the capture for another command or client, or the capture failed. |
| -221 | Settings conflict | Not available in this mode, on this device, or while a capture runs. |
| -222 | Data out of range | Outside the allowed range, or below and above every listed value. |
| -223 | Too much data | Over the largest data transfer; see `remoteMaxBlockMB`. |
| -224 | Illegal parameter value | Not one of the allowed values. |
| -230 | Data corrupt or stale | No captured data yet. |
| -241 | Hardware missing | No device, or the device went away during a capture. |
| -250 | Mass storage error | The file could not be written. |
| -256 | File name not found | |
| -350 | Queue overflow | More than 32 errors were not read. |

`*ESR?` returns and clears the event status register (bit 0 operation complete, bit 2 query error, bit 4
execution error, bit 5 command error, bit 7 power on). `*STB?` bit 2 is set while the error queue holds an
entry. `*CLS` clears both. `*ESE` and `*SRE` hold masks; there is no service request over a socket.

## Working alongside the GUI

- The last change wins, whether it came from the GUI or a script, and both see it.
- While a dialog is open in the GUI, commands that change something fail with `-200` and the dialog's title;
  queries still work. Otherwise pressing OK in the dialog would overwrite the remote change.
  `:SYSTem:DIALog?` returns the open dialog's title and message, and `:SYSTem:DIALog:CLOSe` closes it as its
  Cancel or close button would, for a DSView whose screen nobody can see.
- While a client reads or saves the capture, other clients' changes fail with `-200` ("busy reading or saving
  the capture"), and the GUI is disabled, as during a save from the GUI.
- Controls the GUI greys out during a capture refuse remote changes too (`-221`).
- `:SYSTem:RWLock` disables the GUI's controls until `:SYSTem:LOCal`, `:SYSTem:REMote` or the locking
  connection closes. `:SYSTem:LOCal` works from any connection, so a second client can unlock a GUI that a
  stuck script locked.

## Command reference

`:SYSTem:HELP:HEADers?` lists every command form with its parameters, as a block with one line per form.

### IEEE 488.2 common commands

| Command | |
|---|---|
| `*IDN?` | `DreamSourceLab,<device>,0,DSView <version>` |
| `*RST` | Stop, and load the device's default profile, as File > Default does. The demo device has one for DSO mode only. |
| `*CLS`, `*ESE`, `*ESE?`, `*ESR?`, `*SRE`, `*SRE?`, `*STB?` | Status reporting, see above. |
| `*OPC`, `*OPC?`, `*WAI` | Completion, see above. |
| `*TST?` | Always `0`. |

### System, device and profiles

| Command | |
|---|---|
| `:SYSTem:ERRor[:NEXT]?`, `:SYSTem:ERRor:COUNt?`, `:SYSTem:ERRor:ALL?` | Error queue. |
| `:SYSTem:VERSion?` | SCPI version, `1999.0`. |
| `:SYSTem:HELP:HEADers?` | Every command form. |
| `:SYSTem:DEVice:LIST?` | Device names, quoted, in the device selector's order. |
| `:SYSTem:DEVice[:SELect] <index>[,FORCe]` / `?` | Select a device. Without `FORCE` it fails if the capture is not saved. |
| `:SYSTem:DEVice:INFO?` | JSON: `name`, `driver`, `kind` (`HARDWARE`, `DEMO` or `FILE`), `mode`, `modes`, and the device's limits. |
| `:SYSTem:MODE LOGic\|DSO\|ANALog` / `?` | Work mode. |
| `:SYSTem:SETup?` / `:SYSTem:SETup <block>` | The current setup as DSView's profile (`.dsc`) JSON, and applying one. |
| `:SYSTem:SETup:DEFault` | Load the default profile without stopping (`*RST` stops first). |
| `:SYSTem:DIALog?`, `:SYSTem:DIALog:CLOSe` | The open dialog's title and message (both `""` if none), and closing it as Cancel would. |
| `:MMEMory:STORe:SETup "<file>"`, `:MMEMory:LOAD:SETup "<file>"` | Save and load a profile. |
| `:MMEMory:LOAD:DATA "<file.dsl>"[,FORCe]` | Open a saved capture. |
| `:MMEMory:CDIRectory "<dir>"` / `?` | Directory for relative file names (default: home). |
| `:SYSTem:RWLock` / `?`, `:SYSTem:REMote`, `:SYSTem:LOCal` | GUI lock, see above. |
| `:SYSTem:LANGuage EN\|CN\|DE` / `?` | Language. |
| `:SYSTem:OPTion "<name>",<value>` / `? "<name>"` | Any application option, see below. |
| `:SYSTem:OPTion:LIST?`, `:SYSTem:OPTion:INFO? "<name>"` | The options, and one option's type and range. |

### Capture

| Command | |
|---|---|
| `:RUN`, `:SINGle`, `:STOP` | The Start, Single and Stop buttons. `:SINGle` is not available in ANALOG mode. |
| `:ACQuire:STATe?` | `STOP`, `WAIT` (waiting for the trigger), `RUN` or `SAVE`. |
| `:TRIGger:STATus?` | `STOP`, `WAIT` or `TD` (triggered). |
| `:ACQuire:PROGress?` | 0 to 100. |
| `:ACQuire:POINts:ACTual?` | Samples captured. |
| `:ACQuire:MODE SINGle\|REPeat\|LOOP` / `?`, `:ACQuire:REPeat:INTerval <s>` / `?` | Collect mode and repeat interval. |
| `:ACQuire:SRATe <Hz>` / `?`, `:ACQuire:SRATe:LIST?` | Sample rate. |
| `:ACQuire:TIME <s>` / `?`, `:ACQuire:TIME:LIST?` | Capture length as a duration (LOGIC, ANALOG). |
| `:ACQuire:POINts <n>` / `?`, `:ACQuire:POINts:LIST?` | Capture length in samples. |

The rate and the length take the values their drop-down lists offer. A value between two listed ones selects the
next larger one, so asking for 6 s where 5 s and 10 s are listed gives 10 s; the query returns what was set. A
value below or above every listed one is an error (`-222`): `10M` is 10 mHz in SCPI, not 10 MHz.

In stream mode a capture is refused (`-221`) while more channels are on than the channel mode allows
(`:DEVice:OPTion? CHMode` names it). Changing the operation or channel mode keeps the channels you chose, where
the driver would turn them all on; turn some off with `:CHANnel<n>:ENABle OFF` until the capture is allowed.
| `:ACQuire:RLE?` | Whether the selected length needs RLE compression. |
| `:TIMebase:SCALe <s/div>` / `?`, `:TIMebase:SCALe:LIST?` | DSO time base. |

### Captured data and files

| Command | |
|---|---|
| `:DATA:FORMat RAW\|CSV\|VCD` / `?` | Format of `:DATA?`. |
| `:DATA:SOURce ALL\|CHAN<n>{,CHAN<n>}` / `?` | Channels (RAW only; CSV and VCD take every enabled channel). |
| `:DATA:STARt <sample>`, `:DATA:STOP <sample>` / `?` | Sample range, stop exclusive, `0` = end. LOGIC only for CSV and VCD. |
| `:DATA:ORIGinal ON\|OFF` / `?` | LOGIC CSV keeps rows that repeat the previous one (the export dialog's Original/Compressed). |
| `:DATA:PREamble?` | JSON describing what `:DATA?` would return: `mode`, `samplerate`, `samples`, `start`, `trigger_pos`, `bytes`, `layout`, and per channel its scaling. |
| `:DATA:SIZE?` | Bytes `:DATA?` would return. |
| `:DATA[:DATA]?` | The data, as a block. |
| `:MMEMory:STORe:DATA "<file.dsl>"` | File > Save. In LOGIC mode it saves the `:DATA:STARt/STOP` range. |
| `:MMEMory:STORe:EXPort "<file>"[,CSV\|VCD\|GNUPlot\|SRZip]` | File > Export; the format follows the extension unless given. |
| `:MMEMory:STORe:IMAGe "<file>"`, `:HCOPy:DATA? [PNG\|JPEG\|BMP]` | Screenshot of the window, to a file (format from the extension, `.png` if none) or as a block. |

RAW layouts:

- **LOGIC.** For each selected channel in turn, `ceil(samples/8)` bytes; sample *k* is bit *k*%8 of byte
  *k*/8.
- **DSO.** For each channel, one byte per sample: `mV = (hw_offset - code) × mv_per_code`, both from the
  preamble.
- **ANALOG.** For each channel, the ADC codes: `value = (hw_offset - code) × units_per_code`, in the channel's
  mapped unit.

### Device options

`:DEVice:OPTion` reaches every option of the device's Options dialog, by the mnemonics `:DEVice:OPTion:LIST?`
returns for the current device and mode.

| Command | |
|---|---|
| `:DEVice:OPTion:LIST?` | Mnemonics, e.g. `OPMODE,THRESHOLD,FILTER,…`. |
| `:DEVice:OPTion:VALues? <option>` | Allowed values, or `min,max` for a number. |
| `:DEVice:OPTion <option>,<value>` / `? <option>` | Set or read one. Setting the value an option already has does nothing. `VTH` is rounded to 0.1 V, as in the dialog. |
| `:DEVice:KEYS?` | Every setting key the driver publishes, the command that sets it and its name in a profile. |

### Channels

| Command | Modes | |
|---|---|---|
| `:CHANnel:COUNt?`, `:CHANnel:LIST?` | all | |
| `:CHANnel<n>:ENABle ON\|OFF` / `?`, `:CHANnel:ENABle:ALL ON\|OFF` | all | |
| `:CHANnel<n>:LABel "<name>"` / `?` | LOGIC, ANALOG | |
| `:CHANnel<n>:COLor "#RRGGBB"` / `?` | all | |
| `:CHANnel<n>:ORDer <position>` / `?` | LOGIC | Position among the channels and decoders of the view. |
| `:CHANnel<n>:SCALe <V/div>` / `?`, `:CHANnel<n>:SCALe:LIST?` | DSO, ANALOG | |
| `:CHANnel<n>:COUPling DC\|AC\|GND` / `?` | DSO, ANALOG | |
| `:CHANnel<n>:PROBe 1\|10\|100` / `?` | DSO, ANALOG | |
| `:CHANnel<n>:ZERO <0..1>` / `?` | DSO, ANALOG | Zero position, as a fraction of the screen height. |
| `:CHANnel<n>:TRIGger:LEVel <0..1>` / `?` | DSO | |
| `:CHANnel<n>:AUTO` | DSO, hardware | The channel's AUTO button. |
| `:CHANnel<n>:MAP:DEFault ON\|OFF`, `:MAP:UNIT "<unit>"`, `:MAP:MIN`, `:MAP:MAX` | ANALOG | Unit mapping; set `:MAP:DEFault OFF` first. |

### Trigger

Logic analyzer (the trigger dock; set at capture start, as in the GUI):

| Command | |
|---|---|
| `:TRIGger:POSition <percent>` / `?`, `:TRIGger:POSition:MAX?` | Pre-trigger share of the capture. |
| `:TRIGger:TYPE SIMPle\|ADVanced\|SERial` / `?` | The trigger dock's three choices. Advanced and serial triggers need DSLogic hardware, not in stream mode (`-221` with the reason). |
| `:TRIGger:CHANnel<n> X\|RISE\|HIGH\|FALL\|LOW\|EDGE` / `?`, `:TRIGger:CHANnel:CLEar` | Simple trigger. |
| `:TRIGger:ADVanced:STAGes <1..16>` / `?` | Number of stages. |
| `:TRIGger:ADVanced:STAGe<n>:VALue0\|VALue1 "<pattern>"` / `?` | 16 characters of `X01RFC`, channel 15 first. `:EXT32` sets channels 16 to 31. |
| `:TRIGger:ADVanced:STAGe<n>:INVert0\|INVert1`, `:LOGic OR\|AND`, `:CONTiguous`, `:COUNt` | The rest of a stage. |
| `:TRIGger:SERial:STARt\|STOP\|CLOCk "<pattern>"` / `?` (and `:EXT32`) | Serial trigger conditions. |
| `:TRIGger:SERial:DATA:VALue "<bits>"`, `:DATA:CHANnel <n>`, `:DATA:BITS <1..16>` | Serial trigger data. |

Oscilloscope (the DSO trigger dock):

| Command | |
|---|---|
| `:TRIGger:SOURce AUTO\|CHAN0\|CHAN1\|AND\|OR` / `?`, `:TRIGger:SOURce:CHANnel <n>` / `?` | |
| `:TRIGger:SLOPe POSitive\|NEGative` / `?` | |
| `:TRIGger:HOLDoff <s>` / `?`, `:TRIGger:SENSitivity <0..15>` / `?` | |

The level is per channel: `:CHANnel<n>:TRIGger:LEVel`.

### Protocol decoders

| Command | |
|---|---|
| `:DECoder:CATalog?` | Decoder ids, as `:DECoder:ADD` takes them. |
| `:DECoder:ADD "<id>"`, `:DECoder<n>:DELete`, `:DECoder:CLEar` | The protocol dock. An id like `eeprom24xx` adds the whole stack (I²C, then the EEPROM decoder). |
| `:DECoder:COUNt?`, `:DECoder:LIST?` | The decoders, by the id they were added with. |
| `:DECoder<n>:LAYer:COUNt?`, `:DECoder<n>[:LAYer<n>]:ID?` | Layers of a stack; layer 0 is the bottom. |
| `:DECoder<n>[:LAYer<n>]:CHANnel:LIST?`, `:CHANnel:REQuired?` | Pins. |
| `:DECoder<n>[:LAYer<n>]:CHANnel "<pin>",<channel\|-1>` / `? "<pin>"` | Pin assignment. |
| `:DECoder<n>[:LAYer<n>]:OPTion:LIST?`, `:OPTion:VALues? "<option>"` | Options. |
| `:DECoder<n>[:LAYer<n>]:OPTion "<option>",<value>` / `? "<option>"` | |
| `:DECoder<n>:RANGe <start>,<end>` / `?` | Decode between cursors (cursor numbers, `0` = start or end of the data). |
| `:DECoder<n>:APPLy` | The options dialog's OK: applies the pin, option and range changes and decodes again. Until then they are staged, as in the dialog. |
| `:DECoder<n>:STATus?` | `RUN` or `IDLE`, progress %, number of annotations. |
| `:DECoder<n>:DATA? [<row>{,<row>}]` | The protocol list as CSV (`Id,Time[ns],<rows>`); rows by their position in `:ROW:LIST?`. Needs the capture stopped and the decoder finished. |
| `:MMEMory:STORe:DECoder<n> "<file>"` | The protocol list's export. |
| `:DECoder<n>:ROW:LIST?`, `:DECoder<n>:ROW<n>:SHOW`, `:DECoder<n>:LIST:ROW<n>:SHOW`, `:DECoder<n>[:LAYer<n>]:SHOW` | Rows shown in the view and in the protocol list. |
| `:DECoder<n>:LABel`, `:COLor`, `:ORDer`, `:FORMat HEX\|DEC\|OCT\|BIN\|ASCII` | Display of the trace. |

### Cursors, measurements and search

| Command | |
|---|---|
| `:CURSor:COUNt?`, `:CURSor:ADD <sample>`, `:CURSor:CLEar`, `:CURSor:SHOW ON\|OFF` / `?` | |
| `:CURSor<n>:POSition <sample>` / `?`, `:CURSor<n>:TIME?`, `:CURSor<n>:DELete`, `:CURSor<n>:GOTO` | |
| `:MEASure:DELTa? <c1>,<c2>` | Seconds and samples from cursor *c1* to *c2*. |
| `:MEASure:EDGes? CHAN<n>,<c1>,<c2>` | Rising, falling and total edges between two cursors (LOGIC). |
| `:MEASure:DISTance:ADD`, `:COUNt?`, `:MEASure:DISTance<n> <c1>,<c2>` / `?`, `:DELete` | The measure dock's time rows. |
| `:MEASure:EDGE:ADD`, `:COUNt?`, `:MEASure:EDGE<n> <c1>,<c2>,<channel>` / `?`, `:DELete` | The measure dock's edge rows. |
| `:MEASure:FLOat ON\|OFF` / `?` | Hover measurements. |
| `:MEASure:TYPEs?`, `:MEASure:VALue? <type>,CHAN<n>` | DSO measurements in SI units (`NaN` when not measurable). |
| `:MEASure:SLOT<n> <type>,CHAN<n>` / `?`, `:MEASure:SLOT<n>:CLEar` | The DSO measurement bar. |
| `:MEASure:HISTogram? CHAN<n>` | DSO value and period histograms, with jitter, as JSON. |
| `:MEASure:PHASe?\|DELay?\|SKEW? CHAN<a>,CHAN<b>` | DSO channel-to-channel measurement (degrees, seconds). |
| `:SEARch:CHANnel<n> X\|LOW\|HIGH\|RISE\|FALL\|EDGE` / `?`, `:SEARch:CLEar` | One channel's value in what the search finds (LOGIC): an event where all the channels set match at once. |
| `:SEARch:QUERy "<json>"` / `?` | The whole search, as the search bar's dialog edits it: states, alternatives, buses and conditions, see below. |
| `:SEARch:NEXT?`, `:SEARch:PREVious?` | First sample of the next or previous match from the search cursor, `-1` if none; the view moves to it. Needs the capture stopped. |

The search is described in [search.md](search.md). `:SEARch:QUERy` takes it in the JSON form that `.dsl` files
and profiles keep it in. Send it in single quotes, so its double quotes need no doubling; the reply is a SCPI
string, so its double quotes come doubled:

```python
# /RD falling while A (a Parallel decoder named "A") is 0x2100..0x213F, with a
# rising edge on channel 3 within 50 ns after it
query = {
    "find": "event",
    "patterns": [[{"channel": 7, "value": "F"}, {"bus": "A", "value": "0x2100..0x213F"}]],
    "conditions": [{"subject": "event", "patterns": [[{"channel": 3, "value": "R"}]],
                    "quantifier": "occurs", "window": "start", "from": "1sa", "to": "50ns"}],
}
inst.write(":SEARch:QUERy '%s'" % json.dumps(query))
sample = int(inst.query(":SEARch:NEXT?"))
query = json.loads(inst.query(":SEARch:QUERy?")[1:-1].replace('""', '"'))
```

`{"find": "state", ...}` finds stretches where the levels hold, with optional `"min_duration"` and
`"max_duration"`. A search is checked when it is set (`-224` with the reason), and against the sample rate and
the captured channels by `:SEARch:NEXT?` (`-221`). `:SEARch:CHANnel<n>` edits the first pattern of the search.

### Oscilloscope analysis

| Command | |
|---|---|
| `:MATH:ENABle`, `:MATH:OPERation`, `:MATH:SOURce1`, `:MATH:SOURce2`, `:MATH:WIDTh` | The math dialog. Pick both sources before enabling. |
| `:FFT:ENABle`, `:SOURce`, `:LENGth`, `:INTerval`, `:WINDow`, `:DCIGnore`, `:VIEW LINear\|DBV`, `:RANGe` | The FFT dialog; `:LIST?` forms give the allowed values. |
| `:FFT:PREamble?`, `:FFT:DATA?` | The spectrum: JSON with `bins` and `bin_hz`, then float64 little-endian magnitudes. |
| `:LISSajous:ENABle`, `:XSOurce`, `:YSOurce`, `:PERCent` | The Lissajous dialog. |
| `:REFerence:SAVE CHAN<n>`, `:REFerence:CLEar`, `:REFerence:COUNt?`, `:REFerence<n>:PREamble?`, `:REFerence<n>:DATA?` | Reference waveforms. |

### Calibration (DSCope hardware)

| Command | |
|---|---|
| `:CALibration:AUTO`, `:CALibration:AUTO:ABORt`, `:CALibration:AUTO:STATe?` | Auto calibration; `*OPC` waits for it. |
| `:CALibration:MANual ON\|OFF` / `?` | The manual calibration panel. |
| `:CALibration:MANual:CHANnel<n>:GAIN\|OFFSet\|COMPensation` / `?` | Its controls. |
| `:CALibration:SAVE`, `:CALibration:LOAD`, `:CALibration:DEFault` | Its buttons. |

### Display and application options

| Command | |
|---|---|
| `:DISPlay:THEMe DARK\|LIGHT\|LATTe\|FRAPpe` / `?` | |
| `:DISPlay:DOCK:TRIGger\|PROTocol\|MEASure\|SEARch ON\|OFF` / `?` | Dock buttons; each mode has its own set. |
| `:DISPlay:DSO:SPLit ON\|OFF` / `?` | One row per DSO channel. |
| `:DISPlay:TRACe:HEIGht <factor>` / `?` | Logic trace height (Ctrl+Shift+wheel). |
| `:DISPlay:VIEW:SCALe <s/pixel>` / `?`, `:SCALe:RANGe?`, `:DISPlay:VIEW:FIT` | Horizontal zoom (LOGIC, ANALOG; in DSO mode use `:TIMebase:SCALe`). |
| `:DISPlay:VIEW:OFFSet <s>` / `?`, `:DISPlay:VIEW:WIDTh?` | Horizontal scroll: the time at the left edge; the view's width in pixels. |

`:SYSTem:OPTion` reaches every application option, by the name it has in the configuration file. Each one is
saved, and applied the way its dialog applies it.

| Option | | Option | |
|---|---|---|---|
| `quickScroll` | bool | `logicSignalLineWidth` | 1..4 |
| `originalData` | bool | `logicChannelDivider`, `logicSnapVScroll`, `showTimeBar` | bool |
| `rulerTimeFromStart` | bool | `dsoSplitChannels` | bool |
| `toolbarIconSize` | 0 (the style's size) or 16..64 | `colorLogicHigh`, `colorLogicLow`, `fillLogicHigh` | bool |
| `showSamplePoints` | bool | `logicHighColor`, `logicLowColor` | colour `"#rrggbb"` |
| `cursorDeltaBand`, `cursorBandShade` | bool | `logicFillColor` | colour with alpha `"#aarrggbb"` |
| `ableSaveLog`, `appendLogMode` | bool | `dsoSignalLineWidth` | 1..4 |
| `logLevel` | 0..5 | `dsoPersistenceMs` | 0..10000 |
| `transDecoderDlg` | bool | `remoteTcpEnable`, `remoteBindAny`, `remoteLocalEnable` | bool |
| `trigPosDisplayInMid`, `displayProfileInBar` | bool | `remoteTcpPort` | 1..65535 |
| `swapBackBufferAlways`, `autoScrollLatestData` | bool | `remoteLocalName` | string |
| `verticalScrollIsZoom`, `antialias` | bool | `remoteMaxBlockMB` | 1..999 (a block header holds at most 9 length digits) |
| `fontSize` | depends on the platform | `showDocuments`, `showDriverHint` | bool |
| `traceHeightFactor` | 0.5..20 | `minDecoderFontWidthPercent`, `maxDecoderFontWidthPercent` | 25..250 |
| `rulerTimeUnits` | `TIME` or `SAMPles` | `decoderDynamicFontWidth`, `dontAskSaveOnExit` | bool |

A colour takes any form Qt reads, such as `"#ff8000"` or `"orange"`; `:SYSTem:OPTion:INFO?` gives `COLOR`, or
`COLOR,ALPHA` for one with an alpha channel. The floating measurement setting is `:MEASure:FLOat`.

Changing a `remote…` option restarts the servers once the command has replied; open connections stay open
unless both servers end up off.

## The control interface

DSView also has a control interface of its own, JSON-RPC on a local socket, for its `dsview-ctl` tool
(`--control`, `--headless`; see [control-interface.md](control-interface.md)). The two are independent and can
be on at once, in the same DSView. The control interface works in logic analyzer mode and can run DSView
without a window; this one covers every mode and every setting, with the window always open, and speaks a
protocol that lab tools already know.

## Not available remotely

| Setting | Why |
|---|---|
| Window size and position, dock and toolbar layout | Window layout, not a capture setting. Dock visibility is covered. |
| Renaming DSO channels | DSView finds a DSO channel's profile settings by its name, so a renamed channel no longer loads them. |
| Font families (`[FontOptions]` in the configuration file) | Not editable in the GUI either. |
| Last-used directories and export format | They only fill in file dialogs; remote commands take explicit paths. |
| Help menu, log file buttons, update check | Actions, not settings. |

## Tests

`tests/remote` holds a pytest suite that starts DSView with its demo device and checks the interface over TCP,
the local socket and pyvisa. See `tests/remote/conftest.py` for how to run it; CI runs it on every build.
