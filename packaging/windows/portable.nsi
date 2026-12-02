Unicode True
RequestExecutionLevel user
SilentInstall silent
SetCompressor /SOLID lzma

!include "FileFunc.nsh"
!include "LogicLib.nsh"

Name "Apium 3D Viewer"
OutFile "${OUTPUT}"
Icon "${ICON_FILE}"
VIProductVersion "${NUMERIC_VERSION}.0"
VIAddVersionKey /LANG=1033 "CompanyName" "Apium"
VIAddVersionKey /LANG=1033 "FileDescription" "Apium 3D Viewer"
VIAddVersionKey /LANG=1033 "FileVersion" "${NUMERIC_VERSION}"
VIAddVersionKey /LANG=1033 "ProductName" "Apium 3D Viewer"
VIAddVersionKey /LANG=1033 "ProductVersion" "${VERSION}"
VIAddVersionKey /LANG=1033 "LegalCopyright" "Apium"

Section
    GetFullPathName $0 "."
    ${GetParameters} $1
    InitPluginsDir
    SetOutPath "$PLUGINSDIR\viewer"
    File /r "${PAYLOAD}\*"
    SetOutPath "$0"
    ClearErrors
    ExecWait '"$PLUGINSDIR\viewer\bin\apium-3d-viewer.exe" $1' $2
    ${If} ${Errors}
        MessageBox MB_OK|MB_ICONSTOP "Apium 3D Viewer could not start."
        SetErrorLevel 1
    ${Else}
        SetErrorLevel $2
    ${EndIf}
SectionEnd
