# Build from source

Clone with submodules:

```sh
git clone --recursive https://github.com/Mohammedazif/porthole.git
# or, in an existing clone:
git submodule update --init --recursive
```

## Linux

On Ubuntu, Linux Mint or Debian:

```sh
sudo ./scripts/install-deps-linux.sh
cmake --preset release
cmake --build --preset release
ctest --preset release
./build/release/src/porthole
```

Build a `.deb` package with `cpack --config build/release/CPackConfig.cmake -B out/linux`.

## Windows

1. Install [MSYS2](https://www.msys2.org) and open an **MSYS2 UCRT64** terminal.
2. Install the [.NET 10 SDK](https://dotnet.microsoft.com/download/dotnet/10.0), then reopen the terminal. It builds the Bluetooth helper. People who run Porthole don't need .NET.
3. Install the dependencies and build:

```sh
./scripts/install-deps-msys2.sh
cmake --preset windows-release
cmake --build --preset windows-release
ctest --preset windows-release
./build/windows-release/src/porthole.exe
```

To check that the PC's Bluetooth adapter can act as a mouse and keyboard, close Porthole and run this in PowerShell:

```powershell
.\build\windows-release\src\ble-winrt\porthole-ble-winrt.exe --probe
```

See the [Bluetooth helper guide](../helpers/ble-winrt/README.md) for details.

### Packages

Install the Windows packaging dependencies in the UCRT64 terminal.

```sh
pacman -S --needed zstd mingw-w64-ucrt-x86_64-tesseract-ocr mingw-w64-ucrt-x86_64-tesseract-data-eng
```

From a clean, committed tree, `bash scripts/package-windows.sh` creates the portable folder and its matching sources. The CI workflow builds the Setup file from that folder with Inno Setup (`packaging/windows/porthole.iss`). To make a single-file portable launcher, see [scripts/portable-windows](../scripts/portable-windows/README.md).

## Build presets

| Preset | Builds |
|---|---|
| `debug`, `release` | Linux, everything |
| `windows-release` | Windows, everything (MSYS2 UCRT64) |
| `debug-no-airplay`, `release-no-airplay` | CLI without the screen receiver. Requires a C compiler, CMake, Ninja, and OpenSSL development libraries |

## Source layout

```
src/            Windows and Linux app
  airplay/      screen receiver
  audio/        sound playback
  broadcast/    screen sharing from the iPhone app
  control/      keyboard, shortcuts, pointer and scrolling
  core/         settings, logging and the encrypted link to the iPhone app
  files/        file transfers, clipboard and File Explorer integration
  hid/          Bluetooth mouse and keyboard reports
  media/        screenshots, recordings and Screen snip
  security/     device allow list
  session/      connection check and saved iPhones
  ui/           window, settings and help
  video/        decoding and picture handling
helpers/        Bluetooth helpers for Linux (ble-bluez) and Windows (ble-winrt)
packaging/      Windows Setup and File Explorer integration
tests/          unit tests (ctest)
cmake/          build helpers
scripts/        dependency installers and packaging
third_party/    UxPlay (git submodule)
branding/       logo and app icons
```
