"""Analytic checks for SWC centerline and connectivity scores."""

import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

try:
    from util.benchmark.score_tracing import compare_paths, score, score_fork
except ModuleNotFoundError as exc:
    if exc.name not in ("numpy", "scipy"):
        raise
    raise unittest.SkipTest("SWC benchmark needs NumPy and SciPy") from exc

LINE = "1 3 0 0 0 1 -1\n2 3 10 0 0 1 1\n"
FORK = """1 3 -5 0 0 1 -1
2 3  0 0 0 1 1
3 3  5 0 0 1 2
4 3  0 5 0 1 2
"""


def crossing(*, joined=True, swapped=False):
    # Nodes 5 and 6 cross at the same XYZ without connecting. Swapping the
    # upper tips changes their paths while preserving every geometric segment.
    return f"""1 3 -4 0 0 1 -1
2 3 -2 0 0 1 1
3 3  2 0 0 1 {2 if joined else -1}
4 3  4 0 0 1 3
5 3  0 2 0 1 2
6 3  0 2 0 1 3
7 3 -2 4 0 1 {6 if swapped else 5}
8 3  2 4 0 1 {5 if swapped else 6}
"""


class CandidatePathTest(unittest.TestCase):
    def test_partial_path_and_subdivided_reversed_path(self):
        paths = [
            [(0, 0, 0), (10, 0, 0)],
            [(0, 0, 0), (3, 0, 0)],
            [(10, 0, 0), (2, 0, 0), (0, 0, 0)],
        ]
        result = compare_paths(paths, 1)
        self.assertEqual(result["lengths"], [10, 3, 10])
        self.assertEqual(result["coverage"][0], [None, 0.4, 1])
        self.assertEqual(result["coverage"][1], [1, None, 1])
        self.assertAlmostEqual(result["mean_f1"][1], 4 / 7)
        self.assertAlmostEqual(result["mean_f1"][0], (1 + 4 / 7) / 2)

    def test_distinct_depth_and_missing_proposals(self):
        path = [(0, 0, 0), (1, 0, 0)]
        paths = [path, [], [(0, 0, 1), (1, 0, 1)], path[:1], [path[0]] * 2]
        result = compare_paths(paths, 1, (1, 1, 3))
        self.assertEqual(result["mean_f1"], [0, None, 0, None, None])
        self.assertEqual(result["coverage"][0], [None, None, 0, None, None])
        self.assertEqual(compare_paths([path], 1)["mean_f1"], [None])
        self.assertEqual(compare_paths(paths, 1)["mean_f1"][0], 1)

    def test_invalid_points(self):
        for path in [[(1, 2)], [(0, 0, float("nan"))]]:
            with self.assertRaises(ValueError):
                compare_paths([path], 1)


class ForkTest(unittest.TestCase):
    def compare(self, candidate, spacing=(1, 1, 1)):
        with TemporaryDirectory() as directory:
            ref = Path(directory) / "reference.swc"
            pred = Path(directory) / "prediction.swc"
            ref.write_text(FORK, encoding="utf-8")
            pred.write_text(candidate, encoding="utf-8")
            return score_fork(ref, pred, 1, spacing)

    def test_rerooted_at_junction_with_reordered_subdivided_legs(self):
        result = self.compare("""41 3  0 5 0 1 20
31 3  5 0 0 1 20
11 3 -5 0 0 1 12
12 3 -3 0 0 1 20
20 3  0 0 0 1 -1
""")
        self.assertTrue(result["prediction_is_fork"])
        self.assertEqual(result["junction_distance"], 0)
        self.assertEqual(result["weakest_f1"], 1)
        self.assertEqual(result["mean_f1"], 1)
        self.assertFalse(result["ambiguous"])
        self.assertEqual([leg["tip_distance"] for leg in result["legs"]], [0] * 3)

    def test_short_and_long_legs_preserve_correspondence(self):
        result = self.compare(FORK.replace("-5", "-2").replace(" 5 0 0", " 8 0 0"))
        short, long, exact = result["legs"]
        self.assertEqual(short["tip_distance"], 3)
        self.assertAlmostEqual(short["recall"], 3 / 5)
        self.assertEqual(long["tip_distance"], 3)
        self.assertAlmostEqual(long["precision"], 6 / 8)
        self.assertEqual(exact["f1"], 1)
        self.assertAlmostEqual(result["weakest_f1"], 0.75)
        self.assertGreater(result["assignment_margin"], 0)

    def test_displaced_junction_and_coincident_arms(self):
        shifted = FORK.replace("2 3  0 0 0", "2 3  0 0 1")
        result = self.compare(shifted, spacing=(1, 1, 3))
        self.assertEqual(result["prediction_junction"], [0, 0, 3])
        self.assertEqual(result["junction_distance"], 3)
        self.assertLess(result["weakest_f1"], 1)
        tied = self.compare(FORK.replace("0 5 0", "5 0 0"))
        self.assertTrue(tied["ambiguous"])
        self.assertEqual(tied["assignment_margin"], 0)

    def test_incomplete_extra_disconnected_or_collapsed_legs(self):
        for candidate in ("", LINE, crossing(), FORK + "5 3 0 0 0 1 -1\n"):
            with self.subTest(candidate=candidate):
                result = self.compare(candidate)
                self.assertFalse(result["prediction_is_fork"])
                self.assertIsNone(result["junction_distance"])
                self.assertIsNone(result["weakest_f1"])
                self.assertEqual(result["legs"], [])
        collapsed = self.compare(FORK.replace("0 5 0", "0 0 0"))
        self.assertTrue(collapsed["prediction_is_fork"])
        self.assertIsNone(collapsed["ambiguous"])
        self.assertEqual(collapsed["legs"], [])


