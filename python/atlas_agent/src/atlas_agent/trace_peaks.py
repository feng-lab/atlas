"""Find competing intensity peaks in a transverse image section."""

from dataclasses import dataclass

import numpy as np
from numpy.typing import ArrayLike


@dataclass(frozen=True)
class SectionPeak:
    """One measured maximum and the intensity at which it loses isolation."""

    row: int
    column: int
    intensity: float
    spill_level: float
    plateau_size: int

    @property
    def prominence(self) -> float:
        """Intensity drop to the spill level, in the original signal units."""
        return self.intensity - self.spill_level


def find_section_peaks(section: ArrayLike) -> list[SectionPeak]:
    """Find all interior peaks with positive prominence in a sampled 2D grid.

    Lower a threshold from each peak. Its spill level is the first threshold
    at which eight-connected pixels at or above the threshold reach another
    peak at least as bright, a frame edge or a pixel next to a NaN. Treating
    those boundaries as escapes makes incomplete sections conservative.

    A connected flat top counts once. Its representative is the first pixel
    in row-major order. Index the corresponding section XYZ grid with
    [peak.row, peak.column] to recover its position. Results are sorted by
    decreasing prominence, breaking ties by row and then column.
    """
    image = np.asarray(section)
    if image.ndim != 2 or not image.size or image.dtype.kind not in "iuf":
        raise ValueError("section must be a nonempty real numeric 2D array")
    if np.isinf(image).any():
        raise ValueError("section must contain finite intensities or NaNs")

    # The padding and every missing sample belong to the same exterior
    # component, rooted at pixel 0. It wins every merge it participates in.
    stride = image.shape[1] + 2
    offsets = (-stride - 1, -stride, -stride + 1, -1, 1, stride - 1, stride, stride + 1)
    values = np.pad(image, 1).ravel().tolist()
    values[0] = np.inf
    pixels = np.flatnonzero(np.pad(np.isfinite(image), 1)).tolist()
    parent = [0] * len(values)
    for pixel in pixels:
        parent[pixel] = -1  # Below the current threshold.
    plateau = [1] * len(values)
    peaks = {}

    def root(i):
        while parent[i] != i:
            parent[i] = parent[parent[i]]
            i = parent[i]
        return i

    def record(i, level):
        if values[i] > level and i not in peaks:
            row, col = divmod(i, stride)
            peaks[i] = SectionPeak(row - 1, col - 1, values[i], level, plateau[i])

    # Each component's root is its brightest pixel, with row-major tie
    # breaking. Process higher thresholds first so each spill is final.
    pixels.sort(key=values.__getitem__, reverse=True)
    for pixel in pixels:
        level = values[pixel]
        parent[pixel] = pixel
        a = pixel
        for offset in offsets:
            neighbor = pixel + offset
            if parent[neighbor] < 0:
                continue
            b = root(neighbor)
            if a == b:
                continue
            if values[b] > values[a] or (values[b] == values[a] and b < a):
                a, b = b, a
            if values[a] == values[b] == level:
                plateau[a] += plateau[b]
            else:
                record(b, level)
                # Distinct equal-height peaks lose isolation together.
                if values[a] == values[b]:
                    record(a, level)
            parent[b] = a

    return sorted(peaks.values(), key=lambda p: (-p.prominence, p.row, p.column))
