import errno
import glob
import json
import logging
import os
import re
import shutil
import stat
import subprocess
import sys
import tarfile
import tempfile
import time
import zipfile

from packaging import version

logger = logging.getLogger(__name__)
_resolved_host_sdk_metadata_cache = None


def is_windows() -> bool:
    return sys.platform.startswith("win")


def is_mac() -> bool:
    return sys.platform.startswith("darwin")


def is_linux() -> bool:
    return sys.platform.startswith("linux")


def use_clang_cl() -> bool:
    return True


def windows_visual_studio_major_version() -> str:
    return "17"


def windows_visual_studio_year() -> str:
    return "2022"


def windows_visual_studio_generator() -> str:
    return (
        f"Visual Studio {windows_visual_studio_major_version()} "
        f"{windows_visual_studio_year()}"
    )


def windows_native_platform_toolset() -> str:
    return "v143"


def windows_msbuild_platform_toolset() -> str:
    return "ClangCL" if use_clang_cl() else windows_native_platform_toolset()


def llvm_install_dir_candidates() -> list[str]:
    assert is_windows()
    return [os.path.join(atlas_repository_dir(), "llvm"), r"C:\Program Files\LLVM"]


def llvm_install_dir() -> str:
    assert is_windows()
    for candidate in llvm_install_dir_candidates():
        if os.path.exists(os.path.join(candidate, "bin", "clang-cl.exe")):
            return candidate
    raise AssertionError(
        "LLVM not found; tried: " + ", ".join(llvm_install_dir_candidates())
    )


def llvm_bin_dir() -> str:
    assert is_windows()
    return os.path.join(llvm_install_dir(), "bin")


def clang_cl_binary() -> str:
    assert is_windows()
    res = os.path.join(llvm_bin_dir(), "clang-cl.exe")
    assert os.path.exists(res), res
    return res


def lld_link_binary() -> str:
    assert is_windows()
    res = os.path.join(llvm_bin_dir(), "lld-link.exe")
    assert os.path.exists(res), res
    return res


def llvm_tools_version() -> str:
    assert is_windows()
    res = subprocess.run(
        [clang_cl_binary(), "--version"],
        shell=False,
        check=False,
        text=True,
        capture_output=True,
    )
    output = (res.stdout or "") + (res.stderr or "")
    assert res.returncode == 0, output
    match = re.search(r"clang version\s+([0-9]+(?:\.[0-9]+){1,3})", output)
    assert match, output
    return match.group(1)


def windows_vc_redist_dirname(component: str) -> str:
    assert component
    return (
        f"Microsoft.VC{windows_native_platform_toolset().removeprefix('v')}.{component}"
    )


def use_ninja() -> bool:
    return True


def curr_dir() -> str:
    return os.path.abspath(os.path.dirname(__file__))


def atlas_repository_dir() -> str:
    res = os.path.normpath(os.path.join(curr_dir(), ".."))
    assert os.path.exists(res)
    return res


def atlas_util_dir() -> str:
    res = os.path.join(atlas_repository_dir(), "util")
    assert os.path.exists(res)
    return res


def atlas_src_dir() -> str:
    res = os.path.join(atlas_repository_dir(), "src")
    assert os.path.exists(res)
    return res


def ext_dir() -> str:
    res = os.path.join(atlas_src_dir(), "3rdparty")
    assert os.path.exists(res)
    return res


def ext_build_dir() -> str:
    res = os.path.join(atlas_src_dir(), "3rdparty", "build")
    if not os.path.exists(res):
        os.mkdir(res)
    assert os.path.exists(res)
    return res


def ext_conda_build_dir() -> str:
    res = os.path.join(ext_build_dir(), "conda_build")
    if not os.path.exists(res):
        os.mkdir(res)
    assert os.path.exists(res)
    return res


def atlas_dir() -> str:
    res = os.path.join(atlas_src_dir(), "atlas")
    assert os.path.exists(res)
    return res


def img_dir() -> str:
    res = os.path.join(atlas_src_dir(), "img")
    assert os.path.exists(res)
    return res


