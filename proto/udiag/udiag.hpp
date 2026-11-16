#ifndef UDIAG_HPP
#define UDIAG_HPP

/*
 * udiag, версия 2: сборка сообщений диагностики на стороне устройства.
 *
 * Формат описан в proto/README.md. Здесь три части:
 *   1) описание данных проекта таблицами constexpr: перечисления, поля, записи;
 *   2) сборка тела схемы при компиляции (лежит во flash) с проверкой описания;
 *   3) сборка сообщений: схемы (build_schema_message) и данных (data_writer).
 *
 * Динамической памяти, исключений и RTTI нет. Сообщение собирается в буфере,
 * который даёт вызывающий; отправка - его же забота.
 *
 *   enum field_id : uint16_t { F_STATE, F_TEMP, F_TEXT };
 *   enum record_id : uint8_t { REC_CH, REC_LOG };
 *
 *   inline constexpr const char *const STATE_NAMES[] = {"idle", "run"};
 *   inline constexpr udiag::enum_desc_t ENUMS[] = {udiag::make_enum(STATE_NAMES)};
 *   inline constexpr udiag::field_desc_t FIELDS[] = {
 *       udiag::field_enum("STATE", 0, 8, 0),
 *       udiag::field_float("TEMP", 32).with_unit("C"),
 *       udiag::field_text("TEXT", 0),
 *   };
 *   inline constexpr uint16_t CH_FIELDS[] = {F_STATE, F_TEMP};
 *   inline constexpr uint16_t LOG_FIELDS[] = {F_TEXT};
 *   inline constexpr udiag::record_desc_t RECORDS[] = {
 *       udiag::make_record("CH", 8, CH_FIELDS),
 *       udiag::make_record("LOG", 0, LOG_FIELDS),
 *   };
 *   UDIAG_SCHEMA(SCHEMA, ENUMS, FIELDS, RECORDS);
 *
 * Номер записи (rec_id) - её место в таблице записей, номер поля - место в
 * таблице полей, номер перечисления - место в таблице перечислений.
 */

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace udiag {

/* ---------- формат ---------- */

inline constexpr uint8_t MAGIC0 = 0xD5; // не ASCII: текстовая строка так начаться не может
inline constexpr uint8_t MAGIC1 = 0xB7;
inline constexpr uint8_t VERSION = 2;

inline constexpr uint8_t MSG_SCHEMA = 0;
inline constexpr uint8_t MSG_DATA = 1;

inline constexpr size_t HEADER_SIZE = 20;
inline constexpr size_t ITEM_HEADER_SIZE = 3; // u8 rec_id, u16 len

/* Служебный элемент сообщения данных: время следующих за ним записей. */
inline constexpr uint8_t REC_TIME_MARK = 0xFF;
inline constexpr size_t TIME_MARK_SIZE = 4;

inline constexpr uint8_t TYPE_UINT = 0;
inline constexpr uint8_t TYPE_INT = 1;
inline constexpr uint8_t TYPE_FLOAT = 2;
inline constexpr uint8_t TYPE_STRING = 3;
inline constexpr uint8_t TYPE_INVALID = 0xFF; // описание поля не укладывается в формат

inline constexpr uint8_t ATTR_ENUM = 1;
inline constexpr uint8_t ATTR_UNIT = 2;
inline constexpr uint8_t ATTR_SCALE = 3;
inline constexpr uint8_t ATTR_OFFSET = 4;
inline constexpr uint8_t ATTR_FORMAT = 5;

inline constexpr uint8_t FORMAT_DEC = 0;
inline constexpr uint8_t FORMAT_HEX = 1;
inline constexpr uint8_t FORMAT_BIN = 2;

inline constexpr uint8_t NO_ENUM = 0xFF;

inline constexpr size_t MAX_NAME = 255;
inline constexpr size_t MAX_RECORDS = 255; // rec_id 0xFF занят меткой времени
inline constexpr size_t MAX_SCHEMA_PARTS = 255;

/* Рекомендуемый потолок сообщения для UDP: с запасом под HSR-тег и заголовки IP/UDP. */
inline constexpr size_t UDP_MAX_MESSAGE = 1400;

/* ---------- описание данных ---------- */

struct enum_value_t {
    int32_t value;
    const char *name;
};

/* Перечисление задаётся либо парами (значение, имя), либо именами подряд от нуля. */
struct enum_desc_t {
    const enum_value_t *values;
    const char *const *names;
    uint16_t count;
};

template <size_t N>
constexpr enum_desc_t make_enum(const enum_value_t (&values)[N]) {
    return {values, nullptr, (uint16_t) N};
}

template <size_t N>
constexpr enum_desc_t make_enum(const char *const (&names)[N]) {
    return {nullptr, names, (uint16_t) N};
}

struct field_desc_t {
    const char *name;
    uint8_t type; // TYPE_*
    uint16_t bit_offset;
    uint16_t bit_width; // у строки 0 - "до конца записи"
    uint8_t enum_id; // номер перечисления или NO_ENUM
    uint8_t format; // FORMAT_*
    const char *unit; // единица измерения или nullptr
    double scale; // показываемое значение: сырое * scale + offset
    double offset;

    constexpr field_desc_t with_enum(const uint8_t id) const {
        field_desc_t f = *this;
        f.enum_id = id;
        return f;
    }

    constexpr field_desc_t with_unit(const char *text) const {
        field_desc_t f = *this;
        f.unit = text;
        return f;
    }

    constexpr field_desc_t with_scale(const double k, const double b = 0.0) const {
        field_desc_t f = *this;
        f.scale = k;
        f.offset = b;
        return f;
    }

    constexpr field_desc_t as_hex() const {
        field_desc_t f = *this;
        f.format = FORMAT_HEX;
        return f;
    }

    constexpr field_desc_t as_bin() const {
        field_desc_t f = *this;
        f.format = FORMAT_BIN;
        return f;
    }
};

/*
 * Поле общего вида; смещение и ширина в битах. Значения, которые не укладываются
 * в формат (больше 65535), дают поле типа TYPE_INVALID - его отвергнет check_schema().
 */
constexpr field_desc_t field(const char *name, const uint8_t type, const uint32_t bit_offset, const uint32_t bit_width) {
    return {name,
            (bit_offset > 0xFFFF || bit_width > 0xFFFF) ? TYPE_INVALID : type,
            (uint16_t) bit_offset,
            (uint16_t) bit_width,
            NO_ENUM,
            FORMAT_DEC,
            nullptr,
            1.0,
            0.0};
}

constexpr field_desc_t field_bit(const char *name, const uint32_t bit_offset) {
    return field(name, TYPE_UINT, bit_offset, 1);
}

constexpr field_desc_t field_uint(const char *name, const uint32_t bit_offset, const uint32_t bit_width) {
    return field(name, TYPE_UINT, bit_offset, bit_width);
}

constexpr field_desc_t field_int(const char *name, const uint32_t bit_offset, const uint32_t bit_width) {
    return field(name, TYPE_INT, bit_offset, bit_width);
}

/* Перечисление на беззнаковом поле; для отрицательных значений - field_int(...).with_enum(...). */
constexpr field_desc_t field_enum(const char *name, const uint32_t bit_offset, const uint32_t bit_width,
                                  const uint8_t enum_id) {
    return field(name, TYPE_UINT, bit_offset, bit_width).with_enum(enum_id);
}

/* bit_width: 32 (float) или 64 (double). */
constexpr field_desc_t field_float(const char *name, const uint32_t bit_offset, const uint32_t bit_width = 32) {
    return field(name, TYPE_FLOAT, bit_offset, bit_width);
}

/* Строка заданной длины; смещение и длина в байтах. */
constexpr field_desc_t field_string(const char *name, const uint32_t byte_offset, const uint32_t byte_size) {
    return field(name, TYPE_STRING, (byte_offset > 0xFFFF) ? 0x10000u : byte_offset * 8,
                 (byte_size > 0xFFFF) ? 0x10000u : byte_size * 8);
}

/* Строка до конца записи; byte_offset равен длине постоянной части записи. */
constexpr field_desc_t field_text(const char *name, const uint32_t byte_offset) {
    return field(name, TYPE_STRING, (byte_offset > 0xFFFF) ? 0x10000u : byte_offset * 8, 0);
}

struct record_desc_t {
    const char *name;
    uint32_t payload_size; // длина постоянной части, байт; не больше 65535
    const uint16_t *fields; // номера полей
    uint16_t field_count;
};

template <size_t N>
constexpr record_desc_t make_record(const char *name, const size_t payload_size, const uint16_t (&fields)[N]) {
    return {name, (payload_size > 0xFFFF) ? 0x10000u : (uint32_t) payload_size, fields, (uint16_t) N};
}

struct schema_desc_t {
    const enum_desc_t *enums;
    size_t enum_count;
    const field_desc_t *fields;
    size_t field_count;
    const record_desc_t *records;
    size_t record_count;
};

template <size_t E, size_t F, size_t R>
constexpr schema_desc_t make_desc(const enum_desc_t (&enums)[E], const field_desc_t (&fields)[F],
                                  const record_desc_t (&records)[R]) {
    return {enums, E, fields, F, records, R};
}

/* Описание без перечислений. */
template <size_t F, size_t R>
constexpr schema_desc_t make_desc(const field_desc_t (&fields)[F], const record_desc_t (&records)[R]) {
    return {nullptr, 0, fields, F, records, R};
}

/* ---------- проверка описания ---------- */

enum schema_error_t : uint8_t {
    SCHEMA_OK,
    SCHEMA_TOO_MANY, // перечислений, полей или записей больше, чем позволяет формат
    SCHEMA_BAD_NAME, // имени нет или оно длиннее MAX_NAME
    SCHEMA_BAD_TYPE, // неизвестный тип или недопустимая для типа ширина
    SCHEMA_BAD_ALIGN, // строка не на границе байта
    SCHEMA_BAD_ENUM, // номер перечисления вне таблицы или перечисление у нецелого поля
    SCHEMA_BAD_NUMBER, // масштаб или смещение не являются конечным числом
    SCHEMA_BAD_FIELD_ID, // запись ссылается на поле вне таблицы
    SCHEMA_FIELD_OUTSIDE, // поле не помещается в постоянную часть записи
    SCHEMA_BAD_TAIL, // строка "до конца записи" стоит не сразу за постоянной частью или их несколько
    SCHEMA_TOO_BIG, // постоянная часть записи длиннее 65535 байт
    SCHEMA_DUPLICATE_NAME, // две записи с одним именем или два поля с одним именем в одной записи
};

namespace detail {

constexpr size_t length(const char *s) {
    size_t n = 0;

    while (s[n] != '\0')
    {
        n++;
    }

    return n;
}

constexpr bool name_ok(const char *s) {
    return s != nullptr && length(s) <= MAX_NAME;
}

constexpr bool equal(const char *a, const char *b) {
    size_t i = 0;

    while (a[i] != '\0' && a[i] == b[i])
    {
        i++;
    }

    return a[i] == b[i];
}

constexpr bool finite(const double v) {
    return v == v && v <= 1.7976931348623157e308 && v >= -1.7976931348623157e308;
}

/* Двоичное представление double (IEEE 754) при компиляции; v - конечное число. */
constexpr uint64_t f64_bits(double v) {
    if (v == 0.0)
    {
        return 0;
    }

    uint64_t sign = 0;

    if (v < 0.0)
    {
        sign = 1ull << 63;
        v = -v;
    }

    int exp = 0;

    while (v >= 2.0)
    {
        v /= 2.0;
        exp++;
    }

    while (v < 1.0)
    {
        v *= 2.0;
        exp--;
    }

    if (exp < -1022)
    {
        return sign; // денормализованные числа не нужны: считаем нулём
    }

    /* v в [1, 2): дробная часть умещается в 52 бита точно. */
    const uint64_t mantissa = (uint64_t) ((v - 1.0) * 4503599627370496.0);

    return sign | ((uint64_t) (exp + 1023) << 52) | mantissa;
}

/*
 * CRC-32 тела схемы. Вызывается только при компиляции, поэтому таблица строится
 * тут же и во flash не попадает; побитный счёт на больших схемах упирался бы в
 * предел шагов constexpr.
 */
constexpr uint32_t crc32(const uint8_t *data, const size_t size) {
    uint32_t table[256] = {};

    for (uint32_t n = 0; n < 256; n++)
    {
        uint32_t c = n;

        for (int bit = 0; bit < 8; bit++)
        {
            c = (c >> 1) ^ ((c & 1u) ? 0xEDB88320u : 0u);
        }

        table[n] = c;
    }

    uint32_t crc = 0xFFFFFFFFu;

    for (size_t i = 0; i < size; i++)
    {
        crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    }

    return ~crc;
}

} // namespace detail

constexpr schema_error_t check_field(const schema_desc_t &d, const field_desc_t &f) {
    if (!detail::name_ok(f.name) || (f.unit != nullptr && detail::length(f.unit) > MAX_NAME))
    {
        return SCHEMA_BAD_NAME;
    }

    if (!detail::finite(f.scale) || !detail::finite(f.offset))
    {
        return SCHEMA_BAD_NUMBER;
    }

    if (f.enum_id != NO_ENUM && (f.enum_id >= d.enum_count || (f.type != TYPE_UINT && f.type != TYPE_INT)))
    {
        return SCHEMA_BAD_ENUM;
    }

    /* Беззнаковое поле отрицательного значения не передаст: имя такого значения не нашлось бы никогда. */
    if (f.enum_id != NO_ENUM && f.type == TYPE_UINT && d.enums[f.enum_id].values != nullptr)
    {
        for (size_t i = 0; i < d.enums[f.enum_id].count; i++)
        {
            if (d.enums[f.enum_id].values[i].value < 0)
            {
                return SCHEMA_BAD_ENUM;
            }
        }
    }

    switch (f.type)
    {
    case TYPE_UINT:
    case TYPE_INT:
        return (f.bit_width >= 1 && f.bit_width <= 64) ? SCHEMA_OK : SCHEMA_BAD_TYPE;
    case TYPE_FLOAT:
        return (f.bit_width == 32 || f.bit_width == 64) ? SCHEMA_OK : SCHEMA_BAD_TYPE;
    case TYPE_STRING:
        return (f.bit_offset % 8 == 0 && f.bit_width % 8 == 0) ? SCHEMA_OK : SCHEMA_BAD_ALIGN;
    default:
        break;
    }

    return SCHEMA_BAD_TYPE;
}

constexpr schema_error_t check_record(const schema_desc_t &d, const record_desc_t &r) {
    if (!detail::name_ok(r.name))
    {
        return SCHEMA_BAD_NAME;
    }

    if (r.payload_size > 0xFFFF)
    {
        return SCHEMA_TOO_BIG;
    }

    size_t tails = 0;

    for (size_t i = 0; i < r.field_count; i++)
    {
        if (r.fields[i] >= d.field_count)
        {
            return SCHEMA_BAD_FIELD_ID;
        }

        const field_desc_t &f = d.fields[r.fields[i]];

        /* Имя поля - имя сигнала в мониторе: два одинаковых в одной записи слились бы. */
        for (size_t k = 0; k < i; k++)
        {
            if (r.fields[k] < d.field_count && detail::equal(d.fields[r.fields[k]].name, f.name))
            {
                return SCHEMA_DUPLICATE_NAME;
            }
        }

        if (f.type == TYPE_STRING && f.bit_width == 0)
        {
            if (f.bit_offset != (size_t) r.payload_size * 8 || ++tails > 1)
            {
                return SCHEMA_BAD_TAIL;
            }
        }
        else if ((size_t) f.bit_offset + f.bit_width > (size_t) r.payload_size * 8)
        {
            return SCHEMA_FIELD_OUTSIDE;
        }
    }

    return SCHEMA_OK;
}

constexpr schema_error_t check_schema(const schema_desc_t &d) {
    if (d.enum_count > 255 || d.field_count > 65535 || d.record_count > MAX_RECORDS)
    {
        return SCHEMA_TOO_MANY;
    }

    for (size_t e = 0; e < d.enum_count; e++)
    {
        for (size_t i = 0; i < d.enums[e].count; i++)
        {
            const char *name = (d.enums[e].names != nullptr) ? d.enums[e].names[i] : d.enums[e].values[i].name;

            if (!detail::name_ok(name))
            {
                return SCHEMA_BAD_NAME;
            }
        }
    }

    for (size_t f = 0; f < d.field_count; f++)
    {
        const schema_error_t error = check_field(d, d.fields[f]);

        if (error != SCHEMA_OK)
        {
            return error;
        }
    }

    for (size_t r = 0; r < d.record_count; r++)
    {
        const schema_error_t error = check_record(d, d.records[r]);

        if (error != SCHEMA_OK)
        {
            return error;
        }

        for (size_t k = 0; k < r; k++)
        {
            if (detail::equal(d.records[k].name, d.records[r].name))
            {
                return SCHEMA_DUPLICATE_NAME;
            }
        }
    }

    return SCHEMA_OK;
}

/* ---------- тело схемы ---------- */

namespace detail {

struct count_sink_t {
    size_t size;

    constexpr void put(const uint8_t) { size++; }
};

template <class Sink>
constexpr void put_u16(Sink &s, const uint16_t v) {
    s.put((uint8_t) (v & 0xFF));
    s.put((uint8_t) (v >> 8));
}

template <class Sink>
constexpr void put_u32(Sink &s, const uint32_t v) {
    put_u16(s, (uint16_t) (v & 0xFFFF));
    put_u16(s, (uint16_t) (v >> 16));
}

template <class Sink>
constexpr void put_f64(Sink &s, const double v) {
    const uint64_t bits = f64_bits(v);

    put_u32(s, (uint32_t) (bits & 0xFFFFFFFFu));
    put_u32(s, (uint32_t) (bits >> 32));
}

template <class Sink>
constexpr void put_name(Sink &s, const char *name) {
    const size_t len = length(name);

    s.put((uint8_t) len);

    for (size_t i = 0; i < len; i++)
    {
        s.put((uint8_t) name[i]);
    }
}

template <class Sink>
constexpr void put_field(Sink &s, const field_desc_t &f) {
    const bool scaled = f.scale != 1.0 || f.offset != 0.0;
    const uint8_t attrs =
        (uint8_t) ((f.enum_id != NO_ENUM) + (f.unit != nullptr) + (scaled ? 2 : 0) + (f.format != FORMAT_DEC));

    put_name(s, f.name);
    s.put(f.type);
    put_u16(s, f.bit_offset);
    put_u16(s, f.bit_width);
    s.put(attrs);

    if (f.enum_id != NO_ENUM)
    {
        s.put(ATTR_ENUM);
        s.put(1);
        s.put(f.enum_id);
    }

    if (f.unit != nullptr)
    {
        s.put(ATTR_UNIT);
        put_name(s, f.unit); // длина атрибута и текст - та же раскладка, что у имени
    }

    if (scaled)
    {
        s.put(ATTR_SCALE);
        s.put(8);
        put_f64(s, f.scale);
        s.put(ATTR_OFFSET);
        s.put(8);
        put_f64(s, f.offset);
    }

    if (f.format != FORMAT_DEC)
    {
        s.put(ATTR_FORMAT);
        s.put(1);
        s.put(f.format);
    }
}

template <class Sink>
constexpr void put_schema(Sink &s, const schema_desc_t &d) {
    s.put((uint8_t) d.enum_count);

    for (size_t e = 0; e < d.enum_count; e++)
    {
        const enum_desc_t &en = d.enums[e];

        put_u16(s, en.count);

        for (size_t i = 0; i < en.count; i++)
        {
            if (en.names != nullptr)
            {
                put_u32(s, (uint32_t) i);
                put_name(s, en.names[i]);
            }
            else
            {
                put_u32(s, (uint32_t) en.values[i].value);
                put_name(s, en.values[i].name);
            }
        }
    }

    put_u16(s, (uint16_t) d.field_count);

    for (size_t f = 0; f < d.field_count; f++)
    {
        put_field(s, d.fields[f]);
    }

    s.put((uint8_t) d.record_count);

    for (size_t r = 0; r < d.record_count; r++)
    {
        const record_desc_t &rec = d.records[r];

        s.put((uint8_t) r);
        put_name(s, rec.name);
        put_u16(s, (uint16_t) rec.payload_size);
        put_u16(s, rec.field_count);

        for (size_t i = 0; i < rec.field_count; i++)
        {
            put_u16(s, rec.fields[i]);
        }
    }
}

} // namespace detail

/* Длина тела схемы, байт. Описание должно пройти check_schema(). */
constexpr size_t schema_size(const schema_desc_t &d) {
    detail::count_sink_t s = {0};

    detail::put_schema(s, d);

    return s.size;
}

template <size_t N>
struct schema_blob_t {
    uint8_t data[N];
    size_t size;
    uint32_t hash;

    constexpr void put(const uint8_t v) {
        if (size < N)
        {
            data[size++] = v;
        }
    }
};

/* Тело схемы и его хеш. N - schema_size() того же описания. */
template <size_t N>
constexpr schema_blob_t<N> make_schema_blob(const schema_desc_t &d) {
    schema_blob_t<N> s = {};

    detail::put_schema(s, d);
    s.hash = detail::crc32(s.data, s.size);

    return s;
}

/* Всё, что нужно для сборки сообщений: описание и готовое тело схемы. */
struct schema_t {
    const schema_desc_t *desc;
    const uint8_t *body;
    size_t body_size;
    uint32_t hash;
};

template <size_t N>
constexpr schema_t make_schema(const schema_desc_t &desc, const schema_blob_t<N> &blob) {
    return {&desc, blob.data, blob.size, blob.hash};
}

/*
 * Заводит схему NAME (udiag::schema_t) из таблиц перечислений, полей и записей.
 * Ошибка описания останавливает сборку, сообщение компилятора называет причину.
 * Для описания без перечислений - UDIAG_SCHEMA_NO_ENUMS.
 *
 * Макрос раскрывается в области пространства имён (не в классе и не в функции).
 * Таблицы, которые ему передаются, объявляются inline constexpr - как в примере.
 * Схема считается при компиляции в каждой единице трансляции, где раскрыт макрос:
 * большую схему (сотни полей) стоит раскрывать в одном .cpp.
 */
#define UDIAG_SCHEMA(NAME, ENUMS, FIELDS, RECORDS) \
    inline constexpr ::udiag::schema_desc_t NAME##_desc = ::udiag::make_desc(ENUMS, FIELDS, RECORDS); \
    UDIAG_SCHEMA_FROM_DESC(NAME)

#define UDIAG_SCHEMA_NO_ENUMS(NAME, FIELDS, RECORDS) \
    inline constexpr ::udiag::schema_desc_t NAME##_desc = ::udiag::make_desc(FIELDS, RECORDS); \
    UDIAG_SCHEMA_FROM_DESC(NAME)

#define UDIAG_SCHEMA_CHECK(NAME, CODE, TEXT) \
    static_assert(::udiag::check_schema(NAME##_desc) != ::udiag::CODE, "udiag schema: " TEXT)

#define UDIAG_SCHEMA_FROM_DESC(NAME) \
    UDIAG_SCHEMA_CHECK(NAME, SCHEMA_TOO_MANY, "too many enums, fields or records"); \
    UDIAG_SCHEMA_CHECK(NAME, SCHEMA_BAD_NAME, "a name is missing or longer than 255 bytes"); \
    UDIAG_SCHEMA_CHECK(NAME, SCHEMA_BAD_TYPE, "unknown field type, bad width for the type, or offset/width above 65535"); \
    UDIAG_SCHEMA_CHECK(NAME, SCHEMA_BAD_ALIGN, "a string field is not byte-aligned"); \
    UDIAG_SCHEMA_CHECK(NAME, SCHEMA_BAD_ENUM, \
                       "bad enum id, enum on a non-integer field, or negative enum value on an unsigned field"); \
    UDIAG_SCHEMA_CHECK(NAME, SCHEMA_BAD_NUMBER, "scale or offset is not a finite number"); \
    UDIAG_SCHEMA_CHECK(NAME, SCHEMA_BAD_FIELD_ID, "a record refers to a field outside the field table"); \
    UDIAG_SCHEMA_CHECK(NAME, SCHEMA_FIELD_OUTSIDE, "a field does not fit into the fixed part of its record"); \
    UDIAG_SCHEMA_CHECK(NAME, SCHEMA_BAD_TAIL, \
                       "a to-the-end string must start right after the fixed part, one per record"); \
    UDIAG_SCHEMA_CHECK(NAME, SCHEMA_TOO_BIG, "record fixed part is longer than 65535 bytes"); \
    UDIAG_SCHEMA_CHECK(NAME, SCHEMA_DUPLICATE_NAME, "duplicate record name or duplicate field name in a record"); \
    static_assert(::udiag::check_schema(NAME##_desc) == ::udiag::SCHEMA_OK, "udiag schema: bad description"); \
    inline constexpr auto NAME##_blob = \
        ::udiag::make_schema_blob<::udiag::schema_size(NAME##_desc)>(NAME##_desc); \
    inline constexpr ::udiag::schema_t NAME = ::udiag::make_schema(NAME##_desc, NAME##_blob)

/* ---------- сборка сообщений ---------- */

inline void put_u16(uint8_t *p, const uint16_t v) {
    p[0] = (uint8_t) v;
    p[1] = (uint8_t) (v >> 8);
}

inline void put_u32(uint8_t *p, const uint32_t v) {
    p[0] = (uint8_t) v;
    p[1] = (uint8_t) (v >> 8);
    p[2] = (uint8_t) (v >> 16);
    p[3] = (uint8_t) (v >> 24);
}

inline void put_u64(uint8_t *p, const uint64_t v) {
    put_u32(p, (uint32_t) v);
    put_u32(p + 4, (uint32_t) (v >> 32));
}

struct header_t {
    uint16_t source; // номер источника
    uint16_t seq; // порядковый номер сообщения, общий для схемы и данных
    uint64_t time_us; // время устройства в момент отправки, мкс
};

inline size_t put_header(uint8_t *p, const uint8_t type, const uint32_t schema_hash, const header_t &h) {
    p[0] = MAGIC0;
    p[1] = MAGIC1;
    p[2] = VERSION;
    p[3] = type;
    put_u32(p + 4, schema_hash);
    put_u16(p + 8, h.source);
    put_u16(p + 10, h.seq);
    put_u64(p + 12, h.time_us);

    return HEADER_SIZE;
}

namespace detail {

inline size_t name_length(const char *name) {
    if (name == nullptr)
    {
        return 0;
    }

    const size_t len = std::strlen(name);

    return (len < MAX_NAME) ? len : MAX_NAME;
}

/* Сколько байт тела схемы входит в одно сообщение; 0 - сообщение слишком мало. */
inline size_t schema_chunk(const size_t name_len, const size_t max_message) {
    const size_t overhead = HEADER_SIZE + 3 + name_len;

    return (max_message > overhead) ? max_message - overhead : 0;
}

} // namespace detail

/*
 * На сколько сообщений делится схема при потолке сообщения max_message байт.
 * name - имя устройства для монитора (может быть nullptr). 0 - схему так не
 * передать: сообщение слишком мало или частей вышло бы больше MAX_SCHEMA_PARTS.
 */
inline size_t schema_parts(const schema_t &s, const char *name, const size_t max_message) {
    const size_t chunk = detail::schema_chunk(detail::name_length(name), max_message);

    if (chunk == 0)
    {
        return 0;
    }

    const size_t parts = (s.body_size + chunk - 1) / chunk;

    return (parts >= 1 && parts <= MAX_SCHEMA_PARTS) ? parts : 0;
}

/*
 * Сообщение схемы с частью part (от нуля, всего schema_parts()). У каждой части
 * свой порядковый номер в заголовке. out вмещает max_message байт; name и
 * max_message те же, что в schema_parts(). Возвращает длину сообщения, 0 - ошибка.
 */
inline size_t build_schema_message(uint8_t *out, const size_t max_message, const schema_t &s, const header_t &h,
                                   const char *name, const size_t part) {
    const size_t name_len = detail::name_length(name);
    const size_t chunk_max = detail::schema_chunk(name_len, max_message);
    const size_t parts = schema_parts(s, name, max_message);

    if (parts == 0 || part >= parts)
    {
        return 0;
    }

    const size_t offset = part * chunk_max;
    const size_t rest = s.body_size - offset;
    const size_t chunk = (rest < chunk_max) ? rest : chunk_max;

    size_t len = put_header(out, MSG_SCHEMA, s.hash, h);

    out[len++] = (uint8_t) part;
    out[len++] = (uint8_t) parts;
    out[len++] = (uint8_t) name_len;

    if (name_len > 0)
    {
        std::memcpy(out + len, name, name_len);
        len += name_len;
    }

    std::memcpy(out + len, s.body + offset, chunk);

    return len + chunk;
}

/*
 * Собирает сообщение данных в чужом буфере.
 *
 *   data_writer w(SCHEMA, buf, sizeof(buf), header);
 *
 *   if (w.begin(REC_CH)) { w.set(F_STATE, ...); w.end(); }      // время из заголовка
 *   if (w.begin(REC_LOG, event_us)) { w.set_string(F_TEXT, "..."); w.end(); }
 *
 *   send(buf, w.size());
 *
 * begin() возвращает false, если запись не помещается; такая запись в сообщение
 * не попадает. Неправильные вызовы безвредны: set*() и end() без открытой записи
 * ничего не делают, поле не из текущей записи или не того типа игнорируется,
 * begin() при незакрытой записи её отбрасывает. В буфере меньше HEADER_SIZE
 * байт сообщение не собирается (size() == 0).
 */
class data_writer {
public:
    data_writer(const schema_t &schema, uint8_t *buf, const size_t capacity, const header_t &h)
        : desc_(*schema.desc),
          buf_(buf),
          capacity_((capacity >= HEADER_SIZE) ? capacity : 0),
          size_((capacity >= HEADER_SIZE) ? put_header(buf, MSG_DATA, schema.hash, h) : 0),
          header_time_(h.time_us),
          time_(h.time_us),
          record_(nullptr),
          payload_(nullptr),
          payload_size_(0),
          records_(0) {}

    /* Запись со временем предыдущей записи; у первой - время из заголовка. */
    bool begin(const size_t record) { return start(record, false, 0); }

    /*
     * Запись со своим временем, мкс. Если оно отличается от времени предыдущей
     * записи, перед записью встаёт метка времени. Время дальше 35 минут от
     * времени из заголовка (2^31 мкс в любую сторону) метка передать не может:
     * такая запись не принимается, begin() возвращает false.
     */
    bool begin(const size_t record, const uint64_t time_us) { return start(record, true, time_us); }

    /* Целое поле (без знака, со знаком, перечисление, бит). Значение обрезается до ширины поля. */
    void set(const size_t field, const uint64_t value) {
        const field_desc_t *f = find(field, TYPE_UINT, TYPE_INT);

        if (f != nullptr)
        {
            put_bits(*f, value);
        }
    }

    void set_int(const size_t field, const int64_t value) { set(field, (uint64_t) value); }

    /* Поле с плавающей точкой: значение приводится к ширине поля (32 или 64 бита). */
    void set_float(const size_t field, const float value) {
        const field_desc_t *f = find(field, TYPE_FLOAT, TYPE_FLOAT);

        if (f == nullptr)
        {
            return;
        }

        if (f->bit_width == 64)
        {
            put_double(*f, (double) value);
        }
        else
        {
            put_float(*f, value);
        }
    }

    void set_double(const size_t field, const double value) {
        const field_desc_t *f = find(field, TYPE_FLOAT, TYPE_FLOAT);

        if (f == nullptr)
        {
            return;
        }

        if (f->bit_width == 64)
        {
            put_double(*f, value);
        }
        else
        {
            put_float(*f, (float) value);
        }
    }

    /*
     * Строковое поле. Текст длиннее поля обрезается; у строки "до конца записи"
     * - по свободному месту в буфере. Такая строка задаёт длину записи, поэтому
     * повторный вызов для неё заменяет текст.
     */
    void set_string(const size_t field, const char *text, const size_t len) {
        const field_desc_t *f = find(field, TYPE_STRING, TYPE_STRING);

        if (f == nullptr || text == nullptr)
        {
            return;
        }

        const size_t offset = f->bit_offset / 8;

        if (f->bit_width == 0)
        {
            if (offset != fixed_size_)
            {
                return;
            }

            const size_t room = capacity_ - (size_ + ITEM_HEADER_SIZE + fixed_size_);
            const size_t limit = 0xFFFF - fixed_size_;
            size_t n = (len < room) ? len : room;

            n = (n < limit) ? n : limit;
            std::memcpy(payload_ + offset, text, n);
            payload_size_ = fixed_size_ + n;

            return;
        }

        const size_t size = f->bit_width / 8;
        const size_t n = (len < size) ? len : size;

        std::memcpy(payload_ + offset, text, n);
        std::memset(payload_ + offset + n, 0, size - n);
    }

    void set_string(const size_t field, const char *text) {
        if (text != nullptr)
        {
            set_string(field, text, std::strlen(text));
        }
    }

    void end() {
        if (record_ == nullptr)
        {
            return;
        }

        put_u16(payload_ - 2, (uint16_t) payload_size_);
        size_ += ITEM_HEADER_SIZE + payload_size_;
        record_ = nullptr;
        payload_ = nullptr;
        payload_size_ = 0;
        fixed_size_ = 0;
        records_++;
    }

    /* Длина собранного сообщения и число записей в нём. */
    size_t size() const { return size_; }
    size_t records() const { return records_; }

private:
    bool start(const size_t record, const bool timed, const uint64_t time_us) {
        /* Незакрытая запись отбрасывается: её место займёт новая. */
        record_ = nullptr;
        payload_ = nullptr;
        payload_size_ = 0;
        fixed_size_ = 0;

        if (record >= desc_.record_count || desc_.records[record].payload_size > 0xFFFF)
        {
            return false;
        }

        if (timed)
        {
            /* Метка несёт младшие 32 бита: приёмник восстановит время только рядом с заголовком. */
            const int64_t away = (int64_t) (time_us - header_time_);

            if (away < -2147483648LL || away > 2147483647LL)
            {
                return false;
            }
        }

        const size_t fixed = desc_.records[record].payload_size;
        const bool mark = timed && time_us != time_;
        const size_t need = (mark ? ITEM_HEADER_SIZE + TIME_MARK_SIZE : 0) + ITEM_HEADER_SIZE + fixed;

        if (size_ + need > capacity_)
        {
            return false;
        }

        if (mark)
        {
            buf_[size_] = REC_TIME_MARK;
            put_u16(buf_ + size_ + 1, (uint16_t) TIME_MARK_SIZE);
            put_u32(buf_ + size_ + ITEM_HEADER_SIZE, (uint32_t) time_us);
            size_ += ITEM_HEADER_SIZE + TIME_MARK_SIZE;
            time_ = time_us;
        }

        buf_[size_] = (uint8_t) record;
        record_ = &desc_.records[record];
        payload_ = buf_ + size_ + ITEM_HEADER_SIZE;
        payload_size_ = fixed;
        fixed_size_ = fixed;
        std::memset(payload_, 0, fixed);

        return true;
    }

    /*
     * Поле текущей записи, если оно одного из двух типов и лежит в её пределах;
     * иначе nullptr. Проверка по списку полей записи не даёт значению одной
     * записи молча затереть поля другой.
     */
    const field_desc_t *find(const size_t field, const uint8_t type_a, const uint8_t type_b) const {
        if (record_ == nullptr || field >= desc_.field_count)
        {
            return nullptr;
        }

        const field_desc_t &f = desc_.fields[field];

        if (f.type != type_a && f.type != type_b)
        {
            return nullptr;
        }

        const bool tail = f.type == TYPE_STRING && f.bit_width == 0;

        if (!tail && (size_t) f.bit_offset + f.bit_width > fixed_size_ * 8)
        {
            return nullptr;
        }

        for (size_t i = 0; i < record_->field_count; i++)
        {
            if (record_->fields[i] == field)
            {
                return &f;
            }
        }

        return nullptr;
    }

    void put_bits(const field_desc_t &f, const uint64_t value) {
        size_t pos = f.bit_offset;
        size_t left = f.bit_width;
        uint64_t rest = value;

        while (left > 0)
        {
            const size_t shift = pos & 7;
            const size_t take = (8 - shift < left) ? 8 - shift : left;
            const uint8_t mask = (uint8_t) (((1u << take) - 1u) << shift);
            uint8_t &byte = payload_[pos >> 3];

            byte = (uint8_t) ((byte & (uint8_t) ~mask) | (((uint8_t) rest << shift) & mask));
            rest >>= take;
            pos += take;
            left -= take;
        }
    }

    void put_float(const field_desc_t &f, const float value) {
        uint32_t bits = 0;

        std::memcpy(&bits, &value, sizeof(bits));
        put_bits(f, bits);
    }

    void put_double(const field_desc_t &f, const double value) {
        uint64_t bits = 0;

        std::memcpy(&bits, &value, sizeof(bits));
        put_bits(f, bits);
    }

    const schema_desc_t &desc_;
    uint8_t *buf_;
    size_t capacity_;
    size_t size_;
    uint64_t header_time_;
    uint64_t time_; // время, которое монитор припишет следующей записи без метки
    const record_desc_t *record_; // открытая запись или nullptr
    uint8_t *payload_;
    size_t payload_size_;
    size_t fixed_size_ = 0;
    size_t records_;
};

} // namespace udiag

#endif
