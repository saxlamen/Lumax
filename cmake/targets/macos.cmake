# macos specific target definitions

if (SUNSHINE_BUILD_HOMEBREW)
    target_link_options(sunshine PRIVATE LINKER:-sectcreate,__TEXT,__info_plist,${APPLE_PLIST_FILE})
else()
    # .app build
    set_target_properties(sunshine PROPERTIES
            OUTPUT_NAME "Lumax"
            MACOSX_BUNDLE_BUNDLE_NAME "Lumax"
            MACOSX_BUNDLE_GUI_IDENTIFIER "${PROJECT_FQDN}"
            MACOSX_BUNDLE_INFO_PLIST "${APPLE_PLIST_FILE}"
            MACOSX_BUNDLE_ICON_FILE "lumax.icns"
            MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
            MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}")

    # Populate bundle resources in the build tree for local runs.
    set(_bundle_resources_dir "$<TARGET_FILE_DIR:sunshine>/../Resources")
    add_custom_command(TARGET sunshine POST_BUILD
            COMMENT "Copying bundle resources to build tree"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${_bundle_resources_dir}"
            COMMAND "${CMAKE_COMMAND}" -E copy_directory "${CMAKE_BINARY_DIR}/assets" "${_bundle_resources_dir}/assets"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                    "${PROJECT_SOURCE_DIR}/src_assets/macos/build/lumax.icns"
                    "${_bundle_resources_dir}/lumax.icns"
            VERBATIM)

    # Native DMG installer app ("Install Lumax.app")
    set(INSTALLER_PLIST_FILE "${CMAKE_BINARY_DIR}/InstallLumax.Info.plist")
    configure_file(
            "${PROJECT_SOURCE_DIR}/src_assets/macos/installer/Info.plist.in"
            "${INSTALLER_PLIST_FILE}"
            @ONLY)
    add_executable(install_lumax MACOSX_BUNDLE
            "${PROJECT_SOURCE_DIR}/src_assets/macos/installer/install_lumax.mm")
    set_target_properties(install_lumax PROPERTIES
            OUTPUT_NAME "Install ${MACOS_APP_NAME}"
            MACOSX_BUNDLE_BUNDLE_NAME "Install ${MACOS_APP_NAME}"
            MACOSX_BUNDLE_GUI_IDENTIFIER "${PROJECT_FQDN}.installer"
            MACOSX_BUNDLE_INFO_PLIST "${INSTALLER_PLIST_FILE}"
            MACOSX_BUNDLE_ICON_FILE "lumax.icns"
            MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
            MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}")
    target_compile_definitions(install_lumax PRIVATE PROJECT_FQDN="${PROJECT_FQDN}")
    target_compile_options(install_lumax PRIVATE -fobjc-arc)
    target_link_libraries(install_lumax PRIVATE "-framework Cocoa")
endif()

# Keep the display helper beside the executable for both CLI and bundle builds.
add_dependencies(sunshine vd_helper)
if (NOT SUNSHINE_BUILD_HOMEBREW)
    add_custom_command(TARGET sunshine POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                    "$<TARGET_FILE:vd_helper>" "$<TARGET_FILE_DIR:sunshine>/vd_helper"
            COMMENT "Copying virtual display helper into the app bundle"
            VERBATIM)
endif()

# Build LumaxMic.driver: AudioServerPlugIn bundle for the virtual microphone.
add_library(LumaxMic MODULE
        "${PROJECT_SOURCE_DIR}/src/platform/macos/mic_driver/LumaxMicDriver.mm"
        "${PROJECT_SOURCE_DIR}/src/platform/macos/mic_ring.cpp")
set_target_properties(LumaxMic PROPERTIES
        BUNDLE TRUE
        BUNDLE_EXTENSION "driver"
        OUTPUT_NAME "LumaxMic"
        MACOSX_BUNDLE_INFO_PLIST "${PROJECT_SOURCE_DIR}/src/platform/macos/mic_driver/Info.plist"
        MACOSX_BUNDLE_BUNDLE_NAME "LumaxMic"
        MACOSX_BUNDLE_GUI_IDENTIFIER "com.lumax.driver.LumaxMic")
target_include_directories(LumaxMic PRIVATE "${PROJECT_SOURCE_DIR}")
target_compile_options(LumaxMic PRIVATE -Wall -Wextra -Werror)
target_link_libraries(LumaxMic PRIVATE "-framework CoreFoundation")

add_dependencies(sunshine LumaxMic)
if (NOT SUNSHINE_BUILD_HOMEBREW)
    set(_hal_plugins_dir "$<TARGET_FILE_DIR:sunshine>/../Library/Audio/Plug-Ins/HAL")
    add_custom_command(TARGET sunshine POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${_hal_plugins_dir}"
            COMMAND "${CMAKE_COMMAND}" -E rm -rf "${_hal_plugins_dir}/LumaxMic.driver"
            COMMAND /usr/bin/ditto "$<TARGET_BUNDLE_DIR:LumaxMic>" "${_hal_plugins_dir}/LumaxMic.driver"
            COMMENT "Copying LumaxMic.driver into the app bundle"
            VERBATIM)
endif()

# Tell linker to dynamically load these symbols at runtime, in case they're unavailable:
target_link_options(sunshine PRIVATE -Wl,-U,_CGPreflightScreenCaptureAccess -Wl,-U,_CGRequestScreenCaptureAccess)

# Sparkle ships as a prebuilt framework, so it is copied into the bundle beside the executable and
# loaded through @executable_path/../Frameworks. The copy target runs before the link so the linker
# can find it, and the bundle signing step re-signs it with the Developer ID identity.
if(SPARKLE_FRAMEWORK)
    # ditto keeps the framework's symlinks. cmake -E copy_directory dereferences them, which
    # stored the contents of Versions/B twice and nearly tripled the framework.
    add_custom_target(sparkle_framework ALL
            COMMAND "${CMAKE_COMMAND}" -E rm -rf "$<TARGET_FILE_DIR:sunshine>/../Frameworks/Sparkle.framework"
            COMMAND /usr/bin/ditto "${SPARKLE_FRAMEWORK}"
                    "$<TARGET_FILE_DIR:sunshine>/../Frameworks/Sparkle.framework"
            COMMENT "Copying Sparkle.framework into the app bundle"
            VERBATIM)

    add_dependencies(sunshine sparkle_framework)

    # Linking the framework by path lets the linker record its @rpath install name, and the rpath
    # below points the executable at the copy inside the bundle. The plain signature matches the
    # one targets/common.cmake already uses for this target.
    target_link_libraries(sunshine "${SPARKLE_FRAMEWORK}")
    target_link_options(sunshine PRIVATE "-Wl,-rpath,@executable_path/../Frameworks")
endif()
