#pragma once

#include "zrandom.h"
#include "zparameterkey.h"
#include "zparameter.h"
#include <QObject>
#include <QColor>
#include <QPointer>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace nim {

class ZParameterAnimation : public QObject
{
  Q_OBJECT

  struct Binding;

public:
  ZParameterAnimation(QString name,
                      QString type,
                      const QColor& color = QColor(ZRandom::instance().randInt(255),
                                                   ZRandom::instance().randInt(255),
                                                   ZRandom::instance().randInt(255)),
                      QObject* parent = nullptr);

  ~ZParameterAnimation() override;

  // not valid means parameter type is wrong or no key
  [[nodiscard]] bool isValid() const
  {
    std::scoped_lock lock(keysMutex());
    return boundParameter() && !m_keys.empty();
  }

  void bindParameter(ZParameter& para);

  void releaseParameter();

  [[nodiscard]] ZParameter* boundParameter() const
  {
    return m_binding->parameter.data();
  }

  [[nodiscard]] QString name() const
  {
    return m_name;
  }

  void setName(const QString& n)
  {
    m_name = n;
  }

  [[nodiscard]] QString type() const
  {
    return m_type;
  }

  [[nodiscard]] QColor color() const
  {
    return m_color;
  }

  void setColor(const QColor& c)
  {
    if (m_color != c) {
      m_color = c;
      Q_EMIT colorChanged(this);
    }
  }

  void deleteKey(ZParameterKey* key);

  void addKey(std::unique_ptr<ZParameterKey> key, bool keepRedundant = true);

  [[nodiscard]] const std::vector<std::unique_ptr<ZParameterKey>>& keys() const
  {
    return m_keys;
  }

  [[nodiscard]] int numKeys() const
  {
    return m_keys.size();
  }

  void sortKeys();

  void emitKeyChangedSignal(ZParameterKey* key)
  {
    Q_EMIT keyChanged(key);
  }

  void emitKeysChangedSignal()
  {
    Q_EMIT keysChanged();
  }

  [[nodiscard]] QString jsonKey() const;

  // might return nullptr
  static ZParameterAnimation* create(const QString& key, const json::value& value, QObject* parent = nullptr);

  virtual void write(json::object& json) const;

  // create a new key based on current view
  [[nodiscard]] virtual std::unique_ptr<ZParameterKey> createKey(double secs) const;

  void setCurrentTime(double secs) const;

  // Collect only the tracks bound to one remote thread. Local parameters
  // update synchronously and all others retain per-parameter dispatch.
  class Frame
  {
  public:
    Frame(double secs, /*nullable*/ QThread* owner)
      : m_secs(secs)
      , m_owner(owner)
    {}

    void dispatch(const ZParameterAnimation& track);

    [[nodiscard]] bool hasQueuedUpdates() const
    {
      return !m_updates.empty();
    }

    void applyQueuedUpdates() const;

  private:
    struct Update
    {
      std::shared_ptr<Binding> binding;
      uint64_t revision;

      void apply(double secs) const;
    };

    double m_secs;
    QThread* m_owner;
    std::vector<Update> m_updates;
  };

  void removeRedundantKeys();

  // Replace the entire key list and emit a single keysChanged().
  // Keys are sorted by time; redundant keys are preserved.
  void replaceKeys(std::vector<std::unique_ptr<ZParameterKey>> keys);

  void clearKeys()
  {
    replaceKeys({});
  }

Q_SIGNALS:
  void colorChanged(ZParameterAnimation* pa);

  void keysChanged();

  void keyChanged(ZParameterKey* key);

  void keyAboutToDelete(ZParameterKey* key);

protected:
  virtual void updateParaToTime(double secs, ZParameter* para) const;

  [[nodiscard]] const ZParameterKey& lastKey() const
  {
    return *m_keys.back();
  }

  [[nodiscard]] std::recursive_mutex& keysMutex() const
  {
    return m_binding->mutex;
  }

  QString m_name;
  QString m_type;
  QColor m_color;
  std::vector<std::unique_ptr<ZParameterKey>> m_keys;

private:
  // A queued edit can outlive the track and its target. Serialize unbinding
  // with evaluation, key edits and spline rebuilds. Direct keysChanged slots
  // can rebuild a spline while the key editor already holds this mutex.
  struct Binding
  {
    std::recursive_mutex mutex;
    QPointer<ZParameter> parameter;
    QThread* owner = nullptr;
    const ZParameterAnimation* track = nullptr;
    uint64_t revision = 0;
  };

  const std::shared_ptr<Binding> m_binding = std::make_shared<Binding>();
};

} // namespace nim
