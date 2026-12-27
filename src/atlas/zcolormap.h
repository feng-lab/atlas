#pragma once

#include "zglmutils.h"
#include "zglobal.h"
#include "zparameter.h"
#include <QColor>
#include <limits>
#include <vector>

namespace nim {

class ZColorMapKey
{
public:
  ZColorMapKey(double i, const glm::col4& color);

  ZColorMapKey(double i, const glm::col4& colorL, const glm::col4& colorR);

  ZColorMapKey(double i, const glm::vec4& color);

  ZColorMapKey(double i, const glm::vec4& colorL, const glm::vec4& colorR);

  ZColorMapKey(double i, const QColor& color);

  ZColorMapKey(double i, const QColor& colorL, const QColor& colorR);

  bool operator==(const ZColorMapKey& key) const = default;

  bool operator<(const ZColorMapKey& key) const
  {
    return m_intensity < key.m_intensity;
  }

  void setColorL(const glm::col4& color);

  void setColorL(const glm::ivec4& color);

  void setColorL(const glm::vec4& color);

  void setColorL(const QColor& color);

  [[nodiscard]] glm::col4 colorL() const
  {
    return m_colorL;
  }

  [[nodiscard]] QColor qColorL() const;

  void setColorR(const glm::col4& color);

  void setColorR(const glm::ivec4& color);

  void setColorR(const glm::vec4& color);

  void setColorR(const QColor& color);

  [[nodiscard]] glm::col4 colorR() const
  {
    return m_colorR;
  }

  [[nodiscard]] QColor qColorR() const;

  [[nodiscard]] bool isSplit() const
  {
    return m_split;
  }

  void setSplit(bool split, bool useLeft = true);

  void setFloatAlphaR(double a);

  void setFloatAlphaL(double a);

  void setAlphaR(uint8_t a);

  void setAlphaL(uint8_t a);

  [[nodiscard]] double floatAlphaR() const;

  [[nodiscard]] double floatAlphaL() const;

  [[nodiscard]] uint8_t alphaR() const;

  [[nodiscard]] uint8_t alphaL() const;

  [[nodiscard]] double intensity() const
  {
    return m_intensity;
  }

  void setIntensity(double i)
  {
    m_intensity = i;
  }

  [[nodiscard]] ZColorMapKey* clone() const;

private:
  friend class ZColorMapParameter;

  friend class Z3DTransferFunctionParameter;

  double m_intensity;
  glm::col4 m_colorL;
  glm::col4 m_colorR;
  bool m_split;
};

// class for colormap. A ColorMap class should always has at least two keys
class ZColorMap : public QObject
{
  Q_OBJECT

public:
  template<class ForwardIterator>
  ZColorMap(ForwardIterator first,
            ForwardIterator last,
            const glm::col4& minColor = glm::col4(0, 0, 0, 255),
            const glm::col4& maxColor = glm::col4(255, 255, 255, 255),
            QObject* parent = nullptr);

  explicit ZColorMap(double min = 0.0,
                     double max = 255.0,
                     const glm::col4& minColor = glm::col4(0, 0, 0, 255),
                     const glm::col4& maxColor = glm::col4(255, 255, 255, 255),
                     QObject* parent = nullptr);

  template<class ForwardIterator>
  ZColorMap(ForwardIterator first,
            ForwardIterator last,
            const glm::vec4& minColor = glm::vec4(0.f, 0.f, 0.f, 1.f),
            const glm::vec4& maxColor = glm::vec4(1.f, 1.f, 1.f, 1.f),
            QObject* parent = nullptr);

  ZColorMap(double min,
            double max,
            const glm::vec4& minColor = glm::vec4(0.f, 0.f, 0.f, 1.f),
            const glm::vec4& maxColor = glm::vec4(1.f, 1.f, 1.f, 1.f),
            QObject* parent = nullptr);

  template<class ForwardIterator>
  ZColorMap(ForwardIterator first,
            ForwardIterator last,
            const QColor& minColor = QColor(0, 0, 0, 255),
            const QColor& maxColor = QColor(255, 255, 255, 255),
            QObject* parent = nullptr);

  ZColorMap(double min,
            double max,
            const QColor& minColor,
            const QColor& maxColor = QColor(0, 0, 0, 255),
            QObject* parent = nullptr);

