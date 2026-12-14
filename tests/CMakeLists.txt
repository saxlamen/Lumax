cmake_minimum_required(VERSION 3.13)
# https://github.com/google/oss-policies-info/blob/main/foundational-cxx-support-matrix.md#foundational-c-support

project(test_sunshine)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT DEFINED CMAKE_CUDA_STANDARD)
    set(CMAKE_CUDA_STANDARD 17)
    set(CMAKE_CUDA_STANDARD_REQUIRED ON)
endif()

include_directories("${CMAKE_SOURCE_DIR}")

enable_testing()

# Add GoogleTest directory to the project
set(GTEST_SOURCE_DIR "${CMAKE_SOURCE_DIR}/third-party/lizardbyte-common/third-party/googletest")
set(INSTALL_GTEST OFF)
set(INSTALL_GMOCK OFF)
if(NOT TARGET gtest)
    add_subdirectory("${GTEST_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/googletest")
endif()
include_directories("${GTEST_SOURCE_DIR}/googletest/include" "${GTEST_SOURCE_DIR}")

# coverage
# https://gcovr.com/en/stable/guide/compiling.html#compiler-options
option(SUNSHINE_LLVM_COVERAGE "Use LLVM source-based coverage" OFF)
if(SUNSHINE_LLVM_COVERAGE)
    add_compile_options(-fprofile-instr-generate -fcoverage-mapping -ggdb -O0)
    add_link_options(-fprofile-instr-generate)
else()
    set(CMAKE_CXX_FLAGS "-fprofile-arcs -ftest-coverage -ggdb -O0")
    set(CMAKE_C_FLAGS "-fprofile-arcs -ftest-coverage -ggdb -O0")
endif()

set(SUNSHINE_TEST_GCOV_ROOT
        ""
        CACHE PATH "Relocated source and build root used to process gcov data")
if(SUNSHINE_TEST_GCOV_ROOT AND CMAKE_C_COMPILER_ID STREQUAL "GNU")
    add_compile_options(
            "-fprofile-prefix-map=${CMAKE_SOURCE_DIR}=${SUNSHINE_TEST_GCOV_ROOT}")
endif()

# Link the libgcov that belongs to the selected compiler. Asking GCC directly
# avoids selecting another installed GCC version through platform-specific
# library directory names (for example, the GCC required by CUDA on Arch Linux).
if(UNIX AND NOT APPLE AND CMAKE_C_COMPILER_ID STREQUAL "GNU")
    execute_process(
        COMMAND ${CMAKE_C_COMPILER} -print-file-name=libgcov.a
        OUTPUT_VARIABLE LIBGCOV_LIBRARY
        OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE LIBGCOV_RESULT
    )

    if(LIBGCOV_RESULT EQUAL 0 AND EXISTS "${LIBGCOV_LIBRARY}")
        message(STATUS "Found libgcov: ${LIBGCOV_LIBRARY}")
        set(GCOV_LINK_LIBRARY "${LIBGCOV_LIBRARY}")
    else()
        message(WARNING "Could not find libgcov for ${CMAKE_C_COMPILER}")
        unset(GCOV_LINK_LIBRARY)
    endif()
endif()

# if windows
if (WIN32)
    # For Windows: Prevent overriding the parent project's compiler/linker settings
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)  # cmake-lint: disable=C0103
endif ()

set(TEST_DEFINITIONS)  # list will be appended as needed
set(SUNSHINE_TEST_SOURCE_DIR
        "${CMAKE_SOURCE_DIR}"
        CACHE PATH "Source fixture directory used by tests")
set(SUNSHINE_TEST_RUNTIME_DIR
        "${CMAKE_CURRENT_BINARY_DIR}"
        CACHE PATH "Writable runtime fixture directory used by tests")

# this indicates we're building tests in case sunshine needs to adjust some code or add private tests
list(APPEND TEST_DEFINITIONS SUNSHINE_TESTS)
list(APPEND TEST_DEFINITIONS SUNSHINE_SOURCE_DIR="${SUNSHINE_TEST_SOURCE_DIR}")
list(APPEND TEST_DEFINITIONS SUNSHINE_TEST_BIN_DIR="${SUNSHINE_TEST_RUNTIME_DIR}")
if(SUNSHINE_ENABLE_TRAY)
    list(APPEND TEST_DEFINITIONS TRAY_ENABLE_TEST_HOOKS)
endif()

# Override SUNSHINE_ASSETS_DIR to use a writable temp directory for tests
# Remove the existing definition from SUNSHINE_DEFINITIONS to avoid redefinition error
list(FILTER SUNSHINE_DEFINITIONS EXCLUDE REGEX "^SUNSHINE_ASSETS_DIR=")
list(APPEND TEST_DEFINITIONS SUNSHINE_ASSETS_DIR="${SUNSHINE_TEST_RUNTIME_DIR}/test_assets")

