#include "unimon/io/archivereader.h"

#include "unimon/io/archivefolder.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>
#include <QPointer>
#include <QSaveFile>
#include <QThread>

#include <algorithm>
#include <functional>
#include <limits>
#include <list>
#include <map>
#include <set>

namespace um {

namespace {

constexpr qint64 kMaxSummaryBuckets = 1000000; // интервалов в одном ответе сводки
constexpr int kTrimEveryBlocks = 64;           // как часто при разборе выбрасывается история раньше участка

void setError(QString *error, const QString &text)
{
    if (error) {
        *error = text;
    }
}

void appendNote(QString &note, const QString &text)
{
    if (!text.isEmpty()) {
        note += (note.isEmpty() ? QString() : QStringLiteral("; ")) + text;
    }
}

qint64 floorDiv(const qint64 a, const qint64 b)
{
    return (a >= 0) ? a / b : -((-a + b - 1) / b);
}

qint64 ceilDiv(const qint64 a, const qint64 b)
{
    return -floorDiv(-a, b);
}

/* Порядок разбора: часть, затем интервал индекса; значение на начало части - раньше всех её интервалов. */
qint64 orderKey(const int part, const qint64 bucket)
{
    const qint64 slot = qBound<qint64>(-(qint64(1) << 31) + 1, bucket, (qint64(1) << 31) - 1) + (qint64(1) << 31);

    return (qint64(part) << 32) + slot;
}

qint64 initialKey(const int part)
{
    return qint64(part) << 32;
}

QString fileName(const QString &path)
{
    return QFileInfo(path).fileName();
}

/*
 * Сигнал за интервал: смены, мин-макс и последнее значение с его порядком
 * разбора. Из таких складываются и сводка в памяти, и ответ на запрос.
 */
struct Acc {
    quint32 changes = 0;
    bool hasRange = false;
    qint64 min = 0;
    qint64 max = 0;
    bool hasLast = false;
    qint64 key = 0;
    qint64 last = 0;
    int part = 0;

    /* Только последнее значение (для значения, перенесённого из прежних интервалов). */
    void takeLast(const Acc &o)
    {
        if (o.hasLast && (!hasLast || o.key > key)) {
            hasLast = true;
            key = o.key;
            last = o.last;
            part = o.part;
        }
    }

    void absorb(const Acc &o)
    {
        changes += o.changes;

        if (o.hasRange) {
            min = hasRange ? qMin(min, o.min) : o.min;
            max = hasRange ? qMax(max, o.max) : o.max;
            hasRange = true;
        }

        takeLast(o);
    }
};

void addCounts(DeviceBucket &a, const DeviceBucket &o)
{
    a.packets += o.packets;
    a.lostPackets += o.lostPackets;
    a.duplicates += o.duplicates;
    a.undecoded += o.undecoded;
}

/*
 * Выбрасывает историю раньше keepFrom: у каждого сигнала остаётся последний
 * отсчёт раньше keepFrom (значение на keepFrom) и всё, что не раньше.
 */
void trimBefore(Registry &registry, const TimeUs keepFrom)
{
    for (int i = 0; i < registry.signalCount(); i++) {
        SignalSeries &series = registry.signal(i).series;
        int lo = 0;
        int hi = series.size(); // сколько отсчётов раньше keepFrom: первый не раньше ищется в [lo, hi)

        while (lo < hi) {
            const int mid = lo + (hi - lo) / 2;

            if (series.pcAt(mid) < keepFrom) {
                lo = mid + 1;
            } else {
                hi = mid;
            }
        }

        if (lo > 1) {
            series.dropOldest(static_cast<size_t>(lo - 1));
        }
    }
}

/* Длительность и счёт датаграмм части по её блокам (UMREC2) или просмотром (UMREC1). */
void scanPart(CapturePart *part, const bool needDuration)
{
    RecordReader reader;

    if (!reader.open(part->path)) {
        part->damaged = true;
        return;
    }

    if (reader.version() == 1) {
        if (needDuration || part->datagrams == 0) {
            TimeUs pc = 0;
            TimeUs last = part->startMonoUs;
            quint64 count = 0;

            while (reader.nextTime(pc)) {
                last = qMax(last, pc);
                count++;
            }

            part->durationUs = last - part->startMonoUs;
            part->datagrams = count;
            part->damaged = reader.damaged();
        }

        return;
    }

    TimeUs last = part->startMonoUs;
    quint64 count = 0;

    for (const RecordBlock &block : reader.blocks()) {
        last = qMax(last, block.lastUs);
        count += block.records;
    }

    if (needDuration) {
        part->durationUs = last - part->startMonoUs;
    }

    part->datagrams = count;
    part->damaged = reader.tailDamaged();
}

/* Поток загрузки участка. */
class LoaderThread : public QThread
{
public:
    explicit LoaderThread(std::function<void()> fn) : m_fn(std::move(fn)) {}

protected:
    void run() override { m_fn(); }

private:
    std::function<void()> m_fn;
};

} // namespace

/* ---------------------------------------------------------------- внутренние части читателя */

struct ArchiveReader::PartData {
    PartIdentity identity;
    quint32 contentCrc = 0;
    QVector<PartCheckpoint> checkpoints;
    qint64 firstBucket = 0; // интервалы индекса части: номера от firstBucket, bucketCount штук
    int bucketCount = 0;
    int chain = 0;          // номер цепочки сцепленных частей
};

struct ArchiveReader::Contribution {
    TimeUs mid = 0; // середина интервала индекса на оси архива (у значения на начало части - начало части)
    Acc acc;
    DeviceBucket counts;
};

/* Сводка всего архива в памяти по интервалам m_coarseUs. */
struct ArchiveReader::Coarse {
    struct Sig {
        qint64 bucket = 0;
        Acc acc;
    };

    struct Dev {
        qint64 bucket = 0;
        DeviceBucket counts;
    };

    std::vector<std::vector<Sig>> sigs; // по сигналу, по возрастанию интервала
    std::vector<std::vector<Dev>> devs;
    qint64 coverFirst = 0;
    std::vector<bool> cover; // интервалы, в которые легла хоть одна минута части с индексом
    QVector<QHash<int, std::shared_ptr<const TextTable>>> texts; // по цепочке: таблицы строк сигналов

    bool covered(const qint64 bucket) const
    {
        const qint64 i = bucket - coverFirst;

        return i >= 0 && i < static_cast<qint64>(cover.size()) && cover[static_cast<size_t>(i)];
    }
};

/* Загруженные целиком индексы частей: несколько последних, под замком. */
class ArchiveReader::IndexCache
{
public:
    explicit IndexCache(const int capacity) : m_capacity(qMax(1, capacity)) {}

    std::shared_ptr<const PartIndex> get(const int part)
    {
        QMutexLocker lock(&m_mutex);

        for (auto it = m_items.begin(); it != m_items.end(); ++it) {
            if (it->first == part) {
                m_items.splice(m_items.begin(), m_items, it);
                return m_items.front().second;
            }
        }

        return nullptr;
    }

