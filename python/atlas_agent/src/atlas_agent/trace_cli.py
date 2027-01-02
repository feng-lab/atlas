"""Model-independent access to local Atlas tracing projects."""

import argparse
import json
import sqlite3
import sys
from importlib.resources import files
from pathlib import Path

from .trace_topology import inspect_topology
from .tracing import TracingSession


def _parser():
    parser = argparse.ArgumentParser(
        prog="atlas-trace",
        description="Work with a local Atlas neuron tracing project. Results are JSON.",
    )
    commands = parser.add_subparsers(dest="action", required=True)
    start = commands.add_parser(
        "start", help="Create a project from a local image and soma in Atlas"
    )
    start.add_argument("project", type=Path)
    start.add_argument("--image", type=Path, required=True)
    start.add_argument(
        "--soma", type=float, nargs=3, required=True, metavar=("X", "Y", "Z")
    )
    start.add_argument(
        "--radius", type=float, required=True, help="Soma radius in lateral voxels"
    )
    start.add_argument("--spacing", type=float, nargs=3, metavar=("DX", "DY", "DZ"))
    start.add_argument("--channel", type=int, default=0)
    start.add_argument("--time", type=int, default=0)

    def saved(action, description):
        sub = commands.add_parser(action, help=description)
        sub.add_argument("project", type=Path)
        sub.add_argument(
            "--branch", default="main", help="Saved working copy (default main)"
        )
        sub.add_argument(
            "--expect-snapshot", type=int, help="Fail if the branch head differs"
        )
        return sub

    saved("status", "List working copies and the selected branch's history")
    inspect = saved(
        "inspect", "Measure the complete saved tree, including disconnected components"
    )
    inspect.add_argument(
        "--summary", action="store_true", help="Return counts, bounds and lengths only"
    )
    support = saved(
        "support", "Review the whole saved tree against the full source in Atlas"
    )
    candidates = saved(
        "candidates", "Check for connected signal extending away from the whole tree"
    )
    for review in (support, candidates):
        review.add_argument(
            "--summary", action="store_true", help="Return aggregate evidence only"
        )
        review.add_argument(
            "--image", type=Path, help="Relocated copy of the same image"
        )
        review.add_argument(
            "--offset", type=float, required=True, help="Distance beyond radii"
        )
        review.add_argument("--width", type=float, required=True, help="Band width")
    candidates.add_argument(
        "--thresholds",
        type=float,
        nargs="+",
        required=True,
        help="Increasing raw signal levels",
    )
    candidates.add_argument(
        "--reach",
        type=float,
        required=True,
        help="Distance beyond radii where the distal band starts",
    )
    support.add_argument(
        "--threshold", type=float, required=True, help="Raw signal level"
    )
    support.add_argument(
        "--distances",
        type=float,
        nargs="+",
        required=True,
        help="Increasing positive endpoint distances in spacing units",
    )
    trials = saved("trials", "Read saved trials and review decisions")
    trials.add_argument(
        "--id", type=int, help="Include full native geometry for this trial"
    )
    saved("fork", "Create an independent working copy").add_argument("name")
    saved(
        "report", "Create an offline interactive map of the complete tree"
    ).add_argument("output", type=Path)
    saved("export", "Write the saved SWC to a new file").add_argument(
        "output", type=Path
    )
    return parser


