#!/usr/bin/env bash
# Note: This script is not used by CI, and is only for manually building/signing the .app.
# Changes made to this script should also be made in ci-macos.yml.
set -euo pipefail

# Default value for arguments
num_processors=$(sysctl -n hw.ncpu)
publisher_name="LizardByte"
publisher_website="https://app.lizardbyte.dev"
publisher_issue_url="https://app.lizardbyte.dev/support"
step="all"
build_docs="OFF"
build_tests="ON"
build_type="Release"
sign_app="true"
notarize="true"

# environment variables
# BUILD_VERSION should be empty or cmake will assume a CI build
BUILD_VERSION=""
BRANCH=$(git rev-parse --abbrev-ref HEAD)
COMMIT=$(git rev-parse --short HEAD)

export BUILD_VERSION
export BRANCH
export COMMIT

# boost could be included here but cmake will build the right version we need
required_formulas=(
  "cmake"
  "doxygen"
  "graphviz"
  "node"
  "pkgconf"
  "icu4c@79"
  "miniupnpc"
  "openssl@4"
  "opus"
  "llvm"
)

function _usage() {
  local exit_code=$1

  cat <<EOF
This script builds a macOS .app bundle packaged inside a .dmg.

If the environment variable APPLE_CODESIGN_IDENTITY is set, the app will be signed.
This must be a "Developer ID" identity.

For others to be able to open the .dmg, it must be notarized. Create a keychain profile named
"notarytool-password" based on the instructions at
https://developer.apple.com/documentation/security/customizing-the-notarization-workflow?language=objc

Usage:
  $0 [options]

Options:
  -h, --help               Display this help message.
  --num-processors         The number of processors to use for compilation. Default: ${num_processors}.
  --publisher-name         The name of the publisher (not developer) of the application.
  --publisher-website      The URL of the publisher's website.
  --publisher-issue-url    The URL of the publisher's support site or issue tracker.
                           If you provide a modified version of Sunshine, we kindly request that you use your own url.
  --step=STEP              Which step(s) to run: deps, cmake, build, dmg, or all (default: all)
  --debug                  Build in debug mode.
  --build-docs             Build docs.
  --skip-tests             Don't build the test suite.
  --skip-codesign          Don't sign/notarize the bundle.
  --skip-notarize          Don't notarize the dmg.

Steps:
  deps                     Install dependencies only
  cmake                    Run cmake configure only
  build                    Build the project only
  dmg                      Create a DMG package
  all                      Run all steps (default)
EOF

  exit "$exit_code"
}

function run_step_deps() {
  echo "Running step: Install dependencies"
  brew update
  brew install "${required_formulas[@]}"
  return 0
}

