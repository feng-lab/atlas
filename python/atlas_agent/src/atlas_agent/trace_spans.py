"""Compare ordered neuTube candidates without assigning branch identity."""

import itertools
from dataclasses import dataclass

import numpy as np
from numpy.typing import ArrayLike
from scipy.spatial import cKDTree


def _spacing(spacing_xyz):
    spacing = np.asarray(spacing_xyz, dtype=float)
    if spacing.shape != (3,) or not np.isfinite(spacing).all() or np.any(spacing <= 0):
        raise ValueError("spacing_xyz must contain three finite positive values")
    return spacing


def _refine(points, spacing, step):
    path = np.asarray(points, dtype=float)
    if (
        path.ndim != 2
        or path.shape[1] != 3
        or len(path) < 2
        or not np.isfinite(path).all()
    ):
        raise ValueError("Expected at least two finite XYZ points")
    # Native trials can repeat a point. Scaling can also round distinct
    # coordinates to the same position. Neither adds a physical span.
    physical = path * spacing
    keep = np.r_[True, np.any(physical[1:] != physical[:-1], axis=1)]
    lengths = np.hypot.reduce(np.diff(path[keep], axis=0) * spacing, axis=1)
    path = physical[keep]
    if not lengths.size or not np.isfinite(lengths).all():
        raise ValueError("Each path must have a finite, nonzero physical span")
    # Keep every corner, even when the requested step is longer than a detour.
    # A quotient just above an integer (e.g. 3 * 0.1 / 0.1) must
    # not shift every sample by subdividing the edge one extra time.
    steps = lengths / float(step)
    counts = np.maximum(1, np.ceil(steps * (1 - 8 * np.finfo(float).eps)))
    if counts.sum() >= np.iinfo(np.intp).max:
        raise ValueError("step is too small for the path length")
    # Compute both weights from integer offsets. Reversing a candidate then
    # produces identical samples even at zero tolerance.
    counts = counts.astype(np.intp)
    edges = np.repeat(np.arange(len(counts)), counts)
    starts = np.r_[0, counts.cumsum()]
    offsets = np.arange(len(edges)) - starts[edges]
    sizes = counts[edges]
    left = ((sizes - offsets) / sizes)[:, None]
    right = (offsets / sizes)[:, None]
    return np.vstack((left * path[edges] + right * path[edges + 1], path[-1]))


def _covers(tree, guide, tolerance):
    # Scaling and interpolating the two paths independently round their
    # coordinates before the distance test. Keep zero tolerance exact.
    radii = np.full(len(guide), tolerance, dtype=float)
    if tolerance > 0:
        scale = np.maximum(tolerance, np.max(np.abs(guide), axis=1))
        radii += 8 * np.finfo(float).eps * scale
    # A cell can follow the preceding guide point, candidate point or both.
    # Keep the earliest possible start so we can require a nonzero candidate span.
    previous = {}
    for row, point in enumerate(guide):
        current = {}
        for i in tree.query_ball_point(point, radii[row], return_sorted=True):
            start = min(
                previous.get(i, tree.n),
                previous.get(i - 1, tree.n),
                current.get(i - 1, tree.n),
                i if row == 0 else tree.n,
            )
            if start < tree.n:
                current[i] = start
        if not current:
            return False
        previous = current
    return any(start < end for end, start in previous.items())


def covers_trace_path(
    candidate_xyz: ArrayLike,
    guide_xyz: ArrayLike,
    *,
    spacing_xyz: ArrayLike,
    tolerance: float,
    step: float,
) -> bool:
    """Does a contiguous part of the candidate follow the entire guide in order?

    Either traversal direction is allowed. Use XYZ voxel positions and physical
    units for the tolerance and maximum sample spacing. The discrete Fréchet
    test collapses consecutive identical physical positions and retains
    every corner. Positive tolerances include coordinate roundoff. A passing
    correspondence stays within tolerance between samples too, by linear
    interpolation of paired edges.
    A coarse step can miss a valid match. A match cannot establish uniqueness,
    image support or the correct parent at a junction.
    """
    spacing = _spacing(spacing_xyz)
    if not np.isscalar(tolerance) or not np.isfinite(tolerance) or tolerance < 0:
        raise ValueError("tolerance must be finite and nonnegative")
    if not np.isscalar(step) or not np.isfinite(step) or step <= 0:
        raise ValueError("step must be finite and positive")
    candidate = cKDTree(_refine(candidate_xyz, spacing, step))
    guide = _refine(guide_xyz, spacing, step)
    return _covers(candidate, guide, tolerance) or _covers(
        candidate, guide[::-1], tolerance
    )


