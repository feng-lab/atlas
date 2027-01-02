"""Whole-tree comparison checks on independent, reference-free snapshots."""

import json
import math
import unittest

from atlas_agent.tracing import TraceSnapshot

try:
    from atlas_agent.trace_compare import compare_trace_trees
except ModuleNotFoundError as exc:
    if exc.name not in {"numpy", "scipy"}:
        raise
    compare_trace_trees = None


def tree(points, parents):
    return TraceSnapshot(
        tuple((*p, 1) for p in points), (3,) * len(points), tuple(parents)
    )


def compare(a, b, **kwargs):
    defaults = {
        "spacing_xyz": (1, 1, 1),
        "step": 1,
        "max_angle_degrees": 30,
        "tolerance": 0.5,
    }
    report = compare_trace_trees(a, b, **(defaults | kwargs))
    assert json.loads(json.dumps(report, allow_nan=False)) == report
    return report


@unittest.skipIf(compare_trace_trees is None, "Requires NumPy and SciPy")
class CompareTraceTest(unittest.TestCase):
    def test_reversal_hidden_from_matched_tips(self):
        # The unchanged branch has the only paired tip. The two versions
        # connect opposite ends of the same vertical shaft to a common root.
        root, tip = (0, 0, 0), (-10, 0, 0)
        low, high = (10, -5, 0), (10, 5, 0)
        first = tree([root, tip, low, high], [None, 0, 0, 2])
        second = tree([root, tip, high, (10, 3, 0), low], [None, 0, 0, 2, 3])
        report = compare(first, second)
        (paired,) = report["tip_pairs"]
        self.assertEqual(paired["route_f1"], 1)
        self.assertEqual(report["summary"]["first_unmatched_tips"], 1)
        self.assertEqual(report["summary"]["second_unmatched_tips"], 1)
        (pair,) = report["summary"]["reversed_path_pairs"]
        self.assertEqual(pair["first"]["start_xyz"], list(root))
        self.assertEqual(pair["second"]["end_xyz"], list(low))
        self.assertTrue(
            all(report["shared"][i]["reversed"] for i in pair["shared_indices"])
        )
        (reversed_span,) = [s for s in report["shared"] if s["reversed"]]
        self.assertEqual(
            (reversed_span["first_path"], reversed_span["second_path"]), (1, 1)
        )
        self.assertTrue(reversed_span["mutually_closest"])
        self.assertEqual(report["summary"]["mutually_closest_reversed_spans"], 1)
        self.assertLess(reversed_span["route_f1"], 0.2)
        self.assertGreater(reversed_span["first_route"]["longest_gap"]["length"], 10)
        self.assertLessEqual(
            math.dist(
                reversed_span["first_anchor_xyz"], reversed_span["second_anchor_xyz"]
            ),
            report["summary"]["tolerance"],
        )
        self.assertAlmostEqual(reversed_span["first_anchor_xyz"][0], 10)

    def test_parent_swap_keeps_tip_and_distal_geometry(self):
        pts = [
            (0, 0, 0),
            (8, 6, 0),
            (8, -6, 0),
            (16, 6, 0),
            (16, -6, 0),
            (24, 6, 0),
            (24, -6, 0),
        ]
        a = tree(pts, (None, 0, 0, 1, 2, 3, 4))
        b = tree(pts, (None, 0, 0, 2, 1, 3, 4))
        report = compare(a, b)
        self.assertEqual(report["summary"]["paired_tips"], 2)
        self.assertEqual(report["summary"]["reversed_spans"], 0)
        self.assertTrue(all(p["route_f1"] < 0.5 for p in report["tip_pairs"]))
        self.assertTrue(any(s["route_f1"] < 0.5 for s in report["shared"]))

    def test_unmatched_tail_ends_at_crossing_not_nearest_vertex(self):
        a = tree([(0, 0, 0), (10, 0, 0)], (None, 0))
        b = tree([(3, -5, 0), (3, 5, 0)], (None, 0))
        report = compare(a, b, spacing_xyz=(0.5, 2, 1), step=20)
        (tail,) = report["first_tips"]
        self.assertEqual(tail["contact_xyz"], [4, 0, 0])
        self.assertEqual(tail["tail_length"], 3)
        (other,) = report["second_tips"]
        self.assertEqual(other["contact_xyz"], [3, 0.25, 0])
        self.assertEqual(other["tail_length"], 9.5)
        self.assertFalse(report["shared"])
        self.assertEqual(compare(b, a, spacing_xyz=(0.5, 2, 1))["second_tips"], [tail])

    def test_ambiguous_fork_competitors(self):
        a = tree([(0, 0, 0), (10, 0, 0)], (None, 0))
        b = tree([(0, 0, 0), (10, -0.2, 0), (10, 0.2, 0)], (None, 0, 0))
        report = compare(a, b)
        self.assertEqual(report["first_tips"][0]["nearby_tips"], [1, 2])
        self.assertEqual(report["summary"]["paired_tips"], 0)
        self.assertEqual(report["summary"]["second_unmatched_tips"], 2)
        self.assertEqual(report["summary"]["shared_spans"], 2)
        for span in report["shared"]:
            self.assertFalse(span["mutually_closest"])
            self.assertLess(span["second_competitor_distance"], 0.2)
            self.assertIsNone(span["first_competitor_distance"])

    def test_soma_only_forest_and_no_contact(self):
        a = tree([(0, 0, 0)], (None,))
        b = tree([(0, 0, 0), (0, 0, 5), (0, 10, 0), (0, 10, 3)], (None, 0, None, 2))
        report = compare(a, b, spacing_xyz=(1, 1, 2))
        self.assertFalse(report["first_tips"])
        x, y = report["second_tips"]
        self.assertEqual(x["tail_length"], 9.5)
        self.assertEqual(y["tail_length"], 6)
        self.assertIsNone(y["contact_xyz"])
        with self.assertRaises(ValueError):
            compare(a, a, step=0)

    def test_decimal_spacing_at_inclusive_tolerance(self):
        a = tree([(0, 2, 0), (10, 2, 0)], (None, 0))
        b = tree([(0, 3, 0), (10, 3, 0)], (None, 0))
        report = compare(a, b, spacing_xyz=(0.1, 0.1, 0.4), tolerance=0.1, step=0.1)
        self.assertEqual(report["tip_pairs"][0]["route_f1"], 1)
        self.assertEqual(report["second_tips"][0]["tail_length"], 0)
        self.assertEqual(report["first_tips"][0]["tail_length"], 0)

    def test_different_sampling_and_repeated_location(self):
        a = tree([(0, 0, 0), (6, 0, 0)], (None, 0))
        b = TraceSnapshot(
            ((0, 0, 0, 1), (2, 0, 0, 0), (2, 0, 0, 1), (6, 0, 0, 1)),
            (1, 3, 3, 3),
            (None, 0, 1, 2),
        )
        report = compare(a, b, tolerance=0)
        self.assertEqual(report["tip_pairs"][0]["route_f1"], 1)
        (shared,) = report["shared"]
        self.assertIsNone(shared["max_radius_ratio"])
        self.assertEqual(shared["route_f1"], 1)
        self.assertIsNone(shared["first_route"]["longest_gap"])
        self.assertEqual(shared["second_route"]["outside_length"], 0)