def _live(args, session=None):
    try:
        import grpc

        from .scene_rpc import SceneClient
    except ImportError as exc:
        raise RuntimeError(
            "Live tracing requires grpcio-tools and its dependencies"
        ) from exc
    try:
        client = SceneClient(launch_if_missing=False)
        if session is not None:
            try:
                from .trace_candidates import inspect_trace_candidates
                from .trace_support import inspect_trace_support
            except ImportError as exc:
                raise RuntimeError("Image review requires NumPy and SciPy") from exc
            volume = session.read_volume(client, image=args.image).as_numpy()
            graph = session.snapshot()
            options = {
                "spacing_xyz": session.config["spacing"],
                "offset": args.offset,
                "width": args.width,
            }
            if args.action == "candidates":
                report = inspect_trace_candidates(
                    volume,
                    graph,
                    **options,
                    thresholds=args.thresholds,
                    reach=args.reach,
                )
                report["source"] = session.config["source"]
                if args.summary:
                    for level in report["levels"]:
                        del level["groups"]
            else:
                report = inspect_trace_support(
                    volume,
                    graph,
                    **options,
                    threshold=args.threshold,
                    distances=args.distances,
                )
                if args.summary:
                    del report["exits"], report["endpoints"]
            return _identity(session) | report
        return _identity(
            TracingSession.create(
                args.project,
                client=client,
                image=args.image,
                soma=args.soma,
                radius=args.radius,
                spacing=args.spacing,
                channel=args.channel,
                time=args.time,
            )
        )
    except grpc.RpcError as exc:
        raise RuntimeError(exc.details()) from exc


def _identity(session):
    return {"branch": session.branch, "snapshot_id": session.snapshot_id}


def _report(session, path):
    graph = session.snapshot()
    topology = inspect_topology(graph, spacing_xyz=session.config["spacing"])
    data = _identity(session) | {
        "summary": topology["summary"],
        "xyzr": graph.xyzr,
        "parents": graph.parents,
        "roots": [component["root"] for component in topology["components"]],
        "forks": [node["index"] for node in topology["forks"]],
        "tips": [node["index"] for node in topology["tips"]],
    }
    template = files(__package__).joinpath("trace_map.html").read_text(encoding="utf-8")
    # A branch name can contain arbitrary text, including an HTML closing tag.
    payload = json.dumps(data, allow_nan=False, separators=(",", ":")).replace(
        "<", r"\u003c"
    )
    with path.open("x", encoding="utf-8") as out:
        out.write(template.replace("/*ATLAS_TRACE*/", payload))


def _run(args):
    if args.action == "start":
        return _live(args)
    if not (args.project / "tracing.sqlite3").is_file():
        raise ValueError(f"No saved Atlas tracing project in {args.project}")
    session = TracingSession.open(args.project, branch=args.branch)
    if args.expect_snapshot is not None and session.snapshot_id != args.expect_snapshot:
        raise ValueError(
            f"Expected snapshot {args.expect_snapshot}, found {session.snapshot_id}"
        )
    if args.action in {"support", "candidates"}:
        return _live(args, session)
    info = _identity(session)
    if args.action == "status":
        return info | {"branches": session.branches(), "history": session.history()}
    if args.action == "fork":
        return _identity(session.fork(args.name))
    if args.action == "report":
        _report(session, args.output)
        return info | {"file": str(args.output)}
    if args.action == "export":
        session.export(args.output)
        return info | {"file": str(args.output)}
    if args.action == "inspect":
        report = inspect_topology(
            session.snapshot(), spacing_xyz=session.config["spacing"]
        )
        return info | ({"summary": report["summary"]} if args.summary else report)
    if args.action == "trials":
        reviews = session.decisions()
        if args.id is not None:
            return info | {
                "trial": session.trial(args.id),
                "decisions": [r for r in reviews if r["trial_id"] == args.id],
            }
        trials = [
            {
                "id": t["id"],
                "snapshot_id": t["snapshot_id"],
                "params": t["params"],
                "chain_nodes": len(t["result"].get("chain", ())),
                "rejection": t["result"].get("rejection"),
            }
            for t in session.trials()
        ]
        return info | {"trials": trials, "decisions": reviews}
    raise AssertionError(args.action)


def main(argv=None) -> int:
    args = _parser().parse_args(argv)
    try:
        result = _run(args)
        print(json.dumps(result, allow_nan=False))
    except (KeyError, OSError, RuntimeError, ValueError, sqlite3.Error) as exc:
        print(f"atlas-trace: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
