# /// script
# requires-python = ">=3.12"
# dependencies = ["grpcio-tools>=1.56", "jsonschema>=4.18", "numpy", "scipy"]
# ///
"""Run saved-project commands with Python or use uv for live tracing."""

import sys
from pathlib import Path


def _library():
    # The portable distribution carries the tracing modules beside this file.
    scripts = Path(__file__).resolve().parent
    if (scripts / "atlas_agent" / "trace_cli.py").is_file():
        return scripts
    for root in scripts.parents:
        if (root / ".agents" / "skills" / "atlas-tracing" / "scripts") == scripts:
            return root / "python" / "atlas_agent" / "src"
    return scripts


library = _library()
if not (library / "atlas_agent" / "trace_cli.py").is_file():
    raise SystemExit(
        "Missing tracing library. Extract the full Atlas tracing skill archive."
    )
sys.path.insert(0, str(library))

if __name__ == "__main__":
    from atlas_agent.trace_cli import main

    raise SystemExit(main())
