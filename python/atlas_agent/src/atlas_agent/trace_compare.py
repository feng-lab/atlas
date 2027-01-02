"""Geometric evidence for reviewing two independent, rooted reconstructions."""

from itertools import chain

import numpy as np
from scipy.spatial import cKDTree

from .trace_spans import TracePath, span_record, validate_span_options
from .trace_topology import inspect_topology
from .tracing import TraceSnapshot


def _dot(a, b):
    return np.einsum("ij,ij->i", a, b)


def _ball(x, v, radius):
    """Parameter interval in which |x + t v| <= radius, including stationary rows."""
    speed = _dot(v, v)
    divisor = np.where(speed > 0, speed, 1.0)
    t = -_dot(x, v) / divisor
    closest = x + t[:, None] * v
    gap = radius**2 - _dot(closest, closest)
    half = np.where(speed > 0, np.sqrt(np.maximum(gap, 0) / divisor), np.inf)
    return np.where(gap >= 0, t - half, np.inf), np.where(gap >= 0, t + half, -np.inf)


def _contacts(start, end, other_start, other_end, tolerance, spacing):
    """Return intervals on each edge within tolerance of an opposing centerline."""
    # Subtract before applying calibration. Two rows one voxel apart at
    # spacing 0.1 can otherwise lie on opposite sides of tolerance 0.1.
    v = (end - start) * spacing
    axis = (other_end - other_start) * spacing
    half = np.linalg.norm(axis, axis=1).max(initial=0) / 2
    # Midpoints of contacting segments cannot be farther apart than the
    # tolerance plus both half lengths. Retain *all* nearby segments.
    mid = start * spacing + v / 2
    bound = np.linalg.norm(v, axis=1) / 2 + half + tolerance
    hits = cKDTree(other_start * spacing + axis / 2).query_ball_point(
        mid, bound + 2 * np.spacing(abs(mid).max(axis=1) + bound)
    )
    i = np.repeat(np.arange(len(start)), list(map(len, hits)))
    j = np.fromiter(chain.from_iterable(hits), dtype=np.intp)
    x, v, axis = (start[i] - other_start[j]) * spacing, v[i], axis[j]

    # A segment expanded by a ball is a convex capsule. Intersect its
    # finite cylinder and end balls separately, then take the interval hull.
    lo, hi = _ball(x, v, tolerance)
    a, b = _ball(x - axis, v, tolerance)
    length2 = _dot(axis, axis)
    radial, drift = np.cross(x, axis), np.cross(v, axis)
    u, w = _ball(radial, drift, tolerance * np.sqrt(length2))
    position, speed = _dot(x, axis), _dot(v, axis)
    scale = np.where(speed != 0, speed, 1.0)
    left, right = -position / scale, (length2 - position) / scale
    u = np.where(speed != 0, np.maximum(u, np.minimum(left, right)), u)
    w = np.where(speed != 0, np.minimum(w, np.maximum(left, right)), w)
    inside = (speed != 0) | ((position >= 0) & (position <= length2))
    valid = (length2 > 0) & inside & (u <= w)
    lo = np.maximum(0, np.minimum(np.minimum(lo, a), np.where(valid, u, np.inf)))
    hi = np.minimum(1, np.maximum(np.maximum(hi, b), np.where(valid, w, -np.inf)))
    keep = lo <= hi
    return i[keep], lo[keep], hi[keep]


def _coverage(route, other, tolerance, spacing):
    """Merge contacts along one route. Also localize the longest uncovered gap."""
    i, lo, hi = _contacts(
        route[:-1], route[1:], other[:-1], other[1:], tolerance, spacing
    )
    lengths = np.linalg.norm(np.diff(route, axis=0) * spacing, axis=1)
    arc = np.r_[0, lengths.cumsum()]
    start, end = arc[i] + lo * lengths[i], arc[i] + hi * lengths[i]
    order = start.argsort()
    left = np.maximum.accumulate(np.r_[0, end[order]])
    right = np.r_[start[order], arc[-1]]
    gaps = np.maximum(right - left, 0)
    gap = None
    if gaps.any():
        k = gaps.argmax()
        mid = (left[k] + right[k]) / 2
        xyz = np.array([np.interp(mid, arc, col) for col in route.T])
        gap = {"length": float(gaps[k]), "xyz": xyz.tolist()}
    return {
        "length": float(arc[-1]),
        "outside_length": float(gaps.sum()),
        "longest_gap": gap,
    }


