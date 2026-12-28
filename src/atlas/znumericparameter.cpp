#include "znumericparameter.h"

#include "zspinboxwithslider.h"
#include "zspinboxwithscrollbar.h"
#include "zspinbox.h"
#include "zclickablelabel.h"
#include "zspanslider.h"
#include <QBoxLayout>
#include <QCoreApplication>
#include <QPointer>
#include <QSignalBlocker>
#include <QGroupBox>
#include <QLabel>

namespace nim {

ZIntParameter::ZIntParameter(const QString& name, QObject* parent)
  : ZNumericParameter<int>(name, 0, std::numeric_limits<int>::min(), std::numeric_limits<int>::max(), parent)
{
  addStyle("SPINBOX");
  addStyle("SPINBOXWITHSCROLLBAR");
}

ZIntParameter::ZIntParameter(const QString& name, int value, int min, int max, QObject* parent)
  : ZNumericParameter<int>(name, value, min, max, parent)
{
  addStyle("SPINBOX");
  addStyle("SPINBOXWITHSCROLLBAR");
}

void ZIntParameter::setValue(int v)
{
  set(v);
}

// Read-only hook: emit willChange; never mutate 'value'.
void ZIntParameter::beforeChange(const int& value)
{
  Q_EMIT valueWillChange(value);
}

// Read-only hook: emit typed changed after commit.
void ZIntParameter::afterChange(const int& value)
{
  Q_EMIT intChanged(value);
}

QWidget* ZIntParameter::actualCreateWidget(QWidget* parent)
{
  if (m_style == "SPINBOX") {
    auto sb = new ZSpinBox(parent);
    sb->setRange(m_min, m_max);
    sb->setValue(m_value);
    sb->setSingleStep(m_step);
    sb->setPrefix(m_prefix);
    sb->setSuffix(m_suffix);
    connect(sb, qOverload<int>(&ZSpinBox::valueChanged), this, &ZIntParameter::setValue);
    connect(this, &ZIntParameter::valueWillChange, sb, &ZSpinBox::setValueBlockSignals);
    connect(this, &ZIntParameter::rangeChanged, sb, &ZSpinBox::setRange);
    return sb;
  } else if (m_style == "SPINBOXWITHSCROLLBAR") {
    ZSpinBoxWithScrollBar* sbws =
      new ZSpinBoxWithScrollBar(m_value, m_min, m_max, m_step, m_tracking, m_prefix, m_suffix, parent);
    connect(sbws, &ZSpinBoxWithScrollBar::valueChanged, this, &ZIntParameter::setValue);
    connect(this, &ZIntParameter::valueWillChange, sbws, &ZSpinBoxWithScrollBar::setValueBlockSignals);
    connect(this, &ZIntParameter::rangeChanged, sbws, &ZSpinBoxWithScrollBar::setDataRange);
    return sbws;
  } else {
    auto sbws = new ZSpinBoxWithSlider(m_value, m_min, m_max, m_step, m_tracking, m_prefix, m_suffix, parent);
    connect(sbws, &ZSpinBoxWithSlider::valueChanged, this, &ZIntParameter::setValue);
    connect(this, &ZIntParameter::valueWillChange, sbws, &ZSpinBoxWithSlider::setValueBlockSignals);
    connect(this, &ZIntParameter::rangeChanged, sbws, &ZSpinBoxWithSlider::setDataRange);
    return sbws;
  }
}

void ZIntParameter::changeRange()
{
  Q_EMIT rangeChanged(m_min, m_max);
}

ZDoubleParameter::ZDoubleParameter(const QString& name, QObject* parent)
  : ZNumericParameter<double>(name,
                              0.0,
                              std::numeric_limits<double>::lowest(),
                              std::numeric_limits<double>::max(),
                              parent)
{
  addStyle("SPINBOX");
}

ZDoubleParameter::ZDoubleParameter(const QString& name, double value, double min, double max, QObject* parent)
  : ZNumericParameter<double>(name, value, min, max, parent)
{
  addStyle("SPINBOX");
}

void ZDoubleParameter::setValue(double v)
{
  set(v);
}

// Read-only hook: emit willChange; never mutate 'value'.
void ZDoubleParameter::beforeChange(const double& value)
{
  Q_EMIT valueWillChange(value);
}

// Read-only hook: emit typed changed after commit.
void ZDoubleParameter::afterChange(const double& value)
{
  Q_EMIT doubleChanged(value);
}

QWidget* ZDoubleParameter::actualCreateWidget(QWidget* parent)
{
  if (m_style == "SPINBOX") {
    auto sb = new ZDoubleSpinBox(parent);
    sb->setRange(m_min, m_max);
    sb->setValue(m_value);
    sb->setSingleStep(m_step);
    sb->setDecimals(m_decimal);
    sb->setPrefix(m_prefix);
    sb->setSuffix(m_suffix);
    connect(sb, qOverload<double>(&ZDoubleSpinBox::valueChanged), this, &ZDoubleParameter::setValue);
    connect(this, &ZDoubleParameter::valueWillChange, sb, &ZDoubleSpinBox::setValueBlockSignals);
    connect(this, &ZDoubleParameter::rangeChanged, sb, &ZDoubleSpinBox::setRange);
    return sb;
  } else {
    auto sbws =
      new ZDoubleSpinBoxWithSlider(m_value, m_min, m_max, m_step, m_decimal, m_tracking, m_prefix, m_suffix, parent);
    connect(sbws, &ZDoubleSpinBoxWithSlider::valueChanged, this, &ZDoubleParameter::setValue);
    connect(this, &ZDoubleParameter::valueWillChange, sbws, &ZDoubleSpinBoxWithSlider::setValueBlockSignals);
    connect(this, &ZDoubleParameter::rangeChanged, sbws, &ZDoubleSpinBoxWithSlider::setDataRange);
    return sbws;
  }
}

void ZDoubleParameter::changeRange()
{
  Q_EMIT rangeChanged(m_min, m_max);
}

ZFloatParameter::ZFloatParameter(const QString& name, QObject* parent)
  : ZNumericParameter<float>(name, 0.f, std::numeric_limits<float>::lowest(), std::numeric_limits<float>::max(), parent)
{
  addStyle("SPINBOX");
}

ZFloatParameter::ZFloatParameter(const QString& name, float value, float min, float max, QObject* parent)
  : ZNumericParameter<float>(name, value, min, max, parent)
{
  addStyle("SPINBOX");
}

void ZFloatParameter::setValue(double v)
{
  set(static_cast<float>(v));
}

// Read-only hook: emit willChange; never mutate 'value'.
void ZFloatParameter::beforeChange(const float& value)
{
  Q_EMIT valueWillChange(value);
}

// Read-only hook: emit typed changed after commit.
void ZFloatParameter::afterChange(const float& value)
{
  Q_EMIT floatChanged(static_cast<double>(value));
}

QWidget* ZFloatParameter::actualCreateWidget(QWidget* parent)
{
  if (m_style == "SPINBOX") {
    auto sb = new ZDoubleSpinBox(parent);
    sb->setRange(m_min, m_max);
    sb->setValue(m_value);
    sb->setSingleStep(m_step);
    sb->setDecimals(m_decimal);
    sb->setPrefix(m_prefix);
    sb->setSuffix(m_suffix);
    connect(sb, qOverload<double>(&ZDoubleSpinBox::valueChanged), this, &ZFloatParameter::setValue);
    connect(this, &ZFloatParameter::valueWillChange, sb, &ZDoubleSpinBox::setValueBlockSignals);
    connect(this, &ZFloatParameter::rangeChanged, sb, &ZDoubleSpinBox::setRange);
    return sb;
  } else {
    auto sbws =
      new ZDoubleSpinBoxWithSlider(m_value, m_min, m_max, m_step, m_decimal, m_tracking, m_prefix, m_suffix, parent);
    connect(sbws, &ZDoubleSpinBoxWithSlider::valueChanged, this, &ZFloatParameter::setValue);
    connect(this, &ZFloatParameter::valueWillChange, sbws, &ZDoubleSpinBoxWithSlider::setValueBlockSignals);
    connect(this, &ZFloatParameter::rangeChanged, sbws, &ZDoubleSpinBoxWithSlider::setDataRange);
    return sbws;
  }
}

void ZFloatParameter::changeRange()
{
  Q_EMIT rangeChanged(m_min, m_max);
}

//---------------------------------------------------------------------------------------------------------------

ZVec2Parameter::ZVec2Parameter(const QString& name, QObject* parent)
  : ZNumericVectorParameter<glm::vec2>(name,
                                       glm::vec2(0.0),
                                       glm::vec2(std::numeric_limits<float>::lowest()),
                                       glm::vec2(std::numeric_limits<float>::max()),
                                       parent)
{
  addStyle("SPINBOX");
}

ZVec2Parameter::ZVec2Parameter(const QString& name, glm::vec2 value, glm::vec2 min, glm::vec2 max, QObject* parent)
  : ZNumericVectorParameter<glm::vec2>(name, value, min, max, parent)
{
  addStyle("SPINBOX");
}

void ZVec2Parameter::setValue1(double v)
{
  set(glm::vec2(static_cast<float>(v), m_value[1]));
}

void ZVec2Parameter::setValue2(double v)
{
  set(glm::vec2(m_value[0], static_cast<float>(v)));
}

// Read-only hook: emit per-component willChange; never mutate 'value'.
void ZVec2Parameter::beforeChange(const glm::vec2& value)
{
  if (value[0] != m_value[0]) {
    Q_EMIT value1WillChange(value[0]);
  }
  if (value[1] != m_value[1]) {
    Q_EMIT value2WillChange(value[1]);
  }
}

QWidget* ZVec2Parameter::actualCreateWidget(QWidget* parent)
{
  QWidget* w;
  if (m_widgetOrientation == Qt::Horizontal) {
    w = new QWidget(parent);
  } else {
    w = new QGroupBox(m_groupBoxName, parent);
  }
  QBoxLayout* lo;
  if (m_widgetOrientation == Qt::Horizontal) {
    lo = new QHBoxLayout();
  } else {
    lo = new QVBoxLayout();
  }

  if (m_style == "SPINBOX") {
    {
      auto sb1 = new ZDoubleSpinBox();
      sb1->setRange(m_min[0], m_max[0]);
      sb1->setValue(m_value[0]);
      sb1->setSingleStep(m_step);
      sb1->setDecimals(m_decimal);
      sb1->setPrefix(m_prefix);
      sb1->setSuffix(m_suffix);
      connect(sb1, qOverload<double>(&ZDoubleSpinBox::valueChanged), this, &ZVec2Parameter::setValue1);
      connect(this, &ZVec2Parameter::value1WillChange, sb1, &ZDoubleSpinBox::setValueBlockSignals);
      if (m_nameOfEachValue.at(0).isEmpty()) {
        lo->addWidget(sb1);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[0]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sb1);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sb1);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sb2 = new ZDoubleSpinBox();
      sb2->setRange(m_min[1], m_max[1]);
      sb2->setValue(m_value[1]);
      sb2->setSingleStep(m_step);
      sb2->setDecimals(m_decimal);
      sb2->setPrefix(m_prefix);
      sb2->setSuffix(m_suffix);
      connect(sb2, qOverload<double>(&ZDoubleSpinBox::valueChanged), this, &ZVec2Parameter::setValue2);
      connect(this, &ZVec2Parameter::value2WillChange, sb2, &ZDoubleSpinBox::setValueBlockSignals);
      if (m_nameOfEachValue.at(1).isEmpty()) {
        lo->addWidget(sb2);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[1]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sb2);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sb2);
          lo->addLayout(hlo);
        }
      }
    }
  } else {
    {
      auto sbws1 = new ZDoubleSpinBoxWithSlider(m_value[0],
                                                m_min[0],
                                                m_max[0],
                                                m_step,
                                                m_decimal,
                                                m_tracking,
                                                m_prefix,
                                                m_suffix,
                                                parent);
      connect(sbws1, &ZDoubleSpinBoxWithSlider::valueChanged, this, &ZVec2Parameter::setValue1);
      connect(this, &ZVec2Parameter::value1WillChange, sbws1, &ZDoubleSpinBoxWithSlider::setValueBlockSignals);
      if (m_nameOfEachValue.at(0).isEmpty()) {
        lo->addWidget(sbws1);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[0]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sbws1);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sbws1);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sbws2 = new ZDoubleSpinBoxWithSlider(m_value[1],
                                                m_min[1],
                                                m_max[1],
                                                m_step,
                                                m_decimal,
                                                m_tracking,
                                                m_prefix,
                                                m_suffix,
                                                parent);
      connect(sbws2, &ZDoubleSpinBoxWithSlider::valueChanged, this, &ZVec2Parameter::setValue2);
      connect(this, &ZVec2Parameter::value2WillChange, sbws2, &ZDoubleSpinBoxWithSlider::setValueBlockSignals);
      if (m_nameOfEachValue.at(1).isEmpty()) {
        lo->addWidget(sbws2);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[1]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sbws2);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sbws2);
          lo->addLayout(hlo);
        }
      }
    }
  }

  w->setLayout(lo);
  return w;
}

