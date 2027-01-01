"""Offline, image-backed comparison of independent SWC snapshots."""

import base64
import hashlib
import json
import math
from collections import Counter
from collections.abc import Iterable
from dataclasses import dataclass
from importlib.resources import files
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import Any

from .scene_rpc import TraceVoxelBlock, export_trace_swc


@dataclass(frozen=True)
class TraceAlternative:
    title: str
    reason: str
    tree: Any  # Complete TraceGet snapshot


@dataclass(frozen=True)
class TraceReviewSite:
    title: str
    reason: str
    block: TraceVoxelBlock
    focus: tuple[int, int, int]  # Absolute XYZ voxel
    alternatives: tuple[TraceAlternative, ...] = ()


def _text(value: str) -> str:
    if not value.strip():
        raise ValueError("Supply a source, site titles and reasons for each choice")
    return value


def _snapshot(tree, path):
    # Export validates the revision, node order and parent links. Indices can
    # change across forks, so compare directed edges by their full endpoints.
    export_trace_swc(tree, path)
    points = []
    edges = Counter()
    for node in tree.nodes:
        p = node.point.position
        point = (p.x, p.y, p.z, node.point.radius, node.point.type)
        if not all(map(math.isfinite, point)):
            raise ValueError("Nonfinite SWC coordinates or radius")
        parent = points[node.parent_index] if node.HasField("parent_index") else None
        edges[parent, point] += 1
        points.append(point)
    return {
        "file": path.name,
        "sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
        "revision": tree.state.version.revision,
        "node_count": len(points),
    }, edges


def _region(site):
    b = site.block
    width = {"u1": 1, "<u2": 2, "<f4": 4, "<f8": 8}.get(b.dtype)
    if not width or len(b.data) != math.prod(b.size) * width:
        raise ValueError("Unsupported or incomplete voxel block")
    bounds = []
    for start, size, extent, focus in zip(
        b.origin, b.size, b.volume_size, site.focus, strict=True
    ):
        if not (0 <= start < start + size <= extent):
            raise ValueError("Review region outside image")
        if not isinstance(focus, int) or not start <= focus < start + size:
            raise ValueError("Focus must be an absolute voxel in the review region")
        bounds.append((start - 0.5, start + size - 0.5))
    if len(bounds) != 3:
        raise ValueError("Expected XYZ coordinates")
    return bounds


def _links(edges, bounds):
    # Keep segments crossing the volume even if neither endpoint is inside.
    # Preserve isolated roots as points. The viewer clips to the exact slab.
    return [
        (start[:3], child[:3])
        for parent, child in edges.elements()
        for start in (parent or child,)
        if all(
            max(start[i], child[i]) >= lo and min(start[i], child[i]) <= hi
            for i, (lo, hi) in enumerate(bounds)
        )
    ]


def _check_local_change(before, after, bounds):
    if before == after:
        raise ValueError("Alternative has no distinct SWC change")
    for changes in (before - after, after - before):
        for edge in changes:
            for point in edge:
                if point is not None and any(
                    not lo <= point[i] <= hi for i, (lo, hi) in enumerate(bounds)
                ):
                    raise ValueError("Changed SWC endpoints outside review region")


def export_trace_review(
    directory: Path | str,
    *,
    source: str,
    recommended: Any,
    sites: Iterable[TraceReviewSite],
    reference: Any | None = None,
) -> None:
    """Save a local viewer, review manifest and separate full SWCs in a new directory.

    Describe the image, channel and time in source. Every site must use the same
    base image coordinates. Each alternative is relative to the recommendation
    alone and must include all its changed endpoints in the supplied block.
    Supply an independent reference only after freezing the choices.
    """
    directory = Path(directory)
    with TemporaryDirectory(dir=directory.parent) as scratch:
        root = Path(scratch)
        primary, edges = _snapshot(recommended, root / "recommended.swc")
        records = []
        report = {"source": _text(source), "recommended": primary, "sites": records}
        reference_edges = Counter()
        if reference is not None:
            report["reference"], reference_edges = _snapshot(
                reference, root / "reference.swc"
            )
        views = []
        metadata = None
        for i, site in enumerate(sites, 1):
            bounds = _region(site)
            b = site.block
            current = b.source, b.volume_size, b.spacing, b.dtype
            if metadata is not None and current != metadata:
                raise ValueError("Inconsistent source metadata")
            metadata = current
            if b.source is not None:
                image, channel, time = b.source
                report.update(image_id=str(image), channel=channel, time=time)
            record = {
                "title": _text(site.title),
                "reason": _text(site.reason),
                "focus": site.focus,
                "origin": b.origin,
                "size": b.size,
                "volume_size": b.volume_size,
                "spacing": b.spacing,
                "dtype": b.dtype,
                "voxel_sha256": hashlib.sha256(b.data).hexdigest(),
                "alternatives": [],
            }
            records.append(record)
            options = []
            for j, alt in enumerate(site.alternatives, 1):
                choice, other = _snapshot(alt.tree, root / f"alternative-{i}-{j}.swc")
                _check_local_change(edges, other, bounds)
                choice.update(title=_text(alt.title), reason=_text(alt.reason))
                record["alternatives"].append(choice)
                options.append(dict(choice, links=_links(other, bounds)))
            views.append(
                dict(
                    record,
                    links=_links(edges, bounds),
                    alternatives=options,
                    reference_links=_links(reference_edges, bounds),
                    data=base64.b64encode(b.data).decode("ascii"),
                )
            )
        if not records:
            raise ValueError("Supply at least one review site")
        (root / "review.json").write_text(
            json.dumps(report, indent=2, allow_nan=False) + "\n", encoding="utf-8"
        )
        template = (
            files(__package__).joinpath("trace_review.html").read_text(encoding="utf-8")
        )
        # JSON in a script data block must not contain a literal closing tag.
        payload = json.dumps(dict(report, sites=views), separators=(",", ":")).replace(
            "<", r"\u003c"
        )
        (root / "index.html").write_text(
            template.replace("__ATLAS_REVIEW_JSON__", payload), encoding="utf-8"
        )
        directory.mkdir()
        for item in root.iterdir():
            item.rename(directory / item.name)
