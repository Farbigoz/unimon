#include "unimon/io/partindex.h"

#include "unimon/core/ingest.h"
#include "unimon/io/archivefolder.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QSaveFile>
#include <QThread>
#include <QtEndian>

#include <algorithm>
#include <cstring>
#include <map>

namespace um {

namespace {

constexpr char kMagic[8] = {'U', 'M', 'I', 'D', 'X', '1', '\r', '\n'};
constexpr int kMagicSize = 8;
constexpr int kMaxHeader = 64 * 1024;
constexpr qint64 kMaxIndexFile = qint64(1) << 30;
constexpr int kTagSize = 4;
constexpr int kCompressLevel = 6;

void setError(QString *error, const QString &text)
{
    if (error) {
        *error = text;
    }
}

/* Запись чисел индекса: little-endian, var - LEB128, svar - zigzag. */
class Out
{
public:
    QByteArray data;

    void raw(const char *p, const int size) { data.append(p, size); }
    void raw(const QByteArray &bytes) { data.append(bytes); }
    void u8(const quint8 v) { data.append(static_cast<char>(v)); }

    template <class T>
    void fixed(const T v)
    {
        char buf[sizeof(T)];

        qToLittleEndian<T>(v, buf);
        data.append(buf, static_cast<int>(sizeof(T)));
    }

    void u16(const quint16 v) { fixed<quint16>(v); }
    void u32(const quint32 v) { fixed<quint32>(v); }
    void u64(const quint64 v) { fixed<quint64>(v); }
    void i64(const qint64 v) { fixed<qint64>(v); }

    void f64(const double v)
    {
        quint64 bits = 0;

        std::memcpy(&bits, &v, sizeof(bits));
        u64(bits);
    }

    void var(quint64 v)
    {
        while (v >= 0x80) {
            u8(static_cast<quint8>(v | 0x80));
            v >>= 7;
        }

        u8(static_cast<quint8>(v));
    }

    void svar(const qint64 v) { var((static_cast<quint64>(v) << 1) ^ static_cast<quint64>(v >> 63)); }

    void bytes(const char *p, const int size)
    {
        var(static_cast<quint64>(size));
        raw(p, size);
    }

    void bytes(const QByteArray &b) { bytes(b.constData(), b.size()); }
    void str(const QString &s) { bytes(s.toUtf8()); }
};

/* Чтение того, что записал Out; при выходе за границу или неверном числе - ok() == false. */
class In
{
public:
    In(const char *data, const int size) : m_p(data), m_end(data + size) {}
    explicit In(const QByteArray &data) : In(data.constData(), data.size()) {}

    bool ok() const { return m_ok; }
    bool atEnd() const { return m_p == m_end; }
    int left() const { return static_cast<int>(m_end - m_p); }
    const char *pos() const { return m_p; }

    bool fail()
    {
        m_ok = false;
        m_p = m_end;

        return false;
    }

    bool skip(const int size)
    {
        if (size < 0 || size > left()) {
            return fail();
        }

        m_p += size;

        return true;
    }

    quint8 u8()
    {
        if (left() < 1) {
            fail();
            return 0;
        }

        return static_cast<quint8>(*m_p++);
    }

    template <class T>
    T fixed()
    {
        if (left() < static_cast<int>(sizeof(T))) {
            fail();
            return T();
        }

        const T v = qFromLittleEndian<T>(m_p);

        m_p += sizeof(T);

        return v;
    }

    quint16 u16() { return fixed<quint16>(); }
    quint32 u32() { return fixed<quint32>(); }
    quint64 u64() { return fixed<quint64>(); }
    qint64 i64() { return fixed<qint64>(); }

    double f64()
    {
        const quint64 bits = u64();
        double v = 0.0;

        std::memcpy(&v, &bits, sizeof(v));

        return v;
    }

    quint64 var()
    {
        quint64 v = 0;

        for (int shift = 0; shift < 64; shift += 7) {
            const quint8 b = u8();

            v |= quint64(b & 0x7F) << shift;

            if (!(b & 0x80)) {
                return v;
            }
        }

        fail();

        return 0;
    }

    qint64 svar()
    {
        const quint64 v = var();

        return static_cast<qint64>(v >> 1) ^ -static_cast<qint64>(v & 1);
    }

    /* Число элементов списка: не больше, чем могло бы уместиться в оставшихся байтах. */
    int count(const int minItemBytes = 1)
    {
        const quint64 n = var();

        if (n > static_cast<quint64>(left() / qMax(1, minItemBytes)) + 1) {
            fail();
            return 0;
        }

        return static_cast<int>(n);
    }

    int index(const int size)
    {
        const qint64 v = svar();

        if (v < -1 || v >= size) {
            fail();
            return -1;
        }

        return static_cast<int>(v);
    }

    QByteArray bytes()
    {
        const quint64 n = var();

        if (n > static_cast<quint64>(left())) {
            fail();
            return QByteArray();
        }

        const QByteArray out(m_p, static_cast<int>(n));

        m_p += n;

        return out;
    }

    QString str() { return QString::fromUtf8(bytes()); }

private:
    const char *m_p;
    const char *m_end;
    bool m_ok = true;
};

void writeIdentity(Out &o, const PartIdentity &id)
{
    o.str(id.fileName);
    o.i64(id.size);
    o.u8(static_cast<quint8>(id.version));
    o.i64(id.startWallMs);
    o.i64(id.startMonoUs);
    o.u8(id.closed ? 1 : 0);
    o.u32(id.blocks);
    o.u32(id.tailCrc);
}

PartIdentity readIdentity(In &in)
{
    PartIdentity id;

    id.fileName = in.str();
    id.size = in.i64();
    id.version = in.u8();
    id.startWallMs = in.i64();
    id.startMonoUs = in.i64();
    id.closed = in.u8() != 0;
    id.blocks = in.u32();
    id.tailCrc = in.u32();

    return id;
}

void writeSegment(Out &o, const ClockSegment &s)
{
    o.svar(s.startPc);
    o.svar(s.endPc);
    o.svar(s.startDev);
    o.svar(s.endDev);
    o.svar(s.offset);
    o.var(s.epoch);
}

ClockSegment readSegment(In &in)
{
    ClockSegment s;

    s.startPc = in.svar();
    s.endPc = in.svar();
    s.startDev = in.svar();
    s.endDev = in.svar();
    s.offset = in.svar();
    s.epoch = static_cast<quint32>(in.var());

    return s;
}

void section(Out &o, const char *tag, const Out &body)
{
    o.raw(tag, kTagSize);
    o.u32(static_cast<quint32>(body.data.size()));
    o.raw(body.data);
}

qint64 floorDiv(const qint64 a, const qint64 b)
{
    const qint64 q = a / b;

    return (a % b != 0 && (a < 0) != (b < 0)) ? q - 1 : q;
}

/* Один и тот же файл, как бы ни был записан путь. */
QString fileKey(const QString &path)
{
    const QFileInfo info(path);
    const QString canonical = info.canonicalFilePath();
    const QString key = canonical.isEmpty() ? info.absoluteFilePath() : canonical;

#ifdef Q_OS_WIN
    return key.toLower(); // имена файлов Windows не различают регистр
#else
    return key;
#endif
}

/*
 * Таблицы, на которые ссылаются состояния контрольных точек: словари,
 * описания сигналов, схемы и таблицы строк. Одинаковое пишется один раз.
 */
class StateTables
{
public:
    int dict(const EnumDictPtr &dict)
    {
        if (!dict) {
            return -1;
        }

        QList<qint64> values = dict->names.keys();
        Out o;

        std::sort(values.begin(), values.end());
        o.var(static_cast<quint64>(values.size()));

        for (const qint64 v : values) {
            o.svar(v);
            o.str(dict->names.value(v));
        }

        return intern(m_dictIndex, m_dicts, o.data);
    }

    int desc(const SignalDesc &d)
    {
        Out o;

        o.u8(static_cast<quint8>(d.kind));
        o.var(static_cast<quint64>(qMax(0, d.bitWidth)));
        o.svar(dict(d.dict));
        o.str(d.unit);
        o.f64(d.scale);
        o.f64(d.offset);
        o.u8(static_cast<quint8>(d.format));

        return intern(m_descIndex, m_descs, o.data);
    }

    int schema(const udiagrx::Schema &schema)
    {
        if (schema.body.empty()) {
            return -1;
        }

        const QByteArray body(reinterpret_cast<const char *>(schema.body.data()), static_cast<int>(schema.body.size()));

        return intern(m_schemaIndex, m_schemas, body);
    }

    int texts(const std::shared_ptr<const TextTable> &table)
    {
        if (!table) {
            return -1;
        }

        const auto it = m_textIndex.constFind(table.get());

        if (it != m_textIndex.constEnd()) {
            return it.value();
        }

        const int id = m_texts.size();

        m_texts.append(table);
        m_textIndex.insert(table.get(), id);

        return id;
    }

