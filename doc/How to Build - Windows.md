# Build on Windows

## Prerequisite
- [Visual Studio 2022](https://learn.microsoft.com/en-us/visualstudio/install/use-command-line-parameters-to-install-visual-studio#download-the-visual-studio-bootstrapper) with the **Desktop development with C++** workload and a Windows SDK
- [Git](https://git-scm.com/downloads/win)
- [CMake 3.30](https://cmake.org/download/)
- [Ninja](https://github.com/ninja-build/ninja/releases)
- [Python 3](https://www.python.org/downloads/windows/) available as `python` on `PATH`

`task setup`, `task build`, and `task dev` load the x64 toolchain automatically.
For manual CMake commands, open **x64 Native Tools Command Prompt for VS 2022**
or **Developer PowerShell for VS 2022** with the x64 toolchain loaded. Check
that `where.exe cl` resolves to the Visual Studio compiler.

## 3. Build the dependencies
Run both commands from the checkout. The first bootstraps the pinned vcpkg
revision. The second builds or restores the dependencies from `vcpkg.json`
into `out/vcpkg-installed` and displays progress from the build logs. The
first run needs internet access and can take a while.

```bat
cmake -P scripts/setup.cmake
python scripts/build-deps.py
```

To follow a dependency build already running in another terminal, run
`python scripts/build-deps.py --watch` from the checkout.


## 4. Configure and build the viewer
The first command configures the release with the installed dependencies and
generates Ninja files in `out/build/windows-release`. The second compiles the
viewer and its test executable.

```bat
cmake --preset windows-release
cmake --build --preset windows-release
```

If an earlier configuration selected MinGW, regenerate the affected preset.
The following commands also work in a regular PowerShell. Use
`windows-release` instead to regenerate the release preset. CMake reuses the
dependencies in `out/vcpkg-installed`.

```powershell
.\scripts\msvc.cmd cmake --fresh --preset windows-dev
task dev
```
