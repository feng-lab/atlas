"""Install the Qt Installer Framework tools used to package Atlas."""

import argparse
import logging
import os
import shutil
import stat
import subprocess
import tempfile
from pathlib import Path

import common_dirs
from download_atlas_deps import download_macos_qt_ifw
from download_utils import download_file_with_resume, validate_checksum
from logger import setup_logger

logger = logging.getLogger(__name__)

IFW_BUILD = "4.11.1-0-202612021339"
REQUIRED_TOOLS = ("archivegen", "binarycreator", "installerbase", "repogen")
if common_dirs.is_mac():
    IFW_BUILD = "4.11.0-0-202603311245"
    REQUIRED_TOOLS += ("maintenanceToolUpdater",)

# The maintenance component uses the full release, while Qt installs by series.
IFW_VERSION = IFW_BUILD.partition("-")[0]
IFW_SERIES = IFW_VERSION.rsplit(".", 1)[0]


def _download_archive() -> Path:
    series_id = IFW_SERIES.replace(".", "")
    package = f"qt.tools.ifw.{series_id}"
    repository = "https://download.qt.io/online/qtsdkrepository"
    if common_dirs.is_windows():
        host = "windows_x86"
        archive_name = "ifw-win-x64.7z"
        size = 57_754_522
        sha256 = "f97a2911755d0d7022e12b1e87eafa130e4a22ab3bacbc49d47b314e89983b6f"
    elif common_dirs.is_linux():
        host = "linux_x64"
        archive_name = "ifw-linux-x64.7z"
        size = 66_763_998
        sha256 = "99da2da1ea1ada93e2e7229007b78a5bb4b9015c0a2f17bf6aa72e957114e044"
    elif common_dirs.is_mac():
        # Use the universal build until Qt publishes both required architectures.
        host = "mac_x64"
        repository = "https://mirrors.aliyun.com/qt/online/qtsdkrepository"
        archive_name = "ifw-mac-universal.7z"
        size = 115_139_148
        sha256 = "140397cb4776a00a8efb76e5b8a362f8e6adc9a213da7a074e81b9b912f0c8f3"
    else:
        raise RuntimeError("Unsupported platform for Qt Installer Framework")

    # deploy_atlas.py patches installerbase in place. Cache the original archive
    # so every build starts with the same verified tools.
    archive = Path.home() / ".cache" / "atlas" / "qt-ifw" / f"{IFW_BUILD}{archive_name}"
    archive.parent.mkdir(parents=True, exist_ok=True)
    if common_dirs.is_mac() and (
        common_dirs.is_internal_dev_environment()
        or os.getenv("GITHUB_ACTIONS") == "true"
        or os.getenv("ATLAS_FILE_HOST_PRIMARY")
    ):
        # The local mirror and Atlas hosts must supply the same pinned archive.
        download_macos_qt_ifw(str(archive))
        if not validate_checksum(archive, sha256):
            raise RuntimeError(f"Qt IFW SHA-256 mismatch for {archive}")
        return archive

    url = f"{repository}/{host}/ifw/tools_ifw_{series_id}/{package}/{archive.name}"
    if not download_file_with_resume(
        url, "", str(archive), expected_size=size, expected_sha256=sha256
    ):
        raise RuntimeError(f"Could not download and verify Qt IFW from {url}")

    return archive


def _validate_tools(root: Path) -> None:
    suffix = ".exe" if common_dirs.is_windows() else ""
    for name in REQUIRED_TOOLS:
        tool = root / "bin" / f"{name}{suffix}"
        if not tool.is_file():
            raise RuntimeError(f"Missing Qt IFW tool: {tool}")
        if common_dirs.is_linux():
            # Some 7-Zip extractors do not preserve Unix execute permissions.
            tool.chmod(tool.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
        if not os.access(tool, os.X_OK):
            raise RuntimeError(f"Qt IFW tool is not executable: {tool}")
        if common_dirs.is_mac():
            result = subprocess.run(
                ["/usr/bin/lipo", "-archs", tool],
                check=False,
                capture_output=True,
                text=True,
            )
            if result.returncode or not {"arm64", "x86_64"}.issubset(
                result.stdout.split()
            ):
                raise RuntimeError(
                    f"Expected universal arm64 and x86_64 Qt IFW tool {tool}, "
                    f"got {result.stdout.strip() or result.stderr.strip()}"
                )


def install_qt_ifw(qt_root: Path) -> None:
    root = qt_root / "Tools" / "QtInstallerFramework" / IFW_SERIES
    # Self-hosted Macs can reuse a complete universal installation.
    if common_dirs.is_mac() and root.is_dir():
        try:
            _validate_tools(root)
        except RuntimeError as error:
            logger.warning("Reinstalling Qt IFW at %s: %s", root, error)
        else:
            logger.info("Using universal Qt IFW at %s", root)
            return

    archive = _download_archive()
    root.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=root.parent, prefix=".atlas-ifw-") as tmp:
        stage = Path(tmp) / "ifw"
        common_dirs.unpack_file_to_folder(str(archive), str(stage))
        _validate_tools(stage)
        if root.exists():
            shutil.copytree(stage, root, dirs_exist_ok=True)
        else:
            stage.rename(root)
    logger.info("Installed Qt IFW %s in %s", IFW_BUILD, root)


if __name__ == "__main__":
    setup_logger()
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qt-root", type=Path, default=Path.home() / "Qt")
    install_qt_ifw(parser.parse_args().qt_root)
