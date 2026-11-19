#include "unimon/proto/udiagrx.h"

#include <cmath>
#include <cstring>

namespace udiagrx {

namespace {

/* Чтение из недоверенного буфера: любое чтение за концом даёт false и не двигает позицию. */
class Reader
{
public:
    Reader(const uint8_t *data, const size_t size) : m_data(data), m_size(size) {}

    size_t left() const { return m_size - m_pos; }
    bool atEnd() const { return m_pos == m_size; }

    bool u8(uint8_t &v)
    {
        if (left() < 1) {
            return false;
        }

        v = m_data[m_pos++];

        return true;
    }

    bool u16(uint16_t &v)
    {
        if (left() < 2) {
            return false;
        }

        v = static_cast<uint16_t>(m_data[m_pos] | (m_data[m_pos + 1] << 8));
        m_pos += 2;

        return true;
    }

    bool i32(int32_t &v)
    {
        if (left() < 4) {
            return false;
        }

        const uint32_t u = static_cast<uint32_t>(m_data[m_pos]) | (static_cast<uint32_t>(m_data[m_pos + 1]) << 8) |
                           (static_cast<uint32_t>(m_data[m_pos + 2]) << 16) |
                           (static_cast<uint32_t>(m_data[m_pos + 3]) << 24);

        v = static_cast<int32_t>(u);
        m_pos += 4;

        return true;
    }

    bool f64(double &v)
    {
        if (left() < 8) {
            return false;
        }

        uint64_t bits = 0;

        for (int i = 7; i >= 0; i--) {
            bits = (bits << 8) | m_data[m_pos + static_cast<size_t>(i)];
        }

        std::memcpy(&v, &bits, sizeof(v));
        m_pos += 8;

        return true;
    }

    /* n байт без копирования; p указывает в исходный буфер. */
    bool bytes(const uint8_t *&p, const size_t n)
    {
        if (left() < n) {
            return false;
        }

        p = m_data + m_pos;
        m_pos += n;

        return true;
    }

