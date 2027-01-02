"""Run the repository and distributed skill with the standard library alone."""

import json
import os
import subprocess
import sys
import tomllib
import unittest
from pathlib import Path
from zipfile import ZipFile

if __package__:
    from . import test_tracing_session as fixtures
else:
    import test_tracing_session as fixtures


class TracingSkillTest(unittest.TestCase):
    def test_portable_inspection_and_export(self):
        fixtures.TracingSessionTest.setUpClass()
        fixture = fixtures.TracingSessionTest()
        self.addCleanup(fixture.doCleanups)
        fixture.setUp()
        fixture.image.unlink()
        project = fixture.project
        database = project / "tracing.sqlite3"
        original = database.read_bytes()
        root = Path(__file__).resolve().parents[3]

        def run(*args):
            result = subprocess.run(
                [sys.executable, "-B", "-S", *args],
                cwd=project,
                check=False,
                env={
                    k: os.environ[k]
                    for k in ("PATH", "SYSTEMROOT", "TEMP", "TMP")
                    if k in os.environ
                },
                capture_output=True,
                text=True,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            return result.stdout

        script = Path("atlas-tracing/scripts/atlas_trace.py")
        args = ("inspect", project, "--summary")
        local = json.loads(run(root / ".agents/skills" / script, *args))
        self.assertEqual(local["summary"]["isolated_root_count"], 1)
        archive = project / "tracing.zip"
        run(root / "util/build_tracing_skill.py", archive)
        with ZipFile(archive) as bundle:
            names = set(bundle.namelist())
            self.assertIn("atlas-tracing/SKILL.md", names)
            header = bundle.read(script.as_posix()).decode().split("# ///", 2)[1]
            metadata = tomllib.loads(
                "\n".join(line.removeprefix("# ") for line in header.splitlines()[1:])
            )
            self.assertTrue(
                any(dep.startswith("jsonschema") for dep in metadata["dependencies"])
            )
            for name in (
                "scene_rpc",
                "tracing",
                "trace_cli",
                "trace_topology",
                "trace_support",
                "trace_candidates",
                "trace_compare",
                "trace_trials",
                "trace_views",
                "trace_render",
                "trace_depth",
            ):
                self.assertIn(f"atlas-tracing/scripts/atlas_agent/{name}.py", names)
            self.assertFalse(any(Path(n).name.startswith("chat_") for n in names))
            bundle.extractall(project)
        portable = project / script
        self.assertEqual(json.loads(run(portable, *args)), local)
        output = project / "result.swc"
        run(portable, "export", project, output)
        self.assertIn("1 1 1.0 2.0 3.0 2.0 -1", output.read_text())
        self.assertEqual(database.read_bytes(), original)
