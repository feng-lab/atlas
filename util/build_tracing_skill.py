"""Package a local tracing skill from the same Python sources used in Atlas."""

import argparse
from pathlib import Path
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo

ROOT = Path(__file__).resolve().parents[1]
SKILL = ROOT / ".agents" / "skills" / "atlas-tracing"
LIB = ROOT / "python" / "atlas_agent" / "src" / "atlas_agent"


def build(destination: Path) -> None:
    """Include only skill resources and tracing code, never projects or caches."""
    resources = {
        "SKILL.md": SKILL / "SKILL.md",
        "scripts/atlas_trace.py": SKILL / "scripts/atlas_trace.py",
        "references/live.md": SKILL / "references/live.md",
    }
    modules = [
        LIB / name
        for name in ("__init__.py", "discovery.py", "scene_rpc.py", "tracing.py")
    ]
    modules.extend(LIB.glob("trace_*.py"))
    modules.extend(LIB.glob("trace_*.html"))
    resources.update({f"scripts/atlas_agent/{path.name}": path for path in modules})
    with ZipFile(destination, "x") as package:
        for name, path in sorted(resources.items()):
            info = ZipInfo(f"atlas-tracing/{name}")
            info.create_system = 3
            info.external_attr = 0o100644 << 16
            package.writestr(info, path.read_bytes(), compress_type=ZIP_DEFLATED)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("destination", type=Path, help="New skill ZIP file")
    build(parser.parse_args().destination)