@dataclass(frozen=True)
class TraceSpan:
    """An ordered correspondence, with distances from each input's first node.

    Each row of arcs pairs two physical arclengths. Walk linearly in arclength
    between rows. The first column increases, the second can run backwards.
    max_radius_ratio measures larger over smaller at the worst paired point,
    or None for a stretch with a zero SWC radius.
    """

    arcs: np.ndarray
    max_distance: float
    max_radius_ratio: float | None


def _path(points, *, allow_zero_radius):
    path = np.array(points, dtype=float, copy=True)
    if (
        path.ndim != 2
        or path.shape[1] != 4
        or len(path) < 2
        or not np.isfinite(path).all()
        or np.any(path[:, 3] < 0)
        or (not allow_zero_radius and np.any(path[:, 3] == 0))
    ):
        raise ValueError("Expected at least two finite XYZ points with positive radii")
    # Make tie-breaking and the sampling lattice independent of traversal.
    reverse = False
    for left, right in zip(path, path[::-1], strict=True):
        if not np.array_equal(left[:3], right[:3]):
            reverse = tuple(right[:3]) < tuple(left[:3])
            break
    return (path[::-1] if reverse else path), reverse


def _sample(path, step):
    edges = np.diff(path[:, :3], axis=0)
    arc = np.r_[0, np.cumsum(np.hypot.reduce(edges, axis=1))]
    if not np.isfinite(arc[-1]) or np.any(np.diff(arc) <= 0):
        raise ValueError("Each path edge must advance in physical arclength")
    count = np.ceil(arc[-1] / step)
    if not np.isfinite(count) or count >= np.iinfo(np.intp).max:
        raise ValueError("step is too small for the path length")
    # Preserve the pitch along the common trunk when one fit grows farther.
    # An almost integral length / step must not move every interior sample.
    samples = np.arange(int(count)) * step
    samples = np.r_[samples[samples < arc[-1]], arc[-1]]
    return arc, samples, _interpolate(path, arc, samples)[:, :3]


def _interpolate(path, arc, positions):
    return np.column_stack([np.interp(positions, arc, col) for col in path.T])


def _nearest(source, target, tolerance):
    # Do not choose between two disjoint nearby parts of a folded path.
    tree = cKDTree(target)
    nearest = np.full(len(source), -1, dtype=np.intp)
    for i, point in enumerate(source):
        hits = tree.query_ball_point(point, tolerance)
        if hits and max(hits) - min(hits) + 1 == len(hits):
            indices = np.arange(min(hits), max(hits) + 1)
            distance = np.hypot.reduce(target[indices] - point, axis=1)
            # On parallel tracks offset by half a sample, always taking
            # the lower index leaves only one reciprocal pair. Prefer
            # similar progress from the canonical starts for exact ties.
            tied = indices[distance == distance.min()]
            nearest[i] = tied[np.abs(tied - i).argmin()]
    return nearest


def _runs(ab, ba):
    # Each anchor must be the other's nearest sample. Require successive
    # anchors in both orders and never jump over a missing or ambiguous sample.
    a = np.flatnonzero((ab >= 0) & (ba[ab] == np.arange(len(ab))))
    if len(a) < 2:
        return
    b = ab[a]
    ranks = np.argsort(np.argsort(b))
    ok = np.abs(np.diff(ranks)) == 1
    for indices, mapping in ((a, ab), (b, ba)):
        gaps = np.cumsum(mapping < 0)
        ok &= np.diff(gaps[indices]) == 0
    # A reversal splits the correspondence, even if both visits are nearby.
    directions = np.where(ok, np.sign(np.diff(b)), 0)
    cuts = np.r_[0, np.flatnonzero(np.diff(directions)) + 1, len(directions)]
    for lo, hi in itertools.pairwise(cuts):
        if directions[lo]:
            yield a[lo : hi + 1], b[lo : hi + 1]


