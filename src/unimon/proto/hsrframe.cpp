#include "unimon/proto/hsrframe.h"

#include <algorithm>
#include <cstring>
#include <iterator>

namespace hsr {

namespace {

uint16_t be16(const uint8_t *p)
{
    return static_cast<uint16_t>((p[0] << 8) | p[1]);
}

uint32_t be32(const uint8_t *p)
{
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16)
           | (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

} // namespace

bool parseUdpFrame(const uint8_t *frame, const size_t size, UdpFrame &out)
{
    constexpr size_t kEthHeader = 14;
    constexpr size_t kHsrTag = 6;
    constexpr size_t kUdpHeader = 8;

    if (size < kEthHeader) {
        return false;
    }

    UdpFrame f;
    std::memcpy(f.srcMac, frame + 6, 6);

    uint16_t etherType = be16(frame + 12);
    size_t pos = kEthHeader;

    if (etherType == kEtherTypeHsr) {
        if (size < pos + kHsrTag) {
            return false;
        }

        f.hasHsrTag = true;
        f.hsrSeq = be16(frame + pos + 2);
        etherType = be16(frame + pos + 4);
        pos += kHsrTag;
    }

    if (etherType != kEtherTypeIpv4 || size < pos + 20) {
        return false;
    }

    const uint8_t *ip = frame + pos;
    const size_t ipHeader = static_cast<size_t>(ip[0] & 0x0F) * 4;

    if ((ip[0] >> 4) != 4 || ipHeader < 20 || ip[9] != 17 || size < pos + ipHeader + kUdpHeader) {
        return false;
    }

    /* Фрагменты не собираем: отладочные датаграммы заведомо меньше MTU. */
    if ((be16(ip + 6) & 0x3FFF) != 0) {
        return false;
    }

    f.srcIp = be32(ip + 12);
    f.dstIp = be32(ip + 16);

    const uint8_t *udp = ip + ipHeader;
    const size_t udpLength = be16(udp + 4);

    if (udpLength < kUdpHeader) {
        return false;
    }

    const size_t captured = size - (pos + ipHeader + kUdpHeader);

    f.srcPort = be16(udp);
    f.dstPort = be16(udp + 2);
    f.payload = udp + kUdpHeader;
    f.payloadSize = std::min(udpLength - kUdpHeader, captured);

    out = f;

    return true;
}

Deduplicator::Deduplicator(const int64_t windowUs, const size_t maxEntries)
    : m_windowUs(windowUs), m_maxEntries(maxEntries)
{
}

bool Deduplicator::isDuplicate(const uint8_t mac[6], const uint16_t seq, const int64_t nowUs)
{
    uint64_t key = 0;

    for (int i = 0; i < 6; i++) {
        key = (key << 8) | mac[i];
    }

    key = (key << 16) | seq;

    const auto it = m_seen.find(key);

    if (it != m_seen.end() && nowUs - it->second <= m_windowUs) {
        return true;
    }

    if (m_seen.size() >= m_maxEntries) {
        for (auto e = m_seen.begin(); e != m_seen.end();) {
            e = (nowUs - e->second > m_windowUs) ? m_seen.erase(e) : std::next(e);
        }

        if (m_seen.size() >= m_maxEntries) {
            m_seen.clear();
        }
    }

    m_seen[key] = nowUs;

    return false;
}

} // namespace hsr
