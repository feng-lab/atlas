"""Analytic checks for SWC centerline and connectivity scores."""

import json
import unittest
from contextlib import redirect_stderr, redirect_stdout
from io import StringIO
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import patch

try:
    from util.benchmark.score_tracing import compare_paths, main, score, score_fork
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


class RouteTest(unittest.TestCase):
    def setUp(self):
        directory = TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.ref = Path(directory.name) / "reference.swc"
        self.pred = Path(directory.name) / "prediction.swc"
        self.ref.write_text(crossing(), encoding="utf-8")
        self.pred.write_text(crossing(swapped=True), encoding="utf-8")

    def test_crossing_keeps_geometry_but_changes_ancestry(self):
        baseline = score(self.ref, self.pred, 0.5)
        self.assertNotIn("routes", baseline)
        self.assertEqual(baseline["f1"], 1)
        result = score(self.ref, self.pred, 0.5, routes=[(7, 7), (4, 4)])
        changed, unchanged = result.pop("routes")
        self.assertEqual(result, baseline)
        self.assertEqual(changed["node_distance"], 0)
        self.assertEqual(changed["root_distance"], 0)
        self.assertLess(changed["recall"], 1)
        self.assertLess(changed["precision"], 1)
        self.assertEqual(unchanged["f1"], 1)

    def test_tip_routes_expose_swapped_arms_despite_identical_centerlines(self):
        baseline = score(self.ref, self.pred, 0.5)
        result = score(self.ref, self.pred, 0.5, tip_routes=True)
        routes = result.pop("routes")
        self.assertEqual(result.pop("unmatched_reference_tips"), [])
        self.assertEqual(result.pop("unmatched_prediction_tips"), [])
        self.assertEqual(result, baseline)
        self.assertEqual(result["f1"], 1)
        self.assertEqual(len(routes), result["matched_tips"])
        root, unchanged, left, right = routes
        self.assertIsNone(root["f1"])
        self.assertEqual(unchanged["f1"], 1)
        self.assertLess(left["f1"], 1)
        self.assertLess(right["f1"], 1)
        with self.assertRaisesRegex(ValueError, "either"):
            score(self.ref, self.pred, 0.5, routes=[(7, 7)], tip_routes=True)

    def test_tip_routes_use_ids_and_leave_ties_unmatched(self):
        self.ref.write_text(LINE, encoding="ascii")
        self.pred.write_text(
            "90 3 10 0 1 1 30\n30 3 5 0 0 1 10\n10 3 0 0 0 1 -1\n40 3 10 0 -1 1 30\n",
            encoding="ascii",
        )
        args = [
            "score_tracing",
            str(self.ref),
            str(self.pred),
            "--tolerance",
            "2",
            "--tip-routes",
        ]
        with patch("sys.argv", args), redirect_stdout(StringIO()) as output:
            main()
        result = json.loads(output.getvalue())
        self.assertEqual(result["unmatched_reference_tips"], [2])
        self.assertEqual(result["unmatched_prediction_tips"], [40, 90])
        self.assertEqual(result["matched_tips"], 1)
        self.assertEqual(result["routes"][0]["prediction_node"], 10)
        for other in [["--fork"], ["--route", "1", "10"]]:
            with (
                patch("sys.argv", args + other),
                redirect_stderr(StringIO()),
                self.assertRaises(SystemExit),
            ):
                main()

    def test_common_start_ignores_root_placement_and_preserves_tip_pairs(self):
        self.ref.write_text(FORK, encoding="ascii")
        self.pred.write_text(
            "40 3 0 5 0 1 20\n30 3 5 0 0 1 -1\n20 3 0 0 0 1 30\n10 3 -5 0 0 1 20\n",
            encoding="ascii",
        )
        before = score(self.ref, self.pred, 0.5, tip_routes=True)
        args = [
            "score_tracing",
            str(self.ref),
            str(self.pred),
            "--tolerance",
            "0.5",
            "--tip-routes",
            "--route-from",
            "2",
            "20",
        ]
        with patch("sys.argv", args), redirect_stdout(StringIO()) as output:
            main()
        after = json.loads(output.getvalue())
        self.assertLess(before.pop("routes")[-1]["f1"], 1)
        routes = after.pop("routes")
        self.assertEqual(before, after)
        self.assertEqual([row["prediction_node"] for row in routes], [10, 30, 40])
        for row in routes:
            self.assertEqual(row["root_distance"], 10)
            self.assertEqual(row["start_distance"], 0)
            self.assertEqual(row["reference_length"], 5)
            self.assertEqual(row["prediction_length"], 5)
            self.assertEqual(row["f1"], 1)

    def test_routes_from_internal_node_retain_crossing_and_zero_length(self):
        routes = score(
            self.ref,
            self.pred,
            0.5,
            routes=[(2, 2), (7, 7), (4, 4), (2, 1)],
            route_from=(2, 2),
        )["routes"]
        self.assertIsNone(routes[0]["f1"])
        self.assertLess(routes[1]["f1"], 1)
        self.assertEqual(routes[2]["f1"], 1)
        self.assertEqual(routes[3]["f1"], 0)
        self.assertEqual(routes[3]["prediction_length"], 2)

    def test_disconnected_landmark_is_explicitly_unscored(self):
        self.pred.write_text(crossing(joined=False), encoding="ascii")
        good, split = score(
            self.ref,
            self.pred,
            0.5,
            (1, 2, 1),
            routes=[(1, 1), (8, 8)],
            route_from=(2, 5),
        )["routes"]
        self.assertAlmostEqual(good["start_distance"], 20**0.5)
        self.assertTrue(good["prediction_connected"])
        self.assertTrue(split["reference_connected"])
        self.assertFalse(split["prediction_connected"])
        self.assertIsNone(split["f1"])

    def test_route_start_validation(self):
        with self.assertRaisesRegex(ValueError, "prediction"):
            score(self.ref, self.pred, 1, tip_routes=True, route_from=(1, 99))
        with self.assertRaisesRegex(ValueError, "requires"):
            score(self.ref, self.pred, 1, route_from=(1, 1))
        args = ["score_tracing", str(self.ref), str(self.pred), "--tolerance", "1"]
        for mode in ([], ["--fork"]):
            with (
                patch("sys.argv", args + mode + ["--route-from", "1", "1"]),
                redirect_stderr(StringIO()),
                self.assertRaises(SystemExit),
            ):
                main()

    def test_tip_routes_with_no_matches(self):
        self.pred.write_text("", encoding="ascii")
        result = score(self.ref, self.pred, 1, tip_routes=True)
        self.assertEqual(result["routes"], [])
        self.assertEqual(result["unmatched_reference_tips"], [1, 4, 7, 8])
        self.assertEqual(result["unmatched_prediction_tips"], [])

    def test_component_roots_internal_landmarks_and_spacing(self):
        self.pred.write_text(
            "90 3 0 0 2 1 30\n10 3 8 0 0 1 -1\n30 3 0 0 1 1 -1\n40 3 0 0 3 1 90\n",
            encoding="utf-8",
        )
        result = score(
            self.ref, self.pred, 1, (1, 1, 3), routes=[(2, 90), (1, 10), (2, 10)]
        )
        route, roots, missing = result["routes"]
        self.assertEqual((route["reference_root"], route["prediction_root"]), (1, 30))
        self.assertEqual((route["reference_node"], route["prediction_node"]), (2, 90))
        self.assertEqual(route["prediction_length"], 3)
        self.assertEqual(route["reference_length"], 2)
        self.assertEqual(route["root_distance"], 5)
        self.assertAlmostEqual(route["node_distance"], 40**0.5)
        self.assertEqual(route["f1"], 0)
        self.assertIsNone(roots["f1"])
        self.assertIsNone(missing["precision"])
        self.assertEqual(missing["recall"], 0)
        self.assertEqual(missing["f1"], 0)

    def test_cli_routes_are_repeatable_and_exclude_fork_mode(self):
        args = ["score_tracing", str(self.ref), str(self.pred), "--tolerance", "1"]
        args += ["--route", "7", "7", "--route", "4", "4"]
        with patch("sys.argv", args), redirect_stdout(StringIO()) as output:
            main()
        routes = json.loads(output.getvalue())["routes"]
        self.assertEqual([r["reference_node"] for r in routes], [7, 4])
        with (
            patch("sys.argv", args + ["--fork"]),
            redirect_stderr(StringIO()),
            self.assertRaises(SystemExit) as error,
        ):
            main()
        self.assertEqual(error.exception.code, 2)

    def test_missing_landmark(self):
        for pair, side in [((90, 2), "reference"), ((2, 90), "prediction")]:
            with self.subTest(pair=pair), self.assertRaisesRegex(ValueError, side):
                score(self.ref, self.pred, 1, routes=[pair])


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
