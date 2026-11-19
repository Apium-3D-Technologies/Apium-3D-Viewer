# Build on Linux

## 1. Install the build tools

This guide uses Ubuntu 24.04 x64 and CMake 3.30 or newer. If you need to install
or upgrade CMake, add Kitware's APT repository using its Ubuntu Noble
instructions before running the commands below. [Kitware APT repository](https://apt.kitware.com/)

Install the compiler, build tools, and development libraries for Qt's X11,
Wayland, OpenGL, and Vulkan support. [Qt for Linux requirements](https://doc.qt.io/qt-6/linux-requirements.html)

```sh
sudo apt update
sudo apt install build-essential git cmake ninja-build curl zip unzip tar \
  pkg-config autoconf automake libtool python3 libgl1-mesa-dev libegl1-mesa-dev \
  libglu1-mesa-dev libx11-dev libx11-xcb-dev libxext-dev libxfixes-dev \
  libxrender-dev libxrandr-dev libxi-dev libxkbcommon-dev libxkbcommon-x11-dev \
  libxcb1-dev libxcb-cursor-dev libxcb-glx0-dev libxcb-icccm4-dev \
  libxcb-image0-dev libxcb-keysyms1-dev libxcb-randr0-dev libxcb-render0-dev \
  libxcb-render-util0-dev libxcb-shape0-dev libxcb-shm0-dev libxcb-sync-dev \
  libxcb-util-dev libxcb-xfixes0-dev libxcb-xkb-dev libwayland-dev \
  wayland-protocols libvulkan-dev
cmake --version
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
generates Ninja files in `out/build/linux-release`. The second compiles the
viewer and its test executable.

```sh
cmake --preset linux-release
cmake --build --preset linux-release
```

## 5. Test and launch the viewer

```sh
ctest --preset linux-release
./out/build/linux-release/apium-3d-viewer
```

Start `spacenavd` to use a SpaceMouse.
