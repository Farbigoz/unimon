#include "core/ingest.h"

#include <algorithm>

namespace um {

namespace {

QString ipToString(const quint32 ip)
{
    return QStringLiteral("%1.%2.%3.%4").arg(ip >> 24).arg((ip >> 16) & 0xFF).arg((ip >> 8) & 0xFF).arg(ip & 0xFF);
}

QString toString(const std::string &s)
{
    return QString::fromUtf8(s.data(), static_cast<int>(s.size()));
}

NumberFormat toFormat(const uint8_t format)
{
    switch (format) {
    case udiag::FORMAT_HEX:
        return NumberFormat::Hex;
    case udiag::FORMAT_BIN:
        return NumberFormat::Bin;
    default:
        break;
    }

    return NumberFormat::Dec;
}

SignalDesc toSignalDesc(const udiagrx::FieldDesc &f, const QVector<EnumDictPtr> &dicts)
{
    SignalDesc desc;

    desc.bitWidth = f.bitWidth;
    desc.unit = toString(f.unit);
    desc.scale = f.scale;
    desc.offset = f.offset;
    desc.format = toFormat(f.format);

    switch (f.type) {
    case udiag::TYPE_FLOAT:
        desc.kind = ValueKind::Float;
        break;
    case udiag::TYPE_STRING:
        desc.kind = ValueKind::Text;
        break;
    default:
        if (f.enumId >= 0 && f.enumId < dicts.size()) {
            desc.kind = ValueKind::Enum;
            desc.dict = dicts[f.enumId];
        } else if (f.bitWidth == 1 && f.type == udiag::TYPE_UINT) {
            desc.kind = ValueKind::Bool;
        } else {
            desc.kind = (f.type == udiag::TYPE_INT) ? ValueKind::Signed : ValueKind::Unsigned;
        }

        break;
    }

    return desc;
}

} // namespace

bool Ingest::Stream::seenRecently(const quint64 key) const
{
    return std::find(recent.cbegin(), recent.cbegin() + recentCount, key) != recent.cbegin() + recentCount;
}

void Ingest::Stream::remember(const quint64 key)
{
    recent[static_cast<size_t>(recentNext)] = key;
    recentNext = (recentNext + 1) % static_cast<int>(recent.size());
    recentCount = qMin(recentCount + 1, static_cast<int>(recent.size()));
}

void Ingest::Stream::forgetRecent()
{
    recentCount = 0;
    recentNext = 0;
}

Ingest::Ingest(Registry *registry, QObject *parent) : QObject(parent), m_registry(registry) {}

void Ingest::reset(const bool keepSchemas)
{
    m_totals = Totals();
    m_nameOwner.clear();

    if (!keepSchemas) {
        m_streams.clear();
        return;
    }

    for (auto &item : m_streams) {
        Stream &stream = item.second;

        stream.device = -1;
        stream.records.clear();
        stream.undecoded = 0;
        stream.haveLast = false;
        stream.forgetRecent();
    }
}

void Ingest::onDatagrams(const QVector<um::Datagram> &batch)
{
    for (const Datagram &d : batch) {
        const TimeUs pc = d.pcUs - m_origin;

        if (pc < 0) {
            continue;
        }

        const auto *data = reinterpret_cast<const uint8_t *>(d.payload.constData());
        const auto size = static_cast<size_t>(d.payload.size());

        m_totals.datagrams++;

        if (udiagrx::isMessage(data, size)) {
            m_totals.binary++;
            handleMessage(d, pc, data, size);
        } else {
            m_totals.unknown++;
        }
    }

    if (!batch.isEmpty()) {
        m_registry->touch();
    }
}

void Ingest::handleMessage(const Datagram &d, const TimeUs pc, const uint8_t *data, const size_t size)
{
    udiagrx::Header h;

    if (!udiagrx::parseHeader(data, size, h)) {
        m_totals.bad++;
        return;
    }

    const quint64 key = (quint64(d.srcIp) << 16) | h.source;

    /* Потоков не может быть сколько угодно: мусор в сети не должен съесть память. */
    if (m_streams.size() >= kMaxStreams && m_streams.find(key) == m_streams.end()) {
        m_totals.bad++;
        return;
    }

    Stream &stream = m_streams[key];

    /*
     * То же сообщение, пришедшее вторым путём (например, сокет и захват одновременно).
     * Пути отдают сообщения пачками, поэтому повтор сравнивается не с одним
     * предыдущим сообщением, а с несколькими последними.
     */
    const quint64 messageKey = (h.timeUs << 16) | h.seq;

    if (stream.seenRecently(messageKey)) {
        if (stream.device >= 0) {
            m_registry->device(stream.device).stats.duplicates++;
        }

        return;
    }

    stream.remember(messageKey);

    const uint8_t *body = data + udiag::HEADER_SIZE;
    const size_t bodySize = size - udiag::HEADER_SIZE;

    /*
     * Схема пережила сброс реестра (см. reset): устройство и сигналы по ней
     * заводим заново. Но только если устройство шлёт по ней же: после
     * перепрошивки старая схема завела бы сигналы, которых больше нет.
     */
    if (stream.hasSchema && stream.schema.hash != h.schemaHash && stream.device < 0) {
        stream.hasSchema = false;
    }

    const bool known = stream.hasSchema && stream.schema.hash == h.schemaHash;
    bool renamed = false;
    std::string name;

    /*
     * Схема та же, а имя другое: имя зависит от настроек устройства и может
     * смениться без перепрошивки. Дальше это другое устройство реестра.
     */
    if (known && h.type == udiag::MSG_SCHEMA && udiagrx::schemaPartName(body, bodySize, name) &&
        toString(name) != stream.name) {
        stream.name = toString(name);
        renamed = true;
    }

    if (known && (stream.device < 0 || renamed)) {
        bind(stream, key, d, h);
    }

    if (!known && h.type == udiag::MSG_SCHEMA) {
        const quint64 rejected = stream.assembler.rejected();
        udiagrx::Schema schema;

        if (stream.assembler.feed(h, body, bodySize, schema, name)) {
            stream.schema = std::move(schema);
            stream.name = toString(name);
            stream.hasSchema = true;
            bind(stream, key, d, h);
        }

        m_totals.badSchema += stream.assembler.rejected() - rejected;
    }

    if (stream.device < 0) {
        m_totals.noSchema++;

        if (h.type == udiag::MSG_DATA) {
            stream.undecoded++;
        }

        return;
    }

    DeviceInfo &device = m_registry->device(stream.device);
    const DeviceClock::Stamp stamp = device.clock.feed(pc, static_cast<TimeUs>(h.timeUs));

    device.stats.packets++;

    if (stamp.restarted) {
        stream.haveLast = false;
        stream.forgetRecent();
        stream.remember(messageKey);
        emit m_registry->deviceRestarted(stream.device);
    }

    if (stream.haveLast) {
        const quint16 gap = static_cast<quint16>(h.seq - stream.lastSeq - 1);

        if (gap < 0x8000) {
            device.stats.lostPackets += gap;
            stream.lastSeq = h.seq;
        }
    } else {
        stream.haveLast = true;
        stream.lastSeq = h.seq;
    }

    if (h.type != udiag::MSG_DATA) {
        return;
    }

    if (stream.schema.hash != h.schemaHash) {
        device.stats.undecoded++;
        return;
    }

    decodeData(stream, h, pc, stamp, body, bodySize);
}

void Ingest::decodeData(Stream &stream, const udiagrx::Header &h, const TimeUs pc, const DeviceClock::Stamp &stamp,
                        const uint8_t *body, const size_t size)
{
    /*
     * Время записей: из заголовка, пока в сообщении не встретилась метка времени.
     * Запись со своим временем (не временем отправки) - событие: оно сохраняется,
     * даже если значения те же, что у предыдущего.
     */
    TimeUs time = stamp.dev;
    bool event = false;
    std::string text;

    const auto onRecord = [&](const uint8_t id, const uint8_t *payload, const size_t len) {
        const auto it = stream.records.constFind(id);

        if (it == stream.records.constEnd()) {
            return;
        }

        const RecordBinding &rec = it.value();

        for (const FieldBinding &fb : rec.fields) {
            const udiagrx::FieldDesc &f = stream.schema.fields[static_cast<size_t>(fb.field)];
            SignalInfo &signal = m_registry->signal(fb.signal);
            qint64 value = 0;

            switch (f.type) {
            case udiag::TYPE_FLOAT: {
                double number = 0.0;

                if (!udiagrx::extractFloat(f, payload, len, number)) {
                    continue;
                }

                value = encodeDouble(number);
                break;
            }
            case udiag::TYPE_STRING:
                if (!signal.texts || !udiagrx::extractString(f, payload, len, text)) {
                    continue;
                }

                value = signal.texts->intern(toString(text));
                break;
            default: {
                int64_t number = 0;

                if (!udiagrx::extractInt(f, payload, len, number)) {
                    continue;
                }

                value = number;
                break;
            }
            }

            signal.series.append(pc, time, value, stamp.generation, event);
        }

        m_registry->group(rec.group).records++;
    };

    const auto onTimeMark = [&](const uint32_t low) {
        time = static_cast<TimeUs>(udiagrx::markTime(h.timeUs, low));

        /* Метка, вернувшая время отправки, означает "дальше снова текущее состояние". */
        event = time != static_cast<TimeUs>(h.timeUs);
    };

    udiagrx::forEachItem(body, size, onRecord, onTimeMark);
}

QString Ingest::uniqueDeviceName(const Stream &stream, const quint64 key, const Datagram &d,
                                 const udiagrx::Header &h) const
{
    const QString base = stream.name.isEmpty() ? QStringLiteral("src%1").arg(h.source) : stream.name;

    /*
     * Имя - часть пути сигнала, а два потока под одним именем слились бы в одно
     * устройство. Если имя занято другим потоком, добавляем номер источника,
     * затем и адрес.
     */
    const QStringList candidates = {
        base,
        QStringLiteral("%1 #%2").arg(base).arg(h.source),
        QStringLiteral("%1 #%2 @%3").arg(base).arg(h.source).arg(ipToString(d.srcIp)),
    };

    for (const QString &name : candidates) {
        const auto owner = m_nameOwner.constFind(name);

        if (owner == m_nameOwner.constEnd() || owner.value() == key) {
            return name;
        }
    }

    return candidates.last();
}

void Ingest::bind(Stream &stream, const quint64 key, const Datagram &d, const udiagrx::Header &h)
{
    const QString name = uniqueDeviceName(stream, key, d, h);
    const QString origin = d.source + QLatin1Char(' ') + ipToString(d.srcIp);
    const int previous = stream.device;

    m_nameOwner.insert(name, key);
    stream.device = m_registry->ensureDevice(name, origin);
    stream.records.clear();

    /* Устройство сменило имя вместе со схемой: дальше это другое устройство реестра. */
    if (stream.device != previous) {
        stream.haveLast = false;
    }

    DeviceInfo &device = m_registry->device(stream.device);

    device.stats.schemaHash = stream.schema.hash;
    device.stats.hasSchema = true;
    device.stats.undecoded += stream.undecoded;
    stream.undecoded = 0;

    const udiagrx::Schema &schema = stream.schema;
    QVector<EnumDictPtr> dicts;

    for (const udiagrx::EnumDesc &e : schema.enums) {
        auto dict = std::make_shared<EnumDict>();

        for (const auto &value : e.values) {
            /* При повторе значения остаётся первое имя. */
            if (!dict->names.contains(value.first)) {
                dict->names.insert(value.first, toString(value.second));
            }
        }

        dicts.append(dict);
    }

    for (const udiagrx::RecordDesc &rec : schema.records) {
        RecordBinding binding;

        binding.group = m_registry->ensureGroup(stream.device, toString(rec.name));

        for (const uint16_t fieldId : rec.fields) {
            const udiagrx::FieldDesc &f = schema.fields[fieldId];

            /* Поле за пределами постоянной части записи не придёт никогда: сигнал под него не заводим. */
            if (!f.isTail() && static_cast<size_t>(f.bitOffset) + f.bitWidth > static_cast<size_t>(rec.payloadSize) * 8) {
                continue;
            }

            FieldBinding fb;

            fb.field = fieldId;
            fb.signal = m_registry->defineSignal(binding.group, toString(f.name), toSignalDesc(f, dicts));
            binding.fields.append(fb);
        }

        stream.records.insert(rec.id, binding);
    }
}

} // namespace um
