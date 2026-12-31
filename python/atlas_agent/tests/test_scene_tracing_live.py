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
    width, height, depth = 40, 32, 32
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
        self.assertEqual(client.trace_get(tree_id=tree_id), before)
        with self.assertRaises(grpc.RpcError) as superseded:
            client.trace_commit(proposal=rejected)
        self.assertEqual(superseded.exception.code(), grpc.StatusCode.ABORTED)

        added = client.trace_commit(proposal=chosen)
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
