import argparse
import logging
import os
import shutil

import atlas_file_hosts
import common_dirs
from atlas_deps_filelist import files_to_download as raw_files_to_download
from download_utils import download_file_with_resume, sync_files
from logger import setup_logger

logger = logging.getLogger(__name__)

# IFW is published with atlas_deps but needed only by the macOS packaging job.
_macos_ifw = [
    item
    for item in raw_files_to_download
    if item["filename"].startswith("qt-ifw-")
    and item["filename"].endswith("-macos-universal.7z")
]


def download_atlas_deps():
    if common_dirs.is_internal_dev_environment():
        logger.info("skip downloading atlas deps")
        return
    files_to_download = atlas_file_hosts.with_static_urls(
        [item for item in raw_files_to_download if item not in _macos_ifw],
        static_subdir="atlas_deps",
    )
    sync_files(
        files_to_download,
        os.path.join(common_dirs.atlas_repository_dir(), "atlas_deps"),
        preserve_relpaths=[item["filename"] for item in _macos_ifw],
    )


def download_macos_qt_ifw(destination: str) -> None:
    if len(_macos_ifw) != 1:
        raise RuntimeError(
            "Expected one universal macOS Qt IFW archive in atlas_deps_filelist.py"
        )
    package = _macos_ifw[0]
    if common_dirs.is_internal_dev_environment():
        # The installer checks the pinned SHA-256 before extraction.
        shutil.copyfile(
            os.path.join(common_dirs.static_src_package_dir(), package["filename"]),
            destination,
        )
        return

    # A one-file sync of atlas_deps/ would prune all the other cached archives.
    (item,) = atlas_file_hosts.with_static_urls(_macos_ifw, static_subdir="atlas_deps")
    if not download_file_with_resume(
        item["url"],
        item["fallback_url"],
        destination,
        item["expected_size"],
        item["expected_sha256"],
    ):
        raise RuntimeError(f"Failed to download {item['filename']}")


if __name__ == "__main__":
    logger = setup_logger()
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "--macos-qt-ifw",
        metavar="FILE",
        help="Download only the macOS installer tools to FILE.",
    )
    args = parser.parse_args()
    if args.macos_qt_ifw:
        download_macos_qt_ifw(args.macos_qt_ifw)
    else:
        download_atlas_deps()
