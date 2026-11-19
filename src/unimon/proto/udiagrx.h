#pragma once

/*
 * Разбор протокола udiag версии 2 на стороне монитора.
 *
 * Формат описан в proto/README.md; константы формата берутся из библиотеки
 * отправителя (proto/udiag/udiag.hpp), чтобы стороны не разошлись.
 *
 * Здесь только разбор: никаких знаний о конкретных полях и устройствах. Любые
 * входные данные считаются недоверенными: разбор не должен ни читать за
 * пределами переданного буфера, ни зацикливаться, ни выделять память, размер
 * которой задан входом без проверки.
 */

#include "udiag/udiag.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace udiagrx {

struct Header {
    uint8_t version = 0;
    uint8_t type = 0; // udiag::MSG_*
    uint32_t schemaHash = 0;
    uint16_t source = 0;
    uint16_t seq = 0;
    uint64_t timeUs = 0;
};

struct EnumDesc {
    std::vector<std::pair<int32_t, std::string>> values; // в порядке схемы

    /* Имя значения или nullptr. При повторе значения в схеме - первое имя. */
    const std::string *nameOf(int64_t value) const;
};

struct FieldDesc {
    std::string name;
    uint8_t type = udiag::TYPE_UINT; // udiag::TYPE_*
    uint16_t bitOffset = 0;
    uint16_t bitWidth = 0;
    int enumId = -1; // -1: поле не перечисление
    std::string unit;
    double scale = 1.0;
    double offset = 0.0;
    uint8_t format = udiag::FORMAT_DEC; // udiag::FORMAT_*

    /* Строка "до конца записи". */
    bool isTail() const { return type == udiag::TYPE_STRING && bitWidth == 0; }
};

struct RecordDesc {
    uint8_t id = 0;
    std::string name;
    uint16_t payloadSize = 0; // длина постоянной части, байт
    std::vector<uint16_t> fields; // номера в Schema::fields
};

struct Schema {
    uint32_t hash = 0;
    std::vector<EnumDesc> enums;
    std::vector<FieldDesc> fields;
    std::vector<RecordDesc> records;

    /* Тело схемы как пришло: по нему сообщения схемы можно собрать заново. Заполняет SchemaAssembler. */
    std::vector<uint8_t> body;

    /* Запись по rec_id или nullptr. */
    const RecordDesc *record(uint8_t id) const;
};

/* CRC-32 (как в zlib) - хеш тела схемы. */
uint32_t crc32(const uint8_t *data, size_t size);

/* CRC-16/CCITT-FALSE - контрольная сумма кадра байтового потока. */
uint16_t crc16(const uint8_t *data, size_t size);

/* Данные начинаются с сигнатуры формата (версия не проверяется). */
bool isMessage(const uint8_t *data, size_t size);

/* false, если сообщение короче заголовка, без сигнатуры или не версии 2. */
bool parseHeader(const uint8_t *data, size_t size, Header &out);

/*
 * Разбор тела схемы; hash считается здесь же. false, если тело обрывается, в нём
 * остались лишние байты или описание недопустимо:
 *   - неизвестный тип поля или недопустимая для типа ширина;
 *   - строка не на границе байта;
 *   - номер перечисления или поля вне таблицы; перечисление у нецелого поля;
 *   - два описания записи с одним rec_id или rec_id, равный REC_TIME_MARK;
 *   - две записи с одним именем или два поля с одним именем в одной записи;
 *   - строка "до конца записи" стоит не сразу за постоянной частью записи или
 *     их в записи несколько;
 *   - масштаб или смещение не являются конечным числом.
 * Неизвестные атрибуты поля пропускаются; у известного атрибута неверной длины
 * схема отвергается. Поле, выходящее за постоянную часть записи, ошибкой не
 * считается: его просто не окажется в данных.
 */
bool parseSchemaBody(const uint8_t *body, size_t size, Schema &out);

/*
 * Значения поля из записи длиной len. Все три возвращают false, если тип поля
 * не тот или поле не помещается в фактическую длину записи.
 */

/* TYPE_UINT и TYPE_INT; у знакового значение расширяется знаком. */
bool extractInt(const FieldDesc &field, const uint8_t *payload, size_t len, int64_t &value);

/* TYPE_FLOAT шириной 32 или 64 бита. */
bool extractFloat(const FieldDesc &field, const uint8_t *payload, size_t len, double &value);

/*
 * TYPE_STRING. У строки заданной ширины текст кончается на первом нулевом байте
 * или на конце поля; у строки "до конца записи" - на конце записи или на первом
 * нулевом байте. Байты отдаются как есть (UTF-8 не проверяется).
 */
bool extractString(const FieldDesc &field, const uint8_t *payload, size_t len, std::string &value);

/*
 * Время из метки: значение с младшими 32 битами low, ближайшее к времени
 * заголовка. Если ближайшее получилось бы отрицательным - берётся следующее.
 */
uint64_t markTime(uint64_t headerTimeUs, uint32_t low);

/*
 * Обходит элементы сообщения данных; data указывает сразу за заголовком.
 * onRecord(uint8_t id, const uint8_t *payload, size_t len) - запись;
 * onTimeMark(uint32_t low) - метка времени. Метка неверной длины пропускается.
 * Элемент, который обрывается концом сообщения, и всё за ним отбрасывается.
 */
