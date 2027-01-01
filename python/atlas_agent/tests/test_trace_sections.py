import unittest

try:
    import numpy as np
except ModuleNotFoundError:
    np = None
else:
    from atlas_agent.scene_rpc import TraceVoxelBlock
    from atlas_agent.trace_sections import sample_trace_sections


@unittest.skipIf(np is None, "Trace sections require NumPy")
class TraceSectionsTest(unittest.TestCase):
    def test_raw_voxel_block_uses_zyx_indexing(self):
        block = TraceVoxelBlock(
            origin=(10, 20, 30),
            size=(3, 1, 2),
            volume_size=(256, 256, 256),
            spacing=(1, 1, 2),
            dtype="<u2",
            data=bytes(range(12)),
        )
        volume = block.as_numpy()
        self.assertFalse(volume.flags.writeable)
        self.assertEqual(volume.shape, (2, 1, 3))
        self.assertEqual(volume[1, 0, 1], 8 + (9 << 8))

    def test_oblique_sections_in_anisotropic_voxels(self):
        # Trilinear interpolation reproduces this field at every fractional XYZ.
        def signal(x, y, z):
            return 35000 + x + 13 * y + 173 * z + 2 * x * y * z

        z, y, x = np.indices((8, 10, 12))
        volume = signal(x, y, z).astype(np.uint16)
        volume.flags.writeable = False
        origin = np.array([-18, 22, 3])
        spacing = np.array([0.5, 2, 4])
        points = origin + [[4, 4, 3], [5.5, 4.75, 3.25], [7, 5, 4]]
        values, xyz = sample_trace_sections(
            volume,
            points,
            origin_xyz=origin,
            spacing_xyz=spacing,
            half_width=2,
            step=0.5,
        )
        self.assertEqual(values.shape, (3, 5, 5))
        self.assertEqual(xyz.shape, (3, 5, 5, 3))
        np.testing.assert_array_equal(xyz[:, 2, 2], points)
        expected = signal(*np.moveaxis(xyz - origin, -1, 0))
        np.testing.assert_allclose(values, expected, rtol=1e-14)

        chords = points[[1, 2, 2]] - points[[0, 0, 1]]
        for grid, chord in zip(xyz, chords):
            u = (grid[2, 3] - grid[2, 2]) * spacing
            v = (grid[3, 2] - grid[2, 2]) * spacing
            self.assertAlmostEqual(np.linalg.norm(u), 0.5)
            self.assertAlmostEqual(np.linalg.norm(v), 0.5)
            self.assertAlmostEqual(u @ v, 0)
            self.assertAlmostEqual(u @ (chord * spacing), 0)
            self.assertAlmostEqual(v @ (chord * spacing), 0)

    def test_decimal_pitch_preserves_boundary_voxels(self):
        volume = np.arange(98).reshape(2, 7, 7)
        for pitch, step, n in [(0.1, 0.1, 3), (0.1, 0.3, 1)]:
            with self.subTest(pitch=pitch):
                samples, xyz = sample_trace_sections(
                    volume,
                    [(3, 3, 0), (3, 3, 1)],
                    origin_xyz=(0, 0, 0),
                    spacing_xyz=(pitch, pitch, 1),
                    half_width=n + 1,
                    step=step,
                )
                stride = 3 // n
                np.testing.assert_array_equal(
                    samples[:, 1:-1, 1:-1], volume[:, ::stride, ::stride]
                )
                np.testing.assert_array_equal(xyz[0, 1, 1], [0, 0, 0])
                self.assertTrue(np.isnan(samples[:, 0]).all())

    def test_singleton_axis_and_outside_samples(self):
        values, xyz = sample_trace_sections(
            np.array([[[0, 65535], [41, 99]]], dtype=np.uint16),
            [(10, 11, 12), (10, 11, 13)],
            origin_xyz=(10, 11, 12),
            spacing_xyz=(1, 1, 1),
            half_width=1,
            step=1,
        )
        nan = np.nan
        np.testing.assert_array_equal(
            values[0], [[nan, nan, nan], [nan, 0, 65535], [nan, 41, 99]]
        )
        self.assertTrue(np.isnan(values[1]).all())
        np.testing.assert_array_equal(xyz[0, 0, 0], [9, 10, 12])
        np.testing.assert_array_equal(xyz[1, 2, 2], [11, 12, 13])

    def test_duplicate_runs_and_reversed_segments_preserve_orientation(self):
        a, b = (2, 2, 2), (3, 4, 5)
        points = [a, a, b, b, a, a]
        values, xyz = sample_trace_sections(
            np.arange(7**3).reshape(7, 7, 7),
            points,
            origin_xyz=(0, 0, 0),
            spacing_xyz=(1, 1, 3),
            half_width=1,
            step=1,
        )
        np.testing.assert_array_equal(xyz[:, 1, 1], points)
        np.testing.assert_allclose(values, values[[0, 0, 2, 2, 0, 0]])
        for grid, point in zip(xyz, points):
            np.testing.assert_allclose(grid - point, xyz[0] - a, atol=1e-14)

    def test_smooth_bend_does_not_swap_axes(self):
        # The coordinate axis least aligned with the tangent changes at the bend.
        points = [(2, 2, 2), (3, 2.01, 2.02), (4, 2.03, 2.03)]
        _, xyz = sample_trace_sections(
            np.zeros((7, 7, 7)),
            points,
            origin_xyz=(0, 0, 0),
            spacing_xyz=(1, 1, 1),
            half_width=1,
            step=1,
        )
        for row, col in [(1, 2), (2, 1)]:
            vectors = xyz[:, row, col] - points
            self.assertGreater(vectors[0] @ vectors[-1], 0.999)

    def test_degenerate_paths_and_invalid_geometry(self):
        args = {
            "volume_zyx": np.zeros((2, 2, 2)),
            "points_xyz": [(0, 0, 0), (1, 1, 1)],
            "origin_xyz": (0, 0, 0),
            "spacing_xyz": (1, 1, 1),
            "half_width": 0,
            "step": 1,
        }
        values, _ = sample_trace_sections(**args)
        self.assertEqual(values.shape, (2, 1, 1))
        for name, value in [
            ("volume_zyx", np.zeros((2, 2))),
            ("volume_zyx", np.zeros((2, 0, 2))),
            ("points_xyz", []),
            ("points_xyz", [(0, 0, 0)]),
            ("points_xyz", [(1, 1, 1)] * 3),
            ("points_xyz", [(0, 0, np.nan), (1, 1, 1)]),
            ("origin_xyz", (0, 0, np.inf)),
            ("spacing_xyz", (1, 0, 1)),
            ("spacing_xyz", (1, 1, np.nan)),
            ("step", -1),
            ("step", np.inf),
            ("step", [1, 2, 3]),
            ("half_width", 1.5),
            ("half_width", -1),
        ]:
            with (
                self.subTest(name=name, value=value),
                self.assertRaisesRegex(ValueError, name),
            ):
                sample_trace_sections(**(args | {name: value}))
