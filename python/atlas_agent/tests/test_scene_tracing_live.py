"""Set ATLAS_TEST_LIVE_TRACING=1 only with a disposable, empty local Atlas."""

import math
import os
import random
import struct
import unittest
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from tempfile import TemporaryDirectory

import grpc
from atlas_agent.scene_rpc import SceneClient, export_trace_swc
from atlas_agent.trace_soma import soma_candidates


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


def write_tubes(path):
    # Two fibers overlap in projection but lie well apart in Z.
    width, height, depth = 64, 128, 64
    voxels = bytearray(width * height * depth)
    for z in range(depth):
        dz = min(abs(z - 16), abs(z - 48))
        row = bytes(
            round(240 * math.exp(-((x - 32) ** 2 + dz**2) / 12)) for x in range(width)
        )
        start = (z * height + 16) * width
        voxels[start : start + 96 * width] = row * 96
    header = b"raw_image_stack_by_hpengL" + struct.pack(
        "<H4I", 1, width, height, depth, 1
    )
    path.write_bytes(header + voxels)


def write_fork(path):
    # A continuous horizontal cable with a perpendicular stem to the soma.
    width, height, depth = 241, 241, 45
    voxels = bytearray(width * height * depth)
    for z in range(depth):
        dz = (z - 14) ** 2
        for y in range(height):
            start = (z * height + y) * width
            # A brighter, unrelated fiber crosses the left arm in XY only.
            other = (z - 33) ** 2 + max(0, abs(y - 140) - 70) ** 2
            for x in range(width):
                arm = (y - 140) ** 2 + max(0, abs(x - 120) - 100) ** 2
                stem = (x - 120) ** 2 + max(0, abs(y - 80) - 60) ** 2
                soma = (x - 120) ** 2 + (y - 20) ** 2
                r2 = min((min(arm, stem) + dz) / 9, (soma + dz) / 36)
                distractor = 255 * 2 ** (-(other + (x - 68) ** 2) / 16)
                voxels[start + x] = round(max(215 * 2 ** (-r2), distractor))
    header = b"raw_image_stack_by_hpengL" + struct.pack(
        "<H4I", 1, width, height, depth, 1
    )
    path.write_bytes(header + voxels)


def undirected_edges(tree):
    def point(node):
        p = node.point.position
        return p.x, p.y, p.z, node.point.radius, node.point.type

    return Counter(
        frozenset((point(node), point(tree.nodes[node.parent_index])))
        for node in tree.nodes
        if node.HasField("parent_index")
    )


