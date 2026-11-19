/*
 * Разбор udiag (src/proto/udiagrx) проверяется против библиотеки отправителя
 * (proto/udiag): схема описывается через udiag::, сообщения собираются ею же.
 */

#include "unimon/proto/udiagrx.h"
#include "udiag/udiag_frame.hpp"

#include <QtTest>

#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;

/* ---------- описание данных для тестов ---------- */

enum enum_id : uint8_t {
    E_MODE,
    E_FAULT,
};

/* Имена подряд от нуля... */
inline constexpr const char *const MODE_NAMES[] = {"idle", "heat", "cool"};

/* ...и с явными значениями, в том числе отрицательным. */
inline constexpr udiag::enum_value_t FAULT_VALUES[] = {{0, "none"}, {16, "sensor"}, {-5, "neg"}, {32, "overheat"}};

inline constexpr udiag::enum_desc_t ENUMS[] = {
    udiag::make_enum(MODE_NAMES),
    udiag::make_enum(FAULT_VALUES),
};

enum field_id : uint16_t {
    /* запись ALL, 48 байт: целые разной ширины и смещения, числа с плавающей точкой, строка */
    F_MODE,
    F_FAULT,
    F_BIT,
    F_U7,
    F_U13,
    F_I5,
    F_U32,
    F_U33,
    F_U64,
    F_I13,
    F_I64,
    F_FLOAT,
    F_DOUBLE,
    F_FLOAT_ODD,
    F_SERIAL,
    /* запись ATTR, 5 байт: атрибуты */
    F_HEX,
    F_BIN,
    F_SCALED,
    /* запись LOG: код и текст до конца записи */
    F_CODE,
    F_TEXT,
};

inline constexpr udiag::field_desc_t FIELDS[] = {
    udiag::field_enum("MODE", 0, 8, E_MODE),
    udiag::field_int("FAULT", 8, 8).with_enum(E_FAULT),
    udiag::field_bit("BIT", 16),
    udiag::field_uint("U7", 17, 7),
    udiag::field_uint("U13", 24, 13),
    udiag::field_int("I5", 37, 5),
    udiag::field_uint("U32", 42, 32),
    udiag::field_uint("U33", 74, 33),
    udiag::field_uint("U64", 107, 64),
    udiag::field_int("I13", 171, 13),
    udiag::field_int("I64", 184, 64),
    udiag::field_float("FLOAT", 248),
    udiag::field_float("DOUBLE", 280, 64),
    udiag::field_float("FLOAT_ODD", 345),
    udiag::field_string("SERIAL", 48, 8),

    udiag::field_uint("HEX", 0, 16).as_hex().with_unit("x"),
    udiag::field_uint("BIN", 16, 8).as_bin(),
    udiag::field_int("SCALED", 24, 16).with_unit("mV").with_scale(3300.0 / 4096.0, -1.5),

    udiag::field_uint("CODE", 0, 16),
    udiag::field_text("TEXT", 2),
};

enum record_id : uint8_t {
    REC_ALL,
    REC_ATTR,
    REC_LOG,
};

inline constexpr uint16_t ALL_FIELDS[] = {F_MODE, F_FAULT, F_BIT, F_U7,  F_U13,  F_I5,         F_U32,
                                          F_U33,  F_U64,   F_I13, F_I64, F_FLOAT, F_DOUBLE, F_FLOAT_ODD, F_SERIAL};
inline constexpr uint16_t ATTR_FIELDS[] = {F_HEX, F_BIN, F_SCALED};
inline constexpr uint16_t LOG_FIELDS[] = {F_CODE, F_TEXT};

inline constexpr udiag::record_desc_t RECORDS[] = {
    udiag::make_record("ALL", 56, ALL_FIELDS),
    udiag::make_record("ATTR", 5, ATTR_FIELDS),
    udiag::make_record("LOG", 2, LOG_FIELDS),
};

UDIAG_SCHEMA(SCHEMA, ENUMS, FIELDS, RECORDS);

/* ---------- compile-time: заведомо плохие описания ---------- */

inline constexpr udiag::field_desc_t BAD_OUTSIDE_FIELDS[] = {udiag::field_uint("A", 4, 8)};
inline constexpr uint16_t BAD_ONE_FIELD[] = {0};
inline constexpr uint16_t BAD_NO_SUCH_FIELD[] = {3};
inline constexpr udiag::record_desc_t BAD_ONE_BYTE_RECORD[] = {udiag::make_record("R", 1, BAD_ONE_FIELD)};
inline constexpr udiag::record_desc_t BAD_FIELD_ID_RECORD[] = {udiag::make_record("R", 1, BAD_NO_SUCH_FIELD)};

inline constexpr udiag::field_desc_t BAD_ENUM_FIELDS[] = {udiag::field_enum("A", 0, 8, 3)};
inline constexpr udiag::record_desc_t BAD_ENUM_RECORD[] = {udiag::make_record("R", 1, BAD_ONE_FIELD)};

inline constexpr udiag::field_desc_t BAD_FLOAT_FIELDS[] = {udiag::field_float("A", 0, 16)};
inline constexpr udiag::record_desc_t BAD_FLOAT_RECORD[] = {udiag::make_record("R", 4, BAD_ONE_FIELD)};

inline constexpr udiag::field_desc_t BAD_TAIL_FIELDS[] = {udiag::field_text("A", 1)}; // постоянная часть - 2 байта
inline constexpr udiag::record_desc_t BAD_TAIL_RECORD[] = {udiag::make_record("R", 2, BAD_ONE_FIELD)};

inline constexpr udiag::field_desc_t TWO_TAILS_FIELDS[] = {udiag::field_text("A", 2), udiag::field_text("B", 2)};
inline constexpr uint16_t TWO_TAILS_IDS[] = {0, 1};
inline constexpr udiag::record_desc_t TWO_TAILS_RECORD[] = {udiag::make_record("R", 2, TWO_TAILS_IDS)};

inline constexpr udiag::field_desc_t BAD_ALIGN_FIELDS[] = {
    udiag::field("A", udiag::TYPE_STRING, 3, 8),
};
inline constexpr udiag::record_desc_t BAD_ALIGN_RECORD[] = {udiag::make_record("R", 2, BAD_ONE_FIELD)};

inline constexpr udiag::field_desc_t BAD_NAME_FIELDS[] = {udiag::field_uint(nullptr, 0, 8)};

inline constexpr udiag::field_desc_t GOOD_FIELDS[] = {udiag::field_uint("A", 0, 8)};
inline constexpr udiag::record_desc_t GOOD_RECORD[] = {udiag::make_record("R", 1, BAD_ONE_FIELD)};

static_assert(udiag::check_schema(udiag::make_desc(GOOD_FIELDS, GOOD_RECORD)) == udiag::SCHEMA_OK);
static_assert(udiag::check_schema(udiag::make_desc(BAD_OUTSIDE_FIELDS, BAD_ONE_BYTE_RECORD)) ==
              udiag::SCHEMA_FIELD_OUTSIDE);
static_assert(udiag::check_schema(udiag::make_desc(BAD_OUTSIDE_FIELDS, BAD_FIELD_ID_RECORD)) ==
              udiag::SCHEMA_BAD_FIELD_ID);
static_assert(udiag::check_schema(udiag::make_desc(BAD_ENUM_FIELDS, BAD_ENUM_RECORD)) == udiag::SCHEMA_BAD_ENUM);
static_assert(udiag::check_schema(udiag::make_desc(BAD_FLOAT_FIELDS, BAD_FLOAT_RECORD)) == udiag::SCHEMA_BAD_TYPE);
static_assert(udiag::check_schema(udiag::make_desc(BAD_TAIL_FIELDS, BAD_TAIL_RECORD)) == udiag::SCHEMA_BAD_TAIL);
static_assert(udiag::check_schema(udiag::make_desc(TWO_TAILS_FIELDS, TWO_TAILS_RECORD)) == udiag::SCHEMA_BAD_TAIL);
static_assert(udiag::check_schema(udiag::make_desc(BAD_ALIGN_FIELDS, BAD_ALIGN_RECORD)) == udiag::SCHEMA_BAD_ALIGN);
static_assert(udiag::check_schema(udiag::make_desc(BAD_NAME_FIELDS, GOOD_RECORD)) == udiag::SCHEMA_BAD_NAME);

/* Постоянная часть записи: до 65535 байт включительно. */
inline constexpr udiag::record_desc_t HUGE_RECORD[] = {udiag::make_record("R", 70000, BAD_ONE_FIELD)};
inline constexpr udiag::record_desc_t JUST_OVER_RECORD[] = {udiag::make_record("R", 65536, BAD_ONE_FIELD)};
inline constexpr udiag::record_desc_t MAX_RECORD[] = {udiag::make_record("R", 65535, BAD_ONE_FIELD)};

static_assert(udiag::check_schema(udiag::make_desc(GOOD_FIELDS, HUGE_RECORD)) == udiag::SCHEMA_TOO_BIG);
static_assert(udiag::check_schema(udiag::make_desc(GOOD_FIELDS, JUST_OVER_RECORD)) == udiag::SCHEMA_TOO_BIG);
static_assert(udiag::check_schema(udiag::make_desc(GOOD_FIELDS, MAX_RECORD)) == udiag::SCHEMA_OK);

/* Одинаковые имена: у двух записей и у двух полей одной записи. */
inline constexpr udiag::record_desc_t DUP_RECORDS[] = {udiag::make_record("R", 1, BAD_ONE_FIELD),
                                                       udiag::make_record("R", 1, BAD_ONE_FIELD)};
inline constexpr udiag::record_desc_t TWO_NAMES_RECORDS[] = {udiag::make_record("R", 1, BAD_ONE_FIELD),
                                                             udiag::make_record("S", 1, BAD_ONE_FIELD)};
inline constexpr udiag::field_desc_t DUP_FIELD_FIELDS[] = {udiag::field_uint("A", 0, 8), udiag::field_uint("A", 8, 8)};
inline constexpr udiag::field_desc_t TWO_FIELD_FIELDS[] = {udiag::field_uint("A", 0, 8), udiag::field_uint("B", 8, 8)};
inline constexpr uint16_t TWO_FIELD_IDS[] = {0, 1};
inline constexpr uint16_t SAME_FIELD_TWICE_IDS[] = {0, 0};
inline constexpr uint16_t SECOND_FIELD_ID[] = {1};
inline constexpr udiag::record_desc_t DUP_FIELD_RECORD[] = {udiag::make_record("R", 2, TWO_FIELD_IDS)};
inline constexpr udiag::record_desc_t SAME_FIELD_TWICE_RECORD[] = {udiag::make_record("R", 2, SAME_FIELD_TWICE_IDS)};
/* Одно имя поля в разных записях - допустимо. */
inline constexpr udiag::record_desc_t SHARED_NAME_RECORDS[] = {udiag::make_record("R", 2, BAD_ONE_FIELD),
                                                               udiag::make_record("S", 2, SECOND_FIELD_ID)};

static_assert(udiag::check_schema(udiag::make_desc(GOOD_FIELDS, DUP_RECORDS)) == udiag::SCHEMA_DUPLICATE_NAME);
static_assert(udiag::check_schema(udiag::make_desc(GOOD_FIELDS, TWO_NAMES_RECORDS)) == udiag::SCHEMA_OK);
static_assert(udiag::check_schema(udiag::make_desc(DUP_FIELD_FIELDS, DUP_FIELD_RECORD)) ==
              udiag::SCHEMA_DUPLICATE_NAME);
static_assert(udiag::check_schema(udiag::make_desc(DUP_FIELD_FIELDS, SAME_FIELD_TWICE_RECORD)) ==
              udiag::SCHEMA_DUPLICATE_NAME);
static_assert(udiag::check_schema(udiag::make_desc(TWO_FIELD_FIELDS, DUP_FIELD_RECORD)) == udiag::SCHEMA_OK);
static_assert(udiag::check_schema(udiag::make_desc(DUP_FIELD_FIELDS, SHARED_NAME_RECORDS)) == udiag::SCHEMA_OK);

/* Перечисление с отрицательным значением: на беззнаковом поле нельзя, на знаковом можно. */
inline constexpr udiag::enum_value_t NEG_VALUES[] = {{0, "a"}, {-1, "b"}};
inline constexpr udiag::enum_value_t POS_VALUES[] = {{0, "a"}, {200, "b"}};
inline constexpr udiag::enum_desc_t NEG_ENUMS[] = {udiag::make_enum(NEG_VALUES)};
inline constexpr udiag::enum_desc_t POS_ENUMS[] = {udiag::make_enum(POS_VALUES)};
inline constexpr udiag::field_desc_t ENUM_UNSIGNED_FIELDS[] = {udiag::field_enum("A", 0, 8, 0)};
inline constexpr udiag::field_desc_t ENUM_SIGNED_FIELDS[] = {udiag::field_int("A", 0, 8).with_enum(0)};

static_assert(udiag::check_schema(udiag::make_desc(NEG_ENUMS, ENUM_UNSIGNED_FIELDS, GOOD_RECORD)) ==
              udiag::SCHEMA_BAD_ENUM);
static_assert(udiag::check_schema(udiag::make_desc(NEG_ENUMS, ENUM_SIGNED_FIELDS, GOOD_RECORD)) == udiag::SCHEMA_OK);
static_assert(udiag::check_schema(udiag::make_desc(POS_ENUMS, ENUM_UNSIGNED_FIELDS, GOOD_RECORD)) == udiag::SCHEMA_OK);

/* Смещение или ширина больше 65535 дают поле TYPE_INVALID (в том числе после пересчёта байт в биты). */
static_assert(udiag::field_uint("A", 65535, 1).type == udiag::TYPE_UINT);
static_assert(udiag::field_uint("A", 0, 65535).type == udiag::TYPE_UINT);
static_assert(udiag::field_uint("A", 65536, 8).type == udiag::TYPE_INVALID);
static_assert(udiag::field_uint("A", 0, 65536).type == udiag::TYPE_INVALID);
static_assert(udiag::field_int("A", 0xFFFFFFFFu, 8).type == udiag::TYPE_INVALID);
static_assert(udiag::field_float("A", 70000).type == udiag::TYPE_INVALID);
static_assert(udiag::field("A", udiag::TYPE_UINT, 70000, 8).type == udiag::TYPE_INVALID);
static_assert(udiag::field_string("A", 1, 8191).type == udiag::TYPE_STRING);
static_assert(udiag::field_string("A", 8192, 1).type == udiag::TYPE_INVALID);
static_assert(udiag::field_string("A", 0, 8192).type == udiag::TYPE_INVALID);
static_assert(udiag::field_string("A", 0x20000000u, 1).type == udiag::TYPE_INVALID);
static_assert(udiag::field_string("A", 0, 0x20000000u).type == udiag::TYPE_INVALID);
static_assert(udiag::field_text("A", 8191).type == udiag::TYPE_STRING);
static_assert(udiag::field_text("A", 8192).type == udiag::TYPE_INVALID);

inline constexpr udiag::field_desc_t HUGE_OFFSET_FIELDS[] = {udiag::field_uint("A", 65536, 8)};
inline constexpr udiag::field_desc_t HUGE_WIDTH_FIELDS[] = {udiag::field_uint("A", 0, 70000)};
inline constexpr udiag::field_desc_t HUGE_STRING_FIELDS[] = {udiag::field_string("A", 0, 9000)};

