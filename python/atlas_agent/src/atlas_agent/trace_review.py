"""Compare full SWC snapshots on registered projections captured by Atlas."""

import hashlib
import json
import math
from collections import Counter
from collections.abc import Iterable
from dataclasses import dataclass
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import Any

from .scene_rpc import SceneClient, export_trace_swc
from .trace_report import write_report

_PLANES = {"xy": 2, "xz": 1, "yz": 0}


@dataclass(frozen=True)
class TraceAlternative:
    title: str
    reason: str
    tree: Any  # Complete TraceGet snapshot


@dataclass(frozen=True)
class TraceReviewSite:
    title: str
    reason: str
    radius: tuple[int, int, int]  # XYZ half-widths in voxels
    focus: tuple[int, int, int]  # Absolute XYZ voxel
    alternatives: tuple[TraceAlternative, ...] = ()
    slab_radius: tuple[int, int, int] | None = None


def _text(value: str) -> str:
    if not value.strip():
        raise ValueError("Supply a source, site titles and reasons for each choice")
    return value


def _snapshot(tree, path):
    # Export validates the revision, node order and parent links. Indices can
    # change across forks, so compare directed edges by their full endpoints.
    export_trace_swc(tree, path)
    points = []
    nodes = []
    edges = Counter()
    for node in tree.nodes:
        p = node.point.position
        point = (p.x, p.y, p.z, node.point.radius, node.point.type)
        if not all(map(math.isfinite, point)):
            raise ValueError("Nonfinite SWC coordinates or radius")
        parent = node.parent_index if node.HasField("parent_index") else None
        edges[points[parent] if parent is not None else None, point] += 1
        points.append(point)
        nodes.append((point[:3], parent))
    record = {
        "file": path.name,
        "sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
        "revision": tree.state.version.revision,
        "node_count": len(points),
    }
    return record, edges, nodes


def _check_local_change(before, after, bounds):
    if before == after:
        raise ValueError("Alternative has no distinct SWC change")
    for changes in (before - after, after - before):
        for edge in changes:
            for point in edge:
                if point is not None and any(
                    not lo <= point[i] < hi for i, (lo, hi) in enumerate(bounds)
                ):
                    raise ValueError("Changed SWC endpoints outside review region")


def _capture(client, request, nodes):
    layers = {}

    def save_layer(name, png):
        layers[name] = bytes(png)

    views = client.trace_inspect_layers(**request, nodes=nodes, save_layer=save_layer)
    return views, layers


def _site_request(site):
    _text(site.title)
    _text(site.reason)
    slab = site.radius if site.slab_radius is None else site.slab_radius
    for xyz in (site.focus, site.radius, slab):
        if len(xyz) != 3 or any(type(v) is not int or v < 0 for v in xyz):
            raise ValueError(
                "Expected three nonnegative integer voxel coordinates or radii"
            )
    if any(s > r for s, r in zip(slab, site.radius, strict=True)):
        raise ValueError("Slab radius exceeds view radius")
    return {"center": site.focus, "radius": site.radius, "slab_radius": slab}


def _site_record(site, views, layers):
    # Atlas clips to the volume. Check locality against the returned crop,
    # including the half-open voxel extent at the edge of the image.
    origin, size, bounds = [], [], []
    for axis, focus, radius in zip("xyz", site.focus, site.radius, strict=True):
        start = getattr(views.origin, axis)
        extent = getattr(views.size, axis)
        if not (
            start == max(0, focus - radius)
            and extent.is_integer()
            and focus < start + extent <= focus + radius + 1
        ):
            raise ValueError("Unexpected Atlas review bounds")
        origin.append(int(start))
        size.append(int(extent))
        bounds.append((start - 0.5, start + extent - 0.5))
    return {
        "title": site.title,
        "reason": site.reason,
        "focus": site.focus,
        "radius": site.radius,
        "slab_radius": tuple(int(getattr(views.slab_radius, k)) for k in "xyz"),
        "origin": origin,
        "size": size,
        "spacing": tuple(getattr(views.spacing, k) for k in "xyz"),
        "window": (views.window.low, views.window.high),
        "source_png_sha256": {
            name: hashlib.sha256(layers[name]).hexdigest() for name in _PLANES
        },
        "alternatives": [],
    }, bounds


