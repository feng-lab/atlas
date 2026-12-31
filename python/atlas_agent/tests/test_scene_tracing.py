import runpy
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
from unittest.mock import Mock, patch

import grpc
from atlas_agent.scene_rpc import SceneClient, _compile_proto, export_trace_swc


class SceneTracingTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        # Exercise the actual wire types without connecting to or launching Atlas.
        proto = Path(__file__).resolve().parents[3] / "src/protos/scene.proto"
        with TemporaryDirectory() as temp:
            _compile_proto(proto, Path(temp))
            cls.pb = SimpleNamespace(**runpy.run_path(str(Path(temp) / "scene_pb2.py")))

    def setUp(self):
        self.rpc = Mock()
        with patch.object(SceneClient, "__post_init__", return_value=None):
            self.client = SceneClient(_pb2=self.pb, _stub=self.rpc)
        self.client._log_rpc = Mock()
        self.version = self.pb.TraceVersion(tree_id=2**63 + 1, revision="r1")

    def test_pick_uses_the_saved_frame_and_its_source(self):
        source = self.pb.TraceSource(image_id=2**63 + 7, channel=2, time=1)
        self.rpc.TraceCapture.return_value = self.pb.TraceFrame(
            source=source, frame_id="view", width=801, height=599, path="field.png"
        )
        with patch.object(self.client, "ensure_view") as ensure:
            frame = self.client.trace_capture(
                image_id=source.image_id,
                channel=2,
                time=1,
                width=801,
                height=599,
                path=Path("field.png"),
                timeout_sec=90,
            )
        ensure.assert_called_once()
        self.rpc.TraceCapture.assert_called_once_with(
            self.pb.TraceCaptureRequest(
                source=source, width=801, height=599, path="field.png", overwrite=False
            ),
            timeout=90,
        )
        self.rpc.TracePick.return_value = self.pb.TracePeaks()
        miss = self.client.trace_pick(
            frame=frame, x=0, y=598, threshold=2.5, timeout_sec=7
        )
        self.rpc.TracePick.assert_called_once_with(
            self.pb.TracePickRequest(
                source=source, frame_id="view", x=0, y=598, threshold=2.5
            ),
            timeout=7,
        )
        self.assertFalse(miss.HasField("start"))
        self.assertFalse(miss.HasField("end"))
        with self.assertRaisesRegex(ValueError, "frame ID"):
            self.client.trace_pick(frame=self.pb.TraceFrame(), x=0, y=0)
        self.rpc.TracePick.assert_called_once()

    def test_inspect_zero_center_window_and_png_privacy(self):
        source = self.pb.TraceSource(image_id=42, channel=1)
        size = self.pb.Vec3(x=3, y=4, z=5)
        self.rpc.TraceInspect.return_value = self.pb.TraceInspection(
            source=source, size=size, xy_png=b"xy", xz_png=b"xz", yz_png=b"yz"
        )
        args = {"image_id": 42, "channel": 1, "center": (0, 0, 0), "radius": (2, 3, 4)}
        planes = self.client.trace_inspect(**args)
        request = self.rpc.TraceInspect.call_args.args[0]
        self.assertEqual(request.source, source)
        self.assertTrue(request.HasField("center"))
        self.assertEqual(request.center, self.pb.Vec3())
        self.assertEqual(request.radius, self.pb.Vec3(x=2, y=3, z=4))
        self.assertEqual(request.slab_radius, self.pb.Vec3())
        self.assertFalse(request.HasField("window"))
        self.assertEqual(
            (planes.xy_png, planes.xz_png, planes.yz_png), (b"xy", b"xz", b"yz")
        )
        self.client._log_rpc.assert_called_once_with(
            "TraceInspect", request, {"size": size}
        )
        self.client.trace_inspect(**args, slab_radius=(0, 1, 3), window=(0, 4095))
        request = self.rpc.TraceInspect.call_args.args[0]
        self.assertEqual(request.slab_radius, self.pb.Vec3(y=1, z=3))
        self.assertEqual(request.window, self.pb.TraceWindow(low=0, high=4095))
        self.assertFalse(request.HasField("preview_version"))
        proposal = self.pb.TraceProposal(version=self.version, proposal_id="pending")
        self.client.trace_inspect(**args, proposal=proposal)
        request = self.rpc.TraceInspect.call_args.args[0]
        self.assertEqual(request.preview_version, self.version)
        self.assertEqual(request.proposal_id, "pending")
        with self.assertRaisesRegex(ValueError, "proposal ID"):
            self.client.trace_inspect(**args, proposal=self.pb.TraceProposal())

    def test_probe_and_create(self):
        source = {"image_id": 42, "channel": 1, "time": 2}
        start, end = (0, 0, 0), (2.5, 3, 4)
        self.rpc.TraceProbe.return_value = self.pb.TracePeaks()
        peaks = self.client.trace_probe(**source, start=start, end=end, threshold=0.25)
        self.assertEqual(len(peaks.peaks), 0)
        req = self.rpc.TraceProbe.call_args.args[0]
        self.assertEqual(req.source, self.pb.TraceSource(**source))
        self.assertTrue(req.HasField("start"))
        self.assertEqual(req.end, self.pb.Vec3(x=2.5, y=3, z=4))
        self.assertEqual(req.threshold, 0.25)

        self.rpc.TraceCreate.return_value = self.pb.TraceState(
            version=self.version, node_count=1, selected_index=0
        )
        state = self.client.trace_create(**source, soma=end, radius=1.5)
        self.assertTrue(state.HasField("selected_index"))
        self.assertEqual(state.version, self.version)
        self.assertEqual(
            self.rpc.TraceCreate.call_args.args[0],
            self.pb.TraceCreateRequest(source=req.source, soma=req.end, radius=1.5),
        )

    def test_preview_commit_and_stale_history(self):
        self.rpc.TracePreview.return_value = self.pb.TraceProposal(
            version=self.version, proposal_id="proposal"
        )
        proposal = self.client.trace_preview(
            version=self.version,
            image_id=42,
            parent_index=0,
            target=(0, 1, 2),
            radius=1,
            method="smart",
        )
        req = self.rpc.TracePreview.call_args.args[0]
        self.assertTrue(req.HasField("parent_index"))
        self.assertEqual(req.parent_index, 0)
        self.assertEqual(req.version, self.version)
        self.assertEqual(req.method, self.pb.TracePreviewRequest.SMART)
        self.assertEqual(req.source, self.pb.TraceSource(image_id=42))

        self.client.trace_commit(proposal=proposal, timeout_sec=12)
        self.rpc.TraceCommit.assert_called_once_with(
            self.pb.TraceCommitRequest(version=self.version, proposal_id="proposal"),
            timeout=12,
        )
        stale = grpc.RpcError("stale revision")
        self.rpc.TraceHistory.side_effect = stale
        with self.assertRaises(grpc.RpcError) as raised:
            self.client.trace_history(version=self.version, action="undo")
        self.assertIs(raised.exception, stale)
        self.rpc.TraceHistory.assert_called_once()
        req = self.rpc.TraceHistory.call_args.args[0]
        self.assertEqual(req.version, self.version)
        self.assertEqual(req.action, self.pb.TraceHistoryRequest.UNDO)

    def test_reject_missing_revision_and_negative_index(self):
        args = {"image_id": 42, "target": (1, 2, 3), "radius": 1, "method": "plain"}
        with self.assertRaises(ValueError):
            self.client.trace_preview(**args, version=self.version, parent_index=-1)
        self.version.ClearField("revision")
        with self.assertRaisesRegex(ValueError, "revision"):
            self.client.trace_preview(**args, version=self.version, parent_index=0)
        self.rpc.TracePreview.assert_not_called()

    def test_paging_keeps_revision(self):
        tree_id = self.version.tree_id
        self.client.trace_get(tree_id=tree_id)
        first = self.rpc.TraceGet.call_args.args[0]
        self.assertEqual(first, self.pb.TraceGetRequest(tree_id=tree_id))
        with self.assertRaisesRegex(ValueError, "expected_revision"):
            self.client.trace_get(tree_id=tree_id, offset=1)
        self.client.trace_get(
            tree_id=tree_id, expected_revision="r1", offset=1, limit=2
        )
        self.assertEqual(
            self.rpc.TraceGet.call_args.args[0],
            self.pb.TraceGetRequest(
                tree_id=tree_id, expected_revision="r1", offset=1, limit=2
            ),
        )

    def test_export_complete_forest_only_and_never_overwrite(self):
        tree = self.pb.TraceTree(state={"version": self.version, "node_count": 3})
        for i in range(3):
            tree.nodes.add(
                index=i, point={"position": {"x": i}, "type": 1, "radius": 0.5}
            )
        tree.nodes[1].parent_index = 0
        with TemporaryDirectory() as temp:
            path = Path(temp) / "trace.swc"
            export_trace_swc(tree, path)
            expected = path.read_text().splitlines()
            self.assertEqual(
                expected[1:],
                [
                    "1 1 0.0 0.0 0.0 0.5 -1",
                    "2 1 1.0 0.0 0.0 0.5 1",
                    "3 1 2.0 0.0 0.0 0.5 -1",
                ],
            )
            tree.nodes[1].point.radius = 1.5
            with self.assertRaises(FileExistsError):
                export_trace_swc(tree, path)
            self.assertEqual(path.read_text().splitlines(), expected)

            invalid = Path(temp) / "invalid.swc"
            tree.nodes[1].parent_index = 1
            with self.assertRaisesRegex(ValueError, "parent"):
                export_trace_swc(tree, invalid)
            tree.nodes[1].parent_index = 0
            tree.nodes[2].index = 3
            with self.assertRaisesRegex(ValueError, "index"):
                export_trace_swc(tree, invalid)
            del tree.nodes[2]
            with self.assertRaisesRegex(ValueError, "complete"):
                export_trace_swc(tree, invalid)
            self.assertFalse(invalid.exists())
