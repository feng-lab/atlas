"""Check production paged interpolation in Atlas with a generated TIFF and animations."""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
import platform
import re
import statistics
import struct
import subprocess
import sys
import time
import zipfile
from datetime import UTC, datetime
from itertools import groupby, product
from pathlib import Path

# The 252-voxel interiors of ten level-zero blocks contain two disjoint views.
# The five coarser blocks make the normal cache an irregular 5 x 3 x 1 grid.
WIDTH, HEIGHT, DEPTH = 2520, 160, 64
IRREGULAR = (1280, 768, 256)
PRESSURE = (2048, 256, 256)
HIGH = "High-precision paged interpolation Bool"
SCENES = {"green": "AABA", "reverse": "BBAB", "volume": "AABA", "planar": "AABA"}
MODES = ("auto", "high")
TIMING_ORDER = ("auto", "high", "high", "auto")
TIMING_FRAMES = 9
WARMUP_FRAMES = 2  # Initial setup and brick discovery.
SCHEMA = 2
# Older MoltenVK warns even with blending disabled on the slice and volume
# block-ID attachments. Count those exact warnings without suppressing errors.
KNOWN_BLEND_WARNING = re.compile(
    r"^(?:W\d{4} [^\n\]]*zvulkancontext\.cpp:\d+\] )?"
    r"VK_ERROR_FEATURE_NOT_PRESENT: Blending is enabled for attachment with format "
    r"VK_FORMAT_R32(?:G32B32A32)?_UINT, which does not support it\.$",
    re.MULTILINE,
)


def require(ok, message):
    if not ok:
        raise ValueError(message)