static_assert(udiag::check_schema(udiag::make_desc(HUGE_OFFSET_FIELDS, GOOD_RECORD)) == udiag::SCHEMA_BAD_TYPE);
static_assert(udiag::check_schema(udiag::make_desc(HUGE_WIDTH_FIELDS, GOOD_RECORD)) == udiag::SCHEMA_BAD_TYPE);
static_assert(udiag::check_schema(udiag::make_desc(HUGE_STRING_FIELDS, GOOD_RECORD)) == udiag::SCHEMA_BAD_TYPE);

/* CRC-32 (хеш схемы) считается по таблице: эталон из zlib. */
inline constexpr uint8_t CRC_CHECK_TEXT[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};

static_assert(udiag::detail::crc32(CRC_CHECK_TEXT, 9) == 0xCBF43926u);
static_assert(udiag::detail::crc32(CRC_CHECK_TEXT, 0) == 0u);
static_assert(udiag::detail::crc32(CRC_CHECK_TEXT, 1) == 0x83DCEFB7u);

/* Двоичные образы double при компиляции. Денормализованные числа - нулём (так задумано). */
static_assert(udiag::detail::f64_bits(std::numeric_limits<double>::max()) == 0x7FEFFFFFFFFFFFFFull);
static_assert(udiag::detail::f64_bits(-std::numeric_limits<double>::max()) == 0xFFEFFFFFFFFFFFFFull);
static_assert(udiag::detail::f64_bits(std::numeric_limits<double>::min()) == 0x0010000000000000ull);
static_assert(udiag::detail::f64_bits(1.0 + std::numeric_limits<double>::epsilon()) == 0x3FF0000000000001ull);
static_assert(udiag::detail::f64_bits(1.0) == 0x3FF0000000000000ull);
static_assert(udiag::detail::f64_bits(-2.0) == 0xC000000000000000ull);
static_assert(udiag::detail::f64_bits(0.1) == 0x3FB999999999999Aull);
static_assert(udiag::detail::f64_bits(0.5) == 0x3FE0000000000000ull);
static_assert(udiag::detail::f64_bits(0.0) == 0ull);
static_assert(udiag::detail::f64_bits(-0.0) == 0ull);

/*
 * Схема, в которой поля разных записей лежат по одним и тем же смещениям: писатель
 * не должен путать запись с чужим полем, которое "тоже помещается".
 */
enum overlap_field : uint16_t {
    OV_A, // целое без знака, байт 0
    OV_B, // float, байты 0..3
    OV_S, // строка 4 байта, байты 0..3
    OV_C, // целое со знаком, байт 1
    OV_T, // строка до конца записи, с байта 4
};

inline constexpr udiag::field_desc_t OVERLAP_FIELDS[] = {
    udiag::field_uint("A", 0, 8),
    udiag::field_float("B", 0),
    udiag::field_string("S", 0, 4),
    udiag::field_int("C", 8, 8),
    udiag::field_text("T", 4),
};
inline constexpr uint16_t OV_R1_FIELDS[] = {OV_A, OV_C};
inline constexpr uint16_t OV_R2_FIELDS[] = {OV_B};
inline constexpr uint16_t OV_R3_FIELDS[] = {OV_S};
inline constexpr uint16_t OV_R4_FIELDS[] = {OV_A, OV_T};
inline constexpr udiag::record_desc_t OVERLAP_RECORDS[] = {
    udiag::make_record("R1", 4, OV_R1_FIELDS),
    udiag::make_record("R2", 4, OV_R2_FIELDS),
    udiag::make_record("R3", 4, OV_R3_FIELDS),
    udiag::make_record("R4", 4, OV_R4_FIELDS),
};

UDIAG_SCHEMA_NO_ENUMS(OVERLAP, OVERLAP_FIELDS, OVERLAP_RECORDS);

/* ---------- помощники ---------- */

constexpr uint16_t SOURCE = 7;
constexpr uint64_t TIME = 1000000;

Bytes schemaBody()
{
    return Bytes(SCHEMA.body, SCHEMA.body + SCHEMA.body_size);
}

udiagrx::Schema parsedSchema()
{
    udiagrx::Schema s;
    const Bytes body = schemaBody();

    if (!udiagrx::parseSchemaBody(body.data(), body.size(), s)) {
        qFatal("test schema is not parsed");
    }

    return s;
}

/* Все сообщения схемы при потолке maxMessage. */
std::vector<Bytes> schemaMessages(const char *name, const size_t maxMessage, const uint16_t firstSeq = 0)
{
    std::vector<Bytes> out;
    const size_t parts = udiag::schema_parts(SCHEMA, name, maxMessage);

    for (size_t part = 0; part < parts; part++) {
        Bytes msg(maxMessage);
        const size_t len = udiag::build_schema_message(
            msg.data(), maxMessage, SCHEMA, {SOURCE, static_cast<uint16_t>(firstSeq + part), TIME}, name, part);

        msg.resize(len);
        out.push_back(msg);
    }

    return out;
}

/* Подаёт сообщение схемы в сборщик. */
bool feedMessage(udiagrx::SchemaAssembler &a, const Bytes &msg, udiagrx::Schema &schema, std::string &name)
{
    udiagrx::Header h;

    if (!udiagrx::parseHeader(msg.data(), msg.size(), h) || h.type != udiag::MSG_SCHEMA) {
        return false;
    }

    return a.feed(h, msg.data() + udiag::HEADER_SIZE, msg.size() - udiag::HEADER_SIZE, schema, name);
}

struct Item {
    bool isMark = false;
    uint8_t id = 0;
    Bytes payload;
    uint32_t low = 0;
};

std::vector<Item> itemsOf(const uint8_t *msg, const size_t size)
{
    std::vector<Item> items;

    udiagrx::forEachItem(
        msg + udiag::HEADER_SIZE, size - udiag::HEADER_SIZE,
        [&](const uint8_t id, const uint8_t *p, const size_t len) {
            Item it;

            it.id = id;
            it.payload.assign(p, p + len);
            items.push_back(it);
        },
        [&](const uint32_t low) {
            Item it;

            it.isMark = true;
            it.low = low;
            items.push_back(it);
        });

    return items;
}

/* Сообщение данных с одной записью; fill заполняет её. */
template <class Fill>
Bytes oneRecord(const size_t record, Fill &&fill, const size_t capacity = 512)
{
    Bytes buf(capacity);
    udiag::data_writer w(SCHEMA, buf.data(), buf.size(), {SOURCE, 1, TIME});

    if (w.begin(record)) {
        fill(w);
        w.end();
    }

    buf.resize(w.size());

    return buf;
}

/* Полезная нагрузка первой записи сообщения. */
Bytes firstPayload(const Bytes &msg)
{
    const std::vector<Item> items = itemsOf(msg.data(), msg.size());

    return items.empty() ? Bytes() : items[0].payload;
}

/* ---------- ручная сборка тела схемы ---------- */

struct Builder {
    Bytes b;

    Builder &u8(const uint8_t v)
    {
        b.push_back(v);

        return *this;
    }

    Builder &u16(const uint16_t v)
    {
        b.push_back(static_cast<uint8_t>(v));
        b.push_back(static_cast<uint8_t>(v >> 8));

        return *this;
    }

    Builder &u32(const uint32_t v)
    {
        u16(static_cast<uint16_t>(v));

        return u16(static_cast<uint16_t>(v >> 16));
    }

    Builder &name(const std::string &s)
    {
        u8(static_cast<uint8_t>(s.size()));
        b.insert(b.end(), s.begin(), s.end());

        return *this;
    }

    Builder &f64(const double v)
    {
        uint64_t bits = 0;

        std::memcpy(&bits, &v, sizeof(bits));

        return u32(static_cast<uint32_t>(bits)).u32(static_cast<uint32_t>(bits >> 32));
    }

    Builder &raw(const Bytes &v)
    {
        b.insert(b.end(), v.begin(), v.end());

        return *this;
    }
};

/* Одна запись: id 0, имя "R", постоянная часть 8 байт, одно поле с номером 0. */
Bytes standardRecords()
{
    return Builder().u8(1).u8(0).name("R").u16(8).u16(1).u16(0).b;
}

/* Атрибут: код, длина, данные. */
Bytes attr(const uint8_t code, const Bytes &data)
{
    Builder a;

    a.u8(code).u8(static_cast<uint8_t>(data.size())).raw(data);

    return a.b;
}

Bytes concat(const Bytes &a, const Bytes &b)
{
    Bytes r = a;

    r.insert(r.end(), b.begin(), b.end());

    return r;
}

/*
 * Тело с одним полем "F". enums - сколько перечислений (0 или 1: два значения a, b);
 * attrs - готовые атрибуты, attrCount - число атрибутов в счётчике поля.
 */
Bytes oneFieldBody(const uint8_t type, const uint16_t offset, const uint16_t width, const Bytes &attrs = {},
                   const uint8_t attrCount = 0, const int enums = 0, const Bytes &records = standardRecords())
{
    Builder b;

    b.u8(static_cast<uint8_t>(enums));

    if (enums > 0) {
        b.u16(2).u32(0).name("a").u32(1).name("b");
    }

    b.u16(1).name("F").u8(type).u16(offset).u16(width).u8(attrCount).raw(attrs);
    b.raw(records);

    return b.b;
}

bool parses(const Bytes &body)
{
    udiagrx::Schema s;

    return udiagrx::parseSchemaBody(body.data(), body.size(), s);
}

struct FieldDef {
    std::string name;
    uint8_t type;
    uint16_t offset;
    uint16_t width;
};

/* Запись: rec_id, имя, постоянная часть и номера полей. */
Bytes recordDef(const uint8_t id, const std::string &name, const uint16_t payload, const std::vector<uint16_t> &ids)
{
    Builder b;

    b.u8(id).name(name).u16(payload).u16(static_cast<uint16_t>(ids.size()));

    for (const uint16_t field : ids) {
        b.u16(field);
    }

    return b.b;
}

/* Тело без перечислений и атрибутов: таблица полей и готовые записи. */
Bytes bodyOf(const std::vector<FieldDef> &fields, const std::vector<Bytes> &records)
{
    Builder b;

    b.u8(0).u16(static_cast<uint16_t>(fields.size()));

    for (const FieldDef &f : fields) {
        b.name(f.name).u8(f.type).u16(f.offset).u16(f.width).u8(0);
    }

    b.u8(static_cast<uint8_t>(records.size()));

    for (const Bytes &r : records) {
        b.raw(r);
    }

    return b.b;
}

/* Сообщение схемы из одной части с произвольным телом (хеш - честный CRC-32 тела). */
Bytes handmadeSchemaMessage(const Bytes &body, const char *deviceName, const uint16_t source, const uint16_t seq,
                            const uint64_t time)
{
    Bytes msg(udiag::HEADER_SIZE);

    udiag::put_header(msg.data(), udiag::MSG_SCHEMA, udiagrx::crc32(body.data(), body.size()), {source, seq, time});
    msg.push_back(0);
    msg.push_back(1);
    msg.push_back(static_cast<uint8_t>(std::strlen(deviceName)));
    msg.insert(msg.end(), deviceName, deviceName + std::strlen(deviceName));
    msg.insert(msg.end(), body.begin(), body.end());

    return msg;
}

/* ---------- кадры ---------- */

Bytes frameOf(const Bytes &msg)
{
    Bytes out(udiag::frame_max_size(msg.size()));
    const size_t len = udiag::frame_encode(msg.data(), msg.size(), out.data(), out.size());

    out.resize(len);

    return out;
}

/* Детерминированный генератор для сообщений с нулями. */
Bytes pseudoRandom(const size_t size, uint32_t seed, const int zeroEvery)
{
    Bytes out(size);

    for (size_t i = 0; i < size; i++) {
        seed = seed * 1664525u + 1013904223u;
        out[i] = static_cast<uint8_t>(seed >> 24);

        if (zeroEvery > 0 && ((seed >> 8) % static_cast<uint32_t>(zeroEvery)) == 0) {
            out[i] = 0;
        }
    }

    return out;
}

Bytes noZeros(const size_t size)
{
    Bytes out(size);

    for (size_t i = 0; i < size; i++) {
        out[i] = static_cast<uint8_t>(1 + (i % 255));
    }

    return out;
}

std::vector<Bytes> decodeAll(udiagrx::FrameDecoder &dec, const Bytes &stream, const size_t chunk = 0)
{
    std::vector<Bytes> out;
    const auto on = [&out](const uint8_t *p, const size_t n) { out.emplace_back(p, p + n); };

    if (chunk == 0) {
        dec.feed(stream.data(), stream.size(), on);

        return out;
    }

    for (size_t pos = 0; pos < stream.size(); pos += chunk) {
        dec.feed(stream.data() + pos, std::min(chunk, stream.size() - pos), on);
    }

    return out;
}

uint64_t bitsOf(const double v)
{
    uint64_t b = 0;

    std::memcpy(&b, &v, sizeof(b));

    return b;
}

} // namespace

class TstUdiag : public QObject
{
    Q_OBJECT

private slots:
    /* ---------- заголовок ---------- */

    void headerAllFields()
    {
        uint8_t buf[udiag::HEADER_SIZE];

        udiag::put_header(buf, udiag::MSG_DATA, 0xCAFEBABEu, {0x1234, 0xBEEF, 0x0123456789ABCDEFull});

        QVERIFY(udiagrx::isMessage(buf, sizeof(buf)));

        udiagrx::Header h;

        QVERIFY(udiagrx::parseHeader(buf, sizeof(buf), h));
        QCOMPARE(int(h.version), 2);
        QCOMPARE(int(h.type), int(udiag::MSG_DATA));
        QCOMPARE(h.schemaHash, 0xCAFEBABEu);
        QCOMPARE(int(h.source), 0x1234);
        QCOMPARE(int(h.seq), 0xBEEF);
        QVERIFY(h.timeUs == 0x0123456789ABCDEFull);

        udiag::put_header(buf, udiag::MSG_SCHEMA, 0, {0, 0, 0});
        QVERIFY(udiagrx::parseHeader(buf, sizeof(buf), h));
        QCOMPARE(int(h.type), int(udiag::MSG_SCHEMA));
    }

    void headerRejected()
    {
        uint8_t buf[udiag::HEADER_SIZE];
        udiagrx::Header h;

        udiag::put_header(buf, udiag::MSG_DATA, 1, {1, 2, 3});

        /* Короткий буфер. */
        QVERIFY(!udiagrx::parseHeader(buf, udiag::HEADER_SIZE - 1, h));
        QVERIFY(!udiagrx::parseHeader(buf, 0, h));

        /* Плохая сигнатура. */
        uint8_t bad[udiag::HEADER_SIZE];

        std::memcpy(bad, buf, sizeof(bad));
        bad[0] ^= 1;
        QVERIFY(!udiagrx::parseHeader(bad, sizeof(bad), h));
        QVERIFY(!udiagrx::isMessage(bad, sizeof(bad)));

        std::memcpy(bad, buf, sizeof(bad));
        bad[1] ^= 1;
        QVERIFY(!udiagrx::parseHeader(bad, sizeof(bad), h));

        /* Версия 1: сигнатура та же, разбора нет. */
        std::memcpy(bad, buf, sizeof(bad));
        bad[2] = 1;
        QVERIFY(udiagrx::isMessage(bad, sizeof(bad)));
        QVERIFY(!udiagrx::parseHeader(bad, sizeof(bad), h));

        QVERIFY(!udiagrx::isMessage(buf, 1));
        QVERIFY(!udiagrx::isMessage(buf, 0));
    }