@unittest.skipUnless(
    os.getenv("ATLAS_TEST_LIVE_TRACING") == "1", "needs disposable Atlas"
)
class LiveTracingTest(unittest.TestCase):
    def test_discover_and_apply_live_slice_controls(self):
        client, image, _, work = self.load_fixture(write_tubes)
        params = client.list_params(id=image, refresh=True).params
        settings = {
            "Z Slice Position Int": 16,
            "Show Z Slice Bool": True,
            "Oblique Slice Normal Vec3": [1.0, 0.0, 1.0],
            "Sampling Rate Float": 4.0,
        }
        self.assertTrue(settings.keys() <= {p.json_key for p in params})

        def read():
            return client.get_param_values(id=image, json_keys=list(settings))

        def apply(values):
            edits = [
                {"id": image, "json_key": key, "value": value}
                for key, value in values.items()
            ]
            check = client.validate_apply(edits)
            self.assertTrue(check["ok"], check)
            self.assertTrue(client.apply_params(edits))

        before = read()
        try:
            apply(settings)
            self.assertEqual(read(), settings)
            capture = client.screenshot_3d(
                width=401, height=301, path=work / "slice.png"
            )
            self.assertTrue(capture["ok"], capture)
        finally:
            apply(before)
        self.assertEqual(read(), before)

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

    def load_fixture(self, write):
        client = SceneClient(address="127.0.0.1:50051", launch_if_missing=False)
        self.addCleanup(client._tmpdir.cleanup)
        self.addCleanup(client._channel.close)
        self.assertFalse(
            client.list_objects().objects, "Refusing to modify an occupied Atlas"
        )

        work = Path(self.enterContext(TemporaryDirectory()))
        path = work / "fibers.v3draw"
        write(path)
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
        return client, image, owned, work

    def test_voxel_stream(self):
        # A channel larger than the default gRPC message limit, with chunks
        # crossing row boundaries. Each axis and both bytes matter.
        w, h, d = 257, 259, 33
        data = random.Random(123).randbytes(2 * w * h * d)

        def write(path):
            header = b"raw_image_stack_by_hpengL" + struct.pack("<H4I", 2, w, h, d, 2)
            path.write_bytes(header + bytes(len(data)) + data)

        client, image, _, _ = self.load_fixture(write)
        block = client.trace_voxels(
            image_id=image, channel=1, origin=(0, 0, 0), size=(w, h, d)
        )
        self.assertEqual(block.volume_size, (w, h, d))
        self.assertEqual(block.dtype, "<u2")
        self.assertEqual(block.data, data)
        end = {"image_id": image, "origin": (w - 3, h - 2, d - 1), "size": (3, 2, 1)}
        self.assertEqual(client.trace_voxels(**end).data, bytes(12))
        self.assertEqual(
            client.trace_voxels(**end, channel=1).data,
            data[-2 * w - 6 : -2 * w] + data[-6:],
        )
        for override, status in (
            ({"size": (4, 2, 1)}, grpc.StatusCode.OUT_OF_RANGE),
            ({"size": (0, 2, 1)}, grpc.StatusCode.INVALID_ARGUMENT),
            ({"origin": (-1, 0, 0)}, grpc.StatusCode.INVALID_ARGUMENT),
            ({"origin": (0, 0.5, 0)}, grpc.StatusCode.INVALID_ARGUMENT),
            ({"channel": 2}, grpc.StatusCode.INVALID_ARGUMENT),
            ({"time": 1}, grpc.StatusCode.INVALID_ARGUMENT),
        ):
            with self.subTest(override=override):
                with self.assertRaises(grpc.RpcError) as failure:
                    client.trace_voxels(**(end | override))
                self.assertEqual(failure.exception.code(), status)

    def test_oblique_seed_preserves_depth_on_both_sides(self):
        def write_oblique(path):
            # A straight bright shaft at z = 24 + (y - 80) / 10, with Z spacing 5.
            width, height, depth = 80, 160, 48
            voxels = bytearray(width * height * depth)
            for z in range(depth):
                for y in range(16, 144):
                    dz = 5 * (z - 24) - (y - 80) / 2
                    start = (z * height + y) * width
                    voxels[start : start + width] = bytes(
                        round(225 * 2 ** (-((x - 40) ** 2 + dz**2 / 1.25) / 16))
                        for x in range(width)
                    )
            header = b"raw_image_stack_by_hpengL" + struct.pack(
                "<H4I", 1, width, height, depth, 1
            )
            path.write_bytes(header + voxels)

        client, image, _, _ = self.load_fixture(write_oblique)
        trial = client.trace_seed_preview(
            image_id=image,
            seed=(40, 80, 24),
            seed_radius=4,
            z_to_xy_ratio=5,
            evaluate_only=True,
            dense_output=True,
        )
        # Ignore the abrupt end caps. The centerline must follow the shaft
        # in both growth directions, including the one with decreasing Z.
        shaft = [n.position for n in trial.chain if 35 <= n.position.y <= 125]
        self.assertTrue(any(p.y <= 45 for p in shaft))
        self.assertTrue(any(p.y >= 115 for p in shaft))
        for p in shaft:
            self.assertAlmostEqual(p.z, 24 + (p.y - 80) / 10, delta=0.3)

    def test_seed_preserves_native_tips_at_image_faces(self):
        def write_tube(path):
            # The tube crosses both Y faces. The fitted SWC can extend past them.
            header = b"raw_image_stack_by_hpengL" + struct.pack(
                "<H4I", 1, 48, 81, 48, 1
            )
            voxels = bytes(
                round(
                    240
                    * math.exp(-((x - 24 - (y - 40) * 0.35) ** 2 + (z - 24) ** 2) / 49)
                )
                for z in range(48)
                for y in range(81)
                for x in range(48)
            )
            path.write_bytes(header + voxels)

        client, image, owned, _ = self.load_fixture(write_tube)
        args = {
            "image_id": image,
            "seed": (24, 40, 24),
            "z_to_xy_ratio": 1,
            "fit_scale": 2,
            "seed_relative": True,
            "dense_output": True,
        }
        trial = client.trace_seed_preview(**args, evaluate_only=True)
        self.assertFalse(trial.rejection, trial.rejection)
        self.assertEqual(len(trial.chain), trial.seed_fit.native_nodes)
        tips = [i for i, p in enumerate(trial.chain) if not -0.5 < p.position.y < 80.5]
        self.assertTrue(tips, "The fixture must exercise an exterior tip")
        tip = tips[0]
        preview = client.trace_seed_preview(**args)
        self.assertEqual(preview.chain, trial.chain)

        # Both requests project exactly the same voxels, including at the two faces.
        def overlay(span):
            return client.trace_inspect(
                image_id=image,
                center=args["seed"],
                radius=(24, span, 24),
                slab_radius=(0, span, 0),
                proposal=preview,
            ).xz_png

        self.assertEqual(overlay(40), overlay(50))
        state = client.trace_commit(proposal=preview)
        owned.append(state.version.tree_id)
        tree = client.trace_get(tree_id=state.version.tree_id)
        self.assertEqual([n.point for n in tree.nodes], list(trial.chain))

        recipient = client.trace_create(image_id=image, soma=(12, 10, 24), radius=3)
        owned.append(recipient.version.tree_id)
        copied = client.trace_copy_branch(
            version=recipient.version,
            donor_version=state.version,
            root_index=0,
            parent_index=0,
        )
        nodes = client.trace_get(tree_id=copied.version.tree_id).nodes
        self.assertEqual([n.point for n in nodes[1:]], list(trial.chain))

        # Plain extensions need only the existing SWC node. SMART reads its voxel.
        extension = {
            "version": state.version,
            "image_id": image,
            "parent_index": tip,
            "target": (24, 40, 23),
            "radius": 2,
            "evaluate_only": True,
        }
        self.assertTrue(client.trace_preview(**extension, method="plain").chain)
        with self.assertRaises(grpc.RpcError) as invalid:
            client.trace_preview(**extension, method="smart")
        self.assertEqual(invalid.exception.code(), grpc.StatusCode.INVALID_ARGUMENT)

        # Keep validating submitted coordinates, even when the old tip was outside.
        with self.assertRaises(grpc.RpcError) as invalid:
            client.trace_seed_preview(**(args | {"seed": (24, 81, 24)}))
        self.assertEqual(invalid.exception.code(), grpc.StatusCode.INVALID_ARGUMENT)
        for change in ({"position": (24, 81, 24)}, {"radius": 2**30}):
            with self.assertRaises(grpc.RpcError) as invalid:
                client.trace_update_nodes(
                    version=state.version, updates=[{"index": tip, **change}]
                )
            self.assertEqual(invalid.exception.code(), grpc.StatusCode.INVALID_ARGUMENT)
        client.trace_update_nodes(
            version=state.version, updates=[{"index": tip, "radius": 2}]
        )
        edited = client.trace_get(tree_id=state.version.tree_id).nodes[tip].point
        self.assertEqual(edited.position, trial.chain[tip].position)
        self.assertEqual(edited.radius, 2)

    def test_seed_candidates(self):
        client, image, owned, _ = self.load_fixture(write_tubes)
        source = {"image_id": image}
        first, second = (32, 64, 16), (32, 64, 48)
        stale = client.trace_seed_preview(**source, seed=first)
        candidates = client.trace_seed_previews(
            **source, seeds=[first, second], seed_radius=3, dense_output=True
        )
        self.assertEqual(len(candidates), 2)
        evaluations = client.trace_seed_previews(
            **source,
            seeds=[first, second],
            seed_radius=3,
            dense_output=True,
            evaluate_only=True,
        )
        for trial, candidate in zip(evaluations, candidates):
            self.assertEqual(trial.chain, candidate.chain)
            self.assertFalse(trial.proposal_id)
        local = client.trace_seed_previews(
            **source, seeds=[first, second], seed_radius=3, fit_only=True
        )
        self.assertEqual(len(local), len(candidates))
        for fit, branch in zip(local, candidates):
            self.assertFalse(fit.proposal_id or fit.rejection or fit.chain)
            self.assertFalse(
                fit.seed_fit.forward_status or fit.seed_fit.backward_status
            )
            self.assertEqual(fit.seed_fit.native_nodes, 0)
            self.assertEqual(fit.seed_fit.center, branch.seed_fit.center)
            self.assertEqual(fit.seed_fit.correlation, branch.seed_fit.correlation)
        self.assertEqual(len(client.list_objects().objects), 1)
        for candidate, xyz in zip(candidates, (first, second)):
            self.assertTrue(candidate.proposal_id, candidate.rejection)
            self.assertFalse(candidate.HasField("version"))
            self.assertFalse(candidate.HasField("parent_index"))
            fit = candidate.seed_fit
            self.assertEqual(fit.seed.z, xyz[2])
            self.assertAlmostEqual(fit.center.z, xyz[2], delta=1)
            self.assertGreater(abs(fit.axis.y), 0.9)
            self.assertGreater(fit.inner_signal, fit.outer_signal)
            self.assertTrue(fit.forward_status and fit.backward_status)
            self.assertGreater(fit.native_nodes, 10)
            self.assertEqual(fit.native_nodes, len(candidate.chain))
            y = [n.position.y for n in candidate.chain]
            self.assertGreater(max(y) - min(y), 80)
            self.assertTrue(
                all(abs(n.position.z - xyz[2]) < 2 for n in candidate.chain)
            )

        block = client.trace_voxels(**source, origin=first, size=(1, 1, 1))
        self.assertEqual((block.dtype, block.data), ("u1", bytes([240])))
        review = dict(**source, center=first, radius=(12, 50, 5), slab_radius=(2, 2, 2))
        self.assertNotEqual(
            client.trace_inspect(**review, proposal=candidates[0]).xy_png,
            client.trace_inspect(**review).xy_png,
        )
        with self.assertRaises(grpc.RpcError) as superseded:
            client.trace_commit(proposal=stale)
        self.assertEqual(superseded.exception.code(), grpc.StatusCode.ABORTED)
        state = client.trace_commit(proposal=candidates[0])
        tree_id = state.version.tree_id
        owned.append(tree_id)
        with self.assertRaises(grpc.RpcError) as sibling:
            client.trace_commit(proposal=candidates[1])
        self.assertEqual(sibling.exception.code(), grpc.StatusCode.ABORTED)
        before = client.trace_get(tree_id=tree_id)
        self.assertEqual([n.point for n in before.nodes], list(candidates[0].chain))
        masked, detached = client.trace_seed_previews(
            **source, seeds=[first, second], version=state.version
        )
        self.assertFalse(masked.proposal_id)
        self.assertTrue(masked.rejection)
        self.assertTrue(masked.seed_fit.forward_status)
        self.assertTrue(detached.proposal_id)
        self.assertFalse(detached.HasField("parent_index"))
        with self.assertRaises(grpc.RpcError) as separate:
            client.trace_commit(proposal=detached)
        self.assertEqual(separate.exception.code(), grpc.StatusCode.FAILED_PRECONDITION)
        self.assertEqual(client.trace_get(tree_id=tree_id), before)
        added = client.trace_commit(proposal=detached, allow_disconnected=True)
        self.assertEqual(added.node_count, state.node_count + len(detached.chain))
        client.trace_history(version=added.version, action="undo")
        self.assertEqual(client.trace_get(tree_id=tree_id).nodes, before.nodes)

    def test_seed_relative_evaluation_preserves_reviewed_geometry(self):
        client, image, owned, _ = self.load_fixture(write_tubes)
        args = {"image_id": image, "seed": (32.25, 64.5, 16.25), "seed_relative": True}
        preview = client.trace_seed_preview(**args, dense_output=True)
        self.assertTrue(preview.proposal_id, preview.rejection)
        trial = client.trace_seed_preview(**args, dense_output=True, evaluate_only=True)
        self.assertEqual(trial.chain, preview.chain)
        self.assertFalse(trial.proposal_id)
        self.assertGreater(len(trial.chain), 8)
        for scale in (1, 1.75):
            fit = client.trace_seed_preview(
                **args, fit_scale=scale, fit_only=True
            ).seed_fit
            self.assertTrue(fit.seed_relative)
            self.assertAlmostEqual(fit.center.x, 32, delta=1)
            self.assertAlmostEqual(fit.center.z, 16, delta=1)
            if scale == 1:
                self.assertEqual(fit.center, trial.seed_fit.center)
                self.assertEqual(fit.radius, trial.seed_fit.radius)
        state = client.trace_commit(proposal=preview)
        owned.append(state.version.tree_id)
        with self.assertRaises(grpc.RpcError) as failure:
            client._trace_rpc(
                "TraceEvaluateSeeds",
                10,
                source={"image_id": image},
                seeds=[{"x": 32, "y": 64, "z": 16}],
                seed_relative=True,
                version=state.version,
            )
        self.assertEqual(failure.exception.code(), grpc.StatusCode.INVALID_ARGUMENT)
        tree = client.trace_get(tree_id=state.version.tree_id)
        self.assertEqual([n.point for n in tree.nodes], list(preview.chain))

    def test_independent_seed_scale(self):
        client, image, owned, _ = self.load_fixture(write_tubes)
        source = {"image_id": image, "seed": (32, 64, 16), "seed_radius": 3}
        baseline = client.trace_seed_preview(**source, evaluate_only=True)
        self.assertEqual(baseline.seed_fit.fit_scale, 1)
        scaled = dict(**source, fit_scale=1.75)
        preview = client.trace_seed_preview(**scaled, dense_output=True)
        self.assertTrue(preview.proposal_id, preview.rejection)
        fit = client.trace_seed_preview(**scaled, fit_only=True).seed_fit
        self.assertEqual(fit.fit_scale, 1.75)
        self.assertEqual(fit.center, preview.seed_fit.center)
        self.assertEqual(fit.radius, preview.seed_fit.radius)
        self.assertAlmostEqual(fit.center.x, 32, delta=1)
        self.assertAlmostEqual(fit.center.y, 64, delta=1)
        self.assertAlmostEqual(fit.center.z, 16, delta=1)
        trial = client.trace_seed_preview(
            **scaled, dense_output=True, evaluate_only=True
        )
        self.assertEqual(preview.chain, trial.chain)
        self.assertFalse(trial.proposal_id)
        for scale, radius in [(0, 3), (float("nan"), 3), (3, 3), (2, 0.5)]:
            with self.assertRaises(grpc.RpcError) as failure:
                client.trace_seed_preview(
                    image_id=image,
                    seed=source["seed"],
                    fit_scale=scale,
                    seed_radius=radius,
                )
            self.assertEqual(failure.exception.code(), grpc.StatusCode.INVALID_ARGUMENT)
        state = client.trace_commit(proposal=preview)
        tree_id = state.version.tree_id
        owned.append(tree_id)
        with self.assertRaisesRegex(ValueError, "independent"):
            client.trace_seed_preview(**scaled, version=state.version)
        with self.assertRaises(grpc.RpcError) as failure:
            client._trace_rpc(
                "TraceEvaluateSeeds",
                10,
                source={"image_id": image},
                seeds=[{"x": 32, "y": 64, "z": 16}],
                fit_scale=2,
                version=state.version,
            )
        self.assertEqual(failure.exception.code(), grpc.StatusCode.INVALID_ARGUMENT)
        tree = client.trace_get(tree_id=tree_id)
        self.assertEqual([n.point for n in tree.nodes], list(preview.chain))

    def test_seed_attachment(self):
        client, image, owned, _ = self.load_fixture(write_tubes)
        source = {"image_id": image}
        root = client.trace_create(**source, soma=(32, 4, 16), radius=2)
        tree_id = root.version.tree_id
        owned.append(tree_id)
        stem = client.trace_preview(
            **source,
            version=root.version,
            parent_index=0,
            target=(32, 19, 16),
            method="plain",
            radius=2,
        )
        state = client.trace_commit(proposal=stem)
        before = client.trace_get(tree_id=tree_id)
        proposal = client.trace_seed_preview(
            **source, seed=(32, 64, 16), version=state.version
        )
        self.assertTrue(proposal.proposal_id, proposal.rejection)
        self.assertTrue(proposal.HasField("parent_index"))
        self.assertEqual(proposal.parent_index, 1)
        self.assertEqual(client.trace_get(tree_id=tree_id), before)
        added = client.trace_commit(proposal=proposal)
        actual = client.trace_get(tree_id=tree_id)
        self.assertEqual(actual.nodes[2].parent_index, proposal.parent_index)
        self.assertEqual([n.point for n in actual.nodes[2:]], list(proposal.chain))
        undone = client.trace_history(version=added.version, action="undo")
        self.assertEqual(client.trace_get(tree_id=tree_id).nodes, before.nodes)
        client.trace_history(version=undone.version, action="redo")
        self.assertEqual(client.trace_get(tree_id=tree_id).nodes, actual.nodes)

    def test_independent_trace_copies(self):
        client, image, owned, _ = self.load_fixture(write_tubes)
        source = {"image_id": image}
        root = client.trace_create(**source, soma=(32, 4, 16), radius=2)
        owned.append(root.version.tree_id)
        opts = dict(
            **source, parent_index=0, target=(32, 19, 16), method="plain", radius=2
        )
        stem = client.trace_preview(version=root.version, **opts)
        base = client.trace_commit(proposal=stem)
        original = client.trace_get(tree_id=base.version.tree_id)
        seed = (32, 64, 16)
        pending = client.trace_seed_preview(**source, seed=seed, version=base.version)
        self.assertTrue(pending.proposal_id, pending.rejection)
        copies = []
        for _ in range(2):
            state = client.trace_duplicate(version=base.version)
            owned.append(state.version.tree_id)
            copies.append(state)
            self.assertFalse(state.can_undo or state.can_redo)
            self.assertFalse(state.HasField("selected_index"))
            self.assertTrue(original.state.HasField("selected_index"))
            self.assertEqual(client.trace_get(tree_id=base.version.tree_id), original)
            self.assertEqual(
                client.trace_get(tree_id=state.version.tree_id).nodes, original.nodes
            )
        self.assertEqual(len(set(owned)), len(owned))
        visible = {obj.id: obj.visible for obj in client.list_objects().objects}
        self.assertTrue(all(not visible[s.version.tree_id] for s in copies))
        with self.assertRaises(grpc.RpcError) as stale:
            client.trace_duplicate(version=root.version)
        self.assertEqual(stale.exception.code(), grpc.StatusCode.ABORTED)

        def preview(state):
            return client.trace_seed_preview(
                **source, seed=seed, version=state.version, evaluate_only=state == base
            )

        with ThreadPoolExecutor(max_workers=3) as workers:
            trial, first, second = workers.map(preview, [base, *copies])
        self.assertFalse(trial.proposal_id)
        for proposal in (trial, first, second):
            self.assertEqual(proposal.chain, pending.chain)
            self.assertEqual(proposal.parent_index, pending.parent_index)
        self.assertNotEqual(first.proposal_id, second.proposal_id)
        with self.assertRaises(ValueError):
            client.trace_commit(proposal=trial)
        plain = client.trace_preview(
            version=base.version, evaluate_only=True, **{**opts, "target": (32, 20, 16)}
        )
        self.assertTrue(plain.chain)
        self.assertFalse(plain.proposal_id)
        added = client.trace_commit(proposal=first)
        self.assertEqual(client.trace_get(tree_id=base.version.tree_id), original)
        client.trace_history(version=added.version, action="undo")
        client.trace_commit(proposal=second)
        self.assertEqual(
            client.trace_get(tree_id=copies[0].version.tree_id).nodes, original.nodes
        )
        self.assertEqual(client.trace_get(tree_id=base.version.tree_id), original)
        client.trace_commit(proposal=pending)
        self.assertEqual(
            client.trace_get(tree_id=base.version.tree_id).nodes,
            client.trace_get(tree_id=copies[1].version.tree_id).nodes,
        )

        # A hidden duplicate may replace its entire SWC before display.
        worker = client.trace_get(tree_id=copies[1].version.tree_id)
        pruned = client.trace_delete(version=worker.state.version, indices=[1])
        worker_id = pruned.version.tree_id
        self.assertTrue(client.set_visibility([worker_id], True))
        self.assertEqual(
            client.trace_get(tree_id=worker_id).state.node_count, len(worker.nodes) - 1
        )
        self.assertTrue(client.set_visibility([worker_id], False))
        client.trace_history(version=pruned.version, action="undo")
        self.assertTrue(client.set_visibility([worker_id], True))
        self.assertEqual(client.trace_get(tree_id=worker_id).nodes, worker.nodes)

    def test_copy_reviewed_subtree(self):
        client, image, owned, _ = self.load_fixture(write_tubes)
        target = client.trace_create(image_id=image, soma=(32, 4, 16), radius=5)
        owned.append(target.version.tree_id)
        worker = client.trace_duplicate(version=target.version)
        owned.append(worker.version.tree_id)
        for parent, xyz in [
            (0, (32, 20, 16)),
            (1, (32, 40, 16)),
            (1, (31, 40, 17)),
            (0, (32, 10, 15)),
        ]:
            p = client.trace_preview(
                version=worker.version,
                image_id=image,
                parent_index=parent,
                target=xyz,
                method="plain",
                radius=2,
            )
            worker = client.trace_commit(proposal=p)
        donor = client.trace_get(tree_id=worker.version.tree_id)
        original = client.trace_get(tree_id=target.version.tree_id)
        options = {"parent_index": 0, "root_index": 1}
        with self.assertRaises(grpc.RpcError):
            client.trace_copy_branch(
                version=worker.version, donor_version=worker.version, **options
            )
        added = client.trace_copy_branch(
            version=target.version, donor_version=worker.version, **options
        )
        self.assertEqual(client.trace_get(tree_id=worker.version.tree_id), donor)
        result = client.trace_get(tree_id=added.version.tree_id)
        self.assertEqual(result.state.node_count, 4)
        self.assertEqual(result.nodes, donor.nodes[:4])
        self.assertFalse(added.HasField("selected_index"))
        reverted = client.trace_history(version=added.version, action="undo")
        self.assertEqual(
            client.trace_get(tree_id=added.version.tree_id).nodes, original.nodes
        )
        client.trace_history(version=worker.version, action="undo")
        with self.assertRaises(grpc.RpcError) as stale:
            client.trace_copy_branch(
                version=reverted.version, donor_version=worker.version, **options
            )
        self.assertEqual(stale.exception.code(), grpc.StatusCode.ABORTED)
        client.trace_history(version=reverted.version, action="redo")
        self.assertEqual(
            client.trace_get(tree_id=added.version.tree_id).nodes, result.nodes
        )

    def test_append_reviewed_fork(self):
        client, image, owned, _ = self.load_fixture(write_tubes)
        state = client.trace_create(image_id=image, soma=(32, 4, 16), radius=6)
        tree_id = state.version.tree_id
        owned.append(tree_id)
        before = client.trace_get(tree_id=tree_id)
        first = {"parent_index": 0, "position": (31, 8, 16), "radius": 3}
        child = {"batch_parent_index": 0, "position": (28, 12, 16), "radius": 2}
        # A late failure must leave the full tree, revision and undo history intact.
        for bad in (
            {"parent_index": 1},
            {"batch_parent_index": 1},
            {"batch_parent_index": 2},
            {"position": (64, 12, 16)},
            {"position": (32, float("nan"), 16)},
            {"radius": -1},
            {"radius": float("inf")},
            {"type": -1},
            {"type": 2**31},
        ):
            with self.subTest(bad=bad):
                with self.assertRaises(grpc.RpcError) as failure:
                    client.trace_append_nodes(
                        version=state.version,
                        nodes=[
                            first,
                            first | bad if "parent_index" in bad else child | bad,
                        ],
                    )
                self.assertIn(
                    failure.exception.code(),
                    (grpc.StatusCode.OUT_OF_RANGE, grpc.StatusCode.INVALID_ARGUMENT),
                )
                self.assertEqual(client.trace_get(tree_id=tree_id), before)

        # A raw caller must not be able to omit the parent or radius, or
        # supply both parent namespaces and let the server guess.
        for bad in (
            {"position": {}, "radius": 1},
            {"parent_index": 0, "position": {}},
            {"parent_index": 0, "radius": 1},
            {"parent_index": 0, "batch_parent_index": 0, "position": {}, "radius": 1},
        ):
            with self.assertRaises(grpc.RpcError) as failure:
                client._trace_rpc(
                    "TraceAppendNodes", 10, version=state.version, nodes=[bad]
                )
            self.assertEqual(failure.exception.code(), grpc.StatusCode.INVALID_ARGUMENT)
            self.assertEqual(client.trace_get(tree_id=tree_id), before)

        nodes = [
            first,
            child,
            first | {"position": (40, 8, 16), "radius": 0},
            child | {"position": (36, 12, 16), "type": 2},
            {"batch_parent_index": 1, "position": (24, 16, 16), "radius": 1},
        ]
        added = client.trace_append_nodes(version=state.version, nodes=nodes)
        result = client.trace_get(tree_id=tree_id)
        self.assertEqual(added.node_count, 6)
        self.assertEqual(added, result.state)
        self.assertEqual(
            {
                (
                    result.nodes[n.parent_index].point.position.x,
                    n.point.position.x,
                    n.point.radius,
                    n.point.type,
                )
                for n in result.nodes
                if n.HasField("parent_index")
            },
            {
                (32, 31, 3, 0),
                (31, 28, 2, 0),
                (32, 40, 0, 0),
                (31, 36, 2, 2),
                (28, 24, 1, 0),
            },
        )
        with self.assertRaises(grpc.RpcError) as stale:
            client.trace_append_nodes(version=state.version, nodes=nodes)
        self.assertEqual(stale.exception.code(), grpc.StatusCode.ABORTED)
        undone = client.trace_history(version=added.version, action="undo")
        self.assertEqual(client.trace_get(tree_id=tree_id).nodes, before.nodes)
        client.trace_history(version=undone.version, action="redo")
        self.assertEqual(client.trace_get(tree_id=tree_id).nodes, result.nodes)

    def test_batch_edits_and_soma(self):
        client, image, owned, _ = self.load_fixture(write_tubes)
        state = client.trace_create(image_id=image, soma=(32, 4, 16), radius=6)
        tree_id = state.version.tree_id
        owned.append(tree_id)
        for i, radius in enumerate((4, 1, 1, 1)):
            p = client.trace_preview(
                version=state.version,
                image_id=image,
                parent_index=i,
                target=(32, 12 + i * 8, 16),
                method="plain",
                radius=radius,
            )
            state = client.trace_commit(proposal=p)
        before = client.trace_get(tree_id=tree_id)
        region = soma_candidates(before, anchor_index=4)
        self.assertEqual(region.candidate_indices, (0, 1))
        self.assertEqual(region.exit_edges, ((1, 2),))
        version = before.state.version
        for bad in [
            {"index": 2, "radius": -1},
            {"index": 3, "radius": float("nan")},
            {"index": 1, "position": (64, 4, 16)},
            {"index": 7, "type": 1},
            {"index": 1, "type": -1},
        ]:
            with self.assertRaises(grpc.RpcError):
                client.trace_update_nodes(
                    version=version, updates=[{"index": 0, "type": 4}, bad]
                )
        with self.assertRaises(grpc.RpcError):
            client.trace_detach(version=version, indices=[2, 0])
        with self.assertRaises(grpc.RpcError):
            client.trace_delete(version=version, indices=[1, 5])
        self.assertEqual(client.trace_get(tree_id=tree_id), before)
        updates = [
            {"index": 0, "radius": 7.5, "type": 1},
            {"index": 1, "type": 1, "position": (32.25, 12, 16)},
            {"index": 3, "radius": 0, "type": 0},
        ]
        edited = client.trace_update_nodes(version=version, updates=updates)
        tree = client.trace_get(tree_id=tree_id)
        self.assertEqual(tree.nodes[0].point.radius, 7.5)
        self.assertEqual(tree.nodes[1].point.position.x, 32.25)
        self.assertEqual(tree.nodes[1].point.type, 1)
        self.assertEqual(tree.nodes[2], before.nodes[2])
        self.assertEqual(tree.nodes[3].point.radius, 0)
        self.assertEqual(tree.nodes[3].point.type, 0)
        self.assertEqual(
            client.trace_update_nodes(version=edited.version, updates=updates), edited
        )
        with self.assertRaises(grpc.RpcError) as stale:
            client.trace_detach(version=version, indices=[2])
        self.assertEqual(stale.exception.code(), grpc.StatusCode.ABORTED)
        cut = client.trace_detach(version=edited.version, indices=[2, 3])
        forest = client.trace_get(tree_id=tree_id)
        self.assertEqual(sum(not n.HasField("parent_index") for n in forest.nodes), 3)
        self.assertEqual(len(undirected_edges(tree) - undirected_edges(forest)), 2)
        restored = client.trace_history(version=cut.version, action="undo")
        self.assertEqual(client.trace_get(tree_id=tree_id).nodes, tree.nodes)
        state = client.trace_delete(version=restored.version, indices=[1, 2])
        pruned = client.trace_get(tree_id=tree_id)
        self.assertEqual(
            [n.point for n in pruned.nodes], [tree.nodes[i].point for i in (0, 3, 4)]
        )
        self.assertFalse(pruned.nodes[1].HasField("parent_index"))
        self.assertEqual(pruned.nodes[2].parent_index, 1)
        for action, expected in [
            ("undo", tree),
            ("undo", before),
            ("redo", tree),
            ("redo", pruned),
        ]:
            state = client.trace_history(version=state.version, action=action)
            self.assertEqual(client.trace_get(tree_id=tree_id).nodes, expected.nodes)

    def test_trace_both_arms_before_stem(self):
        client, image, owned, _ = self.load_fixture(write_fork)
        state = client.trace_create(image_id=image, soma=(120, 20, 14), radius=6)
        tree_id = state.version.tree_id
        owned.append(tree_id)
        arms = client.trace_seed_preview(
            image_id=image, version=state.version, seed=(56, 140, 14), dense_output=True
        )
        self.assertTrue(arms.proposal_id)
        self.assertFalse(arms.HasField("parent_index"))
        xs = [node.position.x for node in arms.chain]
        self.assertLess(min(xs), 30)
        self.assertGreater(max(xs), 210)
        state = client.trace_commit(proposal=arms, allow_disconnected=True)
        trunk = client.trace_seed_preview(
            image_id=image, version=state.version, seed=(120, 70, 14), dense_output=True
        )
        self.assertTrue(trunk.HasField("parent_index"))
        state = client.trace_commit(proposal=trunk)
        forest = client.trace_get(tree_id=tree_id)
        self.assertEqual(sum(not n.HasField("parent_index") for n in forest.nodes), 2)
        # The native connector can attach either end. Join the other end
        # explicitly, keeping the component containing the soma as parent.
        nodes = forest.nodes

        free_end = next(n.index for n in nodes if n.point == trunk.chain[-1])
        if trunk.parent_index == 0:
            parent = free_end
            child = min(
                (n.index for n in nodes if n.point in arms.chain),
                key=lambda i: math.hypot(
                    nodes[i].point.position.x - 120, nodes[i].point.position.y - 140
                ),
            )
        else:
            parent, child = 0, free_end
        connected = client.trace_connect(
            version=state.version, parent_index=parent, child_index=child
        )
        tree = client.trace_get(tree_id=tree_id)
        self.assertEqual(connected.node_count, state.node_count)
        self.assertEqual(sum(not n.HasField("parent_index") for n in tree.nodes), 1)
        self.assertEqual(tree.nodes[0].point, nodes[0].point)
        self.assertLess(max(abs(n.point.position.z - 14) for n in tree.nodes), 2)
        self.assertFalse(undirected_edges(forest) - undirected_edges(tree))
        self.assertEqual(len(undirected_edges(tree) - undirected_edges(forest)), 1)
        degree = Counter()
        for n in tree.nodes:
            if n.HasField("parent_index"):
                degree.update([n.index, n.parent_index])
        self.assertEqual(sum(v == 1 for v in degree.values()), 3)
        (fork,) = [i for i, v in degree.items() if v == 3]
        joint = tree.nodes[fork].point.position
        self.assertLess(math.dist((joint.x, joint.y, joint.z), (120, 140, 14)), 7)
        for target in (0, fork):
            with self.assertRaises(grpc.RpcError) as cycle:
                client.trace_connect(
                    version=connected.version, parent_index=0, child_index=target
                )
            self.assertEqual(
                cycle.exception.code(), grpc.StatusCode.FAILED_PRECONDITION
            )
        with self.assertRaises(grpc.RpcError) as stale:
            client.trace_reroot(version=state.version, node_index=child)
        self.assertEqual(stale.exception.code(), grpc.StatusCode.ABORTED)
        with self.assertRaises(grpc.RpcError) as invalid:
            client.trace_reroot(version=connected.version, node_index=len(tree.nodes))
        self.assertEqual(invalid.exception.code(), grpc.StatusCode.OUT_OF_RANGE)
        self.assertEqual(
            client.trace_reroot(version=connected.version, node_index=0), connected
        )
        moved = client.trace_reroot(version=connected.version, node_index=fork)
        rerooted = client.trace_get(tree_id=tree_id)
        self.assertEqual(rerooted.nodes[0].point, tree.nodes[fork].point)
        self.assertEqual(undirected_edges(tree), undirected_edges(rerooted))

        for action, expected in [
            ("undo", tree),
            ("undo", forest),
            ("redo", tree),
            ("redo", rerooted),
        ]:
            moved = client.trace_history(version=moved.version, action=action)
            self.assertEqual(client.trace_get(tree_id=tree_id).nodes, expected.nodes)

    def test_pinned_extension_keeps_reviewed_endpoint_and_history(self):
        client, image, owned, _ = self.load_fixture(write_crossing)
        a, b = (4.25, 16.125, 8.375), (34.875, 16.25, 7.75)
        for start, end in [(a, b), (b, a)]:
            root = client.trace_create(image_id=image, soma=start, radius=1)
            tree_id = root.version.tree_id
            owned.append(tree_id)
            before = client.trace_get(tree_id=tree_id)
            args = {
                "version": root.version,
                "image_id": image,
                "parent_index": 0,
                "target": end,
                "radius": 1,
                "method": "smart_pinned",
                "z_to_xy_ratio": 5,
            }
            proposal = client.trace_preview(**args)
            trial = client.trace_preview(**args, evaluate_only=True)
            self.assertFalse(trial.proposal_id)
            self.assertEqual(trial.chain, proposal.chain)
            self.assertGreater(len(trial.chain), 1)
            prev = start
            for p in trial.chain:
                pos = (p.position.x, p.position.y, p.position.z)
                self.assertNotEqual(prev, pos)
                self.assertAlmostEqual(pos[2], 8, delta=1)
                self.assertGreater(p.radius, 0)
                prev = pos
            self.assertEqual(prev, end)
            # A failed fit must neither fabricate a link nor displace the pending proposal.
            for change, status in [
                ({"target": start}, grpc.StatusCode.INVALID_ARGUMENT),
                (
                    {"target": (round(start[0]), 16, 8)},
                    grpc.StatusCode.FAILED_PRECONDITION,
                ),
                ({"target": (-0.5, 16, 8)}, grpc.StatusCode.INVALID_ARGUMENT),
                ({"target": (39.5, 16, 8)}, grpc.StatusCode.INVALID_ARGUMENT),
                ({"z_to_xy_ratio": 0}, grpc.StatusCode.INVALID_ARGUMENT),
            ]:
                with self.assertRaises(grpc.RpcError) as error:
                    client.trace_preview(**(args | change))
                self.assertEqual(error.exception.code(), status)
            self.assertEqual(client.trace_get(tree_id=tree_id), before)
            added = client.trace_commit(proposal=proposal)
            after = client.trace_get(tree_id=tree_id)
            self.assertEqual([n.point for n in after.nodes[1:]], list(proposal.chain))
            undone = client.trace_history(version=added.version, action="undo")
            self.assertEqual(client.trace_get(tree_id=tree_id).nodes, before.nodes)
            client.trace_history(version=undone.version, action="redo")
            self.assertEqual(client.trace_get(tree_id=tree_id).nodes, after.nodes)

    def test_pinned_landmarks_match_sequential_fits_in_one_edit(self):
        client, image, owned, _ = self.load_fixture(write_fork)
        root = client.trace_create(image_id=image, soma=(120, 20, 14), radius=6)
        tree_id = root.version.tree_id
        owned.append(tree_id)
        stem = client.trace_preview(
            version=root.version,
            image_id=image,
            parent_index=0,
            target=(120, 60, 14),
            radius=3,
            method="plain",
        )
        base = client.trace_commit(proposal=stem)
        before = client.trace_get(tree_id=tree_id)
        self.assertEqual(base.selected_index, 1)

        # Turn at the fork and stay on the dim cable under the bright Z33 fiber.
        junction = (120, 140, 14)
        crossing = (68.25, 140.125, 14.375)
        tip = (20, 140, 14)
        options = {"image_id": image, "method": "smart_pinned", "radius": 3}
        control = client.trace_duplicate(version=base.version)
        owned.append(control.version.tree_id)
        parent = base.selected_index
        expected = []
        for point in (junction, crossing, tip):
            leg = client.trace_preview(
                **options, version=control.version, parent_index=parent, target=point
            )
            end = leg.chain[-1].position
            self.assertEqual((end.x, end.y, end.z), point)
            expected.extend(leg.chain)
            control = client.trace_commit(proposal=leg)
            parent = control.selected_index

        args = {
            **options,
            "version": base.version,
            "parent_index": base.selected_index,
            "via": [junction, crossing],
            "target": tip,
        }
        pending = client.trace_preview(**args)
        evaluated = client.trace_preview(**args, evaluate_only=True)
        self.assertFalse(evaluated.proposal_id)
        for path in (pending, evaluated):
            self.assertEqual(path.parent_index, base.selected_index)
            self.assertEqual(list(path.chain), expected)
            self.assertTrue(
                all(p.radius > 0 and abs(p.position.z - 14) < 2 for p in path.chain)
            )

        # The final leg has distinct coordinates in the same voxel. Its failure
        # must not publish the earlier legs or replace the pending whole path.
        with self.assertRaises(grpc.RpcError) as failure:
            client.trace_preview(**(args | {"target": (68, 140, 14)}))
        self.assertEqual(failure.exception.code(), grpc.StatusCode.FAILED_PRECONDITION)
        self.assertEqual(client.trace_get(tree_id=tree_id), before)
        added = client.trace_commit(proposal=pending)
        actual = client.trace_get(tree_id=tree_id)
        self.assertEqual(
            actual.nodes, client.trace_get(tree_id=control.version.tree_id).nodes
        )
        self.assertEqual([n.point for n in actual.nodes[base.node_count :]], expected)
        undone = client.trace_history(version=added.version, action="undo")
        self.assertEqual(client.trace_get(tree_id=tree_id).nodes, before.nodes)
        client.trace_history(version=undone.version, action="redo")
        self.assertEqual(client.trace_get(tree_id=tree_id).nodes, actual.nodes)

    def test_follow_dim_fiber(self):
        client, image, owned, work = self.load_fixture(write_crossing)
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
