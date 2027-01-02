"""Compare two SWC forests in a common coordinate frame (NumPy and SciPy).

Measure the fraction of each centerline inside the other one's tolerance
neighborhood. Report connectivity only where corresponding terminals can
be identified. See docs/TRACING_ROADMAP.md for interpretation and limits.
"""

import argparse
import json
import math
from collections import Counter, defaultdict
from collections.abc import Iterable
from dataclasses import dataclass
from itertools import chain, permutations
from pathlib import Path

import numpy as np
from scipy.spatial import cKDTree


@dataclass
class Forest:
    xyz: np.ndarray
    parents: list[int]
    components: list[int]
    leaves_first: list[int]
    tips: list[int]
    ids: list[int]
    kinds: list[int]
    radii: np.ndarray

    @classmethod
    def read(cls, path, spacing):
        rows = {}
        with Path(path).open(encoding="utf-8-sig") as stream:
            for number, line in enumerate(stream, 1):
                fields = line.partition("#")[0].split()
                if not fields:
                    continue
                if len(fields) != 7:
                    raise ValueError(
                        f"{path}, line {number}: expected seven SWC fields"
                    )
                try:
                    node, kind = map(int, fields[:2])
                    x, y, z, radius = map(float, fields[2:6])
                    parent = int(fields[6])
                    if node <= 0 or node in rows:
                        raise ValueError("nonpositive or duplicate node ID")
                    if radius < 0 or not all(map(math.isfinite, (x, y, z, radius))):
                        raise ValueError("invalid position or radius")
                except ValueError as exc:
                    raise ValueError(
                        f"{path}, line {number}: invalid SWC ({exc})"
                    ) from exc
                rows[node] = ((x, y, z), parent, kind, radius)

        index = {key: i for i, key in enumerate(rows)}
        xyz = np.array([row[0] for row in rows.values()], dtype=float).reshape(-1, 3)
        parents = []
        for node, (_, parent, _, _) in rows.items():
            if parent != -1 and parent not in index:
                raise ValueError(f"{path}: missing parent {parent} of node {node}")
            parents.append(index.get(parent, -1))

        # Topological traversal handles out-of-order rows and arbitrarily deep trees.
        children = Counter(p for p in parents if p != -1)
        tips = [i for i, p in enumerate(parents) if children[i] + (p != -1) == 1]
        order = [i for i in range(len(rows)) if not children[i]]
        for i in order:
            parent = parents[i]
            if parent != -1:
                children[parent] -= 1
                if not children[parent]:
                    order.append(parent)
        if len(order) != len(rows):
            raise ValueError(f"{path}: cyclic SWC parent links")
        components = [-1] * len(rows)
        for i in reversed(order):
            parent = parents[i]
            components[i] = i if parent == -1 else components[parent]
        return cls(
            xyz * spacing,
            parents,
            components,
            order,
            tips,
            list(rows),
            [row[2] for row in rows.values()],
            np.array([row[3] for row in rows.values()]),
        )

    def segments(self):
        parent = np.array(self.parents, dtype=int)
        return _segments(self.xyz[parent != -1], self.xyz[parent[parent != -1]])

    def route_parents(self, start):
        """Orient paths toward a chosen node without changing the SWC."""
        if start is None:
            return self.parents
        # Every node off the start-to-root chain already points toward it.
        parents = self.parents.copy()
        previous = -1
        while start != -1:
            parents[start] = previous
            previous, start = start, self.parents[start]
        return parents

    def root_path(self, index, parents=None):
        """Follow validated parent links from a landmark to the selected root."""
        if parents is None:
            parents = self.parents
        path = []
        while index != -1:
            path.append(index)
            index = parents[index]
        return self.xyz[path[::-1]]

    def fork(self):
        """Return the junction and three paths from their tips, ignoring orientation."""
        if len(self.tips) != 3 or self.parents.count(-1) != 1:
            return None, []
        # A connected tree with three tips has exactly one degree-three vertex.
        adjacent = [[] for _ in self.parents]
        for node, parent in enumerate(self.parents):
            if parent != -1:
                adjacent[node].append(parent)
                adjacent[parent].append(node)
        junction = next(
            i for i, neighbors in enumerate(adjacent) if len(neighbors) == 3
        )
        legs = []
        for tip in self.tips:
            path = [tip]
            previous, current = -1, tip
            while current != junction:
                (neighbor,) = (i for i in adjacent[current] if i != previous)
                previous, current = current, neighbor
                path.append(current)
            xyz = self.xyz[path]
            legs.append((xyz[0], _segments(xyz[:-1], xyz[1:])))
        return self.xyz[junction].tolist(), legs

    def splits(self, labels):
        """Internal edges of the tree induced by these matched tips, ignoring root and subdivisions."""
        mask = {node: 1 << i for i, node in enumerate(labels)}
        all_tips = (1 << len(labels)) - 1
        result = set()
        for node in self.leaves_first:
            if node not in mask:
                continue
            side = mask.pop(node)
            if 2 <= side.bit_count() <= len(labels) - 2:
                result.add(min(side, all_tips ^ side))
            parent = self.parents[node]
            if parent != -1:
                mask[parent] = mask.get(parent, 0) | side
        return result