    /* ---------- схема ---------- */

    void schemaMatchesDescription()
    {
        const udiagrx::Schema s = parsedSchema();

        QCOMPARE(s.hash, SCHEMA.hash);
        QCOMPARE(s.hash, udiagrx::crc32(SCHEMA.body, SCHEMA.body_size));

        /* Перечисления: имена от нуля и явные значения. */
        QCOMPARE(int(s.enums.size()), 2);
        QCOMPARE(int(s.enums[E_MODE].values.size()), 3);
        QCOMPARE(int(s.enums[E_MODE].values[2].first), 2);
        QCOMPARE(s.enums[E_MODE].values[2].second, std::string("cool"));
        QCOMPARE(int(s.enums[E_FAULT].values.size()), 4);
        QCOMPARE(int(s.enums[E_FAULT].values[2].first), -5);
        QCOMPARE(s.enums[E_FAULT].values[2].second, std::string("neg"));
        QCOMPARE(*s.enums[E_FAULT].nameOf(-5), std::string("neg"));
        QCOMPARE(*s.enums[E_FAULT].nameOf(32), std::string("overheat"));
        QCOMPARE(*s.enums[E_MODE].nameOf(1), std::string("heat"));
        QVERIFY(s.enums[E_MODE].nameOf(3) == nullptr);
        QVERIFY(s.enums[E_MODE].nameOf(-1) == nullptr);
        QVERIFY(s.enums[E_FAULT].nameOf(int64_t(1) << 32) == nullptr);

        /* Поля. */
        QCOMPARE(int(s.fields.size()), int(sizeof(FIELDS) / sizeof(FIELDS[0])));

        const udiagrx::FieldDesc &mode = s.fields[F_MODE];

        QCOMPARE(mode.name, std::string("MODE"));
        QCOMPARE(int(mode.type), int(udiag::TYPE_UINT));
        QCOMPARE(int(mode.bitOffset), 0);
        QCOMPARE(int(mode.bitWidth), 8);
        QCOMPARE(mode.enumId, int(E_MODE));
        QVERIFY(mode.unit.empty());
        QCOMPARE(mode.scale, 1.0);
        QCOMPARE(mode.offset, 0.0);
        QCOMPARE(int(mode.format), int(udiag::FORMAT_DEC));
        QVERIFY(!mode.isTail());

        QCOMPARE(s.fields[F_FAULT].enumId, int(E_FAULT));
        QCOMPARE(int(s.fields[F_FAULT].type), int(udiag::TYPE_INT));
        QCOMPARE(s.fields[F_BIT].enumId, -1);
        QCOMPARE(int(s.fields[F_BIT].bitWidth), 1);
        QCOMPARE(int(s.fields[F_I5].type), int(udiag::TYPE_INT));
        QCOMPARE(int(s.fields[F_I5].bitOffset), 37);
        QCOMPARE(int(s.fields[F_U64].bitWidth), 64);
        QCOMPARE(int(s.fields[F_FLOAT].type), int(udiag::TYPE_FLOAT));
        QCOMPARE(int(s.fields[F_FLOAT].bitWidth), 32);
        QCOMPARE(int(s.fields[F_DOUBLE].bitWidth), 64);
        QCOMPARE(int(s.fields[F_FLOAT_ODD].bitOffset), 345);
        QCOMPARE(int(s.fields[F_SERIAL].type), int(udiag::TYPE_STRING));
        QCOMPARE(int(s.fields[F_SERIAL].bitOffset), 384);
        QCOMPARE(int(s.fields[F_SERIAL].bitWidth), 64);
        QVERIFY(!s.fields[F_SERIAL].isTail());
        QVERIFY(s.fields[F_TEXT].isTail());
        QCOMPARE(int(s.fields[F_TEXT].bitOffset), 16);

        /* Атрибуты. */
        QCOMPARE(int(s.fields[F_HEX].format), int(udiag::FORMAT_HEX));
        QCOMPARE(s.fields[F_HEX].unit, std::string("x"));
        QCOMPARE(int(s.fields[F_BIN].format), int(udiag::FORMAT_BIN));
        QCOMPARE(s.fields[F_SCALED].unit, std::string("mV"));
        QCOMPARE(s.fields[F_SCALED].scale, 3300.0 / 4096.0);
        QCOMPARE(s.fields[F_SCALED].offset, -1.5);

        /* Записи. */
        QCOMPARE(int(s.records.size()), 3);
        QCOMPARE(s.records[REC_ALL].name, std::string("ALL"));
        QCOMPARE(int(s.records[REC_ALL].payloadSize), 56);
        QCOMPARE(int(s.records[REC_ALL].fields.size()), int(sizeof(ALL_FIELDS) / sizeof(ALL_FIELDS[0])));
        QCOMPARE(int(s.records[REC_LOG].fields[1]), int(F_TEXT));
        QCOMPARE(int(s.records[REC_LOG].id), int(REC_LOG));
        QVERIFY(s.record(REC_ATTR) != nullptr);
        QCOMPARE(s.record(REC_ATTR)->name, std::string("ATTR"));
        QVERIFY(s.record(3) == nullptr);
        QVERIFY(s.record(255) == nullptr);
    }

    void schemaFloatAttributesDefaults()
    {
        /* Масштаб и смещение задаются парой; по умолчанию 1 и 0. */
        const udiagrx::Schema s = parsedSchema();

        QCOMPARE(s.fields[F_U7].scale, 1.0);
        QCOMPARE(s.fields[F_U7].offset, 0.0);
    }

    void schemaFromParts_data()
    {
        QTest::addColumn<int>("maxMessage");
        QTest::addColumn<QString>("name");
        QTest::addColumn<int>("order"); // 0 прямой, 1 обратный, 2 со сдвигом

        QTest::newRow("one part") << 1400 << "UTR 5/A" << 0;
        QTest::newRow("one part empty name") << 1400 << "" << 0;
        QTest::newRow("small reverse") << 200 << "dev" << 1;
        QTest::newRow("many parts forward") << 40 << "dev" << 0;
        QTest::newRow("many parts reverse") << 40 << "dev" << 1;
        QTest::newRow("many parts rotated") << 40 << "dev" << 2;
        QTest::newRow("long name") << 120 << "a rather long device name 0123456789" << 2;
    }

    void schemaFromParts()
    {
        QFETCH(int, maxMessage);
        QFETCH(QString, name);
        QFETCH(int, order);

        const std::string nameStd = name.toStdString();
        const std::vector<Bytes> msgs = schemaMessages(nameStd.c_str(), size_t(maxMessage));
        const size_t n = msgs.size();

        QVERIFY(n >= 1);

        if (maxMessage <= 200) {
            QVERIFY(n > 1);
        }

        std::vector<size_t> idx(n);

        for (size_t i = 0; i < n; i++) {
            idx[i] = (order == 1) ? n - 1 - i : (order == 2 ? (i + n / 2) % n : i);
        }

        udiagrx::SchemaAssembler a;
        udiagrx::Schema s;
        std::string devName = "untouched";

        for (size_t i = 0; i < n; i++) {
            const bool done = feedMessage(a, msgs[idx[i]], s, devName);

            QCOMPARE(done, i + 1 == n);
        }

        QCOMPARE(devName, nameStd);
        QCOMPARE(s.hash, SCHEMA.hash);
        QCOMPARE(int(s.fields.size()), int(sizeof(FIELDS) / sizeof(FIELDS[0])));
        QCOMPARE(int(s.records.size()), 3);
        QCOMPARE(s.fields[F_SCALED].scale, 3300.0 / 4096.0);
    }

    void schemaRepeatedPart()
    {
        const std::vector<Bytes> msgs = schemaMessages("dev", 60);
        const size_t n = msgs.size();

        QVERIFY(n > 3);

        udiagrx::SchemaAssembler a;
        udiagrx::Schema s;
        std::string name;

        /* Часть 0 дважды, часть 1 дважды подряд, потом остальные: не готово, пока нет всех. */
        QVERIFY(!feedMessage(a, msgs[0], s, name));
        QVERIFY(!feedMessage(a, msgs[0], s, name));
        QVERIFY(!feedMessage(a, msgs[1], s, name));
        QVERIFY(!feedMessage(a, msgs[1], s, name));

        for (size_t i = 2; i < n; i++) {
            QCOMPARE(feedMessage(a, msgs[i], s, name), i + 1 == n);
        }

        QCOMPARE(name, std::string("dev"));

        /* Схема, повторённая целиком (периодическая рассылка), собирается снова. */
        for (size_t i = 0; i < n; i++) {
            QCOMPARE(feedMessage(a, msgs[i], s, name), i + 1 == n);
        }
    }

    void schemaRestartOnOtherHashOrCount()
    {
        const std::vector<Bytes> msgs = schemaMessages("dev", 60);
        udiagrx::SchemaAssembler a;
        udiagrx::Schema s;
        std::string name;

        /* Начало "чужой" схемы: другой хеш, тоже несколько частей. */
        Bytes foreign = msgs[0];

        foreign[4] ^= 0xFF;
        QVERIFY(!feedMessage(a, foreign, s, name));
        QVERIFY(!feedMessage(a, msgs[1], s, name)); // другой хеш: сборка началась заново

        for (size_t i = 0; i < msgs.size(); i++) {
            QCOMPARE(feedMessage(a, msgs[i], s, name), i + 1 == msgs.size());
        }

        /* Другое число частей при том же хеше. */
        const std::vector<Bytes> big = schemaMessages("dev", 1400);
        const std::vector<Bytes> small = schemaMessages("dev", 60);

        QVERIFY(!feedMessage(a, small[0], s, name));
        QVERIFY(feedMessage(a, big[0], s, name));
    }

    void schemaCorruptedBodyIsRejected()
    {
        for (const size_t maxMessage : {size_t(1400), size_t(60)}) {
            std::vector<Bytes> msgs = schemaMessages("dev", maxMessage);
            const size_t last = msgs.size() - 1;
            const size_t bodyStart = udiag::HEADER_SIZE + 3 + 3;

            msgs[last][bodyStart] ^= 0x01;

            udiagrx::SchemaAssembler a;
            udiagrx::Schema s;
            std::string name;
            bool done = false;

            for (const Bytes &m : msgs) {
                done = feedMessage(a, m, s, name);
            }

            QVERIFY(!done);

            /* Тело не сошлось с хешем: схема отвергнута и сосчитана. */
            QCOMPARE(int(a.rejected()), 1);

            /* После неудачи сборка сброшена: целая схема принимается. */
            const std::vector<Bytes> good = schemaMessages("dev", maxMessage);

            for (size_t i = 0; i < good.size(); i++) {
                QCOMPARE(feedMessage(a, good[i], s, name), i + 1 == good.size());
            }

            QCOMPARE(int(a.rejected()), 1);
        }
    }

    void schemaBadPartFields()
    {
        udiagrx::SchemaAssembler a;
        udiagrx::Schema s;
        std::string name;
        udiagrx::Header h;

        h.schemaHash = 1;

        const Bytes partOutOfRange = {2, 2, 0, 1, 2, 3};
        const Bytes noParts = {0, 0, 0, 1, 2, 3};
        const Bytes tooShort = {0, 1};
        const Bytes nameOverrun = {0, 1, 5, 'a', 'b'};

        QVERIFY(!a.feed(h, partOutOfRange.data(), partOutOfRange.size(), s, name));
        QVERIFY(!a.feed(h, noParts.data(), noParts.size(), s, name));
        QVERIFY(!a.feed(h, tooShort.data(), tooShort.size(), s, name));
        QVERIFY(!a.feed(h, nameOverrun.data(), nameOverrun.size(), s, name));
        QVERIFY(!a.feed(h, nullptr, 0, s, name));

        /* Одна часть с неверным хешем и мусорным телом. */
        const Bytes junk = {0, 1, 0, 1, 2, 3};

        QVERIFY(!a.feed(h, junk.data(), junk.size(), s, name));
    }

    void schemaSinglePartBodyParseFailure()
    {
        /* Хеш сходится, но тело - не схема: false и сборка сброшена. */
        const Bytes body = {1, 2, 3};
        Bytes part = {0, 1, 0};

        part.insert(part.end(), body.begin(), body.end());

        udiagrx::Header h;

        h.schemaHash = udiagrx::crc32(body.data(), body.size());

        udiagrx::SchemaAssembler a;
        udiagrx::Schema s;
        std::string name;

        QVERIFY(!a.feed(h, part.data(), part.size(), s, name));
        QCOMPARE(int(a.rejected()), 1);
    }

    void schemaRejectedCounter()
    {
        udiagrx::Schema s;
        std::string name;

        /* Честная схема и недособранная схема ничего не отвергают. */
        {
            udiagrx::SchemaAssembler a;
            const std::vector<Bytes> msgs = schemaMessages("dev", 60);

            QVERIFY(msgs.size() > 2);
            QVERIFY(!feedMessage(a, msgs[0], s, name));
            QVERIFY(!feedMessage(a, msgs[1], s, name));
            QCOMPARE(int(a.rejected()), 0);

            for (size_t i = 2; i < msgs.size(); i++) {
                feedMessage(a, msgs[i], s, name);
            }

            QCOMPARE(int(a.rejected()), 0);
        }

        /* Испорченные заголовки частей - не схема, а мусор: не считаются. */
        {
            udiagrx::SchemaAssembler a;
            udiagrx::Header h;
            const Bytes outOfRange = {2, 2, 0, 1, 2, 3};

            h.schemaHash = 1;
            QVERIFY(!a.feed(h, outOfRange.data(), outOfRange.size(), s, name));
            QCOMPARE(int(a.rejected()), 0);
        }

        /* Хеш сошёлся, тело разобрать нельзя: две записи с одним именем. */
        {
            udiagrx::SchemaAssembler a;
            const uint8_t U = udiag::TYPE_UINT;
            const Bytes dup = bodyOf({{"F", U, 0, 8}}, {recordDef(0, "R", 8, {0}), recordDef(1, "R", 8, {0})});
            const Bytes ok = bodyOf({{"F", U, 0, 8}}, {recordDef(0, "R", 8, {0}), recordDef(1, "S", 8, {0})});

            QVERIFY(!feedMessage(a, handmadeSchemaMessage(dup, "d", 1, 0, TIME), s, name));
            QCOMPARE(int(a.rejected()), 1);

            /* Сборка не залипла: корректное тело принимается, счётчик не растёт. */
            QVERIFY(feedMessage(a, handmadeSchemaMessage(ok, "d", 1, 1, TIME), s, name));
            QCOMPARE(name, std::string("d"));
            QCOMPARE(int(a.rejected()), 1);
        }
    }