def python_package_dir() -> str:
    res = os.path.join(atlas_src_dir(), "python")
    assert os.path.exists(res)
    return res


def resource_dir() -> str:
    res = os.path.join(atlas_dir(), "Resources")
    assert os.path.exists(res)
    return res


def static_deploy_folder() -> str:
    return os.path.join(
        os.path.expanduser("~"), "Dropbox", "code", "my", "proxy", "static"
    )


def is_internal_dev_environment() -> bool:
    # Internal/dev environment detection currently keys off the presence of the
    # local private static Atlas mirror.
    return (
        os.path.exists(static_deploy_folder())
        and os.path.exists(os.path.join(static_deploy_folder(), "atlas_deps"))
        and os.path.exists(os.path.join(static_deploy_folder(), "atlas_test_data"))
    )


def static_src_package_dir() -> str:
    res = os.path.join(static_deploy_folder(), "atlas_deps")
    assert os.path.exists(res)
    return res


def static_atlas_runtime_assets_dir() -> str:
    res = os.path.join(static_deploy_folder(), "atlas_runtime_assets")
    assert os.path.exists(res)
    return res


def src_package_dir() -> str:
    if is_internal_dev_environment():
        res = static_src_package_dir()
    else:
        res = os.path.join(atlas_repository_dir(), "atlas_deps")
        assert os.path.exists(res)
    return res


def atlas_runtime_assets_dir() -> str:
    static_dir = os.path.join(static_deploy_folder(), "atlas_runtime_assets")
    if os.path.exists(static_dir):
        return static_dir

    res = os.path.join(atlas_repository_dir(), "atlas_runtime_assets")
    assert os.path.exists(res)
    return res


def static_atlas_test_data_dir() -> str:
    res = os.path.join(static_deploy_folder(), "atlas_test_data")
    assert os.path.exists(res)
    return res


def atlas_test_data_dir() -> str:
    if is_internal_dev_environment():
        res = static_atlas_test_data_dir()
    else:
        res = os.path.join(atlas_repository_dir(), "atlas_test_data")
        assert os.path.exists(res)
    return res


def atlas_build_dir() -> str:
    if use_ninja():
        res = os.path.join(atlas_repository_dir(), "cmake-build-release-ninja")
    else:
        res = os.path.join(atlas_repository_dir(), "cmake-build-release")
    if not os.path.exists(res):
        os.mkdir(res)
    assert os.path.exists(res)
    return res


def python_package_build_dir() -> str:
    if use_ninja():
        res = os.path.join(atlas_repository_dir(), "cmake-build-python-ninja")
    else:
        res = os.path.join(atlas_repository_dir(), "cmake-build-python")
    if not os.path.exists(res):
        os.mkdir(res)
    assert os.path.exists(res)
    return res


def atlas_binary_dir() -> str:
    res = os.path.join(atlas_build_dir(), "src", "atlas")
    if not use_ninja() and sys.platform.startswith("win32"):
        res = os.path.join(atlas_build_dir(), "src", "atlas", "Release")
    assert os.path.exists(res)
    return res


def deploy_target_dir() -> str:
    return os.path.join(atlas_repository_dir(), "deploy")


def _cmake_binary_for_host_sdk_resolver() -> str:
    try:
        return get_cmake_binary()
    except Exception:
        fallback = shutil.which("cmake")
        if fallback:
            return fallback
        raise