  ZColorMap(const ZColorMap& cm);

  ZColorMap(ZColorMap&& other) noexcept;

  void swap(ZColorMap& other) noexcept;

  ZColorMap& operator=(ZColorMap other) noexcept
  {
    swap(other);
    return *this;
  }

  void reset(double min = 0.0,
             double max = 255.0,
             const glm::col4& minColor = glm::col4(0, 0, 0, 255),
             const glm::col4& maxColor = glm::col4(255, 255, 255, 255));

  template<class ForwardIterator>
  void reset(ForwardIterator first,
             ForwardIterator last,
             const glm::col4& minColor = glm::col4(0, 0, 0, 255),
             const glm::col4& maxColor = glm::col4(255, 255, 255, 255));

  template<class ForwardIterator>
  void reset(ForwardIterator first,
             ForwardIterator last,
             const glm::vec4& minColor = glm::vec4(0.f, 0.f, 0.f, 1.f),
             const glm::vec4& maxColor = glm::vec4(1.f, 1.f, 1.f, 1.f));

  void reset(double min,
             double max,
             const glm::vec4& minColor = glm::vec4(0.f, 0.f, 0.f, 1.f),
             const glm::vec4& maxColor = glm::vec4(1.f, 1.f, 1.f, 1.f));

  template<class ForwardIterator>
  void reset(ForwardIterator first,
             ForwardIterator last,
             const QColor& minColor = QColor(0, 0, 0, 255),
             const QColor& maxColor = QColor(255, 255, 255, 255));

  void reset(double min,
             double max,
             const QColor& minColor = QColor(0, 0, 0, 255),
             const QColor& maxColor = QColor(255, 255, 255, 255));

  bool operator==(const ZColorMap& cm) const;

  // CPU LUT helpers (backend-neutral)
  // Compare for equality. The generation travels with the keys on assignment
  // and swap, and changes on edits and replacement by another map.
  [[nodiscard]] uint64_t generation() const
  {
    return m_generation;
  }

  // Build a BGRA8 look-up table of the given width in CPU memory.
  void buildLUTBGRA8(std::vector<uint8_t>& out, uint32_t width) const;

  // Build an RGBA8 look-up table of the given width in CPU memory.
  // Matches Vulkan's natural `vk::Format::eR8G8B8A8Unorm` channel order.
  void buildLUTRGBA8(std::vector<uint8_t>& out, uint32_t width) const;

  double domainMin() const;

  double domainMax() const;

  glm::dvec2 domain() const
  {
    return glm::dvec2(domainMin(), domainMax());
  }

  virtual bool isValidDomainMin(double min) const;

  virtual bool isValidDomainMax(double max) const;

  // set new domain range might fail, check the validality use isValidDomain*** function
  bool setDomainMin(double min, bool rescaleKeys = false);

  bool setDomainMax(double max, bool rescaleKeys = false);

  void setDomain(double min, double max, bool rescaleKeys = false);

  void setDomain(const glm::dvec2& domain, bool rescaleKeys = false);

  glm::col4 mappedColor(double i) const;

  glm::col4 mappedColorBGRA(double i) const;

  glm::vec4 mappedFColor(double i) const;

  QColor mappedQColor(double i) const;

  glm::col4 keyColorL(size_t index) const;

  glm::vec4 keyFColorL(size_t index) const;

  QColor keyQColorL(size_t index) const;

  glm::col4 keyColorR(size_t index) const;

  glm::vec4 keyFColorR(size_t index) const;

  QColor keyQColorR(size_t index) const;

  void setKeyColorL(size_t index, const glm::col4& color);

  void setKeyColorR(size_t index, const glm::col4& color);

  void setKeyColorL(size_t index, const glm::vec4& color);

  void setKeyColorR(size_t index, const glm::vec4& color);

  void setKeyColorL(size_t index, const QColor& color);

  void setKeyColorR(size_t index, const QColor& color);

  double keyFloatAlphaL(size_t index) const;

  uint8_t keyAlphaL(size_t index) const;

  double keyFloatAlphaR(size_t index) const;

  uint8_t keyAlphaR(size_t index) const;

  void setKeyAlphaL(size_t index, uint8_t a);

  void setKeyAlphaR(size_t index, uint8_t a);

  void setKeyFloatAlphaL(size_t index, double a);