    void schemaBodySizeIsLimited()
    {
        /* Часть без имени устройства: номер, число частей, нулевая длина имени и chunk байт тела. */
        const auto part = [](const uint8_t number, const uint8_t parts, const size_t chunk) {
            Bytes p = {number, parts, 0};

            p.resize(3 + chunk, 0x55);

            return p;
        };

        udiagrx::Header h;
        udiagrx::Schema s;
        std::string name;

        h.schemaHash = 0x1234;

        QCOMPARE(int(udiagrx::kMaxSchemaBody), 256 * 1024);

        /* 100000 + 100000 + 100000 > 256 КБ: на третьей части сборка сбрасывается. */
        {
            udiagrx::SchemaAssembler a;
            const Bytes p0 = part(0, 3, 100000);
            const Bytes p1 = part(1, 3, 100000);
            const Bytes p2 = part(2, 3, 100000);

            QVERIFY(!a.feed(h, p0.data(), p0.size(), s, name));
            QVERIFY(!a.feed(h, p1.data(), p1.size(), s, name));
            QCOMPARE(int(a.rejected()), 0);
            QVERIFY(!a.feed(h, p2.data(), p2.size(), s, name));
            QCOMPARE(int(a.rejected()), 1);

            /* Сборка сброшена: прежние части забыты, а не ждут последней. */
            const Bytes small = part(2, 3, 10);

            QVERIFY(!a.feed(h, small.data(), small.size(), s, name));
            QCOMPARE(int(a.rejected()), 1);
        }

        /* Ровно kMaxSchemaBody - ещё можно; повтор части заменяет её, а не добавляется; лишний байт - нельзя. */
        {
            udiagrx::SchemaAssembler a;
            const Bytes p0 = part(0, 3, 131072);
            const Bytes p1 = part(1, 3, 131072);
            const Bytes p2 = part(2, 3, 1);

            QVERIFY(!a.feed(h, p0.data(), p0.size(), s, name));
            QVERIFY(!a.feed(h, p1.data(), p1.size(), s, name));
            QVERIFY(!a.feed(h, p0.data(), p0.size(), s, name));
            QVERIFY(!a.feed(h, p1.data(), p1.size(), s, name));
            QCOMPARE(int(a.rejected()), 0);
            QVERIFY(!a.feed(h, p2.data(), p2.size(), s, name));
            QCOMPARE(int(a.rejected()), 1);
        }

        /* Повтор одной и той же большой части много раз память не копит. */
        {
            udiagrx::SchemaAssembler a;
            const Bytes p0 = part(0, 2, 200000);

            for (int i = 0; i < 5; i++) {
                QVERIFY(!a.feed(h, p0.data(), p0.size(), s, name));
            }

            QCOMPARE(int(a.rejected()), 0);

            /* Вторая часть не влезает: 200000 + 100000. */
            const Bytes p1 = part(1, 2, 100000);

            QVERIFY(!a.feed(h, p1.data(), p1.size(), s, name));
            QCOMPARE(int(a.rejected()), 1);
        }

        /* Вмещающаяся, но неверная по хешу схема тоже сосчитана; после отказов настоящая схема собирается. */
        {
            udiagrx::SchemaAssembler a;
            const Bytes p0 = part(0, 2, 100000);
            const Bytes p1 = part(1, 2, 100000);

            QVERIFY(!a.feed(h, p0.data(), p0.size(), s, name));
            QVERIFY(!a.feed(h, p1.data(), p1.size(), s, name));
            QCOMPARE(int(a.rejected()), 1);

            const std::vector<Bytes> msgs = schemaMessages("dev", 60);

            for (size_t i = 0; i < msgs.size(); i++) {
                QCOMPARE(feedMessage(a, msgs[i], s, name), i + 1 == msgs.size());
            }

            QCOMPARE(int(a.rejected()), 1);
        }
    }

    void schemaPartNameCases()
    {
        std::string name = "untouched";

        /* Обычная часть: номер, число частей, имя; после имени идёт тело. */
        const Bytes ok = {1, 3, 4, 'U', 'T', 'R', '5', 9, 9, 9};

        QVERIFY(udiagrx::schemaPartName(ok.data(), ok.size(), name));
        QCOMPARE(name, std::string("UTR5"));

        /* Пустое имя и часть без тела. */
        const Bytes empty = {0, 1, 0};

        QVERIFY(udiagrx::schemaPartName(empty.data(), empty.size(), name));
        QVERIFY(name.empty());

        /* Самое длинное имя. */
        Bytes longName = {0, 1, 255};

        longName.resize(3 + 255, 'x');
        QVERIFY(udiagrx::schemaPartName(longName.data(), longName.size(), name));
        QCOMPARE(int(name.size()), 255);

        /* Имя обрывается, заголовок обрывается. */
        longName.pop_back();
        QVERIFY(!udiagrx::schemaPartName(longName.data(), longName.size(), name));

        const Bytes cutName = {0, 1, 5, 'a', 'b'};

        QVERIFY(!udiagrx::schemaPartName(cutName.data(), cutName.size(), name));
        QVERIFY(!udiagrx::schemaPartName(cutName.data(), 2, name));
        QVERIFY(!udiagrx::schemaPartName(cutName.data(), 1, name));
        QVERIFY(!udiagrx::schemaPartName(cutName.data(), 0, name));
        QVERIFY(!udiagrx::schemaPartName(nullptr, 0, name));

        /* Недопустимый номер: нет частей, номер не меньше числа частей. */
        const Bytes noParts = {0, 0, 0};
        const Bytes outOfRange = {3, 3, 0};
        const Bytes lastOk = {2, 3, 0};

        QVERIFY(!udiagrx::schemaPartName(noParts.data(), noParts.size(), name));
        QVERIFY(!udiagrx::schemaPartName(outOfRange.data(), outOfRange.size(), name));
        QVERIFY(udiagrx::schemaPartName(lastOk.data(), lastOk.size(), name));

        /* То же имя, что отдаёт сборщик, для настоящих сообщений схемы. */
        for (const char *deviceName : {"UTR 5/A", "", "a rather long device name 0123456789"}) {
            for (const Bytes &m : schemaMessages(deviceName, 60)) {
                std::string got;

                QVERIFY(udiagrx::schemaPartName(m.data() + udiag::HEADER_SIZE, m.size() - udiag::HEADER_SIZE, got));
                QCOMPARE(got, std::string(deviceName));
            }
        }
    }

    /* ---------- отказы parseSchemaBody ---------- */

    void bodyBaselineAccepted()
    {
        QVERIFY(parses(oneFieldBody(udiag::TYPE_UINT, 0, 8)));
        QVERIFY(parses(oneFieldBody(udiag::TYPE_INT, 3, 64)));
        QVERIFY(parses(oneFieldBody(udiag::TYPE_FLOAT, 0, 32)));
        QVERIFY(parses(oneFieldBody(udiag::TYPE_FLOAT, 5, 64)));
        /* Строка до конца записи стоит сразу за постоянной частью (в стандартной записи это 8 байт). */
        QVERIFY(parses(oneFieldBody(udiag::TYPE_STRING, 64, 0)));
        QVERIFY(parses(oneFieldBody(udiag::TYPE_STRING, 8, 16)));
    }

    void bodyTailStringMustFollowFixedPart()
    {
        const uint8_t S = udiag::TYPE_STRING;
        const uint8_t U = udiag::TYPE_UINT;

        /* Образец: постоянная часть 8 байт, строка с бита 64. */
        QVERIFY(parses(bodyOf({{"T", S, 64, 0}}, {recordDef(0, "R", 8, {0})})));

        /* Не сразу за постоянной частью: раньше, позже, в её начале. */
        QVERIFY(!parses(bodyOf({{"T", S, 8, 0}}, {recordDef(0, "R", 8, {0})})));
        QVERIFY(!parses(bodyOf({{"T", S, 56, 0}}, {recordDef(0, "R", 8, {0})})));
        QVERIFY(!parses(bodyOf({{"T", S, 72, 0}}, {recordDef(0, "R", 8, {0})})));
        QVERIFY(!parses(bodyOf({{"T", S, 0, 0}}, {recordDef(0, "R", 8, {0})})));

        /* Пустая постоянная часть: строка с нуля. */
        QVERIFY(parses(bodyOf({{"T", S, 0, 0}}, {recordDef(0, "R", 0, {0})})));
        QVERIFY(!parses(bodyOf({{"T", S, 8, 0}}, {recordDef(0, "R", 0, {0})})));

        /* Две строки "до конца записи" в одной записи. */
        QVERIFY(!parses(bodyOf({{"A", S, 64, 0}, {"B", S, 64, 0}}, {recordDef(0, "R", 8, {0, 1})})));

        /* Строка заданной ширины рядом с ней - допустима. */
        QVERIFY(parses(bodyOf({{"A", S, 0, 32}, {"T", S, 64, 0}}, {recordDef(0, "R", 8, {0, 1})})));
        QVERIFY(parses(bodyOf({{"A", U, 0, 8}, {"T", S, 64, 0}}, {recordDef(0, "R", 8, {0, 1})})));

        /* В разных записях у каждой своя строка; одно поле можно разделить между записями с той же длиной. */
        QVERIFY(parses(bodyOf({{"A", S, 64, 0}, {"B", S, 32, 0}},
                              {recordDef(0, "R", 8, {0}), recordDef(1, "S", 4, {1})})));
        QVERIFY(parses(bodyOf({{"A", S, 64, 0}}, {recordDef(0, "R", 8, {0}), recordDef(1, "S", 8, {0})})));

        /* Одно поле-строка, но у второй записи постоянная часть другой длины: там оно не на месте. */
        QVERIFY(!parses(bodyOf({{"A", S, 64, 0}}, {recordDef(0, "R", 8, {0}), recordDef(1, "S", 4, {0})})));

        /* Порядок полей в записи не важен. */
        QVERIFY(parses(bodyOf({{"A", U, 0, 8}, {"T", S, 64, 0}}, {recordDef(0, "R", 8, {1, 0})})));
    }

    void bodyDuplicateNamesAreRejected()
    {
        const uint8_t U = udiag::TYPE_UINT;

        /* Две записи с одним именем (rec_id разные). */
        QVERIFY(!parses(bodyOf({{"F", U, 0, 8}}, {recordDef(0, "R", 8, {0}), recordDef(1, "R", 8, {0})})));
        QVERIFY(parses(bodyOf({{"F", U, 0, 8}}, {recordDef(0, "R", 8, {0}), recordDef(1, "S", 8, {0})})));
        QVERIFY(parses(bodyOf({{"F", U, 0, 8}}, {recordDef(0, "R", 8, {0}), recordDef(1, "r", 8, {0})})));

        /* Два поля с одним именем в одной записи. */
        QVERIFY(!parses(bodyOf({{"F", U, 0, 8}, {"F", U, 8, 8}}, {recordDef(0, "R", 8, {0, 1})})));
        QVERIFY(parses(bodyOf({{"F", U, 0, 8}, {"G", U, 8, 8}}, {recordDef(0, "R", 8, {0, 1})})));

        /* Одно и то же поле дважды в одной записи - тоже повтор имени. */
        QVERIFY(!parses(bodyOf({{"F", U, 0, 8}}, {recordDef(0, "R", 8, {0, 0})})));

        /* В разных записях одинаковые имена полей допустимы, как и общее поле. */
        QVERIFY(parses(bodyOf({{"F", U, 0, 8}, {"F", U, 8, 8}}, {recordDef(0, "R", 8, {0}), recordDef(1, "S", 8, {1})})));
        QVERIFY(parses(bodyOf({{"F", U, 0, 8}}, {recordDef(0, "R", 8, {0}), recordDef(1, "S", 8, {0})})));
    }

    void bodyEveryTruncationRejected()
    {
        const Bytes body = schemaBody();
        udiagrx::Schema s;

        QVERIFY(udiagrx::parseSchemaBody(body.data(), body.size(), s));

        for (size_t n = 0; n < body.size(); n++) {
            QVERIFY2(!udiagrx::parseSchemaBody(body.data(), n, s), qPrintable(QString("truncated to %1").arg(n)));
        }

        /* То же для тела, собранного руками: с несколькими видами атрибутов. */
        const Bytes manual = oneFieldBody(
            udiag::TYPE_UINT, 0, 8,
            concat(concat(attr(udiag::ATTR_ENUM, {0}), attr(udiag::ATTR_UNIT, {'m', 's'})),
                   concat(Bytes(attr(udiag::ATTR_SCALE, Builder().f64(2.0).b)), attr(77, {1, 2}))),
            4, 1);

        QVERIFY(parses(manual));

        for (size_t n = 0; n < manual.size(); n++) {
            QVERIFY2(!udiagrx::parseSchemaBody(manual.data(), n, s), qPrintable(QString("manual %1").arg(n)));
        }
    }

    void bodyExtraByteRejected()
    {
        Bytes body = schemaBody();
        udiagrx::Schema s;

        body.push_back(0);
        QVERIFY(!udiagrx::parseSchemaBody(body.data(), body.size(), s));
    }

    void bodyBadTypeAndWidth()
    {
        QVERIFY(!parses(oneFieldBody(4, 0, 8)));
        QVERIFY(!parses(oneFieldBody(255, 0, 8)));

        QVERIFY(!parses(oneFieldBody(udiag::TYPE_UINT, 0, 0)));
        QVERIFY(!parses(oneFieldBody(udiag::TYPE_UINT, 0, 65)));
        QVERIFY(!parses(oneFieldBody(udiag::TYPE_INT, 0, 0)));
        QVERIFY(!parses(oneFieldBody(udiag::TYPE_INT, 0, 65)));
        QVERIFY(parses(oneFieldBody(udiag::TYPE_INT, 0, 1)));

        QVERIFY(!parses(oneFieldBody(udiag::TYPE_FLOAT, 0, 0)));
        QVERIFY(!parses(oneFieldBody(udiag::TYPE_FLOAT, 0, 16)));
        QVERIFY(!parses(oneFieldBody(udiag::TYPE_FLOAT, 0, 33)));
        QVERIFY(!parses(oneFieldBody(udiag::TYPE_FLOAT, 0, 128)));
    }

    void bodyStringAlignment()
    {
        QVERIFY(!parses(oneFieldBody(udiag::TYPE_STRING, 4, 8)));
        QVERIFY(!parses(oneFieldBody(udiag::TYPE_STRING, 4, 0)));
        QVERIFY(!parses(oneFieldBody(udiag::TYPE_STRING, 8, 12)));
        QVERIFY(!parses(oneFieldBody(udiag::TYPE_STRING, 8, 4)));
    }

    void bodyEnumReferences()
    {
        /* Номер перечисления вне таблицы. */
        QVERIFY(!parses(oneFieldBody(udiag::TYPE_UINT, 0, 8, attr(udiag::ATTR_ENUM, {0}), 1, 0)));
        QVERIFY(!parses(oneFieldBody(udiag::TYPE_UINT, 0, 8, attr(udiag::ATTR_ENUM, {1}), 1, 1)));
        QVERIFY(!parses(oneFieldBody(udiag::TYPE_UINT, 0, 8, attr(udiag::ATTR_ENUM, {255}), 1, 1)));
        QVERIFY(parses(oneFieldBody(udiag::TYPE_UINT, 0, 8, attr(udiag::ATTR_ENUM, {0}), 1, 1)));
        QVERIFY(parses(oneFieldBody(udiag::TYPE_INT, 0, 8, attr(udiag::ATTR_ENUM, {0}), 1, 1)));

        /* Перечисление у нецелого поля. */
        QVERIFY(!parses(oneFieldBody(udiag::TYPE_FLOAT, 0, 32, attr(udiag::ATTR_ENUM, {0}), 1, 1)));
        QVERIFY(!parses(oneFieldBody(udiag::TYPE_STRING, 0, 8, attr(udiag::ATTR_ENUM, {0}), 1, 1)));

        /* Известный атрибут неверной длины. */
        QVERIFY(!parses(oneFieldBody(udiag::TYPE_UINT, 0, 8, attr(udiag::ATTR_ENUM, {0, 0}), 1, 1)));
        QVERIFY(!parses(oneFieldBody(udiag::TYPE_UINT, 0, 8, attr(udiag::ATTR_ENUM, {}), 1, 1)));
    }

