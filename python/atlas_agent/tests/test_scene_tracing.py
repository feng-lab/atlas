import logging
import runpy
import struct
import unittest
import zlib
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
        self.client._logger = Mock(level=logging.INFO)
        self.version = self.pb.TraceVersion(tree_id=2**63 + 1, revision="r1")

    def test_refresh_replaces_only_the_changed_objects_parameter_schemas(self):
        self.client._param_list_cache = {}
        self.client.ensure_view = Mock()
        original, other, refreshed = (self.pb.ParamList() for _ in range(3))
        self.rpc.ListParams.side_effect = [original, other, refreshed]
        self.assertIs(self.client.list_params(id=100), original)
        self.assertIs(self.client.list_params(id=101), other)
        self.assertIs(self.client.list_params(id=100, refresh=True), refreshed)
        self.assertIs(self.client.list_params(id=100), refreshed)
        self.assertIs(self.client.list_params(id=101), other)
        self.assertEqual(self.rpc.ListParams.call_count, 3)

    def test_voxel_stream_preserves_source_and_layout(self):
        chunk = self.pb.TraceVoxelChunk
        for scalar, dtype, width in (
            (chunk.U8, "u1", 1),
            (chunk.U16, "<u2", 2),
            (chunk.F32, "<f4", 4),
            (chunk.F64, "<f8", 8),
        ):
            with self.subTest(dtype=dtype):
                meta = {
                    "scalar": scalar,
                    "volume_size": {"x": 18, "y": 11, "z": 7},
                    "spacing": {"x": 0.25, "y": 0.25, "z": 2},
                }
                data = bytes(range(6 * width))
                self.rpc.TraceVoxels.return_value = iter(
                    [chunk(**meta, data=data[:width]), chunk(**meta, data=data[width:])]
                )
                result = self.client.trace_voxels(
                    image_id=42,
                    channel=2,
                    time=3,
                    origin=(5, 6, 0),
                    size=(3, 1, 2),
                    timeout_sec=90,
                )
                request = self.pb.TraceVoxelsRequest(
                    source={"image_id": 42, "channel": 2, "time": 3},
                    origin={"x": 5, "y": 6, "z": 0},
                    size={"x": 3, "y": 1, "z": 2},
                )
                self.rpc.TraceVoxels.assert_called_with(request, timeout=90)
                self.assertEqual(result.source, (42, 2, 3))
                self.assertEqual(result.origin, (5, 6, 0))
                self.assertEqual(result.size, (3, 1, 2))
                self.assertEqual(result.volume_size, (18, 11, 7))
                self.assertEqual(result.spacing, (0.25, 0.25, 2))
                self.assertEqual(result.dtype, dtype)
                self.assertEqual(result.data, data)
                self.client._logger.debug.assert_called_with(
                    "TraceVoxels ok (%d bytes, %s)", len(data), dtype
                )

    def test_incomplete_or_inconsistent_voxel_stream(self):
        chunk = self.pb.TraceVoxelChunk
        part = chunk(scalar=chunk.U16, data=b"ab")
        for parts in (
            [],
            [part],
            [part, part, part],
            [chunk(scalar=chunk.U16, data=b"a"), chunk(scalar=chunk.U16, data=b"bcd")],
            [chunk(data=b"abcd")],
            [part, chunk(scalar=chunk.U8, data=b"cd")],
            [part, chunk(scalar=chunk.U16, spacing={"x": 1}, data=b"cd")],
            [part, chunk(scalar=chunk.U16, volume_size={"x": 2}, data=b"cd")],
        ):
            self.rpc.TraceVoxels.return_value = parts
            with self.subTest(parts=parts), self.assertRaises(ValueError):
                self.client.trace_voxels(image_id=1, origin=(0, 0, 0), size=(2, 1, 1))
        del self.rpc.TraceVoxels
        with self.assertRaisesRegex(RuntimeError, "TraceVoxels"):
            self.client.trace_voxels(image_id=1, origin=(0, 0, 0), size=(2, 1, 1))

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
        self.client._logger.debug.assert_called_once_with("%s ok", "TraceInspect")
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

    def layer_response(self):
        def png_chunk(kind, data):
            return (
                struct.pack(">I", len(data))
                + kind
                + data
                + struct.pack(">I", zlib.crc32(kind + data))
            )

        chunk = self.pb.TraceLayerChunk
        header = self.pb.TraceInspection(
            source={"image_id": 42, "channel": 1, "time": 2},
            center={"z": 1},
            origin={},
            size={"x": 1, "y": 2, "z": 3},
            slab_radius={"y": 1},
            spacing={"x": 1, "y": 1, "z": 3},
            window={"high": 200},
        )
        args = {
            "image_id": 42,
            "channel": 1,
            "time": 2,
            "center": (0, 0, 1),
            "radius": (0, 1, 1),
            "slab_radius": (0, 1, 0),
            "window": (0, 200),
        }
        parts = [chunk(header=header)]
        expected = {}
        for plane in range(chunk.XY, chunk.YZ_OVERLAY + 1):
            name = chunk.Plane.Name(plane).lower()
            w, h = (int(getattr(header.size, axis)) for axis in name[:2])
            pixels = (b"\0" + bytes([plane]) * w) * h
            png = (
                b"\x89PNG\r\n\x1a\n"
                + png_chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 0, 0, 0, 0))
                + png_chunk(b"IDAT", zlib.compress(pixels))
                + png_chunk(b"IEND", b"")
            )
            expected[name] = png
            for offset, data in ((0, png[:5]), (5, png[5:])):
                parts.append(
                    chunk(plane=plane, offset=offset, total_size=len(png), data=data)
                )
        return args, parts, expected

    def test_layer_stream_preserves_geometry_and_pngs(self):
        args, parts, expected = self.layer_response()
        self.rpc.TraceInspectLayers.return_value = iter(parts)
        staged = {}
        count = 20_000
        nodes = (((i, 0, 1.5), i - 1 if i else None) for i in range(count))
        trial = ((0, i, 2) for i in range(count))
        views = self.client.trace_inspect_layers(
            **args,
            nodes=nodes,
            trial=trial,
            save_layer=staged.__setitem__,
            timeout_sec=90,
        )
        self.assertEqual(views, parts[0].header)
        self.assertEqual(staged, expected)
        self.client._logger.debug.assert_called_once_with("%s ok", "TraceInspectLayers")
        call = self.rpc.TraceInspectLayers.call_args
        self.assertEqual(call.kwargs, {"timeout": 90})
        header, *batches = call.args[0]
        self.assertEqual(
            header,
            self.pb.TraceLayerRequest(
                header=self.pb.TraceInspectRequest(
                    source=views.source,
                    center=views.center,
                    radius={"y": 1, "z": 1},
                    slab_radius=views.slab_radius,
                    window=views.window,
                )
            ),
        )
        self.assertTrue(
            all(not b.HasField("header") and (b.nodes or b.trial) for b in batches)
        )
        self.assertGreater(sum(bool(b.nodes) for b in batches), 1)
        self.assertGreater(sum(bool(b.trial) for b in batches), 1)
        saved = [p for b in batches for p in b.nodes]
        self.assertEqual(len(saved), count)
        self.assertFalse(saved[0].HasField("parent_index"))
        self.assertTrue(saved[1].HasField("parent_index"))
        self.assertEqual(saved[1].parent_index, 0)
        self.assertEqual(saved[-1].parent_index, count - 2)
        self.assertEqual(saved[-1].position, self.pb.Vec3(x=count - 1, z=1.5))
        self.assertEqual([p.y for b in batches for p in b.trial], list(range(count)))

    def test_layer_stream_rejects_bad_framing_and_corrupt_pngs(self):
        args, parts, _ = self.layer_response()
        for invalid in (
            [],
            parts[1:],
            parts[:-1],
            parts + [parts[-1]],
            [parts[0], *parts[3:]],
        ):
            self.rpc.TraceInspectLayers.return_value = invalid
            with self.assertRaises(ValueError):
                self.client.trace_inspect_layers(**args, save_layer=Mock())
        for index, field, value in (
            (0, "plane", 1),
            (1, "offset", 1),
            (1, "data", b""),
            (2, "total_size", 99),
            (2, "offset", 4),
            (-1, "data", parts[-1].data[:-1] + b"!"),
        ):
            with self.subTest(field=field):
                args, broken, _ = self.layer_response()
                setattr(broken[index], field, value)
                self.rpc.TraceInspectLayers.return_value = broken
                with self.assertRaises(ValueError):
                    self.client.trace_inspect_layers(**args, save_layer=Mock())
        for field in ("source", "center", "slab_radius", "window", "size"):
            args, broken, _ = self.layer_response()
            broken[0].header.ClearField(field)
            self.rpc.TraceInspectLayers.return_value = broken
            with self.assertRaises(ValueError):
                self.client.trace_inspect_layers(**args, save_layer=Mock())
        parts[0].header.size.z = 4
        self.rpc.TraceInspectLayers.return_value = parts
        with self.assertRaisesRegex(ValueError, "dimensions"):
            self.client.trace_inspect_layers(**args, save_layer=Mock())

    def test_layer_stream_requires_successful_completion_and_new_server(self):
        args, parts, _ = self.layer_response()
        error = grpc.RpcError()
        error.code = Mock(return_value=grpc.StatusCode.CANCELLED)

        def interrupted():
            yield from parts
            raise error

        self.rpc.TraceInspectLayers.return_value = interrupted()
        with self.assertRaises(grpc.RpcError):
            self.client.trace_inspect_layers(**args, save_layer=Mock())
        self.client._logger.debug.assert_not_called()
        self.assertEqual(len(list(self.rpc.TraceInspectLayers.call_args.args[0])), 1)
        error.code.return_value = grpc.StatusCode.UNIMPLEMENTED
        self.rpc.TraceInspectLayers.side_effect = error
        with self.assertRaisesRegex(RuntimeError, "newer Atlas"):
            self.client.trace_inspect_layers(**args, save_layer=Mock())
        del self.rpc.TraceInspectLayers
        with self.assertRaisesRegex(RuntimeError, "newer Atlas"):
            self.client.trace_inspect_layers(**args, save_layer=Mock())
        self.rpc.TraceInspect.assert_not_called()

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

    def test_seed_preview_new_tree_inspects_and_commits_without_a_version(self):
        source = {"image_id": 2**63 + 7, "channel": 2, "time": 1}
        batch = self.pb.TraceSeedBatch()
        candidate = batch.candidates.add(proposal_id="new", seed_source=source)
        candidate.chain.add(position={"x": 12.5}, radius=2.0)
        self.rpc.TraceSeedPreview.return_value = batch
        proposal = self.client.trace_seed_preview(
            **source, seed=(12.5, 4, 3), seed_radius=8.5, timeout_sec=70
        )
        req = self.pb.TraceSeedPreviewRequest(
            source=source, seeds=[self.pb.Vec3(x=12.5, y=4, z=3)], seed_radius=8.5
        )
        self.rpc.TraceSeedPreview.assert_called_once_with(req, timeout=70)
        self.client._logger.debug.assert_called_once_with("%s ok", "TraceSeedPreview")
        self.assertEqual(proposal, candidate)
        self.rpc.TraceCreate.assert_not_called()
        self.rpc.TraceCommit.assert_not_called()

        self.client.trace_inspect(
            **source, center=(12, 4, 3), radius=(5, 5, 1), proposal=proposal
        )
        overlay = self.rpc.TraceInspect.call_args.args[0]
        self.assertFalse(overlay.HasField("preview_version"))
        self.assertEqual(overlay.proposal_id, "new")
        self.assertEqual(overlay.source, req.source)

        with self.assertRaisesRegex(ValueError, "allow_disconnected"):
            self.client.trace_commit(proposal=proposal, allow_disconnected=True)
        self.rpc.TraceCommit.return_value = self.pb.TraceState(version=self.version)
        state = self.client.trace_commit(proposal=proposal, timeout_sec=18)
        self.rpc.TraceCommit.assert_called_once_with(
            self.pb.TraceCommitRequest(proposal_id="new", new_tree_source=req.source),
            timeout=18,
        )
        self.assertEqual(state.version, self.version)

    def test_client_requires_confirmation_of_local_seed_frame(self):
        batch = self.pb.TraceSeedBatch()
        candidate = batch.candidates.add(seed_fit={"seed_relative": True})
        self.rpc.TraceSeedPreview.return_value = batch
        args = {"image_id": 42, "seed": (11.5, 12, 4), "seed_relative": True}
        self.assertEqual(self.client.trace_seed_preview(**args), candidate)
        self.assertTrue(self.rpc.TraceSeedPreview.call_args.args[0].seed_relative)
        with self.assertRaisesRegex(ValueError, "without a host"):
            self.client.trace_seed_preview(**args, version=self.version)
        self.rpc.TraceSeedPreview.assert_called_once()
        candidate.seed_fit.ClearField("seed_relative")
        with self.assertRaisesRegex(RuntimeError, "confirm"):
            self.client.trace_seed_preview(**args)

    def test_independent_seed_scale_must_be_confirmed(self):
        batch = self.pb.TraceSeedBatch()
        candidate = batch.candidates.add(seed_fit={"fit_scale": 2.5})
        self.rpc.TraceEvaluateSeeds.return_value = batch
        args = {
            "image_id": 42,
            "seed": (11.5, 12, 4),
            "seed_radius": 6,
            "fit_scale": 2.5,
            "evaluate_only": True,
        }
        self.assertEqual(self.client.trace_seed_preview(**args), candidate)
        req = self.rpc.TraceEvaluateSeeds.call_args.args[0]
        self.assertEqual(req.fit_scale, 2.5)
        self.assertEqual(req.seed_radius, 6)
        self.assertEqual(req.seeds[0].x, 11.5)
        with self.assertRaisesRegex(ValueError, "without a host"):
            self.client.trace_seed_preview(**args, version=self.version)
        self.rpc.TraceEvaluateSeeds.assert_called_once()
        candidate.seed_fit.ClearField("fit_scale")
        with self.assertRaisesRegex(RuntimeError, "confirm"):
            self.client.trace_seed_preview(**args)

    def test_seed_batch_keeps_order_and_diagnostics_on_a_host(self):
        source = self.pb.TraceSource(image_id=42)
        batch = self.pb.TraceSeedBatch()
        batch.candidates.add(
            version=self.version,
            seed_source=source,
            rejection="low score",
            seed_fit={"correlation": 0.0},
        )
        batch.candidates.add(
            version=self.version, seed_source=source, proposal_id="separate"
        )
        self.rpc.TraceSeedPreview.return_value = batch
        rejected, proposal = self.client.trace_seed_previews(
            image_id=42,
            seeds=iter([(0, 0, 0), (1, 2.5, 3)]),
            version=self.version,
            z_to_xy_ratio=5.047,
            dense_output=True,
            timeout_sec=45,
        )
        self.rpc.TraceSeedPreview.assert_called_once_with(
            self.pb.TraceSeedPreviewRequest(
                source=source,
                version=self.version,
                seeds=[self.pb.Vec3(), self.pb.Vec3(x=1, y=2.5, z=3)],
                z_to_xy_ratio=5.047,
                dense_output=True,
            ),
            timeout=45,
        )
        self.assertEqual(rejected.rejection, "low score")
        self.assertTrue(rejected.seed_fit.HasField("correlation"))
        with self.assertRaisesRegex(ValueError, "proposal ID"):
            self.client.trace_commit(proposal=rejected)
        self.rpc.TraceCommit.assert_not_called()
        self.client.trace_inspect(
            image_id=42, center=(1, 2, 3), radius=(4, 4, 2), proposal=proposal
        )
        overlay = self.rpc.TraceInspect.call_args.args[0]
        self.assertEqual(overlay.preview_version, self.version)
        self.assertEqual(overlay.proposal_id, "separate")

        self.rpc.TraceCommit.side_effect = [grpc.RpcError(), self.pb.TraceState()]
        with self.assertRaises(grpc.RpcError):
            self.client.trace_commit(proposal=proposal)
        req = self.rpc.TraceCommit.call_args.args[0]
        self.assertFalse(req.allow_disconnected)
        self.client.trace_commit(proposal=proposal, allow_disconnected=True)
        self.assertEqual(
            self.rpc.TraceCommit.call_args.args[0],
            self.pb.TraceCommitRequest(
                version=self.version, proposal_id="separate", allow_disconnected=True
            ),
        )

    def test_fit_only_returns_diagnostics_without_a_committable_branch(self):
        batch = self.pb.TraceSeedBatch()
        batch.candidates.add(seed_fit={"correlation": 0.75, "radius": 4.5})
        self.rpc.TraceSeedPreview.return_value = batch
        fit = self.client.trace_seed_preview(
            image_id=42, seed=(1, 2, 3), seed_radius=4, fit_only=True, timeout_sec=12
        )
        self.rpc.TraceSeedPreview.assert_called_once_with(
            self.pb.TraceSeedPreviewRequest(
                source={"image_id": 42},
                seeds=[self.pb.Vec3(x=1, y=2, z=3)],
                seed_radius=4,
                fit_only=True,
            ),
            timeout=12,
        )
        self.assertEqual(fit.seed_fit.correlation, 0.75)
        self.assertFalse(fit.proposal_id or fit.chain or fit.rejection)
        self.assertFalse(fit.seed_fit.backward_status or fit.seed_fit.forward_status)
        with self.assertRaisesRegex(ValueError, "proposal ID"):
            self.client.trace_commit(proposal=fit)
        self.rpc.TraceCommit.assert_not_called()

    def test_fit_only_rejects_host_and_dense_output(self):
        args = {"image_id": 42, "seeds": [(1, 2, 3)], "fit_only": True}
        with self.assertRaisesRegex(ValueError, "version"):
            self.client.trace_seed_previews(**args, version=self.version)
        with self.assertRaisesRegex(ValueError, "dense_output"):
            self.client.trace_seed_previews(**args, dense_output=True)
        self.rpc.TraceSeedPreview.assert_not_called()

    def test_evaluate_seeds_returns_paths_without_publishing_or_committing(self):
        source = {"image_id": 42, "time": 2}
        batch = self.pb.TraceSeedBatch()
        candidate = batch.candidates.add(version=self.version, parent_index=0)
        candidate.chain.add(position={"x": 3}, radius=1)
        self.rpc.TraceEvaluateSeeds.return_value = batch
        branch = self.client.trace_seed_preview(
            **source,
            seed=(1, 2, 3),
            version=self.version,
            dense_output=True,
            evaluate_only=True,
            seed_radius=5,
            timeout_sec=20,
        )
        req = self.pb.TraceSeedPreviewRequest(
            source=source,
            version=self.version,
            seeds=[self.pb.Vec3(x=1, y=2, z=3)],
            seed_radius=5,
            dense_output=True,
        )
        self.rpc.TraceEvaluateSeeds.assert_called_once_with(req, timeout=20)
        self.client._logger.debug.assert_called_once_with("%s ok", "TraceEvaluateSeeds")
        self.assertEqual(branch, candidate)
        with self.assertRaisesRegex(ValueError, "proposal ID"):
            self.client.trace_commit(proposal=branch)
        with self.assertRaisesRegex(ValueError, "evaluate_only"):
            self.client.trace_seed_previews(
                **source, seeds=[(1, 2, 3)], fit_only=True, evaluate_only=True
            )
        self.rpc.TraceEvaluateSeeds.assert_called_once()
        self.rpc.TraceSeedPreview.assert_not_called()
        self.rpc.TraceCommit.assert_not_called()

    def test_evaluate_extension_never_falls_back_to_pending_preview(self):
        args = {
            "version": self.version,
            "image_id": 42,
            "parent_index": 0,
            "target": (0, 1, 2),
            "radius": 1,
            "method": "smart",
            "evaluate_only": True,
        }
        result = self.pb.TraceProposal(version=self.version, parent_index=0)
        result.chain.add(position={"y": 1, "z": 2}, radius=1)
        self.rpc.TraceEvaluate.return_value = result
        self.assertIs(self.client.trace_preview(**args, timeout_sec=15), result)
        req = self.pb.TracePreviewRequest(
            version=self.version,
            source={"image_id": 42},
            parent_index=0,
            target={"y": 1, "z": 2},
            radius=1,
            method="SMART",
        )
        self.rpc.TraceEvaluate.assert_called_once_with(req, timeout=15)
        self.client._logger.debug.assert_called_once_with("%s ok", "TraceEvaluate")
        self.rpc.TraceEvaluate = None
        with self.assertRaisesRegex(RuntimeError, "not supported"):
            self.client.trace_preview(**args)
        self.rpc.TracePreview.assert_not_called()

    def test_pinned_extension_requires_distinct_wire_method(self):
        args = {
            "version": self.version,
            "image_id": 42,
            "parent_index": 0,
            "target": (1.125, 2.25, 3.375),
            "radius": 2,
            "method": "smart_pinned",
            "z_to_xy_ratio": 5,
        }
        self.rpc.TracePreview.return_value = self.pb.TraceProposal()
        self.client.trace_preview(**args)
        req = self.rpc.TracePreview.call_args.args[0]
        self.assertEqual(req.method, self.pb.TracePreviewRequest.SMART_PINNED)
        self.assertEqual((req.target.x, req.target.y, req.target.z), args["target"])
        self.assertFalse(req.landmarks)
        self.assertEqual(req.z_to_xy_ratio, 5)
        with (
            patch.object(self.pb, "TracePreviewRequest", SimpleNamespace(SMART=2)),
            self.assertRaisesRegex(RuntimeError, "SMART_PINNED is not supported"),
        ):
            self.client.trace_preview(**args, evaluate_only=True)
        self.rpc.TraceEvaluate.assert_not_called()

    def test_pinned_landmarks_send_one_ordered_path_without_a_legacy_target(self):
        via = [(0, 8.25, 9), (5.5, 4, 3)]
        target = (12, 0, 2.375)
        args = {
            "version": self.version,
            "image_id": 42,
            "channel": 1,
            "time": 2,
            "parent_index": 7,
            "via": via,
            "target": target,
            "radius": 2,
            "method": "smart_pinned",
            "z_to_xy_ratio": 5,
        }
        expected = self.pb.TracePreviewRequest(
            version=self.version,
            source={"image_id": 42, "channel": 1, "time": 2},
            parent_index=7,
            landmarks=[self.pb.Vec3(x=x, y=y, z=z) for x, y, z in (*via, target)],
            radius=2,
            method="SMART_PINNED",
            z_to_xy_ratio=5,
        )
        for evaluate, rpc in [
            (True, self.rpc.TraceEvaluate),
            (False, self.rpc.TracePreview),
        ]:
            self.client.trace_preview(**args, evaluate_only=evaluate, timeout_sec=15)
            rpc.assert_called_once_with(expected, timeout=15)
            self.assertFalse(rpc.call_args.args[0].HasField("target"))
        self.rpc.TraceCommit.assert_not_called()

    def test_landmarks_cannot_silently_fall_back_to_one_target(self):
        args = {
            "version": self.version,
            "image_id": 42,
            "parent_index": 0,
            "via": [(2, 3, 4)],
            "target": (8, 5, 6),
            "radius": 1,
        }
        for method in ("plain", "smart"):
            with self.subTest(method=method), self.assertRaises(ValueError):
                self.client.trace_preview(**args, method=method)
        old = SimpleNamespace(
            SMART_PINNED=3, DESCRIPTOR=SimpleNamespace(fields_by_name={"target": None})
        )
        with (
            patch.object(self.pb, "TracePreviewRequest", old),
            self.assertRaises(RuntimeError),
        ):
            self.client.trace_preview(**args, method="smart_pinned", evaluate_only=True)
        self.rpc.TracePreview.assert_not_called()
        self.rpc.TraceEvaluate.assert_not_called()

    def test_seed_preview_requires_seeds_and_one_result_each(self):
        with self.assertRaisesRegex(ValueError, "at least one seed"):
            self.client.trace_seed_previews(image_id=42, seeds=[])
        with self.assertRaisesRegex(ValueError, "revision"):
            self.client.trace_seed_preview(
                image_id=42, seed=(1, 2, 3), version=self.pb.TraceVersion(tree_id=7)
            )
        self.rpc.TraceSeedPreview.assert_not_called()
        self.rpc.TraceSeedPreview.return_value = self.pb.TraceSeedBatch()
        with self.assertRaisesRegex(RuntimeError, "one candidate per seed"):
            self.client.trace_seed_preview(image_id=42, seed=(1, 2, 3))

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
        self.client._logger.debug.assert_called_once_with("%s ok", "TracePreview")

        # The older generated TraceCommitRequest rejects even default-valued
        # keywords for fields that were added with seed tracing.
        with patch.object(
            self.client, "_trace_rpc", wraps=self.client._trace_rpc
        ) as rpc:
            self.client.trace_commit(proposal=proposal, timeout_sec=12)
        rpc.assert_called_once_with(
            "TraceCommit", 12, proposal_id="proposal", version=self.version
        )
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

    def test_reroot_and_connect_use_explicit_indices_and_versions(self):
        # Index zero is already a root, so this edit leaves the revision intact.
        rerooted = self.pb.TraceState(version=self.version)
        self.rpc.TraceReroot.return_value = rerooted
        state = self.client.trace_reroot(
            version=self.version, node_index=0, timeout_sec=11
        )
        self.assertIs(state, rerooted)
        self.rpc.TraceReroot.assert_called_once_with(
            self.pb.TraceRerootRequest(version=self.version, node_index=0), timeout=11
        )

        connected = self.pb.TraceState(
            version={"tree_id": self.version.tree_id, "revision": "r2"}
        )
        self.rpc.TraceConnect.return_value = connected
        result = self.client.trace_connect(
            version=state.version, parent_index=3, child_index=0, timeout_sec=12
        )
        self.assertIs(result, connected)
        self.rpc.TraceConnect.assert_called_once_with(
            self.pb.TraceConnectRequest(
                version=state.version, parent_index=3, child_index=0
            ),
            timeout=12,
        )

    def test_connect_propagates_same_component_error_without_retry(self):
        error = grpc.RpcError("same component")
        self.rpc.TraceConnect.side_effect = error
        with self.assertRaises(grpc.RpcError) as raised:
            self.client.trace_connect(
                version=self.version, parent_index=0, child_index=1
            )
        self.assertIs(raised.exception, error)
        self.rpc.TraceConnect.assert_called_once()
        req = self.rpc.TraceConnect.call_args.args[0]
        self.assertTrue(req.HasField("parent_index"))
        self.rpc.TraceReroot.assert_not_called()

    def test_reroot_and_connect_require_indices_and_revision(self):
        with self.assertRaisesRegex(ValueError, "node_index"):
            self.client.trace_reroot(version=self.version, node_index=None)
        for parent, child in ((None, 0), (0, None)):
            with self.assertRaisesRegex(ValueError, "parent_index and child_index"):
                self.client.trace_connect(
                    version=self.version, parent_index=parent, child_index=child
                )
        self.version.ClearField("revision")
        with self.assertRaisesRegex(ValueError, "revision"):
            self.client.trace_reroot(version=self.version, node_index=0)
        with self.assertRaisesRegex(ValueError, "revision"):
            self.client.trace_connect(
                version=self.version, parent_index=0, child_index=1
            )
        self.rpc.TraceReroot.assert_not_called()
        self.rpc.TraceConnect.assert_not_called()

    def test_duplicate_uses_source_revision_and_returns_new_tree(self):
        copy = self.pb.TraceState(version={"tree_id": 13, "revision": "copy"})
        self.rpc.TraceDuplicate.return_value = copy
        result = self.client.trace_duplicate(version=self.version, timeout_sec=11)
        self.assertIs(result, copy)
        self.rpc.TraceDuplicate.assert_called_once_with(
            self.pb.TraceDuplicateRequest(version=self.version), timeout=11
        )
        self.version.ClearField("revision")
        with self.assertRaisesRegex(ValueError, "revision"):
            self.client.trace_duplicate(version=self.version)
        self.rpc.TraceDuplicate.assert_called_once()

    def test_copy_branch_requires_both_revisions(self):
        donor = self.pb.TraceVersion(tree_id=43, revision="branch")
        state = self.pb.TraceState(version=self.version)
        self.rpc.TraceCopyBranch.return_value = state
        fields = {
            "version": self.version,
            "parent_index": 0,
            "donor_version": donor,
            "root_index": 0,
        }
        self.assertIs(self.client.trace_copy_branch(**fields, timeout_sec=11), state)
        self.rpc.TraceCopyBranch.assert_called_once_with(
            self.pb.TraceCopyBranchRequest(**fields), timeout=11
        )
        donor.ClearField("revision")
        with self.assertRaisesRegex(ValueError, "revision"):
            self.client.trace_copy_branch(**fields)
        self.rpc.TraceCopyBranch.assert_called_once()

    def test_append_nodes_distinguishes_existing_and_batch_indices(self):
        first = {"parent_index": 0, "position": (0, 1, 2), "radius": 0}
        second = {
            "batch_parent_index": 0,
            "position": (3, 4, 5),
            "radius": 1,
            "type": 3,
        }
        state = self.pb.TraceState(version=self.version)
        self.rpc.TraceAppendNodes.return_value = state
        result = self.client.trace_append_nodes(
            version=self.version, nodes=iter([first, second]), timeout_sec=12
        )
        self.assertIs(result, state)
        self.assertEqual(first["position"], (0, 1, 2))
        self.rpc.TraceAppendNodes.assert_called_once_with(
            self.pb.TraceAppendNodesRequest(
                version=self.version,
                nodes=[
                    self.pb.TraceAppendNode(
                        parent_index=0, position=self.pb.Vec3(y=1, z=2), radius=0
                    ),
                    self.pb.TraceAppendNode(
                        batch_parent_index=0,
                        position=self.pb.Vec3(x=3, y=4, z=5),
                        radius=1,
                        type=3,
                    ),
                ],
            ),
            timeout=12,
        )
        self.client._logger.debug.assert_called_once_with("%s ok", "TraceAppendNodes")
        for nodes in (
            [],
            [first | second],
            [first | {"parent_index": None}],
            [{"parent_index": 0, "position": (1, 1, 1)}],
            [{"parent_index": 0, "radius": 3}],
            [{"position": (0, 0, 0), "radius": 1}],
        ):
            with self.assertRaises(ValueError):
                self.client.trace_append_nodes(version=self.version, nodes=nodes)
        self.rpc.TraceAppendNodes.assert_called_once()

    def test_batch_update_preserves_omitted_fields_and_zero_values(self):
        updates = [
            {"index": 0, "type": 0},
            {"index": 3, "position": (0, 0, 0), "radius": 2.5},
        ]
        state = self.pb.TraceState(version=self.version)
        self.rpc.TraceUpdateNodes.return_value = state
        result = self.client.trace_update_nodes(
            version=self.version, updates=iter(updates), timeout_sec=14
        )
        self.assertIs(result, state)
        self.assertEqual(updates[1]["position"], (0, 0, 0))
        self.rpc.TraceUpdateNodes.assert_called_once_with(
            self.pb.TraceUpdateNodesRequest(
                version=self.version,
                updates=[
                    self.pb.TraceNodeUpdate(index=0, type=0),
                    self.pb.TraceNodeUpdate(
                        index=3, position=self.pb.Vec3(), radius=2.5
                    ),
                ],
            ),
            timeout=14,
        )
        self.client._logger.debug.assert_called_once_with("%s ok", "TraceUpdateNodes")

    def test_detach_and_delete_preserve_indices_and_use_one_revision(self):
        req = self.pb.TraceNodeIndicesRequest(version=self.version, indices=[7, 2])
        for call, rpc in [
            (self.client.trace_detach, self.rpc.TraceDetach),
            (self.client.trace_delete, self.rpc.TraceDelete),
        ]:
            state = self.pb.TraceState(version=self.version)
            rpc.return_value = state
            self.assertIs(
                call(version=self.version, indices=iter([7, 2]), timeout_sec=12), state
            )
            rpc.assert_called_once_with(req, timeout=12)

    def test_invalid_node_batches_are_rejected_as_a_whole(self):
        valid = {"index": 1, "type": 1}
        invalid = [
            [],
            [valid, {"index": 2}],
            [valid, {"radius": 3}],
            [valid, {"index": 1, "position": (1, 2, 3)}],
            [valid, {"index": 0, "radius": None}],
        ]
        for updates in invalid:
            with self.assertRaises(ValueError):
                self.client.trace_update_nodes(version=self.version, updates=updates)
        for call in (self.client.trace_detach, self.client.trace_delete):
            for indices in ([], [0, 0], [-1]):
                with self.assertRaises(ValueError):
                    call(version=self.version, indices=indices)
        self.version.ClearField("revision")
        with self.assertRaisesRegex(ValueError, "revision"):
            self.client.trace_update_nodes(version=self.version, updates=[valid])
        self.rpc.TraceUpdateNodes.assert_not_called()
        self.rpc.TraceDelete.assert_not_called()
        self.rpc.TraceDetach.assert_not_called()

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
        self.rpc.TraceGet.return_value = self.pb.TraceTree(
            state={"version": self.version, "node_count": 3}
        )
        self.client.trace_get(tree_id=tree_id)
        first = self.rpc.TraceGet.call_args.args[0]
        self.assertEqual(first, self.pb.TraceGetRequest(tree_id=tree_id))
        self.client._logger.debug.assert_called_once_with("%s ok", "TraceGet")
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