def _resolved_host_sdk_metadata() -> dict[str, str]:
    global _resolved_host_sdk_metadata_cache
    if _resolved_host_sdk_metadata_cache is not None:
        return _resolved_host_sdk_metadata_cache

    resolver_script = os.path.join(
        atlas_repository_dir(), "src", "cmake", "AtlasHostSdk.cmake"
    )
    assert os.path.exists(resolver_script), (
        f"Host SDK resolver script missing: {resolver_script}"
    )

    fd, output_json = tempfile.mkstemp(prefix="atlas-host-sdks-", suffix=".json")
    os.close(fd)
    try:
        res = subprocess.run(
            [
                _cmake_binary_for_host_sdk_resolver(),
                f"-DATLAS_HOST_SDK_OUTPUT_JSON={output_json}",
                "-P",
                resolver_script,
            ],
            shell=False,
            check=False,
            capture_output=True,
            text=True,
        )
        if res.returncode != 0:
            raise AssertionError(
                "Host SDK resolution via CMake failed.\n"
                f"command: {_cmake_binary_for_host_sdk_resolver()} -DATLAS_HOST_SDK_OUTPUT_JSON=... -P {resolver_script}\n"
                f"stdout:\n{res.stdout}\n"
                f"stderr:\n{res.stderr}"
            )

        with open(output_json, mode="r", encoding="utf-8") as f:
            metadata = json.load(f)
    finally:
        if os.path.exists(output_json):
            os.remove(output_json)

    required_keys = [
        "qt_host_path",
        "qt_version",
        "qtifw_bin_dir",
        "vulkan_sdk_root",
        "vulkan_sdk_version",
        "vulkan_sdk",
        "vulkan_sdk_bin_dir",
    ]
    missing_keys = [key for key in required_keys if key not in metadata]
    assert not missing_keys, (
        "Host SDK resolver returned incomplete metadata; missing keys: "
        + ", ".join(missing_keys)
    )

    _resolved_host_sdk_metadata_cache = metadata
    return metadata


def qt_install_dir() -> str:
    res = os.path.dirname(os.path.dirname(qt_base_dir()))
    assert os.path.exists(res)
    return res


def qt_compiler_name() -> str:
    res = os.path.basename(qt_base_dir())
    assert res
    return res


def qmake_bin_name() -> str:
    if sys.platform.startswith("win32"):
        return "qmake.exe"
    else:
        return "qmake"


def qt_ver() -> str:
    res = os.path.basename(os.path.dirname(qt_base_dir()))
    assert res, "No valid QT versions found."
    return res


def qt_base_dir() -> str:
    res = _resolved_host_sdk_metadata()["qt_host_path"]
    assert os.path.exists(res)
    return res


def qt_bin_dir() -> str:
    return os.path.join(qt_base_dir(), "bin")


def qmake_bin() -> str:
    return os.path.join(qt_bin_dir(), qmake_bin_name())


def qt_installer_framework_ver() -> str:
    res = os.path.basename(os.path.dirname(qt_installer_framework_bin_dir()))
    assert res
    return res


def qt_installer_framework_bin_dir() -> str:
    res = _resolved_host_sdk_metadata()["qtifw_bin_dir"]
    assert os.path.exists(res)
    return res


def vulkan_SDK_dir() -> str:
    res = _resolved_host_sdk_metadata()["vulkan_sdk_root"]
    assert os.path.exists(res)
    return res


def _vulkan_SDK_bin_folder_name() -> str:
    if is_windows():
        return "Bin"
    elif is_mac():
        return "macOS/bin"
    else:
        return "x86_64/bin"


def vulkan_SDK_ver() -> str:
    res = _resolved_host_sdk_metadata()["vulkan_sdk_version"]
    assert res, "No valid vulkan SDK versions found."
    return res


def _vulkan_SDK_env_folder_name() -> str:
    if is_windows():
        return ""
    elif is_mac():
        return "macOS"
    else:
        return "x86_64"


def vulkan_SDK_env_dir() -> str:
    res = _resolved_host_sdk_metadata()["vulkan_sdk"]
    assert os.path.exists(res)
    return res


def vulkan_SDK_bin_dir() -> str:
    res = _resolved_host_sdk_metadata()["vulkan_sdk_bin_dir"]
    assert os.path.exists(res)
    return res


def vs_install_dir() -> str:
    assert sys.platform.startswith("win32")

    vsinstalldir = (
        rf"C:\Program Files\Microsoft Visual Studio\{windows_visual_studio_year()}"
        r"\Community"
    )
    if not os.path.exists(vsinstalldir):
        vsinstalldir = (
            rf"C:\Program Files\Microsoft Visual Studio\{windows_visual_studio_year()}"
            r"\Enterprise"
        )
    assert os.path.exists(vsinstalldir)

    return vsinstalldir