    void bodyRecordReferences()
    {
        /* Номер поля вне таблицы. */
        QVERIFY(!parses(oneFieldBody(udiag::TYPE_UINT, 0, 8, {}, 0, 0, Builder().u8(1).u8(0).name("R").u16(8).u16(1).u16(1).b)));

        /* Дубль rec_id. */
        const Bytes twice = Builder().u8(2).u8(5).name("A").u16(8).u16(0).u8(5).name("B").u16(8).u16(0).b;

        QVERIFY(!parses(oneFieldBody(udiag::TYPE_UINT, 0, 8, {}, 0, 0, twice)));

        const Bytes different = Builder().u8(2).u8(5).name("A").u16(8).u16(0).u8(6).name("B").u16(8).u16(0).b;

        QVERIFY(parses(oneFieldBody(udiag::TYPE_UINT, 0, 8, {}, 0, 0, different)));

        /* rec_id метки времени. */
        const Bytes mark = Builder().u8(1).u8(255).name("A").u16(8).u16(0).b;

        QVERIFY(!parses(oneFieldBody(udiag::TYPE_UINT, 0, 8, {}, 0, 0, mark)));

        /* Поле вне постоянной части записи - не ошибка. */
        QVERIFY(parses(oneFieldBody(udiag::TYPE_UINT, 1000, 8)));
    }

    void bodyAttributes()
    {
        /* Неизвестный атрибут пропускается, остальные читаются. */
        const Bytes attrs = concat(concat(attr(99, {1, 2, 3}), attr(udiag::ATTR_UNIT, {'m', 'V'})),
                                   concat(attr(0, {}), attr(udiag::ATTR_FORMAT, {udiag::FORMAT_HEX})));
        udiagrx::Schema s;
        const Bytes body = oneFieldBody(udiag::TYPE_UINT, 0, 8, attrs, 4);

        QVERIFY(udiagrx::parseSchemaBody(body.data(), body.size(), s));
        QCOMPARE(s.fields[0].unit, std::string("mV"));
        QCOMPARE(int(s.fields[0].format), int(udiag::FORMAT_HEX));

        /* Масштаб и смещение. */
        const Bytes sc = concat(attr(udiag::ATTR_SCALE, Builder().f64(0.25).b), attr(udiag::ATTR_OFFSET, Builder().f64(-3.0).b));
        const Bytes scaled = oneFieldBody(udiag::TYPE_INT, 0, 16, sc, 2);

        QVERIFY(udiagrx::parseSchemaBody(scaled.data(), scaled.size(), s));
        QCOMPARE(s.fields[0].scale, 0.25);
        QCOMPARE(s.fields[0].offset, -3.0);

        /* Пустая единица измерения допустима. */
        QVERIFY(parses(oneFieldBody(udiag::TYPE_UINT, 0, 8, attr(udiag::ATTR_UNIT, {}), 1)));

        /* Известный атрибут неверной длины. */
        QVERIFY(!parses(oneFieldBody(udiag::TYPE_UINT, 0, 8, attr(udiag::ATTR_SCALE, {1, 2, 3, 4}), 1)));
        QVERIFY(!parses(oneFieldBody(udiag::TYPE_UINT, 0, 8, attr(udiag::ATTR_SCALE, Builder().f64(1).u8(0).b), 1)));
        QVERIFY(!parses(oneFieldBody(udiag::TYPE_UINT, 0, 8, attr(udiag::ATTR_OFFSET, {}), 1)));
        QVERIFY(!parses(oneFieldBody(udiag::TYPE_UINT, 0, 8, attr(udiag::ATTR_FORMAT, {}), 1)));
        QVERIFY(!parses(oneFieldBody(udiag::TYPE_UINT, 0, 8, attr(udiag::ATTR_FORMAT, {0, 0}), 1)));

        /* Атрибут длиннее остатка тела. */
        const Bytes overrun = {udiag::ATTR_UNIT, 200, 'a'};

        QVERIFY(!parses(oneFieldBody(udiag::TYPE_UINT, 0, 8, overrun, 1)));

        /* Масштаб или смещение - не конечное число. */
        const double inf = std::numeric_limits<double>::infinity();
        const double nan = std::numeric_limits<double>::quiet_NaN();

        QVERIFY(!parses(oneFieldBody(udiag::TYPE_UINT, 0, 8, attr(udiag::ATTR_SCALE, Builder().f64(inf).b), 1)));
        QVERIFY(!parses(oneFieldBody(udiag::TYPE_UINT, 0, 8, attr(udiag::ATTR_SCALE, Builder().f64(nan).b), 1)));
        QVERIFY(!parses(oneFieldBody(udiag::TYPE_UINT, 0, 8, attr(udiag::ATTR_OFFSET, Builder().f64(-inf).b), 1)));
    }

    void bodyHugeCountsAreSafe()
    {
        /* Числа из входа не должны приводить к выделению памяти и чтению за буфером. */
        QVERIFY(!parses(Builder().u8(1).u16(65535).b));
        QVERIFY(!parses(Builder().u8(255).b));
        QVERIFY(!parses(Builder().u8(0).u16(65535).b));
        QVERIFY(!parses(Builder().u8(0).u16(0).u8(255).b));
        QVERIFY(!parses(Builder().u8(0).u16(0).u8(1).u8(0).name("R").u16(8).u16(65535).b));
        QVERIFY(!parses({}));

        /* Пустая схема допустима. */
        QVERIFY(parses(Builder().u8(0).u16(0).u8(0).b));
    }

    /* ---------- данные ---------- */

    void intsOfDifferentWidths()
    {
        const udiagrx::Schema s = parsedSchema();

        struct Case {
            uint64_t u1, u7, u13, u32, u33, u64;
            int64_t i5, i13, i64;
        };

        const Case cases[] = {
            {1, 0x55, 0x1ABC, 0xDEADBEEFu, 0x187654321ull, 0xFEDCBA9876543210ull, -7, -4096, INT64_MIN + 12345},
            {0, 0, 0, 0, 0, 0, 0, 0, 0},
            {1, 127, 8191, 0xFFFFFFFFu, 0x1FFFFFFFFull, 0xFFFFFFFFFFFFFFFFull, -1, -1, -1},
            {0, 1, 1, 1, 1, 1, 15, 4095, INT64_MAX},
            {1, 0x2A, 0x1555, 0x80000000u, 0x100000000ull, 0x8000000000000000ull, -16, 1, INT64_MIN},
        };

        for (const Case &c : cases) {
            const Bytes msg = oneRecord(REC_ALL, [&](udiag::data_writer &w) {
                w.set(F_BIT, c.u1);
                w.set(F_U7, c.u7);
                w.set(F_U13, c.u13);
                w.set_int(F_I5, c.i5);
                w.set(F_U32, c.u32);
                w.set(F_U33, c.u33);
                w.set(F_U64, c.u64);
                w.set_int(F_I13, c.i13);
                w.set_int(F_I64, c.i64);
            });
            const Bytes p = firstPayload(msg);

            QCOMPARE(int(p.size()), 56);

            const auto get = [&](const size_t field) {
                int64_t v = 0;

                if (!udiagrx::extractInt(s.fields[field], p.data(), p.size(), v)) {
                    QTest::qFail("extractInt failed", __FILE__, __LINE__);
                }

                return v;
            };

            QCOMPARE(get(F_BIT), int64_t(c.u1));
            QCOMPARE(get(F_U7), int64_t(c.u7));
            QCOMPARE(get(F_U13), int64_t(c.u13));
            QCOMPARE(get(F_I5), c.i5);
            QCOMPARE(get(F_U32), int64_t(c.u32));
            QCOMPARE(get(F_U33), int64_t(c.u33));
            QCOMPARE(get(F_U64), int64_t(c.u64));
            QCOMPARE(get(F_I13), c.i13);
            QCOMPARE(get(F_I64), c.i64);
        }
    }

    void enumFieldsAreExtracted()
    {
        const udiagrx::Schema s = parsedSchema();
        const Bytes msg = oneRecord(REC_ALL, [&](udiag::data_writer &w) {
            w.set(F_MODE, 2);
            w.set_int(F_FAULT, -5);
        });
        const Bytes p = firstPayload(msg);
        int64_t mode = 0;
        int64_t fault = 0;

        QVERIFY(udiagrx::extractInt(s.fields[F_MODE], p.data(), p.size(), mode));
        QVERIFY(udiagrx::extractInt(s.fields[F_FAULT], p.data(), p.size(), fault));
        QCOMPARE(*s.enums[size_t(s.fields[F_MODE].enumId)].nameOf(mode), std::string("cool"));
        QCOMPARE(fault, int64_t(-5));
        QCOMPARE(*s.enums[size_t(s.fields[F_FAULT].enumId)].nameOf(fault), std::string("neg"));
    }

    void floatsAreExtracted()
    {
        const udiagrx::Schema s = parsedSchema();

        const float floats[] = {0.0f, 1.0f, -1.0f, 36.6f, -0.1f, 123456.789f, 1e-30f, -3.5e30f};

        for (const float f : floats) {
            const Bytes msg = oneRecord(REC_ALL, [&](udiag::data_writer &w) {
                w.set_float(F_FLOAT, f);
                w.set_float(F_FLOAT_ODD, f);
            });
            const Bytes p = firstPayload(msg);
            double v = 0;

            QVERIFY(udiagrx::extractFloat(s.fields[F_FLOAT], p.data(), p.size(), v));
            QCOMPARE(v, double(f));
            QVERIFY(udiagrx::extractFloat(s.fields[F_FLOAT_ODD], p.data(), p.size(), v));
            QCOMPARE(v, double(f));
        }

        const double doubles[] = {0.0, 1.0, -1.0, -0.1, 3300.0 / 4096.0, 1e-300, 1e300, -123456789.125, 2.5e-7};

        for (const double d : doubles) {
            const Bytes msg = oneRecord(REC_ALL, [&](udiag::data_writer &w) { w.set_double(F_DOUBLE, d); });
            const Bytes p = firstPayload(msg);
            double v = 0;

            QVERIFY(udiagrx::extractFloat(s.fields[F_DOUBLE], p.data(), p.size(), v));
            QCOMPARE(v, d);
        }
    }

    void wrongTypeIsRejected()
    {
        const udiagrx::Schema s = parsedSchema();
        const Bytes p = firstPayload(oneRecord(REC_ALL, [](udiag::data_writer &) {}));
        int64_t i = 0;
        double d = 0;
        std::string str;

        QVERIFY(!udiagrx::extractInt(s.fields[F_FLOAT], p.data(), p.size(), i));
        QVERIFY(!udiagrx::extractInt(s.fields[F_SERIAL], p.data(), p.size(), i));
        QVERIFY(!udiagrx::extractFloat(s.fields[F_U32], p.data(), p.size(), d));
        QVERIFY(!udiagrx::extractFloat(s.fields[F_SERIAL], p.data(), p.size(), d));
        QVERIFY(!udiagrx::extractString(s.fields[F_U32], p.data(), p.size(), str));
        QVERIFY(!udiagrx::extractString(s.fields[F_FLOAT], p.data(), p.size(), str));
    }

    void fixedStrings()
    {
        const udiagrx::Schema s = parsedSchema();
        const struct {
            const char *in;
            const char *out;
        } cases[] = {{"abc", "abc"}, {"", ""}, {"12345678", "12345678"}, {"123456789012", "12345678"}, {"1234567", "1234567"}};

        for (const auto &c : cases) {
            const Bytes p = firstPayload(oneRecord(REC_ALL, [&](udiag::data_writer &w) { w.set_string(F_SERIAL, c.in); }));
            std::string v = "x";

            QVERIFY(udiagrx::extractString(s.fields[F_SERIAL], p.data(), p.size(), v));
            QCOMPARE(v, std::string(c.out));
        }

        /* Нулевой байт посередине обрывает текст. */
        const Bytes p = firstPayload(oneRecord(REC_ALL, [&](udiag::data_writer &w) { w.set_string(F_SERIAL, "ab\0cd", 5); }));
        std::string v;

        QVERIFY(udiagrx::extractString(s.fields[F_SERIAL], p.data(), p.size(), v));
        QCOMPARE(v, std::string("ab"));

        /* Поле не помещается в запись. */
        QVERIFY(!udiagrx::extractString(s.fields[F_SERIAL], p.data(), 55, v));
        QVERIFY(udiagrx::extractString(s.fields[F_SERIAL], p.data(), 56, v));
    }

    void tailStrings()
    {
        const udiagrx::Schema s = parsedSchema();
        std::string v = "x";

        /* Пустая. */
        Bytes p = firstPayload(oneRecord(REC_LOG, [](udiag::data_writer &w) { w.set(F_CODE, 9); }));

        QCOMPARE(int(p.size()), 2);
        QVERIFY(udiagrx::extractString(s.fields[F_TEXT], p.data(), p.size(), v));
        QVERIFY(v.empty());

        /* Обычная. */
        p = firstPayload(oneRecord(REC_LOG, [](udiag::data_writer &w) {
            w.set(F_CODE, 0x1234);
            w.set_string(F_TEXT, "overheat");
        }));
        QCOMPARE(int(p.size()), 10);
        QVERIFY(udiagrx::extractString(s.fields[F_TEXT], p.data(), p.size(), v));
        QCOMPARE(v, std::string("overheat"));

        int64_t code = 0;

        QVERIFY(udiagrx::extractInt(s.fields[F_CODE], p.data(), p.size(), code));
        QCOMPARE(code, int64_t(0x1234));

        /* Обрезана по буферу: после заголовка, элемента и двух байт кода остаётся 4. */
        const size_t cap = udiag::HEADER_SIZE + udiag::ITEM_HEADER_SIZE + 2 + 4;

        p = firstPayload(oneRecord(REC_LOG, [](udiag::data_writer &w) { w.set_string(F_TEXT, "overheat"); }, cap));
        QCOMPARE(int(p.size()), 6);
        QVERIFY(udiagrx::extractString(s.fields[F_TEXT], p.data(), p.size(), v));
        QCOMPARE(v, std::string("over"));

        /* Нулевой байт внутри обрывает текст. */
        const Bytes withZero = {0, 0, 'a', 'b', 0, 'c'};

        QVERIFY(udiagrx::extractString(s.fields[F_TEXT], withZero.data(), withZero.size(), v));
        QCOMPARE(v, std::string("ab"));

        /* Запись короче постоянной части: поля нет. */
        QVERIFY(!udiagrx::extractString(s.fields[F_TEXT], withZero.data(), 1, v));
        QVERIFY(udiagrx::extractString(s.fields[F_TEXT], withZero.data(), 2, v));
    }

