# Installing the Emscripten SDK (emsdk)

Needed for the web builds. RhiForge's WebGPU web build needs **emsdk 4.0.10 or newer**.
You also need Git, CMake 3.20+, Ninja and Python 3. The first build downloads the WebGPU port (and
SDL3 if it is not in `external/`), so it needs internet.

## Windows (PowerShell)

```powershell
winget install Git.Git Kitware.CMake Ninja-build.Ninja Python.Python.3.12
```

Open a new terminal, then:

```powershell
git clone https://github.com/emscripten-core/emsdk.git C:\emsdk
C:\emsdk\emsdk.bat install latest
C:\emsdk\emsdk.bat activate latest
$env:EMSDK = 'C:\emsdk'
& "$env:EMSDK\upstream\emscripten\emcc.bat" --version
```

`$env:EMSDK` lasts for one terminal. To set it permanently: `setx EMSDK C:\emsdk`, then open a new
terminal. (`emsdk_env.bat` run from PowerShell cannot change the PowerShell environment.)

## macOS

```bash
xcode-select --install
brew install git cmake ninja python      # Homebrew: https://brew.sh
git clone https://github.com/emscripten-core/emsdk.git ~/emsdk
cd ~/emsdk
./emsdk install latest
./emsdk activate latest
source ./emsdk_env.sh
emcc --version
```

Permanent: `echo 'source "$HOME/emsdk/emsdk_env.sh"' >> ~/.zprofile`

## Linux

```bash
# Debian / Ubuntu
sudo apt update && sudo apt install git cmake ninja-build python3 xz-utils
# Fedora:  sudo dnf install git cmake ninja-build python3 xz
# Arch:    sudo pacman -S git cmake ninja python xz

git clone https://github.com/emscripten-core/emsdk.git ~/emsdk
cd ~/emsdk
./emsdk install latest
./emsdk activate latest
source ./emsdk_env.sh
emcc --version
```

Permanent: `echo 'source "$HOME/emsdk/emsdk_env.sh"' >> ~/.bashrc`

## Build RhiForge for the web (all systems)

With `EMSDK` set, from the RhiForge folder:

```
cmake --preset web-release
cmake --build --preset web-release
cmake --build build-web --target serve
```

Open http://localhost:8080/solar_system.html in a browser with WebGPU. Pages opened from `file://`
will not work.

## Update

In the emsdk folder: `git pull`, then `install latest` and `activate latest` again. Delete `build-web`.

## Problems

- **Toolchain file `/upstream/emscripten/...` not found:** `EMSDK` is not set. Set it, delete `build-web`, configure again.
- **Ninja not found:** install it (above) and open a new terminal.
- **Unknown port `emdawnwebgpu`:** emsdk is older than 4.0.10. Update it.
