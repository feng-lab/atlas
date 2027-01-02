"""Compare actual saved proposals offline, including incomplete selections."""

import json
import unittest

from atlas_agent.tracing import TracingSession

if __package__:
    from . import test_tracing_session as fixtures
else:
    import test_tracing_session as fixtures

try:
    from atlas_agent.trace_trials import compare_trace_trials
except ModuleNotFoundError as exc:
    if exc.name not in {"numpy", "scipy"}:
        raise
    compare_trace_trials = None


@unittest.skipIf(
    compare_trace_trials is None, "Numerical comparison needs NumPy and SciPy"
)
class TrialComparisonTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        fixtures.TracingSessionTest.setUpClass()

    def setUp(self):
        self.f = fixtures.TracingSessionTest()
        self.addCleanup(self.f.doCleanups)
        self.f.setUp()
        self.session = self.f.session

    def fit(self, xs, *, y=2, z=3, seed=5, scale=1, parent=None, rejection=""):
        proposal = self.f.pb.TraceProposal(parent_index=parent, rejection=rejection)
        for x in xs:
            proposal.chain.add(position={"x": x, "y": y, "z": z}, radius=1)
        self.f.client.trace_seed_previews.return_value = [proposal]
        (trial,) = self.session.trace_seeds(
            [(seed, y, z)], fit_scale=scale, independent=parent is None
        )
        return trial["id"]

    def compare(self, *ids, **options):
        args = {"tolerance": 0, "step": 1, "max_angle_degrees": 0}
        saved = TracingSession.open(self.f.project)
        result = compare_trace_trials(saved, ids, **(args | options))
        json.dumps(result, allow_nan=False)
        return result

    def test_partial_and_reversed_support_is_local_and_counts_distinct_seeds(self):
        a = self.fit([0, 5, 10])
        b = self.fit([7, 5, 2], scale=2)
        c = self.fit([6, 9], seed=8)
        self.fit([0, 10], seed=1)
        self.f.image.unlink()
        db = self.f.project / "tracing.sqlite3"
        original = db.read_bytes()
        report = self.compare(a, b, c)
        self.assertEqual(db.read_bytes(), original)
        self.assertEqual(report["summary"]["distinct_fitted_seed_count"], 2)
        left, right, both = report["pairs"]
        self.assertTrue(left["spans"][0]["reversed"])
        self.assertFalse(right["spans"][0]["reversed"])
        self.assertEqual(both["spans"][0]["second_arc"], [1, 0])
        intervals = report["trials"][0]["support"]
        self.assertEqual(
            [(row["arc"], row["trial_ids"]) for row in intervals],
            [
                ([0, 2], [a]),
                ([2, 6], [a, b]),
                ([6, 7], [a, b, c]),
                ([7, 9], [a, c]),
                ([9, 10], [a]),
            ],
        )
        self.assertEqual(intervals[1]["seed_xyz"], [[5, 2, 3]])
        self.assertEqual(intervals[2]["seed_xyz"], [[5, 2, 3], [8, 2, 3]])
        self.assertEqual(intervals[2]["xyz"], [[6, 2, 3], [7, 2, 3]])

    def test_tree_overlaps_do_not_include_attachment_edge(self):
        tree = self.f.tree
        for i, x in enumerate((3, 5), start=1):
            tree.nodes.add(index=i, parent_index=i - 1).point.CopyFrom(
                self.f.pb.TracePoint(position={"x": x, "y": 2, "z": 3}, radius=0)
            )
        tree.state.node_count = 3
        tree.state.version.revision = "t/2"
        self.session.checkpoint(tree.state, note="Saved shaft")
        a = self.fit([6, 8], parent=0)
        b = self.fit([5, 5, 1])
        c = self.fit([5, 1], z=4)
        result = self.compare(a, b, c, tolerance=0.5)
        hosted, independent, _ = result["trials"]
        self.assertEqual(hosted["parent_index"], 0)
        self.assertEqual(hosted["parent_xyzr"], [1, 2, 3, 2])
        self.assertEqual(hosted["length"], 2)
        self.assertIsNone(independent["parent_index"])
        self.assertEqual(result["pairs"], [])
        (shared,) = result["tree_overlaps"]
        self.assertEqual(shared["trial_id"], b)
        self.assertEqual(
            (shared["path_index"], shared["start"], shared["end"]), (0, 0, 2)
        )
        (span,) = shared["spans"]
        self.assertEqual(span["first_arc"], [0, 4])
        self.assertEqual(span["second_arc"], [4, 0])
        self.assertIsNone(span["max_radius_ratio"])

    def test_guided_and_rejected_trials_preserve_diagnostics(self):
        guided = self.f.trial()["id"]
        rejected = self.fit([], rejection="No native fit")
        result = self.compare(guided, rejected)
        self.assertEqual(result["summary"]["rejected_count"], 1)
        self.assertEqual(result["summary"]["distinct_fitted_seed_count"], 0)
        one, rejected = result["trials"]
        self.assertEqual(one["length"], 0)
        self.assertEqual(one["support"], [])
        self.assertEqual(rejected["rejection"], "No native fit")
        self.assertIsNone(rejected["length"])
        self.assertEqual(result["pairs"], [])

    def test_guided_path_and_two_seeds_at_different_depths(self):
        guided = self.f.pb.TraceProposal(parent_index=0)
        for x in (1, 5, 5, 8):
            guided.chain.add(position={"x": x, "y": 2, "z": 3}, radius=1)
        self.f.client.trace_preview.return_value = guided
        trial = self.session.trace_to(parent_index=0, target=(8, 2, 3), radius=1)
        near = self.fit([8, 1])
        far = self.fit([8, 1], z=4)
        # One Z voxel exceeds the tolerance in calibrated spacing.
        result = self.compare(trial["id"], near, far, tolerance=2)
        (shared,) = result["trials"][0]["support"]
        self.assertEqual(shared["trial_ids"], [trial["id"], near])
        self.assertEqual(shared["seed_xyz"], [[5, 2, 3]])
        self.assertEqual(shared["arc"], [0, 7])
        self.assertEqual(result["summary"]["matched_pair_count"], 1)

    def test_require_explicit_ids_on_one_current_branch_snapshot(self):
        old = self.fit([3, 4])
        self.f.checkpoint_edit()
        current = self.fit([4, 5])
        for ids in ([], [old], [old, current], [current, current], [True]):
            with self.assertRaises(ValueError):
                self.compare(*ids)
        with self.assertRaises(KeyError):
            self.compare(current + 1)
        for opts in ({"tolerance": -1}, {"step": 0}, {"max_angle_degrees": 90}):
            with self.assertRaises(ValueError):
                self.compare(current, **opts)
