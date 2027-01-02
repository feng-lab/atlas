"""Set ATLAS_TEST_LIVE_TRACING=1 only with a disposable, empty local Atlas."""

import base64
import json
import os
import random
import struct
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

import grpc
from atlas_agent.scene_rpc import SceneClient, export_trace_swc
from atlas_agent.trace_cli import _parser, _run
from atlas_agent.trace_review import (
    TraceAlternative,
    TraceReviewSite,
    export_trace_review,
)
from atlas_agent.trace_views import export_trace_views
from atlas_agent.tracing import TracingSession

if __package__:
    from .test_scene_tracing_live import undirected_edges, write_tubes
else:
    from test_scene_tracing_live import undirected_edges, write_tubes


@unittest.skipUnless(
    os.getenv("ATLAS_TEST_LIVE_TRACING") == "1", "needs disposable Atlas"
)
class LiveTracingSessionTest(unittest.TestCase):
    def start_session(self, *, write=write_tubes, soma=(32, 4, 16)):
        client = SceneClient(address="127.0.0.1:50051", launch_if_missing=False)
        self.addCleanup(client._tmpdir.cleanup)
        self.addCleanup(client._channel.close)
        self.assertFalse(
            client.list_objects().objects, "Refusing to modify an occupied Atlas"
        )
        work = Path(self.enterContext(TemporaryDirectory()))
        image, project = work / "fibers.v3draw", work / "project"
        write(image)
        main = TracingSession.create(
            project, client=client, image=image, soma=soma, radius=2
        )
        owned = [main.source["image_id"], main.version.tree_id]
        self.addCleanup(
            lambda: self.assertTrue(client.remove_objects(owned, allow_unsaved=True))
        )
        return client, work, project, main, owned

    def test_fork_accept_and_resume(self):
        client, work, project, main, owned = self.start_session()
        stem = client.trace_preview(
            **main.source,
            version=main.version,
            parent_index=0,
            target=(32, 19, 16),
            method="plain",
            radius=2,
        )
        state = client.trace_commit(proposal=stem)
        main.checkpoint(state, note="stem")
        base = client.trace_get(tree_id=state.version.tree_id)
        self.assertEqual(main.tree(), base)
        stem_id = main.snapshot_id

        worker = main.fork("worker")
        owned.append(worker.version.tree_id)
        self.assertNotEqual(worker.version.tree_id, main.version.tree_id)
        before = worker.tree()
        self.assertEqual(before.nodes, base.nodes)
        seed = (32, 64, 16)
        (trial,) = worker.trace_seeds([seed])
        self.assertTrue(trial["result"]["chain"])
        self.assertEqual(worker.tree(), before)
        worker.accept(trial["id"], reason="Continues the tube at Z 16")
        accepted = client.trace_get(tree_id=worker.version.tree_id)
        self.assertEqual(worker.tree(), accepted)
        self.assertEqual(accepted.nodes[:2], base.nodes[:])
        self.assertEqual(accepted.nodes[2].parent_index, 1)
        self.assertEqual(len(accepted.nodes), 2 + len(trial["result"]["chain"]))
        native = client.trace_seed_preview(
            **main.source, version=main.version, seed=seed, evaluate_only=True
        )
        self.assertEqual(
            [node.point for node in accepted.nodes[2:]], list(native.chain)
        )
        self.assertNotEqual(worker.snapshot_id, stem_id)
        self.assertEqual(main.snapshot_id, stem_id)
        self.assertEqual(main.tree(), base)
        repair = worker.fork("repair", from_snapshot=stem_id)
        owned.append(repair.version.tree_id)
        self.assertEqual(repair.snapshot_id, stem_id)
        self.assertEqual(repair.tree().nodes, base.nodes)
        self.assertEqual(worker.tree(), accepted)
        (original,) = worker.trace_seeds([seed], independent=True, dense_output=True)
        repeated, same = repair.repeat_seed(original["id"], from_branch="worker")
        self.assertTrue(same)
        self.assertEqual(repeated["snapshot_id"], stem_id)
        self.assertEqual(repeated["branch"], "repair")
        self.assertEqual(repair.tree().nodes, base.nodes)

        # A live edit made outside the session must not leak into the checkpoint.
        client.trace_update_nodes(
            version=worker.version, updates=[{"index": 0, "radius": 3}]
        )
        with self.assertRaises(grpc.RpcError) as stale:
            worker.tree()
        self.assertEqual(stale.exception.code(), grpc.StatusCode.ABORTED)

        resumed = TracingSession.open(project, branch="worker")
        self.assertEqual(resumed.snapshot_id, worker.snapshot_id)
        self.assertEqual(resumed.trial(trial["id"]), trial)
        expected, output = work / "expected.swc", work / "resumed.swc"
        export_trace_swc(accepted, expected)
        resumed.export(output)
        self.assertEqual(output.read_bytes(), expected.read_bytes())

        resumed.connect(client)
        owned.append(resumed.version.tree_id)
        self.assertEqual(resumed.source, main.source)
        self.assertNotEqual(resumed.version.tree_id, worker.version.tree_id)
        visible = {obj.id: obj.visible for obj in client.list_objects().objects}
        self.assertFalse(visible[resumed.version.tree_id])
        restored = client.trace_get(tree_id=resumed.version.tree_id)
        self.assertEqual(resumed.tree(), restored)
        self.assertEqual(restored.nodes, accepted.nodes)
        self.assertEqual(main.tree(), base)

    def test_independent_review_accept_and_import(self):
        client, work, _, main, owned = self.start_session()
        original = main.tree()
        (trial,) = main.trace_seeds(
            [(32, 64, 16)], independent=True, seed_relative=True, dense_output=True
        )
        chain = trial["result"]["chain"]
        self.assertGreater(len(chain), 1)
        evidence = {"chain_nodes": len(chain)}
        main.review(
            trial["id"], decision="deferred", reason="Check depth", evidence=evidence
        )
        candidate = main.accept(
            trial["id"], reason="Follows the fiber at Z 16", as_branch="candidate"
        )
        self.assertIsInstance(candidate, TracingSession)
        owned.append(candidate.version.tree_id)
        self.assertEqual(main.tree(), original)
        deferred, accepted = main.decisions()
        self.assertEqual(deferred["decision"], "deferred")
        self.assertEqual(deferred["evidence"], evidence)
        self.assertEqual(accepted["decision"], "accepted")

        path = work / "candidate.swc"
        candidate.export(path)
        imported = main.import_swc(path, name="imported")
        owned.append(imported.version.tree_id)
        expected, restored = candidate.tree(), imported.tree()
        self.assertEqual(len(expected.nodes), len(chain))
        self.assertEqual(len(restored.nodes), len(expected.nodes))
        self.assertEqual(undirected_edges(restored), undirected_edges(expected))
        self.assertEqual(client.trace_get(tree_id=main.version.tree_id), original)

    def test_export_saved_layers_without_materializing_a_tree(self):
        client, work, project, main, _ = self.start_session()
        trial = main.trace_to(
            parent_index=0, target=(32, 19, 16), radius=2, method="plain"
        )
        before = main.tree()
        ids = {obj.id for obj in client.list_objects().objects}
        saved = TracingSession.open(project)
        region = {
            "center": (31, 12, 16),
            "radius": (7, 10, 3),
            "slab_radius": (0, 0, 0),
            "window": (0, 255),
        }
        raw = saved.inspect_source(client, **region)
        host, marked = work / "host", work / "trial"
        export_trace_views(host, saved, client, **region)
        export_trace_views(marked, saved, client, trial_id=trial["id"], **region)
        for plane in ("xy", "xz", "yz"):
            for root in (host, marked):
                self.assertEqual(
                    (root / f"{plane}.png").read_bytes(), getattr(raw, f"{plane}_png")
                )
            # The bridge crosses the Y=12 slab but misses the X=31 slab.
            overlay = f"{plane}-overlay.png"
            self.assertEqual(
                (host / overlay).read_bytes() == (marked / overlay).read_bytes(),
                plane == "yz",
            )
        self.assertEqual({obj.id for obj in client.list_objects().objects}, ids)
        self.assertEqual(main.tree(), before)

    def test_review_compares_native_captures_and_full_swcs(self):
        client, work, _, main, _ = self.start_session()
        before = main.tree()
        proposal = client.trace_preview(
            **main.source,
            version=main.version,
            parent_index=0,
            target=(32, 19, 16),
            method="plain",
            radius=2,
        )
        state = client.trace_commit(proposal=proposal)
        after = client.trace_get(tree_id=state.version.tree_id)
        site = TraceReviewSite(
            "Stem",
            "Continuous shaft",
            (10, 18, 6),
            (32, 12, 16),
            (TraceAlternative("Earlier", "Stop at soma", before),),
        )
        root = work / "choices"
        export_trace_review(
            root,
            client=client,
            **main.source,
            source="Tubes",
            recommended=after,
            sites=[site],
        )
        page = (root / "index.html").read_text()
        self.assertEqual(page.count("data:image/png;base64,"), 9)
        raw = client.trace_inspect(
            **main.source,
            center=site.focus,
            radius=site.radius,
            slab_radius=site.radius,
        )
        self.assertIn(base64.b64encode(raw.xy_png).decode(), page)
        self.assertEqual(client.trace_get(tree_id=state.version.tree_id), after)

    @unittest.skipUnless(
        os.getenv("ATLAS_TEST_BINARY"), "needs an offscreen Atlas executable"
    )
    def test_3d_report_reuses_registered_views_without_moving_live_camera(self):
        client, work, project, main, _ = self.start_session()
        trial = main.trace_to(
            parent_index=0, target=(32, 19, 16), radius=2, method="plain"
        )
        before = main.tree()
        camera = client.camera_get()
        objects = client.list_objects()
        options = [
            "--atlas",
            os.environ["ATLAS_TEST_BINARY"],
            "--direction",
            "0",
            "0",
            "1",
            "--direction",
            "1",
            "0",
            "1",
            "--size",
            "384",
            "256",
        ]

        def run(action, out, *other):
            return _run(
                _parser().parse_args([action, str(project), str(out), *options, *other])
            )

        out = work / "views"
        result = run("render", out)
        with_fit = work / "fit"
        run("render", with_fit, "--trial", str(trial["id"]))
        report = work / "report.html"
        run("report", report)
        self.assertEqual(result, json.loads((out / "render.json").read_text()))
        for view in result["views"]:
            for layer in ("source", "overlay"):
                frame = (out / view[layer]).read_bytes()
                self.assertIn(base64.b64encode(frame).decode(), report.read_text())
                self.assertEqual(
                    frame == (with_fit / view[layer]).read_bytes(), layer == "source"
                )
        self.assertEqual(client.camera_get(), camera)
        self.assertEqual(client.list_objects(), objects)
        self.assertEqual(main.tree(), before)

    def test_export_plane_larger_than_grpc_message_limit(self):
        # A random slice stays larger than 4 MiB even after PNG compression.
        width, height = 2112, 2048

        def write_noise(path):
            header = b"raw_image_stack_by_hpengL" + struct.pack(
                "<H4I", 1, width, height, 2, 1
            )
            path.write_bytes(header + random.Random(123).randbytes(width * height * 2))

        client, work, _, main, _ = self.start_session(
            write=write_noise, soma=(width // 2, height // 2, 1)
        )
        out = work / "large"
        report = export_trace_views(
            out, main, client, slab_radius=(0, 0, 0), window=(0, 255)
        )
        self.assertEqual(report["size"], [width, height, 2])
        self.assertGreater((out / "xy.png").stat().st_size, 4 * 1024 * 1024)
        self.assertTrue((out / "yz-overlay.png").is_file())

    def test_invalid_layer_geometry_leaves_source_unchanged(self):
        client, _, _, main, _ = self.start_session()
        before = main.tree()
        for fields in (
            {"nodes": [((32, 4, 16), 0)]},
            {"trial": [(32, 4, float("nan"))]},
        ):
            with self.subTest(fields=fields), self.assertRaises(grpc.RpcError) as error:
                client.trace_inspect_layers(
                    **main.source,
                    center=(32, 4, 16),
                    radius=(1, 1, 1),
                    save_layer=lambda name, _: self.fail(f"Unexpected {name}"),
                    **fields,
                )
            self.assertEqual(error.exception.code(), grpc.StatusCode.INVALID_ARGUMENT)
        self.assertEqual(main.tree(), before)

    def test_landmarks_replay_as_one_reviewed_edit(self):
        import numpy as np

        client, _, project, main, owned = self.start_session(soma=(32, 18, 16))
        via = np.array([[32, 39, 16], [32, 64, 16]], dtype=float)
        original = main.snapshot()
        trial = main.trace_to(
            parent_index=0,
            via=via,
            target=(32, 90, 16),
            radius=2,
            method="smart_pinned",
        )
        trial_id = trial["id"]
        stale = TracingSession.open(project).connect(client)
        owned.append(stale.version.tree_id)
        self.assertEqual(stale.snapshot(), original)
        self.assertEqual(stale.trial(trial_id)["params"]["via"], via.tolist())
        path = stale.trial_path(trial_id)
        self.assertEqual([p[1] for p in path if p[1] in (39, 64)], [39, 64])
        main.accept(trial_id, reason="Checked each pin on the same shaft")
        self.assertEqual(TracingSession.open(project).snapshot().xyzr, tuple(path))
        self.assertEqual(len(main.history()), 2)
        with self.assertRaises(RuntimeError):
            stale.accept(trial_id, reason="Stale route")
        self.assertEqual(len(stale.tree().nodes), 1)

    def test_guided_trials_and_competing_writers(self):
        client, _, project, main, owned = self.start_session()
        competing = TracingSession.open(project).connect(client)
        owned.append(competing.version.tree_id)
        proposal = main.trace_to(
            parent_index=0, target=(32, 19, 16), radius=2, method="plain"
        )
        path = main.trial_path(proposal["id"])
        self.assertEqual(path, [(32, 4, 16, 2), (32, 19, 16, 2)])
        other = competing.trace_to(
            parent_index=0, target=(32, 21, 16), radius=2, method="plain"
        )
        self.assertEqual(len(main.tree().nodes), 1)
        main.accept(proposal["id"], reason="Confirmed the first segment")
        self.assertEqual(main.snapshot().xyzr, tuple(path))
        with self.assertRaises(RuntimeError):
            competing.accept(other["id"], reason="Competing placement")
        self.assertEqual(len(competing.tree().nodes), 1)
        self.assertEqual(TracingSession.open(project).snapshot(), main.snapshot())
        self.assertEqual(len(main.decisions()), 1)

    def test_relocated_image_verified_without_changing_project_path(self):
        client, work, project, main, owned = self.start_session()
        original = Path(main.config["image"])
        moved = work / "other.v3draw"
        moved.write_bytes(b"unrelated")
        session = TracingSession.open(project)
        with self.assertRaises(ValueError):
            session.connect(client, image=moved)
        moved.write_bytes(original.read_bytes())
        session.connect(client, image=moved)
        owned.extend([session.source["image_id"], session.version.tree_id])
        self.assertNotEqual(session.source["image_id"], main.source["image_id"])
        self.assertEqual(session.tree().nodes, main.tree().nodes)
        self.assertEqual(Path(session.config["image"]), moved.resolve())
        self.assertEqual(TracingSession.open(project).config, main.config)

    def test_reviewed_trials_from_temporary_host(self):
        client, _, project, main, _ = self.start_session()
        before = {obj.id for obj in client.list_objects().objects}
        with TracingSession.open(project)._preview_session(client) as preview:
            guided = preview.trace_to(
                parent_index=0, target=(32, 19, 16), radius=2, method="plain"
            )
        self.assertEqual({obj.id for obj in client.list_objects().objects}, before)
        main.accept(guided["id"], reason="Approach the first tube")
        with TracingSession.open(project)._preview_session(client) as preview:
            fits = list(
                preview.explore_seeds(
                    [(32, 64, 16)],
                    independent=True,
                    fit_scales=(1, 1.5),
                    seed_relative=True,
                    dense_output=True,
                )
            )
        self.assertEqual({obj.id for obj in client.list_objects().objects}, before)
        path = main.trial_path(fits[0]["id"])
        self.assertGreater(len(path), 2)
        # Attach toward increasing Y, whatever order the fitter returned.
        start, end = sorted((0, len(path) - 1), key=lambda i: path[i][1])
        main.attach_trial(
            fits[0]["id"],
            parent_index=1,
            first=start,
            last=end,
            reason="Selected low-Z fiber",
        )
        resumed = TracingSession.open(project)
        self.assertEqual(
            resumed.snapshot().xyzr[2:], tuple(path if start == 0 else path[::-1])
        )
        self.assertEqual(resumed.snapshot().parents[2], 1)
        self.assertEqual(main.tree().state.node_count, len(path) + 2)
        self.assertEqual(resumed.decisions()[-1]["result_id"], resumed.snapshot_id)
