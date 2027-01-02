import json
import unittest
from unittest.mock import Mock

try:
    import numpy as np
    from atlas_agent.trace_depth import inspect_project_depth, inspect_trace_depth
except ModuleNotFoundError as exc:
    if exc.name != "numpy":
        raise
    np = None


@unittest.skipIf(np is None, "Depth inspection requires NumPy")
class TraceDepthTest(unittest.TestCase):
    def test_bulk_tolerance_preserves_lateral_and_depth_competitors(self):
        image = np.zeros((7, 8, 13), dtype=np.uint16)
        # The two sources overlap in depth. A per-slice maximum would hide
        # the dimmer one. The saddle above threshold must not merge them.
        image[2, 3, 6:11] = [55, 20, 20, 20, 80]
        image[3:6, 3, 10] = [30, 30, 60]
        image[2, 4, 10] = 100  # Inside the bounding square, outside the disc.
        image.flags.writeable = False
        report = inspect_trace_depth(
            image, [[8, 3], [2, 4], [8, 3]], radius=2, threshold=15
        )
        self.assertEqual(json.loads(json.dumps(report, allow_nan=False)), report)
        self.assertEqual((report["radius"], report["threshold"]), (2, 15))
        first, blank, repeat = report["queries"]
        self.assertEqual(first, repeat)
        self.assertEqual(first["xy"], [8, 3])
        self.assertFalse(first["clipped"])
        self.assertEqual(first["column_count"], 13)
        self.assertEqual(
            [(p["xyz"], p["intensity"]) for p in first["peaks"]],
            [([10, 3, 2], 80), ([10, 3, 5], 60), ([6, 3, 2], 55)],
        )
        self.assertEqual(blank["xy"], [2, 4])
        self.assertEqual(blank["peaks"], [])

    def test_single_column_endpoints_gaps_and_strict_threshold(self):
        image = np.array([8, 2, 4, 4, 4, 4, np.nan, 6, np.inf, 6, -np.inf, 8])
        (query,) = inspect_trace_depth(
            image[:, None, None], [[0, 0]], radius=0, threshold=4
        )["queries"]
        self.assertFalse(query["clipped"])
        self.assertEqual(query["column_count"], 1)
        self.assertEqual(query["missing_voxels"], 3)
        self.assertEqual([p["xyz"][2] for p in query["peaks"]], [0, 11, 7, 9])
        json.dumps(query, allow_nan=False)

    def test_plateau_representative_and_shoulder(self):
        image = np.zeros((11, 5, 5))
        image[:6, 2, 2] = 9
        image[6, 3, 3] = 9  # Diagonal extension.
        image[8:, 2, 2] = 7
        image[10, 2, 3] = 8  # Disqualifies the entire shoulder.
        a, b = inspect_trace_depth(image, [[2, 2], [3, 3]], radius=2, threshold=0)[
            "queries"
        ]
        self.assertEqual(
            a["peaks"],
            [
                {
                    "xyz": [2, 2, 3],
                    "intensity": 9,
                    "plateau_size": 7,
                    "z_range": [0, 6],
                },
                {
                    "xyz": [3, 2, 10],
                    "intensity": 8,
                    "plateau_size": 1,
                    "z_range": [10, 10],
                },
            ],
        )
        self.assertEqual(b["peaks"][0]["xyz"], [3, 3, 6])

    def test_fractional_click_clipping_and_empty_intersections(self):
        image = np.zeros((1, 4, 8))
        image[0, 1, :2] = 3
        image[0, 1, -1] = 100  # A negative index would wrap to here.
        image[0, 2, 1] = np.nan
        edge, tie, outside, between, missing = inspect_trace_depth(
            image,
            [[-0.5, 1], [0.5, 1], [15, 1], [1.5, 1.5], [1, 2]],
            radius=0.5,
            threshold=0,
        )["queries"]
        self.assertTrue(edge["clipped"])
        self.assertEqual(edge["column_count"], 1)
        self.assertEqual(edge["peaks"][0]["xyz"], [0, 1, 0])
        self.assertFalse(tie["clipped"])
        self.assertEqual(tie["column_count"], 2)
        self.assertEqual(tie["peaks"][0]["xyz"], [0, 1, 0])
        self.assertEqual(tie["missing_voxels"], 0)
        self.assertTrue(outside["clipped"])
        self.assertFalse(between["clipped"])
        for empty in (outside, between):
            self.assertEqual(empty["column_count"], 0)
            self.assertEqual(empty["peaks"], [])
        self.assertEqual(missing["missing_voxels"], 1)
        self.assertEqual(missing["peaks"], [])

    def test_all_tied_peaks_in_scan_order(self):
        image = np.zeros((401, 1, 1))
        image[::2] = 1
        (query,) = inspect_trace_depth(image, [[0, 0]], radius=0, threshold=0)[
            "queries"
        ]
        self.assertEqual([p["xyz"][2] for p in query["peaks"]], list(range(0, 401, 2)))

    def test_threshold_precision(self):
        for value, dtype, cutoff in [
            (1, np.float32, 1 - 1e-9),
            (2**63 + 1, np.uint64, 2**63),
            (-1, np.int16, -1.5),
        ]:
            with self.subTest(dtype=dtype):
                report = inspect_trace_depth(
                    np.full((1, 1, 1), value, dtype=dtype),
                    np.array([[0, 0]]),
                    radius=np.float32(0),
                    threshold=cutoff,
                )
                (peak,) = report["queries"][0]["peaks"]
                self.assertEqual(peak["intensity"], value)
                json.dumps(report, allow_nan=False)

    def test_project_reads_one_tight_block_in_absolute_coordinates(self):
        image = np.zeros((7, 14, 22))
        image[0, 7, 7] = 5
        image[3, 8, 9] = np.nan
        image[-1, 12, -1] = 9
        image.flags.writeable = False
        session = Mock(config={"source": {"volume_size": list(image.shape[::-1])}})
        session.read_block.return_value.as_numpy.return_value = image[:, 6:13, 7:]
        points = [[8.5, 7.5], [21, 11], [8.5, 7.5]]
        client = object()
        report = inspect_project_depth(
            session, client, points, radius=1.75, threshold=2, image="moved.tif"
        )
        session.read_block.assert_called_once_with(
            client, origin=(7, 6, 0), size=(15, 7, 7), image="moved.tif"
        )
        self.assertEqual(
            report, inspect_trace_depth(image, points, radius=1.75, threshold=2)
        )
        first, edge, repeat = report["queries"]
        self.assertEqual(first, repeat)
        self.assertEqual(first["peaks"][0]["xyz"], [7, 7, 0])
        self.assertEqual(first["missing_voxels"], 1)
        self.assertFalse(first["clipped"])  # The block edge is not an image edge.
        self.assertTrue(edge["clipped"])
        self.assertEqual(edge["peaks"][0]["xyz"], [21, 12, 6])

    def test_project_verifies_source_even_between_centers(self):
        image = np.ones((8, 5, 9))
        session = Mock(config={"source": {"volume_size": list(image.shape[::-1])}})
        session.read_block.return_value.as_numpy.return_value = image[:, 3:4, 8:]
        points = [[7.5, 2.5]]
        client = object()
        report = inspect_project_depth(session, client, points, radius=0, threshold=0)
        session.read_block.assert_called_once_with(
            client, origin=(8, 3, 0), size=(1, 1, 8), image=None
        )
        self.assertEqual(
            report, inspect_trace_depth(image, points, radius=0, threshold=0)
        )
        self.assertEqual(report["queries"][0]["column_count"], 0)

    def test_project_validates_entire_batch_before_reading(self):
        session = Mock(config={"source": {"volume_size": [20, 8, 9]}})
        options = {"points_xy": [[1, 3]], "radius": 2, "threshold": 1}
        for bad in [
            {"points_xy": [[1, 3], [-0.5, 4]]},
            {"points_xy": [[1, 3], [19, 7.1]]},
            {"points_xy": [[1, 3], [np.nan, 2]]},
            {"points_xy": []},
            {"radius": -1},
            {"threshold": np.inf},
        ]:
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                inspect_project_depth(session, object(), **(options | bad))
        session.read_block.assert_not_called()

    def test_invalid_inputs(self):
        options = {
            "volume_zyx": [[[0]]],
            "points_xy": [[0, 0]],
            "radius": 0,
            "threshold": 0,
        }
        for name, invalid in (
            ("volume_zyx", [[], [[1]], [[[]]], [[[1j]]], [[["x"]]]]),
            ("points_xy", [[], [1, 2], [[1, 2, 3]], [[0, np.inf]], [["0", "1"]]]),
            ("radius", [-1, np.inf, [1], True]),
            ("threshold", [np.nan, "1", 2j, None]),
        ):
            for value in invalid:
                with (
                    self.subTest(name=name, value=value),
                    self.assertRaises(ValueError),
                ):
                    inspect_trace_depth(**(options | {name: value}))