def vc_redist_dir() -> str:
    assert sys.platform.startswith("win32")

    vc_redist_version_filename = os.path.join(
        vs_install_dir(),
        "VC",
        "Auxiliary",
        "Build",
        "Microsoft.VCRedistVersion.default.txt",
    )
    assert os.path.exists(vc_redist_version_filename)
    with open(vc_redist_version_filename, mode="r", encoding="utf-8") as f:
        vc_redist_version = f.readline().rstrip()

    res = os.path.join(vs_install_dir(), "VC", "Redist", "MSVC", vc_redist_version)
    assert os.path.exists(res)
    return res


def vc_CRT_redist_dir() -> str:
    assert sys.platform.startswith("win32")

    res = os.path.join(vc_redist_dir(), "x64", windows_vc_redist_dirname("CRT"))
    assert os.path.exists(res)
    return res


def vc_CXXAMP_redist_dir() -> str:
    assert sys.platform.startswith("win32")

    res = os.path.join(vc_redist_dir(), "x64", windows_vc_redist_dirname("CXXAMP"))
    assert os.path.exists(res)
    return res


def vc_OpenMP_redist_dir() -> str:
    assert sys.platform.startswith("win32")

    res = os.path.join(vc_redist_dir(), "x64", windows_vc_redist_dirname("OpenMP"))
    assert os.path.exists(res)
    return res


def installed_intel_sw_dir_candidates() -> list[str]:
    if is_windows():
        return [os.path.join("C:", os.sep, "Program Files (x86)", "Intel", "oneAPI")]
    return [
        os.path.join(os.sep, "opt", "intel", "oneapi"),
        os.path.join(os.path.expanduser("~"), "oneapi"),
    ]


def oneapi_pip_dir() -> str:
    assert is_windows() or is_linux()
    return os.path.join(ext_build_dir(), "oneapi-pip")


def oneapi_pip_intel_dir() -> str:
    assert is_windows() or is_linux()
    if is_windows():
        return os.path.join(oneapi_pip_dir(), "Library")
    return oneapi_pip_dir()


def _is_valid_oneapi_pip_intel_dir(candidate: str) -> bool:
    if not (is_windows() or is_linux()) or not candidate:
        return False

    if is_windows():
        required_paths = [
            os.path.join(candidate, "include", "mkl.h"),
            os.path.join(candidate, "include", "fftw", "fftw3.h"),
            os.path.join(candidate, "lib", "mkl_intel_lp64.lib"),
            os.path.join(candidate, "lib", "mkl_tbb_thread.lib"),
            os.path.join(candidate, "lib", "mkl_core.lib"),
            os.path.join(candidate, "lib", "cmake", "tbb", "TBBConfig.cmake"),
            os.path.join(candidate, "bin", "tbb12.dll"),
            os.path.join(candidate, "bin", "tbbmalloc.dll"),
            os.path.join(candidate, "bin", "tbbmalloc_proxy.dll"),
        ]
    else:
        required_paths = [
            os.path.join(candidate, "include", "mkl.h"),
            os.path.join(candidate, "include", "fftw", "fftw3.h"),
            os.path.join(candidate, "lib", "libmkl_intel_lp64.a"),
            os.path.join(candidate, "lib", "libmkl_tbb_thread.a"),
            os.path.join(candidate, "lib", "libmkl_core.a"),
            os.path.join(candidate, "lib", "cmake", "tbb", "TBBConfig.cmake"),
            os.path.join(candidate, "lib", "libtbb.so"),
            os.path.join(candidate, "lib", "libtbb.so.12"),
            os.path.join(candidate, "lib", "libtbbmalloc.so"),
            os.path.join(candidate, "lib", "libtbbmalloc_proxy.so"),
        ]
    return all(os.path.exists(path) for path in required_paths)


def _is_valid_intel_sw_dir(candidate: str) -> bool:
    if not candidate:
        return False
    if _is_valid_oneapi_pip_intel_dir(candidate):
        return True
    if not os.path.exists(os.path.join(candidate, "mkl", "latest")):
        return False
    if is_windows():
        return os.path.exists(os.path.join(candidate, "tbb", "latest", "lib", "cmake"))
    return True


