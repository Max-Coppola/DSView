![DreamSourceLab Logo](DSView/icons/dsl_logo.svg)

# DSView with remote control

DSView is the desktop program for [DreamSourceLab](https://www.dreamsourcelab.com) instruments: the DSLogic
logic analyzers and the DSCope oscilloscopes. It is based on the [sigrok project](https://sigrok.org).

This repository is a fork of [Schildkroet/DSView](https://github.com/Schildkroet/DSView), which is itself a
fork of [DreamSourceLab/DSView](https://github.com/DreamSourceLab/DSView). It adds a **remote control
interface**: scripts and lab-automation tools can drive a running DSView over a socket, using standard SCPI
commands.

## Remote control

With remote control turned on, a program can do everything you would do with the mouse:

- start, stop and repeat captures, and wait for them to finish;
- change the sample rate, capture length, device options, channels, logic and oscilloscope triggers;
- add and configure protocol decoders, and read their results;
- place cursors, read measurements, search the capture for events and states;
- save captures, export them (CSV, VCD, …), save and load profiles, take screenshots;
- read the captured samples directly over the connection.

The window stays open the whole time and shows every change, so you can watch a script work, or use the GUI
alongside it.

It speaks SCPI (IEEE 488.2), the command language of most lab instruments, over TCP (port 5025) or a local
socket. That means [pyvisa](https://pyvisa.readthedocs.io) and similar tools work with it as they would with an
oscilloscope:

```python
import pyvisa

inst = pyvisa.ResourceManager("@py").open_resource(
    "TCPIP0::127.0.0.1::5025::SOCKET", read_termination="\n", write_termination="\n", timeout=60000)

inst.write(":ACQuire:SRATe 10MHZ;TIME 0.01")      # 10 MHz for 10 ms
inst.write(":TRIGger:CHANnel0 RISE")
inst.write(":SINGle")
inst.query("*OPC?")                                # wait for the capture
inst.write(':MMEMory:STORe:DATA "/tmp/capture.dsl"')
inst.query("*OPC?")                                # wait for the save
print(inst.query(":SYSTem:ERRor?"))                # 0,"No error"
```

Remote control is off by default. Turn it on in **Display > Options > Remote control**, or start DSView with
`--remote`. It only accepts connections from the same computer unless you allow other hosts.

The full guide and command reference is [doc/remote-control.md](doc/remote-control.md).

DSView from Schildkroet also has a control interface of its own: JSON-RPC on a local socket, for its
`dsview-ctl` tool, which can also run DSView without a window ([doc/control-interface.md](doc/control-interface.md)).
Both can be on at once. That one covers the logic analyzer; this one covers every mode and setting, and works
with tools that already speak SCPI.

## Other changes from upstream DSView

These come from [Schildkroet/DSView](https://github.com/Schildkroet/DSView), which this fork follows; its
README and [RELEASE_NOTES.md](RELEASE_NOTES.md) list them in full:

- **Oscilloscope:** value and period histograms with jitter statistics; phase, delay and skew between two
  channels; reference waveforms; more math operations; persistence; one row per channel; a demo oscilloscope
  device.
- **Logic analyzer:** event and state search with conditions ([doc/search.md](doc/search.md)); simple,
  advanced and serial triggers as three choices, and a parallel bus trigger; deleting data before or after a
  cursor; a time bar over the whole capture; colours for high and low levels; cursor bands.
- **Display:** trace height and font scaling, sample points, adjustable line width and channel dividers,
  Catppuccin Latte and Frappé themes, German translation, smoother scrolling on high-resolution mice and
  touchpads.
- **Platform:** Qt 6 (Qt 5 still builds), Wayland fixes, and continuous builds for Linux (`.deb`, AppImage)
  and Windows (zip and installer, which also installs the USB driver).
- **Protocol decoders:** 65C02, MCP230xx, TMP112, I3C, SMBus/PMBus, SENT, DShot and HDQ, and a faster JTAG
  decoder.

## Download

Builds of the latest `master` are on the [releases page](https://github.com/Max-Coppola/DSView/releases/tag/latest):
a portable zip and an installer for Windows (the installer also installs the USB driver), and a `.deb` and an
AppImage for Linux.

## Building

Linux (Debian or Ubuntu):

```sh
sudo apt-get install build-essential cmake pkg-config qt6-base-dev libqt6svg6-dev \
    libglib2.0-dev zlib1g-dev libusb-1.0-0-dev libboost-dev libfftw3-dev python3-dev libudev-dev
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
sudo cmake --install build
```

For Windows (MSYS2) and the packaging steps, see [.github/workflows/build.yml](.github/workflows/build.yml).
More details are in [INSTALL](INSTALL).

## Tests

`tests/remote` holds integration tests for the remote control interface. They start DSView with its demo
device, so no hardware is needed:

```sh
pip install pytest pyvisa pyvisa-py
DESTDIR=/tmp/dsview cmake --install build --prefix /usr
DSVIEW_BIN=/tmp/dsview/usr/bin/DSView python3 -m pytest tests/remote
```

## License

DSView is licensed under the GNU General Public License, version 3 or later. Some individual source files
are licensed under GPLv2+ or GPLv3+; the program as a whole is GPLv3+. See [COPYING](COPYING) and the
individual source files for the copyright holders.
