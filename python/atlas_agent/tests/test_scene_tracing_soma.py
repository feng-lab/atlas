import runpy
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

from atlas_agent.scene_rpc import _compile_proto
from atlas_agent.trace_soma import soma_candidates


class TraceSomaTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        proto = Path(__file__).resolve().parents[3] / "src/protos/scene.proto"
        with TemporaryDirectory() as temp:
            _compile_proto(proto, Path(temp))
            cls.TraceTree = runpy.run_path(str(Path(temp) / "scene_pb2.py"))[
                "TraceTree"
            ]

    def tree(self, rows):
        tree = self.TraceTree(
            state={"version": {"revision": "r1"}, "node_count": len(rows)}
        )
        for i, (parent, radius) in enumerate(rows):
            node = tree.nodes.add(
                index=i, point={"position": {"x": i}, "radius": radius, "type": 7}
            )
            if parent is not None:
                node.parent_index = parent
        return tree

    def test_region_includes_ancestors_and_reports_all_exits(self):
        # From anchor 0, climb through candidate 1 to peak 2. The thick
        # bump at 5 lies beyond the thin node 4. Node 7 is another neuron.
        tree = self.tree(
            [(None, 1), (0, 3), (1, 9), (2, 4), (3, 2), (4, 8), (2, 1), (None, 15)]
        )
        before = tree.SerializeToString()
        result = soma_candidates(tree, anchor_index=0)
        self.assertEqual(result.component_size, 7)
        self.assertEqual(result.peak_index, 2)
        self.assertEqual(result.peak_radius, 9)
        self.assertEqual(result.threshold, 3)
        self.assertEqual(result.candidate_indices, (1, 2, 3))
        self.assertEqual(result.exit_edges, ((1, 0), (2, 6), (3, 4)))
        self.assertEqual(soma_candidates(tree, anchor_index=5), result)
        self.assertEqual(tree.SerializeToString(), before)

    def test_native_multiplication_boundary(self):
        # 0.3 * 3 is just below 0.9 even though 0.9 / 3 rounds to 0.3.
        tree = self.tree([(None, 0.9), (0, 0.3)])
        result = soma_candidates(tree, anchor_index=1)
        self.assertEqual(result.candidate_indices, (0,))

    def test_equal_peaks_and_fraction(self):
        tree = self.tree([(None, 9), (0, 2), (1, 9)])
        result = soma_candidates(tree, anchor_index=2)
        self.assertEqual(result.peak_indices, (0, 2))
        self.assertEqual(result.candidate_indices, (0,))
        self.assertEqual(result.exit_edges, ((0, 1),))
        wide = soma_candidates(tree, anchor_index=2, fraction=0.2)
        self.assertEqual(wide.candidate_indices, (0, 1, 2))
        self.assertEqual(wide.exit_edges, ())

    def test_reject_invalid_input(self):
        tree = self.tree([(None, 0), (None, 2)])
        with self.assertRaisesRegex(ValueError, "positive radius"):
            soma_candidates(tree, anchor_index=0)
        for anchor in (-1, 2, True):
            with self.assertRaisesRegex(ValueError, "anchor_index"):
                soma_candidates(tree, anchor_index=anchor)
        for fraction in (0, -0.1, 1.1, float("nan")):
            with self.assertRaisesRegex(ValueError, "fraction"):
                soma_candidates(tree, anchor_index=1, fraction=fraction)
        tree.nodes[1].parent_index = 1
        with self.assertRaisesRegex(ValueError, "parent"):
            soma_candidates(tree, anchor_index=1)
        tree.state.node_count += 1
        with self.assertRaisesRegex(ValueError, "complete"):
            soma_candidates(tree, anchor_index=1)
        for radius in (-1, float("nan"), float("inf")):
            with self.assertRaisesRegex(ValueError, "radius"):
                soma_candidates(self.tree([(None, radius)]), anchor_index=0)
