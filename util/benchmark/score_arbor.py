"""Compare SWC branching over shared stretches even when terminal extents differ.

Run with python -m util.benchmark.score_arbor. Spatial correspondences are
hypotheses for review. See docs/TRACING_ROADMAP.md for interpretation.
"""

import argparse
import json
import math
from collections import Counter, defaultdict
from dataclasses import dataclass
from itertools import chain

import numpy as np
from scipy.spatial import cKDTree

from .score_tracing import Forest, _pairs, _read_pair, _roundoff


@dataclass
class Arbor:
    tree: Forest
    soma: set[int]
    junctions: set[int]
    paths: list[list[int]]
    xyz: np.ndarray
    arm: np.ndarray
    radius: np.ndarray
    step: np.ndarray

    @classmethod
    def sample(cls, tree, tolerance, soma_type):
        # Keep all parent links. Exclude soma-touching edges only from
        # sampling, so the geometry inside a soma cannot establish a match.
        soma = {i for i, k in enumerate(tree.kinds) if k == soma_type}
        edges = [[] for _ in tree.parents]
        degree = Counter()
        for i, p in enumerate(tree.parents):
            if p != -1:
                degree.update((i, p))
                if i not in soma and p not in soma:
                    edges[i].append(p)
                    edges[p].append(i)
        junctions = {i for i, d in degree.items() if d >= 3} - soma
        ends = {i for i, e in enumerate(edges) if len(e) != 2} | junctions
        paths = []
        samples, labels, radii, steps = [], [], [], []
        for i in sorted(ends):
            for neighbor in edges[i]:
                path = [i, neighbor]
                while path[-1] not in ends:
                    a, b = edges[path[-1]]
                    path.append(b if a == path[-2] else a)
                if path[-1] < i:
                    continue
                # Canonical orientation also makes sampling independent of
                # the order of rows in the SWC.
                if tree.ids[i] > tree.ids[path[-1]]:
                    path.reverse()
                xyz = tree.xyz[path]
                lengths = np.linalg.norm(np.diff(xyz, axis=0), axis=1)
                # Accumulated rounding in the interpolation offsets can
                # otherwise shorten a subdivided arm at the span threshold.
                total = math.fsum(lengths)
                if total == 0:
                    continue
                count = math.ceil(2 * total / tolerance)
                step = total / count
                pos = (np.arange(count) + 0.5) * step
                arc = np.r_[0, np.cumsum(lengths)]
                j = np.searchsorted(arc, pos, side="right")
                t = (pos - arc[j - 1]) / (arc[j] - arc[j - 1])
                samples.append(xyz[j - 1] + t[:, None] * (xyz[j] - xyz[j - 1]))
                r = tree.radii[path]
                known = (r[j - 1] > 0) & (r[j] > 0)
                radii.append(np.where(known, (1 - t) * r[j - 1] + t * r[j], np.nan))
                labels.append(np.full(count, len(paths), dtype=int))
                steps.append(step)
                paths.append(path)
        return cls(
            tree,
            soma,
            junctions,
            paths,
            np.vstack(samples) if samples else np.empty((0, 3)),
            np.concatenate(labels) if labels else np.empty(0, dtype=int),
            np.concatenate(radii) if radii else np.empty(0),
            np.array(steps),
        )

    def summary(self, matched):
        supported = set(matched)
        return {
            "components": self.tree.parents.count(-1),
            "junctions": len(self.junctions),
            "sampled_branches": len(self.paths),
            "branches_with_support": len(supported),
            "unsupported_endpoints": sorted(
                self.endpoints(i) for i in range(len(self.paths)) if i not in supported
            ),
            "soma_nodes_excluded": len(self.soma),
        }

    def endpoints(self, i):
        path = self.paths[i]
        return [self.tree.ids[path[0]], self.tree.ids[path[-1]]]