    void fieldBeyondRecordLength()
    {
        const udiagrx::Schema s = parsedSchema();
        const Bytes p = firstPayload(oneRecord(REC_ALL, [](udiag::data_writer &w) { w.set(F_U32, 0x01020304); }));
        int64_t v = 0;
        double d = 0;

        /* U32: биты 42..73, нужно 10 байт. */
        QVERIFY(udiagrx::extractInt(s.fields[F_U32], p.data(), 10, v));
        QCOMPARE(v, int64_t(0x01020304));
        QVERIFY(!udiagrx::extractInt(s.fields[F_U32], p.data(), 9, v));
        QVERIFY(!udiagrx::extractInt(s.fields[F_U32], p.data(), 0, v));
        QVERIFY(udiagrx::extractInt(s.fields[F_BIT], p.data(), 3, v));
        QVERIFY(!udiagrx::extractInt(s.fields[F_BIT], p.data(), 2, v));

        QVERIFY(udiagrx::extractFloat(s.fields[F_FLOAT], p.data(), 35, d));
        QVERIFY(!udiagrx::extractFloat(s.fields[F_FLOAT], p.data(), 34, d));
        QVERIFY(!udiagrx::extractFloat(s.fields[F_DOUBLE], p.data(), 42, d));
        QVERIFY(udiagrx::extractFloat(s.fields[F_DOUBLE], p.data(), 43, d));

        /* Запись, пришедшая короче схемы, - частично переданные поля. */
        udiagrx::FieldDesc far;

        far.bitOffset = 65535;
        far.bitWidth = 64;
        QVERIFY(!udiagrx::extractInt(far, p.data(), p.size(), v));
    }

    void attributeFieldsScaling()
    {
        const udiagrx::Schema s = parsedSchema();
        const Bytes p = firstPayload(oneRecord(REC_ATTR, [](udiag::data_writer &w) {
            w.set(F_HEX, 0xA5C3);
            w.set(F_BIN, 0x5A);
            w.set_int(F_SCALED, -1234);
        }));
        int64_t raw = 0;

        QCOMPARE(int(p.size()), 5);
        QVERIFY(udiagrx::extractInt(s.fields[F_HEX], p.data(), p.size(), raw));
        QCOMPARE(raw, int64_t(0xA5C3));
        QVERIFY(udiagrx::extractInt(s.fields[F_BIN], p.data(), p.size(), raw));
        QCOMPARE(raw, int64_t(0x5A));
        QVERIFY(udiagrx::extractInt(s.fields[F_SCALED], p.data(), p.size(), raw));
        QCOMPARE(raw, int64_t(-1234));
        QCOMPARE(double(raw) * s.fields[F_SCALED].scale + s.fields[F_SCALED].offset, -1234 * (3300.0 / 4096.0) - 1.5);
    }

    /* ---------- метки времени ---------- */

    void writerInsertsMarksOnlyOnChange()
    {
        Bytes buf(512);
        udiag::data_writer w(SCHEMA, buf.data(), buf.size(), {SOURCE, 1, TIME});
        const uint64_t times[] = {TIME, TIME, TIME + 100, TIME + 100, TIME - 50};

        QVERIFY(w.begin(REC_LOG)); // время заголовка
        w.set(F_CODE, 0);
        w.end();

        for (size_t i = 0; i < 5; i++) {
            QVERIFY(w.begin(REC_LOG, times[i]));
            w.set(F_CODE, uint64_t(i + 1));
            w.end();
        }

        QVERIFY(w.begin(REC_ATTR)); // без времени: время предыдущей записи
        w.end();

        buf.resize(w.size());

        udiagrx::Header h;

        QVERIFY(udiagrx::parseHeader(buf.data(), buf.size(), h));
        QVERIFY(h.timeUs == TIME);

        const std::vector<Item> items = itemsOf(buf.data(), buf.size());

        /* rec0, rec1, rec2, MARK(+100), rec3, rec4, MARK(-50), rec5, rec(ATTR) */
        QCOMPARE(int(items.size()), 9);
        QVERIFY(!items[0].isMark);
        QVERIFY(!items[1].isMark);
        QVERIFY(!items[2].isMark);
        QVERIFY(items[3].isMark);
        QCOMPARE(items[3].low, uint32_t(TIME + 100));
        QVERIFY(!items[4].isMark);
        QVERIFY(!items[5].isMark);
        QVERIFY(items[6].isMark);
        QCOMPARE(items[6].low, uint32_t(TIME - 50));
        QVERIFY(!items[7].isMark);
        QCOMPARE(int(items[8].id), int(REC_ATTR));

        /* Порядок записей и их коды. */
        const int codes[] = {0, 1, 2, -1, 3, 4, -1, 5};

        for (size_t i = 0; i < 8; i++) {
            if (codes[i] >= 0) {
                QCOMPARE(int(items[i].id), int(REC_LOG));
                QCOMPARE(int(items[i].payload[0]), codes[i]);
            }
        }

        /* Время каждой записи по правилам README. */
        uint64_t now = h.timeUs;
        std::vector<uint64_t> times2;

        for (const Item &it : items) {
            if (it.isMark) {
                now = udiagrx::markTime(h.timeUs, it.low);
            } else {
                times2.push_back(now);
            }
        }

        const uint64_t expected[] = {TIME, TIME, TIME, TIME + 100, TIME + 100, TIME - 50, TIME - 50};
        /* Записи: три со временем заголовка, две с +100, две с -50 (последняя - ATTR без своей метки). */

        QCOMPARE(int(times2.size()), 7);

        for (size_t i = 0; i < 7; i++) {
            QVERIFY(times2[i] == expected[i]);
        }
    }

    void markTimeCases()
    {
        /* Обычный случай, время заголовка выше 2^32. */
        const uint64_t h = 5000000000ull;

        QVERIFY(udiagrx::markTime(h, uint32_t(h)) == h);
        QVERIFY(udiagrx::markTime(h, uint32_t(h + 100)) == h + 100);
        QVERIFY(udiagrx::markTime(h, uint32_t(h - 100)) == h - 100);

        /* Через границу 2^32 вниз: заголовок сразу после границы, метка до неё. */
        const uint64_t border = 1ull << 32;

        QVERIFY(udiagrx::markTime(border + 10, 0xFFFFFFF0u) == border - 16);
        QVERIFY(udiagrx::markTime(border + 10, 5u) == border + 5);

        /* Через границу вверх: заголовок до границы, метка после. */
        QVERIFY(udiagrx::markTime(border - 10, 5u) == border + 5);
        QVERIFY(udiagrx::markTime(border - 10, 0xFFFFFF00u) == border - 256);
        QVERIFY(udiagrx::markTime(3 * border - 1, 2u) == 3 * border + 2);

        /* Малое время заголовка: ближайшее было бы отрицательным - берётся следующее. */
        QVERIFY(udiagrx::markTime(100, 50u) == 50);
        QVERIFY(udiagrx::markTime(100, 100u) == 100);
        QVERIFY(udiagrx::markTime(100, 200u) == 200);
        QVERIFY(udiagrx::markTime(100, 0xFFFFFFF0u) == 0xFFFFFFF0ull);
        QVERIFY(udiagrx::markTime(0, 0u) == 0);
        QVERIFY(udiagrx::markTime(0, 0xFFFFFFFFu) == 0xFFFFFFFFull);

        /* Окно: чуть меньше 2^31 вперёд и назад. */
        QVERIFY(udiagrx::markTime(border, 0x7FFFFFFFu) == border + 0x7FFFFFFFull);
        QVERIFY(udiagrx::markTime(2 * border, 0x80000001u) == 2 * border - 0x7FFFFFFFull);
    }

    /* ---------- forEachItem ---------- */

    void forEachItemTruncated()
    {
        Bytes buf(512);
        udiag::data_writer w(SCHEMA, buf.data(), buf.size(), {SOURCE, 1, TIME});

        for (int i = 0; i < 3; i++) {
            QVERIFY(w.begin(REC_LOG));
            w.set(F_CODE, uint64_t(i + 1));
            w.set_string(F_TEXT, "text");
            w.end();
        }

        buf.resize(w.size());
        QCOMPARE(int(itemsOf(buf.data(), buf.size()).size()), 3);

        /* Любое усечение: целые элементы отдаются, оборванный и всё после него - нет. */
        const size_t itemSize = udiag::ITEM_HEADER_SIZE + 6;

        for (size_t cut = 0; cut < buf.size() - udiag::HEADER_SIZE; cut++) {
            const size_t size = udiag::HEADER_SIZE + cut;

            QCOMPARE(int(itemsOf(buf.data(), size).size()), int(cut / itemSize));
        }
    }

    void forEachItemUnknownRecordAndBadMarks()
    {
        const udiagrx::Schema s = parsedSchema();

        Bytes msg(udiag::HEADER_SIZE);

        udiag::put_header(msg.data(), udiag::MSG_DATA, SCHEMA.hash, {SOURCE, 1, TIME});

        /* Неизвестная запись 77 длиной 3, метка длиной 3 (неверная), метка длиной 0, потом запись LOG. */
        const Bytes tail = {77, 3, 0, 9, 9, 9,
                            255, 3, 0, 1, 2, 3,
                            255, 0, 0,
                            REC_LOG, 2, 0, 0x34, 0x12};

        msg.insert(msg.end(), tail.begin(), tail.end());

        const std::vector<Item> items = itemsOf(msg.data(), msg.size());

        QCOMPARE(int(items.size()), 2);
        QCOMPARE(int(items[0].id), 77);
        QCOMPARE(int(items[0].payload.size()), 3);
        QVERIFY(s.record(items[0].id) == nullptr);
        QCOMPARE(int(items[1].id), int(REC_LOG));
        QVERIFY(s.record(items[1].id) != nullptr);

        /* Корректная метка отдаёт младшие 32 бита. */
        Bytes mark(udiag::HEADER_SIZE);

        udiag::put_header(mark.data(), udiag::MSG_DATA, SCHEMA.hash, {SOURCE, 1, TIME});

        const Bytes m = {255, 4, 0, 0x78, 0x56, 0x34, 0x12};

        mark.insert(mark.end(), m.begin(), m.end());

        const std::vector<Item> mi = itemsOf(mark.data(), mark.size());

        QCOMPARE(int(mi.size()), 1);
        QVERIFY(mi[0].isMark);
        QCOMPARE(mi[0].low, 0x12345678u);

        /* Сообщение без элементов и обрыв посреди заголовка элемента. */
        QCOMPARE(int(itemsOf(mark.data(), udiag::HEADER_SIZE).size()), 0);
        QCOMPARE(int(itemsOf(mark.data(), udiag::HEADER_SIZE + 2).size()), 0);
    }

    /* ---------- кадры ---------- */

    void crcReferenceValues()
    {
        const char text[] = "123456789";
        const uint8_t *p = reinterpret_cast<const uint8_t *>(text);

        QCOMPARE(int(udiagrx::crc16(p, 9)), 0x29B1);
        QCOMPARE(int(udiag::crc16(p, 9)), 0x29B1);
        QCOMPARE(udiagrx::crc32(p, 9), 0xCBF43926u);
        QCOMPARE(udiagrx::crc32(nullptr, 0), 0u);
        QCOMPARE(int(udiagrx::crc16(nullptr, 0)), 0xFFFF);

        for (const size_t n : {size_t(0), size_t(1), size_t(7), size_t(300)}) {
            const Bytes data = pseudoRandom(n, 1234u + uint32_t(n), 0);

            QCOMPARE(int(udiagrx::crc16(data.data(), n)), int(udiag::crc16(data.data(), n)));
        }

        /* Хеш схемы: тот же CRC-32, что считает библиотека при компиляции. */
        QCOMPARE(udiagrx::crc32(SCHEMA.body, SCHEMA.body_size), SCHEMA.hash);
    }

    void frameRoundTripAllLengths()
    {
        for (size_t n = 0; n <= 700; n++) {
            const Bytes msg = noZeros(n);
            udiagrx::FrameDecoder dec;
            const std::vector<Bytes> got = decodeAll(dec, frameOf(msg));

            QVERIFY2(got.size() == 1 && got[0] == msg, qPrintable(QString("length %1").arg(n)));
            QCOMPARE(int(dec.badFrames()), 0);
        }
    }

    void frameRoundTripZeros()
    {
        /* Одни нули разной длины, нули подряд и по краям. */
        for (const size_t n : {size_t(0), size_t(1), size_t(2), size_t(3), size_t(253), size_t(254), size_t(255), size_t(600)}) {
            const Bytes msg(n, 0);
            udiagrx::FrameDecoder dec;
            const std::vector<Bytes> got = decodeAll(dec, frameOf(msg));

            QVERIFY2(got.size() == 1 && got[0] == msg, qPrintable(QString("zeros %1").arg(n)));
            QCOMPARE(int(dec.badFrames()), 0);
        }

        for (const int zeroEvery : {2, 3, 10, 100}) {
            for (size_t n = 0; n < 600; n += 7) {
                const Bytes msg = pseudoRandom(n, uint32_t(n * 31 + zeroEvery), zeroEvery);
                udiagrx::FrameDecoder dec;
                const std::vector<Bytes> got = decodeAll(dec, frameOf(msg));

                QVERIFY2(got.size() == 1 && got[0] == msg, qPrintable(QString("random %1/%2").arg(n).arg(zeroEvery)));
            }
        }

        /* Нули в начале и в конце: последний ноль данных, затем CRC. */
        Bytes edge = {0, 1, 2, 0};
        udiagrx::FrameDecoder dec;
        const std::vector<Bytes> got = decodeAll(dec, frameOf(edge));

        QVERIFY(got.size() == 1 && got[0] == edge);
    }

    void frameFrameContainsNoZeroExceptEnd()
    {
        for (size_t n = 0; n < 600; n += 13) {
            const Bytes f = frameOf(pseudoRandom(n, 77u + uint32_t(n), 4));

            QCOMPARE(int(f.back()), 0);

            for (size_t i = 0; i + 1 < f.size(); i++) {
                QVERIFY(f[i] != 0);
            }
        }
    }

    void frameByteByByteAndChunks()
    {
        std::vector<Bytes> msgs;
        Bytes stream;

        for (const size_t n : {size_t(5), size_t(0), size_t(300), size_t(254), size_t(1), size_t(600)}) {
            msgs.push_back(pseudoRandom(n, uint32_t(n) + 5u, 5));
            const Bytes f = frameOf(msgs.back());

            stream.insert(stream.end(), f.begin(), f.end());
        }

        for (const size_t chunk : {size_t(0), size_t(1), size_t(2), size_t(3), size_t(7), size_t(255), size_t(1000)}) {
            udiagrx::FrameDecoder dec;
            const std::vector<Bytes> got = decodeAll(dec, stream, chunk);

            QCOMPARE(int(got.size()), int(msgs.size()));

            for (size_t i = 0; i < msgs.size(); i++) {
                QVERIFY(got[i] == msgs[i]);
            }

            QCOMPARE(int(dec.badFrames()), 0);
        }
    }