//---------------------------------------------------------------------------------------------------------------

ZVec3Parameter::ZVec3Parameter(const QString& name, QObject* parent)
  : ZNumericVectorParameter<glm::vec3>(name,
                                       glm::vec3(0.0),
                                       glm::vec3(std::numeric_limits<float>::lowest()),
                                       glm::vec3(std::numeric_limits<float>::max()),
                                       parent)
{
  addStyle("SPINBOX");
  addStyle("COLOR");
}

ZVec3Parameter::ZVec3Parameter(const QString& name, glm::vec3 value, glm::vec3 min, glm::vec3 max, QObject* parent)
  : ZNumericVectorParameter<glm::vec3>(name, value, min, max, parent)
{
  addStyle("SPINBOX");
  addStyle("COLOR");
}

void ZVec3Parameter::setValue1(double v)
{
  set(glm::vec3(static_cast<float>(v), m_value[1], m_value[2]));
}

void ZVec3Parameter::setValue2(double v)
{
  set(glm::vec3(m_value[0], static_cast<float>(v), m_value[2]));
}

void ZVec3Parameter::setValue3(double v)
{
  set(glm::vec3(m_value[0], m_value[1], static_cast<float>(v)));
}

// Read-only hook: emit per-component willChange; never mutate 'value'.
void ZVec3Parameter::beforeChange(const glm::vec3& value)
{
  if (value[0] != m_value[0]) {
    Q_EMIT value1WillChange(value[0]);
  }
  if (value[1] != m_value[1]) {
    Q_EMIT value2WillChange(value[1]);
  }
  if (value[2] != m_value[2]) {
    Q_EMIT value3WillChange(value[2]);
  }
}

QWidget* ZVec3Parameter::actualCreateWidget(QWidget* parent)
{
  if (m_style == "COLOR") {
    return new ZClickableColorLabel(this, parent);
  }

  QWidget* w;
  if (m_widgetOrientation == Qt::Horizontal) {
    w = new QWidget(parent);
  } else {
    w = new QGroupBox(m_groupBoxName, parent);
  }
  QBoxLayout* lo;
  if (m_widgetOrientation == Qt::Horizontal) {
    lo = new QHBoxLayout();
  } else {
    lo = new QVBoxLayout();
  }

  if (m_style == "SPINBOX") {
    {
      auto sb1 = new ZDoubleSpinBox();
      sb1->setRange(m_min[0], m_max[0]);
      sb1->setValue(m_value[0]);
      sb1->setSingleStep(m_step);
      sb1->setDecimals(m_decimal);
      sb1->setPrefix(m_prefix);
      sb1->setSuffix(m_suffix);
      connect(sb1, qOverload<double>(&ZDoubleSpinBox::valueChanged), this, &ZVec3Parameter::setValue1);
      connect(this, &ZVec3Parameter::value1WillChange, sb1, &ZDoubleSpinBox::setValueBlockSignals);
      connect(this, &ZVec3Parameter::range1Changed, sb1, &ZDoubleSpinBox::setRange);
      if (m_nameOfEachValue.at(0).isEmpty()) {
        lo->addWidget(sb1);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[0]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sb1);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sb1);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sb2 = new ZDoubleSpinBox();
      sb2->setRange(m_min[1], m_max[1]);
      sb2->setValue(m_value[1]);
      sb2->setSingleStep(m_step);
      sb2->setDecimals(m_decimal);
      sb2->setPrefix(m_prefix);
      sb2->setSuffix(m_suffix);
      connect(sb2, qOverload<double>(&ZDoubleSpinBox::valueChanged), this, &ZVec3Parameter::setValue2);
      connect(this, &ZVec3Parameter::value2WillChange, sb2, &ZDoubleSpinBox::setValueBlockSignals);
      connect(this, &ZVec3Parameter::range2Changed, sb2, &ZDoubleSpinBox::setRange);
      if (m_nameOfEachValue.at(1).isEmpty()) {
        lo->addWidget(sb2);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[1]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sb2);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sb2);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sb3 = new ZDoubleSpinBox();
      sb3->setRange(m_min[2], m_max[2]);
      sb3->setValue(m_value[2]);
      sb3->setSingleStep(m_step);
      sb3->setDecimals(m_decimal);
      sb3->setPrefix(m_prefix);
      sb3->setSuffix(m_suffix);
      connect(sb3, qOverload<double>(&ZDoubleSpinBox::valueChanged), this, &ZVec3Parameter::setValue3);
      connect(this, &ZVec3Parameter::value3WillChange, sb3, &ZDoubleSpinBox::setValueBlockSignals);
      connect(this, &ZVec3Parameter::range3Changed, sb3, &ZDoubleSpinBox::setRange);
      if (m_nameOfEachValue.at(2).isEmpty()) {
        lo->addWidget(sb3);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[2]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sb3);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sb3);
          lo->addLayout(hlo);
        }
      }
    }
  } else {
    {
      auto sbws1 = new ZDoubleSpinBoxWithSlider(m_value[0],
                                                m_min[0],
                                                m_max[0],
                                                m_step,
                                                m_decimal,
                                                m_tracking,
                                                m_prefix,
                                                m_suffix,
                                                parent);
      connect(sbws1, &ZDoubleSpinBoxWithSlider::valueChanged, this, &ZVec3Parameter::setValue1);
      connect(this, &ZVec3Parameter::value1WillChange, sbws1, &ZDoubleSpinBoxWithSlider::setValueBlockSignals);
      connect(this, &ZVec3Parameter::range1Changed, sbws1, &ZDoubleSpinBoxWithSlider::setDataRange);
      if (m_nameOfEachValue.at(0).isEmpty()) {
        lo->addWidget(sbws1);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[0]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sbws1);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sbws1);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sbws2 = new ZDoubleSpinBoxWithSlider(m_value[1],
                                                m_min[1],
                                                m_max[1],
                                                m_step,
                                                m_decimal,
                                                m_tracking,
                                                m_prefix,
                                                m_suffix,
                                                parent);
      connect(sbws2, &ZDoubleSpinBoxWithSlider::valueChanged, this, &ZVec3Parameter::setValue2);
      connect(this, &ZVec3Parameter::value2WillChange, sbws2, &ZDoubleSpinBoxWithSlider::setValueBlockSignals);
      connect(this, &ZVec3Parameter::range2Changed, sbws2, &ZDoubleSpinBoxWithSlider::setDataRange);
      if (m_nameOfEachValue.at(1).isEmpty()) {
        lo->addWidget(sbws2);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[1]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sbws2);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sbws2);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sbws3 = new ZDoubleSpinBoxWithSlider(m_value[2],
                                                m_min[2],
                                                m_max[2],
                                                m_step,
                                                m_decimal,
                                                m_tracking,
                                                m_prefix,
                                                m_suffix,
                                                parent);
      connect(sbws3, &ZDoubleSpinBoxWithSlider::valueChanged, this, &ZVec3Parameter::setValue3);
      connect(this, &ZVec3Parameter::value3WillChange, sbws3, &ZDoubleSpinBoxWithSlider::setValueBlockSignals);
      connect(this, &ZVec3Parameter::range3Changed, sbws3, &ZDoubleSpinBoxWithSlider::setDataRange);
      if (m_nameOfEachValue.at(2).isEmpty()) {
        lo->addWidget(sbws3);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[2]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sbws3);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sbws3);
          lo->addLayout(hlo);
        }
      }
    }
  }

  w->setLayout(lo);
  return w;
}