def _routes(first, second, spacing, tolerance):
    a = _coverage(first, second, tolerance, spacing)
    b = _coverage(second, first, tolerance, spacing)
    if not a["length"] or not b["length"]:
        f1 = 0.0 if a["length"] or b["length"] else None
    else:
        x, y = (max(0.0, 1 - r["outside_length"] / r["length"]) for r in (a, b))
        f1 = 2 * x * y / (x + y) if x + y else 0.0
    return {"first_route": a, "second_route": b, "route_f1": f1}


class _Arbor:
    def __init__(self, snapshot, spacing):
        topology = inspect_topology(snapshot, spacing_xyz=spacing)
        self.tips = [t["index"] for t in topology["tips"]]
        self.nodes = list(snapshot.paths())
        self.paths = [
            TracePath([snapshot.xyzr[j] for j in p], spacing) for p in self.nodes
        ]
        self.xyz = np.asarray(snapshot.xyzr, dtype=float)[:, :3]
        self.spacing = spacing
        self.path_roots = [p["root"] for p in topology["paths"]]
        self.tip_roots = {t["index"]: t["root"] for t in topology["tips"]}
        self.parents = snapshot.parents
        # Index each edge by its child. Include component roots as points,
        # so a snapshot containing just a soma is a meaningful comparison.
        self.starts = self.xyz[
            [i if p is None else p for i, p in enumerate(self.parents)]
        ]
        self.labels = np.full(len(self.xyz), -1)
        for index, path in enumerate(self.nodes):
            self.labels[list(path[1:])] = index

    def prefix(self, node):
        nodes = [node]
        while self.parents[node] is not None:
            node = self.parents[node]
            nodes.append(node)
        return self.xyz[nodes[::-1]]

    def endpoints(self, index):
        start, end = self.nodes[index][0], self.nodes[index][-1]
        return {
            "path": index,
            "start": start,
            "end": end,
            "start_xyz": self.xyz[start].tolist(),
            "end_xyz": self.xyz[end].tolist(),
        }

    def route(self, index, arc):
        path = self.paths[index]
        selected = (path.arc > 0) & (path.arc < arc)
        return np.vstack(
            (
                self.prefix(self.nodes[index][0]),
                path.points[selected, :3],
                path.at(arc)[:3],
            )
        )

    def competitor(self, point, index):
        # Other paths sharing the same fork are legitimate competitors too.
        delta = (self.xyz - self.starts) * self.spacing
        length2 = _dot(delta, delta)
        offset = (point - self.starts) * self.spacing
        t = np.clip(_dot(offset, delta) / np.where(length2 > 0, length2, 1), 0, 1)
        distance = np.linalg.norm(offset - t[:, None] * delta, axis=1)
        other = (self.labels != index) & (self.labels >= 0)
        if not other.any():
            return None, True
        competitor = float(distance[other].min())
        selected = float(distance[self.labels == index].min())
        # Ties at a crossing can vary by a few ulps after interpolation.
        slack = 2 * np.spacing(np.abs(point * self.spacing).max() + selected)
        return competitor, bool(selected + slack < competitor)

    def terminals(self, other, tolerance):
        i, _, end = _contacts(
            self.starts, self.xyz, other.starts, other.xyz, tolerance, self.spacing
        )
        last = np.full(len(self.xyz), -1.0)
        np.maximum.at(last, i, end)
        tips = other.xyz[other.tips]
        records = []
        for tip in self.tips:
            distances = np.linalg.norm((tips - self.xyz[tip]) * self.spacing, axis=1)
            nearby = np.flatnonzero(distances <= tolerance)
            length, contact, node = 0.0, None, tip
            while node is not None:
                delta = self.starts[node] - self.xyz[node]
                if last[node] >= 0:
                    fraction = 1 - last[node]
                    length += fraction * np.linalg.norm(delta * self.spacing)
                    contact = (self.xyz[node] + fraction * delta).tolist()
                    break
                length += np.linalg.norm(delta * self.spacing)
                node = self.parents[node]
            records.append(
                {
                    "index": tip,
                    "root": self.tip_roots[tip],
                    "xyz": self.xyz[tip].tolist(),
                    "nearby_tips": [other.tips[j] for j in nearby],
                    "tail_length": float(length),
                    "contact_xyz": contact,
                }
            )
        return records


