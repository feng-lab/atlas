"""Offline tests for the packaged Atlas qualification command."""

import contextlib
import hashlib
import io
import itertools
import json
import struct
import subprocess
import sys
import tempfile
import unittest
import zipfile
import zlib
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

from util.benchmark import qualify_paged_sampling as runner


def sweep(extents, grids, pairs):
    cases = []
    for shape, steps in itertools.product(sorted(extents), grids):
        required = steps != 8192 or all(n.bit_count() == 1 for n in shape)
        cases.append(
            {
                "extent": list(shape),
                "stepsPerVoxel": steps,
                "required": required,
                "sentinelsPassed": True,
                "maxAbsoluteErrorR8": 0.5,
                "invalid": 0,
                "comparisons": pairs,
                "changed": int(not required),
                "sha256": f"{len(cases):064x}",
            }
        )
    return {
        "passed": True,
        "comparisons": len(cases) * pairs,
        "failures": 0,
        "cases": cases,
    }


def report(backend="opengl"):
    extents = {
        shape
        for n in range(128, 2049, 64)
        for shape in itertools.permutations((n, 8, 8))
    }
    extents.update(((192, 320, 128), (128, 192, 320), (320, 128, 192)))
    data = {
        "schema": 2,
        "gitVersion": "v1.0.0-test",
        "backend": backend,
        "fullPassed": True,
        "elapsedMs": 60.0,
        "device": {"name": "Test GPU"},
        **sweep(extents, (0, 256, 8192), 31233),
    }
    small = {e for e in extents if max(e) >= 1920 or e == (192, 320, 128)}
    data["fragmentScreen"] = dict(
        sweep(small, (256, 8192), 2054), revision=2, elapsedMs=2.5
    )
    if backend == "opengl":
        data["device"].update(vendor="Test Vendor", driverVersion="4.1 test")
    else:
        data["device"].update(
            selectedIndex=0,
            vendorId=1,
            deviceId=2,
            deviceType=3,
            apiVersion=4,
            driverId=5,
            driverVersion=6,
            driverName="Test",
            driverInfo="",
            subTexelPrecisionBits=8,
        )
        data["computeScreen"] = dict(
            sweep(small, (256, 8192), 2054), revision=2, elapsedMs=3
        )
    return data


def line(steps, high=False, shape=(1280, 768, 256)):
    return (
        f"Paged interpolation: cache={shape} highPrecision={str(high).lower()} "
        f"stepsPerVoxel={steps}\n"
    )


GL = "GL paged interpolation program: fragment=image3d_raycaster.frag method="
VK = "VK paged interpolation pipeline: stage=raycaster method="


def solid_png(width, height, value):
    def chunk(tag, data):
        return (
            struct.pack(">I", len(data))
            + tag
            + data
            + struct.pack(">I", zlib.crc32(tag + data))
        )

    header = struct.pack(">IIBBBBB", width, height, 8, 0, 0, 0, 0)
    pixels = (b"\0" + bytes([value]) * width) * height
    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", header)
        + chunk(b"IDAT", zlib.compress(pixels))
        + chunk(b"IEND", b"")
    )