function run_step_cmake() {
  echo "Running step: CMake configure"

  local icu_root=""
  local openssl_root=""
  local opus_root=""
  if [[ -n "${LUMAX_PIXI_PREFIX:-}" && -d "${LUMAX_PIXI_PREFIX}" ]]; then
    echo "Using Pixi macOS 15+ dependency prefix: ${LUMAX_PIXI_PREFIX}"
    export PKG_CONFIG_LIBDIR="${LUMAX_PIXI_PREFIX}/lib/pkgconfig"
    icu_root="${LUMAX_PIXI_PREFIX}"
    openssl_root="${LUMAX_PIXI_PREFIX}"
    opus_root="${LUMAX_PIXI_PREFIX}"
  else
    icu_root="$(brew --prefix icu4c@79 2>/dev/null || true)"
    openssl_root="$(brew --prefix openssl@4 2>/dev/null || true)"
    opus_root="$(brew --prefix opus 2>/dev/null || true)"
  fi

  # prepare CMAKE args
  cmake_args=(
    "-B=${build_dir}"
    "-S=${script_dir}/.."
    "-DBUILD_DOCS=${build_docs}"
    "-DBUILD_TESTS=${build_tests}"
    "-DBUILD_WERROR=ON"
    "-DCMAKE_BUILD_TYPE=${build_type}"
    "-DICU_ROOT=${icu_root}"
    "-DOPENSSL_ROOT_DIR=${openssl_root}"
    "-DOpus_ROOT_DIR=${opus_root}"
    "-DSUNSHINE_ENABLE_TRAY=ON"
  )

  if [[ -n "${LUMAX_PIXI_PREFIX:-}" && -d "${LUMAX_PIXI_PREFIX}" ]]; then
    cmake_args+=(
      "-DCMAKE_OSX_DEPLOYMENT_TARGET=15.0"
      "-DCMAKE_PREFIX_PATH=${LUMAX_PIXI_PREFIX}"
      "-DCMAKE_LIBRARY_PATH=${LUMAX_PIXI_PREFIX}/lib"
      "-DCMAKE_INCLUDE_PATH=${LUMAX_PIXI_PREFIX}/include"
      "-DCMAKE_EXE_LINKER_FLAGS=-L${LUMAX_PIXI_PREFIX}/lib"
      "-DBoost_ROOT=${LUMAX_PIXI_PREFIX}"
      "-DBOOST_USE_STATIC=OFF"
      "-DLUMAX_PIXI_PREFIX=${LUMAX_PIXI_PREFIX}"
    )
  fi

  if [[ -n "${sign_app}" ]]; then
    if [[ -n "${APPLE_CODESIGN_IDENTITY:-}" ]]; then
      cmake_args+=("-DAPPLE_CODESIGN_IDENTITY=${APPLE_CODESIGN_IDENTITY}")
    else
      echo "Please set the APPLE_CODESIGN_IDENTITY environment variable or use --skip-codesign"
      exit 1
    fi
  fi

  # Publisher metadata
  if [[ -n "$publisher_name" ]]; then
    cmake_args+=("-DSUNSHINE_PUBLISHER_NAME=${publisher_name}")
  fi
  if [[ -n "$publisher_website" ]]; then
    cmake_args+=("-DSUNSHINE_PUBLISHER_WEBSITE=${publisher_website}")
  fi
  if [[ -n "$publisher_issue_url" ]]; then
    cmake_args+=("-DSUNSHINE_PUBLISHER_ISSUE_URL=${publisher_issue_url}")
  fi

  # Cmake stuff here
  mkdir -p "${build_dir}"
  echo "cmake args:"
  echo "${cmake_args[@]}"
  cmake "${cmake_args[@]}"
  return 0
}

function run_step_build() {
  echo "Running step: Build"
  cmake --build "${build_dir}" -j "${num_processors}"
  return 0
}

