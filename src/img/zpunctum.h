#pragma once

#include "zeigencore.h"
#include "zimginterface.h"
#include <boost/math/constants/constants.hpp>
#include <algorithm>
#include <cmath>
#include <list>

namespace nim {

class ZPunctum
{
public:
  ZPunctum() = default;

  ZPunctum(double x, double y, double z, double r);

  ZPunctum(const Eigen::MatrixXi& loc, const Eigen::VectorXd& inten);

  ZPunctum(ZPunctum&&) = default;

  ZPunctum& operator=(ZPunctum&&) = default;

  ZPunctum(const ZPunctum&) = default;

  ZPunctum& operator=(const ZPunctum&) = default;

  void swap(ZPunctum& rhs) noexcept
  {
    name.swap(rhs.name);
    comment.swap(rhs.comment);
    std::swap(m_maxIntensity, rhs.m_maxIntensity);
    std::swap(m_meanIntensity, rhs.m_meanIntensity);
    std::swap(m_x, rhs.m_x);
    std::swap(m_y, rhs.m_y);
    std::swap(m_z, rhs.m_z);
    std::swap(m_sDevOfIntensity, rhs.m_sDevOfIntensity);
    std::swap(m_volSize, rhs.m_volSize);
    std::swap(m_mass, rhs.m_mass);
    std::swap(m_radius, rhs.m_radius);
    std::swap(m_radiusX, rhs.m_radiusX);
    std::swap(m_radiusY, rhs.m_radiusY);
    std::swap(m_radiusZ, rhs.m_radiusZ);
    std::swap(m_hasAnisotropicRadii, rhs.m_hasAnisotropicRadii);
    property1.swap(rhs.property1);
    property2.swap(rhs.property2);
    property3.swap(rhs.property3);
    std::swap(m_color, rhs.m_color);
    std::swap(m_score, rhs.m_score);
    m_voxelLocations.swap(rhs.m_voxelLocations);
    m_voxelIntensities.swap(rhs.m_voxelIntensities);
    std::swap(m_selected, rhs.m_selected);
  }

  bool operator==(const ZPunctum& rhs) const
  {
    return name == rhs.name && comment == rhs.comment && m_maxIntensity == rhs.m_maxIntensity &&
           m_meanIntensity == rhs.m_meanIntensity && m_x == rhs.m_x && m_y == rhs.m_y && m_z == rhs.m_z &&
           m_sDevOfIntensity == rhs.m_sDevOfIntensity && m_volSize == rhs.m_volSize && m_mass == rhs.m_mass &&
           m_radius == rhs.m_radius && m_radiusX == rhs.m_radiusX && m_radiusY == rhs.m_radiusY &&
           m_radiusZ == rhs.m_radiusZ && m_hasAnisotropicRadii == rhs.m_hasAnisotropicRadii &&
           property1 == rhs.property1 && property2 == rhs.property2 &&
           property3 == rhs.property3 && m_color == rhs.m_color && m_score == rhs.m_score &&
           m_voxelLocations == rhs.m_voxelLocations && m_voxelIntensities == rhs.m_voxelIntensities;
  }

  // compute fields: x, y, z, sDevOfIntensity, maxIntensity, meanIntensity, volSize,
  // mass, radius, score from voxels list. voxelLocations and voxelIntensities must
  // not be empty and must have same number of elements.
  // parameter conf is used to estimate radius of punctum (model punctum as gaussian)
  void updateFromVoxelsList(double conf = 0.95);

  [[nodiscard]] bool containsSignal() const
  {
    return m_voxelLocations.rows() > 0 && m_voxelLocations.rows() == m_voxelIntensities.size();
  }

  // merge input puncta into one punctum,
  // if one of the input puncta doesn't have signal, other puncta's signal will be ignored and the merged
  // punctum will not have signal.
  // after merging, returned punctum will have detection score of 1.0
  template<class InputIterator>
  static ZPunctum merge(InputIterator first, InputIterator last, double conf = 0.95);

