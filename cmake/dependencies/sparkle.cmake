# Sparkle: the macOS update framework.
#
# It ships as a prebuilt framework rather than a source tree, so it is fetched as an archive and
# copied into the bundle instead of being built. The framework arrives ad-hoc signed, which the
# bundle signing step replaces with the Developer ID identity.
#
# This file only fetches and validates. The bundle copy and the link happen in
# targets/macos.cmake, because that runs after the sunshine target exists.

CPMAddPackage(
        NAME sparkle
        VERSION 2.10.1
        URL "https://github.com/sparkle-project/Sparkle/releases/download/2.10.1/Sparkle-2.10.1.tar.xz"
        # Sparkle signs every update this repository ships, so a changed or substituted archive
        # would silently change what the installer verifies. Pin the bytes.
        URL_HASH SHA256=1a856d2a9edb8e628de88121d7be04cf0e2167f8641650b78fca00b14244cf27
        DOWNLOAD_ONLY YES
)

if(sparkle_ADDED)
    set(SPARKLE_FRAMEWORK "${sparkle_SOURCE_DIR}/Sparkle.framework")

    if(NOT EXISTS "${SPARKLE_FRAMEWORK}")
        message(FATAL_ERROR "Sparkle.framework was not found in the downloaded Sparkle archive")
    endif()

    # Every target that compiles the platform sources imports <Sparkle/Sparkle.h>, so the search path
    # is set once here rather than per target.
    add_compile_options("-F${sparkle_SOURCE_DIR}")

    # The public half of the signing key whose private half signs every appcast entry. Cached so a
    # build can point at a test feed or a different key without editing the template.
    set(SPARKLE_PUBLIC_KEY "2rblC/72Jpcs9bReqk2YXanmdqJW/zydPiJTMpeqtAc="
        CACHE STRING "Sparkle EdDSA public key written into the bundle Info.plist")

    # Where the app reads its update feed. A fixed asset name keeps the URL stable across releases.
    set(SPARKLE_FEED_URL "https://github.com/saxlamen/Lumax/releases/latest/download/appcast.xml"
        CACHE STRING "Sparkle appcast URL written into the bundle Info.plist")
endif()