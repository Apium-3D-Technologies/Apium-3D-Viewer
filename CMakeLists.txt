cmake_minimum_required(VERSION 3.30)
include(version.inc)
project(Apium3DViewer VERSION ${A3DV_NUMERIC_VERSION} LANGUAGES CXX)
if(WIN32 AND VCPKG_TARGET_TRIPLET MATCHES "^(x64|arm64)-windows$" AND NOT MSVC)
    message(FATAL_ERROR
        "The Windows vcpkg dependencies require an MSVC-compatible compiler. "
        "Open a matching Native Tools Command Prompt and rerun configuration with --fresh.")
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
if(WIN32)
    enable_language(RC)
    add_compile_definitions(NOMINMAX _USE_MATH_DEFINES)
endif()
if(MSVC)
    add_compile_options(/utf-8)
endif()
include(CTest)
include(GNUInstallDirs)
if(APPLE)
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 20)
    set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
    # Prefer the native SDK frameworks over optional XQuartz libraries.
    set(CMAKE_FIND_FRAMEWORK FIRST)
    # macdeployqt deploys the libraries and Qt plugins together.
    set(VCPKG_APPLOCAL_DEPS OFF)
endif()
find_package(Qt6 6.11.2 EXACT REQUIRED COMPONENTS Core Gui GuiPrivate Widgets Svg ShaderTools LinguistTools)
if(NOT QT_FEATURE_harfbuzz)
    message(FATAL_ERROR "Qt must include HarfBuzz to render Devanagari text.")
endif()
find_package(OpenCASCADE CONFIG REQUIRED)
find_package(lib3mf CONFIG REQUIRED)
find_package(fast-obj CONFIG REQUIRED)
find_package(assimp CONFIG REQUIRED)
find_package(libzip CONFIG REQUIRED)
qt_standard_project_setup()
add_library(apium_model STATIC src/model.cpp src/import.cpp src/measure.cpp src/export.cpp src/face_targets.cpp
    src/cost_estimator.cpp)
target_include_directories(apium_model PUBLIC src PRIVATE ${OpenCASCADE_INCLUDE_DIR})
target_link_libraries(apium_model PUBLIC Qt6::Gui PRIVATE lib3mf::lib3mf fast-obj::fast-obj assimp::assimp libzip::zip
    TKDESTEP TKDEIGES TKDESTL TKXCAF TKMesh TKGeomAlgo TKTopAlgo TKBRep TKBO TKGeomBase TKMath TKernel)

add_library(apium_viewer STATIC
    src/window.cpp src/window_ui.cpp src/overlays.cpp src/viewport.cpp src/spacemouse.cpp src/slicer.cpp
    src/cost_estimator_panel.cpp src/cost_estimator_slicer.cpp)
target_link_libraries(apium_viewer PUBLIC apium_model Qt6::Widgets PRIVATE Qt6::GuiPrivate Qt6::Svg)
if(WIN32)
    target_sources(apium_viewer PRIVATE src/file_associations.cpp)
    target_include_directories(apium_viewer PRIVATE "${PROJECT_BINARY_DIR}")
    target_link_libraries(apium_viewer PRIVATE Advapi32 Ole32 Shell32 Uuid Version)
elseif(APPLE)
    target_sources(apium_viewer PRIVATE src/file_associations_mac.mm)
    target_link_libraries(apium_viewer PRIVATE "-framework AppKit" "-framework UniformTypeIdentifiers")
else()
    target_sources(apium_viewer PRIVATE src/file_associations_linux.cpp)
endif()
qt_add_executable(apium-3d-viewer WIN32 MACOSX_BUNDLE src/main.cpp)
target_compile_definitions(apium-3d-viewer PRIVATE A3DV_VERSION="${A3DV_VERSION}")
target_link_libraries(apium-3d-viewer PRIVATE apium_viewer Qt6::Svg)
include(cmake/cadmpeg.cmake)
set(cadmpeg_stamp "${CMAKE_CURRENT_BINARY_DIR}/cadmpeg-$<CONFIG>.stamp")
add_custom_target(apium-cadmpeg
    DEPENDS "${cadmpeg_program}"
    BYPRODUCTS "${cadmpeg_stamp}"
    COMMAND "${CMAKE_COMMAND}"
        "-Dsource=${cadmpeg_program}"
        "-Ddestination=$<TARGET_FILE_DIR:apium-3d-viewer>/cadmpeg${CMAKE_EXECUTABLE_SUFFIX}"
        "-Dstamp=${cadmpeg_stamp}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/stage-cadmpeg.cmake"
    VERBATIM)