  void setKeyFloatAlphaR(size_t index, double a);

  double keyIntensity(size_t index) const;

  // note: don't call this function in a loop because this function might
  // change the order of keys and invalidate iterator
  void setKeyIntensity(size_t index, double intensity);

  bool isKeySelected(size_t index) const;

  void setKeySelected(size_t index, bool v = true);

  void deselectAllKeys();

  std::vector<size_t> selectedKeyIndexes() const;

  bool isKeySplit(size_t index) const;

  void setKeySplit(size_t index, bool v = true, bool useLeft = true);

  // fraction range [0.0 1.0]
  glm::col4 fractionMappedColor(double fraction) const;

  glm::vec4 fractionMappedFColor(double fraction) const;

  QColor fractionMappedQColor(double fraction) const;

  size_t numKeys() const
  {
    return m_keys.size();
  }

  ZColorMapKey& key(size_t index)
  {
    return m_keys[index].first;
  }

  bool hasDataRange() const
  {
    return m_hasDataRange;
  }

  double dataMin() const
  {
    return m_dataMin;
  }

  double dataMax() const
  {
    return m_dataMax;
  }

  void setDataRange(double min, double max)
  {
    m_hasDataRange = true;
    m_dataMin = min;
    m_dataMax = max;
  }

  void removeDataRange()
  {
    m_hasDataRange = false;
  }

  bool setKey(size_t index, const ZColorMapKey& key, bool select = false); // might change domain

  bool setKeys(const std::vector<ZColorMapKey>& keys); // might change domain

  ZColorMapKey& addKey(const ZColorMapKey& key, bool select = false);

  void addKeyAtIntensity(double intensity, bool select = false);

  void addKeyAtIntensity(double intensity, const glm::col4& color, bool select = false);

  void addKeyAtIntensity(double intensity, uint8_t alpha, bool select = false);

  void addKeyAtIntensity(double intensity, double alpha, bool select = false);

  void addKeyAtFraction(double fraction, const glm::col4& color, bool select = false);

  void addKeyAtFraction(double fraction, bool select = false);

  void addKeyAtFraction(double fraction, uint8_t alpha, bool select = false);

  void addKeyAtFraction(double fraction, double alpha, bool select = false);

  void updateKeys();

  bool removeDuplicatedKeys();

  bool removeSelectedKeys();

  void removeKey(const ZColorMapKey& key);

  void removeKey(size_t index);

  bool isEmpty() const
  {
    return m_keys.empty();
  }

Q_SIGNALS:
  void changed();

protected:
  void invalidateTexture()
  {
    m_generation = nextGeneration();
  }

  void clearKeys()
  {
    m_keys.clear();
  }

  virtual bool equalTo(const ZColorMap& cm) const;

private:
  static uint64_t nextGeneration() noexcept;
  uint64_t m_generation = nextGeneration();

protected:
  friend class ZColorMapParameter;

  friend class Z3DTransferFunctionParameter;

