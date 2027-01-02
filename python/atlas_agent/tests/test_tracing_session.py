"""Exercise project persistence with the real wire types and no Atlas process."""

import runpy
import unittest
from collections import Counter
from copy import deepcopy
from itertools import pairwise
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
from unittest.mock import Mock

from atlas_agent.scene_rpc import SceneClient, _compile_proto
from atlas_agent.tracing import TracingSession


class TracingSessionTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        proto = Path(__file__).resolve().parents[3] / "src/protos/scene.proto"
        with TemporaryDirectory() as temp:
            _compile_proto(proto, Path(temp))
            cls.pb = SimpleNamespace(**runpy.run_path(str(Path(temp) / "scene_pb2.py")))

    def setUp(self):
        self.project = Path(self.enterContext(TemporaryDirectory()))
        self.image = self.project / "volume.v3draw"
        self.image.write_bytes(b"original")
        self.client = Mock(spec=SceneClient)
        objects = self.pb.ListObjectsResponse()
        self.image_info = objects.objects.add(id=4, type="Image", path=str(self.image))
        self.client.list_objects.return_value = objects
        self.client.trace_voxels.return_value = SimpleNamespace(
            volume_size=(20, 30, 40), dtype="u1", spacing=(1, 1, 3)
        )
        self.tree = self.pb.TraceTree()
        self.tree.state.version.CopyFrom(
            self.pb.TraceVersion(tree_id=7, revision="t/1")
        )
        self.tree.state.node_count = 1
        self.tree.nodes.add().point.CopyFrom(
            self.pb.TracePoint(position={"x": 1, "y": 2, "z": 3}, radius=2, type=1)
        )
        self.client.trace_create.return_value = self.tree.state
        self.client.trace_get.return_value = self.tree
        self.session = TracingSession.create(
            self.project, client=self.client, image=self.image, soma=(1, 2, 3), radius=2
        )

    def test_full_volume_rechecks_native_metadata(self):
        saved = TracingSession.open(self.project)
        block = self.client.trace_voxels.return_value
        block.spacing = (1, 1, 1)
        with self.assertRaisesRegex(ValueError, "metadata changed"):
            saved.read_volume(self.client)

    def checkpoint_edit(self):
        edited = deepcopy(self.tree)
        edited.state.version.revision = "t/2"
        edited.nodes[0].point.radius = 4
        self.client.trace_get.return_value = edited
        self.session.checkpoint(edited.state, note="Updated radius")
        return edited

    def trial(self):
        proposal = self.pb.TraceProposal(version=self.session.version, parent_index=0)
        proposal.chain.add(position={"x": 1, "y": 7, "z": 3}, radius=1)
        self.client.trace_preview.return_value = proposal
        return self.session.trace_to(
            parent_index=0, target=(1, 7, 3), radius=1, method="plain"
        )

    def test_changed_file_rejected_live_and_after_reopening(self):
        self.image.write_bytes(b"replacement")
        with self.assertRaises(RuntimeError):
            self.session.trace_seeds([(1, 7, 3)], independent=True)
        self.client.trace_seed_previews.assert_not_called()
        with self.assertRaises(ValueError):
            TracingSession.open(self.project).connect(self.client)
        self.client.load_sources.assert_not_called()

    def test_image_id_reused_for_another_path(self):
        self.image_info.path = str(self.project / "other.v3draw")
        with self.assertRaises(RuntimeError):
            self.session.trace_seeds([(1, 7, 3)], independent=True)
        self.client.trace_seed_previews.assert_not_called()
        self.assertEqual(self.session.trials(), [])

    def test_duplicate_branch_does_not_duplicate_live_tree(self):
        with self.assertRaises(ValueError):
            self.session.fork("main")
        self.client.trace_duplicate.assert_not_called()
        self.assertEqual(self.session.branches(), {"main": self.session.snapshot_id})

    def test_offline_fork_keeps_snapshot_and_isolates_trial_ids(self):
        trial = self.trial()
        branch = TracingSession.open(self.project).fork("alternative")
        self.client.trace_duplicate.assert_not_called()
        self.checkpoint_edit()
        self.assertNotEqual(branch.snapshot_id, self.session.snapshot_id)
        saved = TracingSession.open(self.project, branch="alternative")
        self.assertEqual(saved.snapshot_id, trial["snapshot_id"])
        with self.assertRaises(KeyError):
            saved.trial(trial["id"])

    def test_empty_and_unpinned_checkpoints_leave_head_intact(self):
        head = self.session.snapshot_id
        unpinned = deepcopy(self.tree.state)
        unpinned.version.ClearField("revision")
        with self.assertRaises(ValueError):
            self.session.checkpoint(unpinned, note="Unpinned")
        empty = self.pb.TraceTree()
        empty.state.version.CopyFrom(self.pb.TraceVersion(tree_id=7, revision="t/2"))
        self.client.trace_get.return_value = empty
        with self.assertRaises(ValueError):
            self.session.checkpoint(empty.state, note="Deleted all nodes")
        self.assertEqual(self.session.snapshot_id, head)
        self.assertEqual(TracingSession.open(self.project).snapshot_id, head)

    def test_version_is_pinned_independently_of_mutable_messages(self):
        self.session.version.Clear()
        self.assertEqual(self.session.version.revision, "t/1")
        edited = self.checkpoint_edit()
        edited.state.version.Clear()
        self.assertEqual(
            self.session.version, self.pb.TraceVersion(tree_id=7, revision="t/2")
        )

    def test_stale_writer_cannot_publish_review(self):
        trial = self.trial()
        stale = TracingSession.open(self.project)
        self.checkpoint_edit()
        with self.assertRaises(RuntimeError):
            stale.review(trial["id"], decision="rejected", reason="Old evidence")
        self.assertEqual(self.session.decisions(), [])
        self.assertEqual(self.session.history()[1]["id"], stale.snapshot_id)

    def test_changed_replay_does_not_commit_or_replace_evidence(self):
        trial = self.trial()
        replay = self.client.trace_preview.return_value
        replay.proposal_id = "temporary"
        replay.chain[0].position.z += 1
        with self.assertRaises(RuntimeError):
            self.session.accept(trial["id"], reason="Reviewed the first path")
        self.client.trace_commit.assert_not_called()
        self.assertEqual(self.session.decisions(), [])
        self.assertEqual(TracingSession.open(self.project).trial(trial["id"]), trial)

    def test_export_without_source_cannot_overwrite(self):
        self.image.unlink()
        saved = TracingSession.open(self.project)
        output = self.project / "saved.swc"
        saved.export(output)
        self.assertIn("1 1 1.0 2.0 3.0 2.0 -1", output.read_text())
        output.write_bytes(b"existing work")
        with self.assertRaises(FileExistsError):
            saved.export(output)
        self.assertEqual(output.read_bytes(), b"existing work")

    def test_offline_paths_cover_forks_and_isolated_roots(self):
        edited = deepcopy(self.tree)
        for index, parent in enumerate((0, 1, 1, 3, None, None, 6), start=1):
            node = edited.nodes.add(index=index, parent_index=parent)
            node.point.CopyFrom(
                self.pb.TracePoint(position={"y": index}, radius=1, type=3)
            )
        edited.state.node_count = len(edited.nodes)
        edited.state.version.revision = "t/2"
        self.client.trace_get.return_value = edited
        self.session.checkpoint(edited.state, note="Multiple roots and one bifurcation")
        self.image.unlink()
        graph = TracingSession.open(self.project).snapshot()
        paths = list(graph.paths())
        self.assertEqual(paths, [(0, 1), (1, 2), (1, 3, 4), (5,), (6, 7)])
        self.assertEqual(
            Counter(e for path in paths for e in pairwise(path)), Counter(graph.edges)
        )
        self.assertEqual(graph.types, (1, 3, 3, 3, 3, 3, 3, 3))
        self.assertEqual(graph.xyzr[-1], (0, 7, 0, 1))

    def test_old_trial_uses_original_parent_and_preserves_zero(self):
        trial = self.trial()
        self.client.trace_preview.return_value.chain[0].position.x = 0
        zero = self.session.trace_to(
            parent_index=0, target=(0, 7, 3), radius=1, method="plain"
        )
        self.checkpoint_edit()
        saved = TracingSession.open(self.project)
        self.assertEqual(saved.snapshot().xyzr[0][-1], 4)
        self.assertEqual(saved.trial_path(trial["id"]), [(1, 2, 3, 2), (1, 7, 3, 1)])
        self.assertEqual(
            saved.trial_path(zero["id"], include_parent=False), [(0, 7, 3, 1)]
        )
        with self.assertRaises(ValueError):
            self.session.accept(trial["id"], reason="Based on the previous parent")
        self.client.trace_commit.assert_not_called()

    def test_rejected_seed_is_recorded_with_its_diagnostics(self):
        proposal = self.pb.TraceProposal(rejection="No candidate")
        self.client.trace_seed_previews.return_value = [proposal]
        (trial,) = self.session.trace_seeds([(0, 0, 0)])
        self.assertEqual(trial["result"]["rejection"], "No candidate")
        with self.assertRaises(ValueError):
            self.session.trial_path(trial["id"])
        with self.assertRaises(ValueError):
            self.session.accept(trial["id"], reason="Rejected")
        self.client.trace_seed_preview.assert_not_called()
        self.client.trace_commit.assert_not_called()
