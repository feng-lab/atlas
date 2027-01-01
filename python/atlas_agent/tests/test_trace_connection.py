import unittest

try:
    import numpy as np
    from atlas_agent.trace_connection import inspect_trace_connection
    from atlas_agent.trace_sections import trace_edge_minima
except ModuleNotFoundError as exc:
    if exc.name not in {"numpy", "scipy"}:
        raise
    np = None


@unittest.skipIf(np is None, "Connection checks require NumPy and SciPy")
class TraceConnectionTest(unittest.TestCase):
    def check(self, volume, ends, radius, spacing=(1, 1, 1), origin=(0, 0, 0)):
        result = inspect_trace_connection(
            volume, ends, origin_xyz=origin, spacing_xyz=spacing, radius=radius
        )
        np.testing.assert_array_equal(result.path_xyz[[0, -1]], ends)
        values, _ = trace_edge_minima(volume, result.path_xyz, origin_xyz=origin)
        self.assertAlmostEqual(values.min(), result.supported_minimum)
        self.assertGreaterEqual(result.supported_minimum, result.direct_minimum)
        return result

    def test_bent_fiber_keeps_fractional_anchors_and_absolute_coordinates(self):
        image = np.zeros((7, 9, 11), dtype=np.uint16)
        image[3, 4:7, 2] = image[3, 4:7, 8] = 50000
        image[3, 6, 2:9] = 40000
        image.flags.writeable = False
        origin = (101, 201, 301)
        local = np.array([[2.25, 4, 3], [7.75, 4, 3]])
        ends = local + origin
        narrow = self.check(image, ends, 1, origin=origin)
        self.assertEqual(narrow.supported_minimum, 0)
        # Each outer turn is hypot(2, 0.25) from its fractional endpoint.
        wide = self.check(image, ends, 2.1, origin=origin)
        self.assertFalse(wide.bounds_clipped)
        self.assertEqual(wide.direct_minimum, 0)
        np.testing.assert_array_equal(wide.endpoint_signals, [37500, 37500])
        self.assertEqual(wide.supported_minimum, 37500)
        self.assertIn(207, wide.path_xyz[:, 1])
        other = self.check(image, local[::-1], 2.1)
        np.testing.assert_array_equal(other.path_xyz[::-1] + origin, wide.path_xyz)
        np.testing.assert_array_equal(
            other.direct_minimum_xyz + origin, wide.direct_minimum_xyz
        )

    def test_equal_brightness_prefers_physical_length(self):
        # Two equally bright bypasses. Moving one plane is cheaper in
        # isotropic data and more expensive with thick Z spacing.
        image = np.zeros((7, 9, 11))
        for x in (2, 8):
            image[3, 4:7, x] = image[3:5, 4, x] = 1
        image[4, 4, 2:9] = image[3, 6, 2:9] = 1
        ends = [[2, 4, 3], [8, 4, 3]]
        thin = self.check(image, ends, 3)
        thick = self.check(image, ends, 3, spacing=(1, 1, 3))
        self.assertEqual(len(thin.path_xyz), 9)
        self.assertEqual(len(thick.path_xyz), 11)
        self.assertEqual(thin.path_xyz[:, 2].max(), 4)
        self.assertEqual(thick.path_xyz[:, 2].max(), 3)

    def test_projected_crossing_has_no_bright_connection_in_depth(self):
        image = np.full((9, 9, 9), -0.25, dtype=np.float32)
        image[2, 4, :] = image[6, :, 4] = 0.75
        along = self.check(image, [[2, 4, 2], [6, 4, 2]], 2)
        across = self.check(image, [[4, 4, 2], [4, 4, 6]], 2)
        self.assertEqual(along.supported_minimum, 0.75)
        self.assertEqual(across.supported_minimum, -0.25)

    def test_diagonal_voxels_cannot_bypass_a_dim_cell_interior(self):
        image = np.eye(3)[None]
        ends = [[0, 0, 0], [2, 2, 0]]
        result = self.check(image, ends, 1)
        self.assertTrue(result.bounds_clipped)
        self.assertAlmostEqual(result.supported_minimum, 0.5)
        np.testing.assert_array_equal(result.path_xyz, ends)
        self.assertFalse(self.check(image, ends, 0).bounds_clipped)

    def test_clipped_search_can_miss_a_brighter_neighbor(self):
        image = np.zeros((5, 7, 9))
        image[2, 3, [2, 6]] = image[2, 4, 2:7] = 5
        ends = [[2, 3, 2], [6, 3, 2]]
        part = self.check(image[:, :4], ends, 1)
        whole = self.check(image, ends, 1)
        self.assertTrue(part.bounds_clipped)
        self.assertFalse(whole.bounds_clipped)
        self.assertEqual(part.supported_minimum, 0)
        self.assertEqual(whole.supported_minimum, 5)

    def test_exact_radius_on_an_oblique_segment_includes_the_boundary(self):
        # (8, 9) is exactly one unit from the line 4x - 3y = 0.
        image = np.zeros((1, 13, 10))
        x = [0, 0, 1, 2, 3, 3, 4, 5, 6, 7, 8, 8, 9]
        for y in range(len(x)):
            image[0, y, x[y] : x[min(y + 1, len(x) - 1)] + 1] = 1
        ends = [[0, 0, 0], [9, 12, 0]]
        self.assertEqual(self.check(image, ends, 1).supported_minimum, 1)
        self.assertLess(self.check(image, ends, 0.99).supported_minimum, 1)

    def test_roundoff_on_a_constant_field_does_not_produce_a_detour(self):
        ends = [[0, 0, 0], [8, 5, 6]]
        result = self.check(np.full((7, 11, 9), 255, dtype=np.uint8), ends, 2)
        np.testing.assert_array_equal(result.path_xyz, ends)

    def test_equal_fractional_links_use_the_nearest_corner(self):
        image = np.array([[[5, 6], [4, 5]], [[8, 5], [11, 6]]])
        ends = [[0.5, 0.5, 0], [0, 0.75, 0.25]]
        result = self.check(image, ends, 4, spacing=(2, 0.5, 1.5))
        np.testing.assert_allclose(result.endpoint_signals, [5, 5.75])
        self.assertLess(result.direct_minimum, 5)
        self.assertAlmostEqual(result.supported_minimum, 5)
        np.testing.assert_array_equal(result.path_xyz, [ends[0], [0, 0, 0], ends[1]])

    def test_invalid_or_missing_evidence(self):
        image = np.ones((3, 4, 5))
        a, b = [1, 1, 1], [3, 1, 1]
        for ends in ([a], [a, a], [a, b, a], [a, [5, 1, 1]]):
            with self.assertRaises(ValueError):
                self.check(image, ends, 1)
        for radius in (np.nan, -1, np.inf, True):
            with self.assertRaises(ValueError):
                self.check(image, [a, b], radius)
        with self.assertRaises(ValueError):
            self.check(image, [a, b], 1, spacing=(1, 0, 1))
        image[1, 2, 2] = np.nan
        with self.assertRaisesRegex(ValueError, "finite"):
            self.check(image, [a, b], 1)
        self.assertEqual(self.check(image, [a, b], 0).supported_minimum, 1)