void ZVec3Parameter::changeRange()
{
  Q_EMIT range1Changed(m_min[0], m_max[0]);
  Q_EMIT range2Changed(m_min[1], m_max[1]);
  Q_EMIT range3Changed(m_min[2], m_max[2]);
}

//---------------------------------------------------------------------------------------------------------------

ZVec4Parameter::ZVec4Parameter(const QString& name, QObject* parent)
  : ZNumericVectorParameter<glm::vec4>(name,
                                       glm::vec4(0.0),
                                       glm::vec4(std::numeric_limits<float>::lowest()),
                                       glm::vec4(std::numeric_limits<float>::max()),
                                       parent)
{
  addStyle("SPINBOX");
  addStyle("COLOR");
}

ZVec4Parameter::ZVec4Parameter(const QString& name, glm::vec4 value, glm::vec4 min, glm::vec4 max, QObject* parent)
  : ZNumericVectorParameter<glm::vec4>(name, value, min, max, parent)
{
  addStyle("SPINBOX");
  addStyle("COLOR");
}

void ZVec4Parameter::setValue1(double v)
{
  set(glm::vec4(static_cast<float>(v), m_value[1], m_value[2], m_value[3]));
}

void ZVec4Parameter::setValue2(double v)
{
  set(glm::vec4(m_value[0], static_cast<float>(v), m_value[2], m_value[3]));
}

void ZVec4Parameter::setValue3(double v)
{
  set(glm::vec4(m_value[0], m_value[1], static_cast<float>(v), m_value[3]));
}

void ZVec4Parameter::setValue4(double v)
{
  set(glm::vec4(m_value[0], m_value[1], m_value[2], static_cast<float>(v)));
}

// Read-only hook: emit per-component willChange; never mutate 'value'.
void ZVec4Parameter::beforeChange(const glm::vec4& value)
{
  if (value[0] != m_value[0]) {
    Q_EMIT value1WillChange(value[0]);
  }
  if (value[1] != m_value[1]) {
    Q_EMIT value2WillChange(value[1]);
  }
  if (value[2] != m_value[2]) {
    Q_EMIT value3WillChange(value[2]);
  }
  if (value[3] != m_value[3]) {
    Q_EMIT value4WillChange(value[3]);
  }
}

QWidget* ZVec4Parameter::actualCreateWidget(QWidget* parent)
{
  if (m_style == "COLOR") {
    return new ZClickableColorLabel(this, parent);
  }

  QWidget* w;
  if (m_widgetOrientation == Qt::Horizontal) {
    w = new QWidget(parent);
  } else {
    w = new QGroupBox(m_groupBoxName, parent);
  }
  QBoxLayout* lo;
  if (m_widgetOrientation == Qt::Horizontal) {
    lo = new QHBoxLayout();
  } else {
    lo = new QVBoxLayout();
  }

  if (m_style == "SPINBOX") {
    {
      auto sb1 = new ZDoubleSpinBox();
      sb1->setRange(m_min[0], m_max[0]);
      sb1->setValue(m_value[0]);
      sb1->setSingleStep(m_step);
      sb1->setDecimals(m_decimal);
      sb1->setPrefix(m_prefix);
      sb1->setSuffix(m_suffix);
      connect(sb1, qOverload<double>(&ZDoubleSpinBox::valueChanged), this, &ZVec4Parameter::setValue1);
      connect(this, &ZVec4Parameter::value1WillChange, sb1, &ZDoubleSpinBox::setValueBlockSignals);
      if (m_nameOfEachValue.at(0).isEmpty()) {
        lo->addWidget(sb1);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[0]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sb1);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sb1);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sb2 = new ZDoubleSpinBox();
      sb2->setRange(m_min[1], m_max[1]);
      sb2->setValue(m_value[1]);
      sb2->setSingleStep(m_step);
      sb2->setDecimals(m_decimal);
      sb2->setPrefix(m_prefix);
      sb2->setSuffix(m_suffix);
      connect(sb2, qOverload<double>(&ZDoubleSpinBox::valueChanged), this, &ZVec4Parameter::setValue2);
      connect(this, &ZVec4Parameter::value2WillChange, sb2, &ZDoubleSpinBox::setValueBlockSignals);
      if (m_nameOfEachValue.at(1).isEmpty()) {
        lo->addWidget(sb2);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[1]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sb2);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sb2);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sb3 = new ZDoubleSpinBox();
      sb3->setRange(m_min[2], m_max[2]);
      sb3->setValue(m_value[2]);
      sb3->setSingleStep(m_step);
      sb3->setDecimals(m_decimal);
      sb3->setPrefix(m_prefix);
      sb3->setSuffix(m_suffix);
      connect(sb3, qOverload<double>(&ZDoubleSpinBox::valueChanged), this, &ZVec4Parameter::setValue3);
      connect(this, &ZVec4Parameter::value3WillChange, sb3, &ZDoubleSpinBox::setValueBlockSignals);
      if (m_nameOfEachValue.at(2).isEmpty()) {
        lo->addWidget(sb3);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[2]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sb3);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sb3);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sb4 = new ZDoubleSpinBox();
      sb4->setRange(m_min[3], m_max[3]);
      sb4->setValue(m_value[3]);
      sb4->setSingleStep(m_step);
      sb4->setDecimals(m_decimal);
      sb4->setPrefix(m_prefix);
      sb4->setSuffix(m_suffix);
      connect(sb4, qOverload<double>(&ZDoubleSpinBox::valueChanged), this, &ZVec4Parameter::setValue4);
      connect(this, &ZVec4Parameter::value4WillChange, sb4, &ZDoubleSpinBox::setValueBlockSignals);
      if (m_nameOfEachValue.at(3).isEmpty()) {
        lo->addWidget(sb4);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[3]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sb4);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sb4);
          lo->addLayout(hlo);
        }
      }
    }
  } else {
    {
      auto sbws1 = new ZDoubleSpinBoxWithSlider(m_value[0],
                                                m_min[0],
                                                m_max[0],
                                                m_step,
                                                m_decimal,
                                                m_tracking,
                                                m_prefix,
                                                m_suffix,
                                                parent);
      connect(sbws1, &ZDoubleSpinBoxWithSlider::valueChanged, this, &ZVec4Parameter::setValue1);
      connect(this, &ZVec4Parameter::value1WillChange, sbws1, &ZDoubleSpinBoxWithSlider::setValueBlockSignals);
      if (m_nameOfEachValue.at(0).isEmpty()) {
        lo->addWidget(sbws1);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[0]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sbws1);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sbws1);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sbws2 = new ZDoubleSpinBoxWithSlider(m_value[1],
                                                m_min[1],
                                                m_max[1],
                                                m_step,
                                                m_decimal,
                                                m_tracking,
                                                m_prefix,
                                                m_suffix,
                                                parent);
      connect(sbws2, &ZDoubleSpinBoxWithSlider::valueChanged, this, &ZVec4Parameter::setValue2);
      connect(this, &ZVec4Parameter::value2WillChange, sbws2, &ZDoubleSpinBoxWithSlider::setValueBlockSignals);
      if (m_nameOfEachValue.at(1).isEmpty()) {
        lo->addWidget(sbws2);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[1]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sbws2);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sbws2);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sbws3 = new ZDoubleSpinBoxWithSlider(m_value[2],
                                                m_min[2],
                                                m_max[2],
                                                m_step,
                                                m_decimal,
                                                m_tracking,
                                                m_prefix,
                                                m_suffix,
                                                parent);
      connect(sbws3, &ZDoubleSpinBoxWithSlider::valueChanged, this, &ZVec4Parameter::setValue3);
      connect(this, &ZVec4Parameter::value3WillChange, sbws3, &ZDoubleSpinBoxWithSlider::setValueBlockSignals);
      if (m_nameOfEachValue.at(2).isEmpty()) {
        lo->addWidget(sbws3);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[2]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sbws3);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sbws3);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sbws4 = new ZDoubleSpinBoxWithSlider(m_value[3],
                                                m_min[3],
                                                m_max[3],
                                                m_step,
                                                m_decimal,
                                                m_tracking,
                                                m_prefix,
                                                m_suffix,
                                                parent);
      connect(sbws4, &ZDoubleSpinBoxWithSlider::valueChanged, this, &ZVec4Parameter::setValue4);
      connect(this, &ZVec4Parameter::value4WillChange, sbws4, &ZDoubleSpinBoxWithSlider::setValueBlockSignals);
      if (m_nameOfEachValue.at(3).isEmpty()) {
        lo->addWidget(sbws4);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[3]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sbws4);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sbws4);
          lo->addLayout(hlo);
        }
      }
    }
  }

  w->setLayout(lo);
  return w;
}