def save(path, data):
    path.write_text(
        json.dumps(data, indent=2, allow_nan=False) + "\n", encoding="utf-8"
    )


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def fixture(path):
    """Classic TIFF, uncompressed single-strip grayscale pages without physical spacing."""
    plane_size = WIDTH * HEIGHT
    entries = 12
    ifd_size = 2 + entries * 12 + 4
    resolution = 8 + DEPTH * ifd_size
    with path.open("xb") as f:
        f.write(struct.pack("<2sHI", b"II", 42, 8))
        for z in range(DEPTH):
            f.write(struct.pack("<H", entries))
            for tag, kind, value in (
                (256, 4, WIDTH),
                (257, 4, HEIGHT),
                (258, 3, 8),
                (259, 3, 1),
                (262, 3, 1),
                (273, 4, resolution + 8 + z * plane_size),
                (277, 3, 1),
                (278, 4, HEIGHT),
                (279, 4, plane_size),
                (282, 5, resolution),
                (283, 5, resolution),
                (296, 3, 1),
            ):
                f.write(struct.pack("<HHII", tag, kind, 1, value))
            f.write(struct.pack("<I", 8 + (z + 1) * ifd_size if z + 1 < DEPTH else 0))
        f.write(struct.pack("<II", 1, 1))
        # Opposite checkerboards flank the green slice. B is a constant-intensity control.
        right = bytes([48]) * (WIDTH // 2)
        for z in range(DEPTH):
            left = bytes([24 if 30 <= z <= 34 else 1]) * (WIDTH // 2)
            for y in range(HEIGHT):
                if z in (12, 50):
                    pair = (240, 16) if (y + (z == 50)) % 2 else (16, 240)
                    left = bytes(pair) * (WIDTH // 4)
                f.write(left + right)


def animation(image, scene, poses, mode):
    def track(value, kind="Switch"):
        return {"keys": [{"time": 0.0, "type": kind, "value": value}]}

    def ramp(start, end):
        return track(
            [
                {"intensity": float(i), "colorL": c, "colorR": c, "split": False}
                for i, c in enumerate((start, end))
            ]
        )

    obj = {
        "Visible Bool": track(True),
        "Full Resolution Rendering Bool": track(True),
        "Show Channel 1 Bool": track(True),
        "Channel 1 Display Range DoubleSpan": track([0.0, 255.0], "Linear"),
        "Compositing StringIntOption": track("MIP Opaque"),
        "Sampling Rate Float": track(1.0, "Linear"),
        "Transfer Function 1 3DTransferFunction": ramp([0, 0, 0, 0], [255] * 4),
        "Show Z Slice Bool": track(scene not in ("volume", "planar", "timing")),
        "Z Slice Position Int": track(32, "Linear"),
        "Slice Channel 1 Colormap ColorMap": ramp([0, 0, 0, 255], [0, 255, 0, 255]),
        "X Cut FloatSpan": track([0, WIDTH], "Linear"),
        "Y Cut FloatSpan": track([0, HEIGHT], "Linear"),
        "Z Cut FloatSpan": track(
            [12.5, 12.5] if scene == "planar" else [0, DEPTH], "Linear"
        ),
        "Bound Box StringIntOption": track("Bound Box"),
    }
    # Omit the property on normal scenes to exercise the saved-file default.
    if mode == "high":
        obj[HIGH] = track(True)
    elif mode == "switch":
        obj[HIGH] = {
            "keys": [
                {"type": "Switch", "time": float(t), "value": t == 2} for t in (0, 2, 4)
            ]
        }
    cameras = []
    for i, pose in enumerate(poses):
        x = 630 if pose == "A" else 1890
        cameras.append(
            {
                "time": float(i),
                "type": "Linear",
                "value": {
                    "Projection Type StringIntOption": "Perspective",
                    "Eye Position Vec3": [x, 80, -768],
                    "Center Position Vec3": [x, 80, 32],
                    "Up Vector Vec3": [0, -1, 0],
                    "Eye Separation Angle Float": 8.0,
                    "Field of View Float": 10.0,
                },
            }
        )
    return {
        "Animation3D": {
            "Version": 1.0,
            "Duration": float(len(poses)),
            "Doc": {
                "Image 100": {
                    "filenames": [str(image)],
                    "catDim": "Z",
                    "catScenes": False,
                    "region": {"start": [0] * 5, "end": [-1] * 5},
                    "scene": 0,
                    "format": "Unknown",
                    "expandXY": True,
                    "expandWithMaxValue": False,
                }
            },
            "100": obj,
            "Camera 3DCamera": {"keys": cameras},
            "Axis": {"Show Axis Bool": track(False)},
            "Lighting": {
                "Anti-Aliasing StringIntOption": track("None"),
                "Transparency StringIntOption": track("Weighted Average"),
            },
        }
    }


def check_log(text):
    require(
        "ignored unknown command line flag from argv" not in text,
        "Atlas ignored a requested flag. Check that the runner matches this build",
    )
    require(
        not re.search(
            r"^[EF]\d{4} |VUID-|Validation (?:Error|Warning)|VK_ERROR_|GL_INVALID|GL_OUT_OF_MEMORY|"
            r"[1-9]\d* failed\)|glMapBuffer failed|^W\d{4} .*uniform",
            KNOWN_BLEND_WARNING.sub("", text),
            re.MULTILINE,
        ),
        "Atlas logged a rendering error or a uniform warning",
    )


def check_adapter(text, backend, device, index):
    if backend == "opengl":
        names = set(re.findall(r"OpenGL Renderer: +(.+)", text))
        require(
            names == {device} and "Backend Caps Source: OpenGL" in text,
            "OpenGL renderer differs from probe or is missing",
        )
    else:
        selected = set(
            re.findall(r"\[(\d+)\] Device Name:\s+(.+?)\s+\(selected\)", text)
        )
        require(
            selected == {(str(index), device)},
            "Vulkan device differs from probe or requested index",
        )


def check_variants(text, backend, scene, mode):
    rows = re.findall(
        r"Paged interpolation: cache=(\(.+?\)) highPrecision=(\w+) stepsPerVoxel=(\S+)[ \t]*$",
        text,
        re.MULTILINE,
    )
    require(
        rows and len(rows) == text.count("Paged interpolation:"),
        "missing or malformed sampling logs",
    )
    shape = PRESSURE if scene == "evict" else IRREGULAR
    grid = 8192 if shape == PRESSURE else 256
    states = []
    for cache, high, steps in rows:
        require(cache == str(shape), "unexpected cache dimensions")
        require(high in ("0", "1", "true", "false"), "invalid precision flag")
        on = high in ("1", "true")
        expected_steps = 0 if on else grid
        require(float(steps) == expected_steps, "wrong interpolation grid")
        states.append((on, expected_steps))
    transitions = [value for value, _ in groupby(states)]
    expected = [False, True, False] if mode == "switch" else [mode == "high"]
    require(
        [on for on, _ in transitions] == expected,
        "precision setting did not take effect",
    )
    stages = {
        "volume": ["raycaster"],
        "timing": ["raycaster"],
        "planar": ["planar"],
    }.get(scene, ["raycaster", "colormap"])
    if backend == "opengl":
        tags = {
            "raycaster": "raycaster",
            "slice_with_colormap": "colormap",
            "slice_with_transfun": "planar",
        }
        used = {
            (tags.get(tag), method)
            for tag, method in re.findall(
                r"GL paged interpolation program: fragment=image3d_(\w+)\.frag method=(\w+)",
                text,
            )
        }
    else:
        used = set(
            re.findall(
                r"VK paged interpolation pipeline: stage=(\w+) method=(\w+)", text
            )
        )
    wanted = {
        (stage, "hardware" if steps else "explicit")
        for stage in stages
        for _, steps in transitions
    }
    require(used == wanted, "missing or incorrect shader variants")
    return {
        "cache": shape,
        "transitions": transitions,
        "variants": sorted(used),
    }


def case_keys(lengths, mixed, grids):
    extents = set(mixed)
    for n in lengths:
        extents.update(((n, 8, 8), (8, n, 8), (8, 8, n)))
    return frozenset(product(extents, grids))


# Keep the original sweep independent of the versioned, smaller shader screens.
FULL_CASES = case_keys(
    range(128, 2049, 64),
    ((192, 320, 128), (320, 128, 192), (128, 192, 320)),
    (0, 256, 8192),
)
FULL_PAIRS = 31233
SCREEN_REVISION = 2
SCREEN_CASES = case_keys((1920, 1984, 2048), ((192, 320, 128),), (256, 8192))
SCREEN_PAIRS = 2054


def check_sweep(sweep, label, expected, pairs):
    require(isinstance(sweep.get("cases"), list), f"missing {label} cases")
    hashes = {}
    total = controls = 0
    for case in sweep["cases"]:
        require(
            isinstance(case, dict) and isinstance(case.get("extent"), list),
            f"malformed {label} case",
        )
        shape, steps = tuple(case["extent"]), case.get("stepsPerVoxel")
        key = (shape, steps)
        require(
            all(type(n) is int for n in (*shape, steps))
            and key in expected
            and key not in hashes,
            f"duplicate or unexpected {label} case",
        )
        required = steps != 8192 or all(n & (n - 1) == 0 for n in shape)
        count, changed = case.get("comparisons"), case.get("changed")
        error = case.get("maxAbsoluteErrorR8")
        require(
            type(case.get("invalid")) is int
            and case["invalid"] == 0
            and type(error) in (int, float)
            and 0 <= error <= 255,
            f"invalid {label} samples or numerical error",
        )
        require(
            case.get("required") is required and case.get("sentinelsPassed") is True,
            f"incorrect {label} control classification or failed sentinel",
        )
        require(
            type(count) is int
            and count == pairs
            and type(changed) is int
            and 0 <= changed <= count,
            f"invalid or incomplete {label} comparison count",
        )
        sha = case.get("sha256")
        require(
            isinstance(sha, str) and re.fullmatch("[0-9a-fA-F]{64}", sha),
            f"invalid {label} hash",
        )
        require(
            not required or changed == 0,
            f"{label} relocation differences on {shape}, steps={steps}",
        )
        hashes[key] = sha.lower()
        total += count
        controls += changed
    require(
        hashes.keys() == expected
        and type(sweep.get("comparisons")) is int
        and total == sweep["comparisons"]
        and sweep.get("passed") is True
        and type(sweep.get("failures")) is int
        and sweep["failures"] == 0,
        f"incomplete or failed {label}",
    )
    return {"comparisons": total, "controlChanges": controls}, hashes


def elapsed_ms(sweep, label):
    elapsed = sweep.get("elapsedMs")
    require(
        type(elapsed) in (int, float) and 0 <= elapsed < math.inf,
        f"invalid {label} duration",
    )
    return elapsed


def check_screen(report, label):
    screen = report.get(label)
    require(isinstance(screen, dict), f"missing {label}")
    require(
        type(screen.get("revision")) is int and screen["revision"] == SCREEN_REVISION,
        f"unexpected {label} revision",
    )
    stats, hashes = check_sweep(screen, label, SCREEN_CASES, SCREEN_PAIRS)
    stats.update(
        revision=SCREEN_REVISION,
        elapsedMs=elapsed_ms(screen, label),
        caseCount=len(hashes),
    )
    return stats, hashes


def check_probe(report, backend, expected_device, index=0):
    require(
        isinstance(report, dict)
        and type(report.get("schema")) is int
        and report["schema"] == SCHEMA
        and report.get("backend") == backend,
        "unexpected probe schema or backend",
    )
    version = report.get("gitVersion")
    require(isinstance(version, str) and version.strip(), "missing probe gitVersion")
    device = report.get("device")
    require(isinstance(device, dict), "missing probe device")
    name = device.get("name")
    require(isinstance(name, str) and name.strip(), "missing probe device name")
    require(expected_device.casefold() in name.casefold(), "unexpected probe GPU")
    if backend == "vulkan":
        selected = device.get("selectedIndex")
        require(type(selected) is int and selected == index, "wrong Vulkan probe index")
        for key in (
            "vendorId",
            "deviceId",
            "deviceType",
            "apiVersion",
            "driverId",
            "driverVersion",
            "subTexelPrecisionBits",
        ):
            require(
                type(device.get(key)) is int and device[key] >= 0,
                f"invalid Vulkan {key}",
            )
        for key in ("driverName", "driverInfo"):
            require(isinstance(device.get(key), str), f"invalid Vulkan {key}")
    else:
        require("computeScreen" not in report, "unexpected OpenGL computeScreen")
        for key in ("vendor", "driverVersion"):
            require(
                isinstance(device.get(key), str) and device[key].strip(),
                f"invalid OpenGL {key}",
            )
    require("error" not in report, "probe reported an error")
    require(report.get("fullPassed") is True, "missing or failed full probe verdict")
    result, _ = check_sweep(report, "probe", FULL_CASES, FULL_PAIRS)
    result.update(
        device=name, gitVersion=version, elapsedMs=elapsed_ms(report, "probe")
    )
    result["fragmentScreen"], fragment = check_screen(report, "fragmentScreen")
    if backend == "vulkan":
        result["computeScreen"], compute = check_screen(report, "computeScreen")
        # Repeatability is checked within each stage. Equality across stages is diagnostic.
        result["matchingScreenHashes"] = sum(
            sha == compute[key] for key, sha in fragment.items()
        )
    return result


def plan(timing):
    for mode in MODES:
        for scene, poses in SCENES.items():
            yield scene, mode, poses
    yield "switch", "switch", "AAAAA"
    yield "evict", "auto", "AABA"
    if timing:
        for mode in TIMING_ORDER:
            yield "timing", mode, "A" * TIMING_FRAMES


def export_flags(folder, scene, poses):
    pressure = scene == "evict"
    width, height = (6144, 768) if scene == "timing" else (768, 96)
    return [
        "--run_export_3d_animation",
        f"--filename={folder / 'test.animation3d'}",
        f"--output_filename={folder / 'unused.mp4'}",
        "--skip_video_compression",
        f"--output_image_folder_name={folder / 'frames'}",
        "--output_image_name_prefix=pan_",
        "--output_image_name_field_width=3",
        "--output_fps=1",
        "--output_start_frame=0",
        f"--output_end_frame={len(poses)}",
        f"--output_tile_size={8192 if scene == 'timing' else 0}",
        "--output_tile_border=0",
        f"--output_width={width}",
        f"--output_height={height}",
        "--animation_gpu_device_frame_weights=",
        f"--atlas_3d_preview_max_dimension={512 if pressure else 1024}",
        f"--atlas_vk_residency_budget_bytes={(768 if pressure else 1680) * 1024**2}",
        "--atlas_volume_rendering_maximum_round=100",
        "--atlas_perf_mode=light",
        "--atlas_log_3d_paging_frame_stats=true",
        "--atlas_log_3d_paging_round_stats=true",
        "--atlas_image_block_size=256",
    ]


def check_package(executable):
    # Older Atlas builds ignore unknown CLI flags and can open the GUI. Verify
    # both probe shaders before launching even an OpenGL-only packaged check.
    folder = executable.parent
    if folder.name == "MacOS" and folder.parent.name == "Contents":
        folder = folder.parent
    elif not (
        folder.name.endswith(".AppDir")
        or (folder / "qt.conf").is_file()
        or (executable.name.lower() == "atlas.exe" and folder.name.lower() == "atlas")
    ):
        return  # Developer executables can use a separate resource tree.
    shaders = folder / "Resources/shader/vulkan/spv"
    for shader in ("paged_probe.comp.spv", "paged_probe.frag.spv"):
        path = shaders / shader
        require(
            path.is_file() and path.stat().st_size > 0,
            f"missing or empty {shader}. Use an Atlas package matching the runner",
        )


def launch(args, folder, backend, flags, timing=False):
    command = [str(args.atlas_path)]
    linux = sys.platform.startswith("linux")
    if linux:
        # linuxdeployqt copies Qt's plugin tree here and points qt.conf at it.
        # Developer builds may instead use Qt's installation-wide plugin path.
        package = args.atlas_path.parent
        if package.name.endswith(".AppDir") or (package / "qt.conf").is_file():
            require(
                (package / "plugins/platforms/libqoffscreen.so").is_file(),
                "missing Linux package plugin plugins/platforms/libqoffscreen.so",
            )
    if linux or (backend == "vulkan" and sys.platform == "darwin"):
        command += ["-platform", "offscreen"]
    log = folder / "atlas.log"
    console = folder / "console.log"
    command += [
        "--v=1",
        "--use_gpu_devices=",
        f"--atlas_default_render_backend={backend}",
        f"--atlas_diagnostic_log={log}",
    ]
    if backend == "vulkan":
        command.append(f"--atlas_vk_device_index={args.vk_device_index}")
        if args.validation and not timing:
            command.append("--atlas_debug_vulkan=true")
    elif linux:
        command.append(f"--use_gpu_device={args.egl_device_index}")
    command += flags
    save(folder / "command.json", command)
    home = args.out / "home"
    env = os.environ.copy()
    if sys.platform.startswith("linux") and "DISPLAY" in env:
        env.setdefault("XAUTHORITY", str(Path.home() / ".Xauthority"))
    env.update(
        HOME=str(home),
        CFFIXED_USER_HOME=str(home),
        USERPROFILE=str(home),
        APPDATA=str(home / "config"),
        LOCALAPPDATA=str(home / "cache"),
        XDG_CONFIG_HOME=str(home / "config"),
        XDG_DATA_HOME=str(home / "data"),
        XDG_CACHE_HOME=str(home / "cache"),
        TMPDIR=str(home / "tmp") + os.sep,
        TMP=str(home / "tmp"),
        TEMP=str(home / "tmp"),
    )
    print(f"Running {backend}/{folder.name}", flush=True)
    with console.open("xb") as stream:
        try:
            child = subprocess.run(
                command,
                check=False,
                cwd=folder,
                env=env,
                stdin=subprocess.DEVNULL,
                stdout=stream,
                stderr=subprocess.STDOUT,
                timeout=args.timeout,
            )
        except subprocess.TimeoutExpired:
            raise ValueError(f"Atlas timed out after {args.timeout}s") from None
    require(child.returncode == 0, f"Atlas exited with status {child.returncode}")
    redirected = console.read_text(encoding="utf-8", errors="replace")
    check_log(redirected)
    text = log.read_text(encoding="utf-8", errors="replace") if log.is_file() else ""
    if not text.strip():
        text = redirected
    check_log(text)
    if linux and backend == "opengl":
        selected = set(re.findall(r"Use EGL Device (\d+)\b", text))
        require(
            selected == {str(args.egl_device_index)},
            "OpenGL EGL device differs from requested index or is missing",
        )
    if backend == "vulkan" and args.validation and not timing:
        require(
            "Debug messenger created successfully" in text + redirected,
            "Vulkan validation not confirmed",
        )
    return text


def audit_frames(folder, text, backend, scene, mode, poses):
    result = check_variants(text, backend, scene, mode)
    paths = sorted((folder / "frames").glob("*.png"))
    require(
        [p.name for p in paths] == [f"pan_{i:03d}.png" for i in range(len(poses))],
        "incomplete or extra frames",
    )
    expected = (6144, 768) if scene == "timing" else (768, 96)
    for path in paths:
        with path.open("rb") as f:
            header = f.read(24)
            f.seek(-12, 2)
            require(
                header[:16] == b"\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR"
                and struct.unpack(">II", header[16:]) == expected
                and f.read() == b"\x00\x00\x00\x00IEND\xaeB\x60\x82",
                "wrong or truncated PNG",
            )
    hashes = [digest(path) for path in paths]
    # Each correctness sequence starts with two identical camera poses and settings.
    if scene != "timing":
        require(hashes[0] == hashes[1], "first frame differs from the repeated pose")
    if scene not in ("switch", "timing"):
        require(
            hashes[1] == hashes[3] != hashes[2],
            "camera return changed or A and B are identical",
        )
    fills = re.findall(
        r"filled (\d+) blocks \((\d+) already mapped, .*?read (\d+) blocks", text
    )
    require(
        fills and any(blocks == "5" for blocks, _, _ in fills),
        "missing full-resolution paging",
    )
    if scene in ("green", "reverse", "evict"):
        require(fills.count(("5", "0", "5")) >= 2, "missing second brick discovery")
    if scene == "evict":
        require(("5", "3", "2") in fills, "no eviction and recovery observed")
        if backend == "vulkan":
            require(
                re.search(
                    r"VK paging: frame=4 .*mapped=3 .*host_hits=2 reads=0 failed=0",
                    text,
                ),
                "missing Vulkan host restores",
            )
    if scene == "timing":
        timings = re.findall(r"Network \[frame#(\d+)\] took ([\de+.-]+)s", text)
        ms = [float(v) * 1000 for _, v in timings]
        require(
            [int(frame) for frame, _ in timings] == list(range(1, len(poses) + 1))
            and all(math.isfinite(v) and v > 0 for v in ms),
            "incomplete render timing",
        )
        require(len(set(hashes[WARMUP_FRAMES:])) == 1, "timing images unstable")
        retained = text.split(f"Network [frame#{WARMUP_FRAMES}] took", 1)
        require(len(retained) == 2, "missing warmup frames")
        reads = sum(
            int(v)
            for v in re.findall(
                r"filled \d+ blocks \(.*?read (\d+) blocks", retained[1]
            )
        )
        result.update(
            frameMs=ms,
            medianMs=statistics.median(ms[WARMUP_FRAMES:]),
            retainedBlockLoads=reads,
        )
    result.update(
        images=hashes,
        fills=fills,
        knownBlendWarnings=len(KNOWN_BLEND_WARNING.findall(text)),
    )
    return result


def compare(runs):
    outputs = {
        (r["scene"], r["mode"]): r["images"] for r in runs if r["scene"] != "timing"
    }
    for mode in MODES:
        green = outputs["green", mode]
        require(
            outputs["reverse", mode][1:3] == green[1:3][::-1],
            "discovery order affected rendering",
        )
        require(
            len({green[1], outputs["volume", mode][1], outputs["planar", mode][1]})
            == 3,
            "indistinguishable slice, volume and planar controls",
        )
    switch = outputs["switch", "switch"]
    auto, high = outputs["green", "auto"][1], outputs["green", "high"][1]
    require(
        switch[1:] == [auto, high, high, auto],
        "precision toggle did not reproduce saved settings",
    )
    for mode in MODES:
        timed = [
            r["images"][WARMUP_FRAMES:]
            for r in runs
            if r["scene"] == "timing" and r["mode"] == mode
        ]
        if timed:
            require(len(timed) == 2 and timed[0] == timed[1], "timed repeats disagree")


def run_backend(args, backend, result, expected_version):
    result.update(stage="probe", passed=False, runs=[])
    root = args.out / backend
    probe = root / "probe"
    probe.mkdir(parents=True)
    report = probe / "report.json"
    launch(
        args,
        probe,
        backend,
        ["--atlas_run_paged_sampling_probe", f"--atlas_paged_sampling_report={report}"],
    )
    require(report.is_file(), "Atlas did not produce a probe report")
    try:
        data = json.loads(report.read_text(encoding="utf-8"))
    except (UnicodeError, json.JSONDecodeError):
        raise ValueError("invalid probe JSON") from None
    result.update(check_probe(data, backend, args.expect_device, args.vk_device_index))
    require(
        expected_version is None or result["gitVersion"] == expected_version,
        "probe gitVersion differs between backends",
    )
    print(f"  Probe passed on {result['device']} ({result['gitVersion']})", flush=True)
    for stage in ("fragment", "compute"):
        if screen := result.get(f"{stage}Screen"):
            print(
                f"  {stage.capitalize()} screen passed in {screen['elapsedMs']:.3f} ms "
                f"({screen['comparisons']:,} pairs, {screen['controlChanges']:,} control changes)",
                flush=True,
            )
    if backend == "vulkan":
        print(
            f"  Fragment and compute hashes matched for {result['matchingScreenHashes']}"
            f"/{result['fragmentScreen']['caseCount']} cases (informational)",
            flush=True,
        )
    for i, (scene, mode, poses) in enumerate(plan(args.timing), 1):
        stage = f"{i:02d}-{scene}-{mode}"
        result["stage"] = stage
        folder = root / stage
        (folder / "frames").mkdir(parents=True)
        save(
            folder / "test.animation3d",
            animation(args.out / "volume.tif", scene, poses, mode),
        )
        text = launch(
            args,
            folder,
            backend,
            export_flags(folder, scene, poses),
            scene == "timing",
        )
        check_adapter(text, backend, result["device"], args.vk_device_index)
        run = audit_frames(folder, text, backend, scene, mode, poses)
        result["runs"].append(
            dict(stage=stage, scene=scene, mode=mode, poses=poses, **run)
        )
        if "medianMs" in run:
            print(f"  Median frame {run['medianMs']:.3f} ms", flush=True)
    result["stage"] = "comparison"
    compare(result["runs"])
    result.update(stage="complete", passed=True)


def archive(root, target, summary):
    """Share only the runner, generated images, probe data and structured measurements."""
    files = {
        "summary.json": root / "summary.json",
        "qualify_paged_sampling.py": Path(__file__),
    }
    # Keep every logical filename, including repeat timings, but store only
    # one PNG per digest across all scenes, runs and backends in the ZIP.
    image_files = summary["imageFiles"] = {}
    for backend, result in summary["backends"].items():
        report = root / backend / "probe" / "report.json"
        if report.is_file():
            # A probe setup exception may mention local paths. Keep those messages local.
            try:
                probe = json.loads(report.read_text(encoding="utf-8"))
            except (ValueError, OSError):
                probe = None
            if isinstance(probe, dict) and "error" not in probe:
                files[report.relative_to(root).as_posix()] = report
        for run in result["runs"]:
            for i, sha in enumerate(run["images"]):
                path = root / backend / run["stage"] / "frames" / f"pan_{i:03d}.png"
                require(digest(path) == sha, "frame changed after verification")
                image_files[path.relative_to(root).as_posix()] = sha
                files.setdefault(f"images/{sha}.png", path)
    save(root / "summary.json", summary)
    hashes = {name: digest(path) for name, path in files.items()}
    manifest = "".join(f"{sha}  {name}\n" for name, sha in sorted(hashes.items()))
    with zipfile.ZipFile(target, "x", compression=zipfile.ZIP_DEFLATED) as output:
        for name, path in sorted(files.items()):
            output.write(path, name)
        output.writestr("SHA256SUMS", manifest)
    with zipfile.ZipFile(target) as source:
        require(source.read("SHA256SUMS").decode() == manifest, "corrupt ZIP manifest")
        for name, sha in hashes.items():
            require(
                hashlib.sha256(source.read(name)).hexdigest() == sha,
                "corrupt ZIP member",
            )


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--atlas-path", required=True, type=Path, help="Executable or macOS Atlas.app"
    )
    parser.add_argument(
        "--out", type=Path, help="New output directory, default is timestamped"
    )
    parser.add_argument(
        "--backend", choices=["both", "opengl", "vulkan"], default="both"
    )
    parser.add_argument("--vk-device-index", type=int, default=0)
    parser.add_argument(
        "--egl-device-index", type=int, help="Linux OpenGL EGL device index (default 0)"
    )
    parser.add_argument(
        "--expect-device", default="", help="Required substring of each device name"
    )
    parser.add_argument(
        "--timing", action="store_true", help="Add balanced 6144 x 768 frame timings"
    )
    parser.add_argument(
        "--validation",
        action="store_true",
        help="Require Vulkan validation outside timing",
    )
    parser.add_argument(
        "--timeout", type=float, default=300, help="Seconds per Atlas invocation"
    )
    args = parser.parse_args(argv)
    if sys.platform.startswith("linux") and args.backend != "vulkan":
        if args.egl_device_index is None:
            args.egl_device_index = 0
        elif args.egl_device_index < 0:
            parser.error("--egl-device-index must be nonnegative")
    elif args.egl_device_index is not None:
        parser.error("--egl-device-index requires OpenGL on Linux")
    if not math.isfinite(args.timeout) or args.timeout <= 0 or args.vk_device_index < 0:
        parser.error("timeout must be positive and device index nonnegative")
    args.atlas_path = args.atlas_path.expanduser().resolve()
    if args.atlas_path.suffix == ".app":
        args.atlas_path /= "Contents/MacOS/Atlas"
    if not args.atlas_path.is_file() or not os.access(args.atlas_path, os.X_OK):
        parser.error("--atlas-path must point to an executable or Atlas.app")
    try:
        check_package(args.atlas_path)
    except ValueError as exc:
        parser.error(str(exc))
    now = datetime.now(UTC)
    args.out = (
        (args.out or Path(now.strftime("Atlas-PagedSampling-%Y%m%d-%H%M%SZ")))
        .expanduser()
        .resolve()
    )
    target = args.out.with_name(args.out.name + ".zip")
    if args.out.exists() or target.exists():
        parser.error("choose a new output directory and ZIP path")
    args.out.mkdir(parents=True)
    for name in ("config", "data", "cache", "tmp"):
        (args.out / "home" / name).mkdir(parents=True)
    image = args.out / "volume.tif"
    fixture(image)
    summary = {
        "schema": SCHEMA,
        "utc": now.isoformat(),
        "system": platform.system(),
        "release": platform.release(),
        "arch": platform.machine(),
        "python": platform.python_version(),
        "atlasSha256": digest(args.atlas_path),
        "volumeSha256": digest(image),
        "timing": args.timing,
        "validation": args.validation,
        "vkDeviceIndex": args.vk_device_index,
        "eglDeviceIndex": args.egl_device_index,
        "backends": {},
    }
    for backend in ["opengl", "vulkan"] if args.backend == "both" else [args.backend]:
        result = summary["backends"][backend] = {}
        start = time.monotonic()
        try:
            run_backend(args, backend, result, summary.get("gitVersion"))
        except (OSError, ValueError, KeyError, TypeError, IndexError) as exc:
            # Do not copy arbitrary paths, log text or launch arguments into a shared error report.
            result["error"] = (
                str(exc) if type(exc) is ValueError else type(exc).__name__
            )
            print(
                f"FAIL {backend}/{result['stage']}: {exc}. Inspect {args.out / backend}",
                file=sys.stderr,
            )
        if "gitVersion" in result:
            summary.setdefault("gitVersion", result["gitVersion"])
        result["seconds"] = time.monotonic() - start
    summary["passed"] = all(r["passed"] for r in summary["backends"].values())
    archive(args.out, target, summary)
    print(
        f"{'PASS' if summary['passed'] else 'FAIL'}  {target}\nSHA-256  {digest(target)}"
    )
    return 0 if summary["passed"] else 1


if __name__ == "__main__":
    sys.exit(main())
