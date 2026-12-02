# Distribution packages

Run `task bundle` from the checkout on the target operating system. It writes
versioned packages to `dist/`, using `A3DV_VERSION` from `version.inc`. Select
individual formats with `task bundle -- FORMAT`, for example `task bundle -- dmg`.

| Build host | Format argument | Output |
| --- | --- | --- |
| Windows x64 | `exe` | Portable executable |
| Windows x64 | `msi` | Windows Installer package |
| macOS Apple Silicon | `app` | Application bundle |
| macOS Apple Silicon | `dmg` | Disk image with the app and an Applications shortcut |
| Linux x86-64 | `appimage` | Executable AppImage |
| Linux x86-64 | `snap` | Classic Snap package |

The desktop packages use the release presets and bundle Qt and the viewer's
third-party libraries. The packages use the `bin`, `lib`, and `share` install
directories. All packages include the native cadmpeg executable alongside the
viewer.
CMake downloads the pinned release archive for the target platform and verifies
its SHA-256 checksum. To configure offline, pass the matching archive with
`-DAPIUM_CADMPEG_ARCHIVE=/path/to/archive`.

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

Run `task bundle -- msi` to build only the MSI. File types are managed in the
viewer after installation, not in the installer. The viewer offers its file
association settings on first launch and from its Settings page. On Windows,
the switches add or remove the viewer from **Open with**. Windows requires the
user to choose actual defaults in **Default apps**; the viewer links to that
page and remembers the prior handler to help restore it.

Sign the finished `.exe` and `.msi` with your Authenticode certificate for public
releases. Test both on a clean Windows machine, including opening a model from
a path with spaces and launching the MSI-installed viewer from the Start menu.

## macOS

The viewer uses Launch Services to set and restore per-user defaults for the
file types declared in its app bundle. Extensions that resolve to the same
system content type share one default handler.

Follow the [macOS build guide](../doc/How%20to%20Build%20-%20macOS.md). The
release preset targets macOS 13 and later on Apple Silicon. Local builds use
ad hoc signing. Set `APIUM_MACOS_SIGN_IDENTITY` to your Developer ID Application
identity before running `task bundle` to sign both the app and the disk image.

For public distribution, submit the signed DMG with
`xcrun notarytool submit <dmg> --keychain-profile <profile> --wait` and attach its
ticket with `xcrun stapler staple <dmg>`. To distribute the `.app` independently,
submit it in a ZIP made with `ditto -c -k --keepParent`, staple the ticket to the
app itself, then recreate the ZIP. [Apple notarization workflow](https://developer.apple.com/documentation/security/customizing-the-notarization-workflow/)

## Linux

The viewer uses `xdg-mime` to set and restore per-user defaults. It creates a
per-user desktop entry when needed, including for AppImage builds. Install the
MIME definitions with the package for reliable file type detection.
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
