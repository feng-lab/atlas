"""Set ATLAS_TEST_LIVE_TRACING=1 only with a disposable, empty local Atlas."""

import os
import struct
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import patch

import grpc
from atlas_agent.scene_rpc import SceneClient, export_trace_swc


def write_crossing(path):
    # The dim horizontal target and a brighter vertical fiber cross only in XY.
    width, height, depth = 40, 32, 30
    voxels = bytearray(width * height * depth)
    for x in range(4, 36):
        voxels[(8 * height + 16) * width + x] = 160
    for y in range(4, 28):
        voxels[(24 * height + y) * width + 20] = 250
    header = b"raw_image_stack_by_hpengL" + struct.pack(
        "<H4I", 1, width, height, depth, 1
    )
    path.write_bytes(header + voxels)


@unittest.skipUnless(
    os.getenv("ATLAS_TEST_LIVE_TRACING") == "1", "needs disposable Atlas"
)
class LiveTracingTest(unittest.TestCase):
    def check_tracing_views(self, client, image, work):
        def apply(camera):
            self.assertTrue(
                client.apply_params(
                    [{"id": 0, "json_key": "Camera 3DCamera", "value": camera}]
                )
            )

        # Aim the central pixel through the centers of both crossing voxels.
        xy = client.camera_reset_view(mode="XY", ids=[image])
        xy["Center Position Vec3"] = [20.5, 16.5, 16]
        xy["Eye Position Vec3"] = [20.5, 16.5, -64]
        xy["Up Vector Vec3"] = [0, -1, 0]
        apply(xy)
        size = {"width": 401, "height": 301}
        frame = client.trace_capture(image_id=image, path=work / "xy.png", **size)
        self.assertTrue(Path(frame.path).is_file())

        # Moving the camera and taking a regular screenshot must preserve the pick.
        apply(client.camera_reset_view(mode="XZ", ids=[image]))
        ordinary = client.screenshot_3d(path=work / "xz.png", **size)
        self.assertTrue(ordinary["ok"], ordinary)
        camera = client.camera_get()
        pixel = {"x": frame.width // 2, "y": frame.height // 2}
        pick = client.trace_pick(frame=frame, **pixel, threshold=100)
        self.assertEqual(
            [(p.voxel.z, p.intensity) for p in pick.peaks], [(8, 160), (24, 250)]
        )
        self.assertLess(pick.start.z, 8)
        self.assertGreater(pick.end.z, 24)

        target = pick.peaks[0].voxel
        views = client.trace_inspect(
            image_id=image,
            center=(target.x, target.y, target.z),
            radius=(5, 4, 3),
            slab_radius=(1, 1, 1),
            window=(0, 255),
        )
        self.assertEqual((views.origin.x, views.origin.y, views.origin.z), (15, 12, 5))
        for png, extent in (
            (views.xy_png, (11, 9)),
            (views.xz_png, (11, 7)),
            (views.yz_png, (9, 7)),
        ):
            self.assertEqual(png[:8], b"\x89PNG\r\n\x1a\n")
            self.assertEqual(struct.unpack_from(">II", png, 16), extent)
        self.assertEqual(client.camera_get(), camera)

        # The normalized upper face 24/30 rounds up in float. It must still
        # end the probe before the brighter voxel at Z 24.
        apply(xy)
        cut = {"id": image, "json_key": "Z Cut FloatSpan"}
        self.assertTrue(client.apply_params([{**cut, "value": [0, 24]}]))
        clipped = client.trace_capture(image_id=image, path=work / "cut.png", **size)
        self.assertTrue(client.apply_params([{**cut, "value": [0, 30]}]))
        probe = client.trace_pick(frame=clipped, **pixel, threshold=100)
        self.assertEqual(probe.end.z, 23.5)
        self.assertEqual([(p.voxel.z, p.intensity) for p in probe.peaks], [(8, 160)])
        with self.assertRaises(grpc.RpcError) as superseded:
            client.trace_pick(frame=frame, **pixel)
        self.assertEqual(superseded.exception.code(), grpc.StatusCode.ABORTED)

    def test_follow_dim_fiber(self):
        # Prevent SceneClient from launching a regular user session on connection failure.
        with patch(
            "atlas_agent.scene_rpc._resolve_install_dir_for_launch", return_value=None
        ):
            client = SceneClient(address="127.0.0.1:50051")
        self.addCleanup(client._tmpdir.cleanup)
        self.addCleanup(client._channel.close)
        self.assertFalse(
            client.list_objects().objects, "Refusing to modify an occupied Atlas"
        )

        work = Path(self.enterContext(TemporaryDirectory()))
        path = work / "crossing.v3draw"
        write_crossing(path)
        load = client.load_sources([str(path)])
        owned = list(load["loaded_ids"])
        if owned:
            self.addCleanup(
                lambda: self.assertTrue(
                    client.remove_objects(owned, allow_unsaved=True)
                )
            )
        self.assertTrue(load["ok"], load)
        (image,) = owned
        self.check_tracing_views(client, image, work)

        start, end = (20, 16, 0), (20, 16, 31)
        for a, b in [(start, end), (end, start)]:
            peaks = client.trace_probe(
                image_id=image, start=a, end=b, threshold=100
            ).peaks
            expected = [(8, 160), (24, 250)]
            if a == end:
                expected.reverse()
            self.assertEqual([(p.voxel.z, p.intensity) for p in peaks], expected)

        root = client.trace_create(image_id=image, soma=(4, 16, 8), radius=1)
        tree_id = root.version.tree_id
        owned.append(tree_id)
        before = client.trace_get(tree_id=tree_id)
        args = {
            "version": root.version,
            "image_id": image,
            "parent_index": 0,
            "radius": 1,
        }
        with self.assertRaises(grpc.RpcError) as invalid:
            client.trace_preview(
                **args, target=(35, 16, 8), method="smart", z_to_xy_ratio=0
            )
        self.assertEqual(invalid.exception.code(), grpc.StatusCode.INVALID_ARGUMENT)
        rejected = client.trace_preview(**args, target=(20, 16, 24), method="plain")
        chosen = client.trace_preview(
            **args, target=(35, 16, 8), method="smart", z_to_xy_ratio=1.0
        )
        self.assertGreater(chosen.chain[-1].position.x, 20)
        for point in chosen.chain:
            self.assertAlmostEqual(point.position.z, 8, delta=1)
        patch_args = {
            "image_id": image,
            "center": (20, 16, 8),
            "radius": (17, 10, 6),
            "window": (0, 255),
        }
        bare = client.trace_inspect(**patch_args)
        review = client.trace_inspect(**patch_args, proposal=chosen)
        self.assertNotEqual(review.xy_png, bare.xy_png)
        # The proposed line must be absent on the brighter fiber's XY plane.
        other = {**patch_args, "center": (20, 16, 24)}
        self.assertEqual(
            client.trace_inspect(**other, proposal=chosen).xy_png,
            client.trace_inspect(**other).xy_png,
        )
        with self.assertRaises(grpc.RpcError) as stale_review:
            client.trace_inspect(**patch_args, proposal=rejected)
        self.assertEqual(stale_review.exception.code(), grpc.StatusCode.ABORTED)
        self.assertEqual(client.trace_get(tree_id=tree_id), before)
        with self.assertRaises(grpc.RpcError) as superseded:
            client.trace_commit(proposal=rejected)
        self.assertEqual(superseded.exception.code(), grpc.StatusCode.ABORTED)

        added = client.trace_commit(proposal=chosen)
        with self.assertRaises(grpc.RpcError) as committed:
            client.trace_inspect(**patch_args, proposal=chosen)
        self.assertEqual(committed.exception.code(), grpc.StatusCode.ABORTED)
        tree = client.trace_get(
            tree_id=tree_id, expected_revision=added.version.revision
        )
        self.assertEqual([n.point for n in tree.nodes[1:]], list(chosen.chain))
        self.assertFalse(tree.nodes[0].HasField("parent_index"))
        for index, node in enumerate(tree.nodes[1:]):
            self.assertTrue(node.HasField("parent_index"))
            self.assertEqual(node.parent_index, index)
        self.assertEqual(added.selected_index, len(chosen.chain))
        with self.assertRaises(grpc.RpcError) as stale:
            client.trace_history(version=root.version, action="undo")
        self.assertEqual(stale.exception.code(), grpc.StatusCode.ABORTED)
        undone = client.trace_history(version=added.version, action="undo")
        self.assertNotEqual(undone.version, root.version)
        self.assertEqual(client.trace_get(tree_id=tree_id).nodes, before.nodes)
        redone = client.trace_history(version=undone.version, action="redo")
        self.assertNotEqual(redone.version, added.version)
        restored = client.trace_get(
            tree_id=tree_id, expected_revision=redone.version.revision
        )
        self.assertEqual(restored.nodes, tree.nodes)

        output = work / "trace.swc"
        export_trace_swc(restored, output)
        lines = output.read_text(encoding="ascii").splitlines()
        parents = [int(line.split()[-1]) for line in lines if not line.startswith("#")]
        self.assertEqual(parents, [-1, *range(1, restored.state.node_count)])
