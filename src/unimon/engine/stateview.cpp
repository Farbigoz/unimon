#include "unimon/engine/stateview.h"

#include <limits>

namespace um {

void registerStateTypes()
{
    qRegisterMetaType<um::LinkState>("um::LinkState");
    qRegisterMetaType<um::Value>("um::Value");
    qRegisterMetaType<QVector<um::Value>>("QVector<um::Value>");
    qRegisterMetaType<um::TimeUs>("um::TimeUs");
}

StateView::StateView(QObject *parent) : QObject(parent)
{
    registerStateTypes();
}

QStringList StateView::signalPaths() const
{
    QStringList out;

    out.reserve(static_cast<int>(m_values.size()));

    for (const auto &item : m_values) {
        out.append(item.first);
    }

    return out;
}

bool StateView::hasSignal(const QString &path) const
{
    return m_values.find(path) != m_values.end();
}

Value StateView::value(const QString &path) const
{
    const auto it = m_values.find(path);

    if (it != m_values.end()) {
        return it->second;
    }

    Value none;

    none.path = path;

    return none;
}

QStringList StateView::devices() const
{
    QStringList out;

    for (const auto &item : m_devices) {
        out.append(item.first);
    }

    return out;
}

bool StateView::hasDevice(const QString &name) const
{
    return m_devices.find(name) != m_devices.end();
}

DeviceState StateView::device(const QString &name) const
{
    const auto it = m_devices.find(name);

    if (it != m_devices.end()) {
        return it->second;
    }

    DeviceState none;

    none.name = name;

    return none;
}

void StateView::apply(const Delta &delta)
{
    QStringList newDevices;
    QVector<QPair<QString, LinkState>> links;

    for (const DeviceState &d : delta.devices) {
        const auto it = m_devices.find(d.name);

        if (it == m_devices.end()) {
            newDevices.append(d.name);

            if (d.link != LinkState::Unknown) {
                links.append({d.name, d.link});
            }

            m_devices.emplace(d.name, d);
        } else {
            if (it->second.link != d.link) {
                links.append({d.name, d.link});
            }

            it->second = d;
        }
    }

    QStringList added;

    for (const QString &path : delta.added) {
        if (m_values.find(path) == m_values.end()) {
            Value v;

            v.path = path;
            m_values.emplace(path, v);
            added.append(path);
        }
    }

    QVector<Value> values;

    for (const Value &v : delta.values) {
        const auto it = m_values.find(v.path);

        if (it != m_values.end()) {
            it->second = v;
            values.append(v);
        }
    }

    QStringList removed;

    for (const QString &path : delta.removed) {
        if (m_values.erase(path) > 0) {
            removed.append(path);
        }
    }

    for (const QString &name : qAsConst(newDevices)) {
        emit deviceAdded(name);
    }

    for (const QString &path : qAsConst(added)) {
        emit signalAdded(path);
    }

    if (!values.isEmpty()) {
        emit valuesChanged(values);
    }

    for (const QString &path : qAsConst(removed)) {
        emit signalRemoved(path);
    }

    for (const auto &link : qAsConst(links)) {
        emit deviceLinkChanged(link.first, link.second);
    }

    for (const auto &restart : delta.restarts) {
        emit deviceRestarted(restart.first, restart.second);
    }
}

void StateView::clearState(const qint64 originWallMs)
{
    m_values.clear();
    m_devices.clear();
    m_originWallMs = originWallMs;

    emit cleared();
}

Value StateView::makeValue(const SignalInfo &signal, const int index, const qint64 originWallMs)
{
    Value v;

    v.path = signal.path;
    v.kind = signal.kind;
    v.unit = signal.unit;

    if (index < 0 || index >= signal.series.size()) {
        return v;
    }

    const qint64 stored = signal.series.valueAt(index);

    v.valid = true;
    v.timeUs = signal.series.pcAt(index);
    v.wallMs = originWallMs + v.timeUs / 1000;
    v.text = Registry::formatValue(signal, stored);

    switch (signal.kind) {
    case ValueKind::Bool:
    case ValueKind::Unsigned:
    case ValueKind::Signed:
    case ValueKind::Enum:
        v.raw = stored;
        v.number = Registry::toNumber(signal, stored);

        /* Словарь бывает и у знакового или беззнакового поля, не только у перечисления. */
        if (signal.dict) {
            v.enumName = signal.dict->nameOf(stored);
        }

        break;
    case ValueKind::Float:
        v.number = Registry::toNumber(signal, stored);
        break;
    case ValueKind::Text:
        v.number = std::numeric_limits<double>::quiet_NaN();
        break;
    }

    return v;
}

} // namespace um
