# Build on macOS

## 1. Install the build tools

On an Apple Silicon Mac, install Xcode and open it once to complete setup. In
**Xcode > Settings > Locations**, select your Xcode installation under
**Command Line Tools**. [Xcode downloads](https://developer.apple.com/xcode/resources/)

Use Git from the Xcode toolchain and install CMake 3.30 or newer and Ninja on
`PATH`. With Homebrew, run `brew install cmake ninja`. [Homebrew](https://brew.sh/),
[CMake formula](https://formulae.brew.sh/formula/cmake), [Ninja formula](https://formulae.brew.sh/formula/ninja)

```sh
xcodebuild -version
git --version
cmake --version
ninja --version
python3 --version
```

## 2. Open the checkout

If you already cloned the repository, change to the directory that contains
`CMakePresets.json`. Otherwise, replace `REPOSITORY_URL` with the clone URL and
run the commands below from the parent directory.

```sh
git clone "REPOSITORY_URL" apium-3d-viewer
cd apium-3d-viewer
```

## 3. Build the dependencies

Run both commands from the checkout. The first downloads and bootstraps the
pinned vcpkg revision in `out/vcpkg`. The second builds or restores the
dependencies from `vcpkg.json` into `out/vcpkg-installed` and displays progress
from the build logs. The first run needs internet access and can take a while.

```sh
cmake -P scripts/setup.cmake
python3 scripts/build-deps.py
```

To follow a dependency build already running in another terminal, run
`python3 scripts/build-deps.py --watch` from the checkout.

## 4. Configure and build the viewer

The first command configures the release with the installed dependencies and
generates Ninja files in `out/build/macos-release`. The second compiles the
viewer and its test executable.

```sh
cmake --preset macos-release
cmake --build --preset macos-release
```

## 5. Test and launch the viewer

```sh
ctest --preset macos-release
open out/build/macos-release/apium-3d-viewer.app
```