  // merge input punctum into current punctum, if input punctum don't have signal while current punctum has, do nothing
  // after merging, current punctum will have detection score of 1.0
  void mergeWith(const ZPunctum& other, double conf = 0.95);

  // use gmm to split this punctum into num puncta, image signal (voxelLocations and voxelIntensities) must exist,
  // otherwise return empty list. depends on image signal, returned list size might be less than num
  [[nodiscard]] std::list<ZPunctum> split(size_t num, double conf = 0.95) const;

  [[nodiscard]] double x() const
  {
    return m_x;
  }

  [[nodiscard]] double y() const
  {
    return m_y;
  }

  [[nodiscard]] double z() const
  {
    return m_z;
  }

  [[nodiscard]] double sDevOfIntensity() const
  {
    return m_sDevOfIntensity;
  }

  [[nodiscard]] double maxIntensity() const
  {
    return m_maxIntensity;
  }

  [[nodiscard]] double meanIntensity() const
  {
    return m_meanIntensity;
  }

  [[nodiscard]] size_t volSize() const
  {
    return m_volSize;
  }

  [[nodiscard]] double mass() const
  {
    return m_mass;
  }

  [[nodiscard]] double radius() const
  {
    return m_radius;
  }

  [[nodiscard]] double radiusX() const
  {
    return m_radiusX;
  }

  [[nodiscard]] double radiusY() const
  {
    return m_radiusY;
  }

  [[nodiscard]] double radiusZ() const
  {
    return m_radiusZ;
  }

  [[nodiscard]] bool hasAnisotropicRadii() const
  {
    return m_hasAnisotropicRadii;
  }

  [[nodiscard]] const col4& color() const
  {
    return m_color;
  }

  [[nodiscard]] double score() const
  {
    return m_score;
  }

  [[nodiscard]] const Eigen::MatrixXi& voxelLocations() const
  {
    return m_voxelLocations;
  }

  [[nodiscard]] const Eigen::VectorXd& voxelIntensities() const
  {
    return m_voxelIntensities;
  }

  void setX(double n)
  {
    m_x = n;
  }

  void setY(double n)
  {
    m_y = n;
  }

  void setZ(double n)
  {
    m_z = n;
  }

  void setSDevOfIntensity(double n)
  {
    m_sDevOfIntensity = n;
  }

  void setMaxIntensity(double n)
  {
    m_maxIntensity = n;
  }

  void setMeanIntensity(double n)
  {
    m_meanIntensity = n;
  }

  void setVolSize(size_t n)
  {
    m_volSize = n;
  }

  void setMass(double n)
  {
    m_mass = n;
  }

  void setRadius(double n)
  {
    m_radius = n;
    m_radiusX = n;
    m_radiusY = n;
    m_radiusZ = n;
    m_hasAnisotropicRadii = false;
  }

  void setRadii(double rx, double ry, double rz)
  {
    m_radiusX = rx;
    m_radiusY = ry;
    m_radiusZ = rz;
    m_hasAnisotropicRadii = true;
    m_radius = std::max({m_radiusX, m_radiusY, m_radiusZ});
  }

  void setColor(const col4& n)
  {
    m_color = n;
  }

  void setVoxelLocations(const Eigen::MatrixXi& l)
  {
    m_voxelLocations = l;
  }

  void setVoxelIntensities(const Eigen::VectorXd& i)
  {
    m_voxelIntensities = i;
  }

  void setScore(double s)
  {
    m_score = s;
  }

  void translate(double dx, double dy, double dz)
  {
    m_x += dx;
    m_y += dy;
    m_z += dz;
  }

  // update radius from volSize
  void updateRadius()
  {
    using namespace boost::math::double_constants;
    m_radius = std::pow(m_volSize / four_thirds_pi, 1.0 / 3.0);
    m_radiusX = m_radius;
    m_radiusY = m_radius;
    m_radiusZ = m_radius;
    m_hasAnisotropicRadii = false;
  }

  // update volSize from radius
  void updateVolSize()
  {
    using namespace boost::math::double_constants;
    m_volSize = four_thirds_pi * m_radius * m_radius * m_radius;
  }

