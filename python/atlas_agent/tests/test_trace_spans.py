import unittest

try:
    import numpy as np
    from atlas_agent.trace_spans import match_trace_spans
except ModuleNotFoundError as exc:
    if exc.name not in {"numpy", "scipy"}:
        raise
    np = None


@unittest.skipIf(np is None, "Trace comparisons require NumPy and SciPy")
class TraceSpansTest(unittest.TestCase):
    def compare(self, a, b, **overrides):
        options = {
            "spacing_xyz": (1, 1, 1),
            "tolerance": 1,
            "step": 0.5,
            "max_angle_degrees": 30,
        }
        return match_trace_spans(a, b, **(options | overrides))

    def test_partial_overlap_in_either_direction(self):
        a = np.array([[10, 0, 0, 2], [20, 0, 0, 2]])
        b = np.array([[17, 1, 0, 2], [14, 1, 0, 1], [5, 1, 0, 2]])
        a.flags.writeable = b.flags.writeable = False
        for u in (1, -1):
            for v in (1, -1):
                (span,) = self.compare(a[::u], b[::v], max_angle_degrees=0)
                expected = np.array([[0, 7], [7, 0]])
                if v < 0:
                    expected[:, 1] = 12 - expected[:, 1]
                if u < 0:
                    expected[:, 0] = 10 - expected[:, 0]
                np.testing.assert_allclose(span.arcs[[0, -1]], expected[::u])
                self.assertEqual(span.max_distance, 1)
                self.assertEqual(span.max_radius_ratio, 2)

    def test_check_every_bend_and_radius_between_sparse_anchors(self):
        a = [[0, 0, 0, 2], [10, 0, 0, 2]]
        b = [[0, 0, 0, 2], [5, 1, 0, 7], [10, 0, 0, 2]]
        (span,) = self.compare(a, b, step=20)
        self.assertAlmostEqual(span.max_distance, 1)
        self.assertEqual(span.max_radius_ratio, 3.5)
        self.assertEqual(len(span.arcs), 3)
        self.assertFalse(self.compare(a, b, step=20, tolerance=0.9))
        self.assertFalse(self.compare(a, b, step=20, max_angle_degrees=9))

    def test_do_not_skip_missing_samples(self):
        a = [[0, 0, 0, 1], [20, 0, 0, 1]]
        b = [[0, 0, 0, 1], [6, 0, 0, 1], [10, 6, 0, 1], [14, 0, 0, 1], [20, 0, 0, 1]]
        left, right = self.compare(a, b)
        self.assertAlmostEqual(left.arcs[0, 0], 0)
        self.assertLess(left.arcs[-1, 0], 8)
        self.assertGreater(right.arcs[0, 0], 12)
        self.assertAlmostEqual(right.arcs[-1, 0], 20)

    def test_projected_crossing_and_near_parallel_paths(self):
        a = [[0, 0, 0, 2], [10, 0, 0, 2]]
        b = [[0, 0, 1, 2], [10, 0, 1, 2]]
        self.assertTrue(self.compare(a, b))
        self.assertFalse(self.compare(a, b, spacing_xyz=(1, 1, 4)))
        self.assertFalse(self.compare(a, [[5, -5, 0, 1], [5, 5, 0, 1]]))

    def test_spacing_changes_both_arclength_and_angle(self):
        a = [[0, 1, 1, 1], [4, 1, 1, 1]]
        b = [[0, 1, 1, 1], [4, 1, 2, 1]]
        self.assertFalse(self.compare(a, b, spacing_xyz=(1, 1, 4), tolerance=5, step=8))
        (span,) = self.compare(b, b, spacing_xyz=(1, 1, 4), step=8, tolerance=0)
        np.testing.assert_allclose(span.arcs[-1], np.sqrt(32))

    def test_do_not_pick_one_of_two_visits(self):
        a = [[0, 0, 0, 2], [8, 0, 0, 2]]
        b = [[0, 0, 0, 2], [12, 0, 0, 2], [0, 0, 0, 2]]
        self.assertFalse(self.compare(a, b))
        self.assertFalse(self.compare(b, a))

    def test_reversing_either_input_preserves_ties(self):
        a = [[0, 0, 0, 2], [10, 0, 0, 2]]
        b = [[0.25, 0, 0, 2], [10.25, 0, 0, 2]]
        (span,) = self.compare(a, b)
        (opposite,) = self.compare(b[::-1], a)
        pairs = opposite.arcs[::-1, ::-1].copy()
        pairs[:, 1] = 10 - pairs[:, 1]
        np.testing.assert_allclose(pairs, span.arcs)

    def test_longer_fit_does_not_shift_samples_along_common_trunk(self):
        a = [[0, 0, 0, 2], [6, 0, 0, 2]]
        b = [*a, [6.125, 0, 0, 2]]
        (span,) = self.compare(a, b, tolerance=0)
        np.testing.assert_allclose(span.arcs[[0, -1]], [[0, 0], [6, 6]])

    def test_local_direction_can_oppose_overall_traversal(self):
        a = [[2, 0, 0, 1], [8, 0, 0, 1]]
        b = [[0, -4, 0, 1], [10, -4, 0, 1], [10, 0, 0, 1], [0, 0, 0, 1]]
        (span,) = self.compare(a, b)
        np.testing.assert_allclose(span.arcs[[0, -1]], [[0, 22], [6, 16]])

    def test_validate_both_paths_and_physical_parameters(self):
        a = [[0, 0, 0, 1], [2, 0, 0, 1]]
        for path in (
            [],
            a[:1],
            [a[0], a[0]],
            [a[0], [2, 1, 1, 0]],
            [[1, 1], [2, 2]],
            [a[0], [2, 0, np.nan, 1]],
        ):
            for first, second in ((path, a), (a, path)):
                with self.assertRaises(ValueError):
                    self.compare(first, second)
        for name, values in {
            "spacing_xyz": ([1, 1], [1, np.inf, 1], [1, 1, 0]),
            "tolerance": (-1, np.inf),
            "step": (0, -1, [2], np.nan),
            "max_angle_degrees": (-1, 90, np.nan),
        }.items():
            for x in values:
                with self.assertRaises(ValueError):
                    self.compare(a, a, **{name: x})