    /* Имя: u8 длина и байты. */
    bool name(std::string &s)
    {
        uint8_t len = 0;
        const uint8_t *p = nullptr;

        if (!u8(len) || !bytes(p, len)) {
            return false;
        }

        s.assign(reinterpret_cast<const char *>(p), len);

        return true;
    }

private:
    const uint8_t *m_data;
    size_t m_size;
    size_t m_pos = 0;
};

bool parseEnums(Reader &r, Schema &out)
{
    uint8_t count = 0;

    if (!r.u8(count)) {
        return false;
    }

    out.enums.reserve(count);

    for (unsigned e = 0; e < count; e++) {
        uint16_t valueCount = 0;

        /* Значение занимает не меньше 5 байт (i32 и имя): число значений сверяется с остатком. */
        if (!r.u16(valueCount) || static_cast<size_t>(valueCount) * 5 > r.left()) {
            return false;
        }

        EnumDesc desc;

        desc.values.reserve(valueCount);

        for (unsigned i = 0; i < valueCount; i++) {
            int32_t value = 0;
            std::string name;

            if (!r.i32(value) || !r.name(name)) {
                return false;
            }

            desc.values.emplace_back(value, std::move(name));
        }

        out.enums.push_back(std::move(desc));
    }

    return true;
}

bool parseAttributes(Reader &r, const uint8_t count, FieldDesc &field, const size_t enumCount)
{
    for (unsigned i = 0; i < count; i++) {
        uint8_t code = 0;
        uint8_t len = 0;
        const uint8_t *data = nullptr;

        if (!r.u8(code) || !r.u8(len) || !r.bytes(data, len)) {
            return false;
        }

        Reader a(data, len);

        switch (code) {
        case udiag::ATTR_ENUM: {
            uint8_t id = 0;

            if (len != 1 || !a.u8(id) || id >= enumCount ||
                (field.type != udiag::TYPE_UINT && field.type != udiag::TYPE_INT)) {
                return false;
            }

            field.enumId = id;
            break;
        }
        case udiag::ATTR_UNIT:
            field.unit.assign(reinterpret_cast<const char *>(data), len);
            break;
        case udiag::ATTR_SCALE:
        case udiag::ATTR_OFFSET: {
            double v = 0.0;

            if (len != 8 || !a.f64(v) || !std::isfinite(v)) {
                return false;
            }

            (code == udiag::ATTR_SCALE ? field.scale : field.offset) = v;
            break;
        }
        case udiag::ATTR_FORMAT: {
            uint8_t format = 0;

            if (len != 1 || !a.u8(format)) {
                return false;
            }

            /* Неизвестный вид числа показывается как десятичный. */
            field.format = (format == udiag::FORMAT_HEX || format == udiag::FORMAT_BIN) ? format : udiag::FORMAT_DEC;
            break;
        }
        default:
            break; // неизвестный атрибут пропускается по длине
        }
    }

    return true;
}

bool validShape(const FieldDesc &f)
{
    switch (f.type) {
    case udiag::TYPE_UINT:
    case udiag::TYPE_INT:
        return f.bitWidth >= 1 && f.bitWidth <= 64;
    case udiag::TYPE_FLOAT:
        return f.bitWidth == 32 || f.bitWidth == 64;
    case udiag::TYPE_STRING:
        return f.bitOffset % 8 == 0 && f.bitWidth % 8 == 0;
    default:
        return false;
    }
}

bool parseFields(Reader &r, Schema &out)
{
    uint16_t count = 0;

    /* Поле занимает не меньше 7 байт: число полей сверяется с остатком. */
    if (!r.u16(count) || static_cast<size_t>(count) * 7 > r.left()) {
        return false;
    }

    out.fields.reserve(count);

    for (unsigned i = 0; i < count; i++) {
        FieldDesc f;
        uint8_t attrCount = 0;

        if (!r.name(f.name) || !r.u8(f.type) || !r.u16(f.bitOffset) || !r.u16(f.bitWidth) || !r.u8(attrCount) ||
            !validShape(f) || !parseAttributes(r, attrCount, f, out.enums.size())) {
            return false;
        }

        out.fields.push_back(std::move(f));
    }

    return true;
}

bool parseRecords(Reader &r, Schema &out)
{
    uint8_t count = 0;

    if (!r.u8(count)) {
        return false;
    }

    out.records.reserve(count);

    for (unsigned i = 0; i < count; i++) {
        RecordDesc rec;
        uint16_t fieldCount = 0;

        if (!r.u8(rec.id) || !r.name(rec.name) || !r.u16(rec.payloadSize) || !r.u16(fieldCount) ||
            rec.id == udiag::REC_TIME_MARK || static_cast<size_t>(fieldCount) * 2 > r.left() ||
            out.record(rec.id) != nullptr) {
            return false;
        }

        for (const RecordDesc &other : out.records) {
            if (other.name == rec.name) {
                return false;
            }
        }

        rec.fields.reserve(fieldCount);

        bool hasTail = false;

        for (unsigned k = 0; k < fieldCount; k++) {
            uint16_t id = 0;

            if (!r.u16(id) || id >= out.fields.size()) {
                return false;
            }

            const FieldDesc &f = out.fields[id];

            /* Имя поля - имя сигнала: два одинаковых в одной записи слились бы в один сигнал. */
            for (const uint16_t otherId : rec.fields) {
                if (out.fields[otherId].name == f.name) {
                    return false;
                }
            }

            if (f.isTail()) {
                if (hasTail || static_cast<size_t>(f.bitOffset) != static_cast<size_t>(rec.payloadSize) * 8) {
                    return false;
                }

                hasTail = true;
            }

            rec.fields.push_back(id);
        }

        out.records.push_back(std::move(rec));
    }

    return true;
}

/* count бит, начиная с бита offset, младшие вперёд; count 1..64, выход за буфер проверяет вызывающий. */
uint64_t extractBits(const uint8_t *payload, const size_t offset, const size_t count)
{
    uint64_t value = 0;
    size_t pos = offset;
    size_t got = 0;

    while (got < count) {
        const size_t shift = pos & 7;
        const size_t take = (8 - shift < count - got) ? 8 - shift : count - got;
        const uint64_t chunk = (static_cast<uint64_t>(payload[pos >> 3]) >> shift) & ((uint64_t(1) << take) - 1);

        value |= chunk << got;
        pos += take;
        got += take;
    }

    return value;
}

bool fits(const FieldDesc &field, const size_t len)
{
    return static_cast<size_t>(field.bitOffset) + field.bitWidth <= len * 8;
}

} // namespace

const std::string *EnumDesc::nameOf(const int64_t value) const
{
    for (const auto &v : values) {
        if (static_cast<int64_t>(v.first) == value) {
            return &v.second;
        }
    }

    return nullptr;
}

const RecordDesc *Schema::record(const uint8_t id) const
{
    for (const RecordDesc &r : records) {
        if (r.id == id) {
            return &r;
        }
    }

    return nullptr;
}

uint32_t crc32(const uint8_t *data, const size_t size)
{
    uint32_t crc = 0xFFFFFFFFu;

    for (size_t i = 0; i < size; i++) {
        crc ^= data[i];

        for (int bit = 0; bit < 8; bit++) {
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xEDB88320u : 0u);
        }
    }

    return ~crc;
}