add_dependencies(apium-3d-viewer apium-cadmpeg)
if(APPLE)
    # macdeployqt re-signs cadmpeg in place. Relink only when staging changed it.
    set_property(TARGET apium-3d-viewer APPEND PROPERTY LINK_DEPENDS "${cadmpeg_stamp}")
endif()
if(WIN32)
    configure_file(packaging/windows/apium-3d-viewer.rc.in apium-3d-viewer.rc @ONLY)
    target_sources(apium-3d-viewer PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/apium-3d-viewer.rc")
    set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/apium-3d-viewer.rc" PROPERTIES
        OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/resources/icons/logo.ico")
endif()
if(WIN32 AND TARGET Qt6::QWindowsIntegrationPlugin)
    get_target_property(qwindows_type Qt6::QWindowsIntegrationPlugin TYPE)
    if(qwindows_type STREQUAL "MODULE_LIBRARY")
        set(platform_plugin_dir "$<TARGET_FILE_DIR:apium-3d-viewer>/platforms")
        add_custom_target(apium-windows-platform-plugin
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${platform_plugin_dir}"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "$<TARGET_FILE:Qt6::QWindowsIntegrationPlugin>" "${platform_plugin_dir}"
            VERBATIM)
        add_dependencies(apium-3d-viewer apium-windows-platform-plugin)
    endif()
endif()
if(APPLE)
    find_package(hidapi CONFIG REQUIRED)
    target_link_libraries(apium_viewer PRIVATE hidapi::hidapi "-framework CoreServices")
    target_sources(apium-3d-viewer PRIVATE resources/icons/logo.icns)
    set_source_files_properties(resources/icons/logo.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    set_target_properties(apium-3d-viewer PROPERTIES
        OUTPUT_NAME "${A3DV_APP_NAME}"
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/packaging/macos/Info.plist.in"
        MACOSX_BUNDLE_ICON_FILE logo.icns
        MACOSX_BUNDLE_GUI_IDENTIFIER org.apium.Viewer
        MACOSX_BUNDLE_BUNDLE_NAME "${A3DV_APP_NAME}"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
        MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
        BUILD_RPATH "@executable_path/../Frameworks")
    add_custom_command(TARGET apium-3d-viewer POST_BUILD
        COMMAND Qt6::macdeployqt "$<TARGET_BUNDLE_DIR:apium-3d-viewer>"
            -no-strip -always-overwrite
        COMMENT "Deploying Qt frameworks and plugins into the macOS app"
        VERBATIM)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(X11 REQUIRED)
    find_path(SPNAV_INCLUDE_DIR spnav.h REQUIRED)
    find_library(SPNAV_LIBRARY spnav REQUIRED)
    target_include_directories(apium_viewer PRIVATE "${SPNAV_INCLUDE_DIR}")
    target_link_libraries(apium_viewer PRIVATE "${SPNAV_LIBRARY}" X11::X11)
    set_target_properties(apium-3d-viewer PROPERTIES INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}")
endif()
set(viewer_shader_options)
if(WIN32)
    find_program(APIUM_FXC fxc)
    if(APIUM_FXC)
        list(APPEND viewer_shader_options PRECOMPILE)
    endif()
endif()
qt_add_shaders(apium_viewer viewer_shaders ${viewer_shader_options}
    PREFIX "/shaders" BASE "resources/shaders"
    FILES resources/shaders/model.vert resources/shaders/instanced.vert resources/shaders/model.frag resources/shaders/highlight.vert)
qt_add_resources(apium-3d-viewer viewer_icons
    PREFIX "/icons" BASE "resources/icons"
    FILES resources/icons/logo.svg)
qt_add_resources(apium-3d-viewer viewer_fonts
    PREFIX "/fonts" BASE "resources/fonts"
    FILES resources/fonts/NotoSansDevanagariUI-Regular.ttf resources/fonts/OFL-NotoSansDevanagariUI.txt)
qt_add_resources(apium_viewer slicer_icons
    PREFIX "/icons" BASE "resources/icons"
    FILES resources/icons/slicer.png resources/icons/slicer-dev.png)
qt_add_resources(apium_viewer cost_icons
    PREFIX "/icons" BASE "resources/icons"
    FILES resources/icons/shell-minus.svg resources/icons/shell-plus.svg)
qt_add_translations(apium_viewer
    TS_FILES resources/translation/apium_de.ts resources/translation/apium_zh_CN.ts
             resources/translation/apium_hi.ts resources/translation/apium_es.ts
             resources/translation/apium_fr.ts resources/translation/apium_ar.ts
    RESOURCE_PREFIX "/i18n")

add_executable(apium-showcase EXCLUDE_FROM_ALL scripts/showcase.cpp)
target_link_libraries(apium-showcase PRIVATE apium_viewer)
if(TARGET apium-windows-platform-plugin)
    add_dependencies(apium-showcase apium-windows-platform-plugin)
endif()

if(BUILD_TESTING)
    add_executable(apium-model-tests tests/model_test.cpp)
    target_include_directories(apium-model-tests PRIVATE ${OpenCASCADE_INCLUDE_DIR})
    target_link_libraries(apium-model-tests PRIVATE apium_model lib3mf::lib3mf libzip::zip TKPrim)
    add_test(NAME model COMMAND apium-model-tests)
    add_dependencies(apium-model-tests apium-cadmpeg)
    add_test(NAME model-cadmpeg-exactcur COMMAND "${CMAKE_COMMAND}" -E env
        "APIUM_CADMPEG_EXECUTABLE=$<TARGET_FILE_DIR:apium-3d-viewer>/cadmpeg${CMAKE_EXECUTABLE_SUFFIX}"
        "$<TARGET_FILE:apium-model-tests>" --load-performance
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/acis-exactcur.sat")
    add_executable(apium-cost-estimator-tests tests/cost_estimator_test.cpp)
    target_link_libraries(apium-cost-estimator-tests PRIVATE apium_model)
    add_test(NAME cost-estimator COMMAND apium-cost-estimator-tests)
    add_executable(apium-viewer-tests tests/viewer_test.cpp)
    target_include_directories(apium-viewer-tests PRIVATE ${OpenCASCADE_INCLUDE_DIR})
    target_link_libraries(apium-viewer-tests PRIVATE apium_viewer lib3mf::lib3mf TKPrim)
    add_test(NAME viewer COMMAND apium-viewer-tests -platform minimal)
    add_test(NAME viewer-surface COMMAND apium-viewer-tests -platform minimal --surface)
    add_test(NAME viewer-resolution COMMAND apium-viewer-tests -platform minimal --resolution)
    add_test(NAME viewer-custom-slicers COMMAND apium-viewer-tests -platform minimal --custom-slicers)
    add_test(NAME viewer-file-associations COMMAND apium-viewer-tests -platform minimal --file-associations)
    add_test(NAME viewer-background-stats COMMAND apium-viewer-tests -platform minimal --background-stats)
    add_test(NAME viewer-cost-estimator COMMAND apium-viewer-tests -platform minimal --cost-estimator)
    if(WIN32 AND TARGET Qt6::QMinimalIntegrationPlugin)
        get_target_property(qminimal_type Qt6::QMinimalIntegrationPlugin TYPE)
        if(qminimal_type STREQUAL "MODULE_LIBRARY")
            set_tests_properties(viewer viewer-surface viewer-resolution viewer-custom-slicers viewer-file-associations
                viewer-background-stats viewer-cost-estimator PROPERTIES
                ENVIRONMENT "QT_QPA_PLATFORM_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::QMinimalIntegrationPlugin>")
        endif()
    endif()
    add_executable(apium-model-smoke tests/model_smoke.cpp)
    target_link_libraries(apium-model-smoke PRIVATE apium_viewer)
endif()

set(viewer_install_data "${CMAKE_INSTALL_DATADIR}/apium-3d-viewer")
if(APPLE)
    set(viewer_install_data "$<TARGET_BUNDLE_DIR_NAME:apium-3d-viewer>/Contents/Resources")
    # macdeployqt has already rewritten the build bundle's load paths.
    install(DIRECTORY "$<TARGET_BUNDLE_DIR:apium-3d-viewer>" DESTINATION . USE_SOURCE_PERMISSIONS)
else()
    install(TARGETS apium-3d-viewer
        RUNTIME_DEPENDENCY_SET viewer_dependencies
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
    install(PROGRAMS "${cadmpeg_program}" DESTINATION "${CMAKE_INSTALL_BINDIR}")
endif()
set(cadmpeg_license_destination "${viewer_install_data}/licenses/cadmpeg")
install(FILES "${cadmpeg_source_dir}/LICENSE" DESTINATION "${cadmpeg_license_destination}")
install(FILES "${cadmpeg_source_dir}/NOTICE" DESTINATION "${cadmpeg_license_destination}" OPTIONAL)
install(FILES LICENSE doc/NOTICE.md DESTINATION "${viewer_install_data}")
install(FILES resources/fonts/OFL-NotoSansDevanagariUI.txt DESTINATION "${viewer_install_data}/licenses")
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    install(FILES packaging/linux/apium-3d-viewer.desktop DESTINATION "${CMAKE_INSTALL_DATADIR}/applications")
    install(FILES packaging/linux/apium-3d-viewer.xml DESTINATION "${CMAKE_INSTALL_DATADIR}/mime/packages")
    install(FILES resources/icons/logo.svg
        DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps" RENAME apium-3d-viewer.svg)
    install(FILES packaging/linux/apium-3d-viewer.png
        DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/256x256/apps")
endif()
if(NOT APPLE)
    if(POLICY CMP0207)
        cmake_policy(SET CMP0207 NEW)
    endif()
    install(RUNTIME_DEPENDENCY_SET viewer_dependencies
        PRE_EXCLUDE_REGEXES "^api-ms-" "^ext-ms-"
        POST_EXCLUDE_REGEXES "[/\\\\][Ww][Ii][Nn][Dd][Oo][Ww][Ss][/\\\\][Ss][Yy][Ss][Tt][Ee][Mm]32" "^/usr/lib/" "^/lib/"
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}")
endif()
if(MSVC)
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION "${CMAKE_INSTALL_BINDIR}")
    include(InstallRequiredSystemLibraries)
    # InstallRequiredSystemLibraries already installs the MSVC runtime.
    set(qt_deploy_options NO_COMPILER_RUNTIME)
endif()
if(DEFINED VCPKG_INSTALLED_DIR AND DEFINED VCPKG_TARGET_TRIPLET)
    install(DIRECTORY "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/share/"
        DESTINATION "${viewer_install_data}/licenses"
        FILES_MATCHING PATTERN "copyright" PATTERN "LICENSE*" PATTERN "*EXCEPTION*" PATTERN "*.spdx.json")
endif()
qt_generate_deploy_app_script(TARGET apium-3d-viewer OUTPUT_SCRIPT qt_deploy_script ${qt_deploy_options})
install(SCRIPT "${qt_deploy_script}")

set(CPACK_PACKAGE_NAME "Apium 3D Viewer")
set(CPACK_PACKAGE_VENDOR "Apium")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_FILE_NAME "apium-3d-viewer-${A3DV_VERSION}-${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}")
if(WIN32)
    include(packaging/windows/CPack.cmake)
elseif(APPLE)
    set(CPACK_GENERATOR DragNDrop)
    set(CPACK_DMG_VOLUME_NAME "${A3DV_APP_NAME}")
else()
    set(CPACK_GENERATOR TGZ)
endif()
include(CPack)