def _neighbors(a, b, tolerance):
    """Nearest sample on B, provided no second B branch is within range."""
    index = cKDTree(b.xyz)
    result = np.full(len(a.xyz), -1, dtype=int)
    for start in range(0, len(a.xyz), 4096):
        xyz = a.xyz[start : start + 4096]
        limit = tolerance + _roundoff(abs(xyz).max(axis=1) + tolerance)
        neighbors = index.query_ball_point(xyz, limit)
        counts = np.fromiter(map(len, neighbors), dtype=int)
        rows = np.flatnonzero(counts)
        if not len(rows):
            continue
        # Reduce only nonempty rows. A single ball query keeps eligibility
        # and nearest selection consistent at the tolerance boundary.
        points = np.fromiter(chain.from_iterable(neighbors), dtype=int)
        labels = b.arm[points]
        sizes = counts[rows]
        offsets = sizes.cumsum() - sizes
        unique = np.minimum.reduceat(labels, offsets) == np.maximum.reduceat(
            labels, offsets
        )
        distances = np.linalg.norm(xyz[np.repeat(rows, sizes)] - b.xyz[points], axis=1)
        best = np.minimum.reduceat(distances, offsets)
        # Break midpoint ties by position along the canonically oriented
        # branch, independent of SWC row order or KD-tree traversal.
        chosen = np.where(distances == np.repeat(best, sizes), points, len(b.xyz))
        nearest = np.minimum.reduceat(chosen, offsets)
        result[start + rows[unique]] = nearest[unique]
    return result


def _runs(a, b, forward, reverse, tolerance):
    """Indices on A with sustained support for the same branch on B."""
    src = np.flatnonzero(forward >= 0)
    back = reverse[forward[src]]
    src = src[back >= 0]
    src = src[a.arm[reverse[forward[src]]] == a.arm[src]]
    other = b.arm[forward[src]]
    cuts = (
        np.flatnonzero(
            (np.diff(src) != 1) | (np.diff(a.arm[src]) != 0) | (np.diff(other) != 0)
        )
        + 1
    )
    runs = defaultdict(list)
    minimum = 2 * tolerance
    for indices in np.split(src, cuts):
        if not len(indices):
            continue
        branch = int(a.arm[indices[0]])
        target = int(b.arm[forward[indices[0]]])
        # At a perpendicular crossing an entire run can map to one
        # point. Require progress along both centerlines.
        span = (len(indices) - 1) * a.step[branch]
        projected = abs(forward[indices[-1]] - forward[indices[0]]) * b.step[target]
        progress = min(span, projected)
        # Subtracting translated coordinates can round an exact span down.
        # Use the local coordinate scale for this inclusive boundary.
        scale = abs(a.xyz[indices[0]]).max() + minimum
        if progress > 0 and progress + _roundoff(scale) >= minimum:
            runs[branch, target].append(indices)
    return {key: np.concatenate(parts) for key, parts in runs.items()}


def _partitions(arbor, labels):
    """Partition shared branch labels by the directions leaving each junction.

    A matched stretch lies on a chain with no internal junction. Any edge
    of that chain therefore lies on the same side of every junction. Moving
    a label along the chain or subdividing it cannot change a partition.
    """
    parents = arbor.tree.parents
    markers = defaultdict(int)
    for bit, arm in enumerate(labels):
        i, j = arbor.paths[arm][:2]
        markers[i if parents[i] == j else j] |= 1 << bit
    full = (1 << len(labels)) - 1
    children = defaultdict(list)
    result = {}
    for i in arbor.tree.leaves_first:
        sides = children.pop(i, [])
        below = sum(sides)  # Child masks are disjoint.
        if i in arbor.junctions and below:
            parts = sides + ([full ^ below] if below != full else [])
            if len(parts) >= 3:
                result[tuple(sorted(parts))] = i
        through = below | markers.get(i, 0)
        if through and parents[i] != -1:
            children[parents[i]].append(through)
    return result