    void frameGarbageBeforeFirstZero()
    {
        const Bytes m1 = pseudoRandom(30, 1, 0);
        const Bytes m2 = pseudoRandom(40, 2, 0);
        Bytes stream = {0x05, 0x11, 0x22}; // хвост чужого кадра

        stream.push_back(0);

        for (const Bytes &m : {m1, m2}) {
            const Bytes f = frameOf(m);

            stream.insert(stream.end(), f.begin(), f.end());
        }

        udiagrx::FrameDecoder dec;
        const std::vector<Bytes> got = decodeAll(dec, stream);

        QCOMPARE(int(got.size()), 2);
        QVERIFY(got[0] == m1);
        QVERIFY(got[1] == m2);

        /* Хвост чужого кадра ошибкой не считается. */
        QCOMPARE(int(dec.badFrames()), 0);
    }

    void frameDamageBeforeFirstBoundaryIsNotCounted()
    {
        const Bytes m1 = pseudoRandom(30, 11, 0);
        const Bytes m2 = pseudoRandom(40, 12, 0);
        const Bytes f1 = frameOf(m1);
        const Bytes f2 = frameOf(m2);

        /* Приёмник подключился в любом месте кадра: остаток первого кадра отбрасывается молча. */
        for (size_t cut = 1; cut < f1.size(); cut++) {
            Bytes stream(f1.begin() + static_cast<std::ptrdiff_t>(cut), f1.end());

            stream.insert(stream.end(), f2.begin(), f2.end());

            for (const size_t chunk : {size_t(0), size_t(1)}) {
                udiagrx::FrameDecoder dec;
                const std::vector<Bytes> got = decodeAll(dec, stream, chunk);

                QVERIFY2(!got.empty() && got.back() == m2, qPrintable(QString("cut %1").arg(cut)));
                QVERIFY2(dec.badFrames() == 0, qPrintable(QString("cut %1 chunk %2").arg(cut).arg(chunk)));
            }
        }

        /* Обрывок с верной раскладкой COBS, но неверной суммой, до первого нуля. */
        {
            udiagrx::FrameDecoder dec;
            const Bytes stream = {0x02, 0xAA, 0x00};

            QVERIFY(decodeAll(dec, stream).empty());
            QCOMPARE(int(dec.badFrames()), 0);

            /* Дальше декодер синхронизирован: следующий кадр принимается, а испорченный считается. */
            const std::vector<Bytes> got = decodeAll(dec, f2);

            QCOMPARE(int(got.size()), 1);
            QVERIFY(got[0] == m2);
            QVERIFY(decodeAll(dec, stream).empty());
            QCOMPARE(int(dec.badFrames()), 1);
        }

        /* Кадр, который не влезает в предел, тоже не ошибка, если он начат до первой границы. */
        {
            udiagrx::FrameDecoder dec(10);
            Bytes stream = noZeros(100); // ни одного нуля

            stream.push_back(0);

            const Bytes small = frameOf(Bytes{1, 2, 3, 4, 5});

            stream.insert(stream.end(), small.begin(), small.end());

            const std::vector<Bytes> got = decodeAll(dec, stream);

            QCOMPARE(int(got.size()), 1);
            QCOMPARE(int(got[0].size()), 5);
            QCOMPARE(int(dec.badFrames()), 0);

            /* После границы такой же кадр считается. */
            Bytes again = noZeros(100);

            again.push_back(0);
            QVERIFY(decodeAll(dec, again).empty());
            QCOMPARE(int(dec.badFrames()), 1);
        }

        /* Первая же граница - пустой кадр: после неё испорченные кадры уже считаются. */
        {
            udiagrx::FrameDecoder dec;
            Bytes stream = {0, 0x05, 0x11, 0x22, 0};

            QVERIFY(decodeAll(dec, stream).empty());
            QCOMPARE(int(dec.badFrames()), 1);
        }

        /* Испорченный целый кадр самым первым в потоке: молча (источник мог подключиться посреди него). */
        {
            udiagrx::FrameDecoder dec;
            Bytes bad = f1;

            bad[bad.size() - 2] ^= 0x01;
            QVERIFY(bad[bad.size() - 2] != 0);
            QVERIFY(decodeAll(dec, bad).empty());
            QCOMPARE(int(dec.badFrames()), 0);
        }

        /* После reset() правило действует снова. */
        {
            udiagrx::FrameDecoder dec;
            Bytes bad = f1;

            bad[bad.size() - 2] ^= 0x01;

            QCOMPARE(int(decodeAll(dec, f1).size()), 1);
            QVERIFY(decodeAll(dec, bad).empty());
            QCOMPARE(int(dec.badFrames()), 1);

            dec.reset();
            QVERIFY(decodeAll(dec, bad).empty()); // до первого нуля: не считается
            QCOMPARE(int(dec.badFrames()), 1);

            /* Граница встретилась (конец только что поданного кадра): дальше считается. */
            QVERIFY(decodeAll(dec, bad).empty());
            QCOMPARE(int(dec.badFrames()), 2);

            /* И ещё раз: сброс посреди кадра, хвост до первого нуля - молча, целый кадр после него принимается. */
            dec.reset();
            QVERIFY(decodeAll(dec, Bytes(f1.begin(), f1.begin() + 10)).empty());
            dec.reset();

            Bytes stream(f1.begin() + 10, f1.end());

            stream.insert(stream.end(), f2.begin(), f2.end());

            const std::vector<Bytes> got = decodeAll(dec, stream);

            QVERIFY(!got.empty() && got.back() == m2);
            QCOMPARE(int(dec.badFrames()), 2);
        }
    }

    void frameEmptyFramesAreSilent()
    {
        const Bytes m = pseudoRandom(20, 3, 0);
        Bytes stream = {0, 0, 0};
        const Bytes f = frameOf(m);

        stream.insert(stream.end(), f.begin(), f.end());
        stream.push_back(0);
        stream.insert(stream.end(), f.begin(), f.end());

        udiagrx::FrameDecoder dec;
        const std::vector<Bytes> got = decodeAll(dec, stream);

        QCOMPARE(int(got.size()), 2);
        QCOMPARE(int(dec.badFrames()), 0);
    }

    void frameCorruptedByte()
    {
        const Bytes m1 = noZeros(60);
        const Bytes m2 = noZeros(80);
        const Bytes m3 = pseudoRandom(50, 9, 6);
        Bytes f2 = frameOf(m2);

        f2[5] ^= 0x80; // байт данных в первом блоке: остаётся ненулевым

        QVERIFY(f2[5] != 0);

        Bytes stream = frameOf(m1);

        stream.insert(stream.end(), f2.begin(), f2.end());

        const Bytes f3 = frameOf(m3);

        stream.insert(stream.end(), f3.begin(), f3.end());

        udiagrx::FrameDecoder dec;
        const std::vector<Bytes> got = decodeAll(dec, stream);

        QCOMPARE(int(got.size()), 2);
        QVERIFY(got[0] == m1);
        QVERIFY(got[1] == m3);
        QCOMPARE(int(dec.badFrames()), 1);

        /* Испорчена сама контрольная сумма. */
        Bytes f4 = frameOf(m1);

        f4[f4.size() - 2] ^= 0x01;
        QVERIFY(f4[f4.size() - 2] != 0);

        udiagrx::FrameDecoder dec2;
        Bytes synced = {0}; // граница кадра: до неё испорченный кадр ошибкой не считается

        synced.insert(synced.end(), f4.begin(), f4.end());

        QVERIFY(decodeAll(dec2, synced).empty());
        QCOMPARE(int(dec2.badFrames()), 1);
    }

    void frameCodeByteCorrupted()
    {
        /* Код блока больше фактической длины: ноль приходит посреди блока. */
        const Bytes m = noZeros(30);
        Bytes f = frameOf(m);

        f[0] = static_cast<uint8_t>(f[0] + 10);

        Bytes stream = {0}; // декодер синхронизирован
        const Bytes good = frameOf(m);

        stream.insert(stream.end(), f.begin(), f.end());

        stream.insert(stream.end(), good.begin(), good.end());

        udiagrx::FrameDecoder dec;
        const std::vector<Bytes> got = decodeAll(dec, stream);

        QCOMPARE(int(got.size()), 1);
        QVERIFY(got[0] == m);
        QCOMPARE(int(dec.badFrames()), 1);
    }

    void frameZeroInsideBlockEndsFrame()
    {
        /* Оборванный кадр: код 5 обещает 4 байта, а приходит ноль. Он же - конец кадра. */
        const Bytes m = noZeros(25);
        Bytes stream = {0x00, 0x05, 0x11, 0x00};
        const Bytes f = frameOf(m);

        stream.insert(stream.end(), f.begin(), f.end());

        udiagrx::FrameDecoder dec;
        const std::vector<Bytes> got = decodeAll(dec, stream);

        QCOMPARE(int(got.size()), 1);
        QVERIFY(got[0] == m);
        QCOMPARE(int(dec.badFrames()), 1);
    }

    void frameTooShortMessage()
    {
        udiagrx::FrameDecoder dec;

        /* Кадр из одного байта данных и кадр "01 00" (пустой блок): места под CRC нет. */
        const Bytes stream = {0x00, 0x02, 0xAA, 0x00, 0x01, 0x00};

        QVERIFY(decodeAll(dec, stream).empty());
        QCOMPARE(int(dec.badFrames()), 2);

        /* Сообщение длиной 0 с верной суммой допустимо. */
        const std::vector<Bytes> got = decodeAll(dec, frameOf(Bytes()));

        QCOMPARE(int(got.size()), 1);
        QCOMPARE(int(got[0].size()), 0);
    }

    void frameTooLongForMaxMessage()
    {
        udiagrx::FrameDecoder dec(50);
        const Bytes ok = noZeros(50);
        const Bytes tooLong = noZeros(51);
        const Bytes long2 = noZeros(700);
        Bytes stream = {0}; // декодер синхронизирован

        for (const Bytes *m : {&tooLong, &ok, &long2, &ok}) {
            const Bytes f = frameOf(*m);

            stream.insert(stream.end(), f.begin(), f.end());
        }

        const std::vector<Bytes> got = decodeAll(dec, stream);

        QCOMPARE(int(got.size()), 2);
        QVERIFY(got[0] == ok);
        QVERIFY(got[1] == ok);
        QCOMPARE(int(dec.badFrames()), 2);

        /* То же по одному байту. */
        udiagrx::FrameDecoder dec2(50);

        QCOMPARE(int(decodeAll(dec2, stream, 1).size()), 2);
        QCOMPARE(int(dec2.badFrames()), 2);

        /* Нули в сообщении тоже считаются в длину. */
        udiagrx::FrameDecoder dec3(10);

        decodeAll(dec3, Bytes{0});
        QVERIFY(decodeAll(dec3, frameOf(Bytes(11, 0))).empty());
        QCOMPARE(int(dec3.badFrames()), 1);
        QCOMPARE(int(decodeAll(dec3, frameOf(Bytes(10, 0))).size()), 1);
    }

    void frameResetDropsPartialFrame()
    {
        const Bytes m = noZeros(40);
        const Bytes f = frameOf(m);
        udiagrx::FrameDecoder dec;

        /* Половина кадра, сброс, потом целый кадр. */
        QVERIFY(decodeAll(dec, Bytes(f.begin(), f.begin() + 20)).empty());
        dec.reset();

        const std::vector<Bytes> got = decodeAll(dec, f);

        QCOMPARE(int(got.size()), 1);
        QVERIFY(got[0] == m);
        QCOMPARE(int(dec.badFrames()), 0);
    }

    void frameDecoderSurvivesGarbage()
    {
        /* Случайный поток не должен приводить к падению и бесконечному росту буфера. */
        const Bytes noise = pseudoRandom(200000, 42, 40);
        udiagrx::FrameDecoder dec(100);
        size_t messages = 0;

        dec.feed(noise.data(), noise.size(), [&](const uint8_t *, size_t) { messages++; });
        QVERIFY(dec.badFrames() > 0);
        QVERIFY(messages < 10);
    }

    /* ---------- конвейер целиком ---------- */

    void pipelineThroughFrames()
    {
        /* Схема и данные идут одним байтовым потоком, как по UART. */
        Bytes stream;
        const std::vector<Bytes> schema = schemaMessages("UTR 5/A", 100);

        QVERIFY(schema.size() > 1);

        for (const Bytes &m : schema) {
            const Bytes f = frameOf(m);

            stream.insert(stream.end(), f.begin(), f.end());
        }

        Bytes data(512);
        udiag::data_writer w(SCHEMA, data.data(), data.size(), {SOURCE, 99, TIME});

        QVERIFY(w.begin(REC_LOG, TIME - 1000));
        w.set(F_CODE, 17);
        w.set_string(F_TEXT, "sensor timeout");
        w.end();
        data.resize(w.size());

        const Bytes df = frameOf(data);

        stream.insert(stream.end(), df.begin(), df.end());

        udiagrx::FrameDecoder dec;
        udiagrx::SchemaAssembler assembler;
        udiagrx::Schema schemaOut;
        std::string name;
        bool haveSchema = false;
        std::string text;
        int64_t code = 0;
        uint64_t when = 0;

        dec.feed(stream.data(), stream.size(), [&](const uint8_t *msg, const size_t size) {
            udiagrx::Header h;

            if (!udiagrx::parseHeader(msg, size, h)) {
                return;
            }

            if (h.type == udiag::MSG_SCHEMA) {
                haveSchema = assembler.feed(h, msg + udiag::HEADER_SIZE, size - udiag::HEADER_SIZE, schemaOut, name) || haveSchema;
                return;
            }

            QVERIFY(h.schemaHash == schemaOut.hash);

            uint64_t now = h.timeUs;

            udiagrx::forEachItem(
                msg + udiag::HEADER_SIZE, size - udiag::HEADER_SIZE,
                [&](const uint8_t id, const uint8_t *p, const size_t len) {
                    const udiagrx::RecordDesc *rec = schemaOut.record(id);

                    QVERIFY(rec != nullptr);
                    when = now;
                    QVERIFY(udiagrx::extractInt(schemaOut.fields[rec->fields[0]], p, len, code));
                    QVERIFY(udiagrx::extractString(schemaOut.fields[rec->fields[1]], p, len, text));
                },
                [&](const uint32_t low) { now = udiagrx::markTime(h.timeUs, low); });
        });

        QVERIFY(haveSchema);
        QCOMPARE(name, std::string("UTR 5/A"));
        QCOMPARE(code, int64_t(17));
        QCOMPARE(text, std::string("sensor timeout"));
        QVERIFY(when == TIME - 1000);
        QCOMPARE(int(dec.badFrames()), 0);
    }

    /* ---------- библиотека отправителя ---------- */

    void f64BitsMatchesMemcpy()
    {
        const double values[] = {1.0,
                                 -1.0,
                                 0.1,
                                 3300.0 / 4096.0,
                                 1e-300,
                                 1e300,
                                 123456789.125,
                                 0.0,
                                 2.0,
                                 0.5,
                                 -2.5e-7,
                                 std::numeric_limits<double>::max(),
                                 -std::numeric_limits<double>::max(),
                                 std::numeric_limits<double>::min(),
                                 1.0 + std::numeric_limits<double>::epsilon(),
                                 1.0 - std::numeric_limits<double>::epsilon() / 2};

        for (const double v : values) {
            QVERIFY2(udiag::detail::f64_bits(v) == bitsOf(v), qPrintable(QString::number(v, 'g', 17)));
        }

        /* Минус нуль и денормализованные числа - нулём (знак у денормализованных сохраняется). */
        QVERIFY(udiag::detail::f64_bits(-0.0) == 0);
        QVERIFY(udiag::detail::f64_bits(std::numeric_limits<double>::denorm_min()) == 0);
        QVERIFY(udiag::detail::f64_bits(-std::numeric_limits<double>::denorm_min()) == (1ull << 63));
    }

