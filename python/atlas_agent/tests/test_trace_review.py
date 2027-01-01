import base64
import hashlib
import json
import runpy
import unittest
from dataclasses import replace
from pathlib import Path
from tempfile import TemporaryDirectory

from atlas_agent.scene_rpc import TraceVoxelBlock, _compile_proto
from atlas_agent.trace_review import (
    TraceAlternative,
    TraceReviewSite,
    export_trace_review,
)


class TraceReviewTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        proto = Path(__file__).resolve().parents[3] / "src/protos/scene.proto"
        with TemporaryDirectory() as temp:
            _compile_proto(proto, Path(temp))
            cls.Tree = runpy.run_path(str(Path(temp) / "scene_pb2.py"))["TraceTree"]

    def tree(self, parent):
        tree = self.Tree(
            state={"version": {"tree_id": 1, "revision": "a"}, "node_count": 5}
        )
        # One fiber crosses the whole crop, with both endpoints outside.
        for i, x in enumerate((2, 20, 6, 7, 8)):
            tree.nodes.add(
                index=i, point={"position": {"x": x, "y": 4, "z": 3}, "radius": 1}
            )
        tree.nodes[1].parent_index = 0
        tree.nodes[3].parent_index = 2
        tree.nodes[4].parent_index = parent
        return tree

    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.out = Path(temp.name) / "review"
        self.tree_a = self.tree(2)
        self.tree_b = self.tree(3)
        self.block = TraceVoxelBlock(
            origin=(5, 4, 3),
            size=(5, 1, 2),
            volume_size=(30, 30, 30),
            spacing=(1, 1, 2),
            dtype="u1",
            data=bytes(range(10)),
            source=(2**63 + 1, 1, 0),
        )
        self.alt = TraceAlternative("Other parent", "Weaker bridge", self.tree_b)
        self.site = TraceReviewSite(
            "Join", "Continuous shaft", self.block, (7, 4, 3), (self.alt,)
        )

    def save(self, *sites):
        export_trace_review(
            self.out, source="</script><img>", recommended=self.tree_a, sites=sites
        )

    def test_complete_alternatives_and_original_voxels(self):
        self.save(self.site, replace(self.site, alternatives=()))
        page = (self.out / "index.html").read_text()
        self.assertNotIn("</script><img>", page)
        data = json.loads(page.split('id="review">')[1].split("</script>")[0])
        report = json.loads((self.out / "review.json").read_text())
        self.assertEqual(report["image_id"], str(2**63 + 1))
        self.assertEqual(data["source"], "</script><img>")
        self.assertEqual(data["sites"][1]["alternatives"], [])
        site = data["sites"][0]
        self.assertEqual(base64.b64decode(site["data"]), self.block.data)
        self.assertEqual(
            site["voxel_sha256"], hashlib.sha256(self.block.data).hexdigest()
        )
        self.assertIn([[2, 4, 3], [20, 4, 3]], site["links"])
        self.assertIn([[6, 4, 3], [8, 4, 3]], site["links"])
        self.assertIn([[7, 4, 3], [8, 4, 3]], site["alternatives"][0]["links"])
        for i, record in enumerate(
            [report["recommended"], report["sites"][0]["alternatives"][0]]
        ):
            raw = (self.out / record["file"]).read_bytes()
            self.assertEqual(hashlib.sha256(raw).hexdigest(), record["sha256"])
            self.assertEqual(int(raw.splitlines()[-1].split()[-1]), 3 + i)
        with self.assertRaises(FileExistsError):
            self.save(self.site)
        self.assertEqual((self.out / "index.html").read_text(), page)

    def test_reference_is_distinct_from_local_choices(self):
        reference = self.tree(3)
        reference.nodes[0].point.position.x = 1
        export_trace_review(
            self.out,
            source="Test",
            recommended=self.tree_a,
            reference=reference,
            sites=[replace(self.site, alternatives=())],
        )
        page = (self.out / "index.html").read_text()
        data = json.loads(page.split('id="review">')[1].split("</script>")[0])
        self.assertEqual(data["reference"]["file"], "reference.swc")
        site = data["sites"][0]
        self.assertFalse(site["alternatives"])
        self.assertIn([[1, 4, 3], [20, 4, 3]], site["reference_links"])
        self.assertIn([[6, 4, 3], [6, 4, 3]], site["links"])

    def test_no_partial_or_unrelated_changes(self):
        for message, alter in [
            ("complete", lambda t: t.nodes.pop()),
            ("outside", lambda t: setattr(t.nodes[0].point, "radius", 2)),
            ("distinct", lambda t: setattr(t.nodes[-1], "parent_index", 2)),
            (
                "Nonfinite",
                lambda t: setattr(t.nodes[-1].point.position, "x", float("nan")),
            ),
        ]:
            with self.subTest(message=message):
                other = self.tree(3)
                alter(other)
                with self.assertRaisesRegex(ValueError, message):
                    self.save(
                        replace(
                            self.site,
                            alternatives=(self.alt, replace(self.alt, tree=other)),
                        )
                    )
                self.assertFalse(self.out.exists())

    def test_invalid_review_inputs(self):
        for sites in [
            (),
            (replace(self.site, focus=(0, 0, 0)),),
            (replace(self.site, reason=" "),),
            (replace(self.site, block=replace(self.block, data=b"")),),
            (replace(self.site, block=replace(self.block, origin=(-1, 0, 0))),),
            (
                self.site,
                replace(self.site, block=replace(self.block, source=(2**63 + 1, 0, 0))),
            ),
        ]:
            with self.subTest(sites=sites):
                with self.assertRaises(ValueError):
                    self.save(*sites)
                self.assertFalse(self.out.exists())
