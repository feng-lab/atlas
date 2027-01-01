import unittest

try:
    import numpy as np
except ModuleNotFoundError:
    np = None
else:
    from atlas_agent.trace_profiles import sample_trace_profiles


@unittest.skipIf(np is None, "Transverse profiles require NumPy")
class TraceProfilesTest(unittest.TestCase):
    def setUp(self):
        self.origin = np.array([30, 45, 8])
        self.points = self.origin + [[5, 5, 3], [5, 5, 4], [5, 5, 5]]
        self.volume = np.zeros((11, 11, 11), dtype=np.uint16)
        self.volume[:, 3:8, 3:8] = 240

    def sample(self, **kw):
        params = {
            "origin_xyz": self.origin,
            "spacing_xyz": (1, 1, 2),
            "half_width": 4,
            "step": 1.0,
            "diameters": 4,
        }
        return sample_trace_profiles(self.volume, self.points, **(params | kw))

    def test_opposite_edges_keep_offset_and_absolute_units(self):
        # The path is one X voxel left of the center. Moving the path to
        # make the two distances agree would lose this evidence.
        self.points[:, 0] -= 1
        self.volume.flags.writeable = False
        p = self.sample(spacing_xyz=(2, 1, 4), step=1, half_width=8)
        self.assertEqual(p.values.shape, (3, 4, 17))
        np.testing.assert_array_equal(p.step_xyz[1, 0], [0.5, 0, 0])
        np.testing.assert_array_equal(p.step_xyz[1, 2], [0, 1, 0])
        edges = p.edge_distances(background=[0, 60, 120])
        np.testing.assert_allclose(edges[:, 0], [[3, 7], [2.75, 6.75], [2.5, 6.5]])
        np.testing.assert_allclose(
            edges[:, 2], [[2.5, 2.5], [2.375, 2.375], [2.25, 2.25]]
        )
        np.testing.assert_allclose(
            p.edge_distances(background=0, fraction=0.75)[0, 0], [2.5, 6.5]
        )
        np.testing.assert_array_equal(self.points[:, 0], 34)

    def test_orthogonal_to_physical_path_and_reversible(self):
        z, y, x = np.indices(self.volume.shape)
        self.volume = x + 2 * y + 5 * z
        self.points = self.origin + [[4, 3, 3], [5, 4, 5], [5, 4, 5], [7, 6, 7]]
        s = np.array([0.7, 1.3, 4])
        p = self.sample(spacing_xyz=s, step=0.25, diameters=7)
        self.assertEqual(p.step_xyz.shape, (4, 7, 3))
        for i, direction in enumerate([[1, 1, 2], [3, 3, 4], [3, 3, 4], [2, 2, 2]]):
            steps = p.step_xyz[i]
            np.testing.assert_allclose(np.linalg.norm(steps * s, axis=1), 0.25)
            np.testing.assert_allclose((steps * s) @ (direction * s), 0, atol=1e-12)
            self.assertEqual(steps[0, 2], 0)
            xyz = (
                self.points[i]
                - self.origin
                + steps[:, None, :] * np.arange(-4, 5)[:, None]
            )
            np.testing.assert_allclose(p.values[i], xyz @ [1, 2, 5])
        self.points = self.points[::-1]
        q = self.sample(spacing_xyz=s, step=0.25, diameters=7)
        np.testing.assert_array_equal(q.values, p.values[::-1])
        np.testing.assert_array_equal(q.step_xyz, p.step_xyz[::-1])

    def test_first_crossing_and_censored_sides(self):
        # Missing samples before a crossing censor only that side.
        self.volume = self.volume.astype(float)
        self.volume[3, 5, 4] = np.nan
        self.volume[3, 5, 9] = np.nan
        self.volume[4, 5, 6] = 120
        self.volume[5, 5, 5:] = 240
        e = self.sample().edge_distances(background=0)
        np.testing.assert_equal(e[:, 0], [[np.nan, 2.5], [2.5, 1], [2.5, np.nan]])
        np.testing.assert_equal(e[:, 2], [[2.5, 2.5]] * 3)
        self.assertTrue(
            np.isnan(self.sample(half_width=1).edge_distances(background=0)[0]).all()
        )

    def test_block_edge_not_an_intensity_edge(self):
        self.volume = self.volume[:, :, :7]
        p = self.sample()
        self.assertTrue(np.isnan(p.values[:, 0, -1]).all())
        np.testing.assert_equal(
            p.edge_distances(background=0)[:, 0], [[2.5, np.nan]] * 3
        )

    def test_flat_or_missing_center_contrast(self):
        self.volume = self.volume.astype(float)
        self.volume[self.volume > 0] = 3
        self.volume[5, 5, 5] = np.nan
        p = self.sample()
        # Rounding a weighted sum can put the threshold just below 3.
        self.assertTrue(np.isnan(p.edge_distances(background=3, fraction=0.3)).all())
        self.assertTrue(np.isnan(p.edge_distances(background=[4, np.nan, 0])).all())

    def test_invalid_sampling_and_measurement(self):
        p = self.sample()
        for key in ("diameters", "half_width"):
            for value in (0, 1.5, True, -1):
                with self.subTest(key=key, value=value), self.assertRaises(ValueError):
                    self.sample(**{key: value})
        for value in (0, 1, np.inf, np.nan, -0.2, [0.5], "0.5"):
            with self.subTest(fraction=value), self.assertRaises(ValueError):
                p.edge_distances(background=0, fraction=value)
        for value in ([0, 1], [[0, 1, 2]], np.inf, "0"):
            with self.subTest(background=value), self.assertRaises(ValueError):
                p.edge_distances(background=value)
