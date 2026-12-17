![ApiumLogo](doc/resource/apium_logo.png?raw=true)

# Apium 3D Viewer
Preview CAD and mesh files on Windows, macOS, and Linux. Check dimensions and review parts before sharing a model or preparing it for 3D printing.

![](doc/resource/showcase.gif)


## Features
- Switch between Solid, Mesh, and X-ray views and show or hide individual parts
- Inspect cross-sections with a movable plane aligned to an axis or a selected face
- Compare two models with linked or independent cameras and shared display units for dimensioned files
- Navigate repeated parts with GPU instancing and off-screen culling. Adaptive resolution uses a smaller buffer for the initial preview, then keeps native resolution and full mesh detail while rotating, panning and zooming.
- Generate mesh edges in the background and enable studio lighting or 4× MSAA in Settings
- Measure lengths, distances, angles, and diameters with feature snapping on CAD and meshes
- Check bounding dimensions, surface area, volume, and mesh diagnostics
- Convert CAD or meshes to other mesh file formats (`.stl`, `.obj`, `.3mf`, `.glb`, `.gltf`, `.fbx`)
- Directly open files in supported slicers
- Support for SpaceMouse navigation (including legacy versions)
- [Translation](https://github.com/Apium-3D-Technologies/Apium-3D-Viewer/tree/main/resources/translation): 🇬🇧 English, 🇩🇪 German, 🇨🇳 Simplified Chinese, 🇮🇳 Hindi, 🇪🇸 Spanish, 🇫🇷 French, 🇸🇦 Arabic


## Supported File Formats
| Formats | Preview support |
| --- | --- |
| `.stl`, `.off` | Mesh geometry |
| `.obj` | Objects, groups, MTL colors and diffuse maps |
| `.3mf` | Build items, nested components, colors and 2D texture groups |
| `.fbx`, `.dae`, `.gltf`, `.glb`, `.3ds` | Static meshes, scene hierarchy, colors and basic diffuse or base-color textures |
| `.dxf` | Supported 3D faces and polygon meshes. Line-only drawings are unsupported. |
| `.ply` | Meshes with faces. Point clouds are unsupported. |
| `.step`, `.stp`, `.iges`, `.igs`, `.brep` | CAD geometry |
| `.stpz`, `.stepz`, `.step.zip`, `.stp.zip` | ZIP archives containing one STEP file up to 2 GiB |
| _`.sat`, `.sab`, `.f3d`_ | Limited support only |


Texture previews use the first UV channel and a single color map. External images must be in the model directory or a subdirectory. Missing or unsupported images fall back to surface colors. Animation, full PBR materials and texture export are unsupported.

For multi-plate 3MF projects, the parts tree groups build items by plate when `Metadata/model_settings.config` assigns every instance unambiguously. Other projects retain their original build hierarchy. Slicer profiles are not applied.

## Build and release
To build from source follow the guide for your operating system:
- [How to build Windows](doc/How%20to%20Build%20-%20Windows.md)
- [How to build macOS](doc/How%20to%20Build%20-%20macOS.md)
- [How to build Linux](doc/How%20to%20Build%20-%20Linux.md)

Maintainers can run [`task release`](packaging/README.md#github-releases) to
build, test, sign and push a new version for publication by GitHub Actions.

---


> [!TIP]
> For easy setup and workflow use [Task](https://taskfile.dev/docs/installation).
> 
> ```sh
> task setup
> task build
> ```


## License
`Apium-3D-Viewer` is licensed under the GNU General Public License, version 3 [(GPL-3.0-only)](LICENSE).

For  third-party notices and dependencies refer to the [NOTICE.md](doc/NOTICE.md).
