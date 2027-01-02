"""Inspect the complete directed forest of a saved Atlas trace."""

import math
from collections import Counter
from itertools import pairwise
from typing import TYPE_CHECKING

if TYPE_CHECKING:
    from .tracing import TraceSnapshot


def inspect_topology(snapshot: "TraceSnapshot", *, spacing_xyz) -> dict:
    """Describe the whole SWC in snapshot order without editing or joining nodes.

    Indices refer to this snapshot. Bounds cover node centers. XYZ and lateral
    radii stay in native voxels. Lengths follow the polylines in spacing units.
    A fork has multiple children, including when it is a root. An isolated
    root has its own one-node path and is counted separately from tips.
    """
    spacing = list(map(float, spacing_xyz))
    if len(spacing) != 3 or any(v <= 0 or not math.isfinite(v) for v in spacing):
        raise ValueError("Expected three finite positive spacings")
    points, parents = snapshot.xyzr, snapshot.parents
    n = len(points)
    if not n or len(parents) != n or len(snapshot.types) != n:
        raise ValueError("Expected a nonempty complete trace snapshot")
    if any(len(p) != 4 or not all(map(math.isfinite, p)) for p in points):
        raise ValueError("Expected finite XYZR rows")

    roots = []
    for i, parent in enumerate(parents):
        if parent is None:
            roots.append(i)
        elif isinstance(parent, int) and 0 <= parent < i:
            roots.append(roots[parent])
        else:
            raise ValueError(f"Invalid parent at node {i}")

    child_count = Counter(parents)
    sizes = Counter(roots)
    components = {
        root: {
            "root": root,
            "xyzr": list(points[root]),
            "node_count": size,
            "isolated": size == 1,
            "fork_count": 0,
            "tip_count": 0,
        }
        for root, size in sizes.items()
    }

    def distance(a, b):
        # Subtract in voxel coordinates first to retain small displacements.
        return math.hypot(
            *(s * (points[b][k] - points[a][k]) for k, s in enumerate(spacing))
        )

    paths = []
    lengths = {root: [] for root in components}
    root_distance = dict.fromkeys(components, 0.0)
    # TraceSnapshot visits starts in parent-before-child order. Each path
    # starts at a root or at the end of an earlier path, even in a forest.
    for index, path in enumerate(snapshot.paths()):
        start, end = path[0], path[-1]
        root = roots[start]
        length = math.fsum(distance(a, b) for a, b in pairwise(path))
        root_distance[end] = root_distance[start] + length
        lengths[root].append(length)
        paths.append(
            {
                "index": index,
                "root": root,
                "start": start,
                "end": end,
                "node_count": len(path),
                "length": length,
                "start_distance": root_distance[start],
                "end_distance": root_distance[end],
            }
        )

    forks, tips, isolated = [], [], []
    for i, root in enumerate(roots):
        if child_count[i] == 1:
            continue
        node = {
            "index": i,
            "root": root,
            "xyzr": list(points[i]),
            "root_distance": root_distance[i],
        }
        if child_count[i] > 1:
            forks.append(node | {"child_count": child_count[i]})
            components[root]["fork_count"] += 1
        elif i == root:
            isolated.append(node)
        else:
            tips.append(node)
            components[root]["tip_count"] += 1

    for root, values in lengths.items():
        components[root]["path_count"] = len(values)
        components[root]["total_length"] = math.fsum(values)
    total_length = math.fsum(path["length"] for path in paths)
    if not math.isfinite(total_length):
        raise ValueError("Nonfinite trace length")
    return {
        "summary": {
            "node_count": n,
            "edge_count": n - len(components),
            "root_count": len(components),
            "fork_count": len(forks),
            "tip_count": len(tips),
            "isolated_root_count": len(isolated),
            "path_count": len(paths),
            "total_length": total_length,
            "bounds_xyz": {
                "min": [min(p[k] for p in points) for k in range(3)],
                "max": [max(p[k] for p in points) for k in range(3)],
            },
            "spacing_xyz": spacing,
        },
        "components": list(components.values()),
        "forks": forks,
        "tips": tips,
        "isolated_roots": isolated,
        "paths": paths,
    }
