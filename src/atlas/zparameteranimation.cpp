#include "zparameteranimation.h"

#include "zlog.h"
#include "zparameterfactory.h"
#include "zcameraparameteranimation.h"
#include "zserializationutils.h"
#include "zglobal.h"
#include <algorithm>
#include <utility>
#include <mutex>
#include <QThread>

namespace nim {

ZParameterAnimation::ZParameterAnimation(QString name, QString type, const QColor& color, QObject* parent)
  : QObject(parent)
  , m_name(std::move(name))
  , m_type(std::move(type))
  , m_color(color)
{}

ZParameterAnimation::~ZParameterAnimation()
{
  releaseParameter();
}

void ZParameterAnimation::bindParameter(ZParameter& para)
{
  std::scoped_lock lock(keysMutex());
  CHECK(para.type() == m_type);
  ++m_binding->revision;
  m_binding->parameter = &para;
  m_binding->owner = para.thread();
  m_binding->track = this;
}

void ZParameterAnimation::releaseParameter()
{
  std::scoped_lock lock(keysMutex());
  ++m_binding->revision;
  m_binding->parameter.clear();
  m_binding->owner = nullptr;
  m_binding->track = nullptr;
}

void ZParameterAnimation::deleteKey(ZParameterKey* key)
{
  std::scoped_lock lock(keysMutex());
  Q_EMIT keyAboutToDelete(key);
  const size_t oldSize = m_keys.size();
  std::erase_if(m_keys, [key](const auto& ckey) { return ckey.get() == key; });
  if (m_keys.size() != oldSize) {
    Q_EMIT keysChanged();
  }
}

void ZParameterAnimation::addKey(std::unique_ptr<ZParameterKey> key, bool keepRedundant)
{
  std::scoped_lock lock(keysMutex());
  CHECK(key);
  CHECK(key->time() >= 0.0);
  CHECK(key->value().type() == m_type);

  if (m_keys.empty()) {
    m_keys.push_back(std::move(key));
    Q_EMIT keysChanged();
    return;
  }

  if (key->time() < m_keys[0]->time()) {
    if (keepRedundant || key->value().jsonValue() != m_keys[0]->value().jsonValue()) {
      m_keys.insert(m_keys.begin(), std::move(key));
      Q_EMIT keysChanged();
      return;
    }
  }

  for (size_t i = 0; i < m_keys.size(); ++i) {
    if (key->time() == m_keys[i]->time()) {
      m_keys[i] = std::move(key);
      Q_EMIT keysChanged();
      return;
    }
    if (key->time() > m_keys[i]->time()) {
      if (i + 1 < m_keys.size()) {
        if (key->time() < m_keys[i + 1]->time()) {
          if (keepRedundant || key->value().jsonValue() != m_keys[i]->value().jsonValue() ||
              key->value().jsonValue() != m_keys[i + 1]->value().jsonValue()) {
            m_keys.insert(m_keys.begin() + i + 1, std::move(key));
            Q_EMIT keysChanged();
            return;
          }
        }
      } else {
        if (keepRedundant || key->value().jsonValue() != m_keys[i]->value().jsonValue()) {
          m_keys.push_back(std::move(key));
          Q_EMIT keysChanged();
          return;
        }
      }
    }
  }
}

void ZParameterAnimation::sortKeys()
{
  std::scoped_lock lock(keysMutex());
  std::ranges::sort(m_keys, {}, &ZParameterKey::time);
}

QString ZParameterAnimation::jsonKey() const
{
  return m_name + QString(" ") + m_type;
}

ZParameterAnimation* ZParameterAnimation::create(const QString& key, const json::value& value, QObject* parent)
{
  auto spaceIdx = key.lastIndexOf(QChar(' '));
  if (spaceIdx == -1) {
    LOG(WARNING) << "Invalid Animation Parameter " << key;
    return nullptr;
  }
  QString name = key.left(spaceIdx);
  QString type = key.mid(spaceIdx + 1);
  QColor color(0, 0, 0, 255);
  if (!ZParameterFactory::instance().isTypeValid(type)) {
    LOG(WARNING) << "Invalid Animation Parameter " << key;
    return nullptr;
  }
  if (!value.is_object()) {
    LOG(WARNING) << "Invalid Animation Parameter " << key << " value";
    return nullptr;
  }
  const auto& obj = value.as_object();
  if (obj.contains("color")) {
    if (obj.at("color").is_string()) {
      toVal(obj.at("color").get_string(), color);
    } else {
      color = json::value_to<QColor>(obj.at("color"));
    }
  }
  if (type == "3DCamera") {
    auto res = new ZCameraParameterAnimation(name, color, parent);
    if (auto it = obj.if_contains("interpolationMethod"); it && it->is_string()) {
      const QString method = json::value_to<QString>(*it);
      if (!res->setInterpolationMethod(method)) {
        LOG(WARNING) << "Unsupported camera interpolation method " << method << "; using "
                     << res->interpolationMethodPara().get();
      }
    }
    if (obj.contains("keys")) {
      const auto& keyArray = obj.at("keys").as_array();
      for (auto&& i : keyArray) {
        auto cpkey = std::make_unique<ZCameraParameterKey>();
        if (cpkey->readValue(i)) {
          res->addKey(std::unique_ptr<ZParameterKey>(std::move(cpkey)));
        }
      }
    }
    return res;
  } else {
    auto res = new ZParameterAnimation(name, type, color, parent);
    if (obj.contains("keys")) {
      const auto& keyArray = obj.at("keys").as_array();
      for (auto&& i : keyArray) {
        auto cpkey = std::make_unique<ZParameterKey>(type);
        if (cpkey->readValue(i)) {
          res->addKey(std::move(cpkey));
        }
      }
    }
    return res;
  }
}

void ZParameterAnimation::write(json::object& json) const
{
  std::scoped_lock lock(keysMutex());
  json::object obj;
  // obj["color"] = json::value_from(toQString(m_color));
  obj["color"] = json::value_from(m_color);
  if (!m_keys.empty()) {
    json::array keysArray;
    for (const auto& key : m_keys) {
      keysArray.push_back(key->jsonValue());
    }
    obj["keys"] = keysArray;
  }
  json[jsonKey().toStdString()] = obj;
}

std::unique_ptr<ZParameterKey> ZParameterAnimation::createKey(double secs) const
{
  CHECK(secs >= 0);
  CHECK(boundParameter());

  return std::make_unique<ZParameterKey>(secs, *boundParameter());
}

void ZParameterAnimation::Frame::Update::apply(double secs) const
{
  std::scoped_lock lock(binding->mutex);
  // Rebinding even to the same parameter invalidates an already posted edit.
  if (revision != binding->revision || !binding->parameter) {
    return;
  }
  CHECK(binding->parameter->thread() == QThread::currentThread());
  binding->track->updateParaToTime(secs, binding->parameter.data());
}

void ZParameterAnimation::Frame::dispatch(const ZParameterAnimation& track)
{
  const auto& binding = track.m_binding;
  std::scoped_lock lock(binding->mutex);
  auto* bound = binding->parameter.data();
  if (!bound) {
    return;
  }
  // The binding fixes the target's thread. For the engine batch, avoid
  // dereferencing a remote target until its owner consumes the queued update.
  if (m_owner && binding->owner == m_owner && m_owner != QThread::currentThread()) {
    m_updates.push_back({binding, binding->revision});
  } else if (bound->thread() == QThread::currentThread()) {
    track.updateParaToTime(m_secs, bound);
  } else {
    const Update update{binding, binding->revision};
    QMetaObject::invokeMethod(
      bound,
      [update, secs = m_secs] {
        update.apply(secs);
      },
      Qt::QueuedConnection);
  }
}

void ZParameterAnimation::Frame::applyQueuedUpdates() const
{
  for (const auto& update : m_updates) {
    update.apply(m_secs);
  }
}

void ZParameterAnimation::setCurrentTime(double secs) const
{
  Frame(secs, nullptr).dispatch(*this);
}

void ZParameterAnimation::updateParaToTime(double secs, ZParameter* para) const
{
  std::scoped_lock lock(keysMutex());
  CHECK(para->type() == m_type);
  CHECK(secs >= 0);

  if (m_keys.empty()) {
    return;
  }
  if (secs <= m_keys[0]->time()) {
    para->setValueSameAs(m_keys[0]->value());
    return;
  }
  for (size_t i = 1; i < m_keys.size(); ++i) {
    if (secs < m_keys[i]->time()) {
      m_keys[i]->interpolate(*m_keys[i - 1], secs, *para);
      return;
    }
  }
  para->setValueSameAs(lastKey().value());
}

void ZParameterAnimation::removeRedundantKeys()
{
  std::scoped_lock lock(keysMutex());
  if (m_keys.size() < 2) {
    return;
  }

  const size_t oldSize = m_keys.size();
  auto it = m_keys.begin();
  auto result = it; // pointer to last non-redundant key
  ++it;
  while (it != m_keys.end()) {
    auto next = it + 1;
    // Keep boundary keys so future edits can insert new keys without relying on
    // implicit "carry forward" behavior. In particular, always keep the last
    // key (even if it is redundant) so the track has explicit endpoints.
    const bool isLast = (next == m_keys.end());
    if (isLast || (*it)->value().jsonValue() != (*result)->value().jsonValue() || // not equal to prev
        (next != m_keys.end() && (*it)->value().jsonValue() != (*next)->value().jsonValue())) { // or not equal to next
      ++result; // make space for new valid it
      if (it != result) {
        *result = std::move(*it); // keep it and advance result
      }
    }
    ++it;
  }
  m_keys.erase(result + 1, m_keys.end());
  if (m_keys.size() != oldSize) {
    Q_EMIT keysChanged();
  }
}

void ZParameterAnimation::replaceKeys(std::vector<std::unique_ptr<ZParameterKey>> keys)
{
  std::scoped_lock lock(keysMutex());
  for (const auto& k : keys) {
    CHECK(k);
    CHECK(k->time() >= 0.0);
    CHECK(k->value().type() == m_type);
  }

  std::ranges::sort(keys, {}, [](const std::unique_ptr<ZParameterKey>& k) {
    return k->time();
  });
  m_keys = std::move(keys);
  Q_EMIT keysChanged();
}

} // namespace nim
