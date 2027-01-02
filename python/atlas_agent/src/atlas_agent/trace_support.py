"""Read-only image evidence for a complete saved arbor."""

from dataclasses import asdict

import numpy as np

from .trace_exits import _scan_trace_exits
from .trace_sections import _trilinear
from .trace_topology import inspect_topology
from .tracing import TraceSnapshot


def _profile(volume, path, spacing, distances):
    """Walk inward on the polyline and outward on the last distinct edge."""
    vectors = np.diff(path, axis=0)
    lengths = np.hypot.reduce(vectors * spacing, axis=1)
    distinct = lengths > 0
    lengths = lengths[distinct]
    arc = np.r_[0.0, lengths.cumsum()]
    points = path[np.r_[True, distinct]]
    positions = np.full((len(distances), 3), np.nan)
    inward = (distances <= 0) & (-distances <= arc[-1])
    for axis in range(3):
        positions[inward, axis] = np.interp(-distances[inward], arc, points[:, axis])
    if lengths.size:
        outward = distances > 0
        direction = (points[0] - points[1]) / lengths[0]
        positions[outward] = points[0] + distances[outward, None] * direction

    with np.errstate(invalid="ignore"):
        intensities = _trilinear(volume, positions)
    samples = []
    for d, xyz, value in zip(distances, positions, intensities):
        reason = None
        if not np.isfinite(xyz).all():
            reason = "past_path" if d < 0 else "no_direction"
        elif np.any(xyz < 0) or np.any(xyz > np.array(volume.shape[::-1]) - 1):
            reason = "outside_image"
        elif not np.isfinite(value):
            reason = "missing_signal"
        samples.append(
            {
                "distance": float(d),
                "xyz": xyz.tolist() if np.isfinite(xyz).all() else None,
                "intensity": None if reason else float(value),
                "unavailable": reason,
            }
        )
    return samples


def _arbor_inputs(volume_zyx, snapshot, spacing_xyz, outer_radius):
    topology = inspect_topology(snapshot, spacing_xyz=spacing_xyz)
    spacing = np.array(topology["summary"]["spacing_xyz"])
    if spacing[0] != spacing[1]:
        raise ValueError("Atlas radii need equal X and Y spacing")
    volume = np.asarray(volume_zyx)
    if volume.ndim != 3 or not volume.size or volume.dtype.kind not in "iuf":
        raise ValueError("Expected a nonempty real numeric 3D array")
    nodes = np.array(snapshot.xyzr, dtype=float)
    nodes[:, 3] *= spacing[0]

    def paths():
        for path in snapshot.paths():
            # The sweep from a node to itself is its ball, including a lone soma.
            yield nodes[list(path if len(path) > 1 else path * 2)]

    # Each axis bound of the expanded balls is linear along an edge.
    pad = (nodes[:, 3:] + outer_radius) / spacing
    clipped = (nodes[:, :3] - pad < 0) | (
        nodes[:, :3] + pad > np.array(volume.shape[::-1]) - 1
    )
    return volume, topology, spacing, nodes, paths(), bool(clipped.any())


def inspect_trace_support(
    volume_zyx,
    snapshot: TraceSnapshot,
    *,
    spacing_xyz,
    threshold,
    offset,
    width,
    distances,
):
    """Review the full source and all components together, without editing.

    Use the original ZYX channel and time point with origin zero. Atlas radii
    are in lateral voxels. Supply equal lateral spacing, and offset, width
    and strictly increasing positive distances in spacing units. A negative
    sample follows the terminal path inward to at most its first fork or
    root. A positive sample extends the last edge straight outward. Curved
    continuations and other fibers require separate inspection.
    """
    volume, topology, spacing, nodes, paths, clipped = _arbor_inputs(
        volume_zyx, snapshot, spacing_xyz, float(offset) + float(width)
    )
    steps = np.asarray(distances, dtype=float)
    if (
        steps.ndim != 1
        or not steps.size
        or not np.isfinite(steps).all()
        or steps[0] <= 0
        or np.any(np.diff(steps) <= 0)
    ):
        raise ValueError("Expected increasing finite positive sample distances")
    signed = np.r_[-steps[::-1], 0.0, steps]
    exits, supported = _scan_trace_exits(
        volume,
        paths,
        origin_xyz=(0, 0, 0),
        spacing_xyz=spacing,
        threshold=threshold,
        offset=offset,
        width=width,
    )
    forks = {node["index"] for node in topology["forks"]}
    ends = []
    for path_index, path in enumerate(snapshot.paths()):
        # Rooted seed traces can have a terminal at either end.
        orientations = []
        start, end = path[0], path[-1]
        if len(path) == 1:
            orientations.append(("isolated", path))
        else:
            if snapshot.parents[start] is None and start not in forks:
                orientations.append(("root", path))
            if end not in forks:
                orientations.append(("tip", path[::-1]))
        for role, ordered in orientations:
            ends.append(
                {
                    "index": ordered[0],
                    "role": role,
                    "path": path_index,
                    "xyzr": list(snapshot.xyzr[ordered[0]]),
                    "samples": _profile(
                        volume, nodes[list(ordered), :3], spacing, signed
                    ),
                }
            )

    unavailable = {}
    for end in ends:
        for reason in sorted(
            {s["unavailable"] for s in end["samples"] if s["unavailable"]}
        ):
            unavailable.setdefault(reason, []).append(end["index"])
    return {
        "summary": topology["summary"]
        | {
            "volume_size": list(volume.shape[::-1]),
            "missing_voxels": int(volume.size - np.count_nonzero(np.isfinite(volume)))
            if volume.dtype.kind == "f"
            else 0,
            "supported_voxels_in_tree": supported,
            "band_clipped": clipped,
            "exit_count": len(exits),
            "boundary_exit_count": sum(hit.touches_boundary for hit in exits),
            "endpoints_with_unavailable_samples": unavailable,
            "endpoint_count": len(ends),
        },
        "threshold": float(threshold),
        "offset": float(offset),
        "width": float(width),
        "distances": steps.tolist(),
        "exits": [asdict(hit) for hit in exits],
        "endpoints": ends,
    }
