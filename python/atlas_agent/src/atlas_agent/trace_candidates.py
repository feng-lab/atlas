"""Measure connected signal at increasing distances from a complete SWC."""

from collections import deque

import numpy as np
from scipy import ndimage

from .trace_exits import _path_masks
from .trace_support import _arbor_inputs
from .tracing import TraceSnapshot


def _peaks(volume, mask, origin):
    """One peak per face-connected patch, breaking ties in ZYX scan order."""
    labels, count = ndimage.label(mask)
    peaks = []
    for label, box in enumerate(ndimage.find_objects(labels, count), 1):
        indices = np.nonzero(labels[box] == label)
        values = volume[box][indices]
        peak = values.argmax()
        zyx = [
            int(i + sl.start + idx[peak]) for i, sl, idx in zip(origin, box, indices)
        ]
        peaks.append(
            {
                "xyz": zyx[::-1],
                "intensity": float(values[peak]),
                "voxel_count": int(values.size),
            }
        )
    return peaks


def _measure_level(volume, masks, threshold, stricter):
    core, inner, middle, outer = masks
    # Keep a float64 cutoff. NumPy can round a Python float down to the
    # volume dtype and introduce a spurious link at a stricter level.
    signal = volume >= threshold  # Masks already exclude nonfinite voxels.
    start = core & signal
    supported = int(np.count_nonzero(start))
    inside = ndimage.binary_propagation(start, mask=inner & signal)
    del start
    # Outside the inner surface a route cannot go back through a traced
    # shaft to borrow signal from a different branch.
    band = outer & ~inner & signal
    del signal
    contact = ndimage.binary_dilation(inside) & band & middle
    del inside
    reached = ndimage.binary_propagation(contact, mask=band)
    del band
    labels, count = ndimage.label(reached)
    del reached
    groups = []
    for label, box in enumerate(ndimage.find_objects(labels, count), 1):
        member = labels[box] == label
        origin = tuple(sl.start for sl in box)
        entries = _peaks(volume[box], member & contact[box], origin)
        distal = _peaks(volume[box], member & ~middle[box], origin)
        groups.append(
            {
                "id": label,
                "voxel_count": int(member.sum()),
                "touches_boundary": any(
                    sl.start == 0 or sl.stop == n for sl, n in zip(box, volume.shape)
                ),
                "contacts": entries,
                "distal": distal,
                "stricter_ids": [],
            }
        )
    # At fixed geometry every path at a higher threshold remains valid at
    # a lower one. A connected group therefore has one unique containing
    # group. Look up an actual member, even if the peak or topology changes.
    for group in stricter:
        index = tuple(group["contacts"][0]["xyz"][::-1])
        parent = labels[index]
        if not parent:
            raise RuntimeError("Lost a signal path while lowering the threshold")
        groups[parent - 1]["stricter_ids"].append(group["id"])
    return {
        "threshold": float(threshold),
        "supported_voxels_in_tree": supported,
        "group_count": len(groups),
        "groups_reaching_distal_band": sum(bool(g["distal"]) for g in groups),
        "distal_patch_count": sum(len(g["distal"]) for g in groups),
        "largest_distal_patch_count_in_one_group": max(
            (len(g["distal"]) for g in groups), default=0
        ),
        "boundary_group_count": sum(g["touches_boundary"] for g in groups),
        "groups": groups,
    }


def inspect_trace_candidates(
    volume_zyx,
    snapshot: TraceSnapshot,
    *,
    spacing_xyz,
    thresholds,
    offset,
    reach,
    width,
):
    """Find routes from the arbor to more distant signal at each threshold.

    Supply a full raw ZYX volume, a saved SWC, increasing raw thresholds and
    distances in spacing units. All distances start at the surface of the
    union of tapered tubes. Face-connected foreground starts inside a tube,
    crosses the offset surface into (offset, reach], then stays in (offset,
    reach + width]. Distal patches lie strictly beyond reach. Contacts mark
    the first voxels outside offset adjacent to the connected interior.
    A group can contain several contacts and distal patches. Its connectivity
    alone cannot identify the parent, direction of travel or cell of origin.
    """
    levels = np.asarray(thresholds, dtype=float)
    if (
        levels.ndim != 1
        or not levels.size
        or not np.isfinite(levels).all()
        or np.any(levels[1:] <= levels[:-1])
    ):
        raise ValueError("Expected increasing finite signal thresholds")
    offset, reach, width = map(float, (offset, reach, width))
    outer = reach + width
    if not (0 <= offset < reach < outer and np.isfinite(outer)):
        raise ValueError("Require 0 <= offset < reach and finite positive width")
    volume, topology, spacing, _, paths, clipped = _arbor_inputs(
        volume_zyx, snapshot, spacing_xyz, outer
    )
    foreground = volume >= levels[0]
    missing = 0
    if volume.dtype.kind == "f":
        finite = np.isfinite(volume)
        missing = int(volume.size - np.count_nonzero(finite))
        foreground &= finite
        del finite
    masks = _path_masks(
        foreground, paths, np.zeros(3), spacing, (0, offset, reach, outer)
    )
    del foreground
    scans = []
    for threshold in reversed(levels):
        stricter = scans[-1]["groups"] if scans else []
        scans.append(_measure_level(volume, masks, threshold, stricter))
    return {
        "summary": topology["summary"]
        | {
            "volume_size": list(volume.shape[::-1]),
            "missing_voxels": missing,
            "band_clipped": clipped,
            "entry_band_thinner_than_voxel_step": bool(reach - offset < max(spacing)),
            "distal_band_thinner_than_voxel_step": bool(width < max(spacing)),
        },
        "offset": offset,
        "reach": reach,
        "width": width,
        "levels": scans[::-1],
    }


def iter_candidate_seeds(level):
    """Visit one distal patch per group per round, retaining every peak.

    Within a group, visit larger patches first, then brighter peaks. Keep
    scan order for ties. This distributes trials across the arbor when a
    large connected region has many peaks. Order does not imply ownership.
    """
    pending = deque()
    for group in level["groups"]:
        if group["distal"]:
            peaks = sorted(
                group["distal"], key=lambda p: (-p["voxel_count"], -p["intensity"])
            )
            pending.append((group["id"], iter(peaks)))
    while pending:
        group_id, peaks = pending.popleft()
        peak = next(peaks, None)
        if peak is not None:
            yield {"group_id": group_id, **peak}
            pending.append((group_id, peaks))


def candidate_seeds(session, report, *, threshold, groups=None):
    """Select distal seed positions from a full, pinned CLI candidate report."""
    config = session.config
    if (
        report["branch"] != session.branch
        or report["snapshot_id"] != session.snapshot_id
        or report.get("snapshot_sha256") != session.snapshot_digest()
        or report["source"] != config["source"]
        or report["summary"]["spacing_xyz"] != config["spacing"]
    ):
        raise ValueError("Regenerate candidates for the current source and saved tree")
    level = next((v for v in report["levels"] if v["threshold"] == threshold), None)
    if level is None or "groups" not in level:
        raise ValueError("Choose --threshold from a full candidates report")
    if groups is not None:
        wanted = set(groups)
        if not wanted.issubset(g["id"] for g in level["groups"]):
            raise ValueError("Unknown candidate group at this threshold")
        level = level | {"groups": [g for g in level["groups"] if g["id"] in wanted]}
    seeds = [p["xyz"] for p in iter_candidate_seeds(level)]
    if not seeds:
        raise ValueError("No distal patches to trace in this selection")
    return seeds