def _segments(start, end):
    vector = end - start
    length = np.linalg.norm(vector, axis=1)
    # Coincident nodes still have distinct identities in the topology.
    keep = length > 0
    return start[keep], vector[keep], length[keep]


def _dot(a, b):
    return np.einsum("ij,ij->i", a, b)


def _roundoff(scale):
    # Allow one ulp per independently scaled position at inclusive boundaries.
    return 2 * np.spacing(scale)


def _ball(offset, velocity, radius_squared):
    """Intervals of t with |offset + t velocity|² <= radius_squared."""
    speed_squared = _dot(velocity, velocity)
    moving = speed_squared > 0
    divisor = np.where(moving, speed_squared, 1.0)
    middle = -_dot(offset, velocity) / divisor
    closest = offset + middle[:, None] * velocity
    gap = radius_squared - _dot(closest, closest)
    width = np.sqrt(np.maximum(gap, 0) / divisor)
    lo = np.where(moving, middle - width, -np.inf)
    hi = np.where(moving, middle + width, np.inf)
    return np.where(gap >= 0, lo, np.inf), np.where(gap >= 0, hi, -np.inf)


def _capsule(offset, direction, axis, radius, roundoff=0.0):
    """Intersect lines with the two end balls and finite cylinder of paired target edges."""
    left, right = _ball(offset, direction, radius**2)
    far_left, far_right = _ball(offset - axis, direction, radius**2)

    # For x = offset + t direction the cylinder requires both
    # |x × axis|² <= r² |axis|² and 0 <= x · axis <= |axis|².
    # Keep the original vectors. Normalizing oblique parallel segments can
    # round an entire edge just outside an inclusive tolerance boundary.
    squared = _dot(axis, axis)
    radial = np.cross(offset, axis)
    drift = np.cross(direction, axis)
    lo, hi = _ball(radial, drift, radius**2 * squared)
    # Scaling both endpoints by decimal voxel sizes can move an entire
    # parallel edge outside the cylinder by a few ulps. Accept the full
    # radial interval if both ends are within rounding error (convexity).
    # Inflating the radius everywhere would give point tangencies length.
    limit = (radius + roundoff) ** 2 * squared
    end = radial + drift
    inside = (_dot(radial, radial) <= limit) & (_dot(end, end) <= limit)
    lo, hi = np.where(inside, 0.0, lo), np.where(inside, 1.0, hi)
    speed = _dot(direction, axis)
    position = _dot(offset, axis)
    moving = speed != 0
    scale = np.where(moving, speed, 1.0)
    a, b = -position / scale, (squared - position) / scale
    lo = np.where(moving, np.maximum(lo, np.minimum(a, b)), lo)
    hi = np.where(moving, np.minimum(hi, np.maximum(a, b)), hi)
    valid = (lo <= hi) & (moving | ((position >= 0) & (position <= squared)))
    # A capsule is convex, so all nonempty pieces form one interval.
    return (
        np.minimum(np.minimum(left, far_left), np.where(valid, lo, np.inf)),
        np.maximum(np.maximum(right, far_right), np.where(valid, hi, -np.inf)),
    )


