"""Model-independent access to local Atlas tracing projects."""

import argparse
import json
import sqlite3
import sys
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
    depth = saved("depth", "Find competing source peaks near XY projection points")
    depth.add_argument(
        "--point",
        type=float,
        nargs=2,
        action="append",
        required=True,
        metavar=("X", "Y"),
        help="Absolute voxel coordinates, repeat for more points",
    )
    depth.add_argument(
        "--radius", type=float, required=True, help="Search radius in XY voxels"
    )
    depth.add_argument(
        "--threshold", type=float, required=True, help="Exclusive raw intensity cutoff"
    )
    views = saved("views", "Export source and saved trace overlay PNGs on three planes")
    views.add_argument("output", type=Path, help="New directory for PNG views")
    views.add_argument("--center", type=int, nargs=3, metavar=("X", "Y", "Z"))
    views.add_argument(
        "--radius",
        type=int,
        nargs=3,
        metavar=("RX", "RY", "RZ"),
        help="View half widths in voxels",
    )
    views.add_argument(
        "--slab-radius",
        type=int,
        nargs=3,
        metavar=("SX", "SY", "SZ"),
        help="Half thickness along each omitted axis",
    )
    views.add_argument("--window", type=float, nargs=2, metavar=("LOW", "HIGH"))
    views.add_argument(
        "--trial", type=int, help="Overlay one current trial and any parent bridge"
    )
    render = saved("render", "Render paired 3D views in a private Atlas process")
    render.add_argument(
        "output", type=Path, help="New directory for views and native animation"
    )
    report = saved(
        "report", "Create a self-contained HTML comparison from Atlas 3D captures"
    )
    report.add_argument("output", type=Path, help="New HTML file")
    report.add_argument("--reason", default="", help="Evidence for the selected tree")
    report.add_argument(
        "--alternative",
        nargs=2,
        metavar=("BRANCH", "REASON"),
        action="append",
        help="Compare another saved branch at these same cameras",
    )
    for view in (render, report):
        view.add_argument(
            "--atlas", type=Path, help="Atlas executable, app or installation directory"
        )
        view.add_argument("--image", type=Path, help="Relocated project image")
        view.add_argument(
            "--center",
            type=float,
            nargs=3,
            metavar=("X", "Y", "Z"),
            help="Target voxel, default image center",
        )
        view.add_argument(
            "--span",
            type=float,
            help="Vertical field at the target in project spacing units",
        )
        view.add_argument(
            "--direction",
            type=float,
            nargs=3,
            action="append",
            metavar=("DX", "DY", "DZ"),
            help="Eye to target in physical axes, repeat for more views",
        )
        view.add_argument("--up", type=float, nargs=3, metavar=("X", "Y", "Z"))
        view.add_argument(
            "--size",
            type=int,
            nargs=2,
            default=(1024, 1024),
            metavar=("WIDTH", "HEIGHT"),
        )
        view.add_argument("--window", type=float, nargs=2, metavar=("LOW", "HIGH"))
        view.add_argument("--mode", choices=("mip", "dvr"), default="mip")
        view.add_argument(
            "--sampling-rate", type=float, help="Override the Atlas ray sampling rate"
        )
        view.add_argument("--style", choices=("line", "tube", "sphere"), default="line")
        view.add_argument(
            "--depth-tested",
            action="store_true",
            help="Allow volume occlusion of geometry",
        )
    render.add_argument(
        "--trial", type=int, help="Include a saved fit on this snapshot"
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
    compare = saved("compare", "Compare two saved trees in the same project")
    compare.add_argument("other", help="Second branch name")
    compare.add_argument("--expect-other-snapshot", type=int)
    fits = saved("compare-trials", "Compare selected native fits and host overlaps")
    fits.add_argument("ids", type=int, nargs="+")
    for cmd in (compare, fits):
        cmd.add_argument(
            "--tolerance",
            type=float,
            required=True,
            help="Maximum separation in spacing units",
        )
        cmd.add_argument(
            "--step", type=float, required=True, help="Sample pitch in spacing units"
        )
        cmd.add_argument(
            "--max-angle",
            type=float,
            required=True,
            help="Maximum local angle in degrees after alignment",
        )
        cmd.add_argument("--summary", action="store_true")

    seeds = saved("seeds", "Save native trials without editing the tree")
    inputs = seeds.add_mutually_exclusive_group(required=True)
    inputs.add_argument(
        "--seed", type=float, nargs=3, action="append", metavar=("X", "Y", "Z")
    )
    inputs.add_argument(
        "--candidates", type=Path, help="Full candidates JSON for this snapshot"
    )
    seeds.add_argument(
        "--threshold", type=float, help="Raw level to select from --candidates"
    )
    seeds.add_argument(
        "--groups",
        type=int,
        nargs="+",
        help="Restrict to specific groups at this level",
    )
    seeds.add_argument(
        "--independent", action="store_true", help="Trace without host constraints"
    )
    seeds.add_argument("--seed-relative", action="store_true")
    seeds.add_argument("--fit-scales", type=float, nargs="+")
    seeds.add_argument(
        "--radii", type=float, nargs="+", help="Initial radii in lateral voxels"
    )
    seeds.add_argument("--dense", action="store_true", help="Keep native samples")
    seeds.add_argument(
        "--batch-size",
        type=int,
        default=1,
        help="Seeds per RPC and saved batch (default 1)",
    )
    repeat = saved("repeat", "Refit a previous independent seed on this checkpoint")
    repeat.add_argument("id", type=int, help="Original trial ID")
    repeat.add_argument("--from-branch", help="Branch containing the original trial")
    guide = saved("guide", "Save a guided extension trial from a chosen parent")
    guide.add_argument(
        "--target", type=float, required=True, nargs=3, metavar=("X", "Y", "Z")
    )
    guide.add_argument(
        "--via",
        type=float,
        action="append",
        nargs=3,
        metavar=("X", "Y", "Z"),
        help="Intermediate landmark before the target, repeat in order with --method smart_pinned",
    )
    guide.add_argument("--radius", type=float, required=True)
    guide.add_argument(
        "--method", choices=("smart", "smart_pinned", "plain"), default="smart"
    )
    review = saved("review", "Record a decision without editing the tree")
    review.add_argument("--decision", choices=("deferred", "rejected"), required=True)
    accept = saved("accept", "Replay and accept a native proposal")
    accept.add_argument("--as-branch", help="New branch name for an independent fit")
    accept.add_argument("--allow-disconnected", action="store_true")
    attach = saved("attach", "Append a reviewed interval of an independent trial")
    attach.add_argument(
        "--nodes",
        type=int,
        nargs=2,
        required=True,
        metavar=("FIRST", "LAST"),
        help="Inclusive zero-based chain indices in attachment order",
    )
    weak = saved("weak", "Locate weak edges in the complete saved tree")
    weak.add_argument("--threshold", type=float, required=True)
    bridge = saved("bridge", "Check the image between a tree node and a trial node")
    bridge.add_argument("id", type=int, help="Trial ID")
    bridge.add_argument(
        "--node", type=int, required=True, help="Zero-based trial chain index"
    )
    bridge.add_argument(
        "--radius", type=float, required=True, help="Search radius in spacing units"
    )
    for cmd in (guide, attach, bridge):
        cmd.add_argument(
            "--parent", type=int, required=True, help="Zero-based node in pinned host"
        )
    for cmd in (accept, attach, review):
        cmd.add_argument("id", type=int, help="Saved trial ID")
        cmd.add_argument("--reason", required=True)
        cmd.add_argument(
            "--evidence", type=Path, help="Local JSON to store with this decision"
        )
    load = saved(
        "import", "Import a native-coordinate SWC as a new branch through Atlas"
    )
    load.add_argument("swc", type=Path)
    load.add_argument("--as-branch", required=True)
    for cmd in (seeds, repeat, guide, accept, attach, load, weak, bridge, views, depth):
        cmd.add_argument("--image", type=Path, help="Relocated copy of the same image")
    fork = saved("fork", "Create an independent working copy")
    fork.add_argument("name")
    fork.add_argument(
        "--from-snapshot",
        type=int,
        help="Start from an earlier checkpoint in this branch's history",
    )
    saved("export", "Write the saved SWC to a new file").add_argument(
        "output", type=Path
    )
    return parser


def _compare(args, session):
    try:
        from .trace_compare import compare_trace_trees
        from .trace_trials import compare_trace_trials
    except ImportError as exc:
        raise RuntimeError("Comparison requires NumPy and SciPy") from exc
    options = {
        "tolerance": args.tolerance,
        "step": args.step,
        "max_angle_degrees": args.max_angle,
    }
    info = _identity(session)
    if args.action == "compare-trials":
        report = compare_trace_trials(session, args.ids, **options)
    else:
        other = TracingSession.open(args.project, branch=args.other)
        if (
            args.expect_other_snapshot is not None
            and other.snapshot_id != args.expect_other_snapshot
        ):
            raise ValueError(
                f"Expected second snapshot {args.expect_other_snapshot}, found {other.snapshot_id}"
            )
        info["other"] = _identity(other)
        report = compare_trace_trees(
            session.snapshot(),
            other.snapshot(),
            spacing_xyz=session.config["spacing"],
            **options,
        )
    return info | ({"summary": report["summary"]} if args.summary else report)


def _seeds(args, session):
    if args.seed:
        if args.threshold is not None or args.groups is not None:
            raise ValueError("Use --threshold and --groups only with --candidates")
        return args.seed
    try:
        from .trace_candidates import candidate_seeds
    except ImportError as exc:
        raise RuntimeError("Candidate selection requires NumPy and SciPy") from exc
    return candidate_seeds(
        session,
        json.loads(args.candidates.read_text(encoding="utf-8")),
        threshold=args.threshold,
        groups=args.groups,
    )


def _decision(args):
    return {
        "reason": args.reason,
        "evidence": (
            json.loads(args.evidence.read_text(encoding="utf-8"))
            if args.evidence
            else None
        ),
    }


def _work(args, session, client):
    if args.action in ("seeds", "guide", "repeat"):
        with session._preview_session(client, image=args.image) as host:
            if args.action == "repeat":
                trial, identical = host.repeat_seed(
                    args.id, from_branch=args.from_branch
                )
                return _identity(host) | {
                    "original_id": args.id,
                    "identical": identical,
                    "trial": _trial_summary(trial),
                }
            if args.action == "guide":
                trial = host.trace_to(
                    parent_index=args.parent,
                    target=args.target,
                    via=args.via or (),
                    radius=args.radius,
                    method=args.method,
                )
                trials = [trial]
            else:
                trials = host.explore_seeds(
                    _seeds(args, host),
                    independent=args.independent,
                    seed_relative=args.seed_relative,
                    fit_scales=args.fit_scales,
                    seed_radii=args.radii,
                    dense_output=args.dense,
                    batch_size=args.batch_size,
                )
            return _identity(host) | {"trials": [_trial_summary(t) for t in trials]}
    if args.action == "import":
        with session._preview_session(client, image=args.image) as host:
            return _identity(host.import_swc(args.swc, name=args.as_branch))
    session.connect(client, image=args.image)
    if args.action == "attach":
        session.attach_trial(
            args.id,
            parent_index=args.parent,
            first=args.nodes[0],
            last=args.nodes[1],
            **_decision(args),
        )
    elif args.action == "accept":
        session = session.accept(
            args.id,
            as_branch=args.as_branch,
            allow_disconnected=args.allow_disconnected,
            **_decision(args),
        )
    else:
        raise AssertionError(args.action)
    return _identity(session) | {"trial_id": args.id}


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
        if args.action == "views":
            from .trace_views import export_trace_views

            return export_trace_views(
                args.output,
                session,
                client,
                image=args.image,
                center=args.center,
                radius=args.radius,
                slab_radius=args.slab_radius,
                window=args.window,
                trial_id=args.trial,
            )
        if args.action == "depth":
            try:
                from .trace_depth import inspect_project_depth
            except ImportError as exc:
                raise RuntimeError("Depth inspection requires NumPy") from exc
            report = inspect_project_depth(
                session,
                client,
                args.point,
                radius=args.radius,
                threshold=args.threshold,
                image=args.image,
            )
            return _identity(session) | {"source": session.config["source"]} | report
        if session is not None and args.action not in (
            "support",
            "candidates",
            "weak",
            "bridge",
        ):
            return _work(args, session, client)
        if session is not None:
            try:
                from .trace_candidates import inspect_trace_candidates
                from .trace_connection import inspect_trial_connection
                from .trace_sections import inspect_weak_edges
                from .trace_support import inspect_trace_support
            except ImportError as exc:
                raise RuntimeError("Image review requires NumPy and SciPy") from exc
            if args.action == "bridge":
                return _identity(session) | inspect_trial_connection(
                    session,
                    client,
                    args.id,
                    parent_index=args.parent,
                    node_index=args.node,
                    radius=args.radius,
                    image=args.image,
                )
            volume = session.read_volume(client, image=args.image).as_numpy()
            graph = session.snapshot()
            if args.action == "weak":
                return _identity(session) | inspect_weak_edges(
                    volume, graph, threshold=args.threshold
                )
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
                report["snapshot_sha256"] = session.snapshot_digest()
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


def _trial_summary(t):
    return {
        "id": t["id"],
        "snapshot_id": t["snapshot_id"],
        "params": t["params"],
        "chain_nodes": len(t["result"].get("chain", ())),
        "rejection": t["result"].get("rejection"),
    }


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
    if args.action in {"guide", "attach", "bridge"} and args.expect_snapshot is None:
        raise ValueError("Pin the parent with --expect-snapshot")
    if args.action == "guide" and args.via and args.method != "smart_pinned":
        raise ValueError("--via requires --method smart_pinned")
    if args.action in {"compare", "compare-trials"}:
        return _compare(args, session)
    if args.action in {"render", "report"}:
        from .trace_render import render_views

        return render_views(session, args)
    if args.action == "review":
        session.review(args.id, decision=args.decision, **_decision(args))
        return _identity(session) | {"trial_id": args.id, "decision": args.decision}
    if args.action in {
        "support",
        "candidates",
        "weak",
        "bridge",
        "views",
        "depth",
        "seeds",
        "repeat",
        "guide",
        "accept",
        "attach",
        "import",
    }:
        return _live(args, session)
    info = _identity(session)
    if args.action == "status":
        return info | {"branches": session.branches(), "history": session.history()}
    if args.action == "fork":
        return _identity(session.fork(args.name, from_snapshot=args.from_snapshot))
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
        trials = [_trial_summary(t) for t in session.trials()]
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
