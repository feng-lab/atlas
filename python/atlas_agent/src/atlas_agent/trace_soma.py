"""Read-only soma evidence for a complete Atlas TraceGet snapshot."""

import math
from dataclasses import dataclass
from typing import Any

_ATLAS_FRACTION = 1 / 3


@dataclass(frozen=True)
class SomaCandidates:
    """Indices belong to the input revision. Exit edges point out of the region."""

    component_size: int
    peak_indices: tuple[int, ...]
    peak_radius: float
    threshold: float
    candidate_indices: tuple[int, ...]
    exit_edges: tuple[tuple[int, int], ...]

    @property
    def peak_index(self) -> int:
        """Atlas takes the first maximum in tree traversal order."""
        return self.peak_indices[0]


def soma_candidates(
    tree: Any, *, anchor_index: int, fraction: float = _ATLAS_FRACTION
) -> SomaCandidates:
    """Find the thick region connected to the peak of the anchor's component.

    The anchor can lie anywhere on that component. Equal peaks separated by
    thinner nodes can yield different regions. Review the ties and the exits
    before editing, especially when the region covers the entire component.
    This operation leaves roots, positions and SWC types untouched.
    """
    nodes = tree.nodes
    if not tree.state.version.revision or len(nodes) != tree.state.node_count:
        raise ValueError("Soma analysis requires a complete TraceGet snapshot")
    if type(anchor_index) is not int or not 0 <= anchor_index < len(nodes):
        raise ValueError("Invalid anchor_index")
    if not 0 < fraction <= 1:
        raise ValueError("fraction must be in (0, 1]")

    neighbors = [[] for _ in nodes]
    radii = []
    for i, node in enumerate(nodes):
        if node.index != i or not node.HasField("point"):
            raise ValueError(f"Missing or out-of-order trace node at index {i}")
        radius = node.point.radius
        if not math.isfinite(radius) or radius < 0:
            raise ValueError(f"Invalid radius at trace node {i}")
        radii.append(radius)
        if node.HasField("parent_index"):
            p = node.parent_index
            if not 0 <= p < i:
                raise ValueError(f"Invalid parent at trace node {i}")
            neighbors[p].append(i)
            neighbors[i].append(p)

    component = {anchor_index}
    stack = [anchor_index]
    while stack:
        for j in neighbors[stack.pop()]:
            if j not in component:
                component.add(j)
                stack.append(j)

    peak = max(radii[i] for i in component)
    if peak == 0:
        raise ValueError("The selected component has no positive radius")
    peaks = tuple(sorted(i for i in component if radii[i] == peak))
    threshold = peak / 3 if fraction == _ATLAS_FRACTION else peak * fraction

    def qualifies(radius: float) -> bool:
        # Match ZSwc::labelSomaAndOthers at floating-point boundaries.
        if fraction == _ATLAS_FRACTION:
            return radius * 3 >= peak
        return radius >= threshold

    region = {peaks[0]}
    stack = [peaks[0]]
    exits = []
    while stack:
        i = stack.pop()
        for j in neighbors[i]:
            if j in region:
                continue
            if qualifies(radii[j]):
                region.add(j)
                stack.append(j)
            else:
                exits.append((i, j))

    return SomaCandidates(
        component_size=len(component),
        peak_indices=peaks,
        peak_radius=peak,
        threshold=threshold,
        candidate_indices=tuple(sorted(region)),
        exit_edges=tuple(sorted(exits)),
    )
