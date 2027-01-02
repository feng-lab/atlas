"""Analytic tests of branch correspondence and connectivity in SWC forests."""

import json
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

try:
    from util.benchmark.score_arbor import score_arbor
    from util.benchmark.test_score_tracing import FORK, LINE, crossing
except ModuleNotFoundError as exc:
    if exc.name not in ("numpy", "scipy"):
        raise
    raise unittest.SkipTest("SWC benchmark needs NumPy and SciPy") from exc


class ArborTest(unittest.TestCase):
    def compare(self, a, b, tolerance=0.25, **options):
        with TemporaryDirectory() as root:
            ref = Path(root) / "a.swc"
            pred = Path(root) / "b.swc"
            ref.write_text(a)
            pred.write_text(b)
            result = score_arbor(ref, pred, tolerance, **options)
            json.dumps(result, allow_nan=False)
            return result

    def test_partial_rerooted_fork_with_no_matching_tips(self):
        partial = """40 3 0 3 0 1 20
20 3 0 0 0 1 -1
10 3 -3 0 0 1 11
11 3 -1 0 0 1 20
30 3 3 0 0 1 20
"""
        result = self.compare(FORK, partial)
        self.assertEqual(result["connected_pairs"], 3)
        self.assertEqual(
            result["shared_partitions"],
            [
                {
                    "reference": 2,
                    "prediction": 20,
                    "directions": 3,
                    "landmarks": 3,
                    "distance": 0.0,
                }
            ],
        )
        reverse = "\n".join(reversed(partial.splitlines()))
        self.assertEqual(result, self.compare(FORK, reverse))
        self.assertNotIn("radius", result)

    def test_same_centerlines_wrong_wiring(self):
        a = crossing()
        same = self.compare(a, a)
        self.assertEqual(len(same["shared_partitions"]), 2)
        swapped = self.compare(a, crossing(swapped=True))
        self.assertFalse(swapped["shared_partitions"])
        self.assertEqual(swapped["reference_only_partitions"], [2, 3])
        self.assertEqual(swapped["prediction_only_partitions"], [2, 3])
        self.assertEqual(swapped["split_pairs"], 0)
        self.assertEqual(swapped["joined_pairs"], 0)

    def test_component_changes_are_directional(self):
        a, b = crossing(), crossing(joined=False)
        split = self.compare(a, b)
        join = self.compare(b, a)
        self.assertGreater(split["split_pairs"], 0)
        self.assertEqual(split["split_pairs"], join["joined_pairs"])
        self.assertEqual(split["joined_pairs"], 0)
        self.assertEqual(join["split_pairs"], 0)

    def test_short_missing_and_ambiguous_branches(self):
        for b in ("", LINE, "1 3 0 0 0 1 -1\n", FORK.split("4 3")[0]):
            result = self.compare(FORK, b, radii=True)
            self.assertFalse(result["shared_partitions"])
            self.assertLess(result["reference"]["branches_with_support"], 3)
        duplicate = LINE + "3 3 0 0 0 1 -1\n4 3 10 0 0 1 3\n"
        self.assertFalse(self.compare(LINE, duplicate)["stretches"])
        self.assertFalse(self.compare(LINE, LINE, 6)["stretches"])

    def test_crossing_alone_cannot_establish_a_shared_stretch(self):
        a = "1 3 -5.25 0 0 1 -1\n2 3 5.25 0 0 1 1\n"
        b = "1 3 0 -5.25 0 1 -1\n2 3 0 5.25 0 1 1\n"
        self.assertFalse(self.compare(a, b, 1)["stretches"])

    def test_same_arm_midpoint_ties_do_not_depend_on_file_order(self):
        ref = "1 3 0 0 0 1 -1\n2 3 2.5 0 0 1 1\n3 3 -1.25 0 0 1 -1\n4 3 -0.75 0 0 1 3\n"
        first = "1 3 -0.25 0 0 1 -1\n2 3 5.75 0 0 1 1\n"
        second = "3 3 0 3 0 1 -1\n4 3 2.5 3 0 1 3\n"
        self.assertEqual(
            self.compare(ref, first + second, 1), self.compare(ref, second + first, 1)
        )

    def test_missing_side_arm_retains_interior_matches(self):
        line = "1 3 -5 0 0 1 -1\n3 3 5 0 0 1 1\n"
        partial = self.compare(FORK, line)
        self.assertEqual(partial["reference"]["unsupported_endpoints"], [[2, 4]])
        self.assertEqual(partial["prediction"]["branches_with_support"], 1)
        self.assertEqual(len(partial["stretches"]), 2)
        self.assertEqual(partial["connected_pairs"], 1)
        self.assertFalse(partial["shared_partitions"])

    def test_inclusive_boundary(self):
        a = "1 3 0 0 0 1 -1\n2 3 0 0 10 1 1\n"
        b = a.replace("3 0 0 ", "3 0.0011 0.999999394999817 ")
        self.assertEqual(len(self.compare(a, b, 1)["stretches"]), 1)

    def test_inclusive_span_after_translation(self):
        # Five half-unit samples span exactly two units between end samples.
        for start, end in ((0, 2.5), (1.6, 4.1), (1023.1, 1025.6)):
            with self.subTest(start=start):
                arm = f"1 3 {start} 0 0 1 -1\n2 3 {end} 0 0 1 1\n"
                self.assertEqual(len(self.compare(arm, arm, 1)["stretches"]), 1)
        short = "1 3 1023.1 0 0 1 -1\n2 3 1025.599999999 0 0 1 1\n"
        self.assertFalse(self.compare(short, short, 1)["stretches"])

    def test_inclusive_span_after_subdivision(self):
        # The 1.5 by 2 diagonal has length 2.5 regardless of subdivision.
        arm = "".join(
            f"{k + 1} 3 {1.5 * k / 50} {2 * k / 50} 0 1 {k or -1}\n" for k in range(51)
        )
        self.assertEqual(len(self.compare(arm, arm, 1)["stretches"]), 1)

    def test_radius_positive_interpolated_and_unscaled(self):
        a = "1 3 0 0 0 1 -1\n2 3 10 0 0 3 1\n"
        b = "4 3 10 0 0 6 3\n3 3 5 0 0 4 2\n2 3 0 0 0 2 -1\n"
        result = self.compare(a, b, spacing=(2, 2, 5), radii=True)
        for stats in result["radius"].values():
            self.assertEqual(stats["median_larger_over_smaller"], 2)
            self.assertAlmostEqual(stats["median_absolute_difference"], 2)
        missing = self.compare(a.replace("0 1 -1", "0 0 -1"), b, radii=True)
        for stats in missing["radius"].values():
            self.assertGreater(stats["samples"], 0)
            self.assertEqual(stats["positive_pairs"], 0)
            self.assertIsNone(stats["median_larger_over_smaller"])

    def test_ignore_soma_interior_preserve_connectivity(self):
        limbs = """2 3 0 1 0 2 1
3 3 0 6 0 2 2
4 3 1 0 0 2 1
5 3 6 0 0 2 4
6 3 -1 0 0 2 1
7 3 -6 0 0 2 6
"""
        a = "1 1 0 0 0 11 -1\n" + limbs
        b = "1 1 0 0 0 40 -1\n8 1 0.1 0 0 23 1\n" + limbs.replace(
            "0 2 1\n5", "0 2 8\n5"
        )
        self.assertEqual(self.compare(a, a)["reference"]["junctions"], 1)
        result = self.compare(a, b, soma_type=1, radii=True)
        self.assertEqual(result["reference"]["junctions"], 0)
        self.assertEqual(result["prediction"]["soma_nodes_excluded"], 2)
        self.assertEqual(result["connected_pairs"], 3)
        self.assertEqual(
            result["radius"]["reference_to_prediction"]["median_absolute_difference"], 0
        )
        cut = self.compare(a, b.replace("23 1", "23 -1"), soma_type=1)
        self.assertEqual(cut["split_pairs"], 2)

    def test_anisotropic_junction_distance(self):
        shifted = FORK.replace("0 1 ", "0.1 1 ")
        result = self.compare(FORK, shifted, 1, spacing=(1, 1, 4))
        self.assertAlmostEqual(result["shared_partitions"][0]["distance"], 0.4)
        self.assertFalse(
            self.compare(FORK, shifted, 1, spacing=(1, 1, 12))["stretches"]
        )
