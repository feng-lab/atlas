"""Offline atlas-trace commands operate on saved projects without credentials."""

import io
import json
import os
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

    def test_report_is_self_contained_and_treats_names_as_data(self):
        name = "</script><script>bad()</script>"
        self.fixture.session.fork(name)
        path = self.project / "map.html"
        args = ["report", self.project, path, "--branch", name]
        self.command(*args)
        text = path.read_text(encoding="utf-8")
        self.assertNotIn(name, text)
        self.assertNotIn(str(self.fixture.image), text)
        self.assertNotIn("<script src=", text)
        self.command(*args, fail=True)
        self.assertEqual(path.read_text(encoding="utf-8"), text)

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
