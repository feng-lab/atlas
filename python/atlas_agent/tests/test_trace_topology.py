import json
import math
import unittest

from atlas_agent.trace_topology import inspect_topology
from atlas_agent.tracing import TraceSnapshot


def inspect(points, parents, spacing=(1, 1, 1)):
    graph = TraceSnapshot(tuple(points), (3,) * len(points), tuple(parents))
    return inspect_topology(graph, spacing_xyz=spacing)


class TraceTopologyTest(unittest.TestCase):
    def test_calibrated_forest(self):
        points = [
            (1, 1, 1, 4),
            (7, 1, 1, 2),
            (7, 5, 1, 2),
            (7, 5, 1, 0),  # Distinct nodes can have identical positions.
            (7, 5, 3, 3),
            (2, 2, 2, 0),  # Isolated root.
            (0, 0, 0, 3),
            (2, 0, 0, 1),
            (0, -2, 0, 1),
            (0, 0, 2, 2),
        ]
        result = inspect(points, (None, 0, 1, 2, 2, None, None, 6, 6, 6), (0.5, 1, 2))
        self.assertEqual(result, json.loads(json.dumps(result, allow_nan=False)))
        self.assertEqual(
            result["summary"],
            {
                "node_count": 10,
                "edge_count": 7,
                "root_count": 3,
                "fork_count": 2,
                "tip_count": 5,
                "isolated_root_count": 1,
                "path_count": 7,
                "total_length": 18,
                "bounds_xyz": {"min": [0, -2, 0], "max": [7, 5, 3]},
                "spacing_xyz": [0.5, 1, 2],
            },
        )
        self.assertEqual(
            [
                (c["root"], c["node_count"], c["total_length"], c["isolated"])
                for c in result["components"]
            ],
            [(0, 5, 11, False), (5, 1, 0, True), (6, 4, 7, False)],
        )
        self.assertEqual([v["index"] for v in result["isolated_roots"]], [5])
        self.assertEqual(
            [
                (v["index"], v["child_count"], v["root_distance"])
                for v in result["forks"]
            ],
            [(2, 2, 7), (6, 3, 0)],
        )
        self.assertEqual(
            [(v["index"], v["root"], v["root_distance"]) for v in result["tips"]],
            [(3, 0, 7), (4, 0, 11), (7, 6, 1), (8, 6, 2), (9, 6, 4)],
        )
        self.assertEqual(result["tips"][0]["xyzr"], [7, 5, 1, 0])
        self.assertEqual(
            [(p["start"], p["end"], p["length"]) for p in result["paths"]],
            [
                (0, 2, 7),
                (2, 3, 0),
                (2, 4, 4),
                (5, 5, 0),
                (6, 7, 1),
                (6, 8, 2),
                (6, 9, 4),
            ],
        )
        for i, path in enumerate(result["paths"]):
            self.assertEqual(i, path["index"])
            self.assertEqual(
                path["start_distance"] + path["length"], path["end_distance"]
            )

    def test_long_path_keeps_polyline_length(self):
        n = 10001
        points = [(i % 2, i % 2, 0, 1) for i in range(n)]
        result = inspect(points, (None, *range(n - 1)))
        (path,) = result["paths"]
        self.assertEqual(path["node_count"], n)
        self.assertAlmostEqual(path["length"], math.sqrt(2) * (n - 1))

    def test_short_paths_still_contribute_to_component_length(self):
        result = inspect(
            [(0, 0, 0, 1), (1e16, 0, 0, 1), (0, 1, 0, 1), (0, 0, 1, 1)],
            (None, 0, 0, 0),
        )
        self.assertEqual(result["components"][0]["total_length"], 1e16 + 2)
        self.assertEqual(result["summary"]["total_length"], 1e16 + 2)

    def test_invalid_input(self):
        point = (0, 0, 0, 1)
        for spacing in (
            (-1, 1, 1),
            (0, 1, 1),
            (1, 1, math.nan),
            (1, 1),
            (1, math.inf, 1),
        ):
            with self.assertRaises(ValueError):
                inspect([point], [None], spacing)
        for parents in ((None, 1), (None, -1), (1, 0), (None,)):
            with self.assertRaises(ValueError):
                inspect([point, point], parents)
        with self.assertRaises(ValueError):
            inspect([(0, 0, 0, math.nan)], [None])
        with self.assertRaises(ValueError):
            inspect([], [])