def intel_sw_dir() -> str:
    if is_windows() or is_linux():
        candidates = [
            oneapi_pip_intel_dir(),
            *installed_intel_sw_dir_candidates(),
        ]
        for candidate in candidates:
            if _is_valid_intel_sw_dir(candidate):
                return candidate

        raise AssertionError("Intel oneAPI not found; tried: " + ", ".join(candidates))

    bundled_dir = os.path.join(ext_build_dir(), "oneapi")
    candidates = [bundled_dir, *installed_intel_sw_dir_candidates()]
    for candidate in candidates:
        if _is_valid_intel_sw_dir(candidate):
            return candidate

    package_patterns = []
    if is_mac():
        package_patterns = ["oneapi-mkl-*-macos-x64.tar.xz"]

    tried = list(candidates)
    last_exc = None
    for package_pattern in package_patterns:
        tried.append(os.path.join(src_package_dir(), package_pattern))
        try:
            extracted_dir = unpack_tool_to_target_dir(
                src_package_dir(), package_pattern, "oneapi"
            )
        except Exception as exc:
            last_exc = exc
            continue
        if _is_valid_intel_sw_dir(extracted_dir):
            return extracted_dir
        tried.append(extracted_dir)

    raise AssertionError(
        "Intel oneAPI not found; tried: " + ", ".join(tried)
    ) from last_exc


def mkl_dir() -> str:
    intel_dir = intel_sw_dir()
    if _is_valid_oneapi_pip_intel_dir(intel_dir):
        return intel_dir
    return os.path.join(intel_dir, "mkl", "latest")


def tbb_root_dir() -> str:
    if is_mac():
        return ext_build_dir()

    intel_dir = intel_sw_dir()
    if _is_valid_oneapi_pip_intel_dir(intel_dir):
        return intel_dir
    return os.path.join(intel_dir, "tbb", "latest")


def tbb_dir() -> str:
    if is_mac():
        return ext_build_dir()
    return os.path.join(tbb_root_dir(), "lib", "cmake", "tbb")


def tbb_redist_dir() -> str:
    assert is_windows() or is_linux()

    res = os.path.join(tbb_root_dir(), "bin" if is_windows() else "lib")
    assert os.path.exists(res)
    return res


# def assimp_redist_dir() -> str:
#     assert sys.platform.startswith('win32')
#
#     res = os.path.join(ext_build_dir(), 'bin')
#     assert os.path.exists(res)
#     return res


def _curl_version_sort_key(path: str):
    basename = os.path.basename(path)
    match = re.search(
        r"curl-([0-9]+(?:\.[0-9]+)*)(?:[_-]([0-9]+))?-win",
        basename,
        re.IGNORECASE,
    )
    if not match:
        return (version.parse("0"), -1, basename.lower())
    patch_rev = int(match.group(2)) if match.group(2) else 0
    return (version.parse(match.group(1)), patch_rev, basename.lower())


def _find_latest_curl_match(files: str):
    file_list = glob.glob(files)
    if len(file_list) == 0:
        raise Exception("Can not find matching package with pattern: " + files)
    return sorted(file_list, key=_curl_version_sort_key)[-1]


def find_src_package_with_glob(files: str):
    file_list = glob.glob(files)
    if len(file_list) == 1:
        return file_list[0]
    elif len(file_list) == 0:
        raise Exception("Can not find matching package with pattern: " + files)
    else:
        raise Exception("Find more than one matching packages with pattern: " + files)


def remove_old_src_folder_with_glob(folder: str):
    folder_list = glob.glob(folder)
    if len(folder_list) == 1:
        shutil.rmtree(folder_list[0], ignore_errors=False)
    elif len(folder_list) > 1:
        raise Exception("Find more than one matching folders with pattern: " + folder)


def remove_old_src_folders_with_glob(folder: str):
    for existing in glob.glob(folder):
        if os.path.isdir(existing):
            shutil.rmtree(existing, ignore_errors=False, onexc=handleRemoveReadonly)
        else:
            os.remove(existing)


def get_7za_binary() -> str:
    if is_windows():
        return os.path.join(atlas_repository_dir(), "util", "7za.exe")
    else:
        return "7za"


