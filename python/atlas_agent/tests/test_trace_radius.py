import unittest

try:
    import numpy as np
    from atlas_agent.trace_radius import estimate_seed_radius
except ModuleNotFoundError as exc:
    if exc.name not in {"numpy", "scipy"}:
        raise
    np = None


@unittest.skipIf(np is None, "Seed radius estimates require NumPy and SciPy")
class SeedRadiusTest(unittest.TestCase):
    def test_noisy_oblique_shafts_and_off_center_seeds(self):
        rng = np.random.default_rng(721)
        z, y, x = np.ogrid[-6:7, -56:57, -56:57]
        for radius, ratio, axis in (
            (2, 1, [0, 0, 1]),
            (5, 2, [1, 1, 1]),
            (12, 5, [0, 1, 0]),
            (20, 3, [0, 1, -1]),
        ):
            with self.subTest(radius=radius):
                a, b, c = axis / np.linalg.norm(axis)
                d2 = (
                    x * x
                    + y * y
                    + (z * ratio) ** 2
                    - (x * a + y * b + z * ratio * c) ** 2
                )
                data = 90 + 1200 * np.exp2(-d2 / radius**2)
                data += rng.normal(0, 10, data.shape)
                volume = data.astype(np.uint16)
                volume.flags.writeable = False
                for offset in [0, radius * 0.45]:
                    result = estimate_seed_radius(
                        volume,
                        (173 + offset, 234, 39),
                        origin_xyz=(117, 178, 33),
                        z_to_xy_ratio=ratio,
                    )
                    self.assertAlmostEqual(
                        result, radius, delta=max(0.35, 0.12 * radius)
                    )

    def test_crop_and_bright_parallel_neighbor(self):
        x = np.arange(111) - 54
        profile = np.maximum(
            120 * np.exp2(-((x / 6) ** 2)), 220 * np.exp2(-(((x - 18) / 8) ** 2))
        )
        volume = np.broadcast_to(profile, (5, 111, 111))
        seed = (56.5, 55, 2)
        hint = estimate_seed_radius(volume, seed, origin_xyz=(0, 0, 0), z_to_xy_ratio=3)
        self.assertAlmostEqual(hint, 6, delta=1)
        self.assertEqual(
            hint,
            estimate_seed_radius(
                volume[:, 5:, 3:], seed, origin_xyz=(3, 5, 0), z_to_xy_ratio=3
            ),
        )

    def test_requires_signal_at_seed_and_both_edges(self):
        data = np.zeros((5, 97, 97), np.uint8)

        def hint(x=48):
            return estimate_seed_radius(
                data, (x, 48, 2), origin_xyz=(0, 0, 0), z_to_xy_ratio=2
            )

        self.assertIsNone(hint())
        data[1, :, 44:53] = 200  # signal only at another depth
        self.assertIsNone(hint())
        data[2] = np.random.default_rng(62).integers(0, 20, data.shape[1:])
        self.assertIsNone(hint())
        data[:] = 0
        data[2, :, :6] = 200  # one edge is outside the block
        self.assertIsNone(hint(x=0))
        data[2] = np.random.default_rng(41).integers(0, 20, data.shape[1:])
        self.assertIsNone(hint())

    def test_invalid_input(self):
        args = {
            "volume_zyx": np.zeros((5, 9, 9)),
            "seed_xyz": (4, 4, 2),
            "origin_xyz": (0, 0, 0),
            "z_to_xy_ratio": 2,
        }
        for bad in [
            {"volume_zyx": np.zeros((5, 5))},
            {"volume_zyx": np.full((5, 9, 9), np.nan)},
            {"seed_xyz": (-0.1, 4, 2)},
            {"seed_xyz": (4, 4, 4.1)},
            {"seed_xyz": (4, 4, np.inf)},
            {"origin_xyz": (0, 0, 0.5)},
            {"z_to_xy_ratio": 0},
            {"z_to_xy_ratio": np.nan},
        ]:
            with self.subTest(overrides=bad), self.assertRaises(ValueError):
                estimate_seed_radius(**(args | bad))
