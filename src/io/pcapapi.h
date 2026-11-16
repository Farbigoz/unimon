#pragma once

/*
 * Доступ к Npcap (Windows) или libpcap (Linux) без их заголовков: библиотека
 * подгружается при первом обращении, нужные функции ищутся по именам. Так
 * программа собирается без SDK и запускается на машине без Npcap - захват HSR
 * там просто недоступен.
 *
 * Структуры ниже повторяют раскладку из pcap.h; она входит в двоичный
 * интерфейс библиотеки и не меняется.
 */

#include <QString>

#ifdef Q_OS_WIN
#include <winsock2.h>
#else
#include <sys/time.h>
#endif

namespace um {
namespace pcap {

struct Handle; // pcap_t

struct Interface { // pcap_if_t
    Interface *next;
    char *name;
    char *description;
    void *addresses;
    unsigned flags;
};

struct PacketHeader { // pcap_pkthdr
    struct timeval ts;
    unsigned caplen;
    unsigned len;
};

struct BpfProgram { // bpf_program
    unsigned length;
    void *instructions;
};

constexpr int kErrorBufferSize = 256;
constexpr unsigned kInterfaceLoopback = 0x1;

struct Api {
    int (*findalldevs)(Interface **, char *) = nullptr;
    void (*freealldevs)(Interface *) = nullptr;
    Handle *(*create)(const char *, char *) = nullptr;
    int (*set_snaplen)(Handle *, int) = nullptr;
    int (*set_promisc)(Handle *, int) = nullptr;
    int (*set_timeout)(Handle *, int) = nullptr;
    int (*set_immediate_mode)(Handle *, int) = nullptr;
    int (*activate)(Handle *) = nullptr;
    int (*setnonblock)(Handle *, int, char *) = nullptr;
    int (*compile)(Handle *, BpfProgram *, const char *, int, unsigned) = nullptr;
    int (*setfilter)(Handle *, BpfProgram *) = nullptr;
    void (*freecode)(BpfProgram *) = nullptr;
    int (*next_ex)(Handle *, PacketHeader **, const unsigned char **) = nullptr;
    char *(*geterr)(Handle *) = nullptr;
    void (*close)(Handle *) = nullptr;
#ifdef Q_OS_WIN
    void *(*getevent)(Handle *) = nullptr;
#else
    int (*get_selectable_fd)(Handle *) = nullptr;
#endif
};

/*
 * Загруженная библиотека или nullptr; тогда в error причина. Повторные вызовы
 * дёшевы. Можно звать из любого потока.
 */
const Api *api(QString *error = nullptr);

} // namespace pcap
} // namespace um
