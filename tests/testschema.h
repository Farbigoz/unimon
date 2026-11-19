#pragma once

/*
 * Небольшая схема udiag и сборка датаграмм для тестов. Сообщения собирает
 * библиотека отправителя (proto/udiag) - та же, что встраивается в прошивки.
 *
 * Устройство с номером источника N называется "<N>A": пути сигналов вида
 * "2A/CH/STATE".
 */

#include "unimon/core/datagram.h"
#include "udiag/udiag.hpp"

#include <QString>

#include <vector>

namespace testschema {

using Bytes = std::vector<uint8_t>;

enum EnumId : uint8_t {
    E_STATE,
    E_FSM,
    E_LEVEL,
};

inline constexpr const char *const STATE_NAMES[] = {"idle", "recv", "tran"};
inline constexpr const char *const FSM_NAMES[] = {"stop", "init", "exec"};
inline constexpr udiag::enum_value_t LEVEL_VALUES[] = {{10, "info"}, {20, "warning"}, {-1, "fatal"}};

inline constexpr udiag::enum_desc_t ENUMS[] = {
    udiag::make_enum(STATE_NAMES),
    udiag::make_enum(FSM_NAMES),
    udiag::make_enum(LEVEL_VALUES),
};

enum Field : uint16_t {
    F_STATE,   // CH: перечисление, 8 бит
    F_UP,      // CH: бит
    F_ADC,     // CH: i16
    F_FSM,     // LOGIC: перечисление, 8 бит
    F_COUNTER, // LOGIC: u32
    F_TEMP,    // ENV: float, "C"
    F_VOLT,    // ENV: u16 с масштабом 0.001, "V"
    F_FLAGS,   // ENV: u8, hex
    F_SERIAL,  // ENV: строка 4 байта
    F_LEVEL,   // LOG: перечисление с явными значениями, i8
    F_TEXT,    // LOG: строка до конца записи
};

inline constexpr udiag::field_desc_t FIELDS[] = {
    udiag::field_enum("STATE", 0, 8, E_STATE),
    udiag::field_bit("UP", 9),
    udiag::field_int("ADC", 16, 16),
    udiag::field_enum("FSM", 0, 8, E_FSM),
    udiag::field_uint("COUNTER", 8, 32),
    udiag::field_float("TEMP", 0).with_unit("C"),
    udiag::field_uint("VOLT", 32, 16).with_unit("V").with_scale(0.001),
    udiag::field_uint("FLAGS", 48, 8).as_hex(),
    udiag::field_string("SERIAL", 8, 4),
    udiag::field_int("LEVEL", 0, 8).with_enum(E_LEVEL),
    udiag::field_text("TEXT", 1),
};

/* Номер записи в сообщении (rec_id) равен её месту здесь. */
enum Record : uint8_t {
    R_CH,
    R_LOGIC,
    R_ENV,
    R_LOG,
};

inline constexpr uint16_t CH_FIELDS[] = {F_STATE, F_UP, F_ADC};
inline constexpr uint16_t LOGIC_FIELDS[] = {F_FSM, F_COUNTER};
inline constexpr uint16_t ENV_FIELDS[] = {F_TEMP, F_VOLT, F_FLAGS, F_SERIAL};
inline constexpr uint16_t LOG_FIELDS[] = {F_LEVEL, F_TEXT};

inline constexpr udiag::record_desc_t RECORDS[] = {
    udiag::make_record("CH", 4, CH_FIELDS),
    udiag::make_record("LOGIC", 5, LOGIC_FIELDS),
    udiag::make_record("ENV", 12, ENV_FIELDS),
    udiag::make_record("LOG", 1, LOG_FIELDS),
};

UDIAG_SCHEMA(SCHEMA, ENUMS, FIELDS, RECORDS);

/* Сколько сигналов заводит схема: по одному на каждое поле каждой записи. */
constexpr int kSignalCount = 11;
constexpr int kGroupCount = 4;

inline QString deviceName(const uint16_t source)
{
    return QStringLiteral("%1A").arg(source);
}

/*
 * Сообщения схемы для источника source. Тело режется на части так, чтобы
 * сообщение было не длиннее maxMessage; каждая часть берёт очередной номер из seq.
 */
inline std::vector<Bytes> schemaMessages(const uint16_t source, uint16_t &seq, const uint64_t timeUs,
                                         const size_t maxMessage = 64)
{
    const QByteArray name = deviceName(source).toUtf8();
    const size_t parts = udiag::schema_parts(SCHEMA, name.constData(), maxMessage);
    std::vector<Bytes> out;

    for (size_t part = 0; part < parts; part++) {
        Bytes message(maxMessage);

        message.resize(udiag::build_schema_message(message.data(), maxMessage, SCHEMA, {source, seq++, timeUs},
                                                   name.constData(), part));
        out.push_back(std::move(message));
    }

    return out;
}

/*
 * Сообщение данных: писатель библиотеки со своим буфером.
 *
 *   testschema::DataMessage m(2, seq++, timeUs);
 *   m.w.begin(testschema::R_CH); m.w.set(testschema::F_STATE, 1); m.w.end();
 *   deliver(m.bytes());
 */
struct DataMessage {
    uint8_t buffer[udiag::UDP_MAX_MESSAGE];
    udiag::data_writer w;

    DataMessage(const uint16_t source, const uint16_t seq, const uint64_t timeUs)
        : buffer{}, w(SCHEMA, buffer, sizeof(buffer), {source, seq, timeUs})
    {
    }

    DataMessage(const DataMessage &) = delete;
    DataMessage &operator=(const DataMessage &) = delete;

    Bytes bytes() const { return Bytes(buffer, buffer + w.size()); }
};

/* Сообщение с одной записью CH; время записи - время из заголовка. */
inline Bytes channelMessage(const uint16_t source, const uint16_t seq, const uint64_t timeUs, const uint64_t state,
                            const uint64_t up, const int adc)
{
    DataMessage m(source, seq, timeUs);

    m.w.begin(R_CH);
    m.w.set(F_STATE, state);
    m.w.set(F_UP, up);
    m.w.set_int(F_ADC, adc);
    m.w.end();

    return m.bytes();
}

inline um::Datagram datagram(const Bytes &bytes, const um::TimeUs pcUs)
{
    um::Datagram d;

    d.pcUs = pcUs;
    d.source = QStringLiteral("test");
    d.srcIp = 0xC0A80002; // 192.168.0.2
    d.srcPort = 40000;
    d.dstPort = 12345;
    d.payload = QByteArray(reinterpret_cast<const char *>(bytes.data()), static_cast<int>(bytes.size()));

    return d;
}

} // namespace testschema
