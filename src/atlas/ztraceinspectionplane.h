#pragma once

#include "zlog.h"
#include "ztraceinspection.h"

#include <QBuffer>
#include <QImage>
#include <QPainter>

#include <array>
#include <cmath>
#include <span>
#include <stdexcept>

namespace nim {

// CPU-only PNG rendering on the worker holding the inspection. Each plane
// borrows its grayscale pixels so exporting overlays never changes the source.
struct ZTraceInspectionPlane
{
  struct Node
  {
    glm::dvec3 point;
    size_t parent; // A root refers to itself so even isolated roots are drawn.
  };

  const ZTraceInspection& views;
  int u, v;
  std::span<const uint8_t> pixels;

  [[nodiscard]] static std::array<ZTraceInspectionPlane, 3> planes(const ZTraceInspection& views)
  {
    return {
      {{views, 0, 1, views.xy}, {views, 0, 2, views.xz}, {views, 1, 2, views.yz}}
    };
  }

  // Pending proposals retain the original antialiased stroke. If the path
  // misses the slab entirely, the PNG is identical to the source PNG.
  [[nodiscard]] QByteArray png(std::span<const glm::dvec3> proposal = {}) const
  {
    auto image = grayscale();
    QPainter painter;
    for (size_t i = 1; i < proposal.size(); ++i) {
      const auto line = views.projectEdge(proposal[i - 1], proposal[i], u, v);
      if (!line) {
        continue;
      }
      if (!painter.isActive()) {
        image = image.convertToFormat(QImage::Format_RGB32);
        if (image.isNull() || !painter.begin(&image)) {
          throw std::runtime_error("Could not draw the inspection proposal");
        }
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(QColor(255, 80, 12), 1., Qt::SolidLine, Qt::RoundCap));
      }
      painter.drawLine(QPointF(line->first.x, line->first.y), QPointF(line->second.x, line->second.y));
    }
    if (painter.isActive()) {
      painter.end();
    }
    return encode(image);
  }

  [[nodiscard]] QByteArray overlayPng(std::span<const Node> nodes, std::span<const glm::dvec3> trial) const
  {
    auto image = grayscale().convertToFormat(QImage::Format_RGB32);
    if (image.isNull()) {
      throw std::bad_alloc();
    }
    for (const auto& node : nodes) {
      CHECK_LT(node.parent, nodes.size());
      drawEdge(image, nodes[node.parent].point, node.point, qRgb(0, 229, 199));
    }
    for (size_t i = 0; i < trial.size(); ++i) {
      drawEdge(image, trial[i ? i - 1 : i], trial[i], qRgb(255, 145, 74));
    }
    return encode(image);
  }

private:
  [[nodiscard]] QImage grayscale() const
  {
    const int width = views.size[u], height = views.size[v];
    CHECK_EQ(pixels.size(), size_t(width) * height);
    return {pixels.data(), width, height, width, QImage::Format_Grayscale8};
  }

  [[nodiscard]] static QByteArray encode(const QImage& image)
  {
    QBuffer buffer;
    if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG")) {
      throw std::runtime_error("Could not encode inspection plane");
    }
    return buffer.data();
  }

  void drawEdge(QImage& image, glm::dvec3 a, glm::dvec3 b, QRgb color) const
  {
    const auto line = views.projectEdge(a, b, u, v);
    if (!line) {
      return;
    }
    const auto pixel = [&](glm::dvec2 p, glm::dvec2 other, bool open) {
      // At an excluded face, use the pixel approached from inside the edge.
      // Integer coordinates are pixel boundaries in the projected frame.
      if (open) {
        for (int i = 0; i < 2; ++i) {
          if (p[i] > other[i]) {
            p[i] = std::nextafter(p[i], other[i]);
          }
        }
      }
      return glm::ivec2(glm::clamp(p, glm::dvec2(0), glm::dvec2(image.width() - 1, image.height() - 1)));
    };
    auto p = pixel(line->first, line->second, line->firstOpen);
    const auto q = pixel(line->second, line->first, line->secondOpen);
    // Bresenham keeps one exact color per voxel, including point samples
    // and positions beyond QPainter's signed 16-bit raster coordinate range.
    const int64_t dx = std::abs(q.x - p.x), dy = -std::abs(q.y - p.y);
    int64_t error = dx + dy;
    while (true) {
      reinterpret_cast<QRgb*>(image.scanLine(p.y))[p.x] = color;
      if (p == q) {
        break;
      }
      const auto twice = 2 * error;
      if (twice >= dy) {
        error += dy;
        p.x += p.x < q.x ? 1 : -1;
      }
      if (twice <= dx) {
        error += dx;
        p.y += p.y < q.y ? 1 : -1;
      }
    }
  }
};

} // namespace nim
