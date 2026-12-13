#!/usr/bin/env bash
set -euo pipefail

if [ "$(uname -s)" != "Darwin" ]; then
  echo "Error: install_qt_ifw_macos.sh is only supported on macOS." >&2
  exit 1
fi

QT_ROOT="${QT_ROOT:-${HOME}/Qt}"
IFW_VERSION="${ATLAS_QT_IFW_VERSION:-4.11}"
IFW_PACKAGE_NAME="${ATLAS_QT_IFW_PACKAGE_NAME:-qt.tools.ifw.411}"
IFW_PACKAGE_VERSION="${ATLAS_QT_IFW_PACKAGE_VERSION:-4.11.0-0-202603311245}"
IFW_ARCHIVE="${ATLAS_QT_IFW_ARCHIVE:-ifw-mac-universal.7z}"
IFW_SHA256="${ATLAS_QT_IFW_SHA256:-140397cb4776a00a8efb76e5b8a362f8e6adc9a213da7a074e81b9b912f0c8f3}"
IFW_REPOSITORY_URL="${ATLAS_QT_IFW_REPOSITORY_URL:-https://mirrors.aliyun.com/qt/online/qtsdkrepository/mac_x64/ifw/tools_ifw_411}"
IFW_ROOT="${ATLAS_QT_IFW_ROOT:-${QT_ROOT}/Tools/QtInstallerFramework/${IFW_VERSION}}"

required_tools=(
  binarycreator
  archivegen
  installerbase
  maintenanceToolUpdater
  repogen
)

ifw_has_required_tools() {
  local root="$1"
  local tool archs
  for tool in "${required_tools[@]}"; do
    # Qt's 4.11.1 archive is named "universal" but contains Intel-only tools.
    if [ ! -x "${root}/bin/${tool}" ]; then
      return 1
    fi
    # Xcode 27's lipo rejects multiple architectures in one -verify_arch call.
    archs="$(/usr/bin/lipo -archs "${root}/bin/${tool}")" || return 1
    if [[ " ${archs} " != *" x86_64 "* || " ${archs} " != *" arm64 "* ]]; then
      echo "Unsupported architectures for ${root}/bin/${tool}: ${archs}" >&2
      return 1
    fi
  done
  return 0
}

if ifw_has_required_tools "${IFW_ROOT}"; then
  echo "Qt IFW ${IFW_VERSION} already available at ${IFW_ROOT}"
  exit 0
fi

tmp_parent="${RUNNER_TEMP:-${TMPDIR:-/tmp}}"
tmp_dir="$(mktemp -d "${tmp_parent%/}/atlas-qt-ifw.XXXXXX")"
cleanup() {
  rm -rf "${tmp_dir}"
}
trap cleanup EXIT

archive_path="${tmp_dir}/${IFW_ARCHIVE}"
stage_root="${tmp_dir}/QtInstallerFramework-${IFW_VERSION}"

# Prefer Qt's official download URL. For now Atlas hosts IFW 4.11.0 because
# Qt removed it and 4.11.1 ships Intel-only tools. Once a newer Qt release
# passes ifw_has_required_tools for both architectures, switch CI and standalone
# installs back to download.qt.io and update the version and SHA-256 above.
# The hosted Atlas job starts without the external library job's atlas_deps folder.
if [[ -z "${ATLAS_QT_IFW_REPOSITORY_URL:-}" && ( "${GITHUB_ACTIONS:-}" == true || -n "${ATLAS_FILE_HOST_PRIMARY:-}" ) ]]; then
  python "$(dirname "$0")/download_atlas_deps.py" --macos-qt-ifw "${archive_path}"
else
  # Allow standalone installation without Atlas's file host configuration.
  download_url="${IFW_REPOSITORY_URL}/${IFW_PACKAGE_NAME}/${IFW_PACKAGE_VERSION}${IFW_ARCHIVE}"
  echo "Downloading Qt IFW ${IFW_VERSION} from ${download_url}"
  curl -fL --retry 3 --retry-delay 2 "${download_url}" -o "${archive_path}"
fi

printf "%s  %s\n" "${IFW_SHA256}" "${archive_path}" | LC_ALL=C shasum -a 256 -c -

mkdir -p "${stage_root}"
/usr/bin/tar -xf "${archive_path}" -C "${stage_root}"

if ! ifw_has_required_tools "${stage_root}"; then
  echo "Error: expected universal x86_64 and arm64 Qt IFW tools under ${stage_root}/bin." >&2
  exit 1
fi

mkdir -p "$(dirname "${IFW_ROOT}")"
rm -rf "${IFW_ROOT}"
mv "${stage_root}" "${IFW_ROOT}"

echo "Qt IFW ${IFW_VERSION} installed at ${IFW_ROOT}"