    void write(Out &o) const
    {
        Out dicts;
        Out descs;
        Out schemas;
        Out texts;

        dicts.var(static_cast<quint64>(m_dicts.size()));

        for (const QByteArray &d : m_dicts) {
            dicts.raw(d);
        }

        descs.var(static_cast<quint64>(m_descs.size()));

        for (const QByteArray &d : m_descs) {
            descs.raw(d);
        }

        schemas.var(static_cast<quint64>(m_schemas.size()));

        for (const QByteArray &s : m_schemas) {
            schemas.bytes(s);
        }

        texts.var(static_cast<quint64>(m_texts.size()));

        for (const auto &table : m_texts) {
            texts.var(static_cast<quint64>(table->size()));

            for (int i = 0; i < table->size(); i++) {
                texts.str(table->at(i));
            }
        }

        section(o, "DICT", dicts);
        section(o, "DESC", descs);
        section(o, "SCHM", schemas);
        section(o, "TEXT", texts);
    }

private:
    static int intern(QHash<QByteArray, int> &index, QVector<QByteArray> &list, const QByteArray &item)
    {
        const auto it = index.constFind(item);

        if (it != index.constEnd()) {
            return it.value();
        }

        const int id = list.size();

        list.append(item);
        index.insert(item, id);

        return id;
    }

    QHash<QByteArray, int> m_dictIndex;
    QVector<QByteArray> m_dicts;
    QHash<QByteArray, int> m_descIndex;
    QVector<QByteArray> m_descs;
    QHash<QByteArray, int> m_schemaIndex;
    QVector<QByteArray> m_schemas;
    QHash<const TextTable *, int> m_textIndex;
    QVector<std::shared_ptr<const TextTable>> m_texts; // держит таблицы до записи
};

void writeClock(Out &o, const DeviceClock::State &c)
{
    o.var(static_cast<quint64>(c.segments.size()));

    for (const ClockSegment &s : c.segments) {
        writeSegment(o, s);
    }

    o.var(c.generation);
    o.var(c.nextEpoch);
    o.svar(c.lastPc);
    o.svar(c.lastDev);
    o.svar(c.curDev);
    o.svar(c.track);
    o.svar(c.windowStart);
    o.svar(c.windowMin);
    o.u8(c.suspect ? 1 : 0);
    o.svar(c.suspectSegment);
    o.svar(c.suspectPc);
    o.svar(c.suspectMinOffset);
}

DeviceClock::State readClock(In &in)
{
    DeviceClock::State c;
    const int segments = in.count(6);

    for (int i = 0; i < segments && in.ok(); i++) {
        c.segments.append(readSegment(in));
    }

    c.generation = static_cast<quint32>(in.var());
    c.nextEpoch = static_cast<quint32>(in.var());
    c.lastPc = in.svar();
    c.lastDev = in.svar();
    c.curDev = in.svar();
    c.track = in.svar();
    c.windowStart = in.svar();
    c.windowMin = in.svar();
    c.suspect = in.u8() != 0;
    c.suspectSegment = static_cast<int>(in.svar());
    c.suspectPc = in.svar();
    c.suspectMinOffset = in.svar();

    return c;
}

/*
 * Состояние контрольной точки. Имена устройств, групп и сигналов - из STRC
 * (первые D, G, S): реестр только растёт, а имена не меняются.
 *   var D, var G, var S
 *   устройство: var пакеты, потери, повторы, без схемы; u32 хеш схемы, u8 есть
 *     схема; часы: var K сегментов (svar начала и концы ПК и устройства, svar
 *     сдвиг, var эпоха), var поколение, var следующая эпоха, svar последний
 *     приём, наибольшее и текущее время устройства, слежение, начало и минимум
 *     окна подстройки, u8 подозрение, svar подозрительный сегмент, его время и
 *     наименьший сдвиг
 *   группа: var число записей
 *   сигнал: var описание, svar таблица строк, var строк в ней; u8 есть
 *     последний отсчёт; svar (последний приём по ПК - время точки), svar
 *     (последний приём по устройству - по ПК); если отсчёт есть - svar (приём по
 *     ПК - время отсчёта по ПК), svar (приём по устройству - время отсчёта по
 *     устройству), svar значение, var поколение; var принято, var сохранено
 *   var выброшено из истории
 *   конвейер: var датаграммы, binary, unknown, bad, held, noSchema, badSchema;
 *     var потоков; у каждого u64 ключ, svar устройство, u8 флаги (1 - есть схема,
 *     2 - есть последний номер), svar схема, str имя, сборка схемы (u32 хеш, var
 *     частей, у каждой u8 есть и bytes, var отвергнуто), var записей (u8 номер,
 *     svar группа, var полей, у поля var номер в схеме и var сигнал), var данные
 *     без схемы, var придержанных (bytes сообщение, svar время приёма, u8 учтено
 *     часами, svar время устройства, var поколение, u8 перезапуск), u16 последний
 *     номер, var последних сообщений и у каждого svar прибавка к предыдущему (от 0)
 *   var владельцев имён: str имя, u64 ключ потока
 */
QByteArray writeState(const Registry::State &reg, const Ingest::State &ing, const TimeUs refUs, StateTables &tables)
{
    Out o;

    o.var(static_cast<quint64>(reg.deviceList.size()));
    o.var(static_cast<quint64>(reg.groupList.size()));
    o.var(static_cast<quint64>(reg.signalList.size()));

    for (const Registry::State::Device &d : reg.deviceList) {
        o.var(d.stats.packets);
        o.var(d.stats.lostPackets);
        o.var(d.stats.duplicates);
        o.var(d.stats.undecoded);
        o.u32(d.stats.schemaHash);
        o.u8(d.stats.hasSchema ? 1 : 0);
        writeClock(o, d.clock);
    }

    for (const Registry::State::Group &g : reg.groupList) {
        o.var(g.records);
    }

    for (const Registry::State::Signal &s : reg.signalList) {
        o.var(static_cast<quint64>(tables.desc(s.desc)));
        o.svar(tables.texts(s.texts));
        o.var(static_cast<quint64>(qMax(0, s.textCount)));
        /* Времена - разностями: от времени точки, друг от друга; так они короче и лучше сжимаются. */
        o.u8(s.tail.hasLast ? 1 : 0);
        o.svar(s.tail.lastSeenPc - refUs);
        o.svar(s.tail.lastSeenDev - s.tail.lastSeenPc);

        if (s.tail.hasLast) {
            o.svar(s.tail.lastSeenPc - s.tail.pc);
            o.svar(s.tail.lastSeenDev - s.tail.dev);
            o.svar(s.tail.value);
            o.var(s.tail.generation);
        }

        o.var(s.tail.received);
        o.var(s.tail.stored);
    }

    o.var(reg.historyTrimmed);

    const Ingest::Totals &t = ing.totals;

    o.var(t.datagrams);
    o.var(t.binary);
    o.var(t.unknown);
    o.var(t.bad);
    o.var(t.held);
    o.var(t.noSchema);
    o.var(t.badSchema);
    o.var(static_cast<quint64>(ing.streams.size()));

    for (const Ingest::State::Stream &s : ing.streams) {
        o.u64(s.key);
        o.svar(s.device);
        o.u8(static_cast<quint8>((s.hasSchema ? 1 : 0) | (s.haveLast ? 2 : 0)));
        o.svar(tables.schema(s.schema));
        o.str(s.name);
        o.u32(s.assembler.hash);
        o.var(static_cast<quint64>(s.assembler.chunks.size()));

        for (size_t i = 0; i < s.assembler.chunks.size(); i++) {
            const std::vector<uint8_t> &chunk = s.assembler.chunks[i];

            o.u8((i < s.assembler.have.size() && s.assembler.have[i]) ? 1 : 0);
            o.bytes(reinterpret_cast<const char *>(chunk.data()), static_cast<int>(chunk.size()));
        }

        o.var(s.assembler.rejected);
        o.var(static_cast<quint64>(s.records.size()));

        for (const Ingest::State::Record &r : s.records) {
            o.u8(r.id);
            o.svar(r.group);
            o.var(static_cast<quint64>(r.fields.size()));

            for (const Ingest::State::Field &f : r.fields) {
                o.var(static_cast<quint64>(f.field));
                o.var(static_cast<quint64>(f.signal));
            }
        }

        o.var(s.undecoded);
        o.var(static_cast<quint64>(s.held.size()));

        for (const Ingest::State::Held &h : s.held) {
            o.bytes(h.payload);
            o.svar(h.pc);
            o.u8(h.clocked ? 1 : 0);
            o.svar(h.stamp.dev);
            o.var(h.stamp.generation);
            o.u8(h.stamp.restarted ? 1 : 0);
        }

        o.u16(s.lastSeq);
        o.var(static_cast<quint64>(s.recent.size()));

        quint64 prevKey = 0;

        for (const quint64 key : s.recent) {
            o.svar(static_cast<qint64>(key - prevKey));
            prevKey = key;
        }
    }

    o.var(static_cast<quint64>(ing.nameOwners.size()));

    for (const auto &owner : ing.nameOwners) {
        o.str(owner.first);
        o.u64(owner.second);
    }

    return o.data;
}

/* Время блока на оси захвата (от baseMonoUs). */
TimeUs blockTimeOnAxis(const CapturePart &part, const TimeUs baseMonoUs, const TimeUs pcUs)
{
    return partTimeOnAxis(part, baseMonoUs, pcUs) - baseMonoUs;
}

/*
 * Строитель индекса: проходит часть блоками через свой реестр и конвейер,
 * снимает контрольные точки и копит сводку.
 */
class IndexBuilder
{
public:
    IndexBuilder(const PartIndexOptions &options, Registry *registry) : m_options(options), m_registry(registry) {}

