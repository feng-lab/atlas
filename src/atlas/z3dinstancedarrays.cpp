#include "z3dinstancedarrays.h"

#include <algorithm>
#include <limits>

namespace nim {

void Z3DInstancedArrays::draw(bool picking,
                              size_t instances,
                              size_t budget,
                              GLuint cornerLocation,
                              std::span<const float> corners,
                              std::span<const uint32_t> indices,
                              std::initializer_list<Attribute> geometry,
                              std::initializer_list<Attribute> appearance)
{
  if (instances == 0) {
    return;
  }
  CHECK_GT(budget, 0u);
  budget = std::min<size_t>(budget, std::numeric_limits<GLsizei>::max());
  const size_t batches = 1 + (instances - 1) / budget;
  // The attribute slots are fixed for the lifetime of a renderer. An optional
  // attribute keeps its slot even when it is disabled or aliases its neighbor.
  constexpr size_t cornersSlot = 0;
  constexpr size_t indicesSlot = 1;
  constexpr size_t geometryStart = 2;
  const size_t colorStart = geometryStart + geometry.size();
  const size_t pickingStart = colorStart + appearance.size();
  if (m_geometryDirty) {
    while (m_batches.size() > batches) {
      m_batches.pop_back();
    }
    while (m_batches.size() < batches) {
      m_batches.emplace_back(static_cast<GLsizei>(pickingStart + appearance.size()));
    }
  }
  CHECK_EQ(m_batches.size(), batches);
  for (size_t i = 0; i < batches; ++i) {
    auto& [buffers, arrays] = m_batches[i];
    const size_t start = i * budget;
    const size_t count = std::min(budget, instances - start);
    arrays.bind(picking);
    if (m_appearanceDirty[picking]) {
      const auto bind = [&](std::initializer_list<Attribute> attributes, size_t slot, bool upload) {
        const std::byte* previous = nullptr;
        for (const auto& attr : attributes) {
          if (!attr.components) {
            glDisableVertexAttribArray(attr.location);
          } else {
            const size_t stride = attr.stride;
            CHECK_GE(attr.bytes.size() / stride, instances);
            // Solid and picking colors bind the same array at both endpoints.
            if (attr.bytes.data() != previous) {
              buffers.bind(GL_ARRAY_BUFFER, slot);
              if (upload) {
                glBufferData(GL_ARRAY_BUFFER, count * stride, attr.bytes.data() + start * stride, GL_STATIC_DRAW);
              }
              previous = attr.bytes.data();
            }
            glEnableVertexAttribArray(attr.location);
            glVertexAttribPointer(attr.location, attr.components, GL_FLOAT, GL_FALSE, attr.stride, nullptr);
            glVertexAttribDivisor(attr.location, 1);
          }
          ++slot;
        }
      };
      bind(geometry, geometryStart, m_geometryDirty);
      bind(appearance, picking ? pickingStart : colorStart, true);
      buffers.bind(GL_ARRAY_BUFFER, cornersSlot);
      if (m_geometryDirty) {
        glBufferData(GL_ARRAY_BUFFER, corners.size_bytes(), corners.data(), GL_STATIC_DRAW);
      }
      glEnableVertexAttribArray(cornerLocation);
      glVertexAttribPointer(cornerLocation, 1, GL_FLOAT, GL_FALSE, 0, nullptr);
      glVertexAttribDivisor(cornerLocation, 0);
      buffers.bind(GL_ELEMENT_ARRAY_BUFFER, indicesSlot);
      if (m_geometryDirty) {
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, indices.size_bytes(), indices.data(), GL_STATIC_DRAW);
      }
      glBindBuffer(GL_ARRAY_BUFFER, 0);
    }
    glDrawElementsInstanced(GL_TRIANGLES,
                            static_cast<GLsizei>(indices.size()),
                            GL_UNSIGNED_INT,
                            nullptr,
                            static_cast<GLsizei>(count));
    arrays.release();
  }
  m_geometryDirty = false;
  m_appearanceDirty[picking] = false;
}

} // namespace nim