if(UNIX AND NOT APPLE)
    find_package(Udev 255)  # we need 255+ for udevadm verify
    message(STATUS "UDEV_FOUND: ${UDEV_FOUND}")
    if(UDEV_FOUND)
        list(APPEND TEST_DEFINITIONS UDEVADM_EXECUTABLE="${UDEVADM_EXECUTABLE}")
    endif()
endif()

file(GLOB_RECURSE TEST_SOURCES CONFIGURE_DEPENDS
        ${CMAKE_SOURCE_DIR}/tests/*.h
        ${CMAKE_SOURCE_DIR}/tests/*.cpp)
if(SUNSHINE_ENABLE_TRAY AND (WIN32 OR APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux"))
    set(SUNSHINE_TRAY_TEST_ICON_SOURCE_DIR
            "${CMAKE_SOURCE_DIR}/src_assets/common/assets/web/public/images")
    set(SUNSHINE_TRAY_TEST_ICON_DESTINATION_DIR
            "${CMAKE_CURRENT_BINARY_DIR}/test_assets/web/images")
    file(MAKE_DIRECTORY "${SUNSHINE_TRAY_TEST_ICON_DESTINATION_DIR}")

    configure_file(
            "${CMAKE_SOURCE_DIR}/src_assets/macos/build/lumax-tray.svg"
            "${SUNSHINE_TRAY_TEST_ICON_DESTINATION_DIR}/logo-lumax.svg"
            COPYONLY)

    if(WIN32 OR APPLE)
        configure_file(
                "${libvirtualhid_SOURCE_DIR}/libvirtualhid.svg"
                "${SUNSHINE_TRAY_TEST_ICON_DESTINATION_DIR}/logo-libvirtualhid.svg"
                COPYONLY)
    endif()

    set(SUNSHINE_TRAY_TEST_ICONS
            lumax-locked.svg
            lumax-playing.svg
            lumax-pausing.svg)

    foreach(icon IN LISTS SUNSHINE_TRAY_TEST_ICONS)
        configure_file(
                "${SUNSHINE_TRAY_TEST_ICON_SOURCE_DIR}/${icon}"
                "${SUNSHINE_TRAY_TEST_ICON_DESTINATION_DIR}/${icon}"
                COPYONLY)
    endforeach()

    if(APPLE)
        set(SUNSHINE_TRAY_TEST_SCREENSHOT_SOURCE
                "${CMAKE_CURRENT_SOURCE_DIR}/unit/platform/macos/screenshot_utils_macos.mm")
    else()
        set(SUNSHINE_TRAY_TEST_SCREENSHOT_SOURCE
                "${tray_SOURCE_DIR}/tests/screenshot_utils.cpp")
    endif()

    add_library(sunshine_tray_test_helpers STATIC
            "${tray_SOURCE_DIR}/tests/notification_utils.cpp"
            "${SUNSHINE_TRAY_TEST_SCREENSHOT_SOURCE}")
    set_target_properties(sunshine_tray_test_helpers PROPERTIES
            CXX_STANDARD 17
            CXX_STANDARD_REQUIRED ON)
    target_include_directories(sunshine_tray_test_helpers PUBLIC "${tray_SOURCE_DIR}/tests")
    target_link_libraries(sunshine_tray_test_helpers PRIVATE
            lizardbyte::common)

    if(WIN32)
        target_link_libraries(sunshine_tray_test_helpers PRIVATE
                gdi32
                gdiplus)
    elseif(APPLE)
        target_link_libraries(sunshine_tray_test_helpers PRIVATE
                "-framework Cocoa"
                "-framework CoreFoundation"
                "-framework CoreGraphics"
                "-framework ImageIO")
    else()
        find_package(QT NAMES Qt6 Qt5 REQUIRED COMPONENTS Gui)
        find_package(Qt${QT_VERSION_MAJOR} REQUIRED COMPONENTS Gui)
        set(SUNSHINE_TRAY_TEST_QT_GUI_TARGET Qt${QT_VERSION_MAJOR}::Gui)

        target_link_libraries(sunshine_tray_test_helpers PRIVATE
                ${SUNSHINE_TRAY_TEST_QT_GUI_TARGET})
    endif()
endif()
# Add macOS-specific test files only when building tests for macOS
if (APPLE)
    file(GLOB_RECURSE MACOS_TEST_SOURCES CONFIGURE_DEPENDS
            ${CMAKE_SOURCE_DIR}/tests/*.mm)
    list(REMOVE_ITEM MACOS_TEST_SOURCES
            "${CMAKE_SOURCE_DIR}/tests/unit/platform/macos/screenshot_utils_macos.mm")
    list(APPEND TEST_SOURCES
            ${MACOS_TEST_SOURCES}
            ${CMAKE_SOURCE_DIR}/tests/unit/platform/macos/test_mic_ring.cpp
            ${CMAKE_SOURCE_DIR}/src/platform/macos/mic_ring.cpp
            ${CMAKE_SOURCE_DIR}/tests/unit/platform/macos/test_vd_launchagent.cpp
            ${CMAKE_SOURCE_DIR}/src/platform/macos/vd_launchagent.mm)
    list(REMOVE_DUPLICATES TEST_SOURCES)
endif ()

set(SUNSHINE_SOURCES
        ${SUNSHINE_TARGET_FILES})

# remove main.cpp from the list of sources
list(REMOVE_ITEM SUNSHINE_SOURCES ${CMAKE_SOURCE_DIR}/src/main.cpp)

# tray_macos.mm is compiled into this target as well as into the sunshine target, and source file
# properties do not cross directory scopes, so the -fobjc-arc flag that cmake/compile_definitions/
# macos.cmake sets from the top level directory never reaches the object built here. Without ARC the
# file scope NSStatusItem pointer is not retained: the status item is deallocated while the global
# still names it, and the tray tests die inside objc_msgSend on the freed object.
set_source_files_properties(
        "${CMAKE_SOURCE_DIR}/src/platform/macos/tray_macos.mm"
        "${CMAKE_SOURCE_DIR}/src/platform/macos/vd_launchagent.mm"
        "${CMAKE_SOURCE_DIR}/src/platform/macos/virtual_display.mm"
        "${CMAKE_SOURCE_DIR}/src/platform/macos/virtual_mic.mm"
        PROPERTIES COMPILE_FLAGS "-fobjc-arc")

add_executable(${PROJECT_NAME}
        ${TEST_SOURCES}
        ${SUNSHINE_SOURCES})

# virtual_display.mm spawns vd_helper from the directory beside the executable, so the test binary
# needs its own copy of the helper to observe the quit handler tearing down a real child process.
if(APPLE AND TARGET vd_helper)
    add_dependencies(${PROJECT_NAME} vd_helper)
    add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                    "$<TARGET_FILE:vd_helper>" "$<TARGET_FILE_DIR:${PROJECT_NAME}>/vd_helper"
            COMMENT "Copying the virtual display helper beside the test binary"
            VERBATIM)
endif()

# Copy integration-test fixtures to the build directory.
# Preserve repository-relative paths for source and installed-test layouts.
# Using configure_file ensures files are copied when they change between builds
set(INTEGRATION_TEST_FILES
    "cmake/compile_definitions/macos.cmake"
    "cmake/dependencies/Boost_Sunshine.cmake"
    "cmake/macros/common.cmake"
    "cmake/prep/options.cmake"
    "package-lock.cmake"
    "packaging/linux/Arch/PKGBUILD"
    "packaging/linux/flatpak/modules/boost.json"
    "packaging/linux/flatpak/scripts/additional-install.sh"
    "scripts/linux_build.sh"
    "src/config.cpp"
    "src_assets/common/assets/web/Config.vue"
    "src_assets/common/assets/web/locale.js"
    "docs/building.md"
    "docs/configuration.md"
    "docs/getting_started.md"
    "docs/troubleshooting.md"
    "src_assets/common/assets/web/public/assets/locale/en.json"
    "src_assets/common/assets/web/configs/config_tabs.json"
    "src_assets/common/assets/web/configs/VirtualKeyCodeSelect.vue"
    "src_assets/common/assets/web/configs/virtual_key_codes.js"
    "src_assets/common/assets/web/configs/tabs/General.vue"
    "src_assets/common/assets/web/configs/tabs/Inputs.vue"
)

if(EXISTS "${CMAKE_SOURCE_DIR}/packaging/linux/copr/Sunshine.spec")
    list(APPEND INTEGRATION_TEST_FILES "packaging/linux/copr/Sunshine.spec")
    list(APPEND TEST_DEFINITIONS SUNSHINE_COPR_SPEC_FIXTURE_AVAILABLE)
endif()

# This fork is macOS only and carries no Flatpak or Arch packaging, so the manifests listed above
# are absent here. The copy loop already tolerates that; without these flags the tests that read
# them fail on a file that was never going to exist. Treat them exactly like the COPR spec above.
if(EXISTS "${CMAKE_SOURCE_DIR}/packaging/linux/flatpak/modules/boost.json")
    list(APPEND TEST_DEFINITIONS SUNSHINE_FLATPAK_BOOST_FIXTURE_AVAILABLE)
endif()

if(EXISTS "${CMAKE_SOURCE_DIR}/packaging/linux/Arch/PKGBUILD")
    list(APPEND TEST_DEFINITIONS SUNSHINE_ARCH_PKGBUILD_FIXTURE_AVAILABLE)
endif()

# The Linux build script is gone with the Linux platform, and the copy loop above tolerates a file
# that is not there, so the test that reads it has to be told the same way.
if(EXISTS "${CMAKE_SOURCE_DIR}/scripts/linux_build.sh")
    list(APPEND TEST_DEFINITIONS SUNSHINE_LINUX_BUILD_SCRIPT_FIXTURE_AVAILABLE)
endif()

if(APPLE)
    list(APPEND INTEGRATION_TEST_FILES
        ".github/workflows/ci-macos.yml"
        "scripts/macos_build.sh"
    )
endif()

foreach(file ${INTEGRATION_TEST_FILES})
    if(EXISTS "${CMAKE_SOURCE_DIR}/${file}")
        configure_file(
            "${CMAKE_SOURCE_DIR}/${file}"
            "${CMAKE_CURRENT_BINARY_DIR}/${file}"
            COPYONLY
        )
    endif()
endforeach()

# Copy all locale files for locale consistency tests
# Use a custom command to properly handle both adding and removing files
set(LOCALE_SRC_DIR "${CMAKE_SOURCE_DIR}/src_assets/common/assets/web/public/assets/locale")
set(LOCALE_DST_DIR "${CMAKE_CURRENT_BINARY_DIR}/src_assets/common/assets/web/public/assets/locale")
add_custom_target(sync_locale_files ALL
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${LOCALE_DST_DIR}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${LOCALE_DST_DIR}"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${LOCALE_SRC_DIR}" "${LOCALE_DST_DIR}"
    COMMENT "Synchronizing locale files for tests"
    VERBATIM
)

foreach(dep ${SUNSHINE_TARGET_DEPENDENCIES})
    add_dependencies(${PROJECT_NAME} ${dep})  # compile these before sunshine
endforeach()

# Ensure locale files are synchronized before building the test executable
add_dependencies(${PROJECT_NAME} sync_locale_files)

# Build the list of libraries to link
set(TEST_LINK_LIBRARIES
    ${SUNSHINE_EXTERNAL_LIBRARIES}
    lizardbyte::test_support
    ${PLATFORM_LIBRARIES}
)

if(SUNSHINE_ENABLE_TRAY AND (WIN32 OR APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux"))
    list(APPEND TEST_LINK_LIBRARIES
            sunshine_tray_test_helpers)
    if(SUNSHINE_TRAY_TEST_QT_GUI_TARGET)
        list(APPEND TEST_LINK_LIBRARIES
                ${SUNSHINE_TRAY_TEST_QT_GUI_TARGET})
    endif()
endif()

# Add the specific libgcov library if found
if(GCOV_LINK_LIBRARY)
    list(APPEND TEST_LINK_LIBRARIES ${GCOV_LINK_LIBRARY})
endif()

target_link_libraries(${PROJECT_NAME} ${TEST_LINK_LIBRARIES})

# The platform sources compile the Sparkle updater into the test binary as well, so it links the
# framework the same way the application does. There is no bundle to carry it, so the rpath points
# at the downloaded framework instead.
if(SPARKLE_FRAMEWORK)
    target_link_libraries(${PROJECT_NAME} "${SPARKLE_FRAMEWORK}")
    target_link_options(${PROJECT_NAME} PRIVATE "-Wl,-rpath,${sparkle_SOURCE_DIR}")
endif()
target_compile_definitions(${PROJECT_NAME} PUBLIC ${SUNSHINE_DEFINITIONS} ${TEST_DEFINITIONS})
target_compile_options(${PROJECT_NAME} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>;$<$<COMPILE_LANGUAGE:CUDA>:${SUNSHINE_COMPILE_OPTIONS_CUDA};-std=c++17>)  # cmake-lint: disable=C0301
target_link_options(${PROJECT_NAME} PRIVATE ${SUNSHINE_LINK_OPTIONS})

if (WIN32)
    # prefer static libraries since we're linking statically
    # this fixes libcurl linking errors when using non MSYS2 version of CMake
    set_target_properties(${PROJECT_NAME} PROPERTIES LINK_SEARCH_START_STATIC 1)

    # Copy minhook-detours DLL to test binary directory for ARM64
    if(NOT CMAKE_SYSTEM_PROCESSOR MATCHES "AMD64" AND DEFINED _MINHOOK_DLL)
        add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${_MINHOOK_DLL}"
                "${CMAKE_CURRENT_BINARY_DIR}"
            COMMENT "Copying minhook-detours DLL to test binary directory"
            VERBATIM
        )
    endif()
endif ()

# Exercise the same negotiation implementation used by the client transport.
target_sources(${PROJECT_NAME} PRIVATE
        "${moonlight-common-c_SOURCE_DIR}/src/VideoFormats.c")
