#include "unimon/io/recorder.h"

#include "unimon/core/ingest.h"
#include "unimon/core/registry.h"
#include "unimon/core/timeformat.h"

#include <QDateTime>
#include <QFileInfo>
#include <QSaveFile>
#include <QSet>
#include <QTimer>
#include <QtEndian>

#include <algorithm>
#include <array>
#include <cstring>

namespace um {

namespace {

constexpr char kMagic1[8] = {'U', 'M', 'R', 'E', 'C', '1', '\r', '\n'};
constexpr char kMagic2[8] = {'U', 'M', 'R', 'E', 'C', '2', '\r', '\n'};
constexpr char kBlockMagic[4] = {'U', 'M', 'B', 'K'};
constexpr char kIndexMagic[4] = {'U', 'M', 'I', 'X'};
constexpr char kEndMagic[8] = {'U', 'M', 'R', 'E', 'C', 'E', 'N', 'D'};

constexpr int kMagicSize = 8;
constexpr int kFileHeaderSize1 = 8 + 8 + 8;
constexpr int kFileHeaderSize2 = 8 + 8 + 8 + 2 + 2 + 4;
constexpr int kIndexEntrySize = 8 + 4 + 4 + 4 + 8 + 8;
constexpr int kIndexFixedSize = 4 + 4 + 4; // маркер, число блоков, CRC
constexpr int kFooterSize = 8 + 8;
constexpr int kRecordFixedSize = 8 + 4 + 2 + 2 + 2;
constexpr quint32 kMaxRecordSize = 1u << 20;

/* Блок держит хотя бы одну запись, поэтому может быть больше kBlockRawBytes на запись; дальше - порча. */
constexpr quint32 kMaxBlockRaw = 64u << 20;
constexpr quint32 kMaxBlockStored = kMaxBlockRaw + (kMaxBlockRaw >> 8) + 1024;

/* zlib, уровень 1: сжатие в 3-4 раза при ~130 МБ/с - поток ввода-вывода не стоит. */
constexpr int kZlibLevel = 1;

template <class T>
void put(QByteArray &out, const T value)
{
    char raw[sizeof(T)];

    qToLittleEndian<T>(value, raw);
    out.append(raw, static_cast<int>(sizeof(T)));
}

template <class T>
T get(const char *&p)
{
    const T value = qFromLittleEndian<T>(p);

    p += sizeof(T);

    return value;
}

/* CRC32 как у zlib: открытого crc32 в Qt нет. */
quint32 crc32(const char *data, const qint64 size)
{
    /* По 8 байт за шаг (slicing-by-8): t[0] - обычная таблица, t[k] - сдвиг ещё на k байт. */
    using Table = std::array<std::array<quint32, 256>, 8>;

    static const Table t = [] {
        Table out{};

        for (quint32 i = 0; i < 256; i++) {
            quint32 c = i;

            for (int k = 0; k < 8; k++) {
                c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            }

            out[0][i] = c;
        }

        for (int k = 1; k < 8; k++) {
            for (int i = 0; i < 256; i++) {
                out[k][i] = (out[k - 1][i] >> 8) ^ out[0][out[k - 1][i] & 0xFF];
            }
        }

        return out;
    }();

    const char *p = data;
    const char *end = data + size;
    quint32 crc = 0xFFFFFFFFu;

    for (; end - p >= 8; p += 8) {
        const quint32 lo = crc ^ qFromLittleEndian<quint32>(p);
        const quint32 hi = qFromLittleEndian<quint32>(p + 4);

        crc = t[7][lo & 0xFF] ^ t[6][(lo >> 8) & 0xFF] ^ t[5][(lo >> 16) & 0xFF] ^ t[4][lo >> 24] ^ t[3][hi & 0xFF]
              ^ t[2][(hi >> 8) & 0xFF] ^ t[1][(hi >> 16) & 0xFF] ^ t[0][hi >> 24];
    }

    for (; p < end; p++) {
        crc = t[0][(crc ^ static_cast<quint8>(*p)) & 0xFF] ^ (crc >> 8);
    }

    return ~crc;
}

quint32 crc32(const QByteArray &data)
{
    return crc32(data.constData(), data.size());
}

QByteArray fileHeader2(const qint64 startWallMs, const TimeUs startMonoUs, const RecordCodec codec)
{
    QByteArray header(kMagic2, kMagicSize);

    put<qint64>(header, startWallMs);
    put<qint64>(header, startMonoUs);
    put<quint16>(header, static_cast<quint16>(codec));
    put<quint16>(header, 0); // флаги
    put<quint32>(header, 0); // запас

    return header;
}

void appendRecord(QByteArray &out, const Datagram &d)
{
    const QByteArray source = d.source.toUtf8().left(0xFFFF);

    put<quint32>(out, static_cast<quint32>(kRecordFixedSize + source.size() + d.payload.size()));
    put<qint64>(out, d.pcUs);
    put<quint32>(out, d.srcIp);
    put<quint16>(out, d.srcPort);
    put<quint16>(out, d.dstPort);
    put<quint16>(out, static_cast<quint16>(source.size()));
    out.append(source);
    out.append(d.payload);
}

/* Запись без длины -> датаграмма; false - запись не сходится сама с собой. */
bool parseRecord(const char *p, const int size, Datagram &out)
{
    const int rest = size - kRecordFixedSize;

    out.pcUs = get<qint64>(p);
    out.srcIp = get<quint32>(p);
    out.srcPort = get<quint16>(p);
    out.dstPort = get<quint16>(p);

    const int sourceSize = get<quint16>(p);

    if (sourceSize > rest) {
        return false;
    }

    out.source = QString::fromUtf8(p, sourceSize);
    out.payload = QByteArray(p + sourceSize, rest - sourceSize);

    return true;
}

QByteArray blockHeader(const RecordBlock &block, const quint32 dataCrc)
{
    QByteArray header(kBlockMagic, 4);

    put<quint32>(header, block.storedBytes);
    put<quint32>(header, block.rawBytes);
    put<quint32>(header, block.records);
    put<qint64>(header, block.firstUs);
    put<qint64>(header, block.lastUs);
    put<quint32>(header, dataCrc);
    put<quint32>(header, crc32(header));

    return header;
}

/* Размеры блока правдоподобны: так отличается блок от мусора на его месте. */
bool plausible(const RecordBlock &b, const RecordCodec codec)
{
    return b.records > 0 && b.rawBytes <= kMaxBlockRaw && b.storedBytes <= kMaxBlockStored
           && quint64(b.rawBytes) >= quint64(b.records) * (4 + kRecordFixedSize) && b.firstUs <= b.lastUs
           && (codec != RecordCodec::None || b.storedBytes == b.rawBytes);
}

/* Заголовок блока на месте offset; false - не заголовок блока. */
bool parseBlockHeader(const char *p, const qint64 offset, const RecordCodec codec, RecordBlock *block, quint32 *dataCrc)
{
    if (std::memcmp(p, kBlockMagic, 4) != 0 || qFromLittleEndian<quint32>(p + 36) != crc32(p, 36)) {
        return false;
    }

    const char *q = p + 4;
    RecordBlock b;

    b.offset = offset;
    b.storedBytes = get<quint32>(q);
    b.rawBytes = get<quint32>(q);
    b.records = get<quint32>(q);
    b.firstUs = get<qint64>(q);
    b.lastUs = get<qint64>(q);

    if (!plausible(b, codec)) {
        return false;
    }

    *block = b;

    if (dataCrc) {
        *dataCrc = get<quint32>(q);
    }

    return true;
}

void setError(QString *error, const QString &text)
{
    if (error) {
        *error = text;
    }
}

/* Заголовок файла с начала file; false и текст в error, если это не захват или он не читается. */
bool readFileHeader(QFile &file, RecordHeader *header, QString *error)
{
    const QByteArray magic = file.read(kMagicSize);
    RecordHeader h;

    if (magic.size() == kMagicSize && std::memcmp(magic.constData(), kMagic1, kMagicSize) == 0) {
        h.version = 1;
    } else if (magic.size() == kMagicSize && std::memcmp(magic.constData(), kMagic2, kMagicSize) == 0) {
        h.version = 2;
    } else {
        setError(error, QStringLiteral("это не файл записи unimon"));
        return false;
    }

    const int rest = (h.version == 1 ? kFileHeaderSize1 : kFileHeaderSize2) - kMagicSize;
    const QByteArray raw = file.read(rest);

    if (raw.size() != rest) {
        setError(error, QStringLiteral("это не файл записи unimon"));
        return false;
    }

    const char *p = raw.constData();

    h.startWallMs = get<qint64>(p);
    h.startMonoUs = get<qint64>(p);

    if (h.version == 2) {
        const quint16 codec = get<quint16>(p);

        if (codec != quint16(RecordCodec::None) && codec != quint16(RecordCodec::Zlib)) {
            setError(error, QStringLiteral("файл записи сжат неизвестным способом (код %1): нужна более новая версия unimon")
                                .arg(codec));
            return false;
        }

        h.codec = static_cast<RecordCodec>(codec);
    }

    *header = h;

    return true;
}

} // namespace

quint32 recordCrc32(const char *data, const qint64 size)
{
    return crc32(data, size);
}

QByteArray recordTrailer(const QVector<RecordBlock> &blocks, const qint64 indexOffset)
{
    QByteArray out(kIndexMagic, 4);

    out.reserve(kIndexFixedSize + blocks.size() * kIndexEntrySize + kFooterSize);
    put<quint32>(out, static_cast<quint32>(blocks.size()));

    for (const RecordBlock &b : blocks) {
        put<qint64>(out, b.offset);
        put<quint32>(out, b.storedBytes);
        put<quint32>(out, b.rawBytes);
        put<quint32>(out, b.records);
        put<qint64>(out, b.firstUs);
        put<qint64>(out, b.lastUs);
    }

    put<quint32>(out, crc32(out));
    put<qint64>(out, indexOffset);
    out.append(kEndMagic, 8);

    return out;
}

/* ---- RecordWriter ---- */

bool RecordWriter::begin(QIODevice *device, const qint64 startWallMs, const TimeUs startMonoUs, const RecordCodec codec)
{
    const QByteArray header = fileHeader2(startWallMs, startMonoUs, codec);

    m_device = device;
    m_codec = codec;
    m_headerPos = device->pos();
    m_position = m_headerPos + kFileHeaderSize2;
    m_blocks.clear();
    m_raw.clear();
    m_raw.reserve(kBlockRawBytes + 64 * 1024);
    m_pendingRecords = 0;
    m_records = 0;

    return device->write(header) == header.size();
}

bool RecordWriter::append(const Datagram &d)
{
    /* Секунда данных в блоке - блок закрывается до записи, которая её превысила бы. */
    if (m_pendingRecords > 0 && qMax(m_pendingLast, d.pcUs) - qMin(m_pendingFirst, d.pcUs) >= kBlockSpanUs) {
        if (!closeBlock()) {
            return false;
        }
    }

    if (m_pendingRecords == 0) {
        m_pendingFirst = d.pcUs;
        m_pendingLast = d.pcUs;
    } else {
        m_pendingFirst = qMin(m_pendingFirst, d.pcUs);
        m_pendingLast = qMax(m_pendingLast, d.pcUs);
    }

    appendRecord(m_raw, d);
    m_pendingRecords++;
    m_records++;

    return m_raw.size() < kBlockRawBytes || closeBlock();
}

bool RecordWriter::closeBlock()
{
    if (m_pendingRecords == 0) {
        return true;
    }

    QByteArray compressed;
    const char *data = m_raw.constData();
    int size = m_raw.size();

    if (m_codec == RecordCodec::Zlib) {
        /* qCompress ставит впереди длину до сжатия (4 байта, big-endian): в файле её место - в заголовке блока. */
        compressed = qCompress(m_raw, kZlibLevel);

        if (compressed.size() <= 4) {
            return false;
        }

        data = compressed.constData() + 4;
        size = compressed.size() - 4;
    }

    RecordBlock block;

    block.offset = m_position;
    block.storedBytes = static_cast<quint32>(size);
    block.rawBytes = static_cast<quint32>(m_raw.size());
    block.records = m_pendingRecords;
    block.firstUs = m_pendingFirst;
    block.lastUs = m_pendingLast;

    const QByteArray header = blockHeader(block, crc32(data, size));
    const bool ok = m_device->write(header) == header.size() && m_device->write(data, size) == size;

    m_raw.resize(0); // место под следующий блок остаётся (reserve)
    m_pendingRecords = 0;

    if (!ok) {
        return false;
    }

    m_blocks.append(block);
    m_position = block.end();

    return true;
}

bool RecordWriter::finish()
{
    if (!m_device) {
        return true;
    }

    const bool closed = closeBlock();
    const QByteArray trailer = recordTrailer(m_blocks, m_position);
    const bool ok = closed && m_device->write(trailer) == trailer.size();

    m_device = nullptr;

    return ok;
}

bool RecordWriter::setStart(const qint64 startWallMs, const TimeUs startMonoUs)
{
    if (!m_device) {
        return false;
    }

    QByteArray raw;

    put<qint64>(raw, startWallMs);
    put<qint64>(raw, startMonoUs);

    const qint64 pos = m_device->pos();

    return m_device->seek(m_headerPos + kMagicSize) && m_device->write(raw) == raw.size() && m_device->seek(pos);
}

/* ---- Recorder ---- */

Recorder::Recorder(QObject *parent) : QObject(parent), m_flushTimer(new QTimer(this))
{
    m_flushTimer->setSingleShot(true);
    m_flushTimer->setInterval(kBlockFlushMs);
    connect(m_flushTimer, &QTimer::timeout, this, &Recorder::closeBlock);
}

Recorder::~Recorder()
{
    finishFile();
}

RecordedPrefix Recorder::recorded() const
{
    RecordedPrefix prefix;

    if (m_file.isOpen()) {
        prefix.bytes = m_writer.position();
        prefix.blocks = m_writer.blocks();
    }

    return prefix;
}

bool Recorder::setStart(const qint64 startWallMs, const TimeUs startMonoUs)
{
    if (!m_file.isOpen() || m_writer.records() > 0) {
        return false;
    }

    if (!m_writer.setStart(startWallMs, startMonoUs) || !m_file.flush()) {
        fail();
        return false;
    }

    m_startWallMs = startWallMs;

    return true;
}

void Recorder::start(const QString &path, const TimeUs startMonoUs)
{
    stop();

    m_file.setFileName(path);

    if (!m_file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        emit stateChanged(false, path, m_file.errorString());
        return;
    }

    m_startWallMs = QDateTime::currentMSecsSinceEpoch();

    if (!m_writer.begin(&m_file, m_startWallMs, startMonoUs, m_codec) || !m_file.flush()) {
        const QString error = m_file.errorString();

        m_file.close();
        m_writer = RecordWriter();

        emit stateChanged(false, path, error);
        return;
    }

    emit stateChanged(true, path, QString());
}

void Recorder::stop()
{
    if (!m_file.isOpen()) {
        return;
    }

    const QString path = m_file.fileName();
    const QString error = finishFile();

    emit stateChanged(false, path, error);
}

void Recorder::write(const QVector<um::Datagram> &batch)
{
    if (!m_file.isOpen()) {
        return;
    }

    const int blocksBefore = m_writer.blocks().size();
    bool ok = true;

    for (const Datagram &d : batch) {
        if (!m_writer.append(d)) {
            ok = false;
            break;
        }
    }

    afterWrite(ok, blocksBefore);
}

void Recorder::closeBlock()
{
    if (!m_file.isOpen()) {
        return;
    }

    const int blocksBefore = m_writer.blocks().size();

    afterWrite(m_writer.closeBlock(), blocksBefore);
}

QString Recorder::finishFile()
{
    if (!m_file.isOpen()) {
        return QString();
    }

    QString error;

    m_flushTimer->stop();

    if (!m_writer.finish() || !m_file.flush()) {
        error = m_file.errorString();
    }

    m_file.close();
    m_writer = RecordWriter();

    return error;
}

bool Recorder::afterWrite(bool ok, const int blocksBefore)
{
    const bool closed = m_writer.blocks().size() != blocksBefore;

    /* Закрытый блок - сразу на диск: запись нужна как раз тогда, когда что-то идёт не так. */
    if (ok && closed) {
        ok = m_file.flush();
    }

    if (!ok) {
        fail();
        return false;
    }

    /* Начатый блок закрывается не позже чем через kBlockFlushMs после первой записи в нём. */
    if (!m_writer.hasPending()) {
        m_flushTimer->stop();
    } else if (closed || !m_flushTimer->isActive()) {
        m_flushTimer->start();
    }

    return true;
}

void Recorder::fail()
{
    const QString error = m_file.errorString();
    const QString path = m_file.fileName();

    m_flushTimer->stop();
    m_file.close();
    m_writer = RecordWriter();

    emit stateChanged(false, path, error);
}

/* ---- RecordReader ---- */

bool RecordReader::readHeader(const QString &path, RecordHeader *header, QString *error)
{
    QFile file(path);

    if (!file.open(QIODevice::ReadOnly)) {
        setError(error, file.errorString());
        return false;
    }

    return readFileHeader(file, header, error);
}

bool RecordReader::open(const QString &path, QString *error)
{
    m_file.close();
    m_file.setFileName(path);
    m_header = RecordHeader();
    m_damaged = false;
    m_broken = false;
    m_blocks.clear();
    m_hasIndex = false;
    m_tailDamaged = false;
    m_nextBlock = 0;
    m_buffer.clear();
    m_bufferPos = 0;

    if (!m_file.open(QIODevice::ReadOnly)) {
        setError(error, m_file.errorString());
        return false;
    }

    if (!readFileHeader(m_file, &m_header, error)) {
        m_file.close();
        return false;
    }

    if (m_header.version == 2) {
        readIndex();
    }

    return true;
}

void RecordReader::readIndex()
{
    const qint64 size = m_file.size();

    if (readTrailer(size)) {
        m_hasIndex = true;
        return;
    }

    /* Оглавления нет (запись оборвалась): блоки находятся по своим заголовкам, данные не читаются. */
    m_blocks.clear();

    qint64 pos = kFileHeaderSize2;

    while (pos < size) {
        RecordBlock block;
        QByteArray raw;

        if (m_file.seek(pos)) {
            raw = m_file.read(kBlockHeaderSize);
        }

        if (raw.size() != kBlockHeaderSize || !parseBlockHeader(raw.constData(), pos, m_header.codec, &block, nullptr)
            || block.end() > size) {
            m_tailDamaged = true;
            break;
        }

        m_blocks.append(block);
        pos = block.end();
    }
}

bool RecordReader::readTrailer(const qint64 fileSize)
{
    if (fileSize < kFileHeaderSize2 + kIndexFixedSize + kFooterSize || !m_file.seek(fileSize - kFooterSize)) {
        return false;
    }

    const QByteArray footer = m_file.read(kFooterSize);

    if (footer.size() != kFooterSize || std::memcmp(footer.constData() + 8, kEndMagic, 8) != 0) {
        return false;
    }

    const qint64 indexOffset = qFromLittleEndian<qint64>(footer.constData());
    const qint64 indexSize = fileSize - kFooterSize - indexOffset;

    if (indexOffset < kFileHeaderSize2 || indexSize < kIndexFixedSize || indexSize > (qint64(1) << 30)
        || (indexSize - kIndexFixedSize) % kIndexEntrySize != 0 || !m_file.seek(indexOffset)) {
        return false;
    }

    const QByteArray index = m_file.read(indexSize);

    if (index.size() != indexSize || std::memcmp(index.constData(), kIndexMagic, 4) != 0) {
        return false;
    }

    const char *p = index.constData() + 4;
    const quint32 count = get<quint32>(p);

    if (qint64(count) != (indexSize - kIndexFixedSize) / kIndexEntrySize
        || qFromLittleEndian<quint32>(index.constData() + indexSize - 4) != crc32(index.constData(), indexSize - 4)) {
        return false;
    }

    /* Блоки идут подряд от заголовка файла до оглавления. */
    QVector<RecordBlock> blocks;
    qint64 pos = kFileHeaderSize2;

    blocks.reserve(static_cast<int>(count));

    for (quint32 i = 0; i < count; i++) {
        RecordBlock b;

        b.offset = get<qint64>(p);
        b.storedBytes = get<quint32>(p);
        b.rawBytes = get<quint32>(p);
        b.records = get<quint32>(p);
        b.firstUs = get<qint64>(p);
        b.lastUs = get<qint64>(p);

        if (b.offset != pos || !plausible(b, m_header.codec)) {
            return false;
        }

        blocks.append(b);
        pos = b.end();
    }

    if (pos != indexOffset) {
        return false;
    }

    m_blocks = blocks;

    return true;
}

bool RecordReader::loadBlock(const int index)
{
    const RecordBlock &b = m_blocks[index];
    RecordBlock found;
    quint32 dataCrc = 0;

    m_buffer.clear();
    m_bufferPos = 0;

    if (!m_file.seek(b.offset)) {
        return false;
    }

    const QByteArray header = m_file.read(kBlockHeaderSize);

    if (header.size() != kBlockHeaderSize || !parseBlockHeader(header.constData(), b.offset, m_header.codec, &found, &dataCrc)
        || found.storedBytes != b.storedBytes || found.rawBytes != b.rawBytes || found.records != b.records) {
        return false;
    }

    /* Впереди место под длину до сжатия: так данные блока сразу идут в qUncompress. */
    QByteArray packed(4 + static_cast<int>(b.storedBytes), Qt::Uninitialized);
    char *data = packed.data() + 4;

    qToBigEndian<quint32>(b.rawBytes, packed.data());

    if (m_file.read(data, b.storedBytes) != qint64(b.storedBytes) || crc32(data, b.storedBytes) != dataCrc) {
        return false;
    }

    if (m_header.codec == RecordCodec::Zlib) {
        m_buffer = qUncompress(reinterpret_cast<const uchar *>(packed.constData()), packed.size());
    } else {
        m_buffer = packed.mid(4);
    }

    if (m_buffer.size() != static_cast<int>(b.rawBytes)) {
        m_buffer.clear();
        return false;
    }

    return true;
}

bool RecordReader::fail()
{
    m_damaged = true;
    m_broken = true;
    m_buffer.clear();
    m_bufferPos = 0;

    return false;
}

bool RecordReader::readRecord(const char *&data, int &size)
{
    if (m_broken || !m_file.isOpen()) {
        return false;
    }

    if (m_header.version == 1) {
        const QByteArray sizeRaw = m_file.read(4);

        if (sizeRaw.isEmpty()) {
            return false;
        }

        /* Дальше любой отказ - это уже не конец файла, а обрыв или порча. */
        if (sizeRaw.size() != 4) {
            return fail();
        }

        const quint32 length = qFromLittleEndian<quint32>(sizeRaw.constData());

        if (length < static_cast<quint32>(kRecordFixedSize) || length > kMaxRecordSize) {
            return fail();
        }

        m_buffer = m_file.read(length);

        if (m_buffer.size() != static_cast<int>(length)) {
            return fail();
        }

        data = m_buffer.constData();
        size = m_buffer.size();

        return true;
    }

    while (m_bufferPos >= m_buffer.size()) {
        if (m_nextBlock >= m_blocks.size()) {
            /* Все блоки прочитаны; мусор за ними - обрыв. */
            return m_tailDamaged ? fail() : false;
        }

        if (!loadBlock(m_nextBlock++)) {
            return fail();
        }
    }

    const int left = m_buffer.size() - m_bufferPos;

    if (left < 4) {
        return fail();
    }

    const quint32 length = qFromLittleEndian<quint32>(m_buffer.constData() + m_bufferPos);

    if (length < static_cast<quint32>(kRecordFixedSize) || length > quint32(left - 4)) {
        return fail();
    }

    data = m_buffer.constData() + m_bufferPos + 4;
    size = static_cast<int>(length);
    m_bufferPos += 4 + size;

    return true;
}

bool RecordReader::next(Datagram &out)
{
    const char *data = nullptr;
    int size = 0;

    if (!readRecord(data, size)) {
        return false;
    }

    return parseRecord(data, size, out) || fail();
}

bool RecordReader::nextTime(TimeUs &pcUs)
{
    const char *data = nullptr;
    int size = 0;

    if (!readRecord(data, size)) {
        return false;
    }

    const char *p = data;

    pcUs = get<qint64>(p);
    p += 4 + 2 + 2; // адрес и порты

    const int sourceSize = get<quint16>(p);

    return sourceSize <= size - kRecordFixedSize || fail();
}

bool RecordReader::readBlock(const int index, QVector<Datagram> *out)
{
    out->clear();

    if (m_header.version != 2 || index < 0 || index >= m_blocks.size()) {
        return false;
    }

    m_nextBlock = index + 1;
    m_broken = false;

    bool ok = loadBlock(index);
    int pos = 0;

    out->reserve(static_cast<int>(m_blocks[index].records));

    while (ok && pos < m_buffer.size()) {
        Datagram d;
        const int left = m_buffer.size() - pos;
        const quint32 length = (left >= 4) ? qFromLittleEndian<quint32>(m_buffer.constData() + pos) : 0;

        ok = left >= 4 && length >= static_cast<quint32>(kRecordFixedSize) && length <= quint32(left - 4)
             && parseRecord(m_buffer.constData() + pos + 4, static_cast<int>(length), d);
        pos += 4 + static_cast<int>(length);

        if (ok) {
            out->append(d);
        }
    }

    ok = ok && out->size() == static_cast<int>(m_blocks[index].records);

    /* Последовательное чтение продолжится со следующего блока. */
    m_buffer.clear();
    m_bufferPos = 0;
    m_damaged = !ok;

    if (!ok) {
        out->clear();
    }

    return ok;
}

bool RecordReader::seekBlock(const int index)
{
    if (m_header.version != 2 || index < 0 || index > m_blocks.size()) {
        return false;
    }

    m_nextBlock = index;
    m_buffer.clear();
    m_bufferPos = 0;
    m_damaged = false;
    m_broken = false;

    return true;
}

namespace {

QString fileName(const QString &path)
{
    return QFileInfo(path).fileName();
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
 * Сдвиг начала next от начала prev. Один процесс - одни монотонные часы: если их
 * разница сходится с разницей по календарю, она точнее (у календаря - миллисекунды
 * и подводка часов). Разные процессы считают монотонное время каждый от своего
 * запуска, и тогда остаётся только календарь.
 */
TimeUs startDelta(const CapturePart &prev, const CapturePart &next)
{
    const TimeUs byWall = (next.startWallMs - prev.startWallMs) * 1000;
    const TimeUs byMono = next.startMonoUs - prev.startMonoUs;

    return (qAbs(byMono - byWall) <= kSameClockToleranceUs) ? byMono : byWall;
}

/* Время последней записи и число записей без разбора: у UMREC2 - по оглавлению, у UMREC1 - просмотром. */
void scanPart(RecordReader &reader, CapturePart &part)
{
    TimeUs last = part.startMonoUs;

    if (reader.version() == 2) {
        for (const RecordBlock &block : reader.blocks()) {
            last = qMax(last, block.lastUs);
            part.datagrams += block.records;
        }

        part.durationUs = last - part.startMonoUs;
        part.damaged = reader.tailDamaged();

        return;
    }

    TimeUs pc = 0;

    while (reader.nextTime(pc)) {
        last = qMax(last, pc);
        part.datagrams++;
    }

    part.durationUs = last - part.startMonoUs;
    part.damaged = reader.damaged();
}

} // namespace

bool planCaptureFiles(const QStringList &paths, QVector<CapturePart> *parts, QString *error)
{
    const bool several = paths.size() > 1;
    QVector<CapturePart> out;
    QSet<QString> seen;

    if (paths.isEmpty()) {
        setError(error, QStringLiteral("не выбрано ни одного файла"));
        return false;
    }

    for (const QString &path : paths) {
        const QString key = fileKey(path);

        if (seen.contains(key)) {
            setError(error, QStringLiteral("файл указан дважды: %1").arg(fileName(path)));
            return false;
        }

        seen.insert(key);

        CapturePart part;
        RecordReader reader;
        RecordHeader header;
        QString text;

        /* У одного файла перекрываться не с чем: его конец узнается при чтении, хватает заголовка. */
        const bool ok = several ? reader.open(path, &text) : RecordReader::readHeader(path, &header, &text);

        if (!ok) {
            setError(error, several ? QStringLiteral("%1: %2").arg(fileName(path), text) : text);
            return false;
        }

        if (several) {
            header = reader.header();
        }

        part.path = path;
        part.startWallMs = header.startWallMs;
        part.startMonoUs = header.startMonoUs;

        if (several) {
            scanPart(reader, part);
        }

        out.append(part);
    }

    std::stable_sort(out.begin(), out.end(), [](const CapturePart &a, const CapturePart &b) {
        return a.startWallMs != b.startWallMs ? a.startWallMs < b.startWallMs : a.startMonoUs < b.startMonoUs;
    });

    for (int i = 1; i < out.size(); i++) {
        const CapturePart &prev = out[i - 1];
        CapturePart &next = out[i];

        next.offsetUs = prev.offsetUs + startDelta(prev, next);

        /* Небольшое перекрытие - неточность часов на стыке, его допускаем. */
        if (next.offsetUs < prev.endUs() - kOverlapToleranceUs) {
            setError(error, QStringLiteral("файлы перекрываются по времени: %1 начат за %2 до конца %3")
                                .arg(fileName(next.path), formatDuration(prev.endUs() - next.offsetUs),
                                     fileName(prev.path)));
            return false;
        }
    }

    *parts = out;

    return true;
}

bool loadCaptureParts(const QVector<CapturePart> &parts, Registry *registry, Ingest *ingest, CaptureFileInfo *info,
                      QString *error)
{
    constexpr int kLoadBatch = 512;

    if (parts.isEmpty()) {
        setError(error, QStringLiteral("не выбрано ни одного файла"));
        return false;
    }

    RecordReader reader;

    if (!reader.open(parts.first().path, error)) {
        return false;
    }

    const TimeUs base = parts.first().startMonoUs;
    TimeUs last = base;
    QVector<CapturePart> read = parts;
    QVector<Datagram> batch;
    Datagram d;

    registry->reset();
    ingest->reset(false);
    ingest->setOrigin(base);

    batch.reserve(kLoadBatch);

    for (int i = 0; i < read.size(); i++) {
        CapturePart &part = read[i];

        part.datagrams = 0;
        part.durationUs = 0;
        part.damaged = false;

        if (i > 0 && !reader.open(part.path)) {
            part.damaged = true;
            continue;
        }

        TimeUs partLast = part.startMonoUs;

        while (reader.next(d)) {
            partLast = qMax(partLast, d.pcUs);
            d.pcUs = partTimeOnAxis(part, base, d.pcUs);
            last = qMax(last, d.pcUs);
            part.datagrams++;
            batch.append(d);

            if (batch.size() >= kLoadBatch) {
                ingest->onDatagrams(batch);
                batch.clear();
            }
        }

        part.durationUs = partLast - part.startMonoUs;
        part.damaged = reader.damaged();
    }

    ingest->onDatagrams(batch);
    registry->stopClock(last - base);
    registry->setOriginWallMs(parts.first().startWallMs);

    if (info) {
        info->startWallMs = parts.first().startWallMs;
        info->durationUs = last - base;
        info->datagrams = 0;
        info->damaged = false;

        for (const CapturePart &part : read) {
            info->datagrams += part.datagrams;
            info->damaged = info->damaged || part.damaged;
        }

        info->parts = read;
    }

    return true;
}

bool loadCaptureFiles(const QStringList &paths, Registry *registry, Ingest *ingest, CaptureFileInfo *info,
                      QString *error)
{
    QVector<CapturePart> parts;

    return planCaptureFiles(paths, &parts, error) && loadCaptureParts(parts, registry, ingest, info, error);
}

bool loadCaptureFile(const QString &path, Registry *registry, Ingest *ingest, CaptureFileInfo *info, QString *error)
{
    return loadCaptureFiles(QStringList{path}, registry, ingest, info, error);
}

QString damagedPartsNote(const QVector<CapturePart> &parts)
{
    QStringList notes;

    for (const CapturePart &part : parts) {
        if (part.damaged) {
            notes.append(QStringLiteral("файл %1 оборван или испорчен, показано то, что прочиталось: %2 датаграмм")
                             .arg(fileName(part.path))
                             .arg(part.datagrams));
        }
    }

    return notes.join(QStringLiteral("; "));
}

bool writeMergedCapture(const QVector<CapturePart> &parts, const QString &path, QString *error, const RecordCodec codec)
{
    if (parts.isEmpty()) {
        setError(error, QStringLiteral("сохранять нечего: захват пуст"));
        return false;
    }

    QSaveFile out(path);

    if (!out.open(QIODevice::WriteOnly)) {
        setError(error, out.errorString());
        return false;
    }

    const TimeUs base = parts.first().startMonoUs;
    RecordWriter writer;
    bool ok = writer.begin(&out, parts.first().startWallMs, base, codec);
    Datagram d;

    for (int i = 0; ok && i < parts.size(); i++) {
        const CapturePart &part = parts[i];
        RecordReader reader;

        /* Файл, который не открылся, и при открытии захвата ничего не дал. */
        if (!reader.open(part.path)) {
            continue;
        }

        while (ok && reader.next(d)) {
            d.pcUs = partTimeOnAxis(part, base, d.pcUs);
            ok = writer.append(d);
        }
    }

    if (!ok || !writer.finish() || !out.commit()) {
        setError(error, out.errorString());
        out.cancelWriting();
        return false;
    }

    return true;
}

} // namespace um
