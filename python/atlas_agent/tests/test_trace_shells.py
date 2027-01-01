import unittest

try:
    import numpy as np
    from atlas_agent.trace_shells import find_shell_peaks
except ModuleNotFoundError as exc:
    if exc.name not in {"numpy", "scipy"}:
        raise
    np = None


@unittest.skipIf(np is None, "Shell inspection requires NumPy and SciPy")
class TraceShellTest(unittest.TestCase):
    def setUp(self):
        self.options = {
            "origin_xyz": (100, 20, 3),
            "spacing_xyz": (1, 1, 2),
            "radius": 6,
            "max_step": 1,
        }
        self.center = (108, 28, 7)

    def inspect(self, volume, **kwargs):
        return find_shell_peaks(volume, self.center, **(self.options | kwargs))

    def test_distinct_outlets_in_all_directions(self):
        a = np.zeros((9, 17, 17), dtype=np.uint8)
        a[4, 8, :] = 150
        a[4:, 8, 8] = 200
        a.flags.writeable = False
        shell = self.inspect(a)
        self.assertEqual(shell.total, 4 * 15**2 + 2)
        self.assertEqual(shell.observed, shell.total)
        self.assertEqual(
            [p.xyz for p in shell.peaks], [(108, 28, 10), (102, 28, 7), (114, 28, 7)]
        )
        self.assertEqual([p.prominence for p in shell.peaks], [200, 150, 150])
        self.assertEqual([p.plateau_size for p in shell.peaks], [1, 1, 1])

    def test_physical_unit_rescaling_preserves_the_shell(self):
        a = np.indices((9, 17, 17))[0]
        for unit in (1.0, 1e308, 1e-323):
            with self.subTest(unit=unit):
                shell = self.inspect(
                    a, spacing_xyz=(unit,) * 3, radius=unit, max_step=unit
                )
                self.assertEqual(shell.total, 4 * 3**2 + 2)
                (peak,) = shell.peaks
                self.assertEqual(peak.xyz, (108, 28, 8))
                self.assertEqual(peak.prominence, 2)
                self.assertEqual(peak.plateau_size, 1)

    def test_partial_shell_can_lose_a_peak(self):
        # A hemisphere rising toward the cut has no isolated summit.
        z = np.indices((9, 17, 17))[0]
        self.center = (108, 28, 3)
        shell = self.inspect(-z)
        self.assertLess(shell.observed, shell.total)
        self.assertGreater(shell.observed, shell.total / 2)
        self.assertFalse(shell.peaks)
        (peak,) = self.inspect(z).peaks
        self.assertEqual(peak.xyz, (108, 28, 6))
        self.assertEqual(peak.prominence, 3)
        missing = self.inspect(z, radius=40, max_step=4)
        self.assertEqual(missing.observed, 0)
        self.assertFalse(missing.peaks)

    def test_closed_surface_plateau_and_equal_summits(self):
        # Coarsest octahedron. The two X tips can meet via any of the
        # four other vertices. They must both spill at the highest pass.
        a = np.zeros((9, 17, 17))
        a[4, 8, [2, 14]] = 17
        a[4, 2, 8] = 7
        a[4, 14, 8] = 6
        shell = self.inspect(a, max_step=20)
        self.assertEqual(shell.total, 6)
        self.assertEqual([p.prominence for p in shell.peaks], [10, 10])
        a[4, 2, 8] = 17
        (plateau,) = self.inspect(a, max_step=20).peaks
        self.assertEqual(plateau.plateau_size, 3)
        self.assertEqual(plateau.spill_level, 0)
        a[7, 8, 8] = np.nan
        shell = self.inspect(a, max_step=20)
        self.assertEqual(shell.observed, 5)
        self.assertFalse(shell.peaks)

    def test_subvoxel_constant_signal_preserves_flat_top(self):
        a = np.full((2, 2, 2), 255, dtype=np.uint8)
        self.center = (100.5, 20.5, 3.5)
        shell = self.inspect(a, spacing_xyz=(1, 1, 1), radius=0.5, max_step=1 / 12)
        self.assertEqual(shell.observed, shell.total)
        self.assertFalse(shell.peaks)

    def test_reject_invalid_geometry(self):
        a = np.zeros((9, 17, 17))
        for key in ("radius", "max_step"):
            for value in (0, -1, np.inf, np.nan, True, [1], "1"):
                with self.subTest(key=key, value=value), self.assertRaises(ValueError):
                    self.inspect(a, **{key: value})
        for spacing in ((1, 0, 2), (1, 1, np.inf), (1, 1)):
            with self.assertRaises(ValueError):
                self.inspect(a, spacing_xyz=spacing)
        self.center = (1, np.nan, 4)
        with self.assertRaises(ValueError):
            self.inspect(a)
