![ApiumLogo](doc/resource/apium_logo.png?raw=true)

# Apium 3D Viewer
Open and inspect 3D models, create sections, and compare two models side by side.

Preview CAD and mesh files on Windows, macOS, and Linux.
Check dimensions and review parts before sharing a model or preparing it for 3D printing.

![](docs/preview.gif)


## Features
- Switch between Solid, Mesh, and X-ray views and show or hide individual parts.
- Inspect cross-sections with a movable plane aligned to an axis or a selected face.
- Compare two models with linked or independent cameras.
- Measure lengths, distances, angles, and diameters with feature snapping on CAD and meshes. Use a three-point circle on rounded surfaces and set measurement units and precision independently in Compare.
- Check bounding dimensions, surface area, volume, and mesh diagnostics.
- Export to common mesh formats or STEP for CAD models. Open files in supported slicers.
- Navigate with the mouse or a SpaceMouse.


## Supported File Formats
| Formats | Preview support |
| --- | --- |
| `.stl`, `.off` | Mesh geometry |
| `.obj`, `.3mf` | Meshes and basic colors. No textures. |
| `.fbx`, `.dae`, `.gltf`, `.glb` | Static meshes and basic colors. No textures and animations. |
| `.ply` | Meshes with faces. Point clouds are unsupported. |
| `.step`, `.stp`, `.iges`, `.igs`, `.brep` | CAD geometry |
| _`.sat`, `.sab`, `.f3d`_ | *Limited support* |


## Build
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
