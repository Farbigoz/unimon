#include "unimon/engine/player.h"

#include "unimon/io/recorder.h"

#include <QFileInfo>

#include <algorithm>

namespace um {

namespace {

/* По участкам: участок вокруг позиции - столько до неё и после. */
constexpr TimeUs kBehindUs = 30000000;
constexpr TimeUs kAheadUs = 30000000;

/* При воспроизведении участок продолжается, если позиция ушла за него не дальше этого; иначе - новый участок. */
constexpr TimeUs kExtendLimitUs = 300000000;

/* history и поиск смен по участкам: разбор кусками по 10 мин. */
constexpr TimeUs kChunkUs = 600000000;

/* Запас участка для экспорта: ось экспорта может быть временем устройств, а участок - по времени ПК. */
constexpr TimeUs kExportMarginUs = 60000000;

void appendNote(QString &note, const QString &text)
{
    if (!text.isEmpty()) {
        note += (note.isEmpty() ? QString() : QStringLiteral("; ")) + text;
    }
}

/* Первая смена сигнала строго после after и раньше limit в реестре; -1, если нет. */
TimeUs nextIn(const Registry &registry, const QString &path, const TimeUs after, const TimeUs limit)
{
    const int id = registry.findSignal(path);

    if (id < 0) {
        return -1;
    }

    const SignalSeries &series = registry.signal(id).series;
    int lo = 0;
    int hi = series.size(); // первый отсчёт позже after ищется в [lo, hi)

    while (lo < hi) {
        const int mid = lo + (hi - lo) / 2;

        if (series.pcAt(mid) <= after) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }

    return (lo < series.size() && series.pcAt(lo) < limit) ? series.pcAt(lo) : -1;
}

} // namespace

Player::Player(QObject *parent) : StateView(parent), m_ingest(&m_registry)
{
    m_timer.setInterval(50);
    connect(&m_timer, &QTimer::timeout, this, &Player::onTick);
}

Player::~Player() = default;

bool Player::open(const QString &path, QString *error)
{
    return open(QStringList{path}, error);
}

bool Player::open(const QStringList &paths, QString *error)
{
    QVector<CapturePart> parts;

    if (!planCaptureFiles(paths, &parts, error)) {
        return false;
    }

    qint64 bytes = 0;

    for (const CapturePart &part : qAsConst(parts)) {
        bytes += QFileInfo(part.path).size();
    }

    if (m_mode == ArchiveMode::ByParts || (m_mode == ArchiveMode::Auto && bytes > kWholeLimitBytes)) {
        auto reader = std::make_shared<ArchiveReader>();

        if (!reader->open(paths, m_archiveOptions, IndexProgress(), error)) {
            return false;
        }

        const bool indexed = std::any_of(reader->parts().begin(), reader->parts().end(),
                                         [](const ArchivePart &part) { return part.indexed; });

        /* Ни одного индекса (например, папка только для чтения): по участкам каждый переход разбирал бы архив с начала. */
        if (indexed || m_mode == ArchiveMode::ByParts) {
            openByParts(reader);
            return true;
        }
    }

    pause();

    CaptureFileInfo info;

    if (!loadCaptureParts(parts, &m_registry, &m_ingest, &info, error)) {
        return false;
    }

    QString note;

    if (info.parts.size() > 1) {
        note = damagedPartsNote(info.parts);
    } else if (info.damaged) {
        note = QStringLiteral("файл оборван или испорчен, прочитано %1 датаграмм").arg(info.datagrams);
    }

    m_reader.reset();
    m_window.reset();
    m_duration = info.durationUs;
    finishOpen(info.parts, info.startWallMs, note);

    return true;
}

void Player::openByParts(const std::shared_ptr<ArchiveReader> &reader)
{
    pause();

    m_registry.reset();
    m_ingest.reset(false);
    m_reader = reader;
    m_window.reset();
    m_duration = reader->durationUs();

    QVector<CapturePart> parts;

    for (const ArchivePart &part : reader->parts()) {
        parts.append(part.capture);
    }

    finishOpen(parts, reader->startWallMs(), reader->note());
}

void Player::finishOpen(const QVector<CapturePart> &parts, const qint64 originWallMs, const QString &note)
{
    const bool several = parts.size() > 1;

    m_files.clear();

    for (const CapturePart &part : parts) {
        m_files.append(part.path);
    }

    m_position = 0;
    m_fileNote = note;
    m_marks.clear();

    const QString marksPath = MarkStore::markFileFor(m_files.first());

    if (several) {
        /* Метки всех файлов на общей оси; Player их только читает. */
        QVector<PartMarks::Part> marksParts;
        PartMarks partMarks;

        for (const CapturePart &part : parts) {
            marksParts.append({part.path, part.offsetUs});
        }

        appendNote(m_fileNote, partMarks.load(marksParts, &m_marks));
    } else if (QFileInfo::exists(marksPath)) {
        QString marksError;

        if (!m_marks.load(marksPath, &marksError)) {
            appendNote(m_fileNote, QStringLiteral("метки не прочитаны: %1").arg(marksError));
        }
    }

    clearState(originWallMs);

    m_shown.clear();
    m_shownByPath.clear();
    m_devices.clear();
    m_deviceIds.clear();
    m_links.clear();
    m_boundGeneration = 0;
    m_boundSignals = -1;
    m_boundDevices = -1;
    m_generation++;

    if (m_reader) {
        for (int id = 0; id < m_reader->deviceCount(); id++) {
            m_devices.append({m_reader->device(id).name, m_reader->device(id).origin, id});
        }

        for (int id = 0; id < m_reader->signalCount(); id++) {
            Shown shown;

            shown.path = m_reader->signal(id).path;
            m_shownByPath.insert(shown.path, static_cast<int>(m_shown.size()));
            m_shown.push_back(shown);
        }

        ensureWindow(0, false);
    }

    /* Устройства и сигналы файла (по участкам - ещё и те, что есть только в участке). */
    bindCurrent(nullptr);

    const Registry &registry = current();
    Delta delta;

    m_links.fill(LinkState::Unknown, m_devices.size());

    for (int i = 0; i < m_devices.size(); i++) {
        delta.devices.append(deviceAt(i, 0));
        m_links[i] = delta.devices.last().link;
    }

    for (Shown &shown : m_shown) {
        const int index = (shown.id >= 0) ? indexAt(registry.signal(shown.id).series, 0) : -1;

        delta.added.append(shown.path);
        shown.valid = index >= 0;

        if (index >= 0) {
            shown.pc = registry.signal(shown.id).series.pcAt(index);
            shown.value = registry.signal(shown.id).series.valueAt(index);
            delta.values.append(makeValue(registry.signal(shown.id), index, originWallMs));
        }
    }

    apply(delta);

    emit positionChanged(m_position);
}

void Player::close()
{
    pause();

    m_registry.reset();
    m_ingest.reset(false);
    m_reader.reset();
    m_window.reset();
    m_marks.clear();
    m_files.clear();
    m_fileNote.clear();
    m_duration = 0;
    m_position = 0;
    m_shown.clear();
    m_shownByPath.clear();
    m_devices.clear();
    m_deviceIds.clear();
    m_links.clear();
    m_generation++;

    clearState(0);
}

const Registry &Player::current() const
{
    return (m_reader && m_window) ? m_window->registry() : m_registry;
}

void Player::bindCurrent(Delta *delta)
{
    const Registry &registry = current();

    if (m_boundGeneration == m_generation && m_boundSignals == registry.signalCount()
        && m_boundDevices == registry.deviceCount()) {
        return;
    }

    m_boundGeneration = m_generation;
    m_boundSignals = registry.signalCount();
    m_boundDevices = registry.deviceCount();

    for (Shown &shown : m_shown) {
        shown.id = registry.findSignal(shown.path);
    }

    /* Сигналы, которых нет в индексах (части без индекса), появляются с участком. */
    for (int id = 0; id < registry.signalCount(); id++) {
        const QString &path = registry.signal(id).path;

        if (!m_shownByPath.contains(path)) {
            Shown shown;

            shown.path = path;
            shown.id = id;
            m_shownByPath.insert(path, static_cast<int>(m_shown.size()));
            m_shown.push_back(shown);

            if (delta) {
                delta->added.append(path);
            }
        }
    }

    QHash<QString, int> byName;

    for (int id = 0; id < registry.deviceCount(); id++) {
        byName.insert(registry.device(id).name, id);
    }

    m_deviceIds.resize(m_devices.size());

    for (int i = 0; i < m_devices.size(); i++) {
        m_deviceIds[i] = byName.value(m_devices[i].name, -1);
        byName.remove(m_devices[i].name);
    }

    for (int id = 0; id < registry.deviceCount(); id++) {
        if (byName.contains(registry.device(id).name)) {
            m_devices.append({registry.device(id).name, registry.device(id).origin, -1});
            m_deviceIds.append(id);
            m_links.append(LinkState::Unknown);
        }
    }
}

void Player::ensureWindow(const TimeUs to, const bool played)
{
    if (!m_reader || (m_window && to >= m_window->fromUs() && to < m_window->toUs())) {
        return;
    }

    QString error;

    if (m_window && played && to >= m_window->toUs() && to - m_window->toUs() <= kExtendLimitUs
        && m_reader->extendWindow(m_window.get(), to + kAheadUs, to - kBehindUs, &error)) {
        return;
    }

    m_window = m_reader->loadWindow(to - kBehindUs, to + kAheadUs, &error);
    m_generation++;

    if (!m_window && !m_fileNote.contains(error)) {
        appendNote(m_fileNote, QStringLiteral("участок не загрузился: %1").arg(error));
    }
}

void Player::seek(const TimeUs positionUs)
{
    if (!isOpen()) {
        return;
    }

    moveTo(qBound<TimeUs>(0, positionUs, m_duration), false);

    if (isPlaying()) {
        m_playFrom = m_position;
        m_clock.restart();
    }
}

void Player::play()
{
    if (!isOpen() || isPlaying()) {
        return;
    }

    if (m_position >= m_duration) {
        moveTo(0, false);
    }

    m_playFrom = m_position;
    m_clock.start();
    m_timer.start();

    emit playingChanged(true);
}

void Player::pause()
{
    if (!isPlaying()) {
        return;
    }

    m_timer.stop();

    emit playingChanged(false);
}

void Player::setSpeed(const double speed)
{
    if (!(speed > 0.0)) {
        return;
    }

    if (isPlaying()) {
        onTick();
        m_playFrom = m_position;
        m_clock.restart();
    }

    m_speed = speed;
}

void Player::setUpdateRateHz(const int hz)
{
    m_timer.setInterval(1000 / qBound(1, hz, 100));
}

void Player::setLinkTimeoutMs(const int ms)
{
    m_timeout = static_cast<TimeUs>(qMax(1, ms)) * 1000;
    moveTo(m_position, false);
}

void Player::setDeviceLinkTimeoutMs(const QString &device, const int ms)
{
    if (ms > 0) {
        m_deviceTimeout.insert(device, static_cast<TimeUs>(ms) * 1000);
    } else {
        m_deviceTimeout.remove(device);
    }

    moveTo(m_position, false);
}

void Player::onTick()
{
    const TimeUs elapsed = static_cast<TimeUs>(m_clock.nsecsElapsed() / 1000);
    const TimeUs target = m_playFrom + static_cast<TimeUs>(static_cast<double>(elapsed) * m_speed);

    if (target >= m_duration) {
        moveTo(m_duration, true);
        pause();

        emit finished();

        return;
    }

    moveTo(target, true);
}

void Player::moveTo(const TimeUs to, const bool played)
{
    if (!isOpen()) {
        return;
    }

    const TimeUs from = m_position;
    Delta delta;

    m_position = to;
    ensureWindow(to, played);

    const int knownDevices = m_devices.size();

    bindCurrent(&delta);

    bool linksChanged = false;
    QVector<DeviceState> devices;

    for (int i = 0; i < m_devices.size(); i++) {
        const DeviceState state = deviceAt(i, to);

        if (state.link != m_links[i]) {
            m_links[i] = state.link;
            linksChanged = true;
        }

        devices.append(state);

        if (!played || to <= from) {
            continue;
        }

        const QVector<ClockSegment> &segments = segmentsOf(i);

        for (int k = 1; k < segments.size(); k++) {
            const ClockSegment &s = segments[k];

            if (s.epoch != segments[k - 1].epoch && s.startPc > from && s.startPc <= to) {
                delta.restarts.append({state.name, s.startPc});
            }
        }
    }

    if (linksChanged || !delta.restarts.isEmpty() || m_devices.size() != knownDevices) {
        delta.devices = devices;
    }

    const Registry &registry = current();

    for (Shown &shown : m_shown) {
        const int index = (shown.id >= 0) ? indexAt(registry.signal(shown.id).series, to) : -1;
        const bool valid = index >= 0;
        const TimeUs pc = valid ? registry.signal(shown.id).series.pcAt(index) : 0;
        const qint64 value = valid ? registry.signal(shown.id).series.valueAt(index) : 0;

        if (valid == shown.valid && (!valid || (pc == shown.pc && value == shown.value))) {
            continue;
        }

        shown.valid = valid;
        shown.pc = pc;
        shown.value = value;

        if (shown.id >= 0) {
            delta.values.append(makeValue(registry.signal(shown.id), index, originWallMs()));
        } else {
            Value v;

            v.path = shown.path;
            delta.values.append(v);
        }
    }

    apply(delta);

    if (from != to) {
        emit positionChanged(to);
    }
}

int Player::indexAt(const SignalSeries &series, const TimeUs t)
{
    int lo = 0;
    int hi = series.size(); // первый отсчёт позже t ищется в [lo, hi)

    while (lo < hi) {
        const int mid = lo + (hi - lo) / 2;

        if (series.pcAt(mid) <= t) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }

    return lo - 1;
}

const QVector<ClockSegment> &Player::segmentsOf(const int device) const
{
    static const QVector<ClockSegment> none;
    const Device &d = m_devices[device];

    if (m_reader && d.archiveId >= 0) {
        return m_reader->device(d.archiveId).segments;
    }

    const int id = m_deviceIds.value(device, -1);

    return (id >= 0) ? current().device(id).clock.segments() : none;
}

DeviceState Player::deviceAt(const int device, const TimeUs t) const
{
    const Device &d = m_devices[device];
    const QVector<ClockSegment> &segments = segmentsOf(device);
    const int id = m_deviceIds.value(device, -1);
    DeviceState state;

    state.name = d.name;
    state.origin = d.origin;

    /* За весь файл: счёт на позицию не хранится. */
    if (m_reader && d.archiveId >= 0) {
        state.packets = m_reader->device(d.archiveId).packets;
        state.lostPackets = m_reader->device(d.archiveId).lostPackets;
    } else if (id >= 0) {
        state.packets = current().device(id).stats.packets;
        state.lostPackets = current().device(id).stats.lostPackets;
    }

    int found = -1;

    for (int i = segments.size() - 1; i >= 0; i--) {
        if (segments[i].startPc <= t) {
            found = i;
            break;
        }
    }

    if (found < 0) {
        return state; // до первого приёма: связь неизвестна
    }

    const ClockSegment &s = segments[found];

    state.restarts = s.epoch;
    state.lastSeenUs = qMin(t, s.endPc);
    state.link = (t <= s.endPc + timeoutFor(d.name)) ? LinkState::Live : LinkState::Silent;

    return state;
}

QVector<Player::DeviceTimeline> Player::timeline() const
{
    QVector<DeviceTimeline> out;

    for (int i = 0; i < m_devices.size(); i++) {
        const QVector<ClockSegment> &segments = segmentsOf(i);
        DeviceTimeline line;

        line.device = m_devices[i].name;

        for (int k = 0; k < segments.size(); k++) {
            line.reception.append({segments[k].startPc, segments[k].endPc});

            if (k > 0 && segments[k].epoch != segments[k - 1].epoch) {
                line.restarts.append(segments[k].startPc);
            }
        }

        out.append(line);
    }

    return out;
}

TimeUs Player::nextChange(const QString &path, const TimeUs afterUs) const
{
    if (!m_reader) {
        return nextIn(m_registry, path, afterUs, std::numeric_limits<TimeUs>::max());
    }

    const int g = m_reader->findSignal(path);

    if (g < 0) {
        return -1;
    }

    /* Сначала текущий участок; дальше - по сводке: участки только там, где есть смены (или сводки нет). */
    TimeUs t = afterUs;

    if (m_window && afterUs >= m_window->fromUs() && afterUs < m_window->toUs()) {
        const TimeUs found = nextIn(m_window->registry(), path, afterUs, m_window->toUs());

        if (found >= 0) {
            return found;
        }

        t = m_window->toUs();
    }

    const TimeUs bucket = m_reader->bucketUs();

    for (const SignalSummary &s : m_reader->signalSummary(g, t - bucket, m_duration + 1, m_reader->overviewBucketUs())) {
        if (s.endUs + bucket <= t || (s.changes == 0 && s.covered)) {
            continue;
        }

        const std::unique_ptr<ArchiveWindow> w = m_reader->loadWindow(qMax(t, s.startUs - bucket), s.endUs + bucket);

        if (!w) {
            continue;
        }

        const TimeUs found = nextIn(w->registry(), path, afterUs, w->toUs());

        if (found >= 0) {
            return found;
        }

        t = w->toUs();
    }

    return -1;
}

TimeUs Player::previousChange(const QString &path, const TimeUs beforeUs) const
{
    const Registry *registry = &m_registry;
    std::unique_ptr<ArchiveWindow> w;

    /* По участкам: последний отсчёт раньше начала участка в нём есть - это и есть прежняя смена. */
    if (m_reader) {
        if (m_window && beforeUs - 1 >= m_window->fromUs() && beforeUs - 1 < m_window->toUs()) {
            registry = &m_window->registry();
        } else if ((w = m_reader->loadWindow(beforeUs - 1, beforeUs))) {
            registry = &w->registry();
        } else {
            return -1;
        }
    }

    const int id = registry->findSignal(path);

    if (id < 0) {
        return -1;
    }

    const SignalSeries &series = registry->signal(id).series;
    const int previous = indexAt(series, beforeUs - 1);

    return (previous >= 0) ? series.pcAt(previous) : -1;
}

QVector<Value> Player::history(const QString &path, const TimeUs fromUs, const TimeUs toUs, const int maxCount) const
{
    QVector<Value> out;

    if (maxCount <= 0) {
        return out;
    }

    if (!m_reader) {
        const int id = m_registry.findSignal(path);

        if (id < 0) {
            return out;
        }

        const SignalInfo &signal = m_registry.signal(id);
        int i = qMax(0, indexAt(signal.series, fromUs));

        for (; i < signal.series.size() && out.size() < maxCount; i++) {
            if (signal.series.pcAt(i) > toUs) {
                break;
            }

            out.append(makeValue(signal, i, originWallMs()));
        }

        return out;
    }

    if (m_reader->findSignal(path) < 0 || toUs < fromUs) {
        return out;
    }

    /* По участкам: кусками, участок продолжается и не копит прежнюю историю. */
    const TimeUs last = qMin(toUs, m_duration) + 1;
    std::unique_ptr<ArchiveWindow> w = m_reader->loadWindow(fromUs, qMin(last, fromUs + kChunkUs));
    bool first = true;
    TimeUs collected = fromUs;

    while (w) {
        const Registry &registry = w->registry();
        const int id = registry.findSignal(path);

        if (id >= 0) {
            const SignalInfo &signal = registry.signal(id);
            int i = first ? qMax(0, indexAt(signal.series, fromUs)) : indexAt(signal.series, collected - 1) + 1;

            for (; i < signal.series.size() && out.size() < maxCount; i++) {
                const TimeUs pc = signal.series.pcAt(i);

                if (pc > toUs || pc >= w->toUs()) {
                    break;
                }

                out.append(makeValue(signal, i, originWallMs()));
            }
        }

        first = false;
        collected = w->toUs();

        if (out.size() >= maxCount || collected >= last || w->atEnd()) {
            break;
        }

        if (!m_reader->extendWindow(w.get(), qMin(last, collected + kChunkUs), collected)) {
            break;
        }
    }

    return out;
}

bool Player::exportCsv(const QString &path, const CsvExportOptions &options, QString *error,
                       const CsvProgress &progress) const
{
    if (!isOpen()) {
        if (error) {
            *error = QStringLiteral("файл архива не открыт");
        }

        return false;
    }

    std::unique_ptr<ArchiveWindow> w;

    if (m_reader) {
        const TimeUs from = options.hasFrom() ? options.from - kExportMarginUs : -kExportMarginUs;
        const TimeUs to = options.hasTo() ? qMin(options.to, m_duration) + kExportMarginUs : m_duration + kExportMarginUs;
        QString text;

        w = m_reader->loadWindow(from, qMax(from, to), &text);

        if (!w) {
            if (error) {
                *error = text;
            }

            return false;
        }
    }

    const CsvExportResult result = exportCsvFile(w ? w->registry() : m_registry, options, path, progress);

    if (!result.ok && error) {
        *error = result.cancelled ? QStringLiteral("экспорт отменён") : result.error;
    }

    return result.ok;
}

} // namespace um
