#include "zcutspanparameter.h"

#include "zspanslider.h"
#include "zwidgetsgroup.h"
#include <QVBoxLayout>
#include <QGroupBox>
#include <QLabel>
#include <QSignalBlocker>
#include <cmath>

namespace nim {

ZCutSpanParameter::ZCutSpanParameter(const QString& name, glm::vec2 value, float min, float max, QObject* parent)
  : ZFloatSpanParameter(name, value, min, max, parent)
  , m_mode(QStringLiteral("Mode"))
  , m_pinLower(QStringLiteral("Pin Lower"), true)
  , m_pinUpper(QStringLiteral("Pin Upper"), true)
  , m_normalized(QStringLiteral("Normalized [0..1]"), glm::dvec2(0.0, 1.0), 0.0, 1.0)
{
  // Populate mode options: 0=Absolute,1=TrackEdges,2=Normalized
  m_mode.clearOptions();
  m_mode.addOptionsWithData(std::make_pair(QStringLiteral("Absolute"), 0),
                            std::make_pair(QStringLiteral("Track Edges"), 1),
                            std::make_pair(QStringLiteral("Normalized [0..1]"), 2));
  m_mode.select(QStringLiteral("Track Edges"));

  // Default: show full range and follow edges
  m_pinLower.setValue(true);
  m_pinUpper.setValue(true);

  m_normalized.setSingleStep(0.001);
  // Rich descriptions for LLMs and UI help
  this->setDescription(QStringLiteral(
    "Cut span bundle with labeled fields:\n"
    "- Range FloatSpan: absolute [lower, upper] in world units; clamped to [min, max].\n"
    "- Mode StringIntOption: one of {Absolute, Track Edges, Normalized [0..1]}.\n"
    "- Pin Lower Bool / Pin Upper Bool: Track Edges only — pin endpoints to moving min/max on bounds change.\n"
    "- Normalized [0..1] DoubleSpan: fractions f0,f1 used by Normalized mode.\n\n"
    "Evaluation formulas on bounds change (applyBounds):\n"
    "- Absolute: newLower = clamp(oldLower, min, max); newUpper = clamp(oldUpper, min, max).\n"
    "- Track Edges: newLower = (PinLower ? min : clamp(oldLower, min, max));\n"
    "               newUpper = (PinUpper ? max : clamp(oldUpper, min, max)).\n"
    "- Normalized [0..1]: newLower = min + (max-min)*f0; newUpper = min + (max-min)*f1.\n\n"
    "Defaults: Mode = Track Edges; Pin Lower = ON; Pin Upper = ON (shows full range and follows edges).\n"
    "UI: Track Edges disables pinned endpoints; Normalized disables Range (derived from fractions).\n"
    "Tip: To keep a proportional window, choose Normalized and set fractions (e.g., 0.1 to 0.9)."));

  // Range row is labeled in the widget layout; no separate proxy parameter
  m_mode.setDescription(QStringLiteral(
    "Binding behavior when bounds change: Absolute | Track Edges | Normalized [0..1]. See parameter description for formulas."));
  m_pinLower.setDescription(QStringLiteral(
    "Track Edges: when ON, the lower endpoint pins to the axis minimum as bounds move; when OFF, it holds its absolute value (clamped)."));
  m_pinUpper.setDescription(QStringLiteral(
    "Track Edges: when ON, the upper endpoint pins to the axis maximum as bounds move; when OFF, it holds its absolute value (clamped)."));
  m_normalized.setDescription(QStringLiteral(
    "Fractions f0,f1 in [0,1] used by Normalized mode. 0 = current min; 1 = current max; auto-ordered."));

  connect(this, &ZParameter::valueChanged, this, [this] {
    Q_EMIT spanChanged(lowerValue(), upperValue());
  });
  connect(&m_mode, &ZStringIntOptionParameter::valueChanged, this, [this]() {
    updateUiEnabling();
    // Range might already be valid; re-apply binding to the current span
    reapplyBinding();
  });
  connect(&m_pinLower, &ZBoolParameter::valueChanged, this, [this]() {
    updateUiEnabling();
    if (mode() == Mode::TrackEdges) {
      reapplyBinding();
    }
  });
  connect(&m_pinUpper, &ZBoolParameter::valueChanged, this, [this]() {
    updateUiEnabling();
    if (mode() == Mode::TrackEdges) {
      reapplyBinding();
    }
  });
  connect(&m_normalized, &ZDoubleSpanParameter::valueChanged, this, [this]() {
    if (mode() == Mode::Normalized) {
      reapplyBinding();
    }
  });

  updateUiEnabling();
}

void ZCutSpanParameter::setMode(Mode m)
{
  int want = 0;
  switch (m) {
    case Mode::Absolute:
      want = 0;
      break;
    case Mode::TrackEdges:
      want = 1;
      break;
    case Mode::Normalized:
      want = 2;
      break;
  }
  if (m_mode.associatedData() != want) {
    if (want == 0) {
      m_mode.select(QStringLiteral("Absolute"));
    } else if (want == 1) {
      m_mode.select(QStringLiteral("Track Edges"));
    } else {
      m_mode.select(QStringLiteral("Normalized [0..1]"));
    }
  }
}

void ZCutSpanParameter::setPins(bool lower, bool upper)
{
  if (m_pinLower.get() != lower) {
    m_pinLower.setValue(lower);
  }
  if (m_pinUpper.get() != upper) {
    m_pinUpper.setValue(upper);
  }
}

void ZCutSpanParameter::setNormalized(glm::dvec2 f01)
{
  // clamp
  f01[0] = std::clamp(f01[0], 0.0, 1.0);
  f01[1] = std::clamp(f01[1], 0.0, 1.0);
  m_normalized.set(glm::dvec2(std::min(f01[0], f01[1]), std::max(f01[0], f01[1])));
}

void ZCutSpanParameter::applyBounds(double min, double max)
{
  // Adjust range, then recompute absolute based on binding
  ZFloatSpanParameter::setRange(static_cast<float>(min), static_cast<float>(max));
  reapplyBinding();
}

bool ZCutSpanParameter::canSetWorldSpan(const WorldSpan& span) const
{
  const double lower = span.lower.value_or(lowerValue());
  const double upper = span.upper.value_or(upperValue());
  return std::isfinite(lower) && std::isfinite(upper) && lower <= upper && lower <= maximum() && upper >= minimum();
}

void ZCutSpanParameter::setWorldSpan(const WorldSpan& span)
{
  if (!span.lower && !span.upper) {
    return; // A plane on another axis leaves this binding untouched.
  }
  CHECK(canSetWorldSpan(span));
  // Clamp before narrowing to floats. A suggested box may extend past the scene.
  const double lower = std::max<double>(minimum(), span.lower.value_or(lowerValue()));
  const double upper = std::min<double>(maximum(), span.upper.value_or(upperValue()));
  const bool keepLower = mode() == Mode::TrackEdges && !span.lower && pinLower();
  const bool keepUpper = mode() == Mode::TrackEdges && !span.upper && pinUpper();
  setMode(keepLower || keepUpper ? Mode::TrackEdges : Mode::Absolute);
  setPins(keepLower, keepUpper);
  // A single span update also permits jumping entirely past the old interval.
  set(glm::vec2(lower, upper));
}

void ZCutSpanParameter::clearCut()
{
  // Expand in the current mode first so re-pinning never exposes a partial cut.
  setNormalized(glm::dvec2(0.0, 1.0));
  set(range());
  setPins(true, true);
  setMode(Mode::TrackEdges);
}

json::value ZCutSpanParameter::jsonValue() const
{
  // Mirror Camera/Transform: write sub-parameters into an object
  json::object obj;
  m_mode.write(obj);
  m_pinLower.write(obj);
  m_pinUpper.write(obj);
  m_normalized.write(obj);
  obj["Range FloatSpan"] = json::value_from(this->get());
  return obj;
}

void ZCutSpanParameter::readValue(const json::value& jsonValue)
{
  // Accept legacy vec2 (just span) or a structured object of sub-parameters
  if (!jsonValue.is_object()) {
    this->set(json::value_to<glm::vec2>(jsonValue));
    return;
  }
  const auto& obj = jsonValue.as_object();

  // Apply all nested values atomically. (These child parameters are QObjects
  // with their own valueChanged handlers that call back into reapplyBinding().)
  const QSignalBlocker b0(&m_mode);
  const QSignalBlocker b1(&m_pinLower);
  const QSignalBlocker b2(&m_pinUpper);
  const QSignalBlocker b3(&m_normalized);

  m_mode.read(obj);
  m_pinLower.read(obj);
  m_pinUpper.read(obj);
  m_normalized.read(obj);
  if (obj.if_contains("Range FloatSpan")) {
    const glm::vec2 span = json::value_to<glm::vec2>(obj.at("Range FloatSpan"));

    // Factory-created instances (e.g. animation key value containers) can have
    // a degenerate [min,max] range (often 0..0) because they are not yet bound
    // to real scene bounds. If we clamp against that range we silently lose the
    // provided absolute span and later key serialization becomes [0,0].
    //
    // Use the provided span as a temporary range seed only when our current
    // range is degenerate; real engine-bound instances have a meaningful range
    // set by applyBoundsForCuts().
    const float mn = static_cast<float>(this->minimum());
    const float mx = static_cast<float>(this->maximum());
    if (mn == mx) {
      const float lo = std::min(span[0], span[1]);
      const float hi = std::max(span[0], span[1]);
      if (lo != hi) {
        ZFloatSpanParameter::setRange(lo, hi);
      }
    }

    this->set(span);
  }

  // Reconcile according to binding after nested parameters are applied
  updateUiEnabling();
  reapplyBinding();
}

void ZCutSpanParameter::interpolate(const ZParameter& prev, double progress, ZParameter& dest)
{
  CHECK(this->isSameType(prev) && this->isSameType(dest));
  const auto& prevPara = static_cast<const ZCutSpanParameter&>(prev);
  auto& desPara = static_cast<ZCutSpanParameter&>(dest);

  // Discrete fields first: choose prev until fully transitioned
  if (progress >= 1.0) {
    desPara.m_mode.forceSetValueSameAs(this->m_mode);
    desPara.m_pinLower.setValueSameAs(this->m_pinLower);
    desPara.m_pinUpper.setValueSameAs(this->m_pinUpper);
  } else {
    desPara.m_mode.forceSetValueSameAs(prevPara.m_mode);
    desPara.m_pinLower.setValueSameAs(prevPara.m_pinLower);
    desPara.m_pinUpper.setValueSameAs(prevPara.m_pinUpper);
  }

  // Normalized fractions: interpolate when both sides use Normalized; otherwise step
  if (prevPara.mode() == Mode::Normalized && mode() == Mode::Normalized) {
    desPara.m_normalized.set(glm::mix(prevPara.m_normalized.get(), m_normalized.get(), static_cast<float>(progress)));
  } else {
    desPara.m_normalized.set(progress >= 1.0 ? m_normalized.get() : prevPara.m_normalized.get());
  }

  // Interpolate absolute span; set() will clamp and run makeValid() to honor binding
  desPara.set(glm::mix(prevPara.get(), this->get(), static_cast<float>(progress)));
}

void ZCutSpanParameter::setSameAs(const ZParameter& rhs)
{
  CHECK(this->isSameType(rhs));
  const auto& src = static_cast<const ZCutSpanParameter&>(rhs);

  const QSignalBlocker b0(&m_mode);
  const QSignalBlocker b1(&m_pinLower);
  const QSignalBlocker b2(&m_pinUpper);
  const QSignalBlocker b3(&m_normalized);

  // Copy binding state first so range/value reconciliation uses the correct mode.
  m_mode.forceSetValueSameAs(src.m_mode);
  m_pinLower.setValueSameAs(src.m_pinLower);
  m_pinUpper.setValueSameAs(src.m_pinUpper);
  m_normalized.setValueSameAs(src.m_normalized);

  ZFloatSpanParameter::setSameAs(rhs);
  updateUiEnabling();
}

void ZCutSpanParameter::setValueSameAs(const ZParameter& rhs)
{
  CHECK(this->isSameType(rhs));
  const auto& src = static_cast<const ZCutSpanParameter&>(rhs);

  const QSignalBlocker b0(&m_mode);
  const QSignalBlocker b1(&m_pinLower);
  const QSignalBlocker b2(&m_pinUpper);
  const QSignalBlocker b3(&m_normalized);

  m_mode.forceSetValueSameAs(src.m_mode);
  m_pinLower.setValueSameAs(src.m_pinLower);
  m_pinUpper.setValueSameAs(src.m_pinUpper);
  m_normalized.setValueSameAs(src.m_normalized);
  this->set(src.get());
  updateUiEnabling();
}

void ZCutSpanParameter::makeValid(glm::vec2& value) const
{
  // First let the base clamp/order
  ZNumericSpanParameter<glm::vec2>::makeValid(value);
  const double mn = this->minimum();
  const double mx = this->maximum();
  const auto clampd = [](double v, double lo, double hi) {
    return std::max(lo, std::min(hi, v));
  };
  switch (mode()) {
    case Mode::Absolute: {
      // base makeValid already clamps/order; nothing extra
      break;
    }
    case Mode::TrackEdges: {
      double lo = value[0];
      double hi = value[1];
      if (m_pinLower.get()) {
        lo = mn;
      } else {
        lo = clampd(lo, mn, mx);
      }
      if (m_pinUpper.get()) {
        hi = mx;
      } else {
        hi = clampd(hi, mn, mx);
      }
      if (lo > hi) {
        std::swap(lo, hi);
      }
      value = glm::vec2(static_cast<float>(lo), static_cast<float>(hi));
      break;
    }
    case Mode::Normalized: {
      recomputeAbsoluteFromNormalized(value);
      break;
    }
  }
}

void ZCutSpanParameter::changeRange()
{
  // Call base to emit rangeChanged first
  ZFloatSpanParameter::changeRange();
  reapplyBinding();
}

void ZCutSpanParameter::reapplyBinding()
{
  glm::vec2 value = this->get();
  makeValid(value);
  this->set(value);
}

QWidget* ZCutSpanParameter::actualCreateWidget(QWidget* parent)
{
  // Build with ZWidgetsGroup for labeled rows, and add a Range row as a child widget
  ZWidgetsGroup cutGroup(QStringLiteral("Cut"), 1);
  {
    auto* row = new QWidget(parent);
    auto* h = new QHBoxLayout();
    h->setContentsMargins(0, 0, 0, 0);
    auto* lb = new QLabel(QStringLiteral("Range"), row);
    lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    QWidget* spanWidget = nullptr;
    ZDoubleSpinBox* lowerEditor = nullptr;
    ZDoubleSpinBox* upperEditor = nullptr;
    ZDoubleSpanSliderWithSpinBox* spanSlider = nullptr;

    if (m_style == "SPINBOX") {
      // Inline the ZFloatSpanParameter SPINBOX widget build so we have stable
      // handles for per-endpoint enabling (no findChildren() coupling).
      auto* w = new QWidget(row);
      auto* lo = new QHBoxLayout();
      lo->setContentsMargins(0, 0, 0, 0);

      auto* sb1 = new ZDoubleSpinBox();
      sb1->setRange(m_min, m_value[1]);
      sb1->setValue(m_value[0]);
      sb1->setSingleStep(m_step);
      sb1->setDecimals(m_decimal);
      sb1->setPrefix(m_prefix);
      sb1->setSuffix(m_suffix);
      connect(sb1, qOverload<double>(&ZDoubleSpinBox::valueChanged), this, &ZFloatSpanParameter::setLowerValue);
      if (m_nameOfEachValue.at(0).isEmpty()) {
        lo->addWidget(sb1);
      } else {
        auto* lowLabel = new QLabel(m_nameOfEachValue[0]);
        lowLabel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lowLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        lo->addWidget(lowLabel);
        lo->addWidget(sb1);
      }

      auto* sb2 = new ZDoubleSpinBox();
      sb2->setRange(m_value[0], m_max);
      sb2->setValue(m_value[1]);
      sb2->setSingleStep(m_step);
      sb2->setDecimals(m_decimal);
      sb2->setPrefix(m_prefix);
      sb2->setSuffix(m_suffix);
      connect(sb2, qOverload<double>(&ZDoubleSpinBox::valueChanged), this, &ZFloatSpanParameter::setUpperValue);
      if (m_nameOfEachValue.at(1).isEmpty()) {
        lo->addWidget(sb2);
      } else {
        auto* highLabel = new QLabel(m_nameOfEachValue[1]);
        highLabel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        highLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        lo->addWidget(highLabel);
        lo->addWidget(sb2);
      }

      connect(sb1, qOverload<double>(&ZDoubleSpinBox::valueChanged), sb2, &ZDoubleSpinBox::setMinimum);
      connect(sb2, qOverload<double>(&ZDoubleSpinBox::valueChanged), sb1, &ZDoubleSpinBox::setMaximum);
      w->setLayout(lo);
      spanWidget = w;
      lowerEditor = sb1;
      upperEditor = sb2;
    } else {
      // Default range style: span slider with spin boxes at both ends.
      spanSlider =
        new ZDoubleSpanSliderWithSpinBox(m_value[0], m_value[1], m_min, m_max, m_step, m_decimal, m_tracking, row);
      connect(spanSlider, &ZDoubleSpanSliderWithSpinBox::lowerValueChanged, this, &ZFloatSpanParameter::setLowerValue);
      connect(spanSlider, &ZDoubleSpanSliderWithSpinBox::upperValueChanged, this, &ZFloatSpanParameter::setUpperValue);
      connect(this,
              &ZFloatSpanParameter::rangeChanged,
              spanSlider,
              &ZDoubleSpanSliderWithSpinBox::setDataRangeBlockSignals);
      spanWidget = spanSlider;
      lowerEditor = spanSlider->lowerSpinBox();
      upperEditor = spanSlider->upperSpinBox();
    }
    h->addWidget(lb);
    h->addWidget(spanWidget, 1);
    row->setLayout(h);
    cutGroup.addChild(*row, 1);
    // Bindings can change on the rendering thread. Let Qt deliver the update
    // to the row on the UI thread, with the row owning all editor lifetimes.
    connect(this,
            &ZCutSpanParameter::rangeEditorsEnabled,
            row,
            [row, lowerEditor, upperEditor, spanSlider](bool lower, bool upper) {
              row->setEnabled(lower || upper);
              lowerEditor->setEnabled(lower);
              upperEditor->setEnabled(upper);
              if (spanSlider) {
                spanSlider->slider()->setEnabled(lower && upper);
              }
            });
    connect(this,
            &ZCutSpanParameter::spanChanged,
            row,
            [lowerEditor, upperEditor, spanSlider](double lower, double upper) {
              const bool moveRight = lower >= upperEditor->value();
              lowerEditor->setRangeBlockSignals(lowerEditor->minimum(), upper);
              upperEditor->setRangeBlockSignals(lower, upperEditor->maximum());
              if (!spanSlider) {
                lowerEditor->setValueBlockSignals(lower);
                upperEditor->setValueBlockSignals(upper);
              } else if (moveRight) {
                // The slider sorts its handles after every edit. Move the far
                // handle first when a new interval lies beyond the old one.
                spanSlider->setUpperValueBlockSignals(upper);
                spanSlider->setLowerValueBlockSignals(lower);
              } else {
                spanSlider->setLowerValueBlockSignals(lower);
                spanSlider->setUpperValueBlockSignals(upper);
              }
            });
  }
  cutGroup.addChild(m_mode, 1);
  cutGroup.addChild(m_pinLower, 1);
  cutGroup.addChild(m_pinUpper, 1);
  m_normalized.setWidgetOrientation(Qt::Horizontal);
  cutGroup.addChild(m_normalized, 1);

  auto* groupBox = new QGroupBox(this->name(), parent);
  groupBox->setLayout(cutGroup.createLayout(false));
  updateUiEnabling();
  return groupBox;
}

void ZCutSpanParameter::updateUiEnabling()
{
  const bool abs = mode() == Mode::Absolute;
  const bool track = mode() == Mode::TrackEdges;
  const bool norm = mode() == Mode::Normalized;
  Q_EMIT rangeEditorsEnabled(abs || (track && !pinLower()), abs || (track && !pinUpper()));
  m_pinLower.setEnabled(track);
  m_pinUpper.setEnabled(track);
  m_normalized.setEnabled(norm);
}

void ZCutSpanParameter::recomputeAbsoluteFromNormalized(glm::vec2& value) const
{
  const double mn = this->minimum();
  const double mx = this->maximum();
  const double range = mx - mn;
  if (range <= 0.0) {
    value = glm::vec2(static_cast<float>(mn), static_cast<float>(mx));
    return;
  }
  const auto f = m_normalized.get();
  const double lo = mn + range * std::clamp(static_cast<double>(f[0]), 0.0, 1.0);
  const double hi = mn + range * std::clamp(static_cast<double>(f[1]), 0.0, 1.0);
  value = glm::vec2(static_cast<float>(std::min(lo, hi)), static_cast<float>(std::max(lo, hi)));
}

} // namespace nim
