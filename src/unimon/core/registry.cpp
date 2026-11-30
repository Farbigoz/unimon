#include "unimon/core/registry.h"

namespace um {

namespace {

QString withUnit(const QString &text, const SignalInfo &signal)
{
    return signal.unit.isEmpty() ? text : text + QLatin1Char(' ') + signal.unit;
}

/* Целое в двоичном или шестнадцатеричном виде, с ведущими нулями по ширине поля. */
QString formatBits(const SignalInfo &signal, const qint64 value)
{
    const int width = qBound(1, signal.bitWidth, 64);
    const quint64 mask = (width >= 64) ? ~quint64(0) : ((quint64(1) << width) - 1);
    const quint64 bits = static_cast<quint64>(value) & mask;

    if (signal.format == NumberFormat::Hex) {
        return QStringLiteral("0x") +
               QString::number(bits, 16).toUpper().rightJustified((width + 3) / 4, QLatin1Char('0'));
    }

    return QStringLiteral("0b") + QString::number(bits, 2).rightJustified(width, QLatin1Char('0'));
}

} // namespace

Registry::Registry(QObject *parent) : QObject(parent) {}

Registry::~Registry() = default;

int Registry::ensureDevice(const QString &name, const QString &origin)
{
    const auto it = m_deviceByName.constFind(name);

    if (it != m_deviceByName.constEnd()) {
        return it.value();
    }

    auto info = std::make_unique<DeviceInfo>();
    const int id = deviceCount();

    info->id = id;
    info->name = name;
    info->origin = origin;

    m_devices.push_back(std::move(info));
    m_deviceByName.insert(name, id);

    emit deviceAdded(id);

    return id;
}

int Registry::ensureGroup(const int deviceId, const QString &name)
{
    const QString path = device(deviceId).name + QLatin1Char('/') + name;
    const auto it = m_groupByPath.constFind(path);

    if (it != m_groupByPath.constEnd()) {
        return it.value();
    }

    auto info = std::make_unique<GroupInfo>();
    const int id = groupCount();

    info->id = id;
    info->device = deviceId;
    info->name = name;
    info->path = path;

    m_groups.push_back(std::move(info));
    m_groupByPath.insert(path, id);
    device(deviceId).groupIds.append(id);

    emit groupAdded(id);

    return id;
}

int Registry::defineSignal(const int groupId, const QString &name, const ValueKind kind, const int bitWidth,
                           const EnumDictPtr &dict)
{
    SignalDesc desc;

    desc.kind = kind;
    desc.bitWidth = bitWidth;
    desc.dict = dict;

    return defineSignal(groupId, name, desc);
}

int Registry::defineSignal(const int groupId, const QString &name, const SignalDesc &desc)
{
    const auto apply = [&desc](SignalInfo &s) {
        /*
         * Сохранённые значения читаются по виду сигнала (целое, ключ числа, номер
         * строки): при смене вида старая история стала бы мусором.
         */
        if (s.kind != desc.kind && !s.series.isEmpty()) {
            s.series.clear();
            s.texts.reset();
        }

        s.kind = desc.kind;
        s.bitWidth = desc.bitWidth;
        s.dict = desc.dict;
        s.unit = desc.unit;
        s.scale = desc.scale;
        s.offset = desc.offset;
        s.format = desc.format;

        if (s.kind == ValueKind::Text && !s.texts) {
            s.texts = std::make_shared<TextTable>();
        }
    };

    const QString path = group(groupId).path + QLatin1Char('/') + name;
    const auto it = m_signalByPath.constFind(path);

    if (it != m_signalByPath.constEnd()) {
        SignalInfo &s = signal(it.value());

        apply(s);

        emit signalChanged(s.id);

        return s.id;
    }

    auto info = std::make_unique<SignalInfo>();
    const int id = signalCount();

    info->id = id;
    info->group = groupId;
    info->name = name;
    info->path = path;
    apply(*info);

    m_signals.push_back(std::move(info));
    m_signalByPath.insert(path, id);
    group(groupId).signalIds.append(id);

    emit signalAdded(id);

    return id;
}

void Registry::setHistoryBudget(const quint64 samples)
{
    m_historyBudget = qMax<quint64>(1, samples);
}

quint64 Registry::historySize() const
{
    quint64 total = 0;

    for (const auto &s : m_signals) {
        total += static_cast<quint64>(s->series.size());
    }

    return total;
}

quint64 Registry::trimHistory()
{
    quint64 total = historySize();

    if (total <= m_historyBudget) {
        return 0;
    }

    const quint64 target = m_historyBudget - m_historyBudget / 16;
    quint64 dropped = 0;

    while (total > target) {
        SignalSeries *biggest = nullptr;

        for (const auto &s : m_signals) {
            if (!biggest || s->series.size() > biggest->size()) {
                biggest = &s->series;
            }
        }

        if (!biggest || biggest->isEmpty()) {
            break;
        }

        /* Последний отсчёт остаётся всегда: по нему известно текущее значение сигнала. */
        const auto size = static_cast<quint64>(biggest->size());
        const quint64 count = qMin(qMax<quint64>(1, size / 4), size - 1);

        if (count == 0) {
            break;
        }

        biggest->dropOldest(static_cast<size_t>(count));
        total -= count;
        dropped += count;
    }

    m_historyTrimmed += dropped;

    return dropped;
}

void Registry::reset()
{
    emit aboutToReset();

    m_signals.clear();
    m_groups.clear();
    m_devices.clear();
    m_signalByPath.clear();
    m_groupByPath.clear();
    m_deviceByName.clear();

    m_clockRunning = false;
    m_hostClock = false;
    m_clockOrigin = 0;
    m_clockNow = 0;
    m_originWallMs = 0;
    m_historyTrimmed = 0;
    m_revision++;

    emit resetDone();
}

void Registry::State::shift(const TimeUs delta)
{
    for (Device &d : deviceList) {
        d.clock.shift(delta);
    }

    for (Signal &s : signalList) {
        s.tail.shift(delta);
    }
}

Registry::State Registry::saveState() const
{
    State state;

    state.deviceList.reserve(deviceCount());
    state.groupList.reserve(groupCount());
    state.signalList.reserve(signalCount());

    for (const auto &d : m_devices) {
        State::Device out;

        out.name = d->name;
        out.origin = d->origin;
        out.clock = d->clock.saveState();
        out.stats = d->stats;
        state.deviceList.append(out);
    }

    for (const auto &g : m_groups) {
        State::Group out;

        out.device = g->device;
        out.name = g->name;
        out.records = g->records;
        state.groupList.append(out);
    }

    for (const auto &s : m_signals) {
        State::Signal out;

        out.group = s->group;
        out.name = s->name;
        out.desc.kind = s->kind;
        out.desc.bitWidth = s->bitWidth;
        out.desc.dict = s->dict;
        out.desc.unit = s->unit;
        out.desc.scale = s->scale;
        out.desc.offset = s->offset;
        out.desc.format = s->format;
        out.texts = s->texts;
        out.textCount = s->texts ? s->texts->size() : 0;
        out.tail = s->series.tail();
        state.signalList.append(out);
    }

    state.historyTrimmed = m_historyTrimmed;

    return state;
}

void Registry::restoreState(const State &state)
{
    emit aboutToReset();

    m_signals.clear();
    m_groups.clear();
    m_devices.clear();
    m_signalByPath.clear();
    m_groupByPath.clear();
    m_deviceByName.clear();

    for (const State::Device &d : state.deviceList) {
        auto info = std::make_unique<DeviceInfo>();

        info->id = deviceCount();
        info->name = d.name;
        info->origin = d.origin;
        info->clock.restoreState(d.clock);
        info->stats = d.stats;
        m_deviceByName.insert(info->name, info->id);
        m_devices.push_back(std::move(info));
    }

    for (const State::Group &g : state.groupList) {
        auto info = std::make_unique<GroupInfo>();

        info->id = groupCount();
        info->device = g.device;
        info->name = g.name;
        info->path = device(g.device).name + QLatin1Char('/') + g.name;
        info->records = g.records;
        device(g.device).groupIds.append(info->id);
        m_groupByPath.insert(info->path, info->id);
        m_groups.push_back(std::move(info));
    }

    for (const State::Signal &s : state.signalList) {
        auto info = std::make_unique<SignalInfo>();

        info->id = signalCount();
        info->group = s.group;
        info->name = s.name;
        info->path = group(s.group).path + QLatin1Char('/') + s.name;
        info->kind = s.desc.kind;
        info->bitWidth = s.desc.bitWidth;
        info->dict = s.desc.dict;
        info->unit = s.desc.unit;
        info->scale = s.desc.scale;
        info->offset = s.desc.offset;
        info->format = s.desc.format;

        /* Своя таблица с теми же строками под теми же номерами: таблица только растёт. */
        if (s.texts || s.desc.kind == ValueKind::Text) {
            info->texts = std::make_shared<TextTable>();

            for (int i = 0; s.texts && i < s.textCount && i < s.texts->size(); i++) {
                info->texts->intern(s.texts->at(i));
            }
        }

        info->series.restoreTail(s.tail);
        group(s.group).signalIds.append(info->id);
        m_signalByPath.insert(info->path, info->id);
        m_signals.push_back(std::move(info));
    }

    m_clockRunning = false;
    m_hostClock = false;
    m_clockOrigin = 0;
    m_clockNow = 0;
    m_originWallMs = 0;
    m_historyTrimmed = state.historyTrimmed;
    m_revision++;

    emit resetDone();
}

void Registry::setOriginWallMs(const qint64 ms)
{
    m_originWallMs = ms;
    m_revision++;
}

void Registry::startClock(const TimeUs originMono)
{
    m_clockRunning = true;
    m_hostClock = false;
    m_clockOrigin = originMono;
    m_revision++;
}

void Registry::setHostClock(const TimeUs now, const bool running)
{
    if (m_hostClock && now == m_clockNow && running == m_clockRunning) {
        return;
    }

    m_hostClock = true;
    m_clockRunning = running;
    m_clockNow = now;
    m_revision++;
}

void Registry::stopClock(const TimeUs now)
{
    m_clockRunning = false;
    m_clockNow = now;
    m_revision++;
}

double Registry::toNumber(const SignalInfo &signal, const qint64 value)
{
    double number = 0.0;

    switch (signal.kind) {
    case ValueKind::Enum:
    case ValueKind::Text:
        return static_cast<double>(value);
    case ValueKind::Float:
        number = decodeDouble(value);
        break;
    case ValueKind::Unsigned:
        number = static_cast<double>(static_cast<quint64>(value));
        break;
    case ValueKind::Bool:
    case ValueKind::Signed:
        number = static_cast<double>(value);
        break;
    }

    return signal.scaled() ? number * signal.scale + signal.offset : number;
}

int Registry::significantDigits(const SignalInfo &signal)
{
    /*
     * Значащих цифр - сколько несёт сам сигнал: float - 7, double - 15, целое с
     * масштабом - по разрядности кода (с запасом в две цифры).
     */
    if (signal.kind == ValueKind::Float) {
        return (signal.bitWidth == 32) ? 7 : 15;
    }

    if (signal.bitWidth > 0) {
        return qBound(6, (signal.bitWidth * 30103 + 99999) / 100000 + 2, 15);
    }

    return 7;
}

QString Registry::formatNumber(const SignalInfo &signal, const double number)
{
    return withUnit(QString::number(number, 'g', significantDigits(signal)), signal);
}

QString Registry::formatValue(const SignalInfo &signal, const qint64 value)
{
    switch (signal.kind) {
    case ValueKind::Enum: {
        const QString name = signal.dict ? signal.dict->nameOf(value) : QString();

        return name.isEmpty() ? QStringLiteral("?%1").arg(value) : QStringLiteral("%1 (%2)").arg(name).arg(value);
    }
    case ValueKind::Text:
        return signal.texts ? signal.texts->at(value) : QString();
    case ValueKind::Float:
        return formatNumber(signal, toNumber(signal, value));
    case ValueKind::Bool:
        return QString::number(value);
    case ValueKind::Unsigned:
    case ValueKind::Signed:
        break;
    }

    /* Масштаб превращает код в физическую величину: вид кода тут уже ни при чём. */
    if (signal.scaled()) {
        return formatNumber(signal, toNumber(signal, value));
    }

    if (signal.format != NumberFormat::Dec) {
        return withUnit(formatBits(signal, value), signal);
    }

    if (signal.kind == ValueKind::Unsigned) {
        return withUnit(QString::number(static_cast<quint64>(value)), signal);
    }

    return withUnit(QString::number(value), signal);
}

} // namespace um
