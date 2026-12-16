#pragma once

#include "zimagearch.h"

// Select the backend before the first Eigen include, even in files that only need matrix types.
// The Apple Silicon slice uses Accelerate without LAPACKE.
#if !(defined(__APPLE__) && ATLAS_IMG_ARCH_ARM64)
#define EIGEN_USE_LAPACKE_STRICT
#endif

#ifndef Q_MOC_RUN
#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#include <Eigen/Core>
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#endif
