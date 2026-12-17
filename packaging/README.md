# Distribution packages

Run `task bundle` from the checkout on the target operating system. It writes
versioned packages to `dist/`, using `A3DV_VERSION` from `version.inc`. Select
individual formats with `task bundle -- FORMAT`, for example `task bundle -- dmg`.

| Build host | Format argument | Output |
| --- | --- | --- |
| Windows amd64 or arm64 | `exe` | Portable executable |
| Windows amd64 or arm64 | `msi` | Windows Installer package |
| macOS Intel or Apple Silicon | `app` | Application bundle |
| macOS Intel or Apple Silicon | `dmg` | Disk image with the app and an Applications shortcut |
| Linux x86-64 | `appimage` | Executable AppImage |
| Linux amd64 or arm64 | `snap` | Classic Snap package |

The desktop packages use the release presets and bundle Qt and the viewer's
third-party libraries. The packages use the `bin`, `lib`, and `share` install
directories. All packages include the native cadmpeg executable alongside the
viewer.
CMake verifies the pinned cadmpeg source tarball, applies the
[tracked ACIS patch](../cmake/cadmpeg/exactcur.patch), and builds the converter
with the upstream Rust toolchain and lockfile. Install [Rustup](https://rustup.rs/)
before configuring. When targeting a different architecture, install its Rust
standard library for the toolchain pinned in the cadmpeg source.

To configure with a local copy of the source tarball, pass
`-DAPIUM_CADMPEG_ARCHIVE=/path/to/cadmpeg-source.tar.gz`. An offline build also
needs the Rust toolchain and the locked Cargo dependencies in the local cache.

## GitHub releases

In **Settings → General → Releases**, enable **Release immutability**. Add the
Actions repository secret `RELEASE_SETTINGS_TOKEN` with a fine-grained GitHub
token scoped to this repository and **Administration: read**. GitHub requires
that permission to read the immutability setting. The workflow publishes with
its own `GITHUB_TOKEN` after confirming the setting is enabled.
[GitHub immutability setup](https://docs.github.com/en/code-security/how-tos/secure-your-supply-chain/establish-provenance-and-integrity/prevent-release-changes)

Run the following command on the branch you want to release. Start with a
clean checkout, a configured Git signing key and push access to `origin`.

```sh
task release
```

The task runs `task build` and `task test`, including the graphical model
smoke test. Enter a stable version (`X.Y.Z` or `vX.Y.Z`) newer than the one in
`version.inc`. **Submitting the version starts the release.** The task checks
for an existing tag locally and at every push destination of `origin`, updates
both version fields and signs the commit and tag. It pushes the current branch
and `vX.Y.Z` atomically per destination. The tag starts the GitHub workflow
that builds and publishes the packages.

If tagging or pushing fails, the release commit stays local. Check the tag and
each destination before retrying the push. The workflow requires the exact
commit subject `Apium-3D-Viewer X.Y.Z`.

The release contains six packages named
`apium_3d_viewer_<version>_<platform>_<architecture>.<extension>`. It also
contains `checkson.json`, which maps each package filename to its SHA-256
digest. GitHub's signed release attestation covers all seven uploaded files.
Verify the release or an individual download with GitHub CLI:

```sh
gh release verify v1.0.2 -R Apium-3D-Technologies/Apium-3D-Viewer
gh release verify-asset v1.0.2 apium_3d_viewer_1.0.2_windows_arm64.msi -R Apium-3D-Technologies/Apium-3D-Viewer
```

The GitHub attestation verifies the published downloads. Authenticode, Apple
notarization, and Snap Store assertions use separate signing credentials.

### Reusing dependency builds

The release matrix stores native binaries as OCI artifacts under
`ghcr.io/apium-3d-technologies/apium-3d-viewer-deps`. Each runner and target
triplet has its own tags. ORAS transfers the files directly on Windows, macOS
and Linux. No Docker daemon is required.

- `vcpkg-v1-<runner>-<triplet>` contains one ZIP layer per installed package.
  vcpkg selects compatible packages by ABI, so adding a dependency can reuse
  the rest of the snapshot. Compiler or port changes may require a rebuild.
- `cadmpeg-v1-<runner>-<triplet>-<hash>` contains the executable and license.
  The hash covers the pinned source and Rust build recipe, patches and CMake
  presets. A hit skips the source download and Cargo build.

Changes to dependency inputs on `main` automatically warm the cache. To do
this manually, run **Release builds** on `main` with **cache_only** selected.
Select **rebuild_dependencies** as well to replace suspect binaries from
source. Builds for the same platform queue behind each other so a release
can reuse a cache being prepared on `main`.

The workflow uses `GITHUB_TOKEN` with `packages: write`. The organization
must allow package creation. For an existing package, check that the viewer
repository has write access under **Manage Actions access** in its settings.
Only the default branch and validated release pushes update GHCR. A missing
snapshot falls back to the previous Actions cache for vcpkg, then to source.
If configuration or the vcpkg upload fails on `main`, the workflow saves
available archives in Actions. Re-run the failed jobs to recover those
archives even when GHCR still contains an older snapshot. Selecting
**rebuild_dependencies** bypasses both caches.
Cache publication errors fail a cache-only run and allow a release build
to continue. Check the GHCR restore and publish steps for reuse counts.

## Windows

Follow the [Windows build guide](../doc/How%20to%20Build%20-%20Windows.md).
For the portable executable, install Unicode NSIS 3 and put `makensis.exe` on
`PATH` or set `MAKENSIS` to its full path. The launcher extracts the application
to a temporary directory, forwards file arguments, and cleans up when it exits.
It runs without administrator rights. [NSIS scripting reference](https://nsis.sourceforge.io/Docs/Chapter4.html)

For the MSI, install the .NET SDK and WiX 4 with its matching UI extension. Ensure
the .NET global tools directory is on `PATH`. [CPack WiX documentation](https://cmake.org/cmake/help/latest/cpack_gen/wix.html)

```powershell
dotnet tool install --global wix --version 4.0.6
wix extension add --global WixToolset.UI.wixext/4.0.6
task bundle
```

Run `task bundle -- msi` to build only the MSI. The installer creates shortcuts
on the desktop and in the Start menu and registers all supported model types
in **Open with**. Windows Installer owns these registry entries and removes them
on uninstall. Choose **Windows Default apps** from the viewer's file association
dialog to set or change defaults in Windows. Portable builds can register
individual types or use **Enable all** in the dialog. [Microsoft's Default apps settings guide](https://learn.microsoft.com/en-us/windows/apps/develop/launch/launch-default-apps-settings)

Sign the finished `.exe` and `.msi` with your Authenticode certificate for public
releases. Test both on a clean Windows machine, including opening a model from
a path with spaces and launching the MSI-installed viewer from both shortcuts.

## macOS

The DMG contains `Apium 3D Viewer.app`. Drag it to Applications and eject the
disk image. If an earlier `apium-3d-viewer.app` is still in Applications, move
that copy out of Applications to keep Finder and Spotlight on the installed
bundle you intend to use.

The viewer uses `NSWorkspace` to set and restore per-user defaults for the
file types declared in its app bundle. macOS handles any confirmation prompts
for individual file types. Extensions that resolve to the same system content
type share one default handler.

**Disable all** restores available previous apps. When a previous app is
unavailable, the dialog lists the affected extensions. NSWorkspace requires an
installed app for each change. To remove Apium as a handler without selecting
another app, quit the viewer, remove all copies of its app bundle in Finder,
and eject any mounted Apium disk images. Finder can still open the files with
another installed app that supports the type.
[Apple's uninstallation guide](https://support.apple.com/en-us/102610)

Follow the [macOS build guide](../doc/How%20to%20Build%20-%20macOS.md). The
release preset targets macOS 13 and later. Packages use ad hoc signing by
default. Set `APIUM_MACOS_SIGN_IDENTITY` to your Developer ID Application
identity before running `task bundle` to sign both the app and the disk image.

For public distribution, submit the signed DMG with
`xcrun notarytool submit <dmg> --keychain-profile <profile> --wait` and attach its
ticket with `xcrun stapler staple <dmg>`. To distribute the `.app` independently,
submit it in a ZIP made with `ditto -c -k --keepParent`, staple the ticket to the
app itself, then recreate the ZIP. [Apple notarization workflow](https://developer.apple.com/documentation/security/customizing-the-notarization-workflow/)

## Linux

The viewer uses `xdg-mime` to set and restore per-user defaults after
confirmation. The Snap uses the desktop entry installed by snapd. Other
Linux builds can create a per-user desktop entry, including for AppImage
builds. Install the MIME definitions with the package for reliable file type detection.
Extensions that share a MIME type, such as `.step` and `.stp`, share one switch
state and default handler.

Build on Ubuntu 24.04 x86-64 following the
[Linux build guide](../doc/How%20to%20Build%20-%20Linux.md). Put `appimagetool` on
`PATH` or set `APPIMAGETOOL` to its executable path. `appimagetool` can download
its embedded runtime at build time. Set `APPIMAGETOOL_RUNTIME_FILE` to use a
downloaded runtime. [AppImage tooling](https://github.com/AppImage/appimagetool)

The AppImage uses the host's glibc, graphics drivers, and desktop libraries.
Test it on the oldest distribution you intend to support. On the target
machine, make it executable with `chmod +x`. On systems without FUSE, start it
with `--appimage-extract-and-run`.

For Snap, install Snapcraft with a configured build provider. `task bundle -- snap`
creates a clean source tree, renders `linux/snapcraft.yaml` with the release
version, and builds against `core24`. To install a local test build, run
`sudo snap install --dangerous --classic <file.snap>`. Classic confinement
supports desktop file access. Snap Store publication requires classic
confinement approval. For the stable channel, set the recipe's grade to
`stable`. [Classic confinement](https://ubuntu.com/docs/snapcraft/latest/how-to/crafting/enable-classic-confinement/)