def _events(first, second, a, b):
    # The anchor pairs define a piecewise linear map between arclengths.
    # Add every original vertex of both paths so neither path can bend
    # between checks. Keep vertex arclengths exact on their own path.
    events = [np.column_stack((a, b))]
    for arc, src, dst, swap in ((first, a, b, False), (second, b, a, True)):
        if src[-1] < src[0]:
            src, dst = src[::-1], dst[::-1]
        interior = arc[(arc > src[0]) & (arc < src[-1])]
        mapped = np.interp(interior, src, dst)
        columns = (mapped, interior) if swap else (interior, mapped)
        events.append(np.column_stack(columns))
    return np.unique(np.concatenate(events), axis=0)


def _directions(path, arc, positions):
    # Use original edges even when two vertex events nearly coincide.
    low = np.minimum(positions[:-1], positions[1:])
    indices = np.searchsorted(arc[1:], low, side="right")
    # A mapped knot can round to the final endpoint. The zero-length
    # interval will be excluded by the progress check on both columns.
    indices = np.minimum(indices, len(path) - 2)
    edges = path[indices + 1, :3] - path[indices, :3]
    return edges if positions[-1] > positions[0] else -edges


def validate_span_options(spacing_xyz, *, tolerance, step, max_angle_degrees):
    """Check settings even when no two paths are close enough to compare."""
    spacing = _spacing(spacing_xyz)
    for name, value in (
        ("step", step),
        ("tolerance", tolerance),
        ("max_angle_degrees", max_angle_degrees),
    ):
        x = np.asarray(value)
        if x.ndim or x.dtype.kind not in "iuf" or not np.isfinite(x):
            raise ValueError(f"{name} must be a finite number")
    if step <= 0 or tolerance < 0 or not 0 <= max_angle_degrees < 90:
        raise ValueError("Require step > 0, tolerance >= 0 and angle in [0, 90)")
    return spacing


def match_trace_spans(
    first_xyzr: ArrayLike,
    second_xyzr: ArrayLike,
    *,
    spacing_xyz: ArrayLike,
    tolerance: float,
    step: float,
    max_angle_degrees: float,
    allow_zero_radius: bool = False,
) -> list[TraceSpan]:
    """Find local shared stretches in either traversal direction.

    Each input must follow one path in absolute XYZ voxel coordinates with
    positive radii in the same units on both paths. Split trees at forks
    and omit repeated consecutive positions. For SWCs with missing radii,
    allow_zero_radius keeps the position comparison but omits the radius
    ratio on any stretch containing a zero.
    Use physical units for tolerance and the maximum sample spacing step.
    The angle bound applies to the aligned physical directions of both paths.

    Reciprocal sampled anchors propose correspondences. Check separation
    and direction continuously over each paired interval. Return every
    passing stretch, including short coincidences. Sampling can miss short
    overlaps and cannot distinguish parallel fibers within tolerance.
    """
    spacing = validate_span_options(
        spacing_xyz, tolerance=tolerance, step=step, max_angle_degrees=max_angle_degrees
    )
    first, reverse_first = _path(first_xyzr, allow_zero_radius=allow_zero_radius)
    second, reverse_second = _path(second_xyzr, allow_zero_radius=allow_zero_radius)
    origin = np.minimum(first[0, :3], second[0, :3])
    for path in (first, second):
        path[:, :3] = (path[:, :3] - origin) * spacing
    s, a, x = _sample(first, step)
    t, b, y = _sample(second, step)
    result = []
    for i, j in _runs(_nearest(x, y, tolerance), _nearest(y, x, tolerance)):
        pairs = _events(s, t, a[i], b[j])
        p = _interpolate(first, s, pairs[:, 0])
        q = _interpolate(second, t, pairs[:, 1])
        distance = np.hypot.reduce(p[:, :3] - q[:, :3], axis=1)
        smaller = np.minimum(p[:, 3], q[:, 3])
        larger = np.maximum(p[:, 3], q[:, 3])
        u = _directions(first, s, pairs[:, 0])
        v = _directions(second, t, pairs[:, 1])
        angle = np.arctan2(np.hypot.reduce(np.cross(u, v), axis=1), (u * v).sum(axis=1))
        nearby = distance <= tolerance
        aligned = angle <= np.deg2rad(float(max_angle_degrees))
        if reverse_first:
            pairs[:, 0] = s[-1] - pairs[:, 0]
        if reverse_second:
            pairs[:, 1] = t[-1] - pairs[:, 1]
        direction = np.sign(pairs[-1] - pairs[0])
        advancing = np.all(np.diff(pairs, axis=0) * direction > 0, axis=1)
        keep = nearby[:-1] & nearby[1:] & aligned & advancing
        # On a pair of straight pieces, distance is convex and the ratio of
        # positive linear radii is monotone. Their maxima occur at vertices.
        changes = np.flatnonzero(np.diff(np.r_[False, keep, False]))
        for lo, hi in changes.reshape(-1, 2):
            span = slice(lo, hi + 1)
            arcs = pairs[span]
            result.append(
                TraceSpan(
                    arcs[::-1] if reverse_first else arcs,
                    float(distance[span].max()),
                    float((larger[span] / smaller[span]).max())
                    if smaller[span].min() > 0
                    else None,
                )
            )
    return result[::-1] if reverse_first else result