class TestSampling(unittest.TestCase):
    def test_tiff(self):
        # Golden bytes cover every IFD link, strip and voxel, including the two checkerboard peaks.
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "volume.tif"
            runner.fixture(path)
            self.assertEqual(
                runner.digest(path),
                "4bf4744cbf6f6c12994f0334c85f79192c7aa99f5496b52cfc2bec4f83ff5e3a",
            )
            with path.open("rb") as f:
                self.assertEqual(f.read(4), b"II*\0")
                for z in range(64):
                    (offset,) = struct.unpack("<I", f.read(4))
                    f.seek(offset)
                    (count,) = struct.unpack("<H", f.read(2))
                    tags = {
                        tag: value
                        for tag, _, _, value in struct.iter_unpack(
                            "<HHII", f.read(12 * count)
                        )
                    }
                    self.assertEqual(
                        (tags[256], tags[257], tags[279]), (2520, 160, 403200)
                    )
                    pos = f.tell()
                    f.seek(tags[273] + 1258)
                    self.assertEqual(f.read(4)[-2:], bytes([48, 48]))
                    if z in (12, 50):
                        f.seek(tags[273])
                        self.assertEqual(
                            f.read(2), bytes([16, 240] if z == 12 else [240, 16])
                        )
                    f.seek(pos)
                self.assertEqual(f.read(4), bytes(4))

    def test_probe(self):
        for backend in ("opengl", "vulkan"):
            data = report(backend)
            self.assertEqual(len(data["cases"]), 288)
            result = runner.check_probe(data, backend, "test")
            self.assertEqual(result["comparisons"], 8995104)
            self.assertEqual(result["controlChanges"], 81)
            self.assertEqual(
                result["fragmentScreen"],
                {
                    "revision": 2,
                    "comparisons": 41080,
                    "controlChanges": 7,
                    "elapsedMs": 2.5,
                    "caseCount": 20,
                },
            )
            if backend == "opengl":
                self.assertNotIn("computeScreen", result)
                self.assertNotIn("matchingScreenHashes", result)
            with self.assertRaisesRegex(ValueError, "unexpected probe GPU"):
                runner.check_probe(data, backend, "Different")
            if backend == "vulkan":
                with self.assertRaisesRegex(ValueError, "wrong Vulkan probe index"):
                    runner.check_probe(data, backend, "", 1)
                for selected in (False, 0.0, "0", None):
                    bad = {
                        **data,
                        "device": {**data["device"], "selectedIndex": selected},
                    }
                    with self.assertRaisesRegex(ValueError, "wrong Vulkan probe index"):
                        runner.check_probe(bad, backend, "")
            for verdict in ("fullPassed", "passed"):
                with self.subTest(verdict=verdict), self.assertRaises(ValueError):
                    runner.check_probe({**data, verdict: False}, backend, "")
            for patch in (
                {"sentinelsPassed": False},
                {"required": False},
                {"invalid": 1},
                {"maxAbsoluteErrorR8": float("nan")},
                {"comparisons": 1},
                {"changed": 1},
                {"sha256": "bad"},
                {"stepsPerVoxel": 256},
            ):
                with self.subTest(patch=patch), self.assertRaises(ValueError):
                    bad = report(backend)
                    bad["cases"][0].update(patch)
                    runner.check_probe(bad, backend, "")
            data["comparisons"] -= data["cases"].pop()["comparisons"]
            with self.assertRaises(ValueError):
                runner.check_probe(data, backend, "")

    def test_version_and_raw_device_metadata(self):
        for backend in ("opengl", "vulkan"):
            data = report(backend)
            self.assertEqual(
                runner.check_probe(data, backend, "")["gitVersion"], data["gitVersion"]
            )
            for patch in (
                {"schema": 1},
                {"gitVersion": None},
                {"gitVersion": " "},
                {"gitVersion": 2},
                {"error": "failed"},
                {"elapsedMs": float("nan")},
            ):
                with (
                    self.subTest(backend=backend, patch=patch),
                    self.assertRaises(ValueError),
                ):
                    runner.check_probe({**data, **patch}, backend, "")
            for key in data["device"]:
                with (
                    self.subTest(backend=backend, key=key),
                    self.assertRaises(ValueError),
                ):
                    device = dict(data["device"])
                    del device[key]
                    runner.check_probe({**data, "device": device}, backend, "")

    def test_mismatched_probe_versions_stop_before_exports(self):
        def simulate_probe(args, folder, backend, flags):
            runner.save(folder / "report.json", report(backend))

        with (
            tempfile.TemporaryDirectory() as tmp,
            mock.patch.object(runner, "launch", side_effect=simulate_probe) as launch,
        ):
            args = SimpleNamespace(out=Path(tmp), expect_device="", vk_device_index=0)
            result = {}
            with self.assertRaisesRegex(ValueError, "gitVersion differs"):
                runner.run_backend(args, "vulkan", result, "other-version")
            self.assertEqual(result["stage"], "probe")
            self.assertFalse(result["passed"])
            launch.assert_called_once()

    def test_missing_and_malformed_probe_reports_fail_both_backends(self):
        def simulate_probe(args, folder, backend, flags):
            self.assertIn("--atlas_run_paged_sampling_probe", flags)
            if backend == "vulkan":
                (folder / "report.json").write_bytes(b"{broken")

        with (
            tempfile.TemporaryDirectory() as tmp,
            mock.patch.object(runner, "launch", side_effect=simulate_probe),
            contextlib.redirect_stdout(io.StringIO()),
            contextlib.redirect_stderr(io.StringIO()),
        ):
            out = Path(tmp) / "session"
            status = runner.main(["--atlas-path", sys.executable, "--out", str(out)])
            self.assertEqual(status, 1)
            with zipfile.ZipFile(out.with_suffix(".zip")) as archive:
                self.assertNotIn("vulkan/probe/report.json", archive.namelist())
                summary = json.loads(archive.read("summary.json"))
            self.assertFalse(summary["passed"])
            self.assertNotIn("gitVersion", summary)
            for backend, error in (
                ("opengl", "did not produce"),
                ("vulkan", "invalid probe JSON"),
            ):
                result = summary["backends"][backend]
                self.assertFalse(result["passed"])
                self.assertEqual(result["stage"], "probe")
                self.assertIn(error, result["error"])

    def test_screen_hashes_match_by_case_and_are_informational(self):
        data = report("vulkan")
        cases = data["computeScreen"]["cases"]
        cases.reverse()
        result = runner.check_probe(data, "vulkan", "")
        self.assertEqual(result["matchingScreenHashes"], 20)
        self.assertEqual(
            result["computeScreen"], dict(result["fragmentScreen"], elapsedMs=3)
        )
        # A different numerical result can remain stable across all physical slots.
        cases[0]["sha256"] = "e" * 64
        for case in cases:
            case["changed"] = 0
        result = runner.check_probe(data, "vulkan", "")
        self.assertEqual(result["matchingScreenHashes"], 19)
        self.assertEqual(result["computeScreen"]["controlChanges"], 0)

    def test_screen_contract(self):
        data = report()
        data["computeScreen"] = data["fragmentScreen"]
        with self.assertRaisesRegex(ValueError, "unexpected OpenGL computeScreen"):
            runner.check_probe(data, "opengl", "")
        for backend, key in (
            ("opengl", "fragmentScreen"),
            ("vulkan", "fragmentScreen"),
            ("vulkan", "computeScreen"),
        ):
            data = report(backend)
            del data[key]
            with self.assertRaisesRegex(ValueError, f"missing {key}"):
                runner.check_probe(data, backend, "")
            for patch in (
                {"revision": 1},
                {"revision": True},
                {"elapsedMs": -1},
                {"elapsedMs": float("inf")},
                {"elapsedMs": float("nan")},
                {"elapsedMs": None},
                {"passed": False},
                {"failures": 1},
                {"comparisons": 41079},
            ):
                with self.subTest(backend=backend, key=key, patch=patch):
                    data = report(backend)
                    data[key].update(patch)
                    with self.assertRaisesRegex(ValueError, key):
                        runner.check_probe(data, backend, "")

    def test_screen_requires_the_complete_hardware_matrix(self):
        for key in ("fragmentScreen", "computeScreen"):
            data = report("vulkan")
            screen = data[key]
            screen["comparisons"] -= screen["cases"].pop()["comparisons"]
            with self.assertRaisesRegex(ValueError, f"incomplete or failed {key}"):
                runner.check_probe(data, "vulkan", "")
            data = report("vulkan")
            cases = data[key]["cases"]
            cases[-1] = cases[0]
            with self.assertRaisesRegex(ValueError, "duplicate"):
                runner.check_probe(data, "vulkan", "")
            for patch in (
                {"stepsPerVoxel": 0},
                {"extent": [128, 192, 320]},
                {"sentinelsPassed": False},
                {"required": False},
                {"invalid": 1},
                {"maxAbsoluteErrorR8": float("nan")},
                {"comparisons": 31233},
                {"changed": 1},
                {"sha256": "bad"},
            ):
                with self.subTest(key=key, patch=patch):
                    data = report("vulkan")
                    data[key]["cases"][0].update(patch)
                    with self.assertRaisesRegex(ValueError, key):
                        runner.check_probe(data, "vulkan", "")
            data = report("vulkan")
            regular = next(
                c
                for c in data[key]["cases"]
                if c["extent"] == [8, 2048, 8] and c["stepsPerVoxel"] == 8192
            )
            regular["changed"] = 1
            with self.assertRaisesRegex(ValueError, "relocation differences"):
                runner.check_probe(data, "vulkan", "")

    def test_dispatch(self):
        for backend, tag, slice_tag in (
            (
                "opengl",
                GL,
                "GL paged interpolation program: fragment=image3d_slice_with_colormap.frag method=",
            ),
            ("vulkan", VK, "VK paged interpolation pipeline: stage=colormap method="),
        ):
            for mode, high, steps, method in (
                ("auto", False, 256, "hardware"),
                ("high", True, 0, "explicit"),
            ):
                text = line(steps, high) + tag + method
                runner.check_variants(text, backend, "volume", mode)
                with self.assertRaises(ValueError):
                    runner.check_variants(text, backend, "green", mode)
                for malformed in (
                    line(8192, high),
                    line(256 if high else 0, high),
                    line(steps, not high),
                    line(steps, high, (2048, 256, 256)),
                    line(steps, high).replace("highPrecision=", "missing="),
                ):
                    with self.assertRaises(ValueError):
                        runner.check_variants(
                            malformed + tag + method, backend, "volume", mode
                        )
            hardware = f"{tag}hardware\n{slice_tag}hardware\n"
            explicit = f"{tag}explicit\n{slice_tag}explicit\n"
            states = line(256) + line(0, True) + line(256)
            runner.check_variants(
                states + hardware + explicit, backend, "switch", "switch"
            )
            with self.assertRaises(ValueError):
                runner.check_variants(states + hardware, backend, "switch", "switch")
            with self.assertRaises(ValueError):
                runner.check_variants(
                    line(256) + hardware + explicit, backend, "switch", "switch"
                )
            evict = line(8192, shape=(2048, 256, 256)) + hardware
            runner.check_variants(evict, backend, "evict", "auto")
            with self.assertRaises(ValueError):
                runner.check_variants(
                    evict.replace("8192", "256"), backend, "evict", "auto"
                )

    def test_diagnostics(self):
        warning = (
            "W0101 12:00:00.000000 123 zvulkancontext.cpp:390] "
            "VK_ERROR_FEATURE_NOT_PRESENT: Blending is enabled for attachment with "
            "format VK_FORMAT_R32_UINT, which does not support it."
        )
        both = warning + "\n" + warning.replace("R32_UINT", "R32G32B32A32_UINT")
        runner.check_log(both)
        self.assertEqual(len(runner.KNOWN_BLEND_WARNING.findall(both)), 2)
        for item in (
            warning.replace("R32_UINT", "R16_UINT"),
            warning.replace("W0101", "E0101"),
            warning + " VK_ERROR_DEVICE_LOST",
            both + "\nValidation Warning",
            "VUID-test",
            "VK_ERROR_DEVICE_LOST",
            "GL_INVALID_VALUE",
            "1 failed)",
            "E0101 error",
            "ignored unknown command line flag from argv: --missing",
        ):
            with self.assertRaises(ValueError):
                runner.check_log(item)
        vk = "[1] Device Name: Test GPU (selected)\n"
        gl = "OpenGL Renderer: Test GPU\nBackend Caps Source: OpenGL\n"
        runner.check_adapter(vk, "vulkan", "Test GPU", 1)
        runner.check_adapter(gl, "opengl", "Test GPU", 1)
        for backend, text, name, index in (
            ("vulkan", vk, "Wrong", 1),
            ("vulkan", vk, "Test GPU", 0),
            ("opengl", gl, "Wrong", 1),
            ("opengl", vk, "Test GPU", 1),
        ):
            with self.assertRaises(ValueError):
                runner.check_adapter(text, backend, name, index)

    def test_standard_run_uses_saved_settings(self):
        folder = Path("run")
        schedule = list(runner.plan(False))
        self.assertEqual(len(schedule), 10)
        self.assertEqual(sum(len(poses) for _, _, poses in schedule), 41)
        self.assertEqual(
            {(scene, mode) for scene, mode, _ in schedule},
            set(
                itertools.product(
                    ("green", "reverse", "volume", "planar"), ("auto", "high")
                )
            )
            | {("switch", "switch"), ("evict", "auto")},
        )
        for scene, mode, poses in runner.plan(True):
            flags = runner.export_flags(folder, scene, poses)
            self.assertFalse(any(flag.startswith("--atlas_debug_") for flag in flags))
            obj = runner.animation(folder / "volume.tif", scene, poses, mode)[
                "Animation3D"
            ]["100"]
            if mode == "auto":
                self.assertNotIn(runner.HIGH, obj)
            else:
                expected = (
                    [(0, True)]
                    if mode == "high"
                    else [(0, False), (2, True), (4, False)]
                )
                self.assertEqual(
                    [(k["time"], k["value"]) for k in obj[runner.HIGH]["keys"]],
                    expected,
                )

    def test_schedule_and_images(self):
        runs = []
        for scene, mode, poses in runner.plan(True):
            images = [
                (scene if scene not in ("switch", "reverse") else "green")
                + pose
                + (
                    "Q"
                    if mode == "auto" or mode == "switch" and i not in (2, 3)
                    else "F"
                )
                for i, pose in enumerate(poses)
            ]
            runs.append({"scene": scene, "mode": mode, "images": images})
        self.assertEqual(
            [r["mode"] for r in runs if r["scene"] == "timing"],
            ["auto", "high", "high", "auto"],
        )
        runner.compare(runs)
        for scene, mode, frame in (
            ("reverse", "auto", 2),
            ("reverse", "high", 2),
            ("switch", "switch", 3),
            ("timing", "auto", 2),
            ("timing", "high", 4),
        ):
            with self.subTest(scene=scene, mode=mode):
                images = next(
                    r["images"]
                    for r in runs
                    if (r["scene"], r["mode"]) == (scene, mode)
                )
                old, images[frame] = images[frame], "wrong"
                with self.assertRaises(ValueError):
                    runner.compare(runs)
                images[frame] = old

    def test_eviction_requires_camera_return_and_host_recovery(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            (folder / "frames").mkdir()
            for i, value in enumerate((1, 1, 2, 1)):
                path = folder / "frames" / f"pan_{i:03d}.png"
                path.write_bytes(solid_png(768, 96, value))
            text = (
                line(8192, shape=(2048, 256, 256))
                + VK
                + "hardware\nVK paged interpolation pipeline: stage=colormap method=hardware\n"
                + "filled 5 blocks (0 already mapped, read 5 blocks)\n" * 2
                + "filled 5 blocks (3 already mapped, read 2 blocks)\n"
                + "VK paging: frame=4 mapped=3 host_hits=2 reads=0 failed=0\n"
            )

            def audit(log):
                return runner.audit_frames(
                    folder, log, "vulkan", "evict", "auto", "AABA"
                )

            self.assertEqual(len(audit(text)["images"]), 4)
            first = folder / "frames" / "pan_000.png"
            first.write_bytes(solid_png(768, 96, 3))
            with self.assertRaisesRegex(ValueError, "first frame"):
                audit(text)
            first.write_bytes(solid_png(768, 96, 1))
            with self.assertRaisesRegex(ValueError, "host restores"):
                audit(text.replace("host_hits=2", "host_hits=0"))
            with self.assertRaisesRegex(ValueError, "eviction"):
                audit(text.replace("3 already mapped", "2 already mapped"))
            path.write_bytes(solid_png(768, 96, 3))
            with self.assertRaisesRegex(ValueError, "camera return"):
                audit(text)

    def test_timing_excludes_warmup_and_requires_all_frames_in_order(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            (folder / "frames").mkdir()
            image = solid_png(6144, 768, 10)
            text = line(0, high=True) + GL + "explicit\n"
            for i in range(9):
                (folder / "frames" / f"pan_{i:03d}.png").write_bytes(image)
                if i in (1, 3):
                    text += "filled 5 blocks (0 already mapped, read 5 blocks)\n"
                text += f"Network [frame#{i + 1}] took 0.00{i + 1}s\n"

            def audit(log):
                return runner.audit_frames(
                    folder, log, "opengl", "timing", "high", "A" * 9
                )

            result = audit(text)
            self.assertEqual(result["medianMs"], 6.0)
            self.assertEqual(result["retainedBlockLoads"], 5)
            with self.assertRaisesRegex(ValueError, "render timing"):
                audit(text.replace("frame#6", "frame#5"))

    def test_packaged_executable_requires_both_probe_shaders(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            runner.check_package(root / "build" / "Atlas")
            for relative in (
                "Atlas/Atlas.exe",
                "Atlas.AppDir/Atlas",
                "Atlas.app/Contents/MacOS/Atlas",
            ):
                exe = root / relative
                folder = exe.parent.parent if exe.parent.name == "MacOS" else exe.parent
                shaders = folder / "Resources/shader/vulkan/spv"
                shaders.mkdir(parents=True)
                for name in ("paged_probe.comp.spv", "paged_probe.frag.spv"):
                    with self.assertRaisesRegex(ValueError, name):
                        runner.check_package(exe)
                    (shaders / name).touch()
                    with self.assertRaisesRegex(ValueError, name):
                        runner.check_package(exe)
                    (shaders / name).write_bytes(b"spirv")
                runner.check_package(exe)

    def test_empty_console_uses_dedicated_log(self):
        def silent(cmd, **kwargs):
            flag = next(arg for arg in cmd if arg.startswith("--atlas_diagnostic_log="))
            Path(flag.split("=", 1)[1]).write_text(
                "I1217 12:00:00 test\n", encoding="utf-8"
            )
            return subprocess.CompletedProcess(cmd, 0)

        with (
            tempfile.TemporaryDirectory() as tmp,
            mock.patch.object(sys, "platform", "win32"),
            mock.patch.object(runner.subprocess, "run", side_effect=silent),
        ):
            root = Path(tmp)
            args = SimpleNamespace(out=root, atlas_path=root / "Atlas.exe", timeout=10)
            text = runner.launch(args, root, "opengl", [])
            self.assertIn("I1217 12:00:00 test", text)
            self.assertEqual((root / "console.log").read_bytes(), b"")

    def test_linux_egl_device_and_offscreen_plugin(self):
        def simulate(cmd, *, env, stdout, **kwargs):
            self.assertEqual(cmd[1:3], ["-platform", "offscreen"])
            self.assertEqual(Path(env["XDG_DATA_HOME"]), root / "home" / "data")
            if "--atlas_default_render_backend=opengl" in cmd:
                self.assertIn("--use_gpu_device=2", cmd)
                self.assertNotIn("--atlas_vk_device_index=1", cmd)
                stdout.write(b"Use EGL Device 2\n")
            else:
                self.assertIn("--atlas_vk_device_index=1", cmd)
                self.assertNotIn("--use_gpu_device=2", cmd)
            return subprocess.CompletedProcess(cmd, 0)

        with (
            tempfile.TemporaryDirectory() as tmp,
            mock.patch.object(sys, "platform", "linux"),
            mock.patch.object(subprocess, "run", side_effect=simulate) as launched,
        ):
            root = Path(tmp)
            package = root / "Atlas.AppDir"
            args = SimpleNamespace(
                out=root,
                atlas_path=package / "Atlas",
                timeout=10,
                validation=False,
                egl_device_index=2,
                vk_device_index=1,
            )
            with self.assertRaisesRegex(ValueError, "libqoffscreen"):
                runner.launch(args, root, "opengl", [])
            launched.assert_not_called()
            plugin = package / "plugins/platforms/libqoffscreen.so"
            plugin.parent.mkdir(parents=True)
            plugin.touch()
            for name, backend in (
                ("probe", "opengl"),
                ("export", "opengl"),
                ("vk", "vulkan"),
            ):
                folder = root / name
                folder.mkdir()
                flags = (
                    ["--atlas_run_paged_sampling_probe"]
                    if name == "probe"
                    else ["--run_export_3d_animation"]
                )
                runner.launch(args, folder, backend, flags)
            launched.side_effect = lambda cmd, **kwargs: subprocess.CompletedProcess(
                cmd, 0
            )
            with self.assertRaisesRegex(ValueError, "EGL device"):
                runner.launch(args, root, "opengl", [])

    def test_shared_image_payload_preserves_all_names(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            summary = {"backends": {}}
            names = {}
            for backend in ("opengl", "vulkan"):
                stage = "01-timing-auto"
                frames = root / backend / stage / "frames"
                frames.mkdir(parents=True)
                hashes = []
                for i, payload in enumerate((b"warmup", b"A", b"A")):
                    path = frames / f"pan_{i:03d}.png"
                    path.write_bytes(payload)
                    sha = hashlib.sha256(payload).hexdigest()
                    names[path.relative_to(root).as_posix()] = sha
                    hashes.append(sha)
                summary["backends"][backend] = {
                    "runs": [{"stage": stage, "images": hashes}]
                }
            target = root / "report.zip"
            runner.archive(root, target, summary)
            with zipfile.ZipFile(target) as archive:
                self.assertEqual(
                    json.loads(archive.read("summary.json"))["imageFiles"], names
                )
                self.assertEqual(sum(n.endswith(".png") for n in archive.namelist()), 2)
                for name, sha in names.items():
                    self.assertEqual(
                        (root / name).read_bytes(), archive.read(f"images/{sha}.png")
                    )

    def test_timeout_archives_failure_without_user_logs(self):
        def timeout(cmd, *, stdout, **kwargs):
            stdout.write(b"private diagnostic")
            self.assertTrue(
                any(arg.startswith("--atlas_diagnostic_log=") for arg in cmd)
            )
            self.assertFalse(any(arg.startswith("--atlas_debug_") for arg in cmd))
            raise subprocess.TimeoutExpired(cmd, kwargs["timeout"])

        with (
            tempfile.TemporaryDirectory() as tmp,
            mock.patch.object(subprocess, "run", side_effect=timeout),
        ):
            out = Path(tmp) / "session"
            with (
                contextlib.redirect_stdout(io.StringIO()),
                contextlib.redirect_stderr(io.StringIO()),
            ):
                self.assertEqual(
                    runner.main(["--atlas-path", sys.executable, "--out", str(out)]), 1
                )
            self.assertEqual(
                (out / "opengl/probe/console.log").read_bytes(), b"private diagnostic"
            )
            with zipfile.ZipFile(out.with_suffix(".zip")) as archive:
                self.assertEqual(
                    set(archive.namelist()),
                    {"summary.json", "SHA256SUMS", "qualify_paged_sampling.py"},
                )
                data = json.loads(archive.read("summary.json"))
                self.assertFalse(data["passed"])
                self.assertEqual(set(data["backends"]), {"opengl", "vulkan"})
                self.assertNotIn("private diagnostic", str(data))
                self.assertNotIn(tmp, str(data))
                for line in archive.read("SHA256SUMS").decode().splitlines():
                    sha, name = line.split("  ")
                    self.assertEqual(
                        sha, hashlib.sha256(archive.read(name)).hexdigest()
                    )


if __name__ == "__main__":
    unittest.main()
