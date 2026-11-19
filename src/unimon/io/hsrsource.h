#pragma once

/*
 * Пассивный приём из кольца HSR: захват кадров с сетевых карт, снятие HSR-тега
 * и заголовков IPv4/UDP, отсев копий, пришедших с другой стороны кольца.
 *
 * Наружу уходят те же датаграммы, что и от сокета UDP, поэтому декодеры о HSR
 * ничего не знают. Сам источник в сеть ничего не передаёт. Живёт в потоке
 * ввода-вывода.
 */

#include "unimon/core/datagram.h"
#include "unimon/proto/hsrframe.h"

#include <QHash>
#include <QObject>
#include <QStringList>

namespace um {

namespace pcap {
struct Handle;
}

struct NetAdapter {
    QString id;          // имя для библиотеки захвата
    QString description; // имя для человека
};

inline bool operator==(const NetAdapter &a, const NetAdapter &b)
{
    return a.id == b.id && a.description == b.description;
}

inline bool operator!=(const NetAdapter &a, const NetAdapter &b)
{
    return !(a == b);
}

class HsrSource : public QObject
{
    Q_OBJECT

public:
    explicit HsrSource(QObject *parent = nullptr);
    ~HsrSource() override;

    /* Сетевые карты, пригодные для захвата. Можно звать из любого потока. */
    static QVector<NetAdapter> listAdapters(QString *error = nullptr);

    bool isOpen(const QString &id) const { return m_captures.contains(id); }

public slots:
    /* Порт назначения UDP, который пропускается дальше; 0 - любой. */
    void setPort(quint16 port);

    void openAdapter(const QString &id, const QString &description);
    void closeAdapter(const QString &id);
    void closeAll();

signals:
    void datagrams(const QVector<um::Datagram> &batch);

    /* error пуст, если всё в порядке. */
    void adapterStateChanged(const QString &id, bool open, const QString &error);

private:
    struct Capture {
        pcap::Handle *handle = nullptr;
        QObject *notifier = nullptr;
        QString label;
    };

    void readCapture(const QString &id);
    void destroyCapture(Capture &capture);

    QHash<QString, Capture> m_captures;
    hsr::Deduplicator m_dedup;
    quint16 m_port = 0;
};

} // namespace um

Q_DECLARE_METATYPE(um::NetAdapter)
