#include "unimon/core/hostfeed.h"

#include "unimon/core/value.h"

namespace um {

namespace {

/* Как часто проверять предел истории: раз в столько записанных отсчётов. */
constexpr int kTrimCheckSamples = 4096;

const QString kOrigin = QStringLiteral("host");

} // namespace

HostFeed::HostFeed(Registry *registry)
    : m_registry(registry)
{
    m_onReset = QObject::connect(registry, &Registry::aboutToReset, registry, [this] {
        m_devices.clear();
        m_generation.clear();
        m_last = 0;
    });
}

HostFeed::~HostFeed()
{
    QObject::disconnect(m_onReset);
}

int HostFeed::defineSignal(const QString &device, const QString &group, const QString &name, const SignalDesc &desc)
{
    const int dev = m_registry->ensureDevice(device, kOrigin);
    m_devices.insert(dev);
    const int grp = m_registry->ensureGroup(dev, group);
    return m_registry->defineSignal(grp, name, desc);
}

quint32 HostFeed::stampDevice(const int device, const TimeUs t)
{
    DeviceInfo &info = m_registry->device(device);

    // Один "пакет" на момент времени: повторный вызов с тем же t часы не трогает.
    if (info.clock.lastPc() != t || info.clock.segments().isEmpty()) {
        m_generation.insert(device, info.clock.feed(t, t).generation);
        info.stats.packets++;
    }

    return m_generation.value(device);
}

void HostFeed::append(const int signal, const TimeUs t, const qint64 value)
{
    SignalInfo &info = m_registry->signal(signal);
    GroupInfo &group = m_registry->group(info.group);

    // Поколение берётся у часов: после разрыва (долгое молчание) отсчёт не склеивается с прежним.
    const quint32 generation = stampDevice(group.device, t);
    info.series.append(t, t, value, generation);
    group.records++;

    if (t > m_last) {
        m_last = t;
    }

    if (++m_sinceTrim >= kTrimCheckSamples) {
        m_sinceTrim = 0;
        m_registry->trimHistory();
    }

    m_registry->touch();
}

void HostFeed::set(const int signal, const TimeUs t, const qint64 value)
{
    append(signal, t, value);
}

void HostFeed::setNumber(const int signal, const TimeUs t, const double value)
{
    append(signal, t, encodeDouble(value));
}

void HostFeed::setText(const int signal, const TimeUs t, const QString &text)
{
    SignalInfo &info = m_registry->signal(signal);

    if (!info.texts) {
        info.texts = std::make_shared<TextTable>();
    }

    append(signal, t, info.texts->intern(text));
}

void HostFeed::advance(const TimeUs t, const bool running)
{
    for (const int dev : qAsConst(m_devices)) {
        stampDevice(dev, t);
    }

    if (t > m_last) {
        m_last = t;
    }

    m_registry->setHostClock(t, running);
}

} // namespace um
