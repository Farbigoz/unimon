#ifndef UDIAG_FRAME_HPP
#define UDIAG_FRAME_HPP

/*
 * udiag: кадры для байтового потока (UART и подобные).
 *
 *   COBS(сообщение, CRC-16 от сообщения младшим байтом вперёд), 0x00
 *
 * В UDP это не нужно: там сообщение уходит датаграммой как есть.
 */

#include <cstddef>
#include <cstdint>

namespace udiag {

/* CRC-16/CCITT-FALSE: полином 0x1021, начальное значение 0xFFFF. */
constexpr uint16_t crc16(const uint8_t *data, const size_t size, uint16_t crc = 0xFFFF) {
    for (size_t i = 0; i < size; i++)
    {
        crc = (uint16_t) (crc ^ (uint16_t) (data[i] << 8));

        for (int bit = 0; bit < 8; bit++)
        {
            crc = (uint16_t) ((crc & 0x8000u) ? ((crc << 1) ^ 0x1021u) : (crc << 1));
        }
    }

    return crc;
}

/* Наибольшая длина кадра для сообщения в size байт, вместе с завершающим нулём. */
constexpr size_t frame_max_size(const size_t size) {
    return size + 2 + (size + 2) / 254 + 2;
}

/*
 * Выдаёт кадр по байту в put(uint8_t). Второй буфер не нужен: сообщение
 * читается на месте.
 */
template <class Put>
void frame_write(const uint8_t *message, const size_t size, Put &&put) {
    const uint16_t crc = crc16(message, size);
    const size_t total = size + 2;

    const auto at = [&](const size_t i) -> uint8_t {
        if (i < size)
        {
            return message[i];
        }

        return (i == size) ? (uint8_t) crc : (uint8_t) (crc >> 8);
    };

    size_t pos = 0;

    for (;;)
    {
        size_t run = 0;

        while (run < 254 && pos + run < total && at(pos + run) != 0)
        {
            run++;
        }

        put((uint8_t) (run + 1));

        for (size_t i = 0; i < run; i++)
        {
            put(at(pos + i));
        }

        pos += run;

        if (pos == total)
        {
            break;
        }

        if (run == 254)
        {
            continue; // полный блок: нулевого байта за ним не подразумевается
        }

        pos++; // нулевой байт, закодированный длиной блока

        if (pos == total)
        {
            put(1); // данные кончились нулём: его несёт пустой блок
            break;
        }
    }

    put(0);
}

/* То же в буфер. Возвращает длину кадра; 0 - не поместился (нужно frame_max_size()). */
inline size_t frame_encode(const uint8_t *message, const size_t size, uint8_t *out, const size_t capacity) {
    size_t len = 0;
    bool overflow = false;

    frame_write(message, size, [&](const uint8_t byte) {
        if (len < capacity)
        {
            out[len++] = byte;
        }
        else
        {
            overflow = true;
        }
    });

    return overflow ? 0 : len;
}

} // namespace udiag

#endif
