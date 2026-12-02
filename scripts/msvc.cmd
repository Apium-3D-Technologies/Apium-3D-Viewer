@echo off
setlocal

if /i "%PROCESSOR_ARCHITECTURE%"=="ARM64" (set "target_arch=arm64") else (set "target_arch=x64")
if /i "%VSCMD_ARG_TGT_ARCH%"=="%target_arch%" if defined VCToolsInstallDir goto run

set "vswhere=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%vswhere%" goto missing

set "vs_install="
for /f "delims=" %%I in ('call "%vswhere%" -latest -products * -version "[17.0,19.0)" -property installationPath') do set "vs_install=%%I"
if not defined vs_install goto missing

call "%vs_install%\Common7\Tools\VsDevCmd.bat" -no_logo -arch=%target_arch% -host_arch=%target_arch%
if errorlevel 1 exit /b %errorlevel%

:run
%*
exit /b %errorlevel%

:missing
>&2 echo Visual Studio C++ tools were not found. Install Desktop development with C++ and a Windows SDK.
exit /b 1