    /* Значения и счётчики на начало части. */
    void begin()
    {
        for (int i = 0; i < m_registry->signalCount(); i++) {
            const SignalSeries &series = m_registry->signal(i).series;

            m_initial.append({!series.isEmpty(), series.isEmpty() ? 0 : series.lastValue()});
            m_prevStored.append(series.stored());

            /* История строителю не нужна: последний отсчёт держит текущее значение. */
            if (series.size() > 1) {
                m_registry->signal(i).series.dropOldest(static_cast<size_t>(series.size() - 1));
            }
        }

        for (int i = 0; i < m_registry->deviceCount(); i++) {
            m_prevStats.append(m_registry->device(i).stats);
        }
    }

    void checkpoint(const int block, const TimeUs timeUs, const Ingest &ingest)
    {
        PartCheckpoint cp;

        cp.block = block;
        cp.timeUs = timeUs;
        m_checkpoints.append(cp);
        m_blobOffsets.append(m_states.size());

        const QByteArray blob = writeState(m_registry->saveState(), ingest.saveState(), timeUs, m_tables);

        m_blobSizes.append(blob.size());
        m_states.append(blob);
    }

    /* После разбора пачки датаграмм интервала bucket: смены сигналов и счётчики устройств. */
    void afterRun(const qint64 bucket)
    {
        const int signalCount = m_registry->signalCount();

        while (m_prevStored.size() < signalCount) {
            m_prevStored.append(0);
        }

        for (int i = 0; i < signalCount; i++) {
            SignalInfo &signal = m_registry->signal(i);
            SignalSeries &series = signal.series;
            const quint64 stored = series.stored();
            const quint64 prev = m_prevStored[i];

            if (stored == prev) {
                continue;
            }

            /* Сохранённых стало меньше: смена вида сигнала стёрла его историю. */
            const quint64 fresh = (stored >= prev) ? stored - prev : stored;
            const int count = static_cast<int>(qMin<quint64>(fresh, static_cast<quint64>(series.size())));
            const bool range = signal.kind != ValueKind::Text;

            for (int k = series.size() - count; k < series.size(); k++) {
                SigAcc &acc = m_sig[floorDiv(series.pcAt(k), m_options.bucketUs)][i];
                const qint64 value = series.valueAt(k);

                if (acc.changes == 0 || !range) {
                    acc.min = acc.max = value;
                } else {
                    acc.min = qMin(acc.min, value);
                    acc.max = qMax(acc.max, value);
                }

                acc.range = range;
                acc.last = value;
                acc.changes++;
            }

            m_prevStored[i] = stored;

            if (series.size() > 1) {
                series.dropOldest(static_cast<size_t>(series.size() - 1));
            }
        }

        const int deviceCount = m_registry->deviceCount();

        while (m_prevStats.size() < deviceCount) {
            m_prevStats.append(DeviceStats());
        }

        for (int i = 0; i < deviceCount; i++) {
            const DeviceStats &now = m_registry->device(i).stats;
            DeviceStats &prev = m_prevStats[i];

            if (now == prev) {
                continue;
            }

            DeviceBucket &acc = m_dev[bucket][i];

            acc.packets += now.packets - prev.packets;
            acc.lostPackets += now.lostPackets - prev.lostPackets;
            acc.duplicates += now.duplicates - prev.duplicates;
            acc.undecoded += now.undecoded - prev.undecoded;
            prev = now;
        }
    }

    /* Разделы индекса (в порядке формата). */
    QByteArray payload(const TimeUs endUs) const
    {
        Out strc;

        strc.var(static_cast<quint64>(m_registry->deviceCount()));

        for (int i = 0; i < m_registry->deviceCount(); i++) {
            strc.str(m_registry->device(i).name);
            strc.str(m_registry->device(i).origin);
        }

        strc.var(static_cast<quint64>(m_registry->groupCount()));

        for (int i = 0; i < m_registry->groupCount(); i++) {
            strc.var(static_cast<quint64>(m_registry->group(i).device));
            strc.str(m_registry->group(i).name);
        }

        strc.var(static_cast<quint64>(m_registry->signalCount()));

        for (int i = 0; i < m_registry->signalCount(); i++) {
            const SignalInfo &s = m_registry->signal(i);
            SignalDesc desc;

            desc.kind = s.kind;
            desc.bitWidth = s.bitWidth;
            desc.dict = s.dict;
            desc.unit = s.unit;
            desc.scale = s.scale;
            desc.offset = s.offset;
            desc.format = s.format;

            strc.var(static_cast<quint64>(s.group));
            strc.str(s.name);
            strc.var(static_cast<quint64>(m_tables.desc(desc)));
            strc.svar(m_tables.texts(s.texts));
        }

        Out ckpt;

        ckpt.var(static_cast<quint64>(m_checkpoints.size()));

        for (int i = 0; i < m_checkpoints.size(); i++) {
            ckpt.var(static_cast<quint64>(m_checkpoints[i].block));
            ckpt.svar(m_checkpoints[i].timeUs);
            ckpt.var(static_cast<quint64>(m_blobOffsets[i]));
            ckpt.var(static_cast<quint64>(m_blobSizes[i]));
        }

        Out stat;

        stat.raw(m_states);

        /* Интервалы - от начала части (или раньше, если есть отсчёты раньше) до последних данных. */
        qint64 first = 0;
        qint64 last = floorDiv(qMax<TimeUs>(0, endUs), m_options.bucketUs);

        if (!m_sig.empty()) {
            first = qMin(first, m_sig.begin()->first);
            last = qMax(last, m_sig.rbegin()->first);
        }

        if (!m_dev.empty()) {
            first = qMin(first, m_dev.begin()->first);
            last = qMax(last, m_dev.rbegin()->first);
        }

        Out sums;

        sums.svar(first);
        sums.var(static_cast<quint64>(last - first + 1));
        sums.var(static_cast<quint64>(m_initial.size()));

        for (const auto &v : m_initial) {
            sums.u8(v.first ? 1 : 0);
            sums.svar(v.second);
        }

        for (qint64 b = first; b <= last; b++) {
            const auto sig = m_sig.find(b);
            const auto dev = m_dev.find(b);

            if (sig == m_sig.end()) {
                sums.var(0);
            } else {
                int prev = -1;

                sums.var(static_cast<quint64>(sig->second.size()));

                for (auto it = sig->second.constBegin(); it != sig->second.constEnd(); ++it) {
                    const SigAcc &acc = it.value();

                    sums.var(static_cast<quint64>(it.key() - prev - 1));
                    sums.var((quint64(acc.changes) << 1) | (acc.range ? 1 : 0));
                    sums.svar(acc.last);

                    if (acc.range) {
                        sums.svar(acc.min - acc.last);
                        sums.svar(acc.max - acc.last);
                    }

                    prev = it.key();
                }
            }

            if (dev == m_dev.end()) {
                sums.var(0);
            } else {
                int prev = -1;

                sums.var(static_cast<quint64>(dev->second.size()));

                for (auto it = dev->second.constBegin(); it != dev->second.constEnd(); ++it) {
                    sums.var(static_cast<quint64>(it.key() - prev - 1));
                    sums.var(it.value().packets);
                    sums.var(it.value().lostPackets);
                    sums.var(it.value().duplicates);
                    sums.var(it.value().undecoded);
                    prev = it.key();
                }
            }
        }

        Out segs;

        segs.var(static_cast<quint64>(m_registry->deviceCount()));

        for (int i = 0; i < m_registry->deviceCount(); i++) {
            const QVector<ClockSegment> &all = m_registry->device(i).clock.segments();
            QVector<ClockSegment> inPart;

            /* Сегменты, кончившиеся до начала части (хвост предыдущей), к ней не относятся. */
            for (int k = 0; k < all.size(); k++) {
                if (all[k].endPc >= 0 || (k + 1 < all.size() && all[k + 1].endPc >= 0)) {
                    inPart.append(all[k]);
                }
            }

            segs.var(static_cast<quint64>(inPart.size()));

            for (const ClockSegment &s : inPart) {
                writeSegment(segs, s);
            }
        }

        /* Таблицы пополнились и описаниями из STRC: пишутся последними, но разделами впереди. */
        Out head;

        m_tables.write(head);

        Out out;

        out.raw(head.data);
        section(out, "STRC", strc);
        section(out, "CKPT", ckpt);
        section(out, "STAT", stat);
        section(out, "SUMS", sums);
        section(out, "SEGS", segs);

        return out.data;
    }