def get_package_top_level_folder(file: str):
    res = ""
    if file.lower().endswith(".zip"):
        with zipfile.ZipFile(file, mode="r") as zf:
            logger.info(zf.namelist())
            res = os.path.commonpath(
                [
                    nm
                    for nm in zf.namelist()
                    if not nm.endswith("/") and not nm.startswith("__MACOSX")
                ]
            )
    elif (
        file.lower().endswith(".tar.gz")
        or file.lower().endswith(".tar.bz2")
        or file.lower().endswith(".tar.xz")
        or file.lower().endswith(".tgz")
    ):
        with tarfile.open(file, mode="r|*") as tf:
            names = [nm for nm in tf.getnames() if not nm == "."]
            res = os.path.commonpath(names)
    elif file.lower().endswith(".7z") and is_mac():
        # macOS ships bsdtar with 7-Zip support. Use the system tool even if
        # another tar (such as GNU tar) appears earlier on PATH.
        names = subprocess.check_output(["/usr/bin/tar", "-tf", file], encoding="utf-8")
        res = os.path.commonpath(names.splitlines())
    elif file.lower().endswith(".7z"):
        cp = subprocess.run(
            [get_7za_binary(), "l", "-slt", "-sccUTF-8", file],
            stdout=subprocess.PIPE,
            encoding="utf-8",
            check=True,
        )
        started = False
        filenames = []
        for line in cp.stdout.splitlines():
            if started:
                if line.startswith("Path = "):
                    filenames.append(line.replace("Path = ", ""))
            else:
                if line.startswith("-------"):
                    started = True
        res = os.path.commonpath(filenames)

    if res.endswith("/") or res.endswith("\\"):
        res = res[:-1]
    return res


def unpack_file_to_folder(file: str, folder: str):
    logger.info(f"unpacking {file}")
    if file.lower().endswith(".zip"):
        with zipfile.ZipFile(file, mode="r") as zf:
            zf.extractall(path=folder)
    elif (
        file.lower().endswith(".tar.gz")
        or file.lower().endswith(".tar.bz2")
        or file.lower().endswith(".tar.xz")
        or file.lower().endswith(".tgz")
    ):
        with tarfile.open(file, mode="r|*") as tf:
            tf.extractall(path=folder)
    elif file.lower().endswith(".7z") and is_mac():
        os.makedirs(folder, exist_ok=True)
        subprocess.run(["/usr/bin/tar", "-xf", file, "-C", folder], check=True)
    elif file.lower().endswith(".7z"):
        subprocess.run(
            [get_7za_binary(), "x", "-y", "-o" + folder, file], shell=False, check=True
        )


def unpack_tool_to_target_dir(
    tool_package_folder: str,
    tool_package_glob_name: str,
    tool_folder_glob_name=None,
    *,
    target_dir: str = ext_build_dir(),
) -> str:
    if tool_folder_glob_name is None:
        tool_folder_glob_name = tool_package_glob_name
    package_name = find_src_package_with_glob(
        os.path.join(tool_package_folder, tool_package_glob_name)
    )
    package_folder = get_package_top_level_folder(package_name)
    if not package_folder:
        package_unpack_folder = os.path.join(
            target_dir, os.path.splitext(os.path.basename(package_name))[0]
        )
    else:
        package_unpack_folder = os.path.join(target_dir, package_folder)
    logger.info(f"package unpack folder: {package_unpack_folder}")
    if not os.path.exists(package_unpack_folder):
        remove_old_src_folder_with_glob(os.path.join(target_dir, tool_folder_glob_name))
        unpack_file_to_folder(
            package_name, target_dir if package_folder else package_unpack_folder
        )
        assert os.path.exists(package_unpack_folder)
    return package_unpack_folder


def install_cmake():
    if is_windows():
        unpack_tool_to_target_dir(src_package_dir(), "cmake*windows*")
    elif is_linux():
        unpack_tool_to_target_dir(src_package_dir(), "cmake*linux*")
    else:
        unpack_tool_to_target_dir(src_package_dir(), "cmake*macos*")


