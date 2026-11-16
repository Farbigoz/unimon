#pragma once

/*
 * Разбор кадра Ethernet до нагрузки UDP и отсев дубликатов HSR.
 *
 * Кадр: Ethernet (14) -> необязательный HSR-тег (6, EtherType 0x892F) -> IPv4 -> UDP.
 * HSR-тег: u16 путь и размер, u16 порядковый номер (big-endian), u16 вложенный EtherType.
 * Один и тот же кадр приходит по кольцу с двух сторон; копии различаются по паре
 * "MAC источника + номер из тега".
 */

#include <cstddef>
#include <cstdint>
#include <unordered_map>

namespace hsr {

constexpr uint16_t kEtherTypeHsr = 0x892F;
constexpr uint16_t kEtherTypeIpv4 = 0x0800;

struct UdpFrame {
    uint8_t srcMac[6] = {};
    bool hasHsrTag = false;
    uint16_t hsrSeq = 0;
    uint32_t srcIp = 0; // a.b.c.d -> a << 24 | b << 16 | c << 8 | d
    uint32_t dstIp = 0;
    uint16_t srcPort = 0;
    uint16_t dstPort = 0;
    const uint8_t *payload = nullptr;
    size_t payloadSize = 0;
};

/* false для всего, что не является целой (нефрагментированной) датаграммой UDP поверх IPv4. */
bool parseUdpFrame(const uint8_t *frame, size_t size, UdpFrame &out);

class Deduplicator
{
public:
    explicit Deduplicator(int64_t windowUs = 500000, size_t maxEntries = 8192);

    /* true, если кадр с таким MAC и номером уже проходил в пределах окна. */
    bool isDuplicate(const uint8_t mac[6], uint16_t seq, int64_t nowUs);

private:
    int64_t m_windowUs;
    size_t m_maxEntries;
    std::unordered_map<uint64_t, int64_t> m_seen;
};

} // namespace hsr
