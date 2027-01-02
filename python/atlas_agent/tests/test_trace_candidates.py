"""Connected signal leaving an arbor, with explicit threshold and reach."""

import json
import unittest

from atlas_agent.tracing import TraceSnapshot

try:
    import numpy as np
    from atlas_agent.trace_candidates import (
        inspect_trace_candidates,
        iter_candidate_seeds,
    )
except ModuleNotFoundError as exc:
    if exc.name not in {"numpy", "scipy"}:
        raise
    np = None


@unittest.skipIf(np is None, "Image measurements need NumPy and SciPy")
class CandidateTest(unittest.TestCase):
    def setUp(self):
        self.image = np.zeros((23, 30, 32))
        self.image[10, 10, 6:25] = 160
        self.points = ((6, 10, 10, 1), (24, 10, 10, 1))
        self.options = {
            "spacing_xyz": (1, 1, 2),
            "thresholds": (40, 100),
            "offset": 1,
            "reach": 5,
            "width": 2,
        }

    def inspect(self, points=None, parents=(None, 0), **kw):
        tree = TraceSnapshot(points or self.points, (3,) * len(parents), parents)
        result = inspect_trace_candidates(self.image, tree, **(self.options | kw))
        json.dumps(result, allow_nan=False)
        return result

    def test_faint_neck_and_separate_depth_crossing(self):
        self.image[10, 10:20, 12] = 180
        self.image[10, 15, 12] = 50
        self.image[10, 18, 12] = 190
        self.image[12, :, 12] = 250
        self.image.flags.writeable = False
        low, high = self.inspect()["levels"]
        (group,) = low["groups"]
        self.assertEqual(group["contacts"][0]["xyz"], [12, 13, 10])
        self.assertEqual(
            group["distal"], [{"xyz": [12, 18, 10], "intensity": 190, "voxel_count": 2}]
        )
        self.assertEqual(group["stricter_ids"], [1])
        self.assertEqual(high["group_count"], 1)
        self.assertEqual(high["groups"][0]["distal"], [])
        self.assertEqual(high["groups_reaching_distal_band"], 0)

    def test_halo_ending_on_reach_is_kept_separate(self):
        self.image[10, 10:17, 10:15] = 170
        self.image[10, 17:19, 15] = 220  # Only a diagonal contact
        self.image[10, 10:19, 20] = 130
        groups = self.inspect()["levels"][0]["groups"]
        self.assertEqual(len(groups), 2)
        self.assertEqual(groups[0]["distal"], [])
        self.assertEqual(groups[1]["distal"][0]["xyz"], [20, 17, 10])

    def test_splits_and_merges_have_exact_links(self):
        self.image[10, 10:19, (12, 20)] = 160
        self.image[10, 14, 13:20] = 60
        self.image[10, 18, 20] = 240
        low, high = self.inspect()["levels"]
        (group,) = low["groups"]
        self.assertEqual(len(group["contacts"]), 2)
        self.assertEqual(len(group["distal"]), 2)
        self.assertEqual(group["stricter_ids"], [1, 2])
        self.assertEqual([g["contacts"][0]["xyz"][0] for g in high["groups"]], [12, 20])
        self.assertEqual(high["groups_reaching_distal_band"], 2)
        # Cover the new arm with a second component of the same forest.
        points = self.points + ((20, 10, 10, 1), (20, 19, 10, 1))
        _, high = self.inspect(points, (None, 0, None, 2))["levels"]
        self.assertEqual(high["distal_patch_count"], 1)
        self.assertEqual(high["groups"][0]["distal"][0]["xyz"][0], 12)

    def test_calibrated_anisotropic_depth_and_missing_voxels(self):
        self.image[10:16, 10, 12] = 200
        for gap in [np.inf, np.nan, 0]:
            self.image[13, 10, 12] = gap
            result = self.inspect()
            self.assertEqual(
                result["summary"]["missing_voxels"], int(not np.isfinite(gap))
            )
            self.assertEqual(result["levels"][0]["distal_patch_count"], 0)
        self.image[13, 10, 12] = 210
        scaled = self.inspect(
            spacing_xyz=(0.1, 0.1, 0.2), offset=0.1, reach=0.5, width=0.2
        )
        self.assertEqual(scaled["levels"], self.inspect()["levels"])
        group = scaled["levels"][0]["groups"][0]
        self.assertEqual(group["contacts"][0]["xyz"], [12, 10, 12])
        self.assertEqual(group["distal"][0]["xyz"], [12, 10, 14])

    def test_clipped_search_and_empty_core(self):
        self.image[10, 0:11, 12] = 180
        result = self.inspect(thresholds=[30, 300], reach=8, width=3)
        self.assertTrue(result["summary"]["band_clipped"])
        low, high = result["levels"]
        self.assertEqual(low["boundary_group_count"], 1)
        self.assertTrue(low["groups"][0]["touches_boundary"])
        self.assertEqual(high["supported_voxels_in_tree"], 0)
        self.assertEqual(high["groups"], [])

    def test_float32_cutoff_is_independent_of_other_levels(self):
        self.image = np.ones((7, 7, 7), dtype=np.float32)
        tree = TraceSnapshot(((3, 3, 3, 1),), (1,), (None,))
        options = {"spacing_xyz": (1, 1, 1), "offset": 0, "reach": 1, "width": 1}
        cut = 1.00000001
        solo = inspect_trace_candidates(self.image, tree, thresholds=[cut], **options)[
            "levels"
        ][0]
        both = inspect_trace_candidates(
            self.image, tree, thresholds=[0.5, cut], **options
        )["levels"]
        self.assertEqual(both[0]["supported_voxels_in_tree"], 7)
        self.assertEqual(solo["supported_voxels_in_tree"], 0)
        self.assertEqual(both[1], solo)

        from atlas_agent.trace_support import inspect_trace_support

        support = inspect_trace_support(
            self.image,
            tree,
            spacing_xyz=(1, 1, 1),
            threshold=cut,
            offset=0,
            width=1,
            distances=[1],
        )
        self.assertEqual(support["summary"]["supported_voxels_in_tree"], 0)

    def test_visit_all_distal_peaks_without_starving_smaller_groups(self):
        self.image[10, 10:18, 8] = 210
        self.image[10, 10:19, 11] = 150
        self.image[10, 14, 8:12] = 90
        self.image[10, 10:19, 20] = 110
        level = self.inspect()["levels"][0]
        before = json.dumps(level)
        self.assertEqual(level["largest_distal_patch_count_in_one_group"], 2)
        peaks = list(iter_candidate_seeds(level))
        self.assertEqual([p["xyz"][0] for p in peaks], [11, 20, 8])
        self.assertEqual([p["group_id"] for p in peaks], [1, 2, 1])
        self.assertEqual(before, json.dumps(level))
        self.assertEqual(list(iter_candidate_seeds({"groups": []})), [])

    def test_bad_options(self):
        for bad in [
            {"thresholds": []},
            {"thresholds": [100, 40]},
            {"thresholds": [1, 1]},
            {"thresholds": [1, np.nan]},
            {"thresholds": 10},
            {"offset": -1},
            {"reach": 1},
            {"width": 0},
            {"width": np.inf},
        ]:
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                self.inspect(**bad)