  // update mass
  void updateMass()
  {
    m_mass = m_volSize * m_meanIntensity;
  }

  [[nodiscard]] std::string toString() const
  {
    if (!m_hasAnisotropicRadii || (m_radiusX == m_radiusY && m_radiusX == m_radiusZ)) {
      return fmt::format("Puncta ({}): ({}, {}, {}, {})", name, m_x, m_y, m_z, m_radius);
    }
    return fmt::format("Puncta ({}): ({}, {}, {}, [{}, {}, {}])", name, m_x, m_y, m_z, m_radiusX, m_radiusY, m_radiusZ);
  }

  [[nodiscard]] bool isSelected() const
  {
    return m_selected;
  }

  void setSelected(bool v)
  {
    m_selected = v;
  }

public:
  std::string name;
  std::string comment;
  std::string property1;
  std::string property2;
  std::string property3;

private:
  friend class ZPunctaIO;

  double m_maxIntensity = 255;
  double m_meanIntensity = 255;
  double m_x = -1;
  double m_y = -1;
  double m_z = -1;
  double m_sDevOfIntensity = 0;
  size_t m_volSize = 33;
  double m_mass = 8415;
  double m_radius = 2.0; // radius
  double m_radiusX = 2.0;
  double m_radiusY = 2.0;
  double m_radiusZ = 2.0;
  bool m_hasAnisotropicRadii = false;
  col4 m_color{0, 255, 255};
  double m_score = 1.0; // detection score [-1.0 1.0]

  // info of voxels belong to this punctum
  Eigen::MatrixXi m_voxelLocations; // n x 3 matrix
  Eigen::VectorXd m_voxelIntensities;

  bool m_selected = false;
};

//   template  //
template<class InputIterator>
ZPunctum ZPunctum::merge(InputIterator first, InputIterator last, double conf)
{
  CHECK(first != last);
  bool hasSignal = true;
  InputIterator it = first;
  for (; it != last; ++it) {
    hasSignal = hasSignal && it->containsSignal();
    if (!hasSignal) {
      break;
    }
  }
  ZPunctum res(*first);
  if (hasSignal) {
    it = first;
    ++it;
    for (; it != last; ++it) {
      res.m_voxelIntensities.conservativeResize(res.m_voxelIntensities.size() + (*it).m_voxelIntensities.size());
      res.m_voxelIntensities.tail((*it).m_voxelIntensities.size()) = (*it).m_voxelIntensities;
      res.m_voxelLocations.conservativeResize(res.m_voxelLocations.rows() + (*it).m_voxelLocations.rows(),
                                              Eigen::NoChange);
      res.m_voxelLocations.bottomRows((*it).m_voxelLocations.rows()) = (*it).m_voxelLocations;
    }
    res.updateFromVoxelsList(conf);
  } else {
    res.m_voxelLocations = Eigen::MatrixXi();
    res.m_voxelIntensities = Eigen::VectorXd();
    it = first;
    ++it;
    res.m_x *= res.m_volSize;
    res.m_y *= res.m_volSize;
    res.m_z *= res.m_volSize;
    for (; it != last; ++it) {
      res.m_volSize += (*it).m_volSize;
      res.m_sDevOfIntensity = std::max((*it).m_sDevOfIntensity, res.m_sDevOfIntensity); // no better way..
      res.m_x += (*it).m_x * (*it).m_volSize;
      res.m_y += (*it).m_y * (*it).m_volSize;
      res.m_z += (*it).m_z * (*it).m_volSize;
      res.m_maxIntensity = std::max((*it).m_maxIntensity, res.m_maxIntensity);
      res.m_mass += (*it).m_mass;
    }
    res.m_x /= res.m_volSize;
    res.m_y /= res.m_volSize;
    res.m_z /= res.m_volSize;
    res.m_meanIntensity = res.mass() / res.volSize();
    res.m_score = 1.0;
    res.updateRadius();
  }
  return res;
}

} // namespace nim