  std::vector<std::pair<ZColorMapKey, bool>> m_keys;
  using KeyIterType = std::vector<std::pair<ZColorMapKey, bool>>::iterator;
  bool m_hasDataRange;
  double m_dataMin;
  double m_dataMax;
};

template<class ForwardIterator>
ZColorMap::ZColorMap(const ForwardIterator first,
                     const ForwardIterator last,
                     const glm::col4& minColor,
                     const glm::col4& maxColor,
                     QObject* parent)
  : QObject(parent)
  , m_hasDataRange(true)
{
  m_dataMin = *(std::min_element(first, last));
  m_dataMax = *(std::max_element(first, last));
  m_dataMax = std::max(m_dataMax, m_dataMin + std::numeric_limits<double>::epsilon());
  addKey(ZColorMapKey(m_dataMin, minColor));
  addKey(ZColorMapKey(m_dataMax, maxColor));
  connect(this, &ZColorMap::changed, this, &ZColorMap::invalidateTexture);
}

template<class ForwardIterator>
ZColorMap::ZColorMap(const ForwardIterator first,
                     const ForwardIterator last,
                     const glm::vec4& minColor,
                     const glm::vec4& maxColor,
                     QObject* parent)
  : QObject(parent)
  , m_hasDataRange(true)
{
  m_dataMin = *(std::min_element(first, last));
  m_dataMax = *(std::max_element(first, last));
  m_dataMax = std::max(m_dataMax, m_dataMin + std::numeric_limits<double>::epsilon());
  addKey(ZColorMapKey(m_dataMin, minColor));
  addKey(ZColorMapKey(m_dataMax, maxColor));
  connect(this, &ZColorMap::changed, this, &ZColorMap::invalidateTexture);
}

template<class ForwardIterator>
ZColorMap::ZColorMap(const ForwardIterator first,
                     const ForwardIterator last,
                     const QColor& minColor,
                     const QColor& maxColor,
                     QObject* parent)
  : QObject(parent)
  , m_hasDataRange(true)
{
  m_dataMin = *(std::min_element(first, last));
  m_dataMax = *(std::max_element(first, last));
  m_dataMax = std::max(m_dataMax, m_dataMin + std::numeric_limits<double>::epsilon());
  addKey(ZColorMapKey(m_dataMin, minColor));
  addKey(ZColorMapKey(m_dataMax, maxColor));
  connect(this, &ZColorMap::changed, this, &ZColorMap::invalidateTexture);
}

template<class ForwardIterator>
void ZColorMap::reset(const ForwardIterator first,
                      const ForwardIterator last,
                      const glm::col4& minColor,
                      const glm::col4& maxColor)
{
  m_hasDataRange = true;
  blockSignals(true);
  clearKeys();
  m_dataMin = *(std::min_element(first, last));
  m_dataMax = *(std::max_element(first, last));
  m_dataMax = std::max(m_dataMax, m_dataMin + std::numeric_limits<double>::epsilon());
  addKey(ZColorMapKey(m_dataMin, minColor));
  addKey(ZColorMapKey(m_dataMax, maxColor));
  blockSignals(false);
  Q_EMIT changed();
}

template<class ForwardIterator>
void ZColorMap::reset(const ForwardIterator first,
                      const ForwardIterator last,
                      const glm::vec4& minColor,
                      const glm::vec4& maxColor)
{
  m_hasDataRange = true;
  blockSignals(true);
  clearKeys();
  m_dataMin = *(std::min_element(first, last));
  m_dataMax = *(std::max_element(first, last));
  m_dataMax = std::max(m_dataMax, m_dataMin + std::numeric_limits<double>::epsilon());
  addKey(ZColorMapKey(m_dataMin, minColor));
  addKey(ZColorMapKey(m_dataMax, maxColor));
  blockSignals(false);
  Q_EMIT changed();
}

template<class ForwardIterator>
void ZColorMap::reset(const ForwardIterator first,
                      const ForwardIterator last,
                      const QColor& minColor,
                      const QColor& maxColor)
{
  m_hasDataRange = true;
  blockSignals(true);
  clearKeys();
  m_dataMin = *(std::min_element(first, last));
  m_dataMax = *(std::max_element(first, last));
  m_dataMax = std::max(m_dataMax, m_dataMin + std::numeric_limits<double>::epsilon());
  addKey(ZColorMapKey(m_dataMin, minColor));
  addKey(ZColorMapKey(m_dataMax, maxColor));
  blockSignals(false);
  Q_EMIT changed();
}

// ZColormapParameter class
class ZColorMapParameter : public ZSingleValueParameter<ZColorMap>
{
  Q_OBJECT

public:
  explicit ZColorMapParameter(const QString& name, QObject* parent = nullptr);

  ZColorMapParameter(const QString& name, const ZColorMap& cm, QObject* parent = nullptr);

  template<class ForwardIterator>
  ZColorMapParameter(const QString& name,
                     ForwardIterator first,
                     ForwardIterator last,
                     const glm::col4& minColor = glm::col4(0, 0, 0, 255),
                     const glm::col4& maxColor = glm::col4(255, 255, 255, 255),
                     QObject* parent = nullptr);

  ZColorMapParameter(const QString& name,
                     double min,
                     double max,
                     const glm::col4& minColor = glm::col4(0, 0, 0, 255),
                     const glm::col4& maxColor = glm::col4(255, 255, 255, 255),
                     QObject* parent = nullptr);