template <class OnRecord, class OnTimeMark>
void forEachItem(const uint8_t *data, const size_t size, OnRecord &&onRecord, OnTimeMark &&onTimeMark)
{
    size_t pos = 0;

    while (pos + udiag::ITEM_HEADER_SIZE <= size) {
        const uint8_t id = data[pos];
        const size_t len = static_cast<size_t>(data[pos + 1]) | (static_cast<size_t>(data[pos + 2]) << 8);
        const uint8_t *payload = data + pos + udiag::ITEM_HEADER_SIZE;

        if (pos + udiag::ITEM_HEADER_SIZE + len > size) {
            break;
        }

        if (id != udiag::REC_TIME_MARK) {
            onRecord(id, payload, len);
        } else if (len == udiag::TIME_MARK_SIZE) {
            onTimeMark(static_cast<uint32_t>(payload[0]) | (static_cast<uint32_t>(payload[1]) << 8) |
                       (static_cast<uint32_t>(payload[2]) << 16) | (static_cast<uint32_t>(payload[3]) << 24));
        }

        pos += udiag::ITEM_HEADER_SIZE + len;
    }
}

/* Больше этого тело схемы быть не может: сборка такой схемы не начинается. */
constexpr size_t kMaxSchemaBody = 256 * 1024;

/*
 * Имя устройства из сообщения схемы, без сборки; part указывает сразу за
 * заголовком сообщения. false, если часть оборвана или её номер недопустим.
 */
bool schemaPartName(const uint8_t *part, size_t size, std::string &deviceName);

/* Собирает схему из частей. Части могут прийти в любом порядке и повторяться. */
class SchemaAssembler
{
public:
    /*
     * part указывает сразу за заголовком сообщения схемы. Возвращает true, когда
     * собрана, сверена по хешу из заголовка и разобрана целая схема: она кладётся
     * в out, имя устройства - в deviceName. Часть с другим хешем или другим
     * числом частей начинает сборку заново.
     */
    bool feed(const Header &header, const uint8_t *part, size_t size, Schema &out, std::string &deviceName);
    void reset();

    /*
     * Сколько собранных схем отвергнуто: тело не сошлось с хешем, не разобралось
     * или оказалось длиннее kMaxSchemaBody.
     */
    uint64_t rejected() const { return m_rejected; }

    /*
     * Состояние сборки: начатая схема (части, которые уже пришли) и счётчик
     * отвергнутых. По нему сборку можно продолжить в другом сборщике (индекс
     * части захвата, см. unimon/io/partindex.h).
     */
    struct State {
        uint32_t hash = 0;
        std::vector<std::vector<uint8_t>> chunks;
        std::vector<bool> have;
        uint64_t rejected = 0;

        bool operator==(const State &other) const
        {
            return hash == other.hash && chunks == other.chunks && have == other.have && rejected == other.rejected;
        }
    };

    State saveState() const;
    void restoreState(const State &state);

private:
    uint32_t m_hash = 0;
    std::vector<std::vector<uint8_t>> m_chunks;
    std::vector<bool> m_have;
    size_t m_total = 0; // сколько байт тела уже лежит в m_chunks
    uint64_t m_rejected = 0;
};

/*
 * Выделяет сообщения из байтового потока (кадры COBS с CRC-16, см. README).
 * Поток можно подавать любыми кусками.
 */
class FrameDecoder
{
public:
    /* Кадр, в котором сообщение длиннее maxMessage, отбрасывается. */
    explicit FrameDecoder(size_t maxMessage = 65535);

    /*
     * onMessage(const uint8_t *message, size_t size) вызывается на каждое
     * сообщение с верной контрольной суммой (CRC в size не входит).
     */
    template <class OnMessage>
    void feed(const uint8_t *data, const size_t size, OnMessage &&onMessage)
    {
        for (size_t i = 0; i < size; i++) {
            if (push(data[i])) {
                onMessage(m_message.data(), m_message.size() - 2);
            }
        }
    }

    /*
     * Сколько кадров отброшено: неверная сумма, нарушение COBS, слишком длинный.
     * Испорченный кадр до первого нуля после создания или reset() не считается:
     * приёмник мог подключиться посреди кадра.
     */
    uint64_t badFrames() const { return m_badFrames; }

    /* Забыть начатый кадр (например, после переоткрытия порта). */
    void reset();

private:
    /*
     * Принимает байт потока. true - байтом закончился верный кадр: в m_message
     * лежит сообщение и два байта CRC за ним. Пустой кадр (два нуля подряд)
     * ошибкой не считается и молча пропускается.
     */
    bool push(uint8_t byte);

    size_t m_maxMessage;
    std::vector<uint8_t> m_message;
    size_t m_blockLeft = 0;    // сколько байт данных осталось в текущем блоке COBS
    bool m_pendingZero = false; // после текущего блока в данные встанет ноль
    bool m_inFrame = false;
    bool m_skip = false;        // кадр испорчен: пропускаем до ближайшего нуля
    bool m_synced = false;      // граница кадра уже встречалась
    uint64_t m_badFrames = 0;

    void bad();
};

} // namespace udiagrx
