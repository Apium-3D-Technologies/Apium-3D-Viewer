![ApiumLogo](doc/resource/apium_logo.png?raw=true)

# Apium 3D Viewer
Preview CAD and mesh files on Windows, macOS, and Linux. Check dimensions and review parts before sharing a model or preparing it for 3D printing.

![](doc/resource/showcase.gif)


## Features
- Switch between Solid, Mesh, and X-ray views and show or hide individual parts.
- Inspect cross-sections with a movable plane aligned to an axis or a selected face.
- Compare two models with linked or independent cameras.
- Measure lengths, distances, angles, and diameters with feature snapping on CAD and meshes.
- Check bounding dimensions, surface area, volume, and mesh diagnostics.
- Estimate FFF print time, filament use, and cost for the visible parts. The viewer automatically selects the ApiumSlicer JSON estimation CLI or the standard CLI used by RC5. Both use a prepared 3MF and an Apium P400 T0 profile. Geometry estimates are also available without a compatible slicer or material preset.
- Export to common mesh formats or STEP for CAD models.
- Open files in supported slicers.
- Manage supported file associations from the viewer's Settings on Windows, macOS, and Linux.
- Support for SpaceMouse navigation (including legacy versions).
- Translation: 🇬🇧 English · 🇩🇪 German · 🇨🇳 Simplified Chinese · 🇮🇳 Hindi · 🇪🇸 Spanish · 🇫🇷 French · 🇸🇦 Arabic.


## Supported File Formats
| Formats | Preview support |
| --- | --- |
| `.stl`, `.off` | Mesh geometry |
| `.obj`, `.3mf` | Meshes and basic colors. No textures. |
| `.fbx`, `.dae`, `.gltf`, `.glb` | Static meshes and basic colors. No textures and animations. |
| `.ply` | Meshes with faces. Point clouds are unsupported. |
| `.step`, `.stp`, `.iges`, `.igs`, `.brep` | CAD geometry |
| _`.sat`, `.sab`, `.f3d`_ | Limited support only |


## Build
Pushing a tag in the form `vX.Y.Z` that matches `A3DV_VERSION` in
`version.inc` starts the [release build workflow](.github/workflows/release-build.yml).
It compiles native amd64 and arm64 builds for Windows, macOS, and Linux and
uploads each installed application as a GitHub Actions artifact. The workflow
can also be started manually from the Actions tab for a build check.
It reuses prebuilt vcpkg ports from the GitHub Actions cache for subsequent
builds on the same operating system and architecture.
The Windows arm64 viewer includes the upstream x64 `cadmpeg` helper, which
Windows 11 runs through x64 emulation.

To build from source follow the guide for your operating system:
- [How to build Windows](doc/How%20to%20Build%20-%20Windows.md)
- [How to build macOS](doc/How%20to%20Build%20-%20macOS.md)
- [How to build Linux](doc/How%20to%20Build%20-%20Linux.md)


---


> [!TIP]
> For easy setup and workflow use [Task](https://taskfile.dev/docs/installation).
> 
> ```sh
> task setup
> task build
> ```


## License
`Apium-3D-Viewer` is licensed under the GNU General Public License, version 3 [(GPL-3.0)](LICENSE).

For  third-party notices and dependencies refer to the [NOTICE.md](doc/NOTICE.md).