    const QVector<PartCheckpoint> &checkpoints() const { return m_checkpoints; }

private:
    struct SigAcc {
        quint32 changes = 0;
        bool range = false;
        qint64 min = 0;
        qint64 max = 0;
        qint64 last = 0;
    };

    PartIndexOptions m_options;
    Registry *m_registry;
    mutable StateTables m_tables;
    QVector<PartCheckpoint> m_checkpoints;
    QVector<int> m_blobOffsets;
    QVector<int> m_blobSizes;
    QByteArray m_states;
    QVector<QPair<bool, qint64>> m_initial;
    QVector<quint64> m_prevStored;
    QVector<DeviceStats> m_prevStats;
    std::map<qint64, QMap<int, SigAcc>> m_sig;
    std::map<qint64, QMap<int, DeviceBucket>> m_dev;
};

} // namespace

/* ---------------------------------------------------------------- опознание части */

bool readPartIdentity(const QString &path, PartIdentity *out, QString *error)
{
    RecordHeader header;

    if (!RecordReader::readHeader(path, &header, error)) {
        return false;
    }

    QFile file(path);

    if (!file.open(QIODevice::ReadOnly)) {
        setError(error, file.errorString());
        return false;
    }

    PartIdentity id;

    id.fileName = QFileInfo(path).fileName();
    id.size = file.size();
    id.version = header.version;
    id.startWallMs = header.startWallMs;
    id.startMonoUs = header.startMonoUs;

    if (header.version != 2) {
        *out = id;
        return true;
    }

    /* Закрытый файл: концовка "место оглавления, UMRECEND", перед ней - CRC32 оглавления. */
    constexpr int kTail = 4 + 16;
    constexpr int kFileHeader = 32;
    constexpr int kIndexFixed = 12;
    constexpr int kIndexEntry = 36;

    if (id.size >= kFileHeader + kIndexFixed + 16 && file.seek(id.size - kTail)) {
        const QByteArray tail = file.read(kTail);

        if (tail.size() == kTail && std::memcmp(tail.constData() + 12, "UMRECEND", 8) == 0) {
            const qint64 indexOffset = qFromLittleEndian<qint64>(tail.constData() + 4);
            const qint64 entries = id.size - 16 - indexOffset - kIndexFixed;

            if (indexOffset >= kFileHeader && entries >= 0 && entries % kIndexEntry == 0) {
                id.closed = true;
                id.blocks = static_cast<quint32>(entries / kIndexEntry);
                id.tailCrc = qFromLittleEndian<quint32>(tail.constData());
            }
        }
    }

    if (!id.closed) {
        /* Оборванный файл: блоки находятся проходом по заголовкам, сумма - по ним. */
        RecordReader reader;

        if (!reader.open(path, error)) {
            return false;
        }

        Out table;

        for (const RecordBlock &b : reader.blocks()) {
            table.i64(b.offset);
            table.u32(b.storedBytes);
            table.u32(b.rawBytes);
            table.u32(b.records);
            table.i64(b.firstUs);
            table.i64(b.lastUs);
        }

        id.blocks = static_cast<quint32>(reader.blocks().size());
        id.tailCrc = recordCrc32(table.data.constData(), table.data.size());
    }

    *out = id;

    return true;
}

/* ---------------------------------------------------------------- PartIndex */

PartIndex::PartIndex() = default;

PartIndex::~PartIndex() = default;

QString PartIndex::pathFor(const QString &partPath)
{
    return partPath + QStringLiteral(".umidx");
}

void PartIndex::clear()
{
    m_loaded = false;
    m_headerOnly = false;
    m_part = PartIdentity();
    m_hasPredecessor = false;
    m_predecessor = PartIdentity();
    m_predecessorCrc = 0;
    m_predecessorDelta = 0;
    m_checkpointUs = 0;
    m_bucketUs = 0;
    m_decodedBlocks = 0;
    m_damaged = false;
    m_contentCrc = 0;
    m_rawSize = 0;
    m_storedSize = 0;
    m_dicts.clear();
    m_descs.clear();
    m_schemas.clear();
    m_texts.clear();
    m_devices.clear();
    m_groups.clear();
    m_signals.clear();
    m_signalByPath.clear();
    m_checkpoints.clear();
    m_blobs.clear();
    m_states.clear();
    m_firstBucket = 0;
    m_buckets.clear();
    m_initial.clear();
    m_segments.clear();
}

bool PartIndex::parseHeader(const QByteArray &data, int *size, QString *error)
{
    const QString bad = QStringLiteral("файл индекса испорчен");

    if (data.size() < kMagicSize + 4 || std::memcmp(data.constData(), kMagic, kMagicSize) != 0) {
        setError(error, QStringLiteral("это не индекс части захвата"));
        return false;
    }

    const quint32 bodySize = qFromLittleEndian<quint32>(data.constData() + kMagicSize);

    if (bodySize > quint32(kMaxHeader) || data.size() < kMagicSize + 4 + static_cast<int>(bodySize) + 4) {
        setError(error, bad);
        return false;
    }

    const int headerSize = kMagicSize + 4 + static_cast<int>(bodySize);

    if (qFromLittleEndian<quint32>(data.constData() + headerSize) != recordCrc32(data.constData(), headerSize)) {
        setError(error, bad);
        return false;
    }

    In in(data.constData() + kMagicSize + 4, static_cast<int>(bodySize));

    m_part = readIdentity(in);
    m_hasPredecessor = in.u8() != 0;

    if (m_hasPredecessor) {
        m_predecessor = readIdentity(in);
        m_predecessorCrc = in.u32();
        m_predecessorDelta = in.i64();
    }

    m_checkpointUs = in.i64();
    m_bucketUs = in.i64();
    m_decodedBlocks = static_cast<int>(in.u32());
    m_damaged = in.u8() != 0;
    m_contentCrc = in.u32();
    m_rawSize = in.u32();
    m_storedSize = in.u32();

    if (!in.ok() || m_bucketUs <= 0 || m_checkpointUs <= 0) {
        setError(error, bad);
        return false;
    }

    *size = headerSize + 4;

    return true;
}

bool PartIndex::load(const QString &indexPath, QString *error, const bool headerOnly)
{
    clear();

    QFile file(indexPath);

    if (!file.open(QIODevice::ReadOnly)) {
        setError(error, file.errorString());
        return false;
    }

    if (file.size() > kMaxIndexFile) {
        setError(error, QStringLiteral("файл индекса слишком велик"));
        return false;
    }

    /* Индекс невелик (сотни КБ на час): читается целиком, и суммы проверяются и при headerOnly. */
    QByteArray data = file.read(file.size());
    int headerSize = 0;

    if (!parseHeader(data, &headerSize, error)) {
        clear();
        return false;
    }

    const QString bad = QStringLiteral("файл индекса испорчен");

    if (data.size() != headerSize + static_cast<int>(m_storedSize) + 4) {
        setError(error, bad);
        clear();
        return false;
    }

    const char *stored = data.constData() + headerSize;

    if (qFromLittleEndian<quint32>(stored + m_storedSize) != recordCrc32(stored, m_storedSize)) {
        setError(error, bad);
        clear();
        return false;
    }

    if (headerOnly) {
        m_loaded = true;
        m_headerOnly = true;
        return true;
    }

    const QByteArray raw = qUncompress(reinterpret_cast<const uchar *>(stored), static_cast<int>(m_storedSize));

    data.clear();

    if (raw.size() != static_cast<int>(m_rawSize) || recordCrc32(raw.constData(), raw.size()) != m_contentCrc
        || !parsePayload(raw)) {
        setError(error, bad);
        clear();
        return false;
    }

    m_loaded = true;

    return true;
}

bool PartIndex::parsePayload(const QByteArray &raw)
{
    QHash<QByteArray, QByteArray> sections;
    In all(raw);

    while (all.ok() && !all.atEnd()) {
        if (all.left() < kTagSize + 4) {
            all.fail();
            break;
        }

        const QByteArray tag(all.pos(), kTagSize);

        all.skip(kTagSize);

        const quint32 size = all.u32();

        if (size > static_cast<quint32>(all.left())) {
            all.fail();
            break;
        }

        sections.insert(tag, QByteArray(all.pos(), static_cast<int>(size)));
        all.skip(static_cast<int>(size));
    }

    if (!all.ok()) {
        return false;
    }

    /* Словари и описания. */
    {
        In in(sections.value("DICT"));
        const int n = in.count();

        for (int i = 0; i < n && in.ok(); i++) {
            auto dict = std::make_shared<EnumDict>();
            const int m = in.count(2);

            for (int k = 0; k < m && in.ok(); k++) {
                const qint64 value = in.svar();

                dict->names.insert(value, in.str());
            }

            m_dicts.append(dict);
        }

        if (!in.ok()) {
            return false;
        }
    }

    {
        In in(sections.value("DESC"));
        const int n = in.count(20);

        for (int i = 0; i < n && in.ok(); i++) {
            SignalDesc d;
            const quint8 kind = in.u8();

            d.bitWidth = static_cast<int>(in.var());

            const int dict = in.index(m_dicts.size());

            d.unit = in.str();
            d.scale = in.f64();
            d.offset = in.f64();

            const quint8 format = in.u8();

            if (kind > static_cast<quint8>(ValueKind::Text) || format > static_cast<quint8>(NumberFormat::Bin)) {
                return false;
            }

            d.kind = static_cast<ValueKind>(kind);
            d.format = static_cast<NumberFormat>(format);
            d.dict = (dict >= 0) ? m_dicts[dict] : EnumDictPtr();
            m_descs.append(d);
        }

        if (!in.ok()) {
            return false;
        }
    }

    {
        In in(sections.value("SCHM"));
        const int n = in.count();

        for (int i = 0; i < n && in.ok(); i++) {
            m_schemas.append(in.bytes());
        }

        if (!in.ok()) {
            return false;
        }
    }

    {
        In in(sections.value("TEXT"));
        const int n = in.count();

        for (int i = 0; i < n && in.ok(); i++) {
            auto table = std::make_shared<TextTable>();
            const int m = in.count();

            for (int k = 0; k < m && in.ok(); k++) {
                table->intern(in.str());
            }

            m_texts.append(table);
        }

        if (!in.ok()) {
            return false;
        }
    }

    {
        In in(sections.value("STRC"));
        const int devices = in.count(2);

        for (int i = 0; i < devices && in.ok(); i++) {
            DeviceName d;

            d.name = in.str();
            d.origin = in.str();
            m_devices.append(d);
        }

        const int groups = in.count(2);

        for (int i = 0; i < groups && in.ok(); i++) {
            GroupName g;

            g.device = static_cast<int>(in.var());
            g.name = in.str();

            if (g.device < 0 || g.device >= m_devices.size()) {
                return false;
            }

            m_groups.append(g);
        }

        const int signalCount = in.count(3);

        for (int i = 0; i < signalCount && in.ok(); i++) {
            SignalName s;

            s.group = static_cast<int>(in.var());
            s.name = in.str();
            s.desc = static_cast<int>(in.var());
            s.texts = in.index(m_texts.size());

            if (s.group < 0 || s.group >= m_groups.size() || s.desc < 0 || s.desc >= m_descs.size()) {
                return false;
            }

            m_signals.append(s);
        }

        if (!in.ok()) {
            return false;
        }
    }

    {
        In in(sections.value("CKPT"));
        const int n = in.count(4);

        for (int i = 0; i < n && in.ok(); i++) {
            PartCheckpoint cp;
            Blob blob;

            cp.block = static_cast<int>(in.var());
            cp.timeUs = in.svar();
            blob.offset = static_cast<int>(in.var());
            blob.size = static_cast<int>(in.var());
            m_checkpoints.append(cp);
            m_blobs.append(blob);
        }

        if (!in.ok() || m_checkpoints.isEmpty()) {
            return false;
        }
    }

    m_states = sections.value("STAT");

    for (const Blob &b : qAsConst(m_blobs)) {
        if (b.offset < 0 || b.size < 0 || b.offset > m_states.size() - b.size) {
            return false;
        }
    }

    {
        In in(sections.value("SUMS"));

        m_firstBucket = in.svar();

        const int buckets = in.count(2);
        const int initial = in.count(2);

        for (int i = 0; i < initial && in.ok(); i++) {
            const bool known = in.u8() != 0;

            m_initial.append({known, in.svar()});
        }

        for (int b = 0; b < buckets && in.ok(); b++) {
            Bucket bucket;
            const int entries = in.count(3);
            int signal = -1;

            for (int k = 0; k < entries && in.ok(); k++) {
                Entry e;

                signal += static_cast<int>(in.var()) + 1;
                e.signal = signal;

                const quint64 head = in.var();

                e.changes = static_cast<quint32>(head >> 1);
                e.hasRange = (head & 1) != 0;
                e.last = in.svar();

                if (e.hasRange) {
                    e.min = e.last + in.svar();
                    e.max = e.last + in.svar();
                } else {
                    e.min = e.max = e.last;
                }

                bucket.entries.append(e);
            }

            const int devices = in.count(5);
            int device = -1;

            for (int k = 0; k < devices && in.ok(); k++) {
                DeviceEntry e;

                device += static_cast<int>(in.var()) + 1;
                e.device = device;
                e.counts.packets = in.var();
                e.counts.lostPackets = in.var();
                e.counts.duplicates = in.var();
                e.counts.undecoded = in.var();
                bucket.devices.append(e);
            }

            m_buckets.append(bucket);
        }

        if (!in.ok()) {
            return false;
        }
    }

    {
        In in(sections.value("SEGS"));
        const int devices = in.count();

        for (int i = 0; i < devices && in.ok(); i++) {
            QVector<ClockSegment> list;
            const int n = in.count(6);

            for (int k = 0; k < n && in.ok(); k++) {
                list.append(readSegment(in));
            }

            m_segments.append(list);
        }

        if (!in.ok()) {
            return false;
        }
    }

    for (int i = 0; i < m_signals.size(); i++) {
        m_signalByPath.insert(signalPath(i), i);
    }

    return true;
}

bool PartIndex::readState(const int checkpoint, Registry::State *reg, Ingest::State *ing, QString *error) const
{
    const QString bad = QStringLiteral("состояние контрольной точки испорчено");

    if (checkpoint < 0 || checkpoint >= m_blobs.size()) {
        setError(error, QStringLiteral("нет такой контрольной точки"));
        return false;
    }

    const Blob &blob = m_blobs[checkpoint];
    const TimeUs refUs = m_checkpoints[checkpoint].timeUs;
    In in(m_states.constData() + blob.offset, blob.size);
    const int devices = static_cast<int>(in.var());
    const int groups = static_cast<int>(in.var());
    const int signalCount = static_cast<int>(in.var());

    if (!in.ok() || devices < 0 || devices > m_devices.size() || groups < 0 || groups > m_groups.size()
        || signalCount < 0 || signalCount > m_signals.size()) {
        setError(error, bad);
        return false;
    }

    *reg = Registry::State();
    *ing = Ingest::State();

    for (int i = 0; i < devices && in.ok(); i++) {
        Registry::State::Device d;

        d.name = m_devices[i].name;
        d.origin = m_devices[i].origin;
        d.stats.packets = in.var();
        d.stats.lostPackets = in.var();
        d.stats.duplicates = in.var();
        d.stats.undecoded = in.var();
        d.stats.schemaHash = in.u32();
        d.stats.hasSchema = in.u8() != 0;
        d.clock = readClock(in);
        reg->deviceList.append(d);
    }

    for (int i = 0; i < groups && in.ok(); i++) {
        Registry::State::Group g;

        g.device = m_groups[i].device;
        g.name = m_groups[i].name;
        g.records = in.var();

        if (g.device >= devices) {
            setError(error, bad);
            return false;
        }

        reg->groupList.append(g);
    }

    for (int i = 0; i < signalCount && in.ok(); i++) {
        Registry::State::Signal s;
        const int desc = static_cast<int>(in.var());
        const int texts = in.index(m_texts.size());

        if (desc < 0 || desc >= m_descs.size()) {
            setError(error, bad);
            return false;
        }

        s.group = m_signals[i].group;
        s.name = m_signals[i].name;
        s.desc = m_descs[desc];
        s.texts = (texts >= 0) ? m_texts[texts] : std::shared_ptr<TextTable>();
        s.textCount = static_cast<int>(in.var());
        s.tail.hasLast = in.u8() != 0;
        s.tail.lastSeenPc = refUs + in.svar();
        s.tail.lastSeenDev = s.tail.lastSeenPc + in.svar();

        if (s.tail.hasLast) {
            s.tail.pc = s.tail.lastSeenPc - in.svar();
            s.tail.dev = s.tail.lastSeenDev - in.svar();
            s.tail.value = in.svar();
            s.tail.generation = static_cast<quint32>(in.var());
        }

        s.tail.received = in.var();
        s.tail.stored = in.var();
        if (s.group >= groups) {
            setError(error, bad);
            return false;
        }

        reg->signalList.append(s);
    }

    reg->historyTrimmed = in.var();

    Ingest::Totals &t = ing->totals;

    t.datagrams = in.var();
    t.binary = in.var();
    t.unknown = in.var();
    t.bad = in.var();
    t.held = in.var();
    t.noSchema = in.var();
    t.badSchema = in.var();

    const int streams = in.count(8);

    for (int i = 0; i < streams && in.ok(); i++) {
        Ingest::State::Stream s;

        s.key = in.u64();
        s.device = static_cast<int>(in.svar());

        const quint8 flags = in.u8();
        const int schema = in.index(m_schemas.size());

        s.hasSchema = (flags & 1) != 0;
        s.haveLast = (flags & 2) != 0;

        if (schema >= 0) {
            const QByteArray &body = m_schemas[schema];
            const auto *data = reinterpret_cast<const uint8_t *>(body.constData());

            if (!udiagrx::parseSchemaBody(data, static_cast<size_t>(body.size()), s.schema)) {
                setError(error, bad);
                return false;
            }

            s.schema.body.assign(data, data + body.size());
        }

        s.name = in.str();
        s.assembler.hash = in.u32();

        const int chunks = in.count();

        for (int k = 0; k < chunks && in.ok(); k++) {
            s.assembler.have.push_back(in.u8() != 0);

            const QByteArray chunk = in.bytes();

            s.assembler.chunks.emplace_back(chunk.constData(), chunk.constData() + chunk.size());
        }

        s.assembler.rejected = in.var();

        const int records = in.count(3);

        for (int k = 0; k < records && in.ok(); k++) {
            Ingest::State::Record r;

            r.id = in.u8();
            r.group = static_cast<int>(in.svar());

            const int fields = in.count(2);

            for (int f = 0; f < fields && in.ok(); f++) {
                Ingest::State::Field field;

                field.field = static_cast<int>(in.var());
                field.signal = static_cast<int>(in.var());

                if (field.signal < 0 || field.signal >= signalCount || field.field < 0
                    || field.field >= static_cast<int>(s.schema.fields.size())) {
                    setError(error, bad);
                    return false;
                }

                r.fields.append(field);
            }

            if (r.group < 0 || r.group >= groups) {
                setError(error, bad);
                return false;
            }

            s.records.append(r);
        }

        s.undecoded = in.var();

        const int held = in.count(6);

        for (int k = 0; k < held && in.ok(); k++) {
            Ingest::State::Held h;

            h.payload = in.bytes();
            h.pc = in.svar();
            h.clocked = in.u8() != 0;
            h.stamp.dev = in.svar();
            h.stamp.generation = static_cast<quint32>(in.var());
            h.stamp.restarted = in.u8() != 0;
            s.held.append(h);
        }

        s.lastSeq = in.u16();

        const int recent = in.count(1);
        quint64 prevKey = 0;

        for (int k = 0; k < recent && in.ok(); k++) {
            prevKey += static_cast<quint64>(in.svar());
            s.recent.append(prevKey);
        }

        if (s.device < -1 || s.device >= devices || s.recent.size() > 64) {
            setError(error, bad);
            return false;
        }

        ing->streams.append(s);
    }

    const int owners = in.count(9);

    for (int i = 0; i < owners && in.ok(); i++) {
        const QString name = in.str();

        ing->nameOwners.append({name, in.u64()});
    }

    if (!in.ok() || !in.atEnd()) {
        setError(error, bad);
        return false;
    }

    return true;
}

int PartIndex::checkpointAt(const TimeUs partTimeUs) const
{
    int found = 0;

    for (int i = 0; i < m_checkpoints.size(); i++) {
        if (m_checkpoints[i].timeUs <= partTimeUs) {
            found = i;
        }
    }

    return found;
}

bool PartIndex::restore(const int checkpoint, Registry *registry, Ingest *ingest, const TimeUs shiftUs,
                        QString *error) const
{
    if (!hasData()) {
        setError(error, QStringLiteral("индекс не загружен"));
        return false;
    }

    Registry::State reg;
    Ingest::State ing;

    if (!readState(checkpoint, &reg, &ing, error)) {
        return false;
    }

    if (shiftUs != 0) {
        reg.shift(shiftUs);
        ing.shift(shiftUs);
    }

    registry->restoreState(reg);
    ingest->restoreState(ing);

    return true;
}

QString PartIndex::deviceName(const int device) const
{
    return (device >= 0 && device < m_devices.size()) ? m_devices[device].name : QString();
}

QString PartIndex::signalPath(const int signal) const
{
    if (signal < 0 || signal >= m_signals.size()) {
        return QString();
    }

    const SignalName &s = m_signals[signal];

    if (s.group < 0 || s.group >= m_groups.size()) {
        return s.name;
    }

    const GroupName &g = m_groups[s.group];

    return deviceName(g.device) + QLatin1Char('/') + g.name + QLatin1Char('/') + s.name;
}

ValueKind PartIndex::signalKind(const int signal) const
{
    return (signal >= 0 && signal < m_signals.size()) ? m_descs[m_signals[signal].desc].kind : ValueKind::Unsigned;
}

int PartIndex::signalDevice(const int signal) const
{
    if (signal < 0 || signal >= m_signals.size()) {
        return -1;
    }

    const int group = m_signals[signal].group;

    return (group >= 0 && group < m_groups.size()) ? m_groups[group].device : -1;
}

QString PartIndex::text(const int signal, const qint64 id) const
{
    if (signal < 0 || signal >= m_signals.size() || m_signals[signal].texts < 0) {
        return QStringLiteral("…");
    }

    return m_texts[m_signals[signal].texts]->at(id);
}

QString PartIndex::deviceOrigin(const int device) const
{
    return (device >= 0 && device < m_devices.size()) ? m_devices[device].origin : QString();
}

SignalDesc PartIndex::signalDesc(const int signal) const
{
    return (signal >= 0 && signal < m_signals.size()) ? m_descs[m_signals[signal].desc] : SignalDesc();
}

std::shared_ptr<const TextTable> PartIndex::textTable(const int signal) const
{
    if (signal < 0 || signal >= m_signals.size() || m_signals[signal].texts < 0) {
        return nullptr;
    }

    return m_texts[m_signals[signal].texts];
}

bool PartIndex::initialValue(const int signal, qint64 *value) const
{
    if (signal < 0 || signal >= m_initial.size() || !m_initial[signal].first) {
        return false;
    }

    if (value) {
        *value = m_initial[signal].second;
    }

    return true;
}

QVector<SignalBucket> PartIndex::signalBuckets(const int signal, const TimeUs fromUs, const TimeUs toUs) const
{
    QVector<SignalBucket> out;

    if (signal < 0 || signal >= m_signals.size()) {
        return out;
    }

    bool known = signal < m_initial.size() && m_initial[signal].first;
    qint64 last = (signal < m_initial.size()) ? m_initial[signal].second : 0;

    for (int b = 0; b < m_buckets.size(); b++) {
        const qint64 number = m_firstBucket + b;
        const QVector<Entry> &entries = m_buckets[b].entries;
        const auto it = std::lower_bound(entries.begin(), entries.end(), signal,
                                         [](const Entry &e, const int id) { return e.signal < id; });
        SignalBucket out1;

        out1.bucket = number;

        if (it != entries.end() && it->signal == signal) {
            known = true;
            last = it->last;
            out1.changes = it->changes;
            out1.hasRange = it->hasRange;
            out1.min = it->min;
            out1.max = it->max;
        }

        out1.known = known;
        out1.last = last;

        const TimeUs start = number * m_bucketUs;

        if (start < toUs && start + m_bucketUs > fromUs) {
            out.append(out1);
        }
    }

    return out;
}

QVector<DeviceBucket> PartIndex::deviceBuckets(const int device, const TimeUs fromUs, const TimeUs toUs) const
{
    QVector<DeviceBucket> out;

    if (device < 0 || device >= m_devices.size()) {
        return out;
    }

    for (int b = 0; b < m_buckets.size(); b++) {
        const qint64 number = m_firstBucket + b;
        const TimeUs start = number * m_bucketUs;

        if (start >= toUs || start + m_bucketUs <= fromUs) {
            continue;
        }

        DeviceBucket counts;

        for (const DeviceEntry &e : m_buckets[b].devices) {
            if (e.device == device) {
                counts = e.counts;
            }
        }

        counts.bucket = number;
        out.append(counts);
    }

    return out;
}

QVector<ClockSegment> PartIndex::deviceSegments(const int device) const
{
    QVector<ClockSegment> out;

    if (device < 0 || device >= m_segments.size()) {
        return out;
    }

    for (const ClockSegment &s : m_segments[device]) {
        if (s.endPc >= 0) {
            out.append(s);
        }
    }

    return out;
}

QVector<TimeUs> PartIndex::deviceRestarts(const int device) const
{
    QVector<TimeUs> out;

    if (device < 0 || device >= m_segments.size()) {
        return out;
    }

    const QVector<ClockSegment> &list = m_segments[device];

    for (int i = 1; i < list.size(); i++) {
        if (list[i].epoch != list[i - 1].epoch && list[i].startPc >= 0) {
            out.append(list[i].startPc);
        }
    }

    return out;
}

/* ---------------------------------------------------------------- построение */

bool buildPartIndex(const QString &path, const PartIndex *predecessor, const TimeUs deltaUs,
                    const PartIndexOptions &options, const QString &indexPath, const IndexProgress &progress,
                    QString *error)
{
    const QString target = indexPath.isEmpty() ? PartIndex::pathFor(path) : indexPath;
    PartIdentity id;

    if (options.checkpointUs <= 0 || options.bucketUs <= 0) {
        setError(error, QStringLiteral("период контрольных точек и интервал сводки должны быть больше нуля"));
        return false;
    }

    if (!readPartIdentity(path, &id, error)) {
        return false;
    }

    if (id.version != 2) {
        setError(error, QStringLiteral("%1: индекс строится только для UMREC2").arg(id.fileName));
        return false;
    }

    if (predecessor && !predecessor->hasData()) {
        setError(error, QStringLiteral("индекс предыдущей части не загружен"));
        return false;
    }

    RecordReader reader;

    if (!reader.open(path, error)) {
        return false;
    }

    Registry registry;
    Ingest ingest(&registry);

    registry.setHistoryBudget(std::numeric_limits<quint64>::max());

    if (predecessor) {
        if (!predecessor->restore(predecessor->checkpoints().size() - 1, &registry, &ingest, -deltaUs, error)) {
            return false;
        }
    } else {
        registry.reset();
        ingest.reset(false);
    }

    const TimeUs start = reader.startMonoUs();
    const QVector<RecordBlock> blocks = reader.blocks();
    IndexBuilder builder(options, &registry);
    QVector<Datagram> block;
    QVector<Datagram> run;
    TimeUs lastCheckpoint = 0;
    TimeUs end = 0;
    int decoded = 0;
    bool damaged = false;

    ingest.setOrigin(start);
    builder.begin();

    for (int i = 0; i < blocks.size(); i++) {
        const TimeUs t = blocks[i].firstUs - start;

        if (i == 0) {
            builder.checkpoint(0, 0, ingest);
        } else if (t - lastCheckpoint >= options.checkpointUs) {
            builder.checkpoint(i, t, ingest);
            lastCheckpoint = t;
        }

        if (!reader.readBlock(i, &block)) {
            damaged = true;
            break;
        }

        /* Пачки по интервалам сводки: счётчики устройств относятся к интервалу датаграмм. */
        for (int a = 0; a < block.size();) {
            const qint64 bucket = floorDiv(block[a].pcUs - start, options.bucketUs);
            int b = a + 1;

            while (b < block.size() && floorDiv(block[b].pcUs - start, options.bucketUs) == bucket) {
                b++;
            }

            run = block.mid(a, b - a);
            ingest.onDatagrams(run);
            builder.afterRun(bucket);
            a = b;
        }

        end = qMax(end, blocks[i].lastUs - start);
        decoded = i + 1;

        if (progress && !progress(decoded, blocks.size())) {
            setError(error, QStringLiteral("построение индекса прервано"));
            return false;
        }
    }

    if (blocks.isEmpty()) {
        builder.checkpoint(0, 0, ingest);
    }

    damaged = damaged || reader.tailDamaged();
    builder.checkpoint(decoded, qMax(end, builder.checkpoints().last().timeUs), ingest);

    const QByteArray raw = builder.payload(end);
    const QByteArray stored = qCompress(raw, kCompressLevel);
    Out body;

    writeIdentity(body, id);
    body.u8(predecessor ? 1 : 0);

    if (predecessor) {
        writeIdentity(body, predecessor->part());
        body.u32(predecessor->contentCrc());
        body.i64(deltaUs);
    }

    body.i64(options.checkpointUs);
    body.i64(options.bucketUs);
    body.u32(static_cast<quint32>(decoded));
    body.u8(damaged ? 1 : 0);
    body.u32(recordCrc32(raw.constData(), raw.size()));
    body.u32(static_cast<quint32>(raw.size()));
    body.u32(static_cast<quint32>(stored.size()));

    Out file;

    file.raw(kMagic, kMagicSize);
    file.u32(static_cast<quint32>(body.data.size()));
    file.raw(body.data);
    file.u32(recordCrc32(file.data.constData(), file.data.size()));
    file.raw(stored);
    file.u32(recordCrc32(stored.constData(), stored.size()));

    QSaveFile out(target);

    if (!out.open(QIODevice::WriteOnly) || out.write(file.data) != file.data.size() || !out.commit()) {
        setError(error, QStringLiteral("индекс %1 не записан: %2").arg(QDir::toNativeSeparators(target), out.errorString()));
        out.cancelWriting();
        return false;
    }

    /* Часть могли удалить (кольцо архива), пока строился индекс: индекс без части не нужен. */
    if (!QFileInfo::exists(path)) {
        QFile::remove(target);
        setError(error, QStringLiteral("часть %1 удалена").arg(id.fileName));
        return false;
    }

    return true;
}

namespace {

/* Звено цепочки частей: chained - продолжает предыдущее звено со сдвигом начала deltaUs. */
struct ChainLink {
    QString path;
    bool chained = false;
    TimeUs deltaUs = 0;
};

bool sameOptions(const PartIndex &index, const PartIndexOptions &options)
{
    return index.checkpointUs() == options.checkpointUs && index.bucketUs() == options.bucketUs;
}

bool ensureChain(const QVector<ChainLink> &links, const PartIndexOptions &options, const IndexProgress &progress,
                 IndexReport *report, QString *error)
{
    IndexReport local;
    IndexReport &r = report ? *report : local;
    qint64 total = 0;
    qint64 done = 0;

    for (const ChainLink &link : links) {
        total += qMax<qint64>(0, QFileInfo(link.path).size());
    }

    bool prevOk = false;
    PartIdentity prevId;
    quint32 prevCrc = 0;
    QString prevIndexPath;
    std::unique_ptr<PartIndex> prevFull;

    const auto skip = [&](const QString &problem) {
        r.skipped++;
        r.problems.append(problem);
        prevOk = false;
        prevFull.reset();
    };

    for (int i = 0; i < links.size(); i++) {
        const ChainLink &link = links[i];
        const QString name = QFileInfo(link.path).fileName();
        const QString indexPath = PartIndex::pathFor(link.path);
        const qint64 size = qMax<qint64>(0, QFileInfo(link.path).size());
        PartIdentity id;
        QString text;

        if (!readPartIdentity(link.path, &id, &text)) {
            skip(QStringLiteral("%1: %2").arg(name, text));
            done += size;
            continue;
        }

        if (id.version != 2) {
            skip(QStringLiteral("%1: UMREC1, индекс не строится").arg(name));
            done += size;
            continue;
        }

        const qint64 age = QFileInfo(link.path).lastModified().msecsTo(QDateTime::currentDateTime());

        if (!id.closed && age < options.liveQuietMs) {
            skip(QStringLiteral("%1: файл ещё пишется").arg(name));
            done += size;
            continue;
        }

        const bool chained = i > 0 && link.chained && prevOk;
        PartIndex head;
        bool valid = head.load(indexPath, nullptr, true) && head.part() == id && sameOptions(head, options);

        if (valid && chained) {
            valid = head.hasPredecessor() && head.predecessor() == prevId && head.predecessorContentCrc() == prevCrc
                    && head.predecessorDeltaUs() == link.deltaUs;
        } else if (valid && i > 0 && !link.chained) {
            valid = !head.hasPredecessor();
        }

        if (!valid) {
            const PartIndex *predecessor = nullptr;

            if (chained) {
                if (!prevFull) {
                    prevFull = std::make_unique<PartIndex>();

                    if (!prevFull->load(prevIndexPath, &text)) {
                        skip(QStringLiteral("%1: индекс предыдущей части не читается: %2").arg(name, text));
                        done += size;
                        continue;
                    }
                }

                predecessor = prevFull.get();
            }

            bool cancelled = false;
            const qint64 base = done;
            const auto step = [&](const qint64 blocksDone, const qint64 blocksTotal) {
                if (progress && !progress(base + (blocksTotal > 0 ? size * blocksDone / blocksTotal : size), total)) {
                    cancelled = true;
                    return false;
                }

                return true;
            };

            if (!buildPartIndex(link.path, predecessor, link.deltaUs, options, indexPath, step, &text)) {
                if (cancelled) {
                    setError(error, text);
                    return false;
                }

                skip(QStringLiteral("%1: %2").arg(name, text));
                done += size;
                continue;
            }

            if (!head.load(indexPath, &text, true)) {
                setError(error, QStringLiteral("%1: построенный индекс не читается: %2").arg(name, text));
                return false;
            }

            r.built++;
        } else {
            r.valid++;
        }

        prevOk = true;
        prevId = id;
        prevCrc = head.contentCrc();
        prevIndexPath = indexPath;
        prevFull.reset();
        done += size;

        if (progress && !progress(done, total)) {
            setError(error, QStringLiteral("построение индекса прервано"));
            return false;
        }
    }

    return true;
}

const QRegularExpression &archiveNamePattern()
{
    static const QRegularExpression pattern(
        QStringLiteral("^(.+)_\\d{4}-\\d{2}-\\d{2}_\\d{2}-\\d{2}-\\d{2}(?:_\\d+)?\\.umrec$"));

    return pattern;
}

/* Части той же папки и приставки, что и path; пусто - имя не по образцу. */
QStringList archiveSiblings(const QString &path, QHash<QString, QStringList> *cache)
{
    const QFileInfo info(path);
    const QRegularExpressionMatch match = archiveNamePattern().match(info.fileName());

    if (!match.hasMatch()) {
        return QStringList();
    }

    const QString folder = info.absolutePath();
    const QString prefix = match.captured(1);
    const QString key = fileKey(folder) + QLatin1Char('|') + prefix;

    if (cache && cache->contains(key)) {
        return cache->value(key);
    }

    const QStringList parts = archiveParts(folder, prefix);

    if (cache) {
        cache->insert(key, parts);
    }

    return parts;
}

QString predecessorIn(const QStringList &parts, const QString &path)
{
    const QString key = fileKey(path);

    for (int i = 1; i < parts.size(); i++) {
        if (fileKey(parts[i]) == key) {
            return parts[i - 1];
        }
    }

    return QString();
}

} // namespace

bool ensurePartIndexes(const QVector<CapturePart> &parts, const PartIndexOptions &options,
                       const IndexProgress &progress, IndexReport *report, QString *error)
{
    QVector<ChainLink> links;

    for (int i = 0; i < parts.size(); i++) {
        ChainLink link;

        link.path = parts[i].path;
        link.chained = i > 0;
        link.deltaUs = (i > 0) ? parts[i].offsetUs - parts[i - 1].offsetUs : 0;
        links.append(link);
    }

    return ensureChain(links, options, progress, report, error);
}

QString archivePredecessor(const QString &path)
{
    return predecessorIn(archiveSiblings(path, nullptr), path);
}

bool ensurePartIndex(const QString &path, const QString &previous, const PartIndexOptions &options,
                     const IndexProgress &progress, IndexReport *report, QString *error)
{
    QHash<QString, QStringList> cache;
    QStringList chain{path};
    QString hint = previous;

    /* Назад по частям, пока не встретится часть с годным индексом (или начало архива). */
    for (;;) {
        const QString current = chain.first();
        const QString pred = hint.isEmpty() ? predecessorIn(archiveSiblings(current, &cache), current) : hint;

        hint.clear();

        if (pred.isEmpty() || !QFileInfo::exists(pred)) {
            break;
        }

        bool loop = false;

        for (const QString &item : qAsConst(chain)) {
            loop = loop || fileKey(item) == fileKey(pred);
        }

        if (loop) {
            break;
        }

        chain.prepend(pred);

        PartIdentity id;
        PartIndex head;

        if (readPartIdentity(pred, &id) && head.load(PartIndex::pathFor(pred), nullptr, true) && head.part() == id
            && sameOptions(head, options)) {
            break;
        }
    }

    QVector<ChainLink> links;

    for (int i = 0; i < chain.size(); i++) {
        ChainLink link;

        link.path = chain[i];

        if (i > 0) {
            QVector<CapturePart> pair;

            /* Части складываются на одну ось (без перекрытия) - значит, вторая продолжает первую. */
            if (planCaptureFiles(QStringList{chain[i - 1], chain[i]}, &pair) && pair.size() == 2
                && pair[0].path == chain[i - 1]) {
                link.chained = true;
                link.deltaUs = pair[1].offsetUs - pair[0].offsetUs;
            }
        }

        links.append(link);
    }

    return ensureChain(links, options, progress, report, error);
}

/* ---------------------------------------------------------------- разбор с блока */

bool feedPartBlocks(const CapturePart &part, const TimeUs baseMonoUs, const int fromBlock, Ingest *ingest,
                    const TimeUs untilUs, int *nextBlock, QString *error)
{
    RecordReader reader;

    if (!reader.open(part.path, error)) {
        return false;
    }

    int b = qMax(0, fromBlock);

    /* У UMREC1 блоков нет: файл читается целиком. */
    if (reader.version() == 1) {
        QVector<Datagram> batch;
        Datagram d;

        while (b == 0 && reader.next(d)) {
            d.pcUs = partTimeOnAxis(part, baseMonoUs, d.pcUs);
            batch.append(d);

            if (batch.size() >= 512) {
                ingest->onDatagrams(batch);
                batch.clear();
            }
        }

        ingest->onDatagrams(batch);

        if (nextBlock) {
            *nextBlock = 0;
        }

        return true;
    }

    const QVector<RecordBlock> &blocks = reader.blocks();
    QVector<Datagram> block;

    for (; b < blocks.size(); b++) {
        if (blockTimeOnAxis(part, baseMonoUs, blocks[b].firstUs) > untilUs || !reader.readBlock(b, &block)) {
            break;
        }

        for (Datagram &d : block) {
            d.pcUs = partTimeOnAxis(part, baseMonoUs, d.pcUs);
        }

        ingest->onDatagrams(block);
    }

    if (nextBlock) {
        *nextBlock = b;
    }

    return true;
}

/* ---------------------------------------------------------------- фоновое построение */

class PartIndexerThread : public QThread
{
public:
    explicit PartIndexerThread(PartIndexer *owner) : m_owner(owner) {}

protected:
    void run() override { m_owner->work(); }

private:
    PartIndexer *m_owner;
};

namespace {

QBasicMutex g_indexerMutex;
PartIndexer *g_indexer = nullptr;

} // namespace

PartIndexer::PartIndexer() : m_thread(new PartIndexerThread(this))
{
    m_thread->setObjectName(QStringLiteral("unimon-index"));
    m_thread->start(QThread::LowestPriority);
}

PartIndexer::~PartIndexer()
{
    {
        QMutexLocker lock(&m_mutex);

        m_stop = true;
        m_queue.clear();
        m_wake.wakeAll();
    }

    m_thread->wait();
    delete m_thread;
}

PartIndexer *PartIndexer::instance()
{
    QMutexLocker lock(&g_indexerMutex);

    if (!g_indexer) {
        g_indexer = new PartIndexer;

        if (QCoreApplication *app = QCoreApplication::instance()) {
            /* Сигналы - к объектам интерфейса: объект живёт в главном потоке, а работает в своём. */
            if (g_indexer->thread() != app->thread()) {
                g_indexer->moveToThread(app->thread());
                g_indexer->m_thread->moveToThread(app->thread());
            }

            qAddPostRoutine(&PartIndexer::destroyInstance);
        }
    }

    return g_indexer;
}

void PartIndexer::destroyInstance()
{
    PartIndexer *indexer = nullptr;

    {
        QMutexLocker lock(&g_indexerMutex);

        indexer = g_indexer;
        g_indexer = nullptr;
    }

    delete indexer;
}

void PartIndexer::enqueue(const QString &path, const QString &previous)
{
    QMutexLocker lock(&m_mutex);

    for (const Job &job : qAsConst(m_queue)) {
        if (job.path == path) {
            return;
        }
    }

    m_queue.append({path, previous});
    m_wake.wakeOne();
}

void PartIndexer::setOptions(const PartIndexOptions &options)
{
    QMutexLocker lock(&m_mutex);

    m_options = options;
}

bool PartIndexer::waitIdle(const int msecs)
{
    QMutexLocker lock(&m_mutex);
    QDeadlineTimer deadline(msecs);

    while (m_busy || !m_queue.isEmpty()) {
        if (!m_idle.wait(&m_mutex, deadline)) {
            return false;
        }
    }

    return true;
}

void PartIndexer::work()
{
    for (;;) {
        Job job;
        PartIndexOptions options;

        {
            QMutexLocker lock(&m_mutex);

            while (m_queue.isEmpty() && !m_stop) {
                m_busy = false;
                m_idle.wakeAll();
                m_wake.wait(&m_mutex);
            }

            if (m_stop) {
                m_busy = false;
                m_idle.wakeAll();
                return;
            }

            job = m_queue.takeFirst();
            options = m_options;
            m_busy = true;
        }

        /* Часть поставили в очередь те, кто её закрыл: она не пишется, даже если без оглавления. */
        options.liveQuietMs = 0;

        IndexReport report;
        QString error;
        bool ok = ensurePartIndex(job.path, job.previous, options, [this](qint64, qint64) { return !m_stop; },
                                  &report, &error);

        if (ok) {
            PartIdentity id;
            PartIndex head;

            ok = readPartIdentity(job.path, &id, &error) && head.load(PartIndex::pathFor(job.path), &error, true)
                 && head.part() == id;

            if (!ok && error.isEmpty()) {
                error = report.problems.isEmpty() ? QStringLiteral("индекс не построен") : report.problems.last();
            }
        }

        emit indexed(job.path, ok, ok ? QString() : error);
    }
}

} // namespace um