//---------------------------------------------------------------------------------------------------------------

ZDVec2Parameter::ZDVec2Parameter(const QString& name, QObject* parent)
  : ZNumericVectorParameter<glm::dvec2>(name,
                                        glm::dvec2(0.0),
                                        glm::dvec2(std::numeric_limits<double>::lowest()),
                                        glm::dvec2(std::numeric_limits<double>::max()),
                                        parent)
{
  addStyle("SPINBOX");
}

ZDVec2Parameter::ZDVec2Parameter(const QString& name, glm::dvec2 value, glm::dvec2 min, glm::dvec2 max, QObject* parent)
  : ZNumericVectorParameter<glm::dvec2>(name, value, min, max, parent)
{
  addStyle("SPINBOX");
}

void ZDVec2Parameter::setValue1(double v)
{
  set(glm::dvec2(v, m_value[1]));
}

void ZDVec2Parameter::setValue2(double v)
{
  set(glm::dvec2(m_value[0], v));
}

// Read-only hook: emit per-component willChange; never mutate 'value'.
void ZDVec2Parameter::beforeChange(const glm::dvec2& value)
{
  if (value[0] != m_value[0]) {
    Q_EMIT value1WillChange(value[0]);
  }
  if (value[1] != m_value[1]) {
    Q_EMIT value2WillChange(value[1]);
  }
}

QWidget* ZDVec2Parameter::actualCreateWidget(QWidget* parent)
{
  QWidget* w;
  if (m_widgetOrientation == Qt::Horizontal) {
    w = new QWidget(parent);
  } else {
    w = new QGroupBox(m_groupBoxName, parent);
  }
  QBoxLayout* lo;
  if (m_widgetOrientation == Qt::Horizontal) {
    lo = new QHBoxLayout();
  } else {
    lo = new QVBoxLayout();
  }

  if (m_style == "SPINBOX") {
    {
      auto sb1 = new ZDoubleSpinBox();
      sb1->setRange(m_min[0], m_max[0]);
      sb1->setValue(m_value[0]);
      sb1->setSingleStep(m_step);
      sb1->setDecimals(m_decimal);
      sb1->setPrefix(m_prefix);
      sb1->setSuffix(m_suffix);
      connect(sb1, qOverload<double>(&ZDoubleSpinBox::valueChanged), this, &ZDVec2Parameter::setValue1);
      connect(this, &ZDVec2Parameter::value1WillChange, sb1, &ZDoubleSpinBox::setValueBlockSignals);
      if (m_nameOfEachValue.at(0).isEmpty()) {
        lo->addWidget(sb1);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[0]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sb1);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sb1);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sb2 = new ZDoubleSpinBox();
      sb2->setRange(m_min[1], m_max[1]);
      sb2->setValue(m_value[1]);
      sb2->setSingleStep(m_step);
      sb2->setDecimals(m_decimal);
      sb2->setPrefix(m_prefix);
      sb2->setSuffix(m_suffix);
      connect(sb2, qOverload<double>(&ZDoubleSpinBox::valueChanged), this, &ZDVec2Parameter::setValue2);
      connect(this, &ZDVec2Parameter::value2WillChange, sb2, &ZDoubleSpinBox::setValueBlockSignals);
      if (m_nameOfEachValue.at(1).isEmpty()) {
        lo->addWidget(sb2);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[1]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sb2);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sb2);
          lo->addLayout(hlo);
        }
      }
    }
  } else {
    {
      auto sbws1 = new ZDoubleSpinBoxWithSlider(m_value[0],
                                                m_min[0],
                                                m_max[0],
                                                m_step,
                                                m_decimal,
                                                m_tracking,
                                                m_prefix,
                                                m_suffix,
                                                parent);
      connect(sbws1, &ZDoubleSpinBoxWithSlider::valueChanged, this, &ZDVec2Parameter::setValue1);
      connect(this, &ZDVec2Parameter::value1WillChange, sbws1, &ZDoubleSpinBoxWithSlider::setValueBlockSignals);
      if (m_nameOfEachValue.at(0).isEmpty()) {
        lo->addWidget(sbws1);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[0]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sbws1);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sbws1);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sbws2 = new ZDoubleSpinBoxWithSlider(m_value[1],
                                                m_min[1],
                                                m_max[1],
                                                m_step,
                                                m_decimal,
                                                m_tracking,
                                                m_prefix,
                                                m_suffix,
                                                parent);
      connect(sbws2, &ZDoubleSpinBoxWithSlider::valueChanged, this, &ZDVec2Parameter::setValue2);
      connect(this, &ZDVec2Parameter::value2WillChange, sbws2, &ZDoubleSpinBoxWithSlider::setValueBlockSignals);
      if (m_nameOfEachValue.at(1).isEmpty()) {
        lo->addWidget(sbws2);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[1]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sbws2);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sbws2);
          lo->addLayout(hlo);
        }
      }
    }
  }

  w->setLayout(lo);
  return w;
}

//---------------------------------------------------------------------------------------------------------------

ZDVec3Parameter::ZDVec3Parameter(const QString& name, QObject* parent)
  : ZNumericVectorParameter<glm::dvec3>(name,
                                        glm::dvec3(0.0),
                                        glm::dvec3(std::numeric_limits<double>::lowest()),
                                        glm::dvec3(std::numeric_limits<double>::max()),
                                        parent)
{
  addStyle("SPINBOX");
  addStyle("COLOR");
}

ZDVec3Parameter::ZDVec3Parameter(const QString& name, glm::dvec3 value, glm::dvec3 min, glm::dvec3 max, QObject* parent)
  : ZNumericVectorParameter<glm::dvec3>(name, value, min, max, parent)
{
  addStyle("SPINBOX");
  addStyle("COLOR");
}

void ZDVec3Parameter::setValue1(double v)
{
  set(glm::dvec3(v, m_value[1], m_value[2]));
}

void ZDVec3Parameter::setValue2(double v)
{
  set(glm::dvec3(m_value[0], v, m_value[2]));
}

void ZDVec3Parameter::setValue3(double v)
{
  set(glm::dvec3(m_value[0], m_value[1], v));
}

// Read-only hook: emit per-component willChange; never mutate 'value'.
void ZDVec3Parameter::beforeChange(const glm::dvec3& value)
{
  if (value[0] != m_value[0]) {
    Q_EMIT value1WillChange(value[0]);
  }
  if (value[1] != m_value[1]) {
    Q_EMIT value2WillChange(value[1]);
  }
  if (value[2] != m_value[2]) {
    Q_EMIT value3WillChange(value[2]);
  }
}

QWidget* ZDVec3Parameter::actualCreateWidget(QWidget* parent)
{
  if (m_style == "COLOR") {
    return new ZClickableColorLabel(this, parent);
  }

  QWidget* w;
  if (m_widgetOrientation == Qt::Horizontal) {
    w = new QWidget(parent);
  } else {
    w = new QGroupBox(m_groupBoxName, parent);
  }
  QBoxLayout* lo;
  if (m_widgetOrientation == Qt::Horizontal) {
    lo = new QHBoxLayout();
  } else {
    lo = new QVBoxLayout();
  }

  if (m_style == "SPINBOX") {
    {
      auto sb1 = new ZDoubleSpinBox();
      sb1->setRange(m_min[0], m_max[0]);
      sb1->setValue(m_value[0]);
      sb1->setSingleStep(m_step);
      sb1->setDecimals(m_decimal);
      sb1->setPrefix(m_prefix);
      sb1->setSuffix(m_suffix);
      connect(sb1, qOverload<double>(&ZDoubleSpinBox::valueChanged), this, &ZDVec3Parameter::setValue1);
      connect(this, &ZDVec3Parameter::value1WillChange, sb1, &ZDoubleSpinBox::setValueBlockSignals);
      if (m_nameOfEachValue.at(0).isEmpty()) {
        lo->addWidget(sb1);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[0]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sb1);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sb1);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sb2 = new ZDoubleSpinBox();
      sb2->setRange(m_min[1], m_max[1]);
      sb2->setValue(m_value[1]);
      sb2->setSingleStep(m_step);
      sb2->setDecimals(m_decimal);
      sb2->setPrefix(m_prefix);
      sb2->setSuffix(m_suffix);
      connect(sb2, qOverload<double>(&ZDoubleSpinBox::valueChanged), this, &ZDVec3Parameter::setValue2);
      connect(this, &ZDVec3Parameter::value2WillChange, sb2, &ZDoubleSpinBox::setValueBlockSignals);
      if (m_nameOfEachValue.at(1).isEmpty()) {
        lo->addWidget(sb2);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[1]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sb2);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sb2);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sb3 = new ZDoubleSpinBox();
      sb3->setRange(m_min[2], m_max[2]);
      sb3->setValue(m_value[2]);
      sb3->setSingleStep(m_step);
      sb3->setDecimals(m_decimal);
      sb3->setPrefix(m_prefix);
      sb3->setSuffix(m_suffix);
      connect(sb3, qOverload<double>(&ZDoubleSpinBox::valueChanged), this, &ZDVec3Parameter::setValue3);
      connect(this, &ZDVec3Parameter::value3WillChange, sb3, &ZDoubleSpinBox::setValueBlockSignals);
      if (m_nameOfEachValue.at(2).isEmpty()) {
        lo->addWidget(sb3);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[2]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sb3);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sb3);
          lo->addLayout(hlo);
        }
      }
    }
  } else {
    {
      auto sbws1 = new ZDoubleSpinBoxWithSlider(m_value[0],
                                                m_min[0],
                                                m_max[0],
                                                m_step,
                                                m_decimal,
                                                m_tracking,
                                                m_prefix,
                                                m_suffix,
                                                parent);
      connect(sbws1, &ZDoubleSpinBoxWithSlider::valueChanged, this, &ZDVec3Parameter::setValue1);
      connect(this, &ZDVec3Parameter::value1WillChange, sbws1, &ZDoubleSpinBoxWithSlider::setValueBlockSignals);
      if (m_nameOfEachValue.at(0).isEmpty()) {
        lo->addWidget(sbws1);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[0]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sbws1);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sbws1);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sbws2 = new ZDoubleSpinBoxWithSlider(m_value[1],
                                                m_min[1],
                                                m_max[1],
                                                m_step,
                                                m_decimal,
                                                m_tracking,
                                                m_prefix,
                                                m_suffix,
                                                parent);
      connect(sbws2, &ZDoubleSpinBoxWithSlider::valueChanged, this, &ZDVec3Parameter::setValue2);
      connect(this, &ZDVec3Parameter::value2WillChange, sbws2, &ZDoubleSpinBoxWithSlider::setValueBlockSignals);
      if (m_nameOfEachValue.at(1).isEmpty()) {
        lo->addWidget(sbws2);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[1]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sbws2);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sbws2);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sbws3 = new ZDoubleSpinBoxWithSlider(m_value[2],
                                                m_min[2],
                                                m_max[2],
                                                m_step,
                                                m_decimal,
                                                m_tracking,
                                                m_prefix,
                                                m_suffix,
                                                parent);
      connect(sbws3, &ZDoubleSpinBoxWithSlider::valueChanged, this, &ZDVec3Parameter::setValue3);
      connect(this, &ZDVec3Parameter::value3WillChange, sbws3, &ZDoubleSpinBoxWithSlider::setValueBlockSignals);
      if (m_nameOfEachValue.at(2).isEmpty()) {
        lo->addWidget(sbws3);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[2]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sbws3);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sbws3);
          lo->addLayout(hlo);
        }
      }
    }
  }

  w->setLayout(lo);
  return w;
}

