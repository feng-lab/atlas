import unittest

try:
    import numpy as np
    from atlas_agent.trace_spans import covers_trace_path, match_trace_spans
except ModuleNotFoundError as exc:
    if exc.name not in {"numpy", "scipy"}:
        raise
    np = None


@unittest.skipIf(np is None, "Trace comparisons require NumPy and SciPy")
class TraceCoverageTest(unittest.TestCase):
    def covers(self, candidate, guide, **overrides):
        options = {"spacing_xyz": (1, 1, 1), "tolerance": 0, "step": 1}
        return covers_trace_path(candidate, guide, **(options | overrides))

    def test_either_direction_and_unused_ends(self):
        candidate = [[-2, 1, 0], [0, 0, 0], [8, 0, 0], [10, 3, 0]]
        guide = [[1, 0, 0], [3, 0, 0], [6, 0, 0]]
        for c in (candidate, candidate[::-1]):
            for g in (guide, guide[::-1]):
                self.assertTrue(self.covers(c, g))
        self.assertFalse(self.covers(guide, candidate))
        self.assertFalse(self.covers(candidate, guide, step=10))

    def test_zero_tolerance_reversal_with_fractional_coordinates(self):
        path = [[1.1, 3.4, 7.1], [4.6, 9.8, 8.3], [9.2, 5.6, 7.9]]
        self.assertTrue(self.covers(path, path[::-1], step=0.65, spacing_xyz=(1, 1, 5)))

    def test_fractional_spacing_preserves_step_and_inclusive_tolerance(self):
        path = [[0, 2, 1], [3, 2, 1]]
        guide = [[1, 3, 1], [3, 3, 1]]
        for d in (1, 0.1, 0.17):
            options = {"spacing_xyz": (d, d, 3 * d), "step": d, "tolerance": d}
            for p in (path, path[::-1]):
                self.assertTrue(self.covers(p, guide, **options))
                outside = [[1, 3.000001, 1], guide[-1]]
                self.assertFalse(self.covers(p, outside, **options))

    def test_no_shortcut_across_detour_or_reversal(self):
        guide = [[0, 0, 0], [4, 0, 0], [8, 0, 0]]
        for corner in ([6, 4, 0], [2, 0, 0]):
            candidate = [*guide[:2], corner, guide[-1]]
            self.assertFalse(self.covers(candidate, guide, tolerance=0.5))
            self.assertFalse(self.covers(candidate, guide, tolerance=0.5, step=20))
            self.assertFalse(self.covers(guide, candidate, tolerance=0.5, step=20))

    def test_later_visit_can_cover_the_whole_guide(self):
        path = [[0, 0, 0], [2, 0, 0], [2, 4, 0], [0, 0, 0], [6, 0, 0]]
        self.assertTrue(self.covers(path, [[0, 0, 0], [6, 0, 0]]))

    def test_consecutive_repeats_preserve_corners_and_cannot_create_a_span(self):
        a, b, c = [0, 0, 0], [2, 1, 0], [4, 0, 0]
        trial = [a, a, b, b, c, c]
        self.assertTrue(self.covers(trial, [c, b, b, a]))
        self.assertFalse(self.covers(trial, [a, c], step=10))
        self.assertFalse(self.covers([a, a, [9, 0, 0]], [a, b], step=10, tolerance=2.5))

    def test_positions_coincident_only_after_scaling(self):
        z = 1.5000000000000004
        a, b = [0, 0, z], [0, 0, np.nextafter(z, np.inf)]
        end = [3, 0, z]
        self.assertNotEqual(a, b)
        self.assertEqual(a[2] * 1.5, b[2] * 1.5)
        opts = {"spacing_xyz": (1, 1, 1.5)}
        self.assertTrue(self.covers([a, b, end], [a, end], **opts))
        with self.assertRaises(ValueError):
            self.covers([a, b], [a, end], **opts)

    def test_spacing_and_nonzero_candidate_span(self):
        guide = [[0, 0, 0], [3, 0, 0]]
        path = [[0, 0, 1], [3, 0, 1]]
        self.assertTrue(self.covers(path, guide, tolerance=1))
        self.assertFalse(self.covers(path, guide, tolerance=1, spacing_xyz=(1, 1, 5)))
        self.assertFalse(
            self.covers([[1, 0, 0], [20, 0, 0]], guide, step=30, tolerance=2)
        )

    def test_invalid_paths_and_parameters(self):
        p = [[0, 0, 0], [3, 0, 0]]
        for q in [[], p[:1], [p[0], p[0]], [[0, 0], [1, 2]], [p[0], [4, 3, np.nan]]]:
            with self.assertRaises(ValueError):
                self.covers(p, q)
            with self.assertRaises(ValueError):
                self.covers(q, p)
        for opts in [
            {"tolerance": -1},
            {"step": 0},
            {"step": np.nan},
            {"spacing_xyz": [0, 1, 1]},
        ]:
            with self.assertRaises(ValueError):
                self.covers(p, p, **opts)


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
