import base64
import hashlib
import json
import re
import runpy
import unittest
from dataclasses import replace
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
from unittest.mock import Mock

from atlas_agent.scene_rpc import SceneClient, _compile_proto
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
            cls.pb = SimpleNamespace(**runpy.run_path(str(Path(temp) / "scene_pb2.py")))

    def tree(self, parent):
        tree = self.pb.TraceTree(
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
        self.out = Path(self.enterContext(TemporaryDirectory())) / "review"
        self.tree_a = self.tree(2)
        self.tree_b = self.tree(3)
        self.image_id = 2**63 + 1
        self.client = Mock(spec=SceneClient)
        self.client.trace_inspect_layers.side_effect = self.capture
        self.alt = TraceAlternative("Other parent", "Weaker bridge", self.tree_b)
        self.site = TraceReviewSite(
            "Join", "Continuous shaft", (2, 0, 1), (7, 4, 3), (self.alt,)
        )

    def capture(self, *, save_layer, image_id, channel, time, slab_radius, **kwargs):
        number = self.client.trace_inspect_layers.call_count
        for name in ("xy", "xz", "yz"):
            save_layer(name, name.encode())
            save_layer(name + "_overlay", f"{name}-{number}".encode())
        return self.pb.TraceInspection(
            source={"image_id": image_id, "channel": channel, "time": time},
            center={"x": 7, "y": 4, "z": 3},
            origin={"x": 5, "y": 4, "z": 2},
            size={"x": 5, "y": 1, "z": 3},
            spacing={"x": 1, "y": 1, "z": 2},
            slab_radius=dict(zip("xyz", slab_radius, strict=True)),
            window={"low": 2, "high": 20},
        )

    def save(self, *sites, **options):
        export_trace_review(
            self.out,
            client=self.client,
            image_id=self.image_id,
            channel=1,
            time=2,
            source="</script><img>",
            recommended=self.tree_a,
            sites=sites,
            **options,
        )

    def test_complete_alternatives_and_registered_atlas_pngs(self):
        self.save(self.site, replace(self.site, alternatives=(), slab_radius=(0, 0, 0)))
        page = (self.out / "index.html").read_text()
        self.assertNotIn("</script><img>", page)
        self.assertNotIn("<canvas", page)
        self.assertNotIn("<script", page)
        self.assertIn("Continuous shaft", page)
        self.assertIn("Weaker bridge", page)
        self.assertIn("Join · XY", page)
        self.assertIn("Z 3–3", page)
        self.assertEqual(
            [
                base64.b64decode(v)
                for v in re.findall(r'data:image/png;base64,([^"]+)', page)
            ],
            [
                f"{plane}{suffix}".encode()
                for choices in (("", "-1", "-2"), ("", "-3"))
                for plane in ("xy", "xz", "yz")
                for suffix in choices
            ],
        )
        self.client.trace_voxels.assert_not_called()
        first, other, second = self.client.trace_inspect_layers.call_args_list
        request = first.kwargs
        self.assertEqual(request["image_id"], self.image_id)
        self.assertEqual((request["channel"], request["time"]), (1, 2))
        self.assertEqual(request["center"], self.site.focus)
        self.assertEqual(request["radius"], self.site.radius)
        self.assertEqual(request["slab_radius"], self.site.radius)
        self.assertIsNone(request["window"])
        self.assertEqual(other.kwargs["window"], (2, 20))
        self.assertEqual(second.kwargs["slab_radius"], (0, 0, 0))
        self.assertEqual(request["nodes"][:2], [((2, 4, 3), None), ((20, 4, 3), 0)])
        self.assertEqual(request["nodes"][-1], ((8, 4, 3), 2))
        self.assertEqual(other.kwargs["nodes"][-1], ((8, 4, 3), 3))

        report = json.loads((self.out / "review.json").read_text())
        self.assertEqual(report["image_id"], str(self.image_id))
        self.assertEqual(report["source"], "</script><img>")
        self.assertEqual(report["sites"][1]["alternatives"], [])
        site = report["sites"][0]
        self.assertEqual(site["origin"], [5, 4, 2])
        self.assertEqual(site["size"], [5, 1, 3])
        self.assertEqual(site["window"], [2, 20])
        self.assertEqual(
            site["source_png_sha256"]["xy"], hashlib.sha256(b"xy").hexdigest()
        )
        self.assertNotIn("data", site)
        for i, record in enumerate([report["recommended"], site["alternatives"][0]]):
            self.assertIn(f'href="{record["file"]}"', page)
            raw = (self.out / record["file"]).read_bytes()
            self.assertEqual(hashlib.sha256(raw).hexdigest(), record["sha256"])
            self.assertEqual(int(raw.splitlines()[-1].split()[-1]), 3 + i)
        with self.assertRaises(FileExistsError):
            self.save(self.site)
        self.assertEqual((self.out / "index.html").read_text(), page)

    def test_reference_is_distinct_from_local_choices(self):
        reference = self.tree(3)
        reference.nodes[0].point.position.x = 1
        self.save(
            replace(self.site, alternatives=()), reference=reference, window=(2, 20)
        )
        page = (self.out / "index.html").read_text()
        self.assertIn('href="reference.swc"', page)
        report = json.loads((self.out / "review.json").read_text())
        self.assertEqual(report["reference"]["file"], "reference.swc")
        self.assertFalse(report["sites"][0]["alternatives"])
        first, compare = self.client.trace_inspect_layers.call_args_list
        self.assertEqual(first.kwargs["window"], (2, 20))
        self.assertEqual(compare.kwargs["nodes"][0], ((1, 4, 3), None))

    def test_unregistered_capture_cannot_publish_a_review(self):
        for mismatch in ("bounds", "spacing", "source"):

            def change(*, mismatch=mismatch, **kwargs):
                if self.client.trace_inspect_layers.call_count == 1:
                    return self.capture(**kwargs)
                if mismatch == "source":
                    save = kwargs["save_layer"]
                    kwargs["save_layer"] = lambda key, data: save(
                        key, b"changed" if key == "yz" else data
                    )
                views = self.capture(**kwargs)
                if mismatch == "bounds":
                    views.origin.x += 1
                elif mismatch == "spacing":
                    views.spacing.z += 1
                return views

            self.client.trace_inspect_layers.reset_mock()
            self.client.trace_inspect_layers.side_effect = change
            with self.subTest(mismatch=mismatch):
                with self.assertRaisesRegex(ValueError, "changed"):
                    self.save(self.site)
                self.assertFalse(self.out.exists())

    def test_no_partial_or_unrelated_changes(self):
        for message, alter in [
            ("complete", lambda t: t.nodes.pop()),
            ("outside", lambda t: setattr(t.nodes[0].point, "radius", 2)),
            ("outside", lambda t: setattr(t.nodes[-1].point.position, "x", 9.5)),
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
            (replace(self.site, focus=(-1, 4, 3)),),
            (replace(self.site, reason=" "),),
            (replace(self.site, radius=(1, 1)),),
            (replace(self.site, radius=(-1, 0, 1)),),
            (replace(self.site, slab_radius=(3, 0, 1)),),
            (replace(self.site, focus=(7, 4, 3.5)),),
        ]:
            with self.subTest(sites=sites):
                with self.assertRaises(ValueError):
                    self.save(*sites)
                self.assertFalse(self.out.exists())
        self.client.trace_inspect_layers.assert_not_called()
