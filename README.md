![ApiumLogo](/doc/resource/apium_logo.png?raw=true)

# Apium 3D Viewer

Open OBJ, STL, 3MF, STEP, FBX, GLB, and glTF models. Inspect meshes, sections, and two models side by side.

FBX and glTF load static triangle geometry, instancing, node transforms, and base
and vertex colors. Keep external buffers alongside a `.gltf` file. The viewer
displays the imported mesh geometry without textures, PBR shading, or animation.

Use **Export** in the toolbar to save the active model as STL, 3MF, OBJ, GLB,
self-contained glTF, or FBX. A loaded STEP model can also be saved as exact STEP,
including its assembly. Mesh exports from STEP include the visible parts.
Export uses the assigned document unit for unitless inputs and falls back to
millimeters when no unit is assigned.

## Build

Follow the guide for your platform to install the build tools, build the
dependencies from a fresh checkout, and run the viewer.
[Windows](doc/How%20to%20Build%20-%20Windows.md),
[macOS](doc/How%20to%20Build%20-%20macOS.md), or
[Linux](doc/How%20to%20Build%20-%20Linux.md).

With the platform's build tools installed, you can also build from the
repository root with Go Task. `task setup` runs `task deps` and configures the
host presets. `task deps` bootstraps vcpkg and builds or restores the
dependencies with live progress from the port logs. `task build`
builds the release viewer. The tasks download the pinned CMake release into
`out/tools` on first use and use its CMake, CTest, and CPack for subsequent runs.
A system CMake installation is optional. [Go Task installation](https://taskfile.dev/docs/installation)

```sh
task setup
task build
```

The same tasks select Windows x64, macOS Apple Silicon, or Linux x64 on the
current host. Host tools and application libraries use the same native vcpkg
triplet, so Qt does not need a separate host build.

Use `task test` to build and test the development preset, and `task dev` to
build and run it. To open a model, use
`task dev -- "path/to/model.step"`. Add `--benchmark report.json` to the viewer
arguments to record local frame timings.

Each configured preset writes `compile_commands.json` in its build directory
(`out/build/macos-dev`, `out/build/linux-dev`, or `out/build/windows-dev` for
development). Point your editor's C++ language server at that directory.

Keep the Go Task executable outside `out/`. Close the viewer and stop any
active builds before running `task clean` to remove `out/`, including the
downloaded CMake tools, vcpkg, and installed dependencies.

## Package

Run `task bundle` to build a release package in `dist/`.

- Windows x64 needs WiX Toolset 4 and its matching `WixToolset.UI.wixext`.
  The output is `apium_3d_viewer_windows_x64.msi`.
- Apple Silicon needs the Xcode Command Line Tools. The output is `apium_3d_viewer_macos_arm64.dmg`.
- Ubuntu 24.04 x64 needs Snapcraft. The output is `apium_3d_viewer_linux_x64.snap`.
  Install it with `snap install --classic --dangerous dist/apium_3d_viewer_linux_x64.snap`.
  Start `spacenavd` for SpaceMouse support.

## License

[GPL-3.0-only](LICENSE). See [third-party notices](doc/NOTICE.md).
