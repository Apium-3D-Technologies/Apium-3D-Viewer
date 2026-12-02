set(VCPKG_TARGET_ARCHITECTURE arm64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE dynamic)
set(VCPKG_CMAKE_SYSTEM_NAME Linux)

# The libspnav port omits the shared object's versioned loader name.
if(PORT STREQUAL "libspnav")
    set(VCPKG_LIBRARY_LINKAGE static)
endif()