    void put(const int part, const std::shared_ptr<const PartIndex> &index)
    {
        QMutexLocker lock(&m_mutex);

        for (auto it = m_items.begin(); it != m_items.end(); ++it) {
            if (it->first == part) {
                m_items.erase(it);
                break;
            }
        }

        m_items.emplace_front(part, index);

        while (static_cast<int>(m_items.size()) > m_capacity) {
            m_items.pop_back();
        }
    }

private:
    QMutex m_mutex;
    int m_capacity;
    std::list<std::pair<int, std::shared_ptr<const PartIndex>>> m_items;
};

/* ---------------------------------------------------------------- ArchiveWindow */

ArchiveWindow::ArchiveWindow() : m_registry(new Registry), m_ingest(new Ingest(m_registry.get())) {}

ArchiveWindow::~ArchiveWindow() = default;

void ArchiveWindow::moveToThread(QThread *thread)
{
    m_registry->moveToThread(thread);
    m_ingest->moveToThread(thread);
}

/* ---------------------------------------------------------------- открытие */

ArchiveReader::ArchiveReader() = default;

ArchiveReader::~ArchiveReader() = default;

void ArchiveReader::close()
{
    m_parts.clear();
    m_data.clear();
    m_duration = 0;
    m_baseMono = 0;
    m_report = IndexReport();
    m_note.clear();
    m_marksNote.clear();
    m_marks.clear();
    m_devices.clear();
    m_deviceByName.clear();
    m_signals.clear();
    m_signalByPath.clear();
    m_signalDevice.clear();
    m_coarseUs = 0;
    m_coarse.reset();
    m_cache.reset();
}

bool ArchiveReader::open(const QStringList &paths, const ArchiveOptions &options, const IndexProgress &progress,
                         QString *error)
{
    QVector<CapturePart> plan;

    if (!planCaptureFiles(paths, &plan, error)) {
        return false;
    }

    return openParts(plan, options, progress, error);
}

bool ArchiveReader::openFolder(const QString &folder, const QString &prefix, const ArchiveOptions &options,
                               const IndexProgress &progress, QString *error)
{
    const QStringList paths = archiveParts(folder, prefix);

    if (paths.isEmpty()) {
        setError(error, QStringLiteral("в папке %1 нет частей архива").arg(QDir::toNativeSeparators(folder)));
        return false;
    }

    return open(paths, options, progress, error);
}

bool ArchiveReader::openParts(const QVector<CapturePart> &plan, const ArchiveOptions &options,
                              const IndexProgress &progress, QString *error)
{
    const PartIndexOptions &io = options.index;

    if (plan.isEmpty()) {
        setError(error, QStringLiteral("не выбрано ни одного файла"));
        return false;
    }

    if (io.checkpointUs <= 0 || io.bucketUs <= 0) {
        setError(error, QStringLiteral("период контрольных точек и интервал сводки должны быть больше нуля"));
        return false;
    }

    /* Ход: построение индексов - первые 90%, чтение - остальное. */
    constexpr qint64 kSteps = 1000;
    bool cancelled = false;
    IndexReport report;

    if (options.buildIndexes) {
        QString text;
        const auto step = [&](const qint64 done, const qint64 total) {
            if (progress && !progress(total > 0 ? done * 900 / total : 0, kSteps)) {
                cancelled = true;
                return false;
            }

            return true;
        };

        if (!ensurePartIndexes(plan, io, step, &report, &text)) {
            if (cancelled) {
                setError(error, QStringLiteral("открытие архива прервано"));
                return false;
            }

            /* Индекс не записался (например, папка только для чтения): части без индекса разбираются целиком. */
            report.problems.append(text);
        }
    }

    /* Длительности частей: у одиночного файла planCaptureFiles их не считает. */
    QVector<ArchivePart> parts;
    TimeUs duration = 0;

    for (const CapturePart &c : plan) {
        ArchivePart part;

        part.capture = c;
        scanPart(&part.capture, plan.size() == 1 || c.durationUs <= 0);
        duration = qMax(duration, part.capture.endUs());
        parts.append(part);
    }

    const TimeUs bucket = io.bucketUs;
    const qint64 wanted = qMax<qint64>(1, options.overviewBuckets);
    const TimeUs coarseUs = bucket * qMax<qint64>(1, ceilDiv(qMax<TimeUs>(1, duration), wanted * bucket));

    std::vector<PartData> data(static_cast<size_t>(parts.size()));
    std::vector<ArchiveDevice> devices;
    QHash<QString, int> deviceByName;
    std::vector<SignalInfo> sigs;
    QHash<QString, int> signalByPath;
    QHash<int, int> signalDevice;
    std::vector<std::map<TimeUs, ClockSegment>> segments;
    std::vector<std::set<TimeUs>> restarts;
    std::vector<std::map<qint64, Acc>> coarseSig;
    std::vector<std::map<qint64, DeviceBucket>> coarseDev;
    std::set<qint64> cover;
    QVector<QHash<int, std::shared_ptr<const TextTable>>> texts;
    auto cache = std::make_unique<IndexCache>(options.cachedIndexes);
    QStringList unindexed;
    int chain = -1;

    for (int p = 0; p < parts.size(); p++) {
        ArchivePart &part = parts[p];
        PartData &d = data[static_cast<size_t>(p)];
        const QString path = part.capture.path;
        const QString name = fileName(path);
        auto index = std::make_shared<PartIndex>();
        QString text;

        if (progress && !progress(900 + 100 * p / parts.size(), kSteps)) {
            setError(error, QStringLiteral("открытие архива прервано"));
            return false;
        }

        if (!readPartIdentity(path, &d.identity, &text)) {
            part.problem = text;
        } else if (d.identity.version != 2) {
            part.problem = QStringLiteral("UMREC1, индекс не строится");
        } else if (!QFileInfo::exists(PartIndex::pathFor(path))) {
            const qint64 age = QFileInfo(path).lastModified().msecsTo(QDateTime::currentDateTime());

            part.problem = (!d.identity.closed && age < io.liveQuietMs) ? QStringLiteral("файл ещё пишется")
                                                                        : QStringLiteral("индекса нет");
        } else if (!index->load(PartIndex::pathFor(path), &text)) {
            part.problem = QStringLiteral("индекс не читается: %1").arg(text);
        } else if (index->part() != d.identity) {
            part.problem = QStringLiteral("индекс от другого содержимого файла");
        } else if (index->checkpointUs() != io.checkpointUs || index->bucketUs() != bucket) {
            part.problem = QStringLiteral("индекс построен с другими настройками");
        } else {
            part.indexed = true;
        }

        if (!part.indexed) {
            unindexed.append(QStringLiteral("%1 (%2)").arg(name, part.problem));
            chain++;
            texts.append(QHash<int, std::shared_ptr<const TextTable>>());
            d.chain = chain;
            continue;
        }

        if (p > 0 && parts[p - 1].indexed && index->hasPredecessor()) {
            const PartData &prev = data[static_cast<size_t>(p - 1)];

            part.chained = index->predecessor() == prev.identity && index->predecessorContentCrc() == prev.contentCrc
                           && index->predecessorDeltaUs() == part.capture.offsetUs - parts[p - 1].capture.offsetUs;
        }

        part.exact = (p == 0) || (part.chained && parts[p - 1].exact);

        if (!part.chained) {
            chain++;
            texts.append(QHash<int, std::shared_ptr<const TextTable>>());
        }

        d.chain = chain;
        d.contentCrc = index->contentCrc();
        d.checkpoints = index->checkpoints();
        d.firstBucket = index->firstBucket();
        d.bucketCount = index->bucketCount();
        part.capture.durationUs = index->checkpoints().isEmpty() ? part.capture.durationUs : index->checkpoints().last().timeUs;
        part.capture.damaged = index->damaged();
        duration = qMax(duration, part.capture.endUs());

        const TimeUs offset = part.capture.offsetUs;

        /* Устройства. */
        QVector<int> deviceMap;

        for (int i = 0; i < index->deviceCount(); i++) {
            const QString device = index->deviceName(i);
            int g = deviceByName.value(device, -1);

            if (g < 0) {
                g = static_cast<int>(devices.size());
                devices.emplace_back();
                devices.back().name = device;
                deviceByName.insert(device, g);
                segments.emplace_back();
                restarts.emplace_back();
                coarseDev.emplace_back();
            }

            ArchiveDevice &dev = devices[static_cast<size_t>(g)];

            dev.origin = index->deviceOrigin(i);
            deviceMap.append(g);

            for (ClockSegment s : index->deviceSegments(i)) {
                s.startPc += offset;
                s.endPc += offset;
                segments[static_cast<size_t>(g)][s.startPc] = s; // у более поздней части сегмент полнее
            }

            for (const TimeUs t : index->deviceRestarts(i)) {
                restarts[static_cast<size_t>(g)].insert(t + offset);
            }

            for (const DeviceBucket &b : index->deviceBuckets(i)) {
                dev.packets += b.packets;
                dev.lostPackets += b.lostPackets;
                dev.duplicates += b.duplicates;
                dev.undecoded += b.undecoded;

                if (b.packets || b.lostPackets || b.duplicates || b.undecoded) {
                    addCounts(coarseDev[static_cast<size_t>(g)][floorDiv(offset + b.bucket * bucket + bucket / 2, coarseUs)], b);
                }
            }
        }

        /* Сигналы. */
        for (int i = 0; i < index->signalCount(); i++) {
            const QString signalPath = index->signalPath(i);
            int g = signalByPath.value(signalPath, -1);

            if (g < 0) {
                g = static_cast<int>(sigs.size());
                sigs.emplace_back();
                sigs.back().id = g;
                sigs.back().path = signalPath;
                sigs.back().name = signalPath.section(QLatin1Char('/'), -1);
                signalByPath.insert(signalPath, g);
                coarseSig.emplace_back();
            }

            SignalInfo &s = sigs[static_cast<size_t>(g)];
            const SignalDesc desc = index->signalDesc(i);
            const int localDevice = index->signalDevice(i);

            s.kind = desc.kind;
            s.bitWidth = desc.bitWidth;
            s.dict = desc.dict;
            s.unit = desc.unit;
            s.scale = desc.scale;
            s.offset = desc.offset;
            s.format = desc.format;

            if (localDevice >= 0 && localDevice < deviceMap.size()) {
                signalDevice.insert(g, deviceMap[localDevice]);
            }

            if (const std::shared_ptr<const TextTable> table = index->textTable(i)) {
                texts[chain].insert(g, table); // у сцепленных частей таблица последней - полнее
                s.texts = std::const_pointer_cast<TextTable>(table);
            }
        }

        /* Сводка в памяти и где она есть. */
        for (qint64 b = d.firstBucket; b < d.firstBucket + d.bucketCount; b++) {
            cover.insert(floorDiv(offset + b * bucket + bucket / 2, coarseUs));
        }

        cache->put(p, index);

        /* Сводка части - в сводку в памяти (contributions здесь не годится: m_* ещё не заполнены). */
        for (int i = 0; i < index->signalCount(); i++) {
            const int g = signalByPath.value(index->signalPath(i));
            std::map<qint64, Acc> &acc = coarseSig[static_cast<size_t>(g)];
            qint64 value = 0;

            if (index->initialValue(i, &value)) {
                Acc a;

                a.hasLast = true;
                a.key = initialKey(p);
                a.last = value;
                a.part = p;
                acc[floorDiv(offset, coarseUs)].absorb(a);
            }

            for (const SignalBucket &sb : index->signalBuckets(i)) {
                if (sb.changes == 0) {
                    continue;
                }

                Acc a;

                a.changes = sb.changes;
                a.hasRange = sb.hasRange;
                a.min = sb.min;
                a.max = sb.max;
                a.hasLast = true;
                a.key = orderKey(p, sb.bucket);
                a.last = sb.last;
                a.part = p;
                acc[floorDiv(offset + sb.bucket * bucket + bucket / 2, coarseUs)].absorb(a);
            }
        }
    }

    /* Готово: всё переносится в читатель (до этого места прежний архив не тронут). */
    close();

    m_options = options;
    m_parts = parts;
    m_data = std::move(data);
    m_duration = duration;
    m_baseMono = parts.first().capture.startMonoUs;
    m_report = report;
    m_devices = std::move(devices);
    m_deviceByName = deviceByName;
    m_signals = std::move(sigs);
    m_signalByPath = signalByPath;
    m_signalDevice = signalDevice;
    m_coarseUs = coarseUs;
    m_cache = std::move(cache);
    m_coarse = std::make_unique<Coarse>();
    m_coarse->texts = texts;

    for (size_t g = 0; g < m_devices.size(); g++) {
        for (const auto &s : segments[g]) {
            m_devices[g].segments.append(s.second);
        }

        for (const TimeUs t : restarts[g]) {
            m_devices[g].restarts.append(t);
        }

        std::vector<Coarse::Dev> list;

        for (const auto &e : coarseDev[g]) {
            list.push_back({e.first, e.second});
        }

        m_coarse->devs.push_back(std::move(list));
    }

    for (size_t g = 0; g < m_signals.size(); g++) {
        std::vector<Coarse::Sig> list;

        for (const auto &e : coarseSig[g]) {
            list.push_back({e.first, e.second});
        }

        m_coarse->sigs.push_back(std::move(list));
    }

    if (!cover.empty()) {
        m_coarse->coverFirst = *cover.begin();
        m_coarse->cover.assign(static_cast<size_t>(*cover.rbegin() - *cover.begin() + 1), false);

        for (const qint64 b : cover) {
            m_coarse->cover[static_cast<size_t>(b - m_coarse->coverFirst)] = true;
        }
    }

    /* Замечание. */
    QVector<CapturePart> captures;

    for (const ArchivePart &part : qAsConst(m_parts)) {
        captures.append(part.capture);
    }

    if (captures.size() > 1) {
        appendNote(m_note, damagedPartsNote(captures));
    } else if (captures.first().damaged) {
        appendNote(m_note, QStringLiteral("файл оборван или испорчен, прочитано %1 датаграмм").arg(captures.first().datagrams));
    }

    if (!unindexed.isEmpty()) {
        appendNote(m_note, QStringLiteral("без индекса (участки разбираются с ближайшей части с индексом): %1")
                               .arg(unindexed.join(QStringLiteral(", "))));
    }

    for (const QString &problem : qAsConst(report.problems)) {
        if (problem.contains(QStringLiteral("не записан"))) {
            appendNote(m_note, problem);
        }
    }

    QVector<PartMarks::Part> marksParts;
    PartMarks partMarks;

    for (const ArchivePart &part : qAsConst(m_parts)) {
        marksParts.append({part.capture.path, part.capture.offsetUs});
    }

    m_marksNote = partMarks.load(marksParts, &m_marks);

    if (progress) {
        progress(kSteps, kSteps);
    }

    return true;
}

/* ---------------------------------------------------------------- весь период */

QStringList ArchiveReader::files() const
{
    QStringList out;

    for (const ArchivePart &part : m_parts) {
        out.append(part.capture.path);
    }

    return out;
}

QVector<ArchiveGap> ArchiveReader::gaps() const
{
    QVector<ArchiveGap> out;

    for (int i = 0; i + 1 < m_parts.size(); i++) {
        const TimeUs end = m_parts[i].endUs();
        const TimeUs next = m_parts[i + 1].startUs();

        if (next - end >= kArchiveGapUs) {
            out.append({end, next});
        }
    }

    return out;
}

int ArchiveReader::partAt(const TimeUs t) const
{
    int found = -1;

    for (int i = 0; i < m_parts.size() && m_parts[i].startUs() <= t; i++) {
        found = i;
    }

    return found;
}

int ArchiveReader::findDevice(const QString &name) const
{
    return m_deviceByName.value(name, -1);
}

void ArchiveReader::fillOutline(Registry *registry) const
{
    registry->reset();

    QVector<int> deviceIds;
    QVector<TimeUs> lastReception;

    for (const ArchiveDevice &dev : m_devices) {
        const int id = registry->ensureDevice(dev.name, dev.origin);
        DeviceInfo &info = registry->device(id);
        DeviceClock::State clock;
        quint32 epoch = 0;

        /*
         * Время устройства - время ПК: сдвиги эпох в индексах отсчитаны от начала
         * своих частей, а на оси всего архива интервалы приёма нужны только для
         * разрывов и перезапусков. Эпохи частей разных процессов начинаются с
         * нуля - нумеруем заново, по порядку.
         */
        for (int k = 0; k < dev.segments.size(); k++) {
            ClockSegment s = dev.segments[k];

            if (k > 0 && s.epoch != dev.segments[k - 1].epoch) {
                epoch++;
            }

            s.epoch = epoch;
            s.startDev = s.startPc;
            s.endDev = s.endPc;
            s.offset = 0;
            clock.segments.append(s);
        }

        if (!clock.segments.isEmpty()) {
            clock.nextEpoch = epoch + 1;
            clock.lastPc = clock.segments.last().endPc;
            clock.lastDev = clock.lastPc;
            clock.curDev = clock.lastPc;
        }

        info.clock.restoreState(clock);
        info.stats.packets = dev.packets;
        info.stats.lostPackets = dev.lostPackets;
        info.stats.duplicates = dev.duplicates;
        info.stats.undecoded = dev.undecoded;
        deviceIds.append(id);
        lastReception.append(clock.lastPc);
    }

    for (int i = 0; i < signalCount(); i++) {
        const SignalInfo &s = m_signals[static_cast<size_t>(i)];
        const int d = signalDevice(i);

        if (d < 0 || d >= deviceIds.size()) {
            continue;
        }

        /* Путь "устройство/группа/поле": группа - то, что между устройством и полем. */
        const QString prefix = m_devices[static_cast<size_t>(d)].name + QLatin1Char('/');
        const int groupLength = s.path.size() - prefix.size() - s.name.size() - 1;

        if (!s.path.startsWith(prefix) || groupLength <= 0) {
            continue;
        }

        SignalDesc desc;

        desc.kind = s.kind;
        desc.bitWidth = s.bitWidth;
        desc.dict = s.dict;
        desc.unit = s.unit;
        desc.scale = s.scale;
        desc.offset = s.offset;
        desc.format = s.format;

        const int group = registry->ensureGroup(deviceIds[d], s.path.mid(prefix.size(), groupLength));
        SignalInfo &info = registry->signal(registry->defineSignal(group, s.name, desc));

        /* Значение на конец и число смен - по сводке в памяти. */
        const QVector<SignalSummary> buckets = signalSummary(i, -m_coarseUs, m_duration + m_coarseUs, m_coarseUs);
        SignalSeries::Tail tail;
        TimeUs changedAt = 0;

        for (const SignalSummary &b : buckets) {
            tail.stored += b.changes;

            if (b.changes > 0) {
                changedAt = qMax<TimeUs>(0, b.startUs);
            }
        }

        if (!buckets.isEmpty() && buckets.last().known) {
            const SignalSummary &last = buckets.last();

            tail.hasLast = true;
            tail.pc = changedAt;
            tail.dev = changedAt;
            tail.lastSeenPc = qMax(changedAt, lastReception[d]);
            tail.lastSeenDev = tail.lastSeenPc;
            tail.stored = qMax<quint64>(tail.stored, 1);

            /* Строки - своей таблицей: таблицы читателя общие для потоков, их не трогаем. */
            if (s.kind == ValueKind::Text) {
                info.texts = std::make_shared<TextTable>();
                tail.value = info.texts->intern(last.lastText);
            } else {
                tail.value = last.last;
            }
        }

        tail.received = tail.stored;
        info.series.restoreTail(tail);
    }

    registry->stopClock(m_duration);
    registry->setOriginWallMs(startWallMs());
}

std::shared_ptr<const PartIndex> ArchiveReader::index(const int part, QString *error) const
{
    if (part < 0 || part >= m_parts.size() || !m_parts[part].indexed) {
        setError(error, QStringLiteral("у части нет индекса"));
        return nullptr;
    }

    if (std::shared_ptr<const PartIndex> cached = m_cache->get(part)) {
        return cached;
    }

    auto loaded = std::make_shared<PartIndex>();
    const PartData &d = m_data[static_cast<size_t>(part)];
    QString text;

    if (!loaded->load(PartIndex::pathFor(m_parts[part].capture.path), &text)) {
        setError(error, QStringLiteral("индекс %1 не читается: %2").arg(fileName(m_parts[part].capture.path), text));
        return nullptr;
    }

    /* Индекс могли перестроить после открытия: другой индекс - другие номера и точки. */
    if (loaded->part() != d.identity || loaded->contentCrc() != d.contentCrc) {
        setError(error, QStringLiteral("индекс %1 изменился после открытия архива").arg(fileName(m_parts[part].capture.path)));
        return nullptr;
    }

    m_cache->put(part, loaded);

    return loaded;
}

/* ---------------------------------------------------------------- сводка */

TimeUs ArchiveReader::resolution(const TimeUs resolutionUs) const
{
    const TimeUs bucket = m_options.index.bucketUs;

    return bucket * qMax<qint64>(1, ceilDiv(qMax<TimeUs>(1, resolutionUs), bucket));
}

void ArchiveReader::contributions(const int part, const PartIndex &index, const int signal,
                                  QVector<Contribution> *out) const
{
    const int local = index.findSignal(m_signals[static_cast<size_t>(signal)].path);

    if (local < 0) {
        return;
    }

    const TimeUs offset = m_parts[part].startUs();
    const TimeUs bucket = index.bucketUs();
    qint64 value = 0;

    if (index.initialValue(local, &value)) {
        Contribution c;

        c.mid = offset;
        c.acc.hasLast = true;
        c.acc.key = initialKey(part);
        c.acc.last = value;
        c.acc.part = part;
        out->append(c);
    }

    for (const SignalBucket &sb : index.signalBuckets(local)) {
        if (sb.changes == 0) {
            continue;
        }

        Contribution c;

        c.mid = offset + sb.bucket * bucket + bucket / 2;
        c.acc.changes = sb.changes;
        c.acc.hasRange = sb.hasRange;
        c.acc.min = sb.min;
        c.acc.max = sb.max;
        c.acc.hasLast = true;
        c.acc.key = orderKey(part, sb.bucket);
        c.acc.last = sb.last;
        c.acc.part = part;
        out->append(c);
    }
}

void ArchiveReader::deviceContributions(const int part, const PartIndex &index, const int device,
                                        QVector<Contribution> *out) const
{
    const QString &name = m_devices[static_cast<size_t>(device)].name;
    int local = -1;

    for (int i = 0; i < index.deviceCount(); i++) {
        if (index.deviceName(i) == name) {
            local = i;
        }
    }

    if (local < 0) {
        return;
    }

    const TimeUs offset = m_parts[part].startUs();
    const TimeUs bucket = index.bucketUs();

    for (const DeviceBucket &b : index.deviceBuckets(local)) {
        if (b.packets || b.lostPackets || b.duplicates || b.undecoded) {
            Contribution c;

            c.mid = offset + b.bucket * bucket + bucket / 2;
            c.counts = b;
            out->append(c);
        }
    }
}

QString ArchiveReader::textOf(const int signal, const int part, const qint64 id) const
{
    if (part < 0 || part >= static_cast<int>(m_data.size()) || !m_coarse) {
        return QStringLiteral("…");
    }

    const int chain = m_data[static_cast<size_t>(part)].chain;
    const std::shared_ptr<const TextTable> table = m_coarse->texts.value(chain).value(signal);

    return table ? table->at(id) : QStringLiteral("…");
}

namespace {

/* Интервалы [k0, k1) запроса по разрешению r. */
struct Grid {
    TimeUs r = 0;
    qint64 k0 = 0;
    qint64 k1 = 0;