//---------------------------------------------------------------------------------------------------------------

ZDVec4Parameter::ZDVec4Parameter(const QString& name, QObject* parent)
  : ZNumericVectorParameter<glm::dvec4>(name,
                                        glm::dvec4(0.0),
                                        glm::dvec4(std::numeric_limits<double>::lowest()),
                                        glm::dvec4(std::numeric_limits<double>::max()),
                                        parent)
{
  addStyle("SPINBOX");
  addStyle("COLOR");
}

ZDVec4Parameter::ZDVec4Parameter(const QString& name, glm::dvec4 value, glm::dvec4 min, glm::dvec4 max, QObject* parent)
  : ZNumericVectorParameter<glm::dvec4>(name, value, min, max, parent)
{
  addStyle("SPINBOX");
  addStyle("COLOR");
}

void ZDVec4Parameter::setValue1(double v)
{
  set(glm::dvec4(v, m_value[1], m_value[2], m_value[3]));
}

void ZDVec4Parameter::setValue2(double v)
{
  set(glm::dvec4(m_value[0], v, m_value[2], m_value[3]));
}

void ZDVec4Parameter::setValue3(double v)
{
  set(glm::dvec4(m_value[0], m_value[1], v, m_value[3]));
}

void ZDVec4Parameter::setValue4(double v)
{
  set(glm::dvec4(m_value[0], m_value[1], m_value[2], v));
}

// Read-only hook: emit per-component willChange; never mutate 'value'.
void ZDVec4Parameter::beforeChange(const glm::dvec4& value)
{
  if (value[0] != m_value[0]) {
    Q_EMIT value1WillChange(value[0]);
  }
  if (value[1] != m_value[1]) {
    Q_EMIT value2WillChange(value[1]);
  }
  if (value[2] != m_value[2]) {
    Q_EMIT value3WillChange(value[2]);
  }
  if (value[3] != m_value[3]) {
    Q_EMIT value4WillChange(value[3]);
  }
}

QWidget* ZDVec4Parameter::actualCreateWidget(QWidget* parent)
{
  if (m_style == "COLOR") {
    return new ZClickableColorLabel(this, parent);
  }

  QWidget* w;
  if (m_widgetOrientation == Qt::Horizontal) {
    w = new QWidget(parent);
  } else {
    w = new QGroupBox(m_groupBoxName, parent);
  }
  QBoxLayout* lo;
  if (m_widgetOrientation == Qt::Horizontal) {
    lo = new QHBoxLayout();
  } else {
    lo = new QVBoxLayout();
  }

  if (m_style == "SPINBOX") {
    {
      auto sb1 = new ZDoubleSpinBox();
      sb1->setRange(m_min[0], m_max[0]);
      sb1->setValue(m_value[0]);
      sb1->setSingleStep(m_step);
      sb1->setDecimals(m_decimal);
      sb1->setPrefix(m_prefix);
      sb1->setSuffix(m_suffix);
      connect(sb1, qOverload<double>(&ZDoubleSpinBox::valueChanged), this, &ZDVec4Parameter::setValue1);
      connect(this, &ZDVec4Parameter::value1WillChange, sb1, &ZDoubleSpinBox::setValueBlockSignals);
      if (m_nameOfEachValue.at(0).isEmpty()) {
        lo->addWidget(sb1);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[0]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sb1);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sb1);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sb2 = new ZDoubleSpinBox();
      sb2->setRange(m_min[1], m_max[1]);
      sb2->setValue(m_value[1]);
      sb2->setSingleStep(m_step);
      sb2->setDecimals(m_decimal);
      sb2->setPrefix(m_prefix);
      sb2->setSuffix(m_suffix);
      connect(sb2, qOverload<double>(&ZDoubleSpinBox::valueChanged), this, &ZDVec4Parameter::setValue2);
      connect(this, &ZDVec4Parameter::value2WillChange, sb2, &ZDoubleSpinBox::setValueBlockSignals);
      if (m_nameOfEachValue.at(1).isEmpty()) {
        lo->addWidget(sb2);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[1]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sb2);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sb2);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sb3 = new ZDoubleSpinBox();
      sb3->setRange(m_min[2], m_max[2]);
      sb3->setValue(m_value[2]);
      sb3->setSingleStep(m_step);
      sb3->setDecimals(m_decimal);
      sb3->setPrefix(m_prefix);
      sb3->setSuffix(m_suffix);
      connect(sb3, qOverload<double>(&ZDoubleSpinBox::valueChanged), this, &ZDVec4Parameter::setValue3);
      connect(this, &ZDVec4Parameter::value3WillChange, sb3, &ZDoubleSpinBox::setValueBlockSignals);
      if (m_nameOfEachValue.at(2).isEmpty()) {
        lo->addWidget(sb3);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[2]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sb3);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sb3);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sb4 = new ZDoubleSpinBox();
      sb4->setRange(m_min[3], m_max[3]);
      sb4->setValue(m_value[3]);
      sb4->setSingleStep(m_step);
      sb4->setDecimals(m_decimal);
      sb4->setPrefix(m_prefix);
      sb4->setSuffix(m_suffix);
      connect(sb4, qOverload<double>(&ZDoubleSpinBox::valueChanged), this, &ZDVec4Parameter::setValue4);
      connect(this, &ZDVec4Parameter::value4WillChange, sb4, &ZDoubleSpinBox::setValueBlockSignals);
      if (m_nameOfEachValue.at(3).isEmpty()) {
        lo->addWidget(sb4);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[3]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sb4);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sb4);
          lo->addLayout(hlo);
        }
      }
    }
  } else {
    {
      auto sbws1 = new ZDoubleSpinBoxWithSlider(m_value[0],
                                                m_min[0],
                                                m_max[0],
                                                m_step,
                                                m_decimal,
                                                m_tracking,
                                                m_prefix,
                                                m_suffix,
                                                parent);
      connect(sbws1, &ZDoubleSpinBoxWithSlider::valueChanged, this, &ZDVec4Parameter::setValue1);
      connect(this, &ZDVec4Parameter::value1WillChange, sbws1, &ZDoubleSpinBoxWithSlider::setValueBlockSignals);
      if (m_nameOfEachValue.at(0).isEmpty()) {
        lo->addWidget(sbws1);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[0]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sbws1);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sbws1);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sbws2 = new ZDoubleSpinBoxWithSlider(m_value[1],
                                                m_min[1],
                                                m_max[1],
                                                m_step,
                                                m_decimal,
                                                m_tracking,
                                                m_prefix,
                                                m_suffix,
                                                parent);
      connect(sbws2, &ZDoubleSpinBoxWithSlider::valueChanged, this, &ZDVec4Parameter::setValue2);
      connect(this, &ZDVec4Parameter::value2WillChange, sbws2, &ZDoubleSpinBoxWithSlider::setValueBlockSignals);
      if (m_nameOfEachValue.at(1).isEmpty()) {
        lo->addWidget(sbws2);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[1]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sbws2);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sbws2);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sbws3 = new ZDoubleSpinBoxWithSlider(m_value[2],
                                                m_min[2],
                                                m_max[2],
                                                m_step,
                                                m_decimal,
                                                m_tracking,
                                                m_prefix,
                                                m_suffix,
                                                parent);
      connect(sbws3, &ZDoubleSpinBoxWithSlider::valueChanged, this, &ZDVec4Parameter::setValue3);
      connect(this, &ZDVec4Parameter::value3WillChange, sbws3, &ZDoubleSpinBoxWithSlider::setValueBlockSignals);
      if (m_nameOfEachValue.at(2).isEmpty()) {
        lo->addWidget(sbws3);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[2]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sbws3);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sbws3);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sbws4 = new ZDoubleSpinBoxWithSlider(m_value[3],
                                                m_min[3],
                                                m_max[3],
                                                m_step,
                                                m_decimal,
                                                m_tracking,
                                                m_prefix,
                                                m_suffix,
                                                parent);
      connect(sbws4, &ZDoubleSpinBoxWithSlider::valueChanged, this, &ZDVec4Parameter::setValue4);
      connect(this, &ZDVec4Parameter::value4WillChange, sbws4, &ZDoubleSpinBoxWithSlider::setValueBlockSignals);
      if (m_nameOfEachValue.at(3).isEmpty()) {
        lo->addWidget(sbws4);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[3]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sbws4);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sbws4);
          lo->addLayout(hlo);
        }
      }
    }
  }

  w->setLayout(lo);
  return w;
}

