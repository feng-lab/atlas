"""Compare native fits against one another and the tree they started from."""

from collections import Counter, defaultdict
from itertools import combinations, pairwise

from .trace_spans import TracePath, span_record, validate_span_options
from .tracing import TracingSession


def _support(path, events, seeds):
    # Split wherever a direct correspondence starts or ends. Two partial
    # matches to opposite ends of a fit do not support its entire course.
    active = Counter()
    intervals = []
    for start, end in pairwise(sorted(events)):
        active.update(events[start])
        ids = sorted(i for i, count in active.items() if count)
        if intervals and intervals[-1]["trial_ids"] == ids:
            intervals[-1]["arc"][1] = end
            continue
        positions = sorted({seeds[i] for i in ids if i in seeds})
        intervals.append(
            {
                "arc": [start, end],
                "trial_ids": ids,
                "seed_xyz": [list(p) for p in positions],
            }
        )
    for interval in intervals:
        interval["xyz"] = path.at(interval["arc"])[:, :3].tolist()
    return intervals


def compare_trace_trials(
    session: TracingSession, trial_ids, *, tolerance, step, max_angle_degrees
):
    """Review selected native trials on the session's pinned branch and snapshot.

    Arclengths use project spacing and start at the first fitted node. The
    original parent is reported separately so the connecting edge cannot
    create a false match. Singleton chains and rejections have no spans.

    Each support interval lists this trial and its direct matches, with
    distinct requested seed positions (guided trials have no seed). These
    are geometric correspondences, not independent votes on cell identity.
    A reversed match describes traversal order alone. See match_trace_spans
    for sampling limitations and the meaning of the comparison settings.
    """
    ids = list(trial_ids)
    if (
        not ids
        or any(type(i) is not int or i <= 0 for i in ids)
        or len(set(ids)) != len(ids)
    ):
        raise ValueError("Select distinct positive trial IDs")
    options = {
        "tolerance": tolerance,
        "step": step,
        "max_angle_degrees": max_angle_degrees,
    }
    spacing = validate_span_options(session.config["spacing"], **options)
    tree = session.snapshot()
    trials, paths, seeds = {}, {}, {}
    events = defaultdict(lambda: defaultdict(Counter))
    for i in ids:
        trial = session.trial(i)
        if trial["snapshot_id"] != session.snapshot_id:
            raise ValueError(f"Trial {i} belongs to a different snapshot")
        result, params = trial["result"], trial["params"]
        parent = int(result["parent_index"]) if "parent_index" in result else None
        if parent is not None and not 0 <= parent < len(tree.xyzr):
            raise ValueError(f"Invalid original parent for trial {i}")
        trials[i] = {
            "id": i,
            "params": params,
            "parent_index": parent,
            "parent_xyzr": list(tree.xyzr[parent]) if parent is not None else None,
            "rejection": result.get("rejection"),
            "chain_nodes": len(result.get("chain", [])),
            "length": None,
            "support": [],
        }
        if result.get("rejection"):
            continue
        path = TracePath(session.trial_path(i, include_parent=False), spacing)
        paths[i] = path
        length = float(path.arc[-1])
        trials[i]["length"] = length
        if "seed" in params:
            seeds[i] = tuple(params["seed"])
        events[i][0.0][i] += 1
        events[i][length][i] -= 1

    pairs = []
    for i, j in combinations(paths, 2):
        spans = paths[i].matches(paths[j], **options)
        if not spans:
            continue
        records = [span_record(span, paths[i], paths[j]) for span in spans]
        pairs.append({"first_id": i, "second_id": j, "spans": records})
        for span in records:
            for source, other, arc in ((i, j, "first_arc"), (j, i, "second_arc")):
                lo, hi = sorted(span[arc])
                events[source][lo][other] += 1
                events[source][hi][other] -= 1
    for i, path in paths.items():
        trials[i]["support"] = _support(path, events[i], seeds)

    overlaps = []
    for index, nodes in enumerate(tree.paths()):
        branch = TracePath([tree.xyzr[k] for k in nodes], spacing)
        for i, path in paths.items():
            spans = path.matches(branch, **options)
            if spans:
                overlaps.append(
                    {
                        "trial_id": i,
                        "path_index": index,
                        "start": nodes[0],
                        "end": nodes[-1],
                        "spans": [span_record(span, path, branch) for span in spans],
                    }
                )
    return {
        "summary": {
            "spacing_xyz": spacing.tolist(),
            **{k: float(v) for k, v in options.items()},
            "trial_count": len(trials),
            "rejected_count": len(trials) - len(paths),
            "distinct_fitted_seed_count": len(set(seeds.values())),
            "matched_pair_count": len(pairs),
            "tree_overlap_count": len(overlaps),
        },
        "trials": list(trials.values()),
        "pairs": pairs,
        "tree_overlaps": overlaps,
    }
