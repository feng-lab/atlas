"""Set ATLAS_TEST_LIVE_TRACING=1 only with a disposable, empty local Atlas."""

import os
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

import grpc
from atlas_agent.scene_rpc import SceneClient, export_trace_swc
from atlas_agent.tracing import TracingSession

if __package__:
    from .test_scene_tracing_live import undirected_edges, write_tubes
else:
    from test_scene_tracing_live import undirected_edges, write_tubes


@unittest.skipUnless(
    os.getenv("ATLAS_TEST_LIVE_TRACING") == "1", "needs disposable Atlas"
)
class LiveTracingSessionTest(unittest.TestCase):
    def start_session(self):
        client = SceneClient(address="127.0.0.1:50051", launch_if_missing=False)
        self.addCleanup(client._tmpdir.cleanup)
        self.addCleanup(client._channel.close)
        self.assertFalse(
            client.list_objects().objects, "Refusing to modify an occupied Atlas"
        )
        work = Path(self.enterContext(TemporaryDirectory()))
        image, project = work / "fibers.v3draw", work / "project"
        write_tubes(image)
        main = TracingSession.create(
            project, client=client, image=image, soma=(32, 4, 16), radius=2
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