//-------------------------------------------------------------------------------------------------

ZIVec2Parameter::ZIVec2Parameter(const QString& name, QObject* parent)
  : ZNumericVectorParameter<glm::ivec2>(name,
                                        glm::ivec2(0),
                                        glm::ivec2(std::numeric_limits<int>::min()),
                                        glm::ivec2(std::numeric_limits<int>::max()),
                                        parent)
{
  addStyle("SPINBOX");
}

ZIVec2Parameter::ZIVec2Parameter(const QString& name, glm::ivec2 value, glm::ivec2 min, glm::ivec2 max, QObject* parent)
  : ZNumericVectorParameter<glm::ivec2>(name, value, min, max, parent)
{
  addStyle("SPINBOX");
}

void ZIVec2Parameter::setValue1(int v)
{
  set(glm::ivec2(v, m_value[1]));
}

void ZIVec2Parameter::setValue2(int v)
{
  set(glm::ivec2(m_value[0], v));
}

// Read-only hook: emit per-component willChange; never mutate 'value'.
void ZIVec2Parameter::beforeChange(const glm::ivec2& value)
{
  if (value[0] != m_value[0]) {
    Q_EMIT value1WillChange(value[0]);
  }
  if (value[1] != m_value[1]) {
    Q_EMIT value2WillChange(value[1]);
  }
}

QWidget* ZIVec2Parameter::actualCreateWidget(QWidget* parent)
{
  QWidget* w;
  if (m_widgetOrientation == Qt::Horizontal) {
    w = new QWidget(parent);
  } else {
    w = new QGroupBox(m_groupBoxName, parent);
  }
  QBoxLayout* lo;
  if (m_widgetOrientation == Qt::Horizontal) {
    lo = new QHBoxLayout();
  } else {
    lo = new QVBoxLayout();
  }

  if (m_style == "SPINBOX") {
    {
      auto sb1 = new ZSpinBox();
      sb1->setRange(m_min[0], m_max[0]);
      sb1->setValue(m_value[0]);
      sb1->setSingleStep(m_step);
      sb1->setPrefix(m_prefix);
      sb1->setSuffix(m_suffix);
      connect(sb1, qOverload<int>(&ZSpinBox::valueChanged), this, &ZIVec2Parameter::setValue1);
      connect(this, &ZIVec2Parameter::value1WillChange, sb1, &ZSpinBox::setValueBlockSignals);
      if (m_nameOfEachValue.at(0).isEmpty()) {
        lo->addWidget(sb1);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[0]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sb1);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sb1);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sb2 = new ZSpinBox();
      sb2->setRange(m_min[1], m_max[1]);
      sb2->setValue(m_value[1]);
      sb2->setSingleStep(m_step);
      sb2->setPrefix(m_prefix);
      sb2->setSuffix(m_suffix);
      connect(sb2, qOverload<int>(&ZSpinBox::valueChanged), this, &ZIVec2Parameter::setValue2);
      connect(this, &ZIVec2Parameter::value2WillChange, sb2, &ZSpinBox::setValueBlockSignals);
      if (m_nameOfEachValue.at(1).isEmpty()) {
        lo->addWidget(sb2);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[1]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sb2);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sb2);
          lo->addLayout(hlo);
        }
      }
    }
  } else {
    {
      auto sbws1 =
        new ZSpinBoxWithSlider(m_value[0], m_min[0], m_max[0], m_step, m_tracking, m_prefix, m_suffix, parent);
      connect(sbws1, &ZSpinBoxWithSlider::valueChanged, this, &ZIVec2Parameter::setValue1);
      connect(this, &ZIVec2Parameter::value1WillChange, sbws1, &ZSpinBoxWithSlider::setValueBlockSignals);
      if (m_nameOfEachValue.at(0).isEmpty()) {
        lo->addWidget(sbws1);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[0]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sbws1);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sbws1);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sbws2 =
        new ZSpinBoxWithSlider(m_value[1], m_min[1], m_max[1], m_step, m_tracking, m_prefix, m_suffix, parent);
      connect(sbws2, &ZSpinBoxWithSlider::valueChanged, this, &ZIVec2Parameter::setValue2);
      connect(this, &ZIVec2Parameter::value2WillChange, sbws2, &ZSpinBoxWithSlider::setValueBlockSignals);
      if (m_nameOfEachValue.at(1).isEmpty()) {
        lo->addWidget(sbws2);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[1]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sbws2);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sbws2);
          lo->addLayout(hlo);
        }
      }
    }
  }

  w->setLayout(lo);
  return w;
}

//-------------------------------------------------------------------------------------------------

ZIVec3Parameter::ZIVec3Parameter(const QString& name, QObject* parent)
  : ZNumericVectorParameter<glm::ivec3>(name,
                                        glm::ivec3(0),
                                        glm::ivec3(std::numeric_limits<int>::min()),
                                        glm::ivec3(std::numeric_limits<int>::max()),
                                        parent)
{
  addStyle("SPINBOX");
}

ZIVec3Parameter::ZIVec3Parameter(const QString& name, glm::ivec3 value, glm::ivec3 min, glm::ivec3 max, QObject* parent)
  : ZNumericVectorParameter<glm::ivec3>(name, value, min, max, parent)
{
  addStyle("SPINBOX");
}

void ZIVec3Parameter::setValue1(int v)
{
  set(glm::ivec3(v, m_value[1], m_value[2]));
}

void ZIVec3Parameter::setValue2(int v)
{
  set(glm::ivec3(m_value[0], v, m_value[2]));
}

void ZIVec3Parameter::setValue3(int v)
{
  set(glm::ivec3(m_value[0], m_value[1], v));
}

// Read-only hook: emit per-component willChange; never mutate 'value'.
void ZIVec3Parameter::beforeChange(const glm::ivec3& value)
{
  if (value[0] != m_value[0]) {
    Q_EMIT value1WillChange(value[0]);
  }
  if (value[1] != m_value[1]) {
    Q_EMIT value2WillChange(value[1]);
  }
  if (value[2] != m_value[2]) {
    Q_EMIT value3WillChange(value[2]);
  }
}

QWidget* ZIVec3Parameter::actualCreateWidget(QWidget* parent)
{
  QWidget* w;
  if (m_widgetOrientation == Qt::Horizontal) {
    w = new QWidget(parent);
  } else {
    w = new QGroupBox(m_groupBoxName, parent);
  }
  QBoxLayout* lo;
  if (m_widgetOrientation == Qt::Horizontal) {
    lo = new QHBoxLayout();
  } else {
    lo = new QVBoxLayout();
  }

  if (m_style == "SPINBOX") {
    {
      auto sb1 = new ZSpinBox();
      sb1->setRange(m_min[0], m_max[0]);
      sb1->setValue(m_value[0]);
      sb1->setSingleStep(m_step);
      sb1->setPrefix(m_prefix);
      sb1->setSuffix(m_suffix);
      connect(sb1, qOverload<int>(&ZSpinBox::valueChanged), this, &ZIVec3Parameter::setValue1);
      connect(this, &ZIVec3Parameter::value1WillChange, sb1, &ZSpinBox::setValueBlockSignals);
      if (m_nameOfEachValue.at(0).isEmpty()) {
        lo->addWidget(sb1);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[0]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sb1);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sb1);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sb2 = new ZSpinBox();
      sb2->setRange(m_min[1], m_max[1]);
      sb2->setValue(m_value[1]);
      sb2->setSingleStep(m_step);
      sb2->setPrefix(m_prefix);
      sb2->setSuffix(m_suffix);
      connect(sb2, qOverload<int>(&ZSpinBox::valueChanged), this, &ZIVec3Parameter::setValue2);
      connect(this, &ZIVec3Parameter::value2WillChange, sb2, &ZSpinBox::setValueBlockSignals);
      if (m_nameOfEachValue.at(1).isEmpty()) {
        lo->addWidget(sb2);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[1]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sb2);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sb2);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sb3 = new ZSpinBox();
      sb3->setRange(m_min[2], m_max[2]);
      sb3->setValue(m_value[2]);
      sb3->setSingleStep(m_step);
      sb3->setPrefix(m_prefix);
      sb3->setSuffix(m_suffix);
      connect(sb3, qOverload<int>(&ZSpinBox::valueChanged), this, &ZIVec3Parameter::setValue3);
      connect(this, &ZIVec3Parameter::value3WillChange, sb3, &ZSpinBox::setValueBlockSignals);
      if (m_nameOfEachValue.at(2).isEmpty()) {
        lo->addWidget(sb3);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[2]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sb3);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sb3);
          lo->addLayout(hlo);
        }
      }
    }
  } else {
    {
      auto sbws1 =
        new ZSpinBoxWithSlider(m_value[0], m_min[0], m_max[0], m_step, m_tracking, m_prefix, m_suffix, parent);
      connect(sbws1, &ZSpinBoxWithSlider::valueChanged, this, &ZIVec3Parameter::setValue1);
      connect(this, &ZIVec3Parameter::value1WillChange, sbws1, &ZSpinBoxWithSlider::setValueBlockSignals);
      if (m_nameOfEachValue.at(0).isEmpty()) {
        lo->addWidget(sbws1);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[0]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sbws1);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sbws1);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sbws2 =
        new ZSpinBoxWithSlider(m_value[1], m_min[1], m_max[1], m_step, m_tracking, m_prefix, m_suffix, parent);
      connect(sbws2, &ZSpinBoxWithSlider::valueChanged, this, &ZIVec3Parameter::setValue2);
      connect(this, &ZIVec3Parameter::value2WillChange, sbws2, &ZSpinBoxWithSlider::setValueBlockSignals);
      if (m_nameOfEachValue.at(1).isEmpty()) {
        lo->addWidget(sbws2);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[1]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sbws2);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sbws2);
          lo->addLayout(hlo);
        }
      }
    }
    {
      auto sbws3 =
        new ZSpinBoxWithSlider(m_value[2], m_min[2], m_max[2], m_step, m_tracking, m_prefix, m_suffix, parent);
      connect(sbws3, &ZSpinBoxWithSlider::valueChanged, this, &ZIVec3Parameter::setValue3);
      connect(this, &ZIVec3Parameter::value3WillChange, sbws3, &ZSpinBoxWithSlider::setValueBlockSignals);
      if (m_nameOfEachValue.at(2).isEmpty()) {
        lo->addWidget(sbws3);
      } else {
        auto lb = new QLabel(m_nameOfEachValue[2]);
        lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (m_widgetOrientation == Qt::Horizontal) {
          lo->addWidget(lb);
          lo->addWidget(sbws3);
        } else {
          auto hlo = new QHBoxLayout();
          hlo->addWidget(lb);
          hlo->addWidget(sbws3);
          lo->addLayout(hlo);
        }
      }
    }
  }

  w->setLayout(lo);
  return w;
}

