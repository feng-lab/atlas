"""Whole-tree image review independent of a model, Atlas or reference SWC."""

import json
import unittest

from atlas_agent.tracing import TraceSnapshot

try:
    import numpy as np
    from atlas_agent.trace_support import inspect_trace_support
except ModuleNotFoundError as exc:
    if exc.name not in {"numpy", "scipy"}:
        raise
    np = None


@unittest.skipIf(np is None, "Image review requires NumPy and SciPy")
class TraceSupportTest(unittest.TestCase):
    def setUp(self):
        self.volume = np.zeros((15, 33, 45), dtype=float)
        self.volume[5, 7:22, 22] = 210
        self.volume[5, 21, 7:38] = 200
        self.volume[10, :, 12] = 250  # Projected crossing at another depth
        self.tree = [(22, 7, 5, 2), (22, 21, 5, 1), (37, 21, 5, 1), (7, 21, 5, 1)]
        self.options = {
            "spacing_xyz": (0.5, 0.5, 1.5),
            "threshold": 100,
            "offset": 0.5,
            "width": 1,
            "distances": [0.5, 2, 8],
        }

    def review(self, points, parents, **options):
        snapshot = TraceSnapshot(tuple(points), (3,) * len(points), tuple(parents))
        result = inspect_trace_support(
            self.volume, snapshot, **(self.options | options)
        )
        json.dumps(result, allow_nan=False)
        return result

    def test_whole_tree_exit_count_and_radius_units(self):
        stem = self.review(self.tree[:2], [None, 0])
        self.assertEqual([e["xyz"] for e in stem["exits"]], [(18, 21, 5), (25, 21, 5)])
        self.assertTrue(all(e["voxel_count"] == 2 for e in stem["exits"]))
        partial = self.review(self.tree[:3], [None, 0, 1])
        self.assertEqual(partial["exits"], stem["exits"][:1])
        full = self.review(self.tree, [None, 0, 1, 1])
        self.assertEqual(full["exits"], [])
        self.assertFalse(full["summary"]["band_clipped"])
        self.assertEqual(
            [(e["index"], e["role"]) for e in full["endpoints"]],
            [(0, "root"), (2, "tip"), (3, "tip")],
        )
        tip = full["endpoints"][1]["samples"]
        self.assertEqual(tip[0]["unavailable"], "past_path")
        self.assertEqual(tip[-1]["unavailable"], "outside_image")

    def test_no_source_support_differs_from_no_exits(self):
        for threshold, count in [(100, 45), (300, 0)]:
            result = self.review(self.tree, [None, 0, 1, 1], threshold=threshold)
            self.assertEqual(result["summary"]["supported_voxels_in_tree"], count)
            self.assertEqual(result["summary"]["exit_count"], 0)

    def test_short_and_overlong_arm_with_repeats(self):
        for x, expected in [(34, [200, 200, 200]), (39, [200, 0, 0])]:
            end = (x, 21, 5, 1)
            result = self.review(
                self.tree[:2] + [end, end], [None, 0, 1, 2], distances=[1]
            )
            samples = result["endpoints"][-1]["samples"]
            self.assertEqual([s["intensity"] for s in samples], expected)
            self.assertEqual(samples[-1]["xyz"], [x + 2, 21, 5])

    def test_bend_inward_and_calibrated_outward(self):
        pts = [(22, 7, 5, 1), (22, 9, 5, 1), (22, 9, 6, 1)]
        result = self.review(pts, [None, 0, 1], distances=[0.75, 2])
        tip = result["endpoints"][1]["samples"]
        np.testing.assert_allclose(
            [s["xyz"] for s in tip],
            [(22, 8, 5), (22, 9, 5.5), (22, 9, 6), (22, 9, 6.5), (22, 9, 6 + 2 / 1.5)],
        )
        self.assertEqual(tip[1]["intensity"], 105)

    def test_isolated_and_degenerate_roots_missing_signal_and_clipping(self):
        self.volume[5, 7, 22] = np.nan
        p = self.tree[0]
        result = self.review([(0, 0, 0, 1), p, p], [None, None, 1])
        self.assertTrue(result["summary"]["band_clipped"])
        self.assertEqual(result["summary"]["missing_voxels"], 1)
        missing = result["summary"]["endpoints_with_unavailable_samples"]
        self.assertEqual(missing["missing_signal"], [1, 2])
        self.assertEqual(missing["no_direction"], [0, 1, 2])
        isolated, root, end = result["endpoints"]
        self.assertEqual(isolated["role"], "isolated")
        self.assertEqual(isolated["samples"][3]["intensity"], 0)
        for node in (root, end):
            self.assertEqual(node["samples"][3]["unavailable"], "missing_signal")
            self.assertEqual(node["samples"][-1]["unavailable"], "no_direction")

    def test_branching_root_and_lone_soma(self):
        result = self.review(self.tree[1:], [None, 0, 0])
        self.assertEqual([e["index"] for e in result["endpoints"]], [1, 2])
        soma = self.review([self.tree[0]], [None])
        self.assertEqual(soma["exits"][0]["xyz"], (22, 11, 5))

    def test_bad_settings(self):
        for distances in ([], [0], [1, 1], [2, 1], [np.inf], [np.nan], [[1]]):
            with self.subTest(distances=distances), self.assertRaises(ValueError):
                self.review(self.tree[:2], [None, 0], distances=distances)
        with self.assertRaises(ValueError):
            self.review(self.tree[:2], [None, 0], spacing_xyz=[1, 2, 3])
        with self.assertRaises(ValueError):
            self.review([(22, 7, 5, 0)], [None])
