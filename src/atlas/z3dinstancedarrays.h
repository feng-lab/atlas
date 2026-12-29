#pragma once

#include "z3dvertexarrayobject.h"
#include "z3dvertexbufferobject.h"

#include <array>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <vector>

namespace nim {

// Preserve the original triangle order and diagonal. Cone flags use a different encoding.
inline constexpr std::array<uint32_t, 6> kInstanceQuadIndices{0, 1, 2, 2, 1, 3};
inline constexpr std::array<float, 4> kInstanceQuadCorners{0, 2 << 4, 2, (2 << 4) | 2};

// OpenGL geometry is shared between display and picking, whichever runs first.
// Each pass has its own VAO and appearance buffers. Shader inputs use fixed
// locations so a depth-only pass can omit inactive attributes.
class Z3DInstancedArrays
{
public:
  struct Attribute
  {
    explicit Attribute(GLuint location)
      : location(location)
    {}

    template<class T>
    Attribute(GLuint location, const std::vector<T>& values)
      : location(location)
      , components(T::length())
      , stride(sizeof(T))
      , bytes(std::as_bytes(std::span(values)))
    {}

    GLuint location;
    GLint components = 0;
    GLsizei stride = 0;
    std::span<const std::byte> bytes;
  };

  void invalidateGeometry()
  {
    m_geometryDirty = true;
    m_appearanceDirty.fill(true);
  }

  void invalidateAppearance(bool picking)
  {
    m_appearanceDirty[picking] = true;
  }

  void clear()
  {
    m_batches.clear();
    invalidateGeometry();
  }

  void draw(bool picking,
            size_t instances,
            size_t budget,
            GLuint cornerLocation,
            std::span<const float> corners,
            std::span<const uint32_t> indices,
            std::initializer_list<Attribute> geometry,
            std::initializer_list<Attribute> appearance);

private:
  struct Batch
  {
    explicit Batch(GLsizei bufferCount)
      : buffers(bufferCount)
    {}

    Z3DVertexBufferObject buffers;
    Z3DVertexArrayObject arrays{2};
  };

  std::vector<Batch> m_batches;
  bool m_geometryDirty = true;
  std::array<bool, 2> m_appearanceDirty{true, true};
};

} // namespace nim