//-------------------------------------------------------------------------------------------------

ZIntSpanParameter::ZIntSpanParameter(const QString& name, QObject* parent)
  : ZNumericSpanParameter<glm::ivec2>(name,
                                      glm::ivec2(0, 0),
                                      std::numeric_limits<int>::min(),
                                      std::numeric_limits<int>::max(),
                                      parent)
{
  addStyle("SPINBOX");
}

ZIntSpanParameter::ZIntSpanParameter(const QString& name, glm::ivec2 value, int min, int max, QObject* parent)
  : ZNumericSpanParameter<glm::ivec2>(name, value, min, max, parent)
{
  addStyle("SPINBOX");
}

void ZIntSpanParameter::setLowerValue(int v)
{
  if (v <= m_value[1]) {
    set(glm::ivec2(v, m_value[1]));
  }
}

void ZIntSpanParameter::setUpperValue(int v)
{
  if (v >= m_value[0]) {
    set(glm::ivec2(m_value[0], v));
  }
}

// Read-only hook: emit per-endpoint willChange; never mutate 'value'.
void ZIntSpanParameter::beforeChange(const glm::ivec2& value)
{
  if (value[0] != m_value[0]) {
    Q_EMIT lowerValueWillChange(value[0]);
  }
  if (value[1] != m_value[1]) {
    Q_EMIT upperValueWillChange(value[1]);
  }
}

QWidget* ZIntSpanParameter::actualCreateWidget(QWidget* parent)
{
  if (m_style == "SPINBOX") {
    QWidget* w;
    if (m_widgetOrientation == Qt::Horizontal) {
      w = new QWidget(parent);
    } else {
      w = new QGroupBox(m_groupBoxName, parent);
    }
    QBoxLayout* lo;
    if (m_widgetOrientation == Qt::Horizontal) {
      lo = new QHBoxLayout();
    } else {
      lo = new QVBoxLayout();
    }

    auto sb1 = new ZSpinBox();
    sb1->setRange(m_min, m_value[1]);
    sb1->setValue(m_value[0]);
    sb1->setSingleStep(m_step);
    sb1->setPrefix(m_prefix);
    sb1->setSuffix(m_suffix);
    connect(sb1, qOverload<int>(&ZSpinBox::valueChanged), this, &ZIntSpanParameter::setLowerValue);
    connect(this, &ZIntSpanParameter::lowerValueWillChange, sb1, &ZSpinBox::setValueBlockSignals);
    if (m_nameOfEachValue.at(0).isEmpty()) {
      lo->addWidget(sb1);
    } else {
      auto lb = new QLabel(m_nameOfEachValue[0]);
      lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
      lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
      if (m_widgetOrientation == Qt::Horizontal) {
        lo->addWidget(lb);
        lo->addWidget(sb1);
      } else {
        auto hlo = new QHBoxLayout();
        hlo->addWidget(lb);
        hlo->addWidget(sb1);
        lo->addLayout(hlo);
      }
    }
    auto sb2 = new ZSpinBox();
    sb2->setRange(m_value[0], m_max);
    sb2->setValue(m_value[1]);
    sb2->setSingleStep(m_step);
    sb2->setPrefix(m_prefix);
    sb2->setSuffix(m_suffix);
    connect(sb2, qOverload<int>(&ZSpinBox::valueChanged), this, &ZIntSpanParameter::setUpperValue);
    connect(this, &ZIntSpanParameter::upperValueWillChange, sb2, &ZSpinBox::setValueBlockSignals);
    if (m_nameOfEachValue.at(1).isEmpty()) {
      lo->addWidget(sb2);
    } else {
      auto lb = new QLabel(m_nameOfEachValue[1]);
      lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
      lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
      if (m_widgetOrientation == Qt::Horizontal) {
        lo->addWidget(lb);
        lo->addWidget(sb2);
      } else {
        auto hlo = new QHBoxLayout();
        hlo->addWidget(lb);
        hlo->addWidget(sb2);
        lo->addLayout(hlo);
      }
    }
    connect(sb1, qOverload<int>(&ZSpinBox::valueChanged), sb2, &ZSpinBox::setMinimum);
    connect(sb2, qOverload<int>(&ZSpinBox::valueChanged), sb1, &ZSpinBox::setMaximum);
    lo->setContentsMargins(0, 0, 0, 0);
    w->setLayout(lo);
    return w;
  } else {
    auto spanSlider = new ZSpanSliderWithSpinBox(m_value[0], m_value[1], m_min, m_max, m_step, m_tracking, parent);
    connect(spanSlider, &ZSpanSliderWithSpinBox::lowerValueChanged, this, &ZIntSpanParameter::setLowerValue);
    connect(spanSlider, &ZSpanSliderWithSpinBox::upperValueChanged, this, &ZIntSpanParameter::setUpperValue);
    connect(this,
            &ZIntSpanParameter::lowerValueWillChange,
            spanSlider,
            &ZSpanSliderWithSpinBox::setLowerValueBlockSignals);
    connect(this,
            &ZIntSpanParameter::upperValueWillChange,
            spanSlider,
            &ZSpanSliderWithSpinBox::setUpperValueBlockSignals);
    connect(this, &ZIntSpanParameter::rangeChanged, spanSlider, &ZSpanSliderWithSpinBox::setDataRangeBlockSignals);
    return spanSlider;
  }
}

void ZIntSpanParameter::changeRange()
{
  Q_EMIT rangeChanged(m_min, m_max);
}

ZFloatSpanParameter::ZFloatSpanParameter(const QString& name, QObject* parent)
  : ZNumericSpanParameter<glm::vec2>(name,
                                     glm::vec2(0.f, 0.f),
                                     std::numeric_limits<float>::lowest(),
                                     std::numeric_limits<float>::max(),
                                     parent)
{
  addStyle("SPINBOX");
}

ZFloatSpanParameter::ZFloatSpanParameter(const QString& name, glm::vec2 value, float min, float max, QObject* parent)
  : ZNumericSpanParameter<glm::vec2>(name, value, min, max, parent)
{
  addStyle("SPINBOX");
}

void ZFloatSpanParameter::setLowerValue(double v)
{
  if (static_cast<float>(v) <= m_value[1]) {
    set(glm::vec2(static_cast<float>(v), m_value[1]));
  }
}

void ZFloatSpanParameter::setUpperValue(double v)
{
  if (static_cast<float>(v) >= m_value[0]) {
    set(glm::vec2(m_value[0], static_cast<float>(v)));
  }
}

// Read-only hook: emit per-endpoint willChange; never mutate 'value'.
void ZFloatSpanParameter::beforeChange(const glm::vec2& value)
{
  if (value[0] != m_value[0]) {
    Q_EMIT lowerValueWillChange(value[0]);
  }
  if (value[1] != m_value[1]) {
    Q_EMIT upperValueWillChange(value[1]);
  }
}

