#pragma once

#include "zimginterface.h"

#include <cstddef>
#include <cstdint>

namespace nim {

uint64_t image2DResizeHighwayExtraBytes(size_t height,
                                        size_t outWidth,
                                        size_t outHeight,
                                        Interpolant interpolant,
                                        bool antialiasing,
                                        bool antialiasingForNearest,
                                        size_t maxConcurrency);

template<typename T>
bool image3DResizeHighwayFitsBudget(size_t height,
                                    size_t depth,
                                    size_t outWidth,
                                    size_t outHeight,
                                    size_t outDepth,
                                    Interpolant interpolant,
                                    bool antialiasing,
                                    bool antialiasingForNearest,
                                    uint64_t budgetBytes);

template<typename T>
void image2DResizeHighway(const T* img,
                          size_t width,
                          size_t height,
                          T* imgOut,
                          size_t outWidth,
                          size_t outHeight,
                          Interpolant interpolant,
                          bool antialiasing,
                          bool antialiasingForNearest,
                          bool useMultithreading);

// Resize consecutive, tightly packed XY planes independently with one set of filter weights.
template<typename T>
void image2DResizePlanesHighway(const T* img,
                                size_t width,
                                size_t height,
                                size_t planeCount,
                                T* imgOut,
                                size_t outWidth,
                                size_t outHeight,
                                Interpolant interpolant,
                                bool antialiasing,
                                bool antialiasingForNearest,
                                bool useMultithreading);

template<typename T>
void image3DResizeHighway(const T* img,
                          size_t width,
                          size_t height,
                          size_t depth,
                          T* imgOut,
                          size_t outWidth,
                          size_t outHeight,
                          size_t outDepth,
                          Interpolant interpolant,
                          bool antialiasing,
                          bool antialiasingForNearest,
                          bool useMultithreading);

} // namespace nim
