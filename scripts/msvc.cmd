@echo off
setlocal

if /i "%VSCMD_ARG_TGT_ARCH%"=="x64" if defined VCToolsInstallDir goto run

set "vswhere=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%vswhere%" goto missing

set "vs_install="
for /f "delims=" %%I in ('call "%vswhere%" -latest -products * -version "[17.0,18.0)" -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath') do set "vs_install=%%I"
if not defined vs_install goto missing

call "%vs_install%\Common7\Tools\VsDevCmd.bat" -no_logo -arch=x64 -host_arch=x64
if errorlevel 1 exit /b %errorlevel%

:run
%*
exit /b %errorlevel%

:missing
>&2 echo Visual Studio 2022 x64 C++ tools were not found. Install Desktop development with C++ and a Windows SDK.
exit /b 1
