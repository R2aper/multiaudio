# Multiaudio

**multiaudio** is a Windows TUI application that captures audio from the default output device and plays it simultaneously to multiple output devices.

It uses WASAPI loopback capture, maintains an independent ring buffer for each output, and includes live clock-drift correction to keep devices synchronized.

I wrote this because Windows 11 lacks a convenient way to duplicate audio to two Bluetooth devices.

![Demo](assets/demo.gif)

## Features

- Stream the default Windows playback device to multiple selected output devices
- Select devices interactively from a terminal UI
- Adjust volume and mute state for the source and each output
- Add or remove up to 700 ms of per-output delay
- Automatic ring-buffer control and playback clock correction
- Configurable base output buffer and terminal colors

## Requirements

- Windows with WASAPI support
- A terminal that supports ANSI escape sequences
- Clang or another C compiler toolchain targeting Windows
- Windows SDK libraries

The project uses these bundled Git submodules:

- [miniaudio](https://github.com/mackron/miniaudio) - WASAPI capture and playback
- [variation-ui](https://github.com/R2aper/variation-ui) - terminal UI
- [flag.h](https://github.com/tsoding/flag.h) - command-line flag parsing

> Thanks @tsoding

## Getting the source

Clone the repository and initialize all submodules:

```powershell
git clone --recurse-submodules <repository-url>
cd multiaudio
```

If the repository was cloned without submodules, initialize them separately:

```powershell
git submodule update --init --recursive
```

## Build

With Clang and the Windows SDK available, build from the repository root:

```powershell
clang -std=c11 -O2 main.c -o multiaudio.exe -lole32 -loleaut32 -lwinmm -lmmdevapi
```

The generated executable is `multiaudio.exe`.

## Run

```powershell
.\multiaudio.exe
```

## Controls

### Device selection

| Key | Action |
| --- | --- |
| `w` / `k` | Move up |
| `s` / `j` | Move down |
| `Space` | Select or deselect a device |
| `y` | Start playback to selected devices |
| `q` | Quit |

### Mixer

| Key | Action |
| --- | --- |
| `w` / `k` | Select previous item |
| `s` / `j` | Select next item |
| `a` / `d` | Decrease or increase volume by 5% |
| `m` | Toggle mute |
| `x` | Mute or unmute all devices |
| `,` / `.` | Decrease or increase per-output delay by 10 ms |
| `r` | Restore the item's original volume and mute state |
| `q` | Quit |

The first mixer row represents the source device. The remaining rows represent the selected output devices.

## Command-line options

```powershell
.\multiaudio.exe --help
```

| Option | Default | Description |
| --- | --- | --- |
| `--buffer-ms <value>` | `25` | Base reserve in milliseconds for each output buffer |
| `--color-fg <hex>` | `#89b4fa` | Foreground color |
| `--color-bg <hex>` | `#1e1d2d` | Background color |
| `--color-fg-current <hex>` | `#abe9b3` | Current-item foreground color |
| `--color-fg-selected <hex>` | `#f38ba8` | Selected/muted-item foreground color |
| `--help` | `false` | Show command-line help |


Lower buffer values reduce latency but increase the risk of dropouts or crackling. The application limits the reserve to 500 ms.
