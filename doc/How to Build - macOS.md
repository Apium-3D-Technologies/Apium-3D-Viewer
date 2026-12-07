# Build on macOS

## 1. Install the build tools

On an Apple Silicon Mac, install the Xcode Command Line Tools with
`xcode-select --install`. If you use the full Xcode installation instead, open
it once to complete setup, then select it in **Xcode > Settings > Locations >
Command Line Tools**. [Xcode downloads](https://developer.apple.com/xcode/resources/)

Use Git from the Xcode toolchain and install the other build tools with
[Homebrew](https://brew.sh/).
Install [Rustup](https://rustup.rs/) to build the bundled cadmpeg converter.

```sh
brew install ninja pkgconf autoconf autoconf-archive automake libtool \
  python go-task
```

```sh
xcode-select -p
clang++ --version
git --version
ninja --version
python3 --version
task --version
cargo --version
```

The project downloads its own CMake on first use.

## 2. Open the checkout

If you already cloned the repository, change to the directory that contains
`CMakePresets.json`. Otherwise, replace `REPOSITORY_URL` with the clone URL and
run the commands below from the parent directory.

```sh
git clone "REPOSITORY_URL" apium-3d-viewer
cd apium-3d-viewer
```

## 3. Build the dependencies

Run `task setup` from the checkout. It bootstraps vcpkg, builds or restores
the dependencies with live progress, and configures the macOS presets. The
first run needs internet access and can take a while.

```sh
task setup
```

To follow a dependency build already running in another terminal, run
`python3 scripts/build-deps.py --watch` from the checkout.

## 4. Configure and build the viewer

`task build` configures and compiles the release in `out/build/macos-release`.

```sh
task build
```

## 5. Test and launch the viewer

```sh
python3 scripts/cmake-tool.py ctest --preset macos-release
open "out/build/macos-release/Apium 3D Viewer.app"
```