function run_step_dmg() {
  echo "Running step: Creating DMG package"

  # This variable is needed by cmake/packaging/macos.cmake
  SHOULD_SIGN=false
  if [[ -n "${sign_app}" ]]; then
    SHOULD_SIGN=true
  fi
  export SHOULD_SIGN

  # The DragNDrop staging directory survives between runs, so files from an earlier
  # package - an older web index.html sitting next to newer chunks - leak into the next
  # DMG. Package from an empty artifacts directory every time.
  rm -rf "${build_dir}/cpack_artifacts"

  cpack -G DragNDrop --config "${build_dir}/CPackConfig.cmake" --verbose

  if [[ -n "${sign_app}" && -n "${notarize}" ]]; then
    local staging="${build_dir}/cpack_artifacts/_CPack_Packages/Darwin/DragNDrop/Lumax"
    local orig_dmg="${build_dir}/cpack_artifacts/Lumax.dmg"
    local rw_dmg="${build_dir}/cpack_artifacts/Lumax-rw.dmg"
    local mount_dir="${build_dir}/cpack_artifacts/dmg-mount"

    # Notarize and staple both bundled apps before updating the DMG so Gatekeeper
    # does not apply App Translocation to Install Lumax.app on another Mac.
    for app in "Install Lumax.app" ".Lumax/Lumax.app"; do
      echo "Notarizing ${app}..."
      # notarytool only accepts .zip/.pkg/.dmg, so ship the bundle as a zip and
      # staple the resulting ticket back onto the bundle itself. The zip lives
      # outside the staging directory so the rebuilt DMG never contains it.
      zip_path="$(mktemp -d)/$(basename "${app}").zip"
      ditto -c -k --sequesterRsrc --keepParent "${staging}/${app}" "${zip_path}"
      time xcrun notarytool submit "${zip_path}" \
        --keychain-profile "notarytool-password" \
        --wait \
        --timeout 15m
      xcrun stapler staple -v "${staging}/${app}"
      rm -f "${zip_path}"
    done

    rm -rf "${rw_dmg}" "${mount_dir}"
    hdiutil convert "${orig_dmg}" -format UDRW -o "${rw_dmg}"
    mkdir -p "${mount_dir}"
    hdiutil attach "${rw_dmg}" -mountpoint "${mount_dir}" -nobrowse -noautoopen
    for app in "Install Lumax.app" ".Lumax/Lumax.app"; do
      rm -rf "${mount_dir}/${app}"
      ditto "${staging}/${app}" "${mount_dir}/${app}"
    done
    hdiutil detach "${mount_dir}" || hdiutil detach -force "${mount_dir}"
    rmdir "${mount_dir}"
    rm -f "${orig_dmg}"
    hdiutil convert "${rw_dmg}" -format UDZO -imagekey zlib-level=9 -o "${orig_dmg}"
    rm -f "${rw_dmg}"

    time xcrun notarytool submit "${orig_dmg}" \
      --keychain-profile "notarytool-password" \
      --wait \
      --timeout 15m
    xcrun stapler staple -v "${orig_dmg}"
  fi
  return 0
}

function run_install() {
  case "$step" in
    deps)
      run_step_deps
      ;;
    cmake)
      run_step_cmake
      ;;
    build)
      run_step_build
      ;;
    dmg)
      run_step_dmg
      ;;
    all)
      run_step_cmake
      run_step_build
      run_step_dmg
      ;;
    *)
      echo "Invalid step: $step"
      echo "Valid steps are: deps, cmake, build, dmg, all"
      exit 1
      ;;
  esac
  return 0
}

# Parse named arguments
while getopts ":h-:" opt; do
  case ${opt} in
    h ) _usage 0 ;;
    - )
      case "${OPTARG}" in
        help) _usage 0 ;;
        num-processors=*)
          num_processors="${OPTARG#*=}"
          ;;
        publisher-name=*)
          publisher_name="${OPTARG#*=}"
          ;;
        publisher-website=*)
          publisher_website="${OPTARG#*=}"
          ;;
        publisher-issue-url=*)
          publisher_issue_url="${OPTARG#*=}"
          ;;
        step=*)
          step="${OPTARG#*=}"
          ;;
        debug)
          build_type="Debug"
          ;;
        build-docs)
          build_docs="ON"
          ;;
        skip-tests)
          build_tests="OFF"
          ;;
        skip-codesign)
         sign_app=""
          ;;
        skip-notarize)
         notarize=""
          ;;
        *)
          echo "Invalid option: --${OPTARG}" 1>&2
          _usage 1
          ;;
      esac
      ;;
    \? )
      echo "Invalid option: -${OPTARG}" 1>&2
      _usage 1
      ;;
    *)
      echo "Unexpected option state: ${opt}" 1>&2
      _usage 1
      ;;
  esac
done
shift $((OPTIND -1))

# get directory of this script
script_dir="$( cd "$( dirname "${BASH_SOURCE[0]}" )" >/dev/null 2>&1 && pwd )"
build_dir="${LUMAX_BUILD_DIR:-$script_dir/../cmake-build-macos-app}"
echo "Script Directory: $script_dir"
echo "Build Directory: $build_dir"
mkdir -p "$build_dir"

run_install
