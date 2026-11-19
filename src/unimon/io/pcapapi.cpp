#include "unimon/io/pcapapi.h"

#include <QLibrary>
#include <QMutex>
#include <QMutexLocker>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace um {
namespace pcap {

namespace {

struct Loader {
    QLibrary library;
    Api api;
    QString error;
    bool tried = false;
    bool ok = false;

    template <class Fn>
    bool resolve(Fn &target, const char *name)
    {
        target = reinterpret_cast<Fn>(library.resolve(name));

        if (!target) {
            error = QStringLiteral("в библиотеке захвата нет функции %1").arg(QLatin1String(name));
            return false;
        }

        return true;
    }

    void load()
    {
        tried = true;

#ifdef Q_OS_WIN
        /* Npcap вне режима совместимости с WinPcap кладёт библиотеки в System32\Npcap. */
        wchar_t systemDir[MAX_PATH];
        const UINT length = GetSystemDirectoryW(systemDir, MAX_PATH);

        if (length > 0 && length < MAX_PATH) {
            const QString npcapDir = QString::fromWCharArray(systemDir, static_cast<int>(length)) + QStringLiteral("\\Npcap");

            SetDllDirectoryW(reinterpret_cast<const wchar_t *>(npcapDir.utf16()));
        }

        library.setFileName(QStringLiteral("wpcap"));
        const bool loaded = library.load();

        SetDllDirectoryW(nullptr);
#else
        library.setFileNameAndVersion(QStringLiteral("pcap"), 1);
        bool loaded = library.load();

        if (!loaded) {
            library.setFileNameAndVersion(QStringLiteral("pcap"), QStringLiteral("0.8"));
            loaded = library.load();
        }
#endif

        if (!loaded) {
            error = QStringLiteral("библиотека захвата не найдена: %1").arg(library.errorString());
            return;
        }

        ok = resolve(api.findalldevs, "pcap_findalldevs")
             && resolve(api.freealldevs, "pcap_freealldevs")
             && resolve(api.create, "pcap_create")
             && resolve(api.set_snaplen, "pcap_set_snaplen")
             && resolve(api.set_promisc, "pcap_set_promisc")
             && resolve(api.set_timeout, "pcap_set_timeout")
             && resolve(api.set_immediate_mode, "pcap_set_immediate_mode")
             && resolve(api.activate, "pcap_activate")
             && resolve(api.setnonblock, "pcap_setnonblock")
             && resolve(api.compile, "pcap_compile")
             && resolve(api.setfilter, "pcap_setfilter")
             && resolve(api.freecode, "pcap_freecode")
             && resolve(api.next_ex, "pcap_next_ex")
             && resolve(api.geterr, "pcap_geterr")
             && resolve(api.close, "pcap_close")
#ifdef Q_OS_WIN
             && resolve(api.getevent, "pcap_getevent");
#else
             && resolve(api.get_selectable_fd, "pcap_get_selectable_fd");
#endif
    }
};

} // namespace

const Api *api(QString *error)
{
    static QMutex mutex;
    static Loader loader;

    QMutexLocker lock(&mutex);

    if (!loader.tried) {
        loader.load();
    }

    if (!loader.ok) {
        if (error) {
            *error = loader.error;
        }

        return nullptr;
    }

    return &loader.api;
}

} // namespace pcap
} // namespace um