def _shared(a, b, spacing, options):
    for i, p in enumerate(a.paths):
        for j, q in enumerate(b.paths):
            for span in p.matches(q, **options):
                # Evaluate a corresponding pair at the midpoint of the
                # joint arclength. A node in either tree can be very far
                # from this anchor if its sampling is sparse.
                x, y = span.arcs.T
                progress = x - x[0] + abs(y - y[0])
                s, t = (np.interp(progress[-1] / 2, progress, z) for z in (x, y))
                first, second = a.route(i, s), b.route(j, t)
                other_a, unique_a = a.competitor(second[-1], i)
                other_b, unique_b = b.competitor(first[-1], j)
                yield (
                    span_record(span, p, q)
                    | {
                        "first_path": i,
                        "second_path": j,
                        "first_root": a.path_roots[i],
                        "second_root": b.path_roots[j],
                        "first_anchor_xyz": first[-1].tolist(),
                        "second_anchor_xyz": second[-1].tolist(),
                        "first_competitor_distance": other_a,
                        "second_competitor_distance": other_b,
                        "mutually_closest": unique_a and unique_b,
                    }
                    | _routes(first, second, spacing, options["tolerance"])
                )


def compare_trace_trees(
    first: TraceSnapshot,
    second: TraceSnapshot,
    *,
    spacing_xyz,
    tolerance,
    step,
    max_angle_degrees,
) -> dict:
    """Review all tips and shared stretches, without assigning biological identity.

    Use the same image frame and calibration for both trees. Each route runs
    from its own component root to the indicated location. Different roots or
    a long common trunk can strongly affect route F1, the harmonic mean of the
    two fractions of route length within tolerance of the other route.
    A terminal tail ends at the first contact with *any* opposing centerline,
    including incidental crossings. With no contact it runs to the root.
    For each shared span, mutually_closest means the opposite anchor
    projects closer to this path than to any other path on each side.
    This checks a single location and does not establish ownership.
    Distances are in spacing units and XYZ positions are absolute voxels.
    """
    options = {
        "tolerance": tolerance,
        "step": step,
        "max_angle_degrees": max_angle_degrees,
    }
    spacing = validate_span_options(spacing_xyz, **options)
    a, b = _Arbor(first, spacing), _Arbor(second, spacing)
    left = a.terminals(b, tolerance)
    right = b.terminals(a, tolerance)
    reverse = {t["index"]: t["nearby_tips"] for t in right}
    pairs = []
    for tip in left:
        i, nearby = tip["index"], tip["nearby_tips"]
        if len(nearby) == 1 and reverse[nearby[0]] == [i]:
            j = nearby[0]
            pairs.append(
                {"first_tip": i, "second_tip": j}
                | _routes(a.prefix(i), b.prefix(j), spacing, tolerance)
            )
    shared = list(_shared(a, b, spacing, options))
    # Several reversed stretches can identify a single pair of paths.
    # Include their endpoints so a reviewer can go directly to the two
    # possible attachments. Keep ambiguous matches in the full report.
    reversals = {}
    for index, span in enumerate(shared):
        if span["reversed"] and span["mutually_closest"]:
            key = span["first_path"], span["second_path"]
            reversals.setdefault(key, []).append(index)
    return {
        "summary": {
            "spacing_xyz": spacing.tolist(),
            "tolerance": float(tolerance),
            "step": float(step),
            "max_angle_degrees": float(max_angle_degrees),
            "first_unmatched_tips": len(left) - len(pairs),
            "second_unmatched_tips": len(right) - len(pairs),
            "paired_tips": len(pairs),
            "shared_spans": len(shared),
            "reversed_spans": sum(s["reversed"] for s in shared),
            "mutually_closest_reversed_spans": sum(map(len, reversals.values())),
            "reversed_path_pairs": [
                {
                    "first": a.endpoints(i),
                    "second": b.endpoints(j),
                    "shared_indices": indices,
                }
                for (i, j), indices in reversals.items()
            ],
        },
        "first_tips": left,
        "second_tips": right,
        "tip_pairs": pairs,
        "shared": shared,
    }