    void crc32TableMatchesReceiver()
    {
        const uint8_t *text = reinterpret_cast<const uint8_t *>("123456789");

        QCOMPARE(udiag::detail::crc32(text, 9), 0xCBF43926u);
        QCOMPARE(udiag::detail::crc32(nullptr, 0), 0u);

        /* Случайные данные разной длины: табличный CRC библиотеки и побитный в мониторе дают одно и то же. */
        for (uint32_t seed = 1; seed <= 60; seed++) {
            const size_t size = (seed * 37u) % 1500u;
            const Bytes data = pseudoRandom(size, seed * 7919u, seed % 4 == 0 ? 3 : 0);

            QVERIFY2(udiag::detail::crc32(data.data(), data.size()) == udiagrx::crc32(data.data(), data.size()),
                     qPrintable(QString("seed %1 size %2").arg(seed).arg(size)));
        }

        /* Тело настоящей схемы. */
        QCOMPARE(udiag::detail::crc32(SCHEMA.body, SCHEMA.body_size), udiagrx::crc32(SCHEMA.body, SCHEMA.body_size));
    }

    /* ---------- писатель: защита от неправильных вызовов ---------- */

    void writerSetOnlyTouchesCurrentRecordIntegers()
    {
        const auto payload = [](const size_t record, const auto &fill) {
            Bytes buf(256);
            udiag::data_writer w(OVERLAP, buf.data(), buf.size(), {SOURCE, 1, TIME});

            if (!w.begin(record)) {
                qFatal("begin failed");
            }

            fill(w);
            w.end();
            buf.resize(w.size());

            return firstPayload(buf);
        };

        /* R1 {A, C}: float, строка и поля других записей, которые по смещению "помещаются", игнорируются. */
        Bytes p = payload(0, [](udiag::data_writer &w) {
            w.set(OV_B, 0xFFFFFFFFu);
            w.set(OV_S, 0x41414141u);
            w.set(OV_T, 0x41u);
            w.set_float(OV_A, 1.0f);
            w.set_double(OV_A, 1.0);
            w.set_float(OV_B, 1.0f);
            w.set_string(OV_S, "zzzz");
            w.set_string(OV_A, "zzzz");
            w.set(999, 0xFF);
        });

        QCOMPARE(p, (Bytes{0, 0, 0, 0}));

        p = payload(0, [](udiag::data_writer &w) {
            w.set(OV_A, 0x5A);
            w.set_int(OV_C, -2);
        });
        QCOMPARE(p, (Bytes{0x5A, 0xFE, 0, 0}));

        /* R2 {B}: целые и строка не пишутся, хотя укладываются в 4 байта и пересекаются с B. */
        p = payload(1, [](udiag::data_writer &w) {
            w.set(OV_A, 0xFF);
            w.set_int(OV_C, -1);
            w.set(OV_S, 0xFFFFFFFFu);
            w.set_string(OV_S, "zzzz");
            w.set_float(OV_A, 3.0f);
        });
        QCOMPARE(p, (Bytes{0, 0, 0, 0}));

        p = payload(1, [](udiag::data_writer &w) { w.set_float(OV_B, 1.5f); });
        QCOMPARE(p, (Bytes{0x00, 0x00, 0xC0, 0x3F}));

        /* set_double на 32-битном поле приводится к float. */
        p = payload(1, [](udiag::data_writer &w) { w.set_double(OV_B, 2.0); });
        QCOMPARE(p, (Bytes{0x00, 0x00, 0x00, 0x40}));

        /* R3 {S}: строка пишется, всё остальное нет; nullptr игнорируется и прежний текст не трогает. */
        p = payload(2, [](udiag::data_writer &w) {
            w.set(OV_A, 0xFF);
            w.set(OV_S, 0x41414141u);
            w.set_float(OV_B, 1.0f);
            w.set_double(OV_B, 1.0);
            w.set_string(OV_T, "hi");
            w.set_string(OV_S, nullptr);
            w.set_string(OV_S, nullptr, 3);
        });
        QCOMPARE(p, (Bytes{0, 0, 0, 0}));

        p = payload(2, [](udiag::data_writer &w) {
            w.set_string(OV_S, "abc");
            w.set_string(OV_S, nullptr);
            w.set_string(OV_S, nullptr, 2);
        });
        QCOMPARE(p, (Bytes{'a', 'b', 'c', 0}));

        /* R4 {A, T}: строка "до конца записи" только в своей записи; текст заменяется целиком. */
        p = payload(3, [](udiag::data_writer &w) {
            w.set(OV_C, 0x7F);
            w.set_string(OV_S, "zzzz");
            w.set(OV_A, 7);
            w.set_string(OV_T, "xyz");
        });
        QCOMPARE(p, (Bytes{7, 0, 0, 0, 'x', 'y', 'z'}));

        p = payload(3, [](udiag::data_writer &w) {
            w.set_string(OV_T, "xyz");
            w.set_string(OV_T, "q");
            w.set_string(OV_T, nullptr);
        });
        QCOMPARE(p, (Bytes{0, 0, 0, 0, 'q'}));

        /* Постоянная часть R3 осталась прежней: чужая строка длину записи не изменила (это проверено размером выше). */
    }

    void writerWithoutOpenRecordIsHarmless()
    {
        Bytes buf(128, 0xEE);
        udiag::data_writer w(SCHEMA, buf.data(), buf.size(), {SOURCE, 1, TIME});

        const auto untouched = [&](const size_t size) {
            for (size_t i = size; i < buf.size(); i++) {
                if (buf[i] != 0xEE) {
                    return false;
                }
            }

            return true;
        };

        const auto misuse = [&]() {
            w.end();
            w.set(F_CODE, 1);
            w.set_int(F_CODE, -1);
            w.set_float(F_FLOAT, 1.0f);
            w.set_double(F_DOUBLE, 1.0);
            w.set_string(F_TEXT, "text");
            w.set_string(F_SERIAL, "serial");
            w.end();
        };

        QCOMPARE(int(w.size()), int(udiag::HEADER_SIZE));

        /* Записи нет совсем. */
        misuse();
        QCOMPARE(int(w.size()), int(udiag::HEADER_SIZE));
        QCOMPARE(int(w.records()), 0);
        QVERIFY(untouched(udiag::HEADER_SIZE));

        /* Неудачный begin() записи не открывает. */
        QVERIFY(!w.begin(99));
        misuse();
        QCOMPARE(int(w.size()), int(udiag::HEADER_SIZE));
        QCOMPARE(int(w.records()), 0);
        QVERIFY(untouched(udiag::HEADER_SIZE));

        /* Запись, которая не помещается в буфер. */
        {
            Bytes small(udiag::HEADER_SIZE + 4, 0xEE);
            udiag::data_writer tight(SCHEMA, small.data(), small.size(), {SOURCE, 1, TIME});

            QVERIFY(!tight.begin(REC_ALL));
            tight.set(F_U7, 5);
            tight.end();
            QCOMPARE(int(tight.size()), int(udiag::HEADER_SIZE));
            QCOMPARE(int(tight.records()), 0);

            for (size_t i = udiag::HEADER_SIZE; i < small.size(); i++) {
                QCOMPARE(int(small[i]), 0xEE);
            }
        }

        /* Обычная запись, затем лишние вызовы после end(): ничего не меняется. */
        QVERIFY(w.begin(REC_LOG));
        w.set(F_CODE, 5);
        w.end();

        const size_t size = udiag::HEADER_SIZE + udiag::ITEM_HEADER_SIZE + 2;
        const Bytes snapshot = buf;

        QCOMPARE(int(w.size()), int(size));
        QCOMPARE(int(w.records()), 1);

        misuse();
        w.set(F_CODE, 0x77);
        QCOMPARE(int(w.size()), int(size));
        QCOMPARE(int(w.records()), 1);
        QVERIFY(buf == snapshot);
    }

    void writerBeginDiscardsOpenRecord()
    {
        Bytes buf(128, 0xEE);
        udiag::data_writer w(SCHEMA, buf.data(), buf.size(), {SOURCE, 1, TIME});

        QVERIFY(w.begin(REC_ATTR));
        w.set(F_HEX, 0x1234);

        /* Повторный begin() без end(): незакрытая запись отбрасывается. */
        QVERIFY(w.begin(REC_LOG));
        w.set(F_CODE, 7);
        w.end();

        QCOMPARE(int(w.records()), 1);

        std::vector<Item> items = itemsOf(buf.data(), w.size());

        QCOMPARE(int(items.size()), 1);
        QCOMPARE(int(items[0].id), int(REC_LOG));
        QCOMPARE(items[0].payload, (Bytes{7, 0}));

        /* Неудачный begin() тоже отбрасывает открытую запись; end() после него ничего не делает. */
        const size_t size = w.size();

        QVERIFY(w.begin(REC_ATTR));
        w.set(F_HEX, 0x4321);
        QVERIFY(!w.begin(99));
        w.end();

        QCOMPARE(int(w.records()), 1);
        QCOMPARE(int(w.size()), int(size));
        QCOMPARE(int(itemsOf(buf.data(), w.size()).size()), 1);

        /* Писатель продолжает работать. */
        QVERIFY(w.begin(REC_ATTR));
        w.set(F_HEX, 0x4321);
        w.end();

        items = itemsOf(buf.data(), w.size());
        QCOMPARE(int(items.size()), 2);
        QCOMPARE(int(items[1].id), int(REC_ATTR));
        QCOMPARE(int(items[1].payload[0]), 0x21);
        QCOMPARE(int(items[1].payload[1]), 0x43);
    }

    void writerTinyBufferWritesNothing()
    {
        const udiag::header_t header = {SOURCE, 1, TIME};

        /* Меньше заголовка: в буфер не пишется ни байта. */
        for (const size_t capacity : {size_t(0), size_t(1), size_t(10), udiag::HEADER_SIZE - 1}) {
            Bytes buf(40, 0xAB);
            udiag::data_writer w(SCHEMA, buf.data(), capacity, header);

            QCOMPARE(int(w.size()), 0);
            QCOMPARE(int(w.records()), 0);
            QVERIFY(!w.begin(REC_LOG));
            QVERIFY(!w.begin(REC_LOG, TIME));
            QVERIFY(!w.begin(REC_LOG, TIME + 100));
            QVERIFY(!w.begin(REC_ATTR));
            QVERIFY(!w.begin(99));

            w.set(F_CODE, 0x55);
            w.set_string(F_TEXT, "text");
            w.end();

            QCOMPARE(int(w.size()), 0);
            QCOMPARE(int(w.records()), 0);

            for (const uint8_t b : buf) {
                QCOMPARE(int(b), 0xAB);
            }
        }

        /* Буфера нет вообще. */
        {
            udiag::data_writer w(SCHEMA, nullptr, 0, header);

            QCOMPARE(int(w.size()), 0);
            QVERIFY(!w.begin(REC_LOG));
            w.set(F_CODE, 1);
            w.end();
            QCOMPARE(int(w.size()), 0);
        }

        /* Ровно заголовок: пустое сообщение, запись не помещается. */
        {
            Bytes buf(udiag::HEADER_SIZE, 0xAB);
            udiag::data_writer w(SCHEMA, buf.data(), buf.size(), header);

            QCOMPARE(int(w.size()), int(udiag::HEADER_SIZE));
            QVERIFY(!w.begin(REC_LOG));

            udiagrx::Header h;

            QVERIFY(udiagrx::parseHeader(buf.data(), buf.size(), h));
        }

        /* Граница: запись LOG с пустым текстом занимает 3 + 2 байта. */
        for (const size_t extra : {size_t(4), size_t(5)}) {
            Bytes buf(udiag::HEADER_SIZE + extra, 0xAB);
            udiag::data_writer w(SCHEMA, buf.data(), buf.size(), header);

            QCOMPARE(w.begin(REC_LOG), extra == 5);
        }
    }

    void writerRejectsTimeFarFromHeader()
    {
        /* Время заголовка выше 2^32, чтобы вычитание проверялось и вниз. */
        const uint64_t base = 5000000000ull;
        const uint64_t window = 1ull << 31;

        Bytes buf(512);
        udiag::data_writer w(SCHEMA, buf.data(), buf.size(), {SOURCE, 1, base});

        const auto attempt = [&](const uint64_t time) {
            if (!w.begin(REC_LOG, time)) {
                return false;
            }

            w.set(F_CODE, 1);
            w.end();

            return true;
        };

        /* Допустимо: от -2^31 до 2^31 - 1 включительно. */
        QVERIFY(attempt(base + window - 1));
        QVERIFY(attempt(base - window));
        QVERIFY(attempt(base));
        QVERIFY(attempt(base + 1));
        QVERIFY(attempt(base - 1));
        QCOMPARE(int(w.records()), 5);

        const size_t size = w.size();

        /* Дальше: в сообщение ничего не добавляется, даже метка. */
        QVERIFY(!attempt(base + window));
        QVERIFY(!attempt(base - window - 1));
        QVERIFY(!attempt(base + (1ull << 40)));
        QVERIFY(!attempt(0));
        QVERIFY(!attempt(base + window + 1000));
        QVERIFY(!attempt(~0ull));
        QCOMPARE(int(w.size()), int(size));
        QCOMPARE(int(w.records()), 5);

        /* Писатель после отказов работает. */
        QVERIFY(attempt(base + 10));
        QCOMPARE(int(w.records()), 6);

        /* Принятые крайние времена приёмник восстанавливает точно. */
        buf.resize(w.size());

        const std::vector<Item> items = itemsOf(buf.data(), buf.size());
        std::vector<uint64_t> times;
        uint64_t now = base;

        for (const Item &it : items) {
            if (it.isMark) {
                now = udiagrx::markTime(base, it.low);
            } else {
                times.push_back(now);
            }
        }

        const uint64_t expected[] = {base + window - 1, base - window, base, base + 1, base - 1, base + 10};

        QCOMPARE(int(times.size()), 6);

        for (size_t i = 0; i < 6; i++) {
            QVERIFY2(times[i] == expected[i], qPrintable(QString("record %1").arg(i)));
        }

        /* Время рядом с нулём при малом заголовке: окно назад ограничено нулём, но не метками. */
        Bytes small(256);
        udiag::data_writer w2(SCHEMA, small.data(), small.size(), {SOURCE, 1, 1000});

        QVERIFY(w2.begin(REC_LOG, 0));
        w2.end();
        QVERIFY(w2.begin(REC_LOG, 1000 + window - 1));
        w2.end();
        QVERIFY(!w2.begin(REC_LOG, 1000 + window));
    }

    void schemaBodyMatchesHash()
    {
        QCOMPARE(SCHEMA.hash, udiag::detail::crc32(SCHEMA.body, SCHEMA.body_size));
        QCOMPARE(int(udiag::schema_size(SCHEMA_desc)), int(SCHEMA.body_size));
        QCOMPARE(int(udiag::check_schema(SCHEMA_desc)), int(udiag::SCHEMA_OK));
    }
};

QTEST_APPLESS_MAIN(TstUdiag)
#include "tst_udiag.moc"
