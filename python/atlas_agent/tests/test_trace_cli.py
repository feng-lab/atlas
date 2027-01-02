"""Offline atlas-trace commands operate on saved projects without credentials."""

import io
import json
import os
import sys
import unittest
from contextlib import redirect_stderr, redirect_stdout
from unittest.mock import patch

from atlas_agent.trace_cli import main

if __package__:
    from . import test_tracing_session as fixtures
else:
    import test_tracing_session as fixtures


class TraceCommandTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        fixtures.TracingSessionTest.setUpClass()

    def setUp(self):
        self.fixture = fixtures.TracingSessionTest()
        self.addCleanup(self.fixture.doCleanups)
        self.fixture.setUp()
        self.project = self.fixture.project
        self.head = self.fixture.session.snapshot_id
        self.enterContext(patch.dict(os.environ))
        os.environ.pop("OPENAI_API_KEY", None)
        self.enterContext(
            patch(
                "atlas_agent.scene_rpc.SceneClient.__post_init__",
                side_effect=AssertionError("Offline command started Atlas"),
            )
        )

    def command(self, *args, fail=False):
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            code = main(list(map(str, args)))
        if fail:
            self.assertNotEqual(code, 0)
            self.assertTrue(err.getvalue().strip())
            return None
        self.assertEqual(code, 0, err.getvalue())
        return json.loads(out.getvalue())

    def test_offline_fork_inspection_and_status(self):
        self.fixture.image.unlink()
        other = "second opinion"
        fork = self.command("fork", self.project, other)
        self.assertEqual((fork["branch"], fork["snapshot_id"]), (other, self.head))
        # One step along Z in the fixture measures three spacing units.
        tree = self.fixture.tree
        tree.nodes.add(index=1, parent_index=0).point.CopyFrom(
            self.fixture.pb.TracePoint(
                position={"x": 1, "y": 2, "z": 4}, radius=1, type=3
            )
        )
        tree.state.node_count = 2
        tree.state.version.revision = "t/2"
        self.fixture.session.checkpoint(tree.state, note="Extended main")
        status = self.command("status", self.project)
        self.assertEqual(
            status["branches"],
            {other: self.head, "main": self.fixture.session.snapshot_id},
        )
        saved = self.command("inspect", self.project, "--branch", other)
        self.assertEqual((saved["branch"], saved["snapshot_id"]), (other, self.head))
        self.assertEqual(saved["summary"]["isolated_root_count"], 1)
        self.assertEqual(saved["summary"]["total_length"], 0)
        current = self.command("inspect", self.project)
        self.assertEqual(current["summary"]["total_length"], 3)
        self.assertEqual(current["tips"][0]["index"], 1)
        child = self.command("fork", self.project, "third", "--branch", other)
        self.assertEqual(child["snapshot_id"], self.head)
        summary = self.command("inspect", self.project, "--branch", other, "--summary")
        self.assertEqual(summary["summary"], saved["summary"])
        for key in ("paths", "tips", "forks"):
            self.assertIn(key, saved)
            self.assertNotIn(key, summary)

    def test_recover_an_ancestor_without_moving_either_branch(self):
        self.command("fork", self.project, "other")
        self.fixture.checkpoint_edit()
        now = self.fixture.session.snapshot_id
        self.fixture.image.unlink()
        args = ["fork", self.project, "repair", "--from-snapshot"]
        self.command(*args, now, "--branch", "other", fail=True)
        self.command(*args, self.head, "--expect-snapshot", self.head, fail=True)
        branch = self.command(*args, self.head, "--expect-snapshot", now)
        self.assertEqual(branch, {"branch": "repair", "snapshot_id": self.head})
        self.assertEqual(
            self.command("status", self.project)["branches"],
            {"repair": self.head, "main": now, "other": self.head},
        )
        self.fixture.client.trace_duplicate.assert_not_called()

    def test_export_requires_matching_snapshot_and_fresh_file(self):
        self.fixture.image.unlink()
        path = self.project / "trace.swc"
        args = ["export", self.project, path, "--expect-snapshot", self.head]
        self.command("fork", self.project, "old")
        self.fixture.checkpoint_edit()
        self.command(*args, fail=True)
        self.assertFalse(path.exists())
        exported = self.command(*args, "--branch", "old")
        self.assertEqual(
            (exported["branch"], exported["snapshot_id"]), ("old", self.head)
        )
        contents = path.read_bytes()
        self.assertIn(b"1 1 1.0 2.0 3.0 2.0 -1", contents)
        self.command("export", self.project, path, fail=True)
        self.assertEqual(path.read_bytes(), contents)

    def test_summary_and_selected_trial_evidence(self):
        first = self.fixture.trial()
        second = self.fixture.trial()
        for t in (first, second):
            self.fixture.session.review(
                t["id"], decision="deferred", reason="Check the crossing"
            )
        self.fixture.image.unlink()
        summary = self.command("trials", self.project)
        self.assertEqual([row["chain_nodes"] for row in summary["trials"]], [1, 1])
        selected = self.command("trials", self.project, "--id", second["id"])
        self.assertEqual(selected["trial"], second)
        self.assertEqual([d["trial_id"] for d in selected["decisions"]], [second["id"]])

    @staticmethod
    def mock_capture(binary, root, count, size):
        for i in range(count):
            (root / f"view_{i:04}.png").write_bytes(bytes([i]))

    @patch("atlas_agent.trace_render._capture", side_effect=mock_capture)
    def test_report_uses_native_source_and_alternatives(self, capture):
        name = "</script><script>bad()</script>"
        self.fixture.session.fork(name)
        path = self.project / "review.html"
        args = [
            "report",
            self.project,
            path,
            "--branch",
            name,
            "--atlas",
            sys.executable,
            "--alternative",
            "main",
            "Another <route>",
        ]
        self.command(*args)
        text = path.read_text(encoding="utf-8")
        self.assertEqual(capture.call_args.args[2], 3)
        self.assertIn("Another &lt;route&gt;", text)
        self.assertNotIn(name, text)
        self.assertNotIn(str(self.fixture.image), text)
        self.assertNotIn("<script", text)
        self.assertEqual(text.count("data:image/png;base64,"), 3)
        self.command(*args, fail=True)
        capture.assert_called_once()
        self.assertEqual(path.read_text(encoding="utf-8"), text)

    @patch("atlas_agent.trace_render._capture", side_effect=mock_capture)
    def test_private_views_use_one_batch_and_preserve_trial_parent(self, capture):
        trial = self.fixture.trial()
        out = self.project / "angles"
        args = [
            "render",
            self.project,
            out,
            "--atlas",
            sys.executable,
            "--trial",
            trial["id"],
            "--direction",
            0,
            0,
            1,
            "--direction",
            1,
            0,
            0,
            "--center",
            1,
            2,
            3,
            "--span",
            24,
            "--window",
            2,
            120,
            "--mode",
            "dvr",
            "--sampling-rate",
            16,
            "--depth-tested",
        ]
        result = self.command(*args)
        self.assertEqual(result, json.loads((out / "render.json").read_text()))
        self.assertEqual(capture.call_args.args[2], 4)
        self.assertEqual((out / "trace.swc").read_text(), self.fixture.session._swc())
        self.assertEqual(
            [
                line.split()[2:5]
                for line in (out / "trial.swc").read_text().splitlines()
            ],
            [["1.0", "2.0", "3.0"], ["1.0", "7.0", "3.0"]],
        )
        native = json.loads((out / "views.animation3d").read_text())["Animation3D"]

        def values(obj, key):
            return [v["value"] for v in obj[key]["keys"]]

        cameras = values(native, "Camera 3DCamera")
        self.assertEqual(cameras[::2], cameras[1::2])
        self.assertEqual(cameras[0]["Center Position Vec3"], [1, 2, 9])
        self.assertNotEqual(cameras[0], cameras[2])
        for layer in ("101", "102"):
            self.assertEqual(values(native[layer], "Visible Bool"), [False, True] * 2)
            self.assertEqual(values(native[layer], "Stay On Top Bool"), [False])
        transform = values(native["100"], "Coord Transform 3DTransform")[0]
        self.assertEqual(transform["Translation Vec3"], [-0.5, -0.5, -1.5])
        self.assertEqual(
            values(native["100"], "Channel 1 Display Range DoubleSpan"), [[2, 120]]
        )
        self.assertEqual(values(native["100"], "Sampling Rate Float"), [16])
        self.command(*args, fail=True)
        capture.assert_called_once()

    @patch("atlas_agent.trace_render._capture")
    def test_private_views_reject_bad_requests_without_publishing(self, capture):
        out = self.project / "angles"
        args = ["render", self.project, out, "--atlas", sys.executable]
        for option in (
            ["--direction", 0, 0, 0],
            ["--up", 0, 0, 1],
            ["--center", 1, 2, 40],
            ["--span", "nan"],
            ["--size", 0, 50],
            ["--window", 4, 4],
            ["--sampling-rate", "nan"],
            ["--sampling-rate", 0],
        ):
            with self.subTest(option=option):
                self.command(*args, *option, fail=True)
        capture.assert_not_called()
        capture.side_effect = RuntimeError("Atlas failed")
        self.command(*args, fail=True)
        self.fixture.image.write_bytes(b"changed")
        self.command(*args, fail=True)
        capture.assert_called_once()
        self.assertFalse(out.exists())

    def test_depth_reads_one_box_and_returns_absolute_voxels(self):
        try:
            import numpy as np
        except ModuleNotFoundError:
            self.skipTest("Depth inspection requires NumPy")
        from atlas_agent.scene_rpc import TraceVoxelBlock

        client = self.fixture.client
        client.reset_mock()
        data = np.zeros((40, 3, 5), dtype="u1")
        data[0, 1, 1], data[39, 1, 1], data[5, 1, 3] = 64, 120, 90
        client.trace_voxels.return_value = TraceVoxelBlock(
            (5, 6, 0), (5, 3, 40), (20, 30, 40), (1, 1, 3), "u1", data.tobytes()
        )
        args = [
            "depth",
            self.project,
            "--point",
            6,
            7,
            "--point",
            8,
            7,
            "--radius",
            1,
            "--threshold",
            32,
            "--expect-snapshot",
        ]
        with patch("atlas_agent.scene_rpc.SceneClient", return_value=client):
            self.command(*args, self.head + 1, fail=True)
            result = self.command(*args, self.head)
        client.trace_voxels.assert_called_once_with(
            image_id=4, channel=0, time=0, origin=(5, 6, 0), size=(5, 3, 40)
        )
        client.trace_create.assert_not_called()
        self.assertEqual(result["source"], self.fixture.session.config["source"])
        self.assertEqual(
            [[p["xyz"] for p in q["peaks"]] for q in result["queries"]],
            [[[6, 7, 39], [6, 7, 0]], [[8, 7, 5]]],
        )

    def test_views_stage_native_layers_and_send_pinned_geometry(self):
        trial = self.fixture.trial()["id"]
        client = self.fixture.client
        client.reset_mock()
        views = self.fixture.pb.TraceInspection(
            source={"image_id": 4},
            center={"x": 2, "y": 5, "z": 3},
            origin={"x": 1, "y": 2, "z": 1},
            size={"x": 3, "y": 7, "z": 5},
            spacing={"x": 1, "y": 1, "z": 3},
            window={"low": 0, "high": 20},
        )

        def inspect(*, save_layer, **kwargs):
            for name in ("xy", "xz", "yz"):
                for key in (name, name + "_overlay"):
                    save_layer(key, key.encode())
            return views

        client.trace_inspect_layers.side_effect = inspect
        out = self.project / "views"
        args = [
            "views",
            self.project,
            out,
            "--trial",
            trial,
            "--center",
            2,
            5,
            3,
            "--radius",
            1,
            3,
            2,
            "--slab-radius",
            0,
            0,
            0,
        ]
        with patch("atlas_agent.scene_rpc.SceneClient", return_value=client):
            result = self.command(*args)
            self.command(*args, fail=True)
            client.trace_inspect_layers.assert_called_once()
            request = client.trace_inspect_layers.call_args.kwargs
            self.assertEqual(list(request["nodes"]), [((1, 2, 3), None)])
            # Include the attachment point even though the slab excludes both endpoints.
            self.assertEqual(list(request["trial"]), [(1, 2, 3), (1, 7, 3)])
            self.assertEqual(request["image_id"], 4)
            self.assertEqual(request["center"], [2, 5, 3])
            self.assertEqual(request["radius"], [1, 3, 2])
            self.assertEqual(request["slab_radius"], [0, 0, 0])
            self.assertEqual(json.loads((out / "views.json").read_text()), result)
            self.assertEqual(result["snapshot_id"], self.head)
            self.assertEqual(result["source"], self.fixture.session.config["source"])
            for name in ("xy", "xz", "yz"):
                self.assertEqual((out / f"{name}.png").read_bytes(), name.encode())
                self.assertEqual(
                    (out / f"{name}-overlay.png").read_bytes(),
                    f"{name}_overlay".encode(),
                )
            self.assertEqual(result["planes"]["xz"]["depth_range"], [5, 5])

            views.center.CopyFrom(self.fixture.pb.Vec3(x=10, y=15, z=20))
            views.slab_radius.CopyFrom(views.center)
            views.origin.Clear()
            views.size.CopyFrom(self.fixture.pb.Vec3(x=20, y=30, z=40))
            other = self.project / "second"
            self.command("views", self.project, other)
            self.assertEqual(len(list(other.iterdir())), 7)
            self.assertEqual(
                list(client.trace_inspect_layers.call_args.kwargs["trial"]), []
            )
            client.trace_inspect.assert_not_called()
            client.trace_create.assert_not_called()
            client.trace_duplicate.assert_not_called()

            third = self.project / "third"
            views.source.channel = 1
            self.command("views", self.project, third, fail=True)
            views.source.channel = 0
            views.size.z -= 1
            self.command("views", self.project, third, fail=True)
            self.assertFalse(third.exists())
            self.fixture.checkpoint_edit()
            client.trace_inspect_layers.reset_mock()
            self.command("views", self.project, third, "--trial", trial, fail=True)
            client.trace_inspect_layers.assert_not_called()

    def test_support_checks_saved_volume_and_does_not_restore_a_tree(self):
        try:
            from atlas_agent.trace_support import inspect_trace_support  # noqa: F401
        except ModuleNotFoundError as exc:
            if exc.name in {"numpy", "scipy"}:
                self.skipTest("Image review requires NumPy and SciPy")
            raise
        from atlas_agent.scene_rpc import TraceVoxelBlock

        args = [
            "support",
            self.project,
            "--threshold",
            1,
            "--offset",
            1,
            "--width",
            1,
            "--distances",
            1,
            2,
            "--expect-snapshot",
        ]
        self.command(*args, self.head + 1, fail=True)
        client = self.fixture.client
        client.reset_mock()
        size = (20, 30, 40)
        client.trace_voxels.return_value = TraceVoxelBlock(
            (0, 0, 0), size, size, (1, 1, 3), "u1", bytes(20 * 30 * 40)
        )
        with patch("atlas_agent.scene_rpc.SceneClient", return_value=client) as create:
            result = self.command(*args, self.head)
            create.assert_called_once_with(launch_if_missing=False)
        self.assertEqual(result["snapshot_id"], self.head)
        self.assertEqual(result["summary"]["supported_voxels_in_tree"], 0)
        self.assertEqual(result["endpoints"][0]["role"], "isolated")
        client.trace_voxels.assert_called_once_with(
            image_id=4, channel=0, time=0, origin=(0, 0, 0), size=size
        )
        client.trace_duplicate.assert_not_called()
        client.trace_create.assert_not_called()
        with patch("atlas_agent.scene_rpc.SceneClient", return_value=client):
            short = self.command(*args, self.head, "--summary")
        self.assertEqual(short["summary"], result["summary"])
        self.assertNotIn("endpoints", short)
        self.assertNotIn("exits", short)
        args = [
            "candidates",
            self.project,
            "--thresholds",
            1,
            2,
            "--offset",
            1,
            "--reach",
            5,
            "--width",
            2,
            "--expect-snapshot",
            self.head,
        ]
        with patch("atlas_agent.scene_rpc.SceneClient", return_value=client):
            full = self.command(*args)
            short = self.command(*args, "--summary")
        self.assertEqual(full["snapshot_id"], self.head)
        self.assertEqual(full["source"], self.fixture.session.config["source"])
        self.assertEqual([level["threshold"] for level in full["levels"]], [1, 2])
        for level in full["levels"]:
            self.assertEqual(level.pop("groups"), [])
        self.assertEqual(full, short)
        client.trace_duplicate.assert_not_called()

    def test_missing_project_is_not_created(self):
        missing = self.project / "missing"
        self.command("status", missing, fail=True)
        self.assertFalse(missing.exists())

    def test_review_persists_evidence_and_indices_require_pinning(self):
        trial = self.fixture.trial()
        evidence = self.project / "evidence.json"
        evidence.write_text('{"signal": 100}')
        self.command(
            "review",
            self.project,
            trial["id"],
            "--decision",
            "deferred",
            "--reason",
            "Recheck the join",
            "--evidence",
            evidence,
        )
        evidence.unlink()
        saved = self.command("trials", self.project, "--id", trial["id"])
        self.assertEqual(saved["decisions"][0]["evidence"], {"signal": 100})
        self.command(
            "attach",
            self.project,
            trial["id"],
            "--parent",
            0,
            "--nodes",
            0,
            1,
            "--reason",
            "attach",
            fail=True,
        )
        self.command(
            "guide",
            self.project,
            "--parent",
            0,
            "--target",
            3,
            2,
            1,
            "--radius",
            1,
            fail=True,
        )

    def test_offline_comparisons_and_image_checks(self):
        try:
            from atlas_agent.trace_candidates import candidate_seeds
        except ModuleNotFoundError as exc:
            if exc.name in {"numpy", "scipy"}:
                self.skipTest("Comparison requires NumPy and SciPy")
            raise
        from atlas_agent.scene_rpc import TraceVoxelBlock

        first = self.fixture.trial()
        second = self.fixture.trial()
        opts = ["--step", 1, "--tolerance", 1, "--max-angle", 30]
        self.command("fork", self.project, "alternative")
        result = self.command(
            "compare", self.project, "alternative", *opts, "--summary"
        )
        self.assertEqual(
            result["other"], {"branch": "alternative", "snapshot_id": self.head}
        )
        self.command(
            "compare",
            self.project,
            "alternative",
            *opts,
            "--expect-other-snapshot",
            self.head + 1,
            fail=True,
        )
        fits = self.command(
            "compare-trials", self.project, first["id"], second["id"], *opts
        )
        self.assertEqual(fits["summary"]["trial_count"], 2)
        client = self.fixture.client

        def constant(origin, size, **kwargs):
            x, y, z = size
            return TraceVoxelBlock(
                origin, size, (20, 30, 40), (1, 1, 3), "u1", bytes([30]) * (x * y * z)
            )

        client.trace_voxels.side_effect = constant
        with patch("atlas_agent.scene_rpc.SceneClient", return_value=client):
            review = self.command(
                "bridge",
                self.project,
                first["id"],
                "--parent",
                0,
                "--node",
                0,
                "--expect-snapshot",
                self.head,
                "--radius",
                1,
            )
            self.assertEqual(review["direct_minimum"], 30)
            self.assertEqual(review["endpoints_xyz"], [[1, 2, 3], [1, 7, 3]])
            self.assertEqual(client.trace_voxels.call_args.kwargs["size"], (3, 8, 3))
            self.assertEqual(client.trace_voxels.call_args.kwargs["origin"], (0, 1, 2))
            weak = self.command("weak", self.project, "--threshold", 5)
            self.assertEqual(weak["regions"], [])
            full = self.command(
                "candidates",
                self.project,
                "--thresholds",
                20,
                "--reach",
                4,
                "--offset",
                1,
                "--width",
                4,
            )
        session = self.fixture.session
        seeds = candidate_seeds(session, full, threshold=20)
        self.assertTrue(seeds)
        with self.assertRaisesRegex(ValueError, "group"):
            candidate_seeds(session, full, threshold=20, groups=[-1])
        with self.assertRaisesRegex(ValueError, "Regenerate"):
            candidate_seeds(
                session, full | {"snapshot_sha256": "other tree"}, threshold=20
            )
        with self.assertRaisesRegex(ValueError, "Regenerate"):
            candidate_seeds(
                session, full | {"snapshot_id": self.head + 1}, threshold=20
            )
        client.trace_duplicate.assert_not_called()