QWidget* ZFloatSpanParameter::actualCreateWidget(QWidget* parent)
{
  if (m_style == "SPINBOX") {
    QWidget* w;
    if (m_widgetOrientation == Qt::Horizontal) {
      w = new QWidget(parent);
    } else {
      w = new QGroupBox(m_groupBoxName, parent);
    }
    QBoxLayout* lo;
    if (m_widgetOrientation == Qt::Horizontal) {
      lo = new QHBoxLayout();
    } else {
      lo = new QVBoxLayout();
    }

    auto sb1 = new ZDoubleSpinBox();
    sb1->setRange(m_min, m_value[1]);
    sb1->setValue(m_value[0]);
    sb1->setSingleStep(m_step);
    sb1->setDecimals(m_decimal);
    sb1->setPrefix(m_prefix);
    sb1->setSuffix(m_suffix);
    connect(sb1, qOverload<double>(&ZDoubleSpinBox::valueChanged), this, &ZFloatSpanParameter::setLowerValue);
    connect(this, &ZFloatSpanParameter::lowerValueWillChange, sb1, &ZDoubleSpinBox::setValueBlockSignals);
    if (m_nameOfEachValue.at(0).isEmpty()) {
      lo->addWidget(sb1);
    } else {
      auto lb = new QLabel(m_nameOfEachValue[0]);
      lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
      lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
      if (m_widgetOrientation == Qt::Horizontal) {
        lo->addWidget(lb);
        lo->addWidget(sb1);
      } else {
        auto hlo = new QHBoxLayout();
        hlo->addWidget(lb);
        hlo->addWidget(sb1);
        lo->addLayout(hlo);
      }
    }
    auto sb2 = new ZDoubleSpinBox();
    sb2->setRange(m_value[0], m_max);
    sb2->setValue(m_value[1]);
    sb2->setSingleStep(m_step);
    sb2->setDecimals(m_decimal);
    sb2->setPrefix(m_prefix);
    sb2->setSuffix(m_suffix);
    connect(sb2, qOverload<double>(&ZDoubleSpinBox::valueChanged), this, &ZFloatSpanParameter::setUpperValue);
    connect(this, &ZFloatSpanParameter::upperValueWillChange, sb2, &ZDoubleSpinBox::setValueBlockSignals);
    if (m_nameOfEachValue.at(1).isEmpty()) {
      lo->addWidget(sb2);
    } else {
      auto lb = new QLabel(m_nameOfEachValue[1]);
      lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
      lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
      if (m_widgetOrientation == Qt::Horizontal) {
        lo->addWidget(lb);
        lo->addWidget(sb2);
      } else {
        auto hlo = new QHBoxLayout();
        hlo->addWidget(lb);
        hlo->addWidget(sb2);
        lo->addLayout(hlo);
      }
    }
    connect(sb1, qOverload<double>(&ZDoubleSpinBox::valueChanged), sb2, &ZDoubleSpinBox::setMinimum);
    connect(sb2, qOverload<double>(&ZDoubleSpinBox::valueChanged), sb1, &ZDoubleSpinBox::setMaximum);
    lo->setContentsMargins(0, 0, 0, 0);
    w->setLayout(lo);
    return w;
  } else {
    auto spanSlider =
      new ZDoubleSpanSliderWithSpinBox(m_value[0], m_value[1], m_min, m_max, m_step, m_decimal, m_tracking, parent);
    connect(spanSlider, &ZDoubleSpanSliderWithSpinBox::lowerValueChanged, this, &ZFloatSpanParameter::setLowerValue);
    connect(spanSlider, &ZDoubleSpanSliderWithSpinBox::upperValueChanged, this, &ZFloatSpanParameter::setUpperValue);
    connect(this,
            &ZFloatSpanParameter::lowerValueWillChange,
            spanSlider,
            &ZDoubleSpanSliderWithSpinBox::setLowerValueBlockSignals);
    connect(this,
            &ZFloatSpanParameter::upperValueWillChange,
            spanSlider,
            &ZDoubleSpanSliderWithSpinBox::setUpperValueBlockSignals);
    connect(this,
            &ZFloatSpanParameter::rangeChanged,
            spanSlider,
            &ZDoubleSpanSliderWithSpinBox::setDataRangeBlockSignals);
    return spanSlider;
  }
}

void ZFloatSpanParameter::changeRange()
{
  Q_EMIT rangeChanged(m_min, m_max);
}

ZDoubleSpanParameter::ZDoubleSpanParameter(const QString& name, QObject* parent)
  : ZNumericSpanParameter<glm::dvec2>(name,
                                      glm::dvec2(0.0, 0.0),
                                      std::numeric_limits<double>::lowest(),
                                      std::numeric_limits<double>::max(),
                                      parent)
{
  addStyle("SPINBOX");
}

ZDoubleSpanParameter::ZDoubleSpanParameter(const QString& name,
                                           glm::dvec2 value,
                                           double min,
                                           double max,
                                           QObject* parent)
  : ZNumericSpanParameter<glm::dvec2>(name, value, min, max, parent)
{
  addStyle("SPINBOX");
}

void ZDoubleSpanParameter::setLowerValue(double v)
{
  if (v <= m_value[1]) {
    set(glm::dvec2(v, m_value[1]));
  }
}

void ZDoubleSpanParameter::setUpperValue(double v)
{
  if (v >= m_value[0]) {
    set(glm::dvec2(m_value[0], v));
  }
}

// Read-only hook: emit per-endpoint willChange; never mutate 'value'.
void ZDoubleSpanParameter::beforeChange(const glm::dvec2& value)
{
  Q_EMIT spanWillChange(value[0], value[1]);
  if (value[0] != m_value[0]) {
    Q_EMIT lowerValueWillChange(value[0]);
  }
  if (value[1] != m_value[1]) {
    Q_EMIT upperValueWillChange(value[1]);
  }
}

QWidget* ZDoubleSpanParameter::actualCreateWidget(QWidget* parent)
{
  if (m_style == "SPINBOX") {
    QWidget* w;
    if (m_widgetOrientation == Qt::Horizontal) {
      w = new QWidget(parent);
    } else {
      w = new QGroupBox(m_groupBoxName, parent);
    }
    QBoxLayout* lo;
    if (m_widgetOrientation == Qt::Horizontal) {
      lo = new QHBoxLayout();
    } else {
      lo = new QVBoxLayout();
    }

    auto sb1 = new ZDoubleSpinBox();
    sb1->setDecimals(m_decimal);
    sb1->setRange(m_min, m_value[1]);
    sb1->setValue(m_value[0]);
    sb1->setSingleStep(m_step);
    sb1->setPrefix(m_prefix);
    sb1->setSuffix(m_suffix);
    if (m_nameOfEachValue.at(0).isEmpty()) {
      lo->addWidget(sb1);
    } else {
      auto lb = new QLabel(m_nameOfEachValue[0]);
      lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
      lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
      if (m_widgetOrientation == Qt::Horizontal) {
        lo->addWidget(lb);
        lo->addWidget(sb1);
      } else {
        auto hlo = new QHBoxLayout();
        hlo->addWidget(lb);
        hlo->addWidget(sb1);
        lo->addLayout(hlo);
      }
    }
    auto sb2 = new ZDoubleSpinBox();
    sb2->setDecimals(m_decimal);
    sb2->setRange(m_value[0], m_max);
    sb2->setValue(m_value[1]);
    sb2->setSingleStep(m_step);
    sb2->setPrefix(m_prefix);
    sb2->setSuffix(m_suffix);
    if (m_nameOfEachValue.at(1).isEmpty()) {
      lo->addWidget(sb2);
    } else {
      auto lb = new QLabel(m_nameOfEachValue[1]);
      lb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
      lb->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
      if (m_widgetOrientation == Qt::Horizontal) {
        lo->addWidget(lb);
        lo->addWidget(sb2);
      } else {
        auto hlo = new QHBoxLayout();
        hlo->addWidget(lb);
        hlo->addWidget(sb2);
        lo->addLayout(hlo);
      }
    }
    // Apply both endpoints together. One end of a new span can lie beyond
    // the old limit of the other, for example when switching animation keys.
    auto pending = std::make_shared<size_t>(0);
    const auto display = [sb1, sb2, pending](double lower, double upper) {
      if (*pending != 0) {
        return;
      }
      const QSignalBlocker blockLower(sb1);
      const QSignalBlocker blockUpper(sb2);
      sb1->setMaximum(upper);
      sb2->setMinimum(lower);
      sb1->setValue(lower);
      sb2->setValue(upper);
    };
    connect(this, &ZDoubleSpanParameter::spanWillChange, w, display);

    // Edits may queue on the rendering thread. An earlier reply must not
    // roll back a newer step. Only the UI thread accesses the pending count.
    const auto bind = [=, this](ZDoubleSpinBox* box, auto setter) {
      connect(box, &QDoubleSpinBox::valueChanged, w, [pending] {
        ++*pending;
      });
      connect(box,
              &QDoubleSpinBox::valueChanged,
              this,
              [this, pending, display, setter, widget = QPointer(w)](double value) {
                (this->*setter)(value);
                // A rejected edit has no change signal. Always return the accepted span.
                QMetaObject::invokeMethod(QCoreApplication::instance(), [pending, display, widget, span = m_value] {
                  --*pending;
                  if (widget) {
                    display(span.x, span.y);
                  }
                });
              });
    };
    connect(sb1, &QDoubleSpinBox::valueChanged, sb2, &QDoubleSpinBox::setMinimum);
    connect(sb2, &QDoubleSpinBox::valueChanged, sb1, &QDoubleSpinBox::setMaximum);
    bind(sb1, &ZDoubleSpanParameter::setLowerValue);
    bind(sb2, &ZDoubleSpanParameter::setUpperValue);
    lo->setContentsMargins(0, 0, 0, 0);
    w->setLayout(lo);
    return w;
  } else {
    auto spanSlider =
      new ZDoubleSpanSliderWithSpinBox(m_value[0], m_value[1], m_min, m_max, m_step, m_decimal, m_tracking, parent);
    connect(spanSlider, &ZDoubleSpanSliderWithSpinBox::lowerValueChanged, this, &ZDoubleSpanParameter::setLowerValue);
    connect(spanSlider, &ZDoubleSpanSliderWithSpinBox::upperValueChanged, this, &ZDoubleSpanParameter::setUpperValue);
    connect(this,
            &ZDoubleSpanParameter::lowerValueWillChange,
            spanSlider,
            &ZDoubleSpanSliderWithSpinBox::setLowerValueBlockSignals);
    connect(this,
            &ZDoubleSpanParameter::upperValueWillChange,
            spanSlider,
            &ZDoubleSpanSliderWithSpinBox::setUpperValueBlockSignals);
    connect(this,
            &ZDoubleSpanParameter::rangeChanged,
            spanSlider,
            &ZDoubleSpanSliderWithSpinBox::setDataRangeBlockSignals);
    return spanSlider;
  }
}

void ZDoubleSpanParameter::changeRange()
{
  Q_EMIT rangeChanged(m_min, m_max);
}

} // namespace nim
