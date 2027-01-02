import unittest

try:
    import numpy as np
    from atlas_agent.trace_exits import _swept_mask, find_trace_exits
except ModuleNotFoundError as exc:
    if exc.name not in {"numpy", "scipy"}:
        raise
    np = None


@unittest.skipIf(np is None, "Exit inspection requires NumPy and SciPy")
class TraceExitTest(unittest.TestCase):
    def setUp(self):
        self.options = {
            "origin_xyz": (100, 20, 3),
            "spacing_xyz": (1, 1, 2),
            "threshold": 50,
            "offset": 2,
            "width": 2,
        }
        self.shaft = np.array([[102, 28, 7, 1], [114, 28, 7, 1]], float)
        self.shaft.flags.writeable = False
        self.image = np.zeros((9, 17, 17), dtype=float)
        self.image[4, 8, 2:15] = 50

    def scan(self, *paths, **kwargs):
        return find_trace_exits(
            self.image, paths or [self.shaft], **(self.options | kwargs)
        )

    def test_outlets_and_known_daughter(self):
        self.image[4, 8:16, 7] = 60
        self.image[4, 13, 7] = 80
        self.image[4:, 8, 12] = 70
        self.image.flags.writeable = False
        a, b = self.scan()
        self.assertEqual((a.xyz, a.voxel_count, a.intensity), ((107, 33, 7), 2, 80))
        self.assertEqual((b.xyz, b.voxel_count, b.intensity), ((112, 28, 9), 1, 70))
        self.assertFalse(a.touches_boundary)
        daughter = [(107, 28, 7, 1), (107, 35, 7, 1)]
        self.assertEqual(self.scan(self.shaft[::-1], daughter), [b])
        self.assertEqual(
            self.scan(self.shaft, daughter, [(112, 28, 7, 1), (112, 28, 11, 1)]), []
        )

    def test_disconnected_fibers_do_not_supply_seeds(self):
        self.image[4, 8:14, 6] = 60
        self.image[4, 13, 7] = 0
        self.image[4, 13, 8:] = 100
        # Only a corner touches the face-connected signal.
        self.image[5, 13, 7] = 150
        self.image[6, 8, :] = 210
        (peak,) = self.scan()
        self.assertEqual(peak.xyz, (106, 32, 7))
        self.assertEqual(peak.voxel_count, 2)
        for gap in (np.nan, np.inf, 49):
            self.image[4, 10, 6] = gap
            self.assertEqual(self.scan(), [])

    def test_end_continuation_and_clipped_patch(self):
        self.image[4, 8, :] = 75
        short = np.array([[105, 28, 7, 1], [113, 28, 7, 1]])
        (peak,) = self.scan(short)
        self.assertEqual(peak.xyz, (100, 28, 7))
        self.assertTrue(peak.touches_boundary)
        self.assertEqual(peak.voxel_count, 2)
        scaled = short * [1, 1, 1, 0.5]
        self.assertEqual(
            self.scan(scaled, spacing_xyz=(0.5, 0.5, 1), offset=1, width=1), [peak]
        )

    def test_taper_moves_the_closest_ball_off_the_orthogonal_projection(self):
        a, b = np.array([[0, 0, 0, 1], [10, 0, 0, 7]], float)
        # At (4,4,0) the minimizer lies at x=7. The distance to that
        # center is 5 and its radius is 5.2. Test both end caps too.
        p = np.array([[4, 4, 0], [-3, 0, 0], [20, 0, 0], [5, 0, 0]], float)
        for x, y in ((a, b), (b, a)):
            np.testing.assert_array_equal(
                _swept_mask(p, x, y, 0), [True, False, False, True]
            )
            np.testing.assert_array_equal(
                _swept_mask(p, x, y, 2), [True, True, False, True]
            )
        c = np.array([10, 0, 0, 11.0])
        for x, y in ((a, c), (c, a), (c, c)):
            np.testing.assert_array_equal(
                _swept_mask(p, x, y, 0), np.linalg.norm(p - c[:3], axis=1) <= 11
            )

    def test_reversing_an_oblique_path_keeps_the_surface_inside(self):
        image = np.zeros((3, 6, 5))
        image[1, :2, 1] = 1
        path = [(1, 1, 1, 1), (2, 5, 1, 1)]
        for p in (path, path[::-1]):
            self.assertEqual(
                find_trace_exits(
                    image,
                    [p],
                    origin_xyz=(0, 0, 0),
                    spacing_xyz=(1, 1, 1),
                    threshold=1,
                    offset=0,
                    width=3,
                ),
                [],
            )

    def test_fractional_spacing_preserves_both_band_boundaries(self):
        image = np.zeros((3, 7, 5))
        image[1, 2:6, 1:4] = 1
        image[1, 3, 1] = 3  # On the core, excluded.
        image[1, 4, 2] = 2  # On the outer surface, included.
        for d in (1, 0.1, 0.17):
            path = [(1, 2, 1, d), (3, 2, 1, d)]
            for p in (path, path[::-1]):
                (peak,) = find_trace_exits(
                    image,
                    [p],
                    origin_xyz=(0, 0, 0),
                    spacing_xyz=(d, d, 3 * d),
                    threshold=1,
                    offset=0,
                    width=d,
                )
                self.assertEqual((peak.xyz, peak.voxel_count), ((2, 4, 1), 3))

    def test_long_edge_does_not_hide_a_small_radial_difference(self):
        a, b = np.array([[0, 0, 0, 1], [100000, 0, 0, 1]], float)
        p = np.array([[50000, 1, 0], [50000, 1.0000001, 0]])
        np.testing.assert_array_equal(_swept_mask(p, a, b, 0), [True, False])

    def test_equal_peaks_ordered_by_peak_position(self):
        image = np.zeros((3, 8, 10))
        image[1, 1:6, [1, 7]] = 1
        image[1, 5, 1] = image[1, 3, 7] = 5
        peaks = find_trace_exits(
            image,
            [[(1, 1, 1, 1), (7, 1, 1, 1)]],
            origin_xyz=(0, 0, 0),
            spacing_xyz=(1, 1, 1),
            threshold=1,
            offset=0,
            width=3,
        )
        self.assertEqual([p.xyz for p in peaks], [(7, 3, 1), (1, 5, 1)])

    def test_empty_or_outside(self):
        self.assertEqual(self.scan(self.shaft + [100, 0, 0, 0]), [])
        self.assertEqual(self.scan(threshold=51), [])
        self.assertEqual(find_trace_exits(self.image, [], **self.options), [])

    def test_invalid_inputs(self):
        for kwargs in (
            {"spacing_xyz": (1, 0, 1)},
            {"threshold": np.nan},
            {"offset": -1},
            {"width": 0},
            {"origin_xyz": (0, 1)},
            {"threshold": [2]},
        ):
            with self.subTest(kwargs=kwargs), self.assertRaises(ValueError):
                self.scan(**kwargs)
        for p in (
            self.shaft[:, :3],
            self.shaft[:1],
            self.shaft * [1, 1, 1, 0],
            self.shaft * [1, 1, np.nan, 1],
        ):
            with self.assertRaises(ValueError):
                self.scan(p)