def _site_panels(record, layers, recommended):
    for name, depth in _PLANES.items():
        ranges = []
        for i, axis in enumerate("XYZ"):
            start = record["origin"][i]
            end = start + record["size"][i] - 1
            if i == depth:
                center, slab = record["focus"][i], record["slab_radius"][i]
                start, end = max(start, center - slab), min(end, center + slab)
            ranges.append(f"{axis} {start}–{end}")
        yield {
            "title": f"{record['title']} · {name.upper()}",
            "note": f"Focus {tuple(record['focus'])} · " + " · ".join(ranges),
            "voxel_grid": True,
            "images": [
                {
                    "label": "Source",
                    "reason": "Atlas projection",
                    "png": layers[name],
                },
                {
                    "label": "Recommended",
                    "reason": record["reason"],
                    "png": layers[name + "_overlay"],
                    "swc": recommended["file"],
                },
            ],
        }


def _choices(root, index, site, edges, bounds, records, reference):
    # Send one complete alternative at a time, including edges whose two
    # endpoints are outside the crop. Atlas clips them to each sampled slab.
    for j, alt in enumerate(site.alternatives, 1):
        choice, other, geometry = _snapshot(
            alt.tree, root / f"alternative-{index}-{j}.swc"
        )
        _check_local_change(edges, other, bounds)
        choice.update(title=_text(alt.title), reason=_text(alt.reason))
        records.append(choice)
        yield choice, geometry
    if reference is not None:
        yield reference


def export_trace_review(
    directory: Path | str,
    *,
    client: SceneClient,
    image_id: int,
    source: str,
    recommended: Any,
    sites: Iterable[TraceReviewSite],
    reference: Any | None = None,
    channel: int = 0,
    time: int = 0,
    window: tuple[float, float] | None = None,
) -> None:
    """Capture Atlas comparisons and save an offline report with complete SWCs.

    Focus and radii use absolute XYZ voxel coordinates and half-widths.
    Each alternative must keep every changed endpoint inside its review crop.
    Supply an independent reference only after freezing the choices.
    """
    directory = Path(directory)
    if directory.exists():
        raise FileExistsError(f"Choose a new review directory: {directory}")
    with TemporaryDirectory(dir=directory.parent) as scratch:
        root = Path(scratch)
        primary, edges, nodes = _snapshot(recommended, root / "recommended.swc")
        records = []
        report = {
            "source": _text(source),
            "image_id": str(image_id),
            "channel": channel,
            "time": time,
            "recommended": primary,
            "sites": records,
        }
        comparison = None
        if reference is not None:
            ref, _, reference_nodes = _snapshot(reference, root / "reference.swc")
            report["reference"] = ref
            comparison = (
                ref | {"title": "Reference", "reason": "Independent comparison"},
                reference_nodes,
            )
        panels = []
        for i, site in enumerate(sites, 1):
            request = {
                "image_id": image_id,
                "channel": channel,
                "time": time,
                "window": window,
                **_site_request(site),
            }
            views, layers = _capture(client, request, nodes)
            record, bounds = _site_record(site, views, layers)
            if records and record["spacing"] != records[0]["spacing"]:
                raise ValueError("Inconsistent source metadata")
            records.append(record)
            site_panels = list(_site_panels(record, layers, primary))
            request["window"] = record["window"]
            for choice, geometry in _choices(
                root, i, site, edges, bounds, record["alternatives"], comparison
            ):
                current, captured = _capture(client, request, geometry)
                if current != views or any(
                    captured[name] != layers[name] for name in _PLANES
                ):
                    raise ValueError("Atlas source or projection changed during review")
                for name, panel in zip(_PLANES, site_panels, strict=True):
                    panel["images"].append(
                        {
                            "label": choice["title"],
                            "reason": choice["reason"],
                            "swc": choice["file"],
                            "png": captured[name + "_overlay"],
                        }
                    )
            panels.extend(site_panels)
        if not records:
            raise ValueError("Supply at least one review site")
        (root / "review.json").write_text(
            json.dumps(report, indent=2, allow_nan=False) + "\n", encoding="utf-8"
        )
        write_report(
            root / "index.html",
            title=source,
            summary=(
                f"Channel {channel}, time {time}. Atlas captured each source and "
                "overlay over the same voxel ranges. Download a complete SWC to inspect its radii."
            ),
            panels=panels,
        )
        directory.mkdir()
        for item in root.iterdir():
            item.rename(directory / item.name)