# to install new version of ninja, delete existing binary in atlas/src/3rdparty/build/ninja
def install_ninja():
    target_dir = ext_build_dir()
    if os.path.exists(os.path.join(target_dir, "ninja")) or os.path.exists(
        os.path.join(target_dir, "ninja.exe")
    ):
        return
    if is_windows():
        unpack_file_to_folder(
            os.path.join(src_package_dir(), "ninja-win.zip"), target_dir
        )
    elif is_linux():
        unpack_file_to_folder(
            os.path.join(src_package_dir(), "ninja-linux.zip"), target_dir
        )
        os.chmod(
            os.path.join(target_dir, "ninja"),
            stat.S_IRWXU or stat.S_IXGRP or stat.S_IRGRP or stat.S_IROTH,
        )
    else:
        unpack_file_to_folder(
            os.path.join(src_package_dir(), "ninja-mac.zip"), target_dir
        )
        os.chmod(
            os.path.join(target_dir, "ninja"),
            stat.S_IRWXU or stat.S_IXGRP or stat.S_IRGRP or stat.S_IROTH,
        )


def install_ffmpeg():
    if is_windows():
        unpack_tool_to_target_dir(src_package_dir(), "ffmpeg*win*")
    elif is_linux():
        unpack_tool_to_target_dir(src_package_dir(), "ffmpeg*linux*")
    else:
        if os.path.lexists(os.path.join(ext_build_dir(), "ffmpeg")):
            os.remove(os.path.join(ext_build_dir(), "ffmpeg"))
        unpack_tool_to_target_dir(src_package_dir(), "ffmpeg*intel*")
        os.rename(
            os.path.join(ext_build_dir(), "ffmpeg"),
            os.path.join(ext_build_dir(), "ffmpeg-intel"),
        )
        unpack_tool_to_target_dir(src_package_dir(), "ffmpeg*arm*")
        os.rename(
            os.path.join(ext_build_dir(), "ffmpeg"),
            os.path.join(ext_build_dir(), "ffmpeg-arm"),
        )
        subprocess.run(
            [
                "lipo",
                "-create",
                os.path.join(ext_build_dir(), "ffmpeg-intel"),
                os.path.join(ext_build_dir(), "ffmpeg-arm"),
                "-output",
                os.path.join(ext_build_dir(), "ffmpeg"),
            ],
            cwd=ext_build_dir(),
            shell=False,
            check=True,
        )
        os.remove(os.path.join(ext_build_dir(), "ffmpeg-intel"))
        os.remove(os.path.join(ext_build_dir(), "ffmpeg-arm"))
        subprocess.run(
            ["xattr", "-cr", os.path.join(ext_build_dir(), "ffmpeg")],
            cwd=ext_build_dir(),
            shell=False,
            check=True,
        )
        subprocess.run(
            [
                "codesign",
                "--force",
                "--deep",
                "--sign",
                "-",
                os.path.join(ext_build_dir(), "ffmpeg"),
            ],
            cwd=ext_build_dir(),
            shell=False,
            check=True,
        )
        os.chmod(
            os.path.join(ext_build_dir(), "ffmpeg"),
            stat.S_IRWXU or stat.S_IXGRP or stat.S_IRGRP or stat.S_IROTH,
        )


def find_latest_windows_curl_package() -> str:
    assert is_windows()
    return _find_latest_curl_match(os.path.join(src_package_dir(), "curl-*win64-*.zip"))


def curl_root_dir() -> str:
    assert is_windows()
    root = _find_latest_curl_match(os.path.join(ext_build_dir(), "curl-*win*"))
    assert os.path.isdir(root)
    return root


def curl_bin_dir() -> str:
    assert is_windows()
    res = os.path.join(curl_root_dir(), "bin")
    assert os.path.exists(res)
    return res


def curl_dll_path() -> str:
    assert is_windows()
    res = os.path.join(curl_bin_dir(), "libcurl-x64.dll")
    assert os.path.exists(res)
    return res


def curl_ca_bundle_path() -> str:
    assert is_windows()
    res = os.path.join(curl_bin_dir(), "curl-ca-bundle.crt")
    assert os.path.exists(res)
    return res