class TracePath:
    """A saved chain or tree path with physical arclength and native XYZR."""

    def __init__(self, points_xyzr, spacing_xyz):
        self.spacing = _spacing(spacing_xyz)
        points = np.asarray(points_xyzr, dtype=float)
        if (
            points.ndim != 2
            or points.shape[1] != 4
            or not len(points)
            or not np.isfinite(points).all()
            or np.any(points[:, 3] < 0)
        ):
            raise ValueError("Expected finite XYZR rows with nonnegative radii")
        xyz = points[:, :3]
        self.low, self.high = xyz.min(axis=0), xyz.max(axis=0)
        # A repeated position adds no arclength. If its radius disagrees,
        # suppress the radius comparison rather than favoring one traversal.
        lengths = np.hypot.reduce(np.diff(xyz, axis=0) * self.spacing, axis=1)
        self.points = points[np.r_[True, lengths > 0]]
        conflicts = (lengths == 0) & (np.diff(points[:, 3]) != 0)
        if conflicts.any():
            self.points[(lengths > 0).cumsum()[conflicts], 3] = 0
        self.arc = np.r_[0.0, lengths[lengths > 0].cumsum()]
        if not np.isfinite(self.arc[-1]) or np.any(np.diff(self.arc) <= 0):
            raise ValueError("Expected finite increasing physical arclength")

    def at(self, arc):
        """Interpolate one point or a sequence at distances from the start."""
        return np.stack(
            [np.interp(arc, self.arc, col) for col in self.points.T], axis=-1
        )

    def matches(self, other, *, tolerance, step, max_angle_degrees):
        """Compare saved paths, skipping isolated points and separated boxes."""
        if not np.array_equal(self.spacing, other.spacing):
            raise ValueError("Expected common spacing")
        gap = np.maximum(self.low - other.high, other.low - self.high)
        if min(len(self.points), len(other.points)) < 2 or np.any(
            gap * self.spacing > tolerance
        ):
            return []
        return match_trace_spans(
            self.points,
            other.points,
            spacing_xyz=self.spacing,
            tolerance=tolerance,
            step=step,
            max_angle_degrees=max_angle_degrees,
            allow_zero_radius=True,
        )


def span_record(span, first, second):
    """Report corresponding endpoints in physical arclength and voxel XYZ."""
    # The matcher accumulates arclength in a canonical direction relative
    # to a shared origin. Roundoff at the end cannot extend the saved path.
    a, b = np.minimum(span.arcs[[0, -1]], [first.arc[-1], second.arc[-1]]).T
    return {
        "first_arc": a.tolist(),
        "second_arc": b.tolist(),
        "first_xyz": first.at(a)[:, :3].tolist(),
        "second_xyz": second.at(b)[:, :3].tolist(),
        "reversed": bool(b[-1] < b[0]),
        "max_distance": span.max_distance,
        "max_radius_ratio": span.max_radius_ratio,
    }