def _coverage(source, target, tolerance):
    """Sum interval unions on each source edge. Overlapping target edges count once."""
    start, vector, length = source
    other, delta, extent = target
    if not len(length) or not len(extent):
        return 0.0
    # If segments approach within r, their midpoints are at most
    # r + (length1 + length2)/2 apart. Group by scale so one long edge
    # cannot inflate every query. No candidate count cutoff.
    centers = other + delta / 2
    bins = np.frexp(extent)[1]
    groups = []
    for scale in np.unique(bins):
        rows = np.flatnonzero(bins == scale)
        groups.append((rows, cKDTree(centers[rows]), extent[rows].max() / 2))
    mid = start + vector / 2
    matched = 0.0
    # Batch only temporary candidate arrays. Every source edge is visited.
    for begin in range(0, len(start), 1024):
        batch = slice(begin, begin + 1024)
        intervals = []
        for rows, tree, half in groups:
            bound = length[batch] / 2 + half + tolerance
            margin = _roundoff(abs(mid[batch]).max(axis=1) + bound)
            candidates = tree.query_ball_point(mid[batch], bound + margin)
            counts = np.fromiter(map(len, candidates), dtype=int)
            if not counts.any():
                continue
            i = np.repeat(np.arange(begin, begin + len(counts)), counts)
            j = rows[np.fromiter(chain.from_iterable(candidates), dtype=np.intp)]
            scale = np.maximum(abs(start[i]), abs(other[j])).max(axis=1)
            lo, hi = _capsule(
                start[i] - other[j],
                vector[i],
                delta[j],
                tolerance,
                _roundoff(scale + length[i] + extent[j] + tolerance),
            )
            lo, hi = np.maximum(lo, 0.0), np.minimum(hi, 1.0)
            keep = lo < hi
            intervals.extend(
                zip(i[keep].tolist(), lo[keep].tolist(), hi[keep].tolist())
            )
        previous = None
        end = 0.0
        for edge, lo, hi in sorted(intervals):
            if edge != previous:
                previous, end = edge, 0.0
            if hi > end:
                matched += (hi - max(end, lo)) * length[edge]
                end = hi
    return float(min(matched, length.sum()))


def _nearest(a, b, tolerance):
    """Only unique nearest neighbors inside the threshold can establish identity."""
    if not a.tips or not b.tips:
        return {}
    points = a.xyz[a.tips]
    distance, neighbor = cKDTree(b.xyz[b.tips]).query(points, k=2)
    roundoff = _roundoff(abs(points).max(axis=1) + tolerance)
    return {
        a.tips[i]: b.tips[neighbor[i, 0]]
        for i in np.flatnonzero(
            (distance[:, 0] <= tolerance + roundoff)
            & (distance[:, 0] + roundoff < distance[:, 1])
        )
    }


