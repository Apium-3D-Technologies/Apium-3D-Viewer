![ApiumLogo](/doc/resource/apium_logo.png?raw=true)

# Apium 3D Viewer

Open OBJ, STL, 3MF, and STEP models. Inspect meshes, sections, and two models side by side.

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
builds the release viewer. [Go Task installation](https://taskfile.dev/docs/installation)

```sh
task setup
task build
```

Use the test and launch commands in your platform guide after building. To
build and run the development preset with a model, use
`task dev -- "path/to/model.step"`. Add `--benchmark report.json` to the viewer
arguments to record local frame timings.

Keep the Go Task executable outside `out/`. Close the viewer and stop any
active builds before running `task clean` to remove `out/`, including vcpkg and
the installed dependencies.

## Package

Run `task bundle` to build a release package in `dist/`.

- Windows x64 needs WiX Toolset 4 and its matching `WixToolset.UI.wixext`.
  The output is `apium_3d_viewer_windows_x64.msi`.
- Apple Silicon needs Xcode. The output is `apium_3d_viewer_macos_arm64.dmg`.
- Ubuntu 24.04 x64 needs Snapcraft. The output is `apium_3d_viewer_linux_x64.snap`.
  Install it with `snap install --classic --dangerous dist/apium_3d_viewer_linux_x64.snap`.
  Start `spacenavd` for SpaceMouse support.

## License

[GPL-3.0-only](LICENSE). See [third-party notices](doc/NOTICE.md).