  template<class ForwardIterator>
  ZColorMapParameter(const QString& name,
                     ForwardIterator first,
                     ForwardIterator last,
                     const glm::vec4& minColor = glm::vec4(0.f, 0.f, 0.f, 1.f),
                     const glm::vec4& maxColor = glm::vec4(1.f, 1.f, 1.f, 1.f),
                     QObject* parent = nullptr);

  ZColorMapParameter(const QString& name,
                     double min,
                     double max,
                     const glm::vec4& minColor = glm::vec4(0.f, 0.f, 0.f, 1.f),
                     const glm::vec4& maxColor = glm::vec4(1.f, 1.f, 1.f, 1.f),
                     QObject* parent = nullptr);

  template<class ForwardIterator>
  ZColorMapParameter(const QString& name,
                     ForwardIterator first,
                     ForwardIterator last,
                     const QColor& minColor = QColor(0, 0, 0, 255),
                     const QColor& maxColor = QColor(255, 255, 255, 255),
                     QObject* parent = nullptr);

  ZColorMapParameter(const QString& name,
                     double min,
                     double max,
                     const QColor& minColor = QColor(0, 0, 0, 255),
                     const QColor& maxColor = QColor(255, 255, 255, 255),
                     QObject* parent = nullptr);

  // ZParameter interface

public:
  void setSameAs(const ZParameter& rhs) override;

  [[nodiscard]] bool supportInterpolation() const override
  {
    return false;
  }

  [[nodiscard]] json::value jsonValue() const override;

  void readValue(const json::value& jsonValue) override;

  [[nodiscard]] json::object valueSchema() const override
  {
    // Array of keys: { intensity:number, colorL: color, colorR: color, split:boolean }
    auto makeColor = []() {
      json::object colorArraySchema;
      colorArraySchema["type"] = "array";
      json::object item; item["type"] = "number";
      colorArraySchema["items"] = item;
      colorArraySchema["minItems"] = 4;
      colorArraySchema["maxItems"] = 4;
      json::object asString; asString["type"] = "string";
      json::object any; json::array arr; arr.emplace_back(asString); arr.emplace_back(colorArraySchema); any["anyOf"] = arr;
      return any;
    };
    json::object keyObj;
    json::object props;
    props["intensity"] = json::object{{"type", "number"}};
    props["colorL"] = makeColor();
    props["colorR"] = makeColor();
    props["split"] = json::object{{"type", "boolean"}};
    keyObj["type"] = "object";
    keyObj["properties"] = props;
    json::array req; req.emplace_back("intensity"); req.emplace_back("colorL"); req.emplace_back("colorR"); req.emplace_back("split");
    keyObj["required"] = req;
    keyObj["additionalProperties"] = false;
    json::object arr;
    arr["type"] = "array";
    arr["items"] = keyObj;
    return arr;
  }

protected:
  QWidget* actualCreateWidget(QWidget* parent) override;
};

template<class ForwardIterator>
ZColorMapParameter::ZColorMapParameter(const QString& name,
                                       const ForwardIterator first,
                                       const ForwardIterator last,
                                       const glm::col4& minColor,
                                       const glm::col4& maxColor,
                                       QObject* parent)
  : ZSingleValueParameter<ZColorMap>(name, parent)
{
  m_value.reset(first, last, minColor, maxColor);
  connect(&m_value, &ZColorMap::changed, this, &ZColorMapParameter::valueChanged);
}

template<class ForwardIterator>
ZColorMapParameter::ZColorMapParameter(const QString& name,
                                       const ForwardIterator first,
                                       const ForwardIterator last,
                                       const glm::vec4& minColor,
                                       const glm::vec4& maxColor,
                                       QObject* parent)
  : ZSingleValueParameter<ZColorMap>(name, parent)
{
  m_value.reset(first, last, minColor, maxColor);
  connect(&m_value, &ZColorMap::changed, this, &ZColorMapParameter::valueChanged);
}

template<class ForwardIterator>
ZColorMapParameter::ZColorMapParameter(const QString& name,
                                       const ForwardIterator first,
                                       const ForwardIterator last,
                                       const QColor& minColor,
                                       const QColor& maxColor,
                                       QObject* parent)
  : ZSingleValueParameter<ZColorMap>(name, parent)
{
  m_value.reset(first, last, minColor, maxColor);
  connect(&m_value, &ZColorMap::changed, this, &ZColorMapParameter::valueChanged);
}

} // namespace nim
