# Build on Linux

## 1. Install the build tools

This guide uses Ubuntu 24.04 x64. Install [Go Task](https://taskfile.dev/docs/installation)
and the build tools below. The project downloads its own CMake on first use.
Install [Rustup](https://rustup.rs/) to build the bundled cadmpeg converter.

Install the compiler, build tools, and development libraries for Qt's X11,
Wayland, OpenGL, and Vulkan support. [Qt for Linux requirements](https://doc.qt.io/qt-6/linux-requirements.html)

```sh
sudo apt update
sudo apt install build-essential git ninja-build curl zip unzip tar \
  pkg-config autoconf autoconf-archive automake libtool python3 patchelf \
  libgl1-mesa-dev libegl1-mesa-dev \
  libglu1-mesa-dev libx11-dev libx11-xcb-dev libxext-dev libxfixes-dev \
  libxrender-dev libxrandr-dev libxi-dev libxkbcommon-dev libxkbcommon-x11-dev \
  libxcb1-dev libxcb-cursor-dev libxcb-glx0-dev libxcb-icccm4-dev \
  libxcb-image0-dev libxcb-keysyms1-dev libxcb-randr0-dev libxcb-render0-dev \
  libxcb-render-util0-dev libxcb-shape0-dev libxcb-shm0-dev libxcb-sync-dev \
  libxcb-util-dev libxcb-xfixes0-dev libxcb-xkb-dev libwayland-dev \
  wayland-protocols libvulkan-dev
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

Run `task setup` from the checkout. It bootstraps vcpkg, builds or restores
the dependencies with live progress, and configures the Linux presets. The
first run needs internet access and can take a while.

```sh
task setup
```

To follow a dependency build already running in another terminal, run
`python3 scripts/build-deps.py --watch` from the checkout.

## 4. Configure and build the viewer

`task build` configures and compiles the release in `out/build/linux-release`.

```sh
task build
```

## 5. Test and launch the viewer

```sh
python3 scripts/cmake-tool.py ctest --preset linux-release
./out/build/linux-release/apium-3d-viewer
```

The system file picker uses the desktop's XDG portal. Install `xdg-desktop-portal`
and a backend with file chooser support for your session, such as
`xdg-desktop-portal-gtk` or `xdg-desktop-portal-kde`.

Start `spacenavd` to use a SpaceMouse.