uint16_t crc16(const uint8_t *data, const size_t size)
{
    uint16_t crc = 0xFFFF;

    for (size_t i = 0; i < size; i++) {
        crc = static_cast<uint16_t>(crc ^ (data[i] << 8));

        for (int bit = 0; bit < 8; bit++) {
            crc = static_cast<uint16_t>((crc & 0x8000u) ? ((crc << 1) ^ 0x1021u) : (crc << 1));
        }
    }

    return crc;
}

bool isMessage(const uint8_t *data, const size_t size)
{
    return size >= 2 && data[0] == udiag::MAGIC0 && data[1] == udiag::MAGIC1;
}

bool parseHeader(const uint8_t *data, const size_t size, Header &out)
{
    if (size < udiag::HEADER_SIZE || !isMessage(data, size) || data[2] != udiag::VERSION) {
        return false;
    }

    out.version = data[2];
    out.type = data[3];
    out.schemaHash = static_cast<uint32_t>(data[4]) | (static_cast<uint32_t>(data[5]) << 8) |
                     (static_cast<uint32_t>(data[6]) << 16) | (static_cast<uint32_t>(data[7]) << 24);
    out.source = static_cast<uint16_t>(data[8] | (data[9] << 8));
    out.seq = static_cast<uint16_t>(data[10] | (data[11] << 8));
    out.timeUs = 0;

    for (int i = 7; i >= 0; i--) {
        out.timeUs = (out.timeUs << 8) | data[12 + i];
    }

    return true;
}

bool parseSchemaBody(const uint8_t *body, const size_t size, Schema &out)
{
    Schema s;
    Reader r(body, size);

    if (!parseEnums(r, s) || !parseFields(r, s) || !parseRecords(r, s) || !r.atEnd()) {
        return false;
    }

    s.hash = crc32(body, size);
    out = std::move(s);

    return true;
}

bool extractInt(const FieldDesc &field, const uint8_t *payload, const size_t len, int64_t &value)
{
    if ((field.type != udiag::TYPE_UINT && field.type != udiag::TYPE_INT) || field.bitWidth < 1 ||
        field.bitWidth > 64 || !fits(field, len)) {
        return false;
    }

    uint64_t v = extractBits(payload, field.bitOffset, field.bitWidth);

    if (field.type == udiag::TYPE_INT && field.bitWidth < 64 && ((v >> (field.bitWidth - 1)) & 1u) != 0) {
        v |= ~uint64_t(0) << field.bitWidth;
    }

    value = static_cast<int64_t>(v);

    return true;
}

bool extractFloat(const FieldDesc &field, const uint8_t *payload, const size_t len, double &value)
{
    if (field.type != udiag::TYPE_FLOAT || (field.bitWidth != 32 && field.bitWidth != 64) || !fits(field, len)) {
        return false;
    }

    const uint64_t bits = extractBits(payload, field.bitOffset, field.bitWidth);

    if (field.bitWidth == 32) {
        const uint32_t b32 = static_cast<uint32_t>(bits);
        float f = 0.0f;

        std::memcpy(&f, &b32, sizeof(f));
        value = static_cast<double>(f);
    } else {
        std::memcpy(&value, &bits, sizeof(value));
    }

    return true;
}

bool extractString(const FieldDesc &field, const uint8_t *payload, const size_t len, std::string &value)
{
    if (field.type != udiag::TYPE_STRING || field.bitOffset % 8 != 0 || field.bitWidth % 8 != 0) {
        return false;
    }

    const size_t start = field.bitOffset / 8;
    size_t end = 0;

    if (field.bitWidth == 0) {
        if (start > len) {
            return false;
        }

        end = len;
    } else {
        end = start + field.bitWidth / 8;

        if (end > len) {
            return false;
        }
    }

    size_t stop = start;

    while (stop < end && payload[stop] != 0) {
        stop++;
    }

    value.assign(reinterpret_cast<const char *>(payload) + start, stop - start);

    return true;
}

uint64_t markTime(const uint64_t headerTimeUs, const uint32_t low)
{
    /* Знаковая разность младших 32 бит: от -2^31 до 2^31 - 1 от времени заголовка. */
    const int32_t delta = static_cast<int32_t>(low - static_cast<uint32_t>(headerTimeUs));

    if (delta >= 0) {
        return headerTimeUs + static_cast<uint64_t>(delta);
    }

    const uint64_t back = static_cast<uint64_t>(-static_cast<int64_t>(delta));

    /* Ближайшее значение отрицательное: берём следующее вверх. */
    return (headerTimeUs >= back) ? headerTimeUs - back : headerTimeUs + (uint64_t(1) << 32) - back;
}

