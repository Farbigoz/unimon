/*
 * Пример встраивания udiag: описание данных и отправка.
 *
 * Собирается обычным компилятором и печатает сообщения в шестнадцатеричном виде -
 * вместо печати в проекте стоит отправка в UDP или UART.
 */

#include "udiag/udiag.hpp"
#include "udiag/udiag_frame.hpp"

#include <cstdio>

namespace example {

/* ---------- описание данных ---------- */

enum enum_id : uint8_t {
    ENUM_MODE,
    ENUM_FAULT,
};

/* Имена подряд от нуля... */
inline constexpr const char *const MODE_NAMES[] = {"idle", "heat", "cool"};

/* ...или с явными значениями. */
inline constexpr udiag::enum_value_t FAULT_VALUES[] = {{0, "none"}, {16, "sensor"}, {32, "overheat"}};

inline constexpr udiag::enum_desc_t ENUMS[] = {
    udiag::make_enum(MODE_NAMES),
    udiag::make_enum(FAULT_VALUES),
};

enum field_id : uint16_t {
    F_MODE,
    F_FAULT,
    F_HEATER,
    F_FAN,
    F_ADC,
    F_FLAGS,
    F_TEMP,
    F_SERIAL,
    F_CODE,
    F_TEXT,
};

inline constexpr udiag::field_desc_t FIELDS[] = {
    /* запись STATE, 12 байт */
    udiag::field_enum("MODE", 0, 8, ENUM_MODE),
    udiag::field_enum("FAULT", 8, 8, ENUM_FAULT),
    udiag::field_bit("HEATER", 16),
    udiag::field_bit("FAN", 17),
    udiag::field_int("ADC", 32, 16).with_unit("mV").with_scale(3300.0 / 4096.0),
    udiag::field_uint("FLAGS", 48, 16).as_hex(),
    udiag::field_float("TEMP", 64).with_unit("C"),

    /* запись INFO, 8 байт */
    udiag::field_string("SERIAL", 0, 8),

    /* запись LOG: код и текст до конца записи */
    udiag::field_uint("CODE", 0, 16),
    udiag::field_text("TEXT", 2),
};

enum record_id : uint8_t {
    REC_STATE,
    REC_INFO,
    REC_LOG,
};

inline constexpr uint16_t STATE_FIELDS[] = {F_MODE, F_FAULT, F_HEATER, F_FAN, F_ADC, F_FLAGS, F_TEMP};
inline constexpr uint16_t INFO_FIELDS[] = {F_SERIAL};
inline constexpr uint16_t LOG_FIELDS[] = {F_CODE, F_TEXT};

inline constexpr udiag::record_desc_t RECORDS[] = {
    udiag::make_record("STATE", 12, STATE_FIELDS),
    udiag::make_record("INFO", 8, INFO_FIELDS),
    udiag::make_record("LOG", 2, LOG_FIELDS),
};

/* Схема собирается при компиляции; ошибка в таблицах остановит сборку. */
UDIAG_SCHEMA(SCHEMA, ENUMS, FIELDS, RECORDS);

/* ---------- отправка ---------- */

constexpr uint16_t SOURCE = 7; // номер источника: отличает устройства на одном адресе
constexpr const char *DEVICE_NAME = "thermo 7"; // так устройство назовётся в мониторе

static uint16_t seq = 0; // общий счётчик сообщений схемы и данных
static uint8_t message[udiag::UDP_MAX_MESSAGE];

static void print(const char *title, const uint8_t *data, const size_t size) {
    std::printf("%s (%u):", title, (unsigned) size);

    for (size_t i = 0; i < size; i++)
    {
        std::printf(" %02X", data[i]);
    }

    std::printf("\n");
}

/* В проекте здесь отправка датаграммы; для UART - см. send_uart(). */
static void send(const uint8_t *data, const size_t size) {
    print("message", data, size);
}

/* Байтовый поток: сообщение заворачивается в кадр, байты уходят по одному. */
static void send_uart(const uint8_t *data, const size_t size) {
    std::printf("frame:");
    udiag::frame_write(data, size, [](const uint8_t byte) { std::printf(" %02X", byte); });
    std::printf("\n");
}

/* Раз в пару секунд: монитор без схемы данные не разберёт, а запросить её не может. */
static void send_schema(const uint64_t now_us) {
    const size_t parts = udiag::schema_parts(SCHEMA, DEVICE_NAME, sizeof(message));

    for (size_t part = 0; part < parts; part++)
    {
        const size_t len =
            udiag::build_schema_message(message, sizeof(message), SCHEMA, {SOURCE, seq++, now_us}, DEVICE_NAME, part);

        send(message, len);
    }
}

struct event_t {
    uint64_t time_us;
    uint16_t code;
    const char *text;
};

/* Текущее состояние и накопленные события - одним сообщением. */
static void send_data(const uint64_t now_us, const event_t *events, const size_t event_count) {
    udiag::data_writer w(SCHEMA, message, sizeof(message), {SOURCE, seq++, now_us});

    if (w.begin(REC_STATE)) // время записи - время из заголовка
    {
        w.set(F_MODE, 1);
        w.set(F_FAULT, 32);
        w.set(F_HEATER, 1);
        w.set_int(F_ADC, -1234);
        w.set(F_FLAGS, 0xA5C3);
        w.set_float(F_TEMP, 36.6f);
        w.end();
    }

    for (size_t i = 0; i < event_count; i++)
    {
        if (!w.begin(REC_LOG, events[i].time_us)) // у каждого события своё время
        {
            break; // не поместилось: остаток уйдёт следующим сообщением
        }

        w.set(F_CODE, events[i].code);
        w.set_string(F_TEXT, events[i].text);
        w.end();
    }

    send(message, w.size());
    send_uart(message, w.size());
}

} // namespace example

int main() {
    const example::event_t events[] = {
        {1002300, 17, "sensor timeout"},
        {1004750, 18, "sensor restored"},
    };

    example::send_schema(1000000);
    example::send_data(1005000, events, sizeof(events) / sizeof(events[0]));

    return 0;
}
