"""Find competing intensity peaks on connected samples."""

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

    stride = image.shape[1] + 2
    offsets = (-stride - 1, -stride, -stride + 1, -1, 1, stride - 1, stride, stride + 1)
    values = np.pad(image, 1).ravel()
    pixels = np.flatnonzero(np.pad(np.isfinite(image), 1))

    def neighbors(pixel):
        return (pixel + offset for offset in offsets)

    result = []
    for i, level, size in _peak_spills(values, pixels, neighbors):
        row, col = divmod(i, stride)
        result.append(SectionPeak(row - 1, col - 1, values[i].item(), level, size))
    return result


def _peak_spills(samples, observed, neighbors):
    """Flood a connected graph. Unobserved vertices share one exterior root."""
    # Keep integer section values exact even above float64 precision.
    values = samples.tolist()
    exterior = len(values)
    values.append(np.inf)
    pixels = observed.tolist()
    parent = [exterior] * len(values)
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
            peaks[i] = level

    # Each component's root is its brightest pixel, with vertex-index tie
    # breaking. Process higher thresholds first so each spill is final.
    pixels.sort(key=values.__getitem__, reverse=True)
    for pixel in pixels:
        level = values[pixel]
        parent[pixel] = pixel
        a = pixel
        for neighbor in neighbors(pixel):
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

    # On a complete, closed surface the last component cannot escape.
    # Its summit spans the full range unless it already met an equal peak.
    if pixels and len(pixels) == exterior:
        record(pixels[0], values[pixels[-1]])
    order = sorted(peaks, key=lambda i: (peaks[i] - values[i], i))
    return [(i, peaks[i], plateau[i]) for i in order]