bool schemaPartName(const uint8_t *part, const size_t size, std::string &deviceName)
{
    Reader r(part, size);
    uint8_t number = 0;
    uint8_t parts = 0;

    return r.u8(number) && r.u8(parts) && r.name(deviceName) && parts >= 1 && number < parts;
}

bool SchemaAssembler::feed(const Header &header, const uint8_t *part, const size_t size, Schema &out,
                           std::string &deviceName)
{
    Reader r(part, size);
    uint8_t number = 0;
    uint8_t parts = 0;
    std::string name;
    const uint8_t *chunk = nullptr;

    if (!r.u8(number) || !r.u8(parts) || !r.name(name) || parts < 1 || number >= parts) {
        return false;
    }

    r.bytes(chunk, r.left());

    if (m_hash != header.schemaHash || m_chunks.size() != parts) {
        reset();
        m_hash = header.schemaHash;
        m_chunks.resize(parts);
        m_have.assign(parts, false);
    }

    const size_t chunkSize = size - (static_cast<size_t>(chunk - part));

    /* Память под сборку ограничена: иначе её размер задавал бы отправитель. */
    m_total -= m_chunks[number].size();

    if (m_total + chunkSize > kMaxSchemaBody) {
        reset();
        m_rejected++;

        return false;
    }

    m_total += chunkSize;
    m_chunks[number].assign(chunk, chunk + chunkSize);
    m_have[number] = true;

    for (const bool have : m_have) {
        if (!have) {
            return false;
        }
    }

    std::vector<uint8_t> body;

    for (const auto &c : m_chunks) {
        body.insert(body.end(), c.begin(), c.end());
    }

    reset();

    if (crc32(body.data(), body.size()) != header.schemaHash || !parseSchemaBody(body.data(), body.size(), out)) {
        m_rejected++;

        return false;
    }

    out.body = std::move(body);
    deviceName = std::move(name);

    return true;
}

void SchemaAssembler::reset()
{
    m_hash = 0;
    m_chunks.clear();
    m_have.clear();
    m_total = 0;
}

SchemaAssembler::State SchemaAssembler::saveState() const
{
    State s;

    s.hash = m_hash;
    s.chunks = m_chunks;
    s.have = m_have;
    s.rejected = m_rejected;

    return s;
}

void SchemaAssembler::restoreState(const State &state)
{
    m_hash = state.hash;
    m_chunks = state.chunks;
    m_have = state.have;
    m_have.resize(m_chunks.size(), false);
    m_rejected = state.rejected;
    m_total = 0;

    for (const auto &c : m_chunks) {
        m_total += c.size();
    }
}

FrameDecoder::FrameDecoder(const size_t maxMessage) : m_maxMessage(maxMessage) {}

void FrameDecoder::reset()
{
    m_message.clear();
    m_blockLeft = 0;
    m_pendingZero = false;
    m_inFrame = false;
    m_skip = false;
    m_synced = false;
}

void FrameDecoder::bad()
{
    /* До первой границы кадра это, скорее всего, хвост кадра, начало которого не застали. */
    if (m_synced) {
        m_badFrames++;
    }
}

bool FrameDecoder::push(const uint8_t byte)
{
    if (byte == 0) {
        const bool inFrame = m_inFrame;
        const bool skip = m_skip;
        const bool truncated = m_blockLeft != 0;

        m_inFrame = false;
        m_skip = false;
        m_blockLeft = 0;
        m_pendingZero = false;

        if (skip || !inFrame) {
            m_synced = true;

            return false; // испорченный кадр уже сосчитан; пустой кадр не ошибка
        }

        bool ok = !truncated && m_message.size() >= 2;

        if (ok) {
            const size_t size = m_message.size() - 2;
            const uint16_t crc = static_cast<uint16_t>(m_message[size] | (m_message[size + 1] << 8));

            ok = crc16(m_message.data(), size) == crc;
        }

        if (!ok) {
            bad();
        }

        m_synced = true;

        return ok;
    }

    if (m_skip) {
        return false;
    }

    const auto append = [this](const uint8_t value) {
        if (m_message.size() >= m_maxMessage + 2) {
            bad();
            m_skip = true;
            m_inFrame = false;
            m_message.clear();

            return;
        }

        m_message.push_back(value);
    };

    if (!m_inFrame) {
        m_inFrame = true;
        m_message.clear();
    } else if (m_blockLeft == 0) {
        /* Начало очередного блока: если предыдущий был неполным, между ними стоял нулевой байт. */
        if (m_pendingZero) {
            append(0);

            if (m_skip) {
                return false;
            }
        }
    } else {
        append(byte);
        m_blockLeft--;

        return false;
    }

    m_blockLeft = static_cast<size_t>(byte) - 1;
    m_pendingZero = byte != 0xFF;

    return false;
}

} // namespace udiagrx
