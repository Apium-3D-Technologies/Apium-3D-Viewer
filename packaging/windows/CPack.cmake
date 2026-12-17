set(CPACK_GENERATOR WIX)
set(CPACK_WIX_VERSION 4)
set(CPACK_WIX_UPGRADE_GUID "96D2BA07-B801-423D-AD18-DF0A591DA777")
set(CPACK_PACKAGE_VENDOR "Apium 3D Technologies GmbH")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Open and inspect 3D models")
set(CPACK_PACKAGE_INSTALL_DIRECTORY "Apium 3D Viewer")
set(CPACK_WIX_INSTALL_SCOPE perMachine)
if(CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "ARM64")
    set(CPACK_WIX_ARCHITECTURE arm64)
else()
    set(CPACK_WIX_ARCHITECTURE x64)
endif()
set(CPACK_WIX_PRODUCT_ICON "${PROJECT_SOURCE_DIR}/resources/icons/logo.ico")
set(CPACK_WIX_UI_BANNER "${CMAKE_CURRENT_LIST_DIR}/banner.bmp")
set(CPACK_WIX_UI_DIALOG "${CMAKE_CURRENT_LIST_DIR}/dialog.bmp")
set(CPACK_PACKAGE_EXECUTABLES "apium-3d-viewer" "${A3DV_APP_NAME}")
set(CPACK_CREATE_DESKTOP_LINKS "apium-3d-viewer")
set(INSTALLED_MODEL_PROG_ID "Apium3DViewer.InstalledModel")
set(model_types
    "obj|Wavefront OBJ"
    "stl|STL mesh"
    "3mf|3D Manufacturing Format"
    "stp|STEP model"
    "step|STEP model"
    "igs|IGES model"
    "iges|IGES model"
    "brep|Open CASCADE BREP model"
    "sat|ACIS model"
    "sab|ACIS model"
    "f3d|Autodesk Fusion model"
    "fbx|Autodesk FBX model"
    "glb|Binary glTF model"
    "gltf|glTF model"
    "ply|PLY mesh"
    "off|OFF mesh"
    "dae|COLLADA model"
    "stpz|Compressed STEP model"
    "stepz|Compressed STEP model"
    "dxf|DXF surface model"
    "3ds|3D Studio mesh")
set(viewer_command "&quot;[#CM_FP_bin.apium_3d_viewer.exe]&quot; &quot;%1&quot;")
set(viewer_icon "&quot;[#CM_FP_bin.apium_3d_viewer.exe]&quot;,0")
set(APPLICATION_FILE_ASSOCIATIONS "")
set(model_type_entries "")
foreach(model_type IN LISTS model_types)
    string(REPLACE "|" ";" model_type_pair "${model_type}")
    list(GET model_type_pair 0 extension)
    list(GET model_type_pair 1 description)
    set(prog_id "${INSTALLED_MODEL_PROG_ID}.${extension}")
    set(class_key "Software\\Classes\\${prog_id}")
    string(APPEND APPLICATION_FILE_ASSOCIATIONS
        "    <RegistryValue Root=\"HKLM\" Key=\"${class_key}\" Type=\"string\" Value=\"${description}\"/>\n"
        "    <RegistryValue Root=\"HKLM\" Key=\"${class_key}\\DefaultIcon\" Type=\"string\" Value=\"${viewer_icon}\"/>\n"
        "    <RegistryValue Root=\"HKLM\" Key=\"${class_key}\\shell\\open\\command\" Type=\"string\" Value=\"${viewer_command}\"/>\n"
        "    <RegistryValue Root=\"HKLM\" Key=\"Software\\Classes\\.${extension}\\OpenWithProgids\" Name=\"${prog_id}\" Type=\"string\" Value=\"\"/>\n"
        "    <RegistryValue Root=\"HKLM\" Key=\"Software\\Apium\\Apium3DViewer\\Capabilities\\FileAssociations\" Name=\".${extension}\" Type=\"string\" Value=\"${prog_id}\"/>\n")
    string(APPEND model_type_entries "    {L\".${extension}\", L\"${description}\"},\n")
endforeach()
file(CONFIGURE OUTPUT windows_model_types.hpp CONTENT [=[
#pragma once

namespace apium {

struct WindowsModelType {
    const wchar_t *extension;
    const wchar_t *description;
};

inline constexpr WindowsModelType windowsModelTypes[] = {
@model_type_entries@};
inline constexpr auto installedModelProgId = L"@INSTALLED_MODEL_PROG_ID@";

}
]=] @ONLY)
set(CPACK_WIX_PATCH_FILE "${PROJECT_BINARY_DIR}/file-associations.xml")
configure_file("${CMAKE_CURRENT_LIST_DIR}/file-associations.xml.in" "${CPACK_WIX_PATCH_FILE}" @ONLY)
configure_file("${PROJECT_SOURCE_DIR}/LICENSE" "${PROJECT_BINARY_DIR}/license.txt" COPYONLY)
set(CPACK_RESOURCE_FILE_LICENSE "${PROJECT_BINARY_DIR}/license.txt")
