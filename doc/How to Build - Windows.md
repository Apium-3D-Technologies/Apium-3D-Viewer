# Build on Windows

## Prerequisite
- [Visual Studio 2022](https://learn.microsoft.com/en-us/visualstudio/install/use-command-line-parameters-to-install-visual-studio#download-the-visual-studio-bootstrapper) with the **Desktop development with C++** workload and a Windows SDK
- [Git](https://git-scm.com/downloads/win)
- [Ninja](https://github.com/ninja-build/ninja/releases)
- [Python 3](https://www.python.org/downloads/windows/) available as `python` on `PATH`
- [Rustup](https://rustup.rs/) with `cargo` on `PATH` for the bundled cadmpeg converter
- [Go Task](https://taskfile.dev/docs/installation) and `curl.exe` on `PATH`

`task setup`, `task build`, and `task dev` load the x64 toolchain automatically.
The project downloads its own CMake on first use.

## 3. Build the dependencies
Run `task setup` from the checkout. It bootstraps vcpkg, builds or restores
the dependencies with live progress, and configures the Windows presets. The
first run needs internet access and can take a while.

```bat
task setup
```

To follow a dependency build already running in another terminal, run
`python scripts/build-deps.py --watch` from the checkout.


## 4. Configure and build the viewer
`task build` configures and compiles the release in `out/build/windows-release`.

```bat
task build
```

If an earlier configuration selected MinGW, regenerate the affected preset.
The following commands also work in a regular PowerShell. Use
`windows-release` instead to regenerate the release preset. CMake reuses the
dependencies in `out/vcpkg-installed`.

```powershell
.\scripts\msvc.cmd python scripts/cmake-tool.py cmake --fresh --preset windows-dev
task dev
```