    Grid(const TimeUs res, const TimeUs from, const TimeUs to) : r(res)
    {
        k0 = floorDiv(from, r);
        k1 = qMin(ceilDiv(to, r), k0 + kMaxSummaryBuckets);
    }

    int size() const { return static_cast<int>(qMax<qint64>(0, k1 - k0)); }
};

} // namespace

QVector<SignalSummary> ArchiveReader::signalSummary(const int signal, const TimeUs fromUs, const TimeUs toUs,
                                                    const TimeUs resolutionUs) const
{
    QVector<SignalSummary> out;

    if (!isOpen() || signal < 0 || signal >= signalCount() || fromUs >= toUs) {
        return out;
    }

    const Grid grid(resolution(resolutionUs), fromUs, toUs);
    const TimeUs bucket = m_options.index.bucketUs;
    std::vector<Acc> acc(static_cast<size_t>(grid.size()));
    std::vector<bool> covered(static_cast<size_t>(grid.size()), false);
    Acc carry;
    const std::vector<Coarse::Sig> &coarse = m_coarse->sigs[static_cast<size_t>(signal)];

    if (grid.r % m_coarseUs == 0) {
        /* Из памяти: интервал запроса - целое число интервалов сводки в памяти. */
        const qint64 m = grid.r / m_coarseUs;

        for (const Coarse::Sig &e : coarse) {
            const qint64 k = floorDiv(e.bucket, m);

            if (k < grid.k0) {
                carry.takeLast(e.acc);
            } else if (k < grid.k1) {
                acc[static_cast<size_t>(k - grid.k0)].absorb(e.acc);
            } else {
                break;
            }
        }

        for (size_t i = 0; i < m_coarse->cover.size(); i++) {
            const qint64 k = floorDiv(m_coarse->coverFirst + static_cast<qint64>(i), m);

            if (m_coarse->cover[i] && k >= grid.k0 && k < grid.k1) {
                covered[static_cast<size_t>(k - grid.k0)] = true;
            }
        }
    } else {
        /* Из индексов частей, задевающих период; значение до периода - из памяти и тех же частей. */
        const TimeUs t0 = grid.k0 * grid.r;
        const qint64 c0 = floorDiv(t0, m_coarseUs);
        const TimeUs lo = c0 * m_coarseUs - bucket;
        const TimeUs hi = grid.k1 * grid.r + bucket;

        for (const Coarse::Sig &e : coarse) {
            if (e.bucket >= c0) {
                break;
            }

            carry.takeLast(e.acc);
        }

        for (int p = 0; p < m_parts.size(); p++) {
            const PartData &d = m_data[static_cast<size_t>(p)];
            const TimeUs offset = m_parts[p].startUs();

            if (!m_parts[p].indexed || offset + (d.firstBucket + d.bucketCount) * bucket <= lo
                || offset + d.firstBucket * bucket >= hi) {
                continue;
            }

            const std::shared_ptr<const PartIndex> idx = index(p);

            if (!idx) {
                continue;
            }

            QVector<Contribution> list;

            contributions(p, *idx, signal, &list);

            for (const Contribution &c : qAsConst(list)) {
                if (c.mid < t0) {
                    carry.takeLast(c.acc);
                } else {
                    const qint64 k = floorDiv(c.mid, grid.r);

                    if (k < grid.k1) {
                        acc[static_cast<size_t>(k - grid.k0)].absorb(c.acc);
                    }
                }
            }

            for (qint64 b = d.firstBucket; b < d.firstBucket + d.bucketCount; b++) {
                const qint64 k = floorDiv(offset + b * bucket + bucket / 2, grid.r);

                if (k >= grid.k0 && k < grid.k1) {
                    covered[static_cast<size_t>(k - grid.k0)] = true;
                }
            }
        }
    }

    const bool text = m_signals[static_cast<size_t>(signal)].kind == ValueKind::Text;

    out.resize(grid.size());

    for (int i = 0; i < grid.size(); i++) {
        const Acc &a = acc[static_cast<size_t>(i)];
        SignalSummary &s = out[i];

        carry.takeLast(a);
        s.startUs = (grid.k0 + i) * grid.r;
        s.endUs = s.startUs + grid.r;
        s.covered = covered[static_cast<size_t>(i)];
        s.changes = a.changes;
        s.hasRange = a.hasRange;
        s.min = a.min;
        s.max = a.max;
        s.known = carry.hasLast;
        s.last = carry.last;

        if (text && carry.hasLast) {
            s.lastText = textOf(signal, carry.part, carry.last);
        }
    }

    return out;
}

QVector<DeviceSummary> ArchiveReader::deviceSummary(const int device, const TimeUs fromUs, const TimeUs toUs,
                                                    const TimeUs resolutionUs) const
{
    QVector<DeviceSummary> out;

    if (!isOpen() || device < 0 || device >= deviceCount() || fromUs >= toUs) {
        return out;
    }

    const Grid grid(resolution(resolutionUs), fromUs, toUs);
    const TimeUs bucket = m_options.index.bucketUs;

    out.resize(grid.size());

    for (int i = 0; i < grid.size(); i++) {
        out[i].startUs = (grid.k0 + i) * grid.r;
        out[i].endUs = out[i].startUs + grid.r;
    }

    const auto add = [&](const qint64 k, const DeviceBucket &b) {
        if (k >= grid.k0 && k < grid.k1) {
            DeviceSummary &s = out[static_cast<int>(k - grid.k0)];

            s.packets += b.packets;
            s.lostPackets += b.lostPackets;
            s.duplicates += b.duplicates;
            s.undecoded += b.undecoded;
        }
    };

    if (grid.r % m_coarseUs == 0) {
        const qint64 m = grid.r / m_coarseUs;

        for (const Coarse::Dev &e : m_coarse->devs[static_cast<size_t>(device)]) {
            add(floorDiv(e.bucket, m), e.counts);
        }

        for (size_t i = 0; i < m_coarse->cover.size(); i++) {
            const qint64 k = floorDiv(m_coarse->coverFirst + static_cast<qint64>(i), m);

            if (m_coarse->cover[i] && k >= grid.k0 && k < grid.k1) {
                out[static_cast<int>(k - grid.k0)].covered = true;
            }
        }

        return out;
    }

    const TimeUs lo = grid.k0 * grid.r - bucket;
    const TimeUs hi = grid.k1 * grid.r + bucket;

    for (int p = 0; p < m_parts.size(); p++) {
        const PartData &d = m_data[static_cast<size_t>(p)];
        const TimeUs offset = m_parts[p].startUs();

        if (!m_parts[p].indexed || offset + (d.firstBucket + d.bucketCount) * bucket <= lo
            || offset + d.firstBucket * bucket >= hi) {
            continue;
        }

        const std::shared_ptr<const PartIndex> idx = index(p);

        if (!idx) {
            continue;
        }

        QVector<Contribution> list;

        deviceContributions(p, *idx, device, &list);

        for (const Contribution &c : qAsConst(list)) {
            add(floorDiv(c.mid, grid.r), c.counts);
        }

        for (qint64 b = d.firstBucket; b < d.firstBucket + d.bucketCount; b++) {
            const qint64 k = floorDiv(offset + b * bucket + bucket / 2, grid.r);

            if (k >= grid.k0 && k < grid.k1) {
                out[static_cast<int>(k - grid.k0)].covered = true;
            }
        }
    }

    return out;
}

namespace {

/* Период на интервалах индекса: края - кусками по bucket, середина - по coarse (из памяти). */
template <class Piece, class Query>
Piece totalOf(const TimeUs bucket, const TimeUs coarse, const TimeUs fromUs, const TimeUs toUs, const Query &query)
{
    const TimeUs a = floorDiv(fromUs, bucket) * bucket;
    const TimeUs b = ceilDiv(toUs, bucket) * bucket;
    const TimeUs ca = ceilDiv(a, coarse) * coarse;
    const TimeUs cb = floorDiv(b, coarse) * coarse;
    QVector<Piece> pieces;

    if (a >= b) {
        return Piece();
    }

    if (ca < cb) {
        if (a < ca) {
            pieces.append(ArchiveReader::merge(query(a, ca, bucket)));
        }

        pieces.append(ArchiveReader::merge(query(ca, cb, coarse)));

        if (cb < b) {
            pieces.append(ArchiveReader::merge(query(cb, b, bucket)));
        }
    } else {
        pieces.append(ArchiveReader::merge(query(a, b, bucket)));
    }

    return ArchiveReader::merge(pieces);
}

} // namespace

SignalSummary ArchiveReader::signalTotal(const int signal, const TimeUs fromUs, const TimeUs toUs) const
{
    if (!isOpen() || fromUs >= toUs) {
        return SignalSummary();
    }

    return totalOf<SignalSummary>(bucketUs(), m_coarseUs, fromUs, toUs, [&](const TimeUs a, const TimeUs b, const TimeUs r) {
        return signalSummary(signal, a, b, r);
    });
}

DeviceSummary ArchiveReader::deviceTotal(const int device, const TimeUs fromUs, const TimeUs toUs) const
{
    if (!isOpen() || fromUs >= toUs) {
        return DeviceSummary();
    }

    return totalOf<DeviceSummary>(bucketUs(), m_coarseUs, fromUs, toUs, [&](const TimeUs a, const TimeUs b, const TimeUs r) {
        return deviceSummary(device, a, b, r);
    });
}

SignalSummary ArchiveReader::merge(const QVector<SignalSummary> &buckets)
{
    SignalSummary out;

    if (buckets.isEmpty()) {
        return out;
    }

    out.startUs = buckets.first().startUs;
    out.endUs = buckets.last().endUs;
    out.known = buckets.last().known;
    out.last = buckets.last().last;
    out.lastText = buckets.last().lastText;

    for (const SignalSummary &b : buckets) {
        out.covered = out.covered || b.covered;
        out.changes += b.changes;

        if (b.hasRange) {
            out.min = out.hasRange ? qMin(out.min, b.min) : b.min;
            out.max = out.hasRange ? qMax(out.max, b.max) : b.max;
            out.hasRange = true;
        }
    }

    return out;
}

DeviceSummary ArchiveReader::merge(const QVector<DeviceSummary> &buckets)
{
    DeviceSummary out;

    if (buckets.isEmpty()) {
        return out;
    }

    out.startUs = buckets.first().startUs;
    out.endUs = buckets.last().endUs;

    for (const DeviceSummary &b : buckets) {
        out.covered = out.covered || b.covered;
        out.packets += b.packets;
        out.lostPackets += b.lostPackets;
        out.duplicates += b.duplicates;
        out.undecoded += b.undecoded;
    }

    return out;
}

/* ---------------------------------------------------------------- подробный участок */

std::unique_ptr<ArchiveWindow> ArchiveReader::loadWindow(const TimeUs fromUs, TimeUs toUs, QString *error,
                                                         const IndexProgress &progress) const
{
    if (!isOpen()) {
        setError(error, QStringLiteral("архив не открыт"));
        return nullptr;
    }

    toUs = qMax(toUs, fromUs);

    auto w = std::make_unique<ArchiveWindow>();
    Registry &registry = *w->m_registry;
    Ingest &ingest = *w->m_ingest;
    const TimeUs start = fromUs - kWindowMarginUs;
    const int p = qMax(0, partAt(start));
    int q = p;
    bool restored = false;

    registry.setHistoryBudget(std::numeric_limits<quint64>::max());

    while (q >= 0 && !m_parts[q].indexed) {
        q--;
    }

    if (q >= 0) {
        QString text;
        const std::shared_ptr<const PartIndex> idx = index(q, &text);

        if (idx && !idx->checkpoints().isEmpty()) {
            const int cp = (q == p) ? idx->checkpointAt(start - m_parts[q].startUs()) : idx->checkpoints().size() - 1;

            if (idx->restore(cp, &registry, &ingest, m_parts[q].startUs(), &text)) {
                restored = true;
                w->m_part = q;
                w->m_block = idx->checkpoints()[cp].block;
                w->m_decodeStart = m_parts[q].startUs() + idx->checkpoints()[cp].timeUs;
                w->m_exact = m_parts[q].exact;

                if (!m_parts[q].exact) {
                    appendNote(w->m_note, QStringLiteral("%1 начата с нуля: цепочка индексов прервана раньше, "
                                                         "значения из прежних частей неизвестны")
                                              .arg(fileName(m_parts[q].capture.path)));
                }

                if (q < p) {
                    appendNote(w->m_note, QStringLiteral("%1 без индекса: разбор с конца %2")
                                              .arg(fileName(m_parts[p].capture.path), fileName(m_parts[q].capture.path)));
                }
            }
        }

        if (!restored) {
            appendNote(w->m_note, text);
        }
    }

    if (!restored) {
        registry.reset();
        ingest.reset(false);
        w->m_part = 0;
        w->m_block = 0;
        w->m_decodeStart = 0;
        w->m_exact = true;

        if (p > 0) {
            appendNote(w->m_note, QStringLiteral("разбор с начала архива: нет годной контрольной точки"));
        }
    }

    ingest.setOrigin(m_baseMono);
    w->m_from = fromUs;
    w->m_to = fromUs;
    w->m_decodedTo = w->m_decodeStart;

    if (!decode(w.get(), toUs, fromUs, progress, error)) {
        return nullptr;
    }

    return w;
}

bool ArchiveReader::extendWindow(ArchiveWindow *window, const TimeUs toUs, TimeUs keepFromUs, QString *error,
                                 const IndexProgress &progress) const
{
    if (!window || !isOpen()) {
        setError(error, QStringLiteral("архив не открыт"));
        return false;
    }

    keepFromUs = qMax(keepFromUs, window->m_from);

    if (toUs <= window->m_to) {
        trimBefore(*window->m_registry, keepFromUs);
        window->m_from = keepFromUs;
        return true;
    }

    return decode(window, toUs, keepFromUs, progress, error);
}

bool ArchiveReader::decode(ArchiveWindow *w, const TimeUs toUs, const TimeUs keepFromUs, const IndexProgress &progress,
                           QString *error) const
{
    Registry &registry = *w->m_registry;
    Ingest &ingest = *w->m_ingest;
    const TimeUs until = toUs + kWindowMarginUs;
    const auto onAxis = [this](const CapturePart &part, const TimeUs pc) {
        return partTimeOnAxis(part, m_baseMono, pc) - m_baseMono;
    };

    /* Части, которые придётся читать, и сколько в них байт до until: для хода. */
    std::vector<std::unique_ptr<RecordReader>> readers;
    qint64 total = 0;
    qint64 done = 0;

    for (int p = qMax(0, w->m_part); w->m_part >= 0 && p < m_parts.size(); p++) {
        const CapturePart &part = m_parts[p].capture;

        if (p > w->m_part && part.offsetUs > until) {
            break;
        }

        auto reader = std::make_unique<RecordReader>();

        if (reader->open(part.path)) {
            const QVector<RecordBlock> &blocks = reader->blocks();

            for (int b = (p == w->m_part) ? w->m_block : 0; b < blocks.size(); b++) {
                if (onAxis(part, blocks[b].firstUs) > until) {
                    break;
                }

                total += blocks[b].rawBytes;
            }

            if (reader->version() == 1) {
                total += QFileInfo(part.path).size();
            }
        } else {
            reader.reset();
        }

        readers.push_back(std::move(reader));
    }

    QVector<Datagram> block;
    int sinceTrim = 0;
    bool stopped = false;
    bool capped = false;
    size_t slot = 0;
    int heldChecked = -1;
    bool heldStays = false;

    /*
     * Разбирать ли дальше until: есть придержанные сообщения со временем раньше
     * to. Если они всё ещё придержаны и в контрольной точке части на пределе
     * kHeldLookaheadUs, разбор до неё их не разберёт - дальше не идём.
     */
    const auto forHeld = [&](const int p, const TimeUs t) {
        if (ingest.oldestHeldPc() >= toUs) {
            return false;
        }

        if (t > toUs + kHeldLookaheadUs) {
            capped = true;
            return false;
        }

        if (heldChecked != p) {
            heldChecked = p;
            heldStays = heldPendingLater(p, t, toUs);
        }

        return !heldStays;
    };

    while (w->m_part >= 0 && w->m_part < m_parts.size() && !stopped) {
        const int p = w->m_part;
        const CapturePart &part = m_parts[p].capture;
        std::unique_ptr<RecordReader> own;
        RecordReader *reader = nullptr;

        if (slot < readers.size()) {
            reader = readers[slot++].get();
        } else {
            own = std::make_unique<RecordReader>();
            reader = own->open(part.path) ? own.get() : nullptr;
        }

        if (!reader) {
            appendNote(w->m_note, QStringLiteral("%1 не открылась").arg(fileName(part.path)));
            w->m_part = p + 1;
            w->m_block = 0;
            continue;
        }

        if (reader->version() == 1) {
            /* У UMREC1 блоков нет: часть разбирается целиком или не начинается. */
            if (part.offsetUs > until && !forHeld(p, part.offsetUs)) {
                stopped = true;
                break;
            }

            Datagram d;

            block.clear();

            while (reader->next(d)) {
                d.pcUs = partTimeOnAxis(part, m_baseMono, d.pcUs);
                block.append(d);

                if (block.size() >= 512) {
                    ingest.onDatagrams(block);
                    block.clear();
                }
            }

            ingest.onDatagrams(block);
            w->m_blocks++;
            w->m_bytes += QFileInfo(part.path).size();
            done += QFileInfo(part.path).size();
            w->m_decodedTo = part.endUs();
            trimBefore(registry, keepFromUs);
            w->m_part = p + 1;
            w->m_block = 0;

            if (progress && !progress(done, qMax(total, done))) {
                setError(error, QStringLiteral("загрузка участка прервана"));
                return false;
            }

            continue;
        }

        const QVector<RecordBlock> &blocks = reader->blocks();
        int b = w->m_block;

        for (; b < blocks.size(); b++) {
            const TimeUs t = onAxis(part, blocks[b].firstUs);

            if (t > until && !forHeld(p, t)) {
                stopped = true;
                break;
            }

            if (!reader->readBlock(b, &block)) {
                break; // порча: дальше в этой части не читается, как в loadCaptureParts
            }

            for (Datagram &d : block) {
                d.pcUs = partTimeOnAxis(part, m_baseMono, d.pcUs);
            }

            ingest.onDatagrams(block);
            w->m_blocks++;
            w->m_bytes += blocks[b].rawBytes;
            w->m_decodedTo = qMax(w->m_decodedTo, t);
            done += blocks[b].rawBytes;

            if (progress && !progress(done, qMax(total, done))) {
                setError(error, QStringLiteral("загрузка участка прервана"));
                return false;
            }

            if (++sinceTrim >= kTrimEveryBlocks) {
                trimBefore(registry, keepFromUs);
                sinceTrim = 0;
            }
        }

        if (stopped) {
            w->m_block = b;
            w->m_decodedTo = qMax(w->m_decodedTo, onAxis(part, blocks[b].firstUs));
            break;
        }

        w->m_part = p + 1;
        w->m_block = 0;
    }

    if (!stopped) {
        w->m_part = -1;
        w->m_decodedTo = std::numeric_limits<TimeUs>::max();
    } else if (capped) {
        appendNote(w->m_note, QStringLiteral("сообщения участка ждут схему дольше %1 мин: их отсчётов в участке может не быть")
                                  .arg(kHeldLookaheadUs / 60000000));
    }

    /* Ход: разобрано всё, что нужно (оценка могла учесть и блоки, которые не понадобились). */
    if (progress) {
        progress(qMax(total, done), qMax(total, done));
    }

    trimBefore(registry, keepFromUs);
    registry.stopClock(m_duration);
    registry.setOriginWallMs(startWallMs());
    w->m_from = qMax(w->m_from, keepFromUs);
    w->m_to = qMax(w->m_to, toUs);

    return true;
}

bool ArchiveReader::heldPendingLater(const int part, const TimeUs fromUs, const TimeUs toUs) const
{
    if (part < 0 || part >= m_parts.size() || !m_parts[part].indexed) {
        return false;
    }

    const std::shared_ptr<const PartIndex> idx = index(part);

    if (!idx || idx->checkpoints().isEmpty()) {
        return false;
    }

    const TimeUs offset = m_parts[part].startUs();
    const int cp = idx->checkpointAt(toUs + kHeldLookaheadUs - offset);

    /* Точка не дальше места разбора ничего не говорит. */
    if (offset + idx->checkpoints()[cp].timeUs <= fromUs) {
        return false;
    }

    Registry registry;
    Ingest ingest(&registry);

    return idx->restore(cp, &registry, &ingest, offset) && ingest.oldestHeldPc() < toUs;
}

/* ---------------------------------------------------------------- экспорт */

CsvExportResult ArchiveReader::exportCsv(const CsvExportOptions &options, const QString &path,
                                         const CsvProgress &progress, const TimeUs chunkUs) const
{
    CsvExportResult total;

    if (!isOpen()) {
        total.error = QStringLiteral("архив не открыт");
        return total;
    }

    if (options.from > options.to) {
        total.error = QStringLiteral("Начало участка позже его конца.");
        return total;
    }

    QSaveFile file(path);

    if (!file.open(QIODevice::WriteOnly)) {
        total.error = QStringLiteral("Не удалось открыть %1 на запись: %2").arg(path, file.errorString());
        return total;
    }

    /*
     * Куски [a, b]: первый - с заголовком и строкой на from, следующие - смены
     * позже a (continuation). Участок куска - с запасом: ось экспорта может быть
     * временем устройств, а участок - по времени ПК.
     */
    const TimeUs chunk = qMax<TimeUs>(1000000, chunkUs);
    const TimeUs first = options.hasFrom() ? options.from : -kExportMarginUs;
    const TimeUs end = options.hasTo() ? qMin(options.to, m_duration) : m_duration;
    const TimeUs length = qMax<TimeUs>(1, end - first);
    TimeUs a = first;
    bool firstChunk = true;
    bool last = false;
    bool cancelled = false;

    while (!last) {
        const TimeUs b = a + chunk;

        last = (b >= end);

        CsvExportOptions o = options;

        o.from = firstChunk ? options.from : a;
        o.to = last ? options.to : b;
        o.continuation = !firstChunk;

        /* Ход куска - доля от 0 до 1000: первая половина - разбор участка, вторая - запись. */
        const auto partProgress = [&](const qint64 permille) {
            if (progress && !progress(qMin(length, a - first + chunk * qBound<qint64>(0, permille, 1000) / 1000), length)) {
                cancelled = true;
            }

            return !cancelled;
        };
        QString text;
        std::unique_ptr<ArchiveWindow> w =
            loadWindow(a - kExportMarginUs, (last ? end : b) + kExportMarginUs, &text,
                       [&partProgress](const qint64 done, const qint64 all) { return partProgress(all > 0 ? done * 500 / all : 0); });

        if (!w) {
            file.cancelWriting();
            total.cancelled = cancelled;
            total.error = cancelled ? QString() : text;
            return total;
        }

        /* Сигнал, которого в куске ещё нет (появится позже), - пустой столбец с описанием из архива. */
        Registry &registry = w->registry();

        for (const QString &signalPath : options.signalPaths) {
            const int id = findSignal(signalPath);
            const int d = signalDevice(id);

            if (registry.findSignal(signalPath) >= 0 || id < 0 || d < 0) {
                continue;
            }

            const SignalInfo &s = signal(id);
            const QString prefix = device(d).name + QLatin1Char('/');
            const int groupLength = s.path.size() - prefix.size() - s.name.size() - 1;

            if (!s.path.startsWith(prefix) || groupLength <= 0) {
                continue;
            }

            SignalDesc desc;

            desc.kind = s.kind;
            desc.bitWidth = s.bitWidth;
            desc.dict = s.dict;
            desc.unit = s.unit;
            desc.scale = s.scale;
            desc.offset = s.offset;
            desc.format = s.format;
            registry.defineSignal(registry.ensureGroup(registry.ensureDevice(device(d).name, device(d).origin),
                                                       s.path.mid(prefix.size(), groupLength)),
                                  s.name, desc);
        }

        const CsvExportResult result = um::exportCsv(registry, o, &file, [&partProgress](const qint64 done, const qint64 all) {
            return partProgress(all > 0 ? 500 + done * 500 / all : 1000);
        });

        total.rows += result.rows;

        if (!result.ok) {
            file.cancelWriting();
            total.cancelled = result.cancelled;
            total.error = result.error;
            return total;
        }

        a = b;
        firstChunk = false;
    }

    if (progress && !progress(length, length)) {
        file.cancelWriting();
        total.cancelled = true;
        return total;
    }

    if (!file.commit()) {
        total.error = QStringLiteral("Не удалось записать %1: %2").arg(path, file.errorString());
        return total;
    }

    total.ok = true;

    return total;
}

/* ---------------------------------------------------------------- фоновая загрузка */

struct ArchiveWindowLoader::Job {
    quint64 id = 0;
    TimeUs from = 0;
    TimeUs to = 0;
    std::atomic<bool> cancel{false};
    QPointer<QThread> thread;
    std::unique_ptr<ArchiveWindow> window;
    QString error;
};

ArchiveWindowLoader::ArchiveWindowLoader(std::shared_ptr<const ArchiveReader> reader, QObject *parent)
    : QObject(parent), m_reader(std::move(reader))
{
}

ArchiveWindowLoader::~ArchiveWindowLoader()
{
    for (const std::shared_ptr<Job> &job : qAsConst(m_jobs)) {
        job->cancel = true;
    }

    for (const std::shared_ptr<Job> &job : qAsConst(m_jobs)) {
        if (job->thread) {
            job->thread->wait();
        }
    }
}

quint64 ArchiveWindowLoader::load(const TimeUs fromUs, const TimeUs toUs)
{
    cancel();

    auto job = std::make_shared<Job>();
    const std::shared_ptr<const ArchiveReader> reader = m_reader;
    QThread *target = thread();

    job->id = ++m_next;
    job->from = fromUs;
    job->to = toUs;
    m_current = job;
    m_ready.reset();

    auto *worker = new LoaderThread([this, job, reader, target] {
        QElapsedTimer timer;
        QString error;

        timer.start();

        const auto step = [this, &job, &timer](const qint64 done, const qint64 total) {
            if (job->cancel) {
                return false;
            }

            if (timer.elapsed() >= 50 || done >= total) {
                timer.restart();
                QMetaObject::invokeMethod(
                    this, [this, id = job->id, done, total] { emit progress(id, done, total); }, Qt::QueuedConnection);
            }

            return true;
        };

        std::unique_ptr<ArchiveWindow> window = reader ? reader->loadWindow(job->from, job->to, &error, step) : nullptr;

        if (window) {
            window->moveToThread(target);
        } else if (!reader) {
            error = QStringLiteral("архив не открыт");
        }

        job->window = std::move(window);
        job->error = job->cancel ? QStringLiteral("загрузка участка отменена") : error;
        QMetaObject::invokeMethod(this, [this, job] { deliver(job); }, Qt::QueuedConnection);
    });

    job->thread = worker;
    m_jobs.append(job);
    m_running++;
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();

    return job->id;
}

void ArchiveWindowLoader::cancel()
{
    if (m_current) {
        m_current->cancel = true;
        m_current.reset();
    }
}

std::unique_ptr<ArchiveWindow> ArchiveWindowLoader::takeWindow()
{
    return std::move(m_ready);
}

bool ArchiveWindowLoader::wait(const int msecs)
{
    QElapsedTimer timer;

    timer.start();

    for (const std::shared_ptr<Job> &job : qAsConst(m_jobs)) {
        if (job->thread && !job->thread->wait(static_cast<unsigned long>(qMax<qint64>(0, msecs - timer.elapsed())))) {
            return false;
        }
    }

    return true;
}

void ArchiveWindowLoader::deliver(const std::shared_ptr<Job> &job)
{
    m_running--;
    m_jobs.removeAll(job);

    const bool current = job == m_current;
    const bool ok = current && job->window && !job->cancel;

    if (current) {
        m_current.reset();
    }

    if (ok) {
        m_ready = std::move(job->window);
    }

    job->window.reset();

    emit finished(job->id, ok, ok ? QString() : (job->error.isEmpty() ? QStringLiteral("загрузка участка отменена") : job->error));
}

} // namespace um