def curl_def_path() -> str:
    assert is_windows()
    res = os.path.join(curl_bin_dir(), "libcurl-x64.def")
    assert os.path.exists(res)
    return res


def curl_import_lib_path() -> str:
    assert is_windows()
    return os.path.join(curl_root_dir(), "lib", "libcurl.lib")


def get_cmake_binary() -> str:
    if is_windows():
        cmake_folder = find_src_package_with_glob(
            os.path.join(ext_build_dir(), "cmake-*windows*")
        )
        return os.path.join(cmake_folder, "bin", "cmake")
    elif is_linux():
        cmake_folder = find_src_package_with_glob(
            os.path.join(ext_build_dir(), "cmake-*linux*_64")
        )
        return os.path.join(cmake_folder, "bin", "cmake")
    else:
        cmake_folder = find_src_package_with_glob(
            os.path.join(ext_build_dir(), "cmake-*macos*")
        )
        return os.path.join(cmake_folder, "CMake.app", "Contents", "bin", "cmake")


def get_ctest_binary() -> str:
    if is_windows():
        cmake_folder = find_src_package_with_glob(
            os.path.join(ext_build_dir(), "cmake-*windows*")
        )
        return os.path.join(cmake_folder, "bin", "ctest")
    elif is_linux():
        cmake_folder = find_src_package_with_glob(
            os.path.join(ext_build_dir(), "cmake-*linux*_64")
        )
        return os.path.join(cmake_folder, "bin", "ctest")
    else:
        cmake_folder = find_src_package_with_glob(
            os.path.join(ext_build_dir(), "cmake-*macos*")
        )
        return os.path.join(cmake_folder, "CMake.app", "Contents", "bin", "ctest")


def get_ninja_binary() -> str:
    if is_windows():
        return os.path.join(ext_build_dir(), "ninja.exe")
    else:
        return os.path.join(ext_build_dir(), "ninja")


def get_ffmpeg_binary() -> str:
    if is_windows():
        folder = find_src_package_with_glob(
            os.path.join(ext_build_dir(), "ffmpeg*win*")
        )
        return os.path.join(folder, "bin", "ffmpeg.exe")
    elif is_linux():
        folder = find_src_package_with_glob(
            os.path.join(ext_build_dir(), "ffmpeg*linux*")
        )
        return os.path.join(folder, "bin", "ffmpeg")
    else:
        folder = find_src_package_with_glob(os.path.join(ext_build_dir(), "ffmpeg"))
        return folder


def install_gperf():
    if is_windows():
        unpack_tool_to_target_dir(src_package_dir(), "gperf*-bin*")
    else:
        assert False


def get_gperf_dir() -> str:
    if is_windows():
        folder = find_src_package_with_glob(
            os.path.join(ext_build_dir(), "gperf*-bin*")
        )
        return os.path.join(folder, "bin")
    else:
        assert False


def handleRemoveReadonly(func, path, excinfo):
    """
    Helper for shutil.rmtree error handling on Python 3.12+ using the
    ``onexc`` callback (func, path, excinfo).

    Clears readonly bits when the failure is a permissions error, then
    retries the removal once; otherwise re-raises the original exception.
    """
    if isinstance(excinfo, OSError) and excinfo.errno in (errno.EACCES, errno.EPERM):
        os.chmod(path, stat.S_IRWXU | stat.S_IRWXG | stat.S_IRWXO)  # 0777
        if func is os.open:
            fd = os.open(path, os.O_RDONLY)
            os.close(fd)
        elif func is os.scandir:
            with os.scandir(path) as it:
                list(it)
        else:
            func(path)
        return

    raise excinfo


def rm_tree(path: str, attempts: int = 3):
    if not os.path.exists(path):
        return
    for _ in range(attempts):
        try:
            shutil.rmtree(path, onexc=handleRemoveReadonly)
            return
        except OSError:
            time.sleep(0.5)
    shutil.rmtree(path, ignore_errors=True)


if __name__ == "__main__":
    print(vulkan_SDK_ver())
    print("done")