def _pairs(sizes):
    return sum(n * (n - 1) // 2 for n in sizes)


def _matched_tips(ref, pred, tolerance):
    nearest = _nearest(ref, pred, tolerance)
    reverse = _nearest(pred, ref, tolerance)
    return {a: b for a, b in nearest.items() if reverse.get(b) == a}


def _topology(ref, pred, matches):
    groups = defaultdict(list)
    for a, b in matches.items():
        groups[ref.components[a], pred.components[b]].append((a, b))
    ref_counts, pred_counts = Counter(), Counter()
    shared = missing = extra = informative = 0
    for (r, p), group in groups.items():
        ref_counts[r] += len(group)
        pred_counts[p] += len(group)
        if len(group) >= 4:
            informative += len(group)
            a, b = zip(*group)
            rs, ps = ref.splits(a), pred.splits(b)
            shared += len(rs & ps)
            missing += len(rs - ps)
            extra += len(ps - rs)
    connected = _pairs(map(len, groups.values()))
    return {
        "reference_components": ref.parents.count(-1),
        "prediction_components": pred.parents.count(-1),
        "reference_tips": len(ref.tips),
        "prediction_tips": len(pred.tips),
        "matched_tips": sum(ref_counts.values()),
        "connected_pairs": connected,
        "split_pairs": _pairs(ref_counts.values()) - connected,
        "joined_pairs": _pairs(pred_counts.values()) - connected,
        "tips_in_split_comparisons": informative,
        "shared_splits": shared,
        "missing_splits": missing,
        "extra_splits": extra,
    }


def _validate_metric(tolerance, spacing):
    spacing = np.asarray(spacing, dtype=float)
    if spacing.shape != (3,) or not np.all(np.isfinite(spacing) & (spacing > 0)):
        raise ValueError("spacing must contain three positive finite values")
    if not math.isfinite(tolerance) or tolerance <= 0:
        raise ValueError("tolerance must be positive and finite")
    return spacing


def _read_pair(reference, prediction, tolerance, spacing):
    spacing = _validate_metric(tolerance, spacing)
    return Forest.read(reference, spacing), Forest.read(prediction, spacing), spacing


def _geometry(rs, ps, tolerance):
    rl, pl = float(rs[2].sum()), float(ps[2].sum())
    precision = _coverage(ps, rs, tolerance) / pl if pl else None
    recall = _coverage(rs, ps, tolerance) / rl if rl else None
    f1 = 0.0 if rl or pl else None
    if precision and recall:
        f1 = 2 * precision * recall / (precision + recall)
    return {
        "reference_length": rl,
        "prediction_length": pl,
        "precision": precision,
        "recall": recall,
        "f1": f1,
    }


def compare_paths(paths, tolerance: float, spacing=(1.0, 1.0, 1.0)):
    """Measure agreement among candidate XYZ polylines without a reference.

    coverage[i][j] is the fraction of path i within tolerance of path j.
    mean_f1 excludes self and paths with no length. Preserve input indices
    and use None for unscored comparisons. Agreement cannot establish that
    the candidates follow the intended neuron.
    """
    spacing = _validate_metric(tolerance, spacing)
    segments = []
    for path in paths:
        xyz = np.asarray(path, dtype=float)
        if xyz.shape == (0,):
            xyz = xyz.reshape(0, 3)
        if xyz.ndim != 2 or xyz.shape[1] != 3 or not np.isfinite(xyz).all():
            raise ValueError("Each path must contain finite XYZ triples")
        xyz = xyz * spacing
        segments.append(_segments(xyz[:-1], xyz[1:]))

    lengths = [float(s[2].sum()) for s in segments]
    coverage = [[None] * len(segments) for _ in segments]
    scores = [[] for _ in segments]
    for i, a in enumerate(segments):
        if not lengths[i]:
            continue
        for j in range(i):
            if not lengths[j]:
                continue
            pair = _geometry(a, segments[j], tolerance)
            coverage[i][j] = pair["recall"]
            coverage[j][i] = pair["precision"]
            scores[i].append(pair["f1"])
            scores[j].append(pair["f1"])
    return {
        "lengths": lengths,
        "coverage": coverage,
        "mean_f1": [math.fsum(row) / len(row) if row else None for row in scores],
    }


def _routes(ref, pred, pairs, tolerance, route_from):
    left = {node: i for i, node in enumerate(ref.ids)}
    right = {node: i for i, node in enumerate(pred.ids)}

    def indices(a, b):
        if a not in left:
            raise ValueError(f"Unknown reference SWC node ID {a}")
        if b not in right:
            raise ValueError(f"Unknown prediction SWC node ID {b}")
        return left[a], right[b]

    u, v = indices(*route_from) if route_from is not None else (None, None)
    reference_parents = ref.route_parents(u)
    prediction_parents = pred.route_parents(v)
    result = []
    for a, b in pairs:
        i, j = indices(a, b)
        ri, rj = ref.components[i], pred.components[j]
        row = {
            "reference_node": a,
            "prediction_node": b,
            "reference_root": ref.ids[ri],
            "prediction_root": pred.ids[rj],
            "root_distance": math.dist(ref.xyz[ri], pred.xyz[rj]),
            "node_distance": math.dist(ref.xyz[i], pred.xyz[j]),
        }
        result.append(row)
        if route_from is not None:
            row.update(
                reference_start=ref.ids[u],
                prediction_start=pred.ids[v],
                start_distance=math.dist(ref.xyz[u], pred.xyz[v]),
                reference_connected=ref.components[u] == ri,
                prediction_connected=pred.components[v] == rj,
            )
            if not row["reference_connected"] or not row["prediction_connected"]:
                # A disconnected destination has no route from this landmark.
                row.update(
                    reference_length=None,
                    prediction_length=None,
                    precision=None,
                    recall=None,
                    f1=None,
                )
                continue
        x = ref.root_path(i, reference_parents)
        y = pred.root_path(j, prediction_parents)
        row.update(
            _geometry(_segments(x[:-1], x[1:]), _segments(y[:-1], y[1:]), tolerance)
        )
    return result


def score(
    reference: Path,
    prediction: Path,
    tolerance: float,
    spacing=(1.0, 1.0, 1.0),
    *,
    routes: Iterable[tuple[int, int]] = (),
    tip_routes: bool = False,
    route_from: tuple[int, int] | None = None,
):
    """Compare paths to explicit ID pairs or the topology score's matched tips.

    By default paths start at the component roots. Use route_from to supply
    corresponding start IDs. Destinations in other components are unscored.
    A degree-one starting node is itself a tip with a zero-length route.
    """
    ref, pred, spacing = _read_pair(reference, prediction, tolerance, spacing)
    matches = _matched_tips(ref, pred, tolerance)
    result = dict(
        tolerance=tolerance,
        spacing=spacing.tolist(),
        **_geometry(ref.segments(), pred.segments(), tolerance),
        **_topology(ref, pred, matches),
    )
    pairs = list(routes)
    if tip_routes:
        if pairs:
            raise ValueError("Choose either explicit routes or tip_routes")
        pairs = sorted((ref.ids[i], pred.ids[j]) for i, j in matches.items())
        result["unmatched_reference_tips"] = sorted(
            ref.ids[i] for i in set(ref.tips).difference(matches)
        )
        result["unmatched_prediction_tips"] = sorted(
            pred.ids[j] for j in set(pred.tips).difference(matches.values())
        )
    if pairs or tip_routes:
        result["routes"] = _routes(ref, pred, pairs, tolerance, route_from)
    elif route_from is not None:
        raise ValueError("route_from requires explicit routes or tip_routes")
    return result


def score_fork(
    reference: Path, prediction: Path, tolerance: float, spacing=(1.0, 1.0, 1.0)
):
    """Compare two isolated Y trees independently of root and tracing order.

    Coordinates and distances use the supplied spacing. Missing or collapsed
    legs leave the assignment unscored. Ties return one possible assignment
    in reference tip order, flagged as ambiguous.
    """
    ref, pred, spacing = _read_pair(reference, prediction, tolerance, spacing)
    rj, rs = ref.fork()
    pj, ps = pred.fork()
    result = {
        "tolerance": tolerance,
        "spacing": spacing.tolist(),
        "reference_is_fork": rj is not None,
        "prediction_is_fork": pj is not None,
        "reference_junction": rj,
        "prediction_junction": pj,
        "junction_distance": None,
        "mean_f1": None,
        "weakest_f1": None,
        "assignment_margin": None,
        "ambiguous": None,
        "legs": [],
    }
    if rj is None or pj is None:
        return result
    result["junction_distance"] = math.dist(rj, pj)
    if any(not len(segments[2]) for _, segments in rs + ps):
        return result

    # Match using the whole path. Endpoints may fall short or overshoot.
    pairs = {}
    for i, (a, r) in enumerate(rs):
        for j, (b, p) in enumerate(ps):
            pairs[i, j] = dict(
                reference_tip=a.tolist(),
                prediction_tip=b.tolist(),
                tip_distance=math.dist(a, b),
                **_geometry(r, p, tolerance),
            )
    assignments = []
    for order in permutations(range(3)):
        legs = [pairs[i, j] for i, j in enumerate(order)]
        mean = math.fsum(leg["f1"] for leg in legs) / 3
        assignments.append((mean, legs))
    assignments.sort(key=lambda pair: pair[0], reverse=True)
    best, legs = assignments[0]
    margin = best - assignments[1][0]
    result.update(
        mean_f1=best,
        weakest_f1=min(leg["f1"] for leg in legs),
        assignment_margin=margin,
        ambiguous=margin <= math.ulp(best),
        legs=legs,
    )
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path)
    parser.add_argument("prediction", type=Path)
    parser.add_argument(
        "--tolerance", required=True, type=float, help="Distance in scaled coordinates"
    )
    parser.add_argument(
        "--spacing", type=float, nargs=3, metavar=("X", "Y", "Z"), default=(1, 1, 1)
    )
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument(
        "--fork",
        action="store_true",
        help="Compare the three tip-to-junction paths of two isolated forks",
    )
    mode.add_argument(
        "--tip-routes",
        action="store_true",
        default=argparse.SUPPRESS,
        help="Compare root paths to mutually unique nearest tips and list unmatched tip IDs",
    )
    mode.add_argument(
        "--route",
        dest="routes",
        type=int,
        nargs=2,
        metavar=("REFERENCE_ID", "PREDICTION_ID"),
        action="append",
        default=argparse.SUPPRESS,
        help="Also compare root paths to corresponding SWC node IDs. Repeat for more pairs.",
    )
    parser.add_argument(
        "--route-from",
        type=int,
        nargs=2,
        metavar=("REFERENCE_ID", "PREDICTION_ID"),
        default=argparse.SUPPRESS,
        help="Start --route or --tip-routes at these SWC nodes instead of the file roots",
    )
    options = vars(parser.parse_args())
    if "route_from" in options and not ("routes" in options or "tip_routes" in options):
        parser.error("--route-from requires --route or --tip-routes")
    measure = score_fork if options.pop("fork") else score
    try:
        print(json.dumps(measure(**options), indent=2, allow_nan=False))
    except (ValueError, OSError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
