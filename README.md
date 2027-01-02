# SWVK

SWVK is a `d3d9.dll` for the 64-bit Windows client of Star Wars: The Old Republic. It
translates the game's Direct3D 9 calls to Vulkan. It is a rebuild of the Direct3D 9 part of
[DXVK](https://github.com/doitsujin/dxvk), restyled and tuned for this one game.

This is an unofficial project. It is not affiliated with or endorsed by Broadsword, Electronic
Arts, Lucasfilm or the DXVK project. It contains no game files.

## What it does

- Steadier frame times than the game's own Direct3D 9 path, with higher 1 % and 0.1 % lows.
- No shader compile stutter after the first launch: pipelines are remembered between sessions,
  and a list of the game's known pipelines is built into the DLL.
- The game's own graphics options stay in control: anisotropic filtering and
  anti-aliasing are what the menu says. More filtering and DLAA are options, see below.
- Multisample anti-aliasing that matches Microsoft's Direct3D 9, which is the reference for
  the picture.
- Much shorter reloads when a graphics option is changed.

## Requirements

- Windows 10 or 11, 64-bit.
- The DirectX 9 client of the game. The DirectX 12 preview client is not affected.
- A graphics card and drivers that support Vulkan 1.3. Development and testing so far were on one
  NVIDIA card; other vendors have not been tested.

## Installing

1. Close the game and the launcher.
2. Download `swvk-vX.Y.Z-win64.zip` from the
   [releases](https://github.com/Schuldakt/swvk/releases) and check it against the
   `.sha256` file if you so desire.
3. Copy `d3d9.dll` into the folder that contains `swtor.exe` (the `retailclient` folder of
   the game's installation).
4. Start the game. The first launch compiles shaders, so the first loading screen takes
   longer than usual.

To uninstall, delete that `d3d9.dll`. The caches are in `%LOCALAPPDATA%\swvk` and can be
deleted too.

Use it at your own risk. A replaced system DLL in a game folder is something the game's terms
of service or its launcher's file check may object to; a repair of the game installation
will remove the file.

## Configuration

Nothing needs to be configured. Options can be set in a file `swvk.conf` next to `swtor.exe`,
or in the file that the environment variable `SWVK_CONFIG_FILE` names:

| Option | Default | Meaning |
| --- | --- | --- |
| `d3d9.samplerAnisotropy` | `0` | Least anisotropic filtering for all textures, for example `16`. `0` leaves it to the game's own option. |
| `d3d9.releaseBufferCopies` | `True` | Frees the system-memory copy of static buffers while they are not locked. |
| `swvk.keepUnusedLibraries` | `False` | Keeps the compiled form of shaders the game created but has not drawn with. Uses more memory. |
| `d3d9.dlaa` | `Auto` | DLAA in place of the game's anti-aliasing, see below. `Auto` is on if `nvngx_dlss.dll` is there. `False` turns it off although the file is there. |
| `swvk.dlaaPreset` | `default` | The DLSS model. `default` lets the game's anti-aliasing option choose it, see below. `J`, `K`, `L` or `M` is used at every level except Off. |
| `swvk.ngxPath` | empty | Folder of `nvngx_dlss.dll`, if it is not next to `swtor.exe`. |

**To turn DLAA on, copy `nvngx_dlss.dll` next to `swtor.exe`.** Nothing else is needed.
To turn it off, delete the file or set `d3d9.dlaa = False`. DLAA requires a NVIDIA RTX
graphics card; if does work (for whatever reason), the DLL defaults to normal anti-aliasing.
The file is not included here: it is NVIDIA's, and it is in [NVIDIA's DLSS repository](https://github.com/NVIDIA/DLSS) under
`lib/Windows_x86_64/rel`. The anti-aliasing option in the game's menu selects the model, also while the game runs:

| In the game | DLAA |
| --- | --- |
| Off | off |
| Medium | preset K, the fastest |
| High | preset M |
| Very High | preset M |

The FXAA that the game adds at Medium and Very High is left out while there is DLAA.

Environment variables for diagnosis:

| Variable | Meaning |
| --- | --- |
| `SWVK_LOG_PATH` | Folder for `swtor_d3d9.log`. **Without it, no log file is written.** The log of the session before is kept as `.1`. |
| `SWVK_LOG_LEVEL` | `trace`, `debug`, `info` (default), `warn`, `error` or `none`. |
| `SWVK_FRAME_LOG` | File that receives one line of timings per frame. It grows quickly. |
| `SWVK_HITCH_LOG` | File that receives the frames that took too long, and why. `tools/swtor/analyze_hitches.py` summarizes it. |
| `SWVK_MEMORY_REPORT` | Seconds between memory reports in the log. |

## Reporting a problem

SWVK does not write logs unless you ask for one. To write logs set `SWVK_LOG_PATH` to a folder, reproduce the problem and
attach `swtor_d3d9.log` produced by the DLL. Be sure to read the log before you post it: it names your graphics card and driver, but should not contain anything else about you, or your system.

## Building

The project is built on Windows only, with Clang, the Windows SDK and Microsoft's standard
library. You need CMake 4.4 or newer, Ninja and LLVM 22 or newer:

```sh
winget install Kitware.CMake Ninja-build.Ninja LLVM.LLVM
git clone --recurse-submodules https://github.com/Schuldakt/swvk.git
cd swvk
cmake --preset dev -DCMAKE_BUILD_TYPE=Release
cmake --build --preset dev
ctest --preset dev
```

The DLL is `build/src/d3d9/d3d9.dll`. The tests under the label `gpu` run on the machine's
own Vulkan driver and skip themselves where there is none.

## License and credits

SWVK is under the zlib/libpng license; see [LICENSE](LICENSE). It is a modified version of
[DXVK](https://github.com/doitsujin/dxvk) by Philip Rebohle, Joshua Ashton and its other
contributors, and its shader translation is a modified version of
[dxbc-spirv](https://github.com/doitsujin/dxbc-spirv). Problems with SWVK are not problems of
DXVK: do not report them there.

This software contains source code provided by NVIDIA Corporation. The NVIDIA DLSS SDK is
not part of this repository: `NVIDIADLSS` is a git submodule that points to
[NVIDIA's repository](https://github.com/NVIDIA/DLSS), and the SDK is under NVIDIA's own
license there, not under the license of this project.
