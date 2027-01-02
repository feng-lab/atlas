import os
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

from atlas_agent.trace_report import write_report


class TraceReportTest(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path = Path(temp.name) / "review.html"
        self.source = {"label": "Source", "reason": "Signal only", "png": b"xy"}
        self.fit = {
            "label": "Recommended",
            "reason": "Continuous",
            "png": b"xz",
            "swc": "fit-1.swc",
        }
        self.panel = {
            "title": "Front",
            "note": "Full volume",
            "images": [self.source, self.fit],
        }

    def write(self, *panels, title="A trace", summary="Review"):
        write_report(self.path, title=title, summary=summary, panels=panels)

    def test_independent_views_with_registered_images_and_downloads(self):
        side = dict(
            self.panel,
            title="Side",
            images=[
                self.source,
                self.fit,
                {
                    "label": "Alternative",
                    "reason": "Uncertain",
                    "png": b"yz",
                    "swc": "other.v2.swc",
                },
            ],
        )
        self.write(self.panel, side)
        page = self.path.read_text(encoding="utf-8")
        self.assertEqual(page.count('src="data:image/png;base64,'), 5)
        self.assertEqual(page.count("base64,eHk="), 2)
        self.assertIn("base64,eXo=", page)
        self.assertIn('href="other.v2.swc" download', page)
        self.assertIn("Uncertain", page)
        self.assertIn('name="view0" id="v0-1" checked', page)
        self.assertIn('name="view1" id="v1-1" checked', page)
        self.assertIn("#v1-2:checked ~ div .v2", page)
        self.assertNotIn("<script", page)
        if os.name == "posix":
            self.assertEqual(self.path.stat().st_mode & 0o077, 0)
        with self.assertRaises(FileExistsError):
            self.write(self.panel)
        self.assertEqual(self.path.read_text(encoding="utf-8"), page)

    def test_text_is_escaped_even_in_attributes(self):
        unsafe = '"</script><img src=x>&'
        self.panel.update(title=unsafe, note=unsafe)
        self.fit.update(label=unsafe, reason=unsafe)
        self.write(self.panel, title=unsafe, summary=unsafe)
        page = self.path.read_text(encoding="utf-8")
        self.assertNotIn("</script>", page)
        self.assertIn('alt="&quot;&lt;/script&gt;&lt;img src=x&gt;&amp;"', page)
        self.assertEqual(page.count("&lt;/script&gt;"), 8)

    def test_rejects_invalid_panels_and_links_before_creation(self):
        for panels in ([], [dict(self.panel, images=[self.source])]):
            with self.assertRaises(ValueError):
                self.write(*panels)
        for name in (
            "",
            "bad.png",
            "../x.swc",
            r"..\x.swc",
            "/x.swc",
            'x".swc',
            "https://host/a.swc",
        ):
            with self.subTest(name=name), self.assertRaises(ValueError):
                self.fit["swc"] = name
                self.write(self.panel)
        self.assertFalse(self.path.exists())
