#include "unimon/engine/player.h"

#include "unimon/io/recorder.h"

#include <QFileInfo>

namespace um {

Player::Player(QObject *parent) : StateView(parent), m_ingest(&m_registry)
{
    m_timer.setInterval(50);
    connect(&m_timer, &QTimer::timeout, this, &Player::onTick);
}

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

    pause();

    CaptureFileInfo info;

    if (!loadCaptureParts(parts, &m_registry, &m_ingest, &info, error)) {
        return false;
    }

    const bool several = info.parts.size() > 1;

    m_files.clear();

    for (const CapturePart &part : qAsConst(info.parts)) {
        m_files.append(part.path);
    }

    m_duration = info.durationUs;
    m_position = 0;

    if (several) {
        m_fileNote = damagedPartsNote(info.parts);
    } else {
        m_fileNote = info.damaged
                         ? QStringLiteral("файл оборван или испорчен, прочитано %1 датаграмм").arg(info.datagrams)
                         : QString();
    }

    m_marks.clear();

    const QString marksPath = MarkStore::markFileFor(m_files.first());

    if (several) {
        /* Метки всех файлов на общей оси; Player их только читает. */
        QVector<PartMarks::Part> marksParts;
        PartMarks partMarks;

        for (const CapturePart &part : qAsConst(info.parts)) {
            marksParts.append({part.path, part.offsetUs});
        }

        const QString marksNote = partMarks.load(marksParts, &m_marks);

        if (!marksNote.isEmpty()) {
            m_fileNote += (m_fileNote.isEmpty() ? QString() : QStringLiteral("; ")) + marksNote;
        }
    } else if (QFileInfo::exists(marksPath)) {
        QString marksError;

        if (!m_marks.load(marksPath, &marksError)) {
            m_fileNote += (m_fileNote.isEmpty() ? QString() : QStringLiteral("; "))
                          + QStringLiteral("метки не прочитаны: %1").arg(marksError);
        }
    }

    clearState(info.startWallMs);

    m_index.assign(static_cast<size_t>(m_registry.signalCount()), -2); // -2: хосту ещё не сообщено
    m_links.fill(LinkState::Unknown, m_registry.deviceCount());

    Delta delta;

    for (int id = 0; id < m_registry.deviceCount(); id++) {
        delta.devices.append(deviceAt(id, 0));
        m_links[id] = delta.devices.last().link;
    }

    for (int id = 0; id < m_registry.signalCount(); id++) {
        const SignalInfo &signal = m_registry.signal(id);
        const int index = indexAt(signal.series, 0);

        delta.added.append(signal.path);
        m_index[static_cast<size_t>(id)] = index;

        if (index >= 0) {
            delta.values.append(makeValue(signal, index, originWallMs()));
        }
    }

    apply(delta);

    emit positionChanged(m_position);

    return true;
}

void Player::close()
{
    pause();

    m_registry.reset();
    m_ingest.reset(false);
    m_marks.clear();
    m_files.clear();
    m_fileNote.clear();
    m_duration = 0;
    m_position = 0;
    m_index.clear();
    m_links.clear();

    clearState(0);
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

    bool linksChanged = false;
    QVector<DeviceState> devices;

    for (int id = 0; id < m_registry.deviceCount(); id++) {
        const DeviceState state = deviceAt(id, to);

        if (state.link != m_links[id]) {
            m_links[id] = state.link;
            linksChanged = true;
        }

        devices.append(state);

        if (!played || to <= from) {
            continue;
        }

        const QVector<ClockSegment> &segments = m_registry.device(id).clock.segments();

        for (int i = 1; i < segments.size(); i++) {
            const ClockSegment &s = segments[i];

            if (s.epoch != segments[i - 1].epoch && s.startPc > from && s.startPc <= to) {
                delta.restarts.append({state.name, s.startPc});
            }
        }
    }

    if (linksChanged || !delta.restarts.isEmpty()) {
        delta.devices = devices;
    }

    for (int id = 0; id < m_registry.signalCount(); id++) {
        const SignalInfo &signal = m_registry.signal(id);
        const int index = indexAt(signal.series, to);

        if (index != m_index[static_cast<size_t>(id)]) {
            m_index[static_cast<size_t>(id)] = index;
            delta.values.append(makeValue(signal, index, originWallMs()));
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

DeviceState Player::deviceAt(const int id, const TimeUs t) const
{
    const DeviceInfo &d = m_registry.device(id);
    const QVector<ClockSegment> &segments = d.clock.segments();
    DeviceState state;

    state.name = d.name;
    state.origin = d.origin;
    state.packets = d.stats.packets; // за весь файл: счёт на позицию не хранится
    state.lostPackets = d.stats.lostPackets;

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

    for (int id = 0; id < m_registry.deviceCount(); id++) {
        const DeviceInfo &d = m_registry.device(id);
        const QVector<ClockSegment> &segments = d.clock.segments();
        DeviceTimeline line;

        line.device = d.name;

        for (int i = 0; i < segments.size(); i++) {
            line.reception.append({segments[i].startPc, segments[i].endPc});

            if (i > 0 && segments[i].epoch != segments[i - 1].epoch) {
                line.restarts.append(segments[i].startPc);
            }
        }

        out.append(line);
    }

    return out;
}

TimeUs Player::nextChange(const QString &path, const TimeUs afterUs) const
{
    const int id = m_registry.findSignal(path);

    if (id < 0) {
        return -1;
    }

    const SignalSeries &series = m_registry.signal(id).series;
    const int next = indexAt(series, afterUs) + 1;

    return (next < series.size()) ? series.pcAt(next) : -1;
}

TimeUs Player::previousChange(const QString &path, const TimeUs beforeUs) const
{
    const int id = m_registry.findSignal(path);

    if (id < 0) {
        return -1;
    }

    const SignalSeries &series = m_registry.signal(id).series;
    const int previous = indexAt(series, beforeUs - 1);

    return (previous >= 0) ? series.pcAt(previous) : -1;
}

QVector<Value> Player::history(const QString &path, const TimeUs fromUs, const TimeUs toUs, const int maxCount) const
{
    QVector<Value> out;
    const int id = m_registry.findSignal(path);

    if (id < 0 || maxCount <= 0) {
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

bool Player::exportCsv(const QString &path, const CsvExportOptions &options, QString *error,
                       const CsvProgress &progress) const
{
    if (!isOpen()) {
        if (error) {
            *error = QStringLiteral("файл архива не открыт");
        }

        return false;
    }

    const CsvExportResult result = exportCsvFile(m_registry, options, path, progress);

    if (!result.ok && error) {
        *error = result.cancelled ? QStringLiteral("экспорт отменён") : result.error;
    }

    return result.ok;
}

} // namespace um
