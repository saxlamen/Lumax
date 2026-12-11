# Locate the NV codec headers used by the legacy NVENC constants in config.cpp and video.cpp.
# Only the 13.1 set is needed: the per-SDK 11.0/12.0/13.0 header sets existed solely for the
# Windows NVENC implementation object libraries, which are gone.
set(SUNSHINE_PREPARED_NV_CODEC_HEADERS "${FFMPEG_PREPARED_BINARIES}/include/ffnvcodec/nvEncodeAPI.h")

if(NOT APPLE AND NOT EXISTS "${SUNSHINE_PREPARED_NV_CODEC_HEADERS}")
    include("${CMAKE_MODULE_PATH}/dependencies/build_deps.cmake")
endif()

# Keep build-deps-owned declarations out of Sunshine's generated package lock.
set(SUNSHINE_CPM_PACKAGE_LOCK_ENABLED "${CPM_PACKAGE_LOCK_ENABLED}")
set(CPM_PACKAGE_LOCK_ENABLED OFF)

if(NOT APPLE)
    if(EXISTS "${SUNSHINE_PREPARED_NV_CODEC_HEADERS}")
        # Prepared FFmpeg bundles include the NV codec headers used to build them.
        set(NV_CODEC_HEADERS_13_1_INCLUDE_DIR "${FFMPEG_INCLUDE_DIRS}")
        message(STATUS "Using NV codec headers from prepared FFmpeg binaries")
    else()
        CPMGetPackage(nv_codec_headers_13_1)
        set(NV_CODEC_HEADERS_13_1_INCLUDE_DIR "${nv_codec_headers_13_1_SOURCE_DIR}/include")
    endif()
endif()
unset(SUNSHINE_PREPARED_NV_CODEC_HEADERS)

set(CPM_PACKAGE_LOCK_ENABLED "${SUNSHINE_CPM_PACKAGE_LOCK_ENABLED}")
unset(SUNSHINE_CPM_PACKAGE_LOCK_ENABLED)
