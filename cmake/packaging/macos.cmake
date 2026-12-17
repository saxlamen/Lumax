# macos specific packaging

if (SUNSHINE_BUILD_HOMEBREW)
    install(DIRECTORY "${SUNSHINE_SOURCE_ASSETS_DIR}/macos/assets/"
            DESTINATION "${SUNSHINE_ASSETS_DIR}")

    # copy assets to build directory, for running without install
    file(COPY "${SUNSHINE_SOURCE_ASSETS_DIR}/macos/assets/"
         DESTINATION "${CMAKE_BINARY_DIR}/assets")
else()
    # .app build
    set(APPLE_CODESIGN_IDENTITY "" CACHE STRING "Codesign identity, e.g. 'Developer ID Application: Name (TEAMID)'")

    # Generate the virtual HID entitlements from the signing identity's team so that a
    # fresh clone signs correctly under whatever team the build machine holds, instead of
    # under the team the file was first written for. The team is the parenthesised suffix
    # of the identity, e.g. "Developer ID Application: Name (TEAMID)". Without an identity
    # - or one without a team suffix - the file is not generated and the embed block below
    # skips the HID entitlements, the same behaviour as a missing profile.
    set(LUMAX_TEAM_ID "")
    set(LUMAX_CODESIGN_DESC "${APPLE_CODESIGN_IDENTITY}")
    if(APPLE_CODESIGN_IDENTITY AND NOT APPLE_CODESIGN_IDENTITY MATCHES "\\(([A-Z0-9]+)\\)$")
        execute_process(COMMAND /usr/bin/security find-identity -v -p codesigning
            OUTPUT_VARIABLE _sec_identities
            ERROR_QUIET
            OUTPUT_STRIP_TRAILING_WHITESPACE)
        string(REGEX MATCH "[^\n]*${APPLE_CODESIGN_IDENTITY}[^\n]*" _matched_id_line "${_sec_identities}")
        if(_matched_id_line)
            set(LUMAX_CODESIGN_DESC "${_matched_id_line}")
        endif()
    endif()
    if(LUMAX_CODESIGN_DESC MATCHES "\\(([A-Z0-9]+)\\)")
        set(LUMAX_TEAM_ID "${CMAKE_MATCH_1}")
    endif()
    if(LUMAX_TEAM_ID)
        configure_file(
            "${SUNSHINE_SOURCE_ASSETS_DIR}/macos/entitlements.hid.plist.in"
            "${CMAKE_BINARY_DIR}/entitlements.hid.plist"
            @ONLY)
    endif()

    # Build an .app
    set(CMAKE_MACOSX_BUNDLE YES)

    set(MAC_PAYLOAD_DIR ".Lumax")
    set(MAC_BUNDLE_NAME "Lumax.app")
    set(MAC_BUNDLE_PATH "${MAC_PAYLOAD_DIR}/${MAC_BUNDLE_NAME}")
    set(MAC_BUNDLE_CONTENTS "${MAC_BUNDLE_PATH}/Contents")
    set(MAC_BUNDLE_RESOURCES "${MAC_BUNDLE_CONTENTS}/Resources")

    set(INSTALLER_BUNDLE_NAME "Install Lumax.app")
    set(INSTALLER_BUNDLE_RESOURCES "${INSTALLER_BUNDLE_NAME}/Contents/Resources")

    install(TARGETS install_lumax
        BUNDLE DESTINATION .
        COMPONENT Runtime)

    install(FILES "${PROJECT_SOURCE_DIR}/src_assets/macos/build/lumax.icns"
            DESTINATION "${INSTALLER_BUNDLE_RESOURCES}"
            COMPONENT Runtime)

    install(TARGETS vd_helper
        RUNTIME DESTINATION "${MAC_BUNDLE_CONTENTS}/MacOS"
        COMPONENT Runtime)

    install(TARGETS LumaxMic
        LIBRARY DESTINATION "${MAC_BUNDLE_CONTENTS}/Library/Audio/Plug-Ins/HAL"
        COMPONENT Runtime)

    install(TARGETS sunshine
        BUNDLE DESTINATION "${MAC_PAYLOAD_DIR}"
        COMPONENT Runtime)

    install(FILES "${APPLE_PLIST_FILE}"
            DESTINATION "${MAC_BUNDLE_CONTENTS}"
            COMPONENT Runtime)

    install(FILES "${PROJECT_SOURCE_DIR}/src_assets/macos/build/lumax.icns"
            DESTINATION "${MAC_BUNDLE_RESOURCES}"
            COMPONENT Runtime)

    # macOS-specific assets (apps.json, etc.)
    install(DIRECTORY "${SUNSHINE_SOURCE_ASSETS_DIR}/macos/assets/"
            DESTINATION "${MAC_BUNDLE_RESOURCES}/assets"
            COMPONENT Runtime
            PATTERN ".DS_Store" EXCLUDE
            PATTERN "._*" EXCLUDE)

    set(_lumax_brew_lib "")
    if(DEFINED ENV{HOMEBREW_PREFIX} AND EXISTS "$ENV{HOMEBREW_PREFIX}/lib")
        set(_lumax_brew_lib "$ENV{HOMEBREW_PREFIX}/lib")
    elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64" AND EXISTS "/opt/homebrew/lib")
        set(_lumax_brew_lib "/opt/homebrew/lib")
    elseif(EXISTS "/usr/local/lib")
        set(_lumax_brew_lib "/usr/local/lib")
    endif()

    # Pull in non-system dylibs for a self-contained .app
    install(CODE "
        set(_app \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${MAC_BUNDLE_PATH}\")
        set(_installer \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${INSTALLER_BUNDLE_NAME}\")

        message(STATUS \"Running fixup_bundle for: \${_app}\")
        include(BundleUtilities)
        set(BU_CHMOD_BUNDLE_ITEMS TRUE)

        set(_fixup_dirs \"\")
        if(NOT \"${LUMAX_PIXI_PREFIX}\" STREQUAL \"\" AND EXISTS \"${LUMAX_PIXI_PREFIX}/lib\")
          list(APPEND _fixup_dirs \"${LUMAX_PIXI_PREFIX}/lib\")
        endif()
        if(NOT \"${_lumax_brew_lib}\" STREQUAL \"\" AND EXISTS \"${_lumax_brew_lib}\")
          list(APPEND _fixup_dirs \"${_lumax_brew_lib}\")
        endif()

        # Resolve @rpath items that Qt, Pixi or Homebrew already deployed or provide in prefix/lib.
        function(gp_resolve_item_override context item exepath dirs resolved_item_var resolved_var)
          if(\"\${item}\" MATCHES \"^@rpath/(.+)$\")
            set(_embedded_item \"\${_app}/Contents/Frameworks/\${CMAKE_MATCH_1}\")
            if(EXISTS \"\${_embedded_item}\")
              set(\${resolved_item_var} \"\${_embedded_item}\" PARENT_SCOPE)
              set(\${resolved_var} TRUE PARENT_SCOPE)
            else()
              foreach(_search_dir IN LISTS _fixup_dirs)
                if(EXISTS \"\${_search_dir}/\${CMAKE_MATCH_1}\")
                  set(\${resolved_item_var} \"\${_search_dir}/\${CMAKE_MATCH_1}\" PARENT_SCOPE)
                  set(\${resolved_var} TRUE PARENT_SCOPE)
                  break()
                endif()
              endforeach()
            endif()
          endif()
        endfunction()

        fixup_bundle(\"\${_app}\" \"\" \"\${_fixup_dirs}\")

        # The installer links a Homebrew dylib through an absolute path, so it needs its own pass: without
        # one it keeps referencing the keg it was linked against and dyld aborts before any file is copied
        # on a machine that does not hold that exact keg.
        fixup_bundle(\"\${_installer}\" \"\" \"\${_fixup_dirs}\")

        # Remove Finder/resource-fork metadata that breaks codesign.
        execute_process(COMMAND /usr/bin/xattr -rc \"\${_app}\")
        execute_process(COMMAND /usr/bin/xattr -rc \"\${_installer}\")

        message(STATUS \"removing any existing signatures\")
        execute_process(COMMAND /usr/bin/codesign
            --remove-signature --force --deep
            \"\${_app}\"
            RESULT_VARIABLE rc
        )
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR \"codesign failed to remove existing signatures\")
        endif()
        execute_process(COMMAND /usr/bin/codesign
            --remove-signature --force --deep
            \"\${_installer}\"
            RESULT_VARIABLE installer_rm_rc
        )
        if(NOT installer_rm_rc EQUAL 0)
            message(FATAL_ERROR \"codesign failed to remove existing installer signatures\")
        endif()

        # SHOULD_SIGN is set only when publish_release is true or when manually building
        if(\"\$ENV{SHOULD_SIGN}\" STREQUAL \"true\")
          # Sign bundled frameworks and plugins before signing the app itself.
          set(_fw_dir \"\${_app}/Contents/Frameworks\")
          if(EXISTS \"\${_fw_dir}\")
              # Framework bundles are top-level directories.
              file(GLOB _framework_items
                  LIST_DIRECTORIES true
                  \"\${_fw_dir}/*.framework\"
              )
              # Recursively collect only library files.
              file(GLOB_RECURSE _sign_items
                  \"\${_fw_dir}/*.dylib\"
                  \"\${_app}/Contents/PlugIns/*.dylib\"
              )

              # Sparkle nests helper bundles inside its framework, and signing the framework
              # directory without --deep leaves them ad-hoc. Notarization then rejects the archive
              # with \"The binary is not signed with a valid Developer ID certificate\", so sign them
              # before the framework seals over them. A GLOB_RECURSE with LIST_DIRECTORIES lists
              # every directory, not just the bundles, so match the standard framework layout by
              # depth instead. Versions/Current is a symlink to Versions/B, so a bundle can appear
              # twice; signing it twice is harmless.
              file(GLOB _nested_bundles
                  \"\${_fw_dir}/*.framework/Versions/*/*.app\"
                  \"\${_fw_dir}/*.framework/Versions/*/XPCServices/*.xpc\"
              )
              list(APPEND _sign_items \${_nested_bundles})

              # Sparkle also ships loose helper executables beside its bundles, currently
              # Versions/B/Autoupdate, which neither glob above reaches. Notarization rejects those
              # too with \"The binary is not signed with a valid Developer ID certificate\", so sign
              # every regular file at the version level as well. Directories are skipped because
              # codesign would treat each as a bundle of its own; re-signing the framework binary
              # that also matches Versions/B/Sparkle is harmless.
              file(GLOB _version_level_items
                  \"\${_fw_dir}/*.framework/Versions/*/*\"
              )
              foreach(candidate IN LISTS _version_level_items)
                  if(NOT IS_DIRECTORY \"\${candidate}\")
                      list(APPEND _sign_items \"\${candidate}\")
                  endif()
              endforeach()

              list(APPEND _sign_items \${_framework_items})

              foreach(item IN LISTS _sign_items)
                  execute_process(COMMAND /usr/bin/codesign --verbose=2
                      --sign \"${APPLE_CODESIGN_IDENTITY}\" \"\${item}\"
                      --force --timestamp --options=runtime
                      RESULT_VARIABLE rc2
                  )
                  if(NOT rc2 EQUAL 0)
                      message(FATAL_ERROR \"codesign failed while signing library: \${item}\")
                  endif()
              endforeach()
          endif()

          # Sign the nested helper before sealing the app bundle.
          execute_process(COMMAND /usr/bin/codesign --verbose=2
              --sign \"${APPLE_CODESIGN_IDENTITY}\" \"\${_app}/Contents/MacOS/vd_helper\"
              --force --timestamp --options=runtime
              RESULT_VARIABLE helper_rc
          )
          if(NOT helper_rc EQUAL 0)
              message(FATAL_ERROR \"codesign failed while signing vd_helper\")
          endif()

          # Sign the bundled HAL audio plug-in bare before sealing the app bundle.
          if(EXISTS \"\${_app}/Contents/Library/Audio/Plug-Ins/HAL/LumaxMic.driver\")
              execute_process(COMMAND /usr/bin/codesign --verbose=2
                  --sign \"${APPLE_CODESIGN_IDENTITY}\" \"\${_app}/Contents/Library/Audio/Plug-Ins/HAL/LumaxMic.driver\"
                  --force --timestamp --options=runtime
                  RESULT_VARIABLE mic_driver_rc
              )
              if(NOT mic_driver_rc EQUAL 0)
                  message(FATAL_ERROR \"codesign failed while signing LumaxMic.driver\")
              endif()
          endif()

          # Embed provisioning profile and virtual HID entitlements when a matching local profile is present.
          set(_selected_entitlements \"${APPLE_ENTITLEMENTS_FILE}\")
          set(_profile_src \"\$ENV{APPLE_PROVISION_PROFILE}\")
          if(NOT _profile_src)
              set(_profile_src \"${SUNSHINE_SOURCE_ASSETS_DIR}/macos/Lumax.provisionprofile\")
          endif()
          set(_hid_entitlements \"${CMAKE_BINARY_DIR}/entitlements.hid.plist\")
          if(EXISTS \"\${_profile_src}\" AND EXISTS \"\${_hid_entitlements}\")
              file(READ \"\${_profile_src}\" _profile_bytes HEX)
              # 50726f766973696f6e656444657669636573 == ProvisionedDevices (present in Development profiles, absent in Developer ID)
              string(FIND \"\${_profile_bytes}\" \"50726f766973696f6e656444657669636573\" _is_dev_profile)
              set(_id_str \"${LUMAX_CODESIGN_DESC}\")
              if((NOT _is_dev_profile EQUAL -1 AND _id_str MATCHES \"Apple Development\") OR
                 (_is_dev_profile EQUAL -1 AND _id_str MATCHES \"Developer ID\"))
                  file(COPY_FILE \"\${_profile_src}\" \"\${_app}/Contents/embedded.provisionprofile\")
                  set(_selected_entitlements \"\${_hid_entitlements}\")
                  message(STATUS \"Embedded provisioning profile and virtual HID entitlements into \${_app}\")
              endif()
          endif()

          # Sign the app last
          execute_process(COMMAND /usr/bin/codesign --verbose=2
              --sign \"${APPLE_CODESIGN_IDENTITY}\" \"\${_app}\"
              --entitlements \"\${_selected_entitlements}\"
              --force --timestamp --options=runtime
              RESULT_VARIABLE rc3
          )
          if(NOT rc3 EQUAL 0)
              message(FATAL_ERROR \"codesign failed while signing .app\")
          endif()

          # Sign the libraries the installer pass copied into it before sealing the installer, so the
          # bundle seal covers signed members rather than ad-hoc ones.
          set(_installer_fw_dir \"\${_installer}/Contents/Frameworks\")
          if(EXISTS \"\${_installer_fw_dir}\")
              file(GLOB _installer_sign_items \"\${_installer_fw_dir}/*.dylib\")
              foreach(installer_item IN LISTS _installer_sign_items)
                  execute_process(COMMAND /usr/bin/codesign --verbose=2
                      --sign \"${APPLE_CODESIGN_IDENTITY}\" \"\${installer_item}\"
                      --force --timestamp --options=runtime
                      RESULT_VARIABLE installer_fw_rc
                  )
                  if(NOT installer_fw_rc EQUAL 0)
                      message(FATAL_ERROR \"codesign failed while signing installer library: \${installer_item}\")
                  endif()
              endforeach()
          endif()

          # Sign the installer app
          execute_process(COMMAND /usr/bin/codesign --verbose=2
              --sign \"${APPLE_CODESIGN_IDENTITY}\" \"\${_installer}\"
              --force --timestamp --options=runtime
              RESULT_VARIABLE installer_sign_rc
          )
          if(NOT installer_sign_rc EQUAL 0)
              message(FATAL_ERROR \"codesign failed while signing installer .app\")
          endif()

          # Verify
          execute_process(COMMAND /usr/bin/codesign --verify --deep --strict --verbose=2 \"\${_app}\"
              RESULT_VARIABLE rc4
          )
          if(NOT rc4 EQUAL 0)
              message(FATAL_ERROR \"codesign --verify failed\")
          endif()
          execute_process(COMMAND /usr/bin/codesign --verify --deep --strict --verbose=2 \"\${_installer}\"
              RESULT_VARIABLE installer_verify_rc
          )
          if(NOT installer_verify_rc EQUAL 0)
              message(FATAL_ERROR \"codesign --verify failed for installer .app\")
          endif()
        endif()
    " COMPONENT Runtime)

    # DragNDrop
    set(CPACK_PACKAGE_NAME "Lumax")
    set(CPACK_PACKAGE_FILE_NAME "Lumax")
    set(CPACK_BUNDLE_NAME "Lumax")
    set(CPACK_BUNDLE_PLIST "${APPLE_PLIST_FILE}")
    set(CPACK_BUNDLE_ICON "${PROJECT_SOURCE_DIR}/src_assets/macos/build/lumax.icns")
    set(CPACK_PACKAGING_INSTALL_PREFIX "/")
    set(CPACK_DMG_DS_STORE_SETUP_SCRIPT "${PROJECT_SOURCE_DIR}/src_assets/macos/build/dmg-finder-layout.applescript")
endif()