class ScoreTracingTest(unittest.TestCase):
    def check(
        self, reference, prediction, tolerance=1.0, spacing=(1, 1, 1), **expected
    ):
        with TemporaryDirectory() as directory:
            ref = Path(directory) / "reference.swc"
            pred = Path(directory) / "prediction.swc"
            ref.write_text(reference, encoding="utf-8")
            pred.write_text(prediction, encoding="utf-8")
            actual = score(ref, pred, tolerance, spacing)
        for key, value in expected.items():
            if isinstance(value, float):
                self.assertAlmostEqual(actual[key], value, msg=key)
            else:
                self.assertEqual(actual[key], value, key)

    def test_resampling_rerooting_and_row_order(self):
        # The new root subdivides the only internal split into two edges.
        rerooted = """# Same four tips, new IDs and orientation
11 3 -4 0 0 1 12
12 3 -2 0 0 1 19
13 3  2 0 0 1 19
14 3  4 0 0 1 13
15 3  0 2 0 1 12
16 3  0 2 0 1 13
17 3 -2 4 0 1 15
18 3  2 4 0 1 16
19 3  0.5 0 0 0 -1
"""
        self.check(
            crossing(),
            rerooted,
            precision=1.0,
            recall=1.0,
            f1=1.0,
            reference_tips=4,
            prediction_tips=4,
            matched_tips=4,
            connected_pairs=6,
            split_pairs=0,
            joined_pairs=0,
            shared_splits=1,
            missing_splits=0,
            extra_splits=0,
        )

    def test_rewiring_inside_one_tree(self):
        self.check(
            crossing(),
            crossing(swapped=True),
            precision=1.0,
            recall=1.0,
            matched_tips=4,
            connected_pairs=6,
            split_pairs=0,
            joined_pairs=0,
            shared_splits=0,
            missing_splits=1,
            extra_splits=1,
        )

    def test_rewiring_between_components(self):
        self.check(
            crossing(joined=False),
            crossing(joined=False, swapped=True),
            precision=1.0,
            recall=1.0,
            matched_tips=4,
            connected_pairs=0,
            split_pairs=2,
            joined_pairs=2,
            missing_splits=0,
            extra_splits=0,
        )

    def test_cut_and_false_join(self):
        whole, cut = crossing(), crossing(joined=False)
        self.check(
            whole,
            cut,
            connected_pairs=2,
            split_pairs=4,
            joined_pairs=0,
            missing_splits=0,
        )
        self.check(
            cut, whole, connected_pairs=2, split_pairs=0, joined_pairs=4, extra_splits=0
        )

    def test_overlap_of_endpoint_caps_counted_once(self):
        # At tolerance 1, [0,2] and [3,5] cover [0,3] union [2,6] of [0,10].
        parts = "1 3 0 0 0 1 -1\n2 3 2 0 0 1 1\n3 3 3 0 0 1 -1\n4 3 5 0 0 1 3\n"
        self.check(
            parts,
            LINE,
            reference_length=4.0,
            prediction_length=10.0,
            precision=0.6,
            recall=1.0,
            f1=0.75,
        )

    def test_missing_branch_and_extra_branch(self):
        # The first unit of the vertical branch is within the tolerance of
        # the trunk. Losing the remaining four costs 4 of 15 units of cable.
        fork = """1 3 0 0 0 1 -1
2 3 5 0 0 1 1
3 3 10 0 0 1 2
4 3 5 5 0 1 2
"""
        self.check(fork, LINE, precision=1.0, recall=11 / 15, matched_tips=2)
        self.check(LINE, fork, precision=11 / 15, recall=1.0, matched_tips=2)

    def test_oblique_parallel_edges_on_tolerance_boundary(self):
        # The shift (1, 2, 2) is perpendicular to (-2, 9, -8) and has length 3.
        first = "1 3 2 0 8 1 -1\n2 3 0 9 0 1 1\n"
        second = "1 3 3 2 10 1 -1\n2 3 1 11 2 1 1\n"
        self.check(first, second, 3, precision=1.0, recall=1.0)
        self.check(first, second, 3 - 1e-9, precision=0.0, recall=0.0)

    def test_perpendicular_interiors_with_distant_vertices(self):
        horizontal = "1 3 -10 0 0 1 -1\n2 3 10 0 0 1 1\n"
        vertical = "1 3 0 -10 0 1 -1\n2 3 0 10 0 1 1\n"
        self.check(horizontal, vertical, precision=0.1, recall=0.1, matched_tips=0)
        # With a unit z offset only the midpoints touch the tolerance boundary.
        tangent = "1 3 0 -10 1 1 -1\n2 3 0 10 1 1 1\n"
        self.check(horizontal, tangent, precision=0.0, recall=0.0)

    def test_line_extension_cannot_bridge_distant_caps(self):
        # Both ends are close to the infinite axis. The source line meets
        # the left end ball before t=0 and enters the axial range after t=1.
        short = "1 3 0 0.96 0 1 -1\n2 3 0.02 1 0 1 1\n"
        distant = "1 3 0.5 0 0 1 -1\n2 3 0.6 0 0 1 1\n"
        self.check(short, distant, precision=0.0, recall=0.0)

    def test_decimal_spacing_at_boundary(self):
        shifted = "1 3 0 0 3 1 -1\n2 3 10 0 3 1 1\n"
        self.check(LINE, shifted, 0.3, (0.1,) * 3, f1=1.0, matched_tips=2)
        first = "1 3 2 0 8 1 -1\n2 3 0 9 0 1 1\n"
        second = "1 3 3 2 10 1 -1\n2 3 1 11 2 1 1\n"
        self.check(first, second, 0.3, (0.1,) * 3, f1=1.0, matched_tips=2)
        self.check(first, second, 0.3 - 1e-9, (0.1,) * 3, f1=0.0, matched_tips=0)
        translated = "1 3 200 200 200 1 -1\n2 3 186 193 214 1 1\n"
        parallel = "1 3 201 202 202 1 -1\n2 3 187 195 216 1 1\n"
        self.check(translated, parallel, 0.3, (0.1,) * 3, f1=1.0, matched_tips=2)

    def test_inclusive_tolerance_and_anisotropic_spacing(self):
        shifted = "1 3 0 0 1 1 -1\n2 3 10 0 1 1 1\n"
        self.check(LINE, shifted, precision=1.0, recall=1.0, matched_tips=2)
        self.check(
            LINE,
            shifted,
            spacing=(2, 1, 3),
            reference_length=20.0,
            prediction_length=20.0,
            precision=0.0,
            recall=0.0,
            f1=0.0,
            matched_tips=0,
        )

    def test_only_mutual_unique_nearest_tips_match(self):
        near = "1 3 0 0 0 1 -1\n2 3 0.5 0 0 1 1\n"
        tied = "1 3 -0.5 0 0 1 -1\n2 3 0.5 0 0 1 1\n"
        self.check(near, near, matched_tips=2)
        self.check(near, LINE, matched_tips=1)
        self.check(LINE, tied, matched_tips=0)
        self.check(tied, LINE, matched_tips=0)

    def test_empty_and_zero_length_forests(self):
        self.check("", "", precision=None, recall=None, f1=None)
        self.check("", LINE, precision=0.0, recall=None, f1=0.0)
        self.check(LINE, "", precision=None, recall=0.0, f1=0.0)
        point = "1 3 0 0 0 1 -1\n2 3 0 0 0 1 1\n"
        self.check(
            point, point, reference_length=0.0, precision=None, recall=None, f1=None
        )

    def test_invalid_swc(self):
        for data in (
            "1 3 0 0 0 1",
            "1 3 0 0 0 1 -1 2",
            "0 3 0 0 0 1 -1",
            "1.5 3 0 0 0 1 -1",
            LINE + "1 3 0 0 0 1 -1",
            "1 3 nan 0 0 1 -1",
            "1 3 0 0 0 inf -1",
            "1 3 0 0 0 -1 -1",
            "1 3 0 0 0 1 42",
            "1 3 0 0 0 1 1",
            "1 3 0 0 0 1 2\n2 3 1 0 0 1 1",
        ):
            with self.subTest(data=data), self.assertRaises(ValueError):
                self.check(LINE, data)

    def test_invalid_tolerance(self):
        for tolerance in (0, -1, float("nan"), float("inf")):
            with self.subTest(tolerance=tolerance), self.assertRaises(ValueError):
                self.check(LINE, LINE, tolerance=tolerance)

    def test_invalid_spacing(self):
        for spacing in ((1, 1), (1, 0, 1), (-1, 1, 1), (1, 1, float("nan"))):
            with self.subTest(spacing=spacing), self.assertRaises(ValueError):
                self.check(LINE, LINE, spacing=spacing)