def _topology(a, b, matches):
    # First compare connectedness. Only compare local branching among
    # landmarks connected to one another in *both* reconstructions.
    groups = defaultdict(list)
    left, right = Counter(), Counter()
    for i, j in matches:
        x = a.tree.components[a.paths[i][0]]
        y = b.tree.components[b.paths[j][0]]
        groups[x, y].append((i, j))
        left[x] += 1
        right[y] += 1
    connected = _pairs(map(len, groups.values()))
    shared, only_a, only_b = [], [], []
    for group in groups.values():
        if len(group) < 3:
            continue
        x, y = zip(*group)
        p, q = _partitions(a, x), _partitions(b, y)
        only_a.extend(a.tree.ids[p[k]] for k in p.keys() - q.keys())
        only_b.extend(b.tree.ids[q[k]] for k in q.keys() - p.keys())
        for key in p.keys() & q.keys():
            i, j = p[key], q[key]
            shared.append(
                {
                    "reference": a.tree.ids[i],
                    "prediction": b.tree.ids[j],
                    "directions": len(key),
                    "landmarks": len(group),
                    "distance": math.dist(a.tree.xyz[i], b.tree.xyz[j]),
                }
            )
    return {
        "connected_pairs": connected,
        "split_pairs": _pairs(left.values()) - connected,
        "joined_pairs": _pairs(right.values()) - connected,
        "shared_partitions": sorted(
            shared, key=lambda x: (x["reference"], x["prediction"])
        ),
        "reference_only_partitions": sorted(only_a),
        "prediction_only_partitions": sorted(only_b),
    }


def _radius(a, b, nearest, runs, matches):
    # Compare in both directions. SWC radii stay in their original units.
    src = (
        np.concatenate([runs[pair] for pair in matches])
        if matches
        else np.empty(0, dtype=int)
    )
    r, s = a.radius[src], b.radius[nearest[src]]
    valid = np.isfinite(r) & np.isfinite(s)
    x, y = r[valid], s[valid]
    return {
        "samples": len(src),
        "positive_pairs": len(x),
        "median_absolute_difference": float(np.median(abs(x - y))) if len(x) else None,
        "median_larger_over_smaller": float(
            np.median(np.maximum(x, y) / np.minimum(x, y))
        )
        if len(x)
        else None,
    }


def score_arbor(
    reference, prediction, tolerance, spacing=(1, 1, 1), *, soma_type=None, radii=False
):
    """Count branch-pair landmarks and agreement conditional on their connectivity.

    Each component pair is assessed independently. A node can occur in
    more than one partition comparison when the other SWC is fragmented.
    """
    ref, pred, spacing = _read_pair(reference, prediction, tolerance, spacing)
    a, b = (Arbor.sample(tree, tolerance, soma_type) for tree in (ref, pred))
    ab, ba = _neighbors(a, b, tolerance), _neighbors(b, a, tolerance)
    r, s = _runs(a, b, ab, ba, tolerance), _runs(b, a, ba, ab, tolerance)
    matches = sorted(
        ((i, j) for i, j in r if (j, i) in s),
        key=lambda pair: (a.endpoints(pair[0]), b.endpoints(pair[1])),
    )
    result = dict(
        tolerance=tolerance,
        spacing=spacing.tolist(),
        soma_type=soma_type,
        reference=a.summary(i for i, j in matches),
        prediction=b.summary(j for i, j in matches),
        **_topology(a, b, matches),
        stretches=[
            {
                "reference": a.endpoints(i),
                "prediction": b.endpoints(j),
                "reference_samples": len(r[i, j]),
                "prediction_samples": len(s[j, i]),
            }
            for i, j in matches
        ],
    )
    if radii:
        result["radius"] = {
            "reference_to_prediction": _radius(a, b, ab, r, matches),
            "prediction_to_reference": _radius(
                b, a, ba, s, [(j, i) for i, j in matches]
            ),
        }
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference")
    parser.add_argument("prediction")
    parser.add_argument("--tolerance", type=float, required=True)
    parser.add_argument("--spacing", type=float, nargs=3, default=(1, 1, 1))
    parser.add_argument(
        "--soma-type", type=int, help="Exclude reviewed soma labels in both SWCs"
    )
    parser.add_argument(
        "--radii",
        action="store_true",
        help="Compare positive radii in common SWC units",
    )
    options = vars(parser.parse_args())
    try:
        print(json.dumps(score_arbor(**options), indent=2, allow_nan=False))
    except (ValueError, OSError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
