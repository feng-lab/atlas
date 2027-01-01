import unittest

try:
    import numpy as np
    from atlas_agent.trace_peaks import SectionPeak, find_section_peaks
    from atlas_agent.trace_sections import sample_trace_sections
except ModuleNotFoundError as exc:
    if exc.name != "numpy":
        raise
    np = None


@unittest.skipIf(np is None, "Section peak inspection requires NumPy")
class TracePeakTest(unittest.TestCase):
    def test_ridge_uses_highest_connecting_pass(self):
        # The dimmer peak connects around the dark spot at 5, well
        # before the threshold gets down to the direct connection at 1.
        a = np.zeros((7, 9), dtype=np.uint16)
        a[3, 2:7] = [12, 7, 1, 7, 9]
        a[2, 3:6] = 5
        a.flags.writeable = False
        peaks = find_section_peaks(a)
        self.assertEqual(
            peaks, [SectionPeak(3, 2, 12, 0, 1), SectionPeak(3, 6, 9, 5, 1)]
        )
        self.assertEqual(peaks[1].prominence, 4)

    def test_equal_peaks_and_diagonal_plateau(self):
        a = np.full((7, 11), -7.0)
        a[3, 2:9] = [4, 2, 2, 4, 1, 1, 4]
        a[2, 3] = 4
        self.assertEqual(
            find_section_peaks(a),
            [
                SectionPeak(3, 8, 4, 1, 1),
                SectionPeak(2, 3, 4, 2, 2),
                SectionPeak(3, 5, 4, 2, 1),
            ],
        )

    def test_flat_shoulder_joining_a_higher_peak_is_not_another_peak(self):
        a = np.zeros((5, 8))
        a[2, 1:7] = [5, 5, 5, 5, 5, 6]
        self.assertEqual(find_section_peaks(a), [SectionPeak(2, 6, 6, 0, 1)])
        self.assertEqual(find_section_peaks(a[:, ::-1]), [SectionPeak(2, 1, 6, 0, 1)])

    def test_missing_data_and_frame_limit_prominence(self):
        a = np.zeros((7, 7))
        a[3] = [0, 0, 0, 12, 10, 9, 11]
        self.assertEqual(find_section_peaks(a), [SectionPeak(3, 3, 12, 9, 1)])
        a[2, 5] = np.nan
        self.assertEqual(find_section_peaks(a), [SectionPeak(3, 3, 12, 10, 1)])
        a[2, 4] = np.nan
        self.assertEqual(find_section_peaks(a), [])
        self.assertEqual(find_section_peaks(np.full((5, 5), np.nan)), [])
        self.assertEqual(find_section_peaks([[1, 2, 1]]), [])

    def test_preserves_integer_contrast(self):
        a = np.full((3, 3), 2**63, dtype=np.uint64)
        a[1, 1] = 2**63 + 1
        (peak,) = find_section_peaks(a)
        self.assertEqual(peak.prominence, 1)

    def test_distinct_depth_peaks_with_identical_xy(self):
        a = np.zeros((9, 13, 5), dtype=np.uint8)
        a[3, 6, :] = 210
        a[5, 6, :] = 90
        origin = np.array([101, 25, 40])
        path = origin + [[1, 6, 4], [3, 6, 4]]
        sections, xyz = sample_trace_sections(
            a, path, origin_xyz=origin, spacing_xyz=(1, 1, 2.5), half_width=10, step=0.5
        )
        for plane, grid, point in zip(sections, xyz, path, strict=True):
            peaks = find_section_peaks(plane)
            self.assertEqual([p.intensity for p in peaks], [210, 90])
            np.testing.assert_array_equal(
                [grid[p.row, p.column] for p in peaks], point + [[0, 0, -1], [0, 0, 1]]
            )

    def test_invalid_sections(self):
        for bad in ([], [[]], [1, 2], [[[0]]], [[1j]], [[np.inf]], [["x"]]):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                find_section_peaks(bad)
