#pragma once

/*
 * Конвейер приёма: датаграмма -> разбор udiag -> реестр.
 *
 * Формат определяется по сигнатуре в начале датаграммы. Поток устройства
 * различается по адресу отправителя и номеру источника: у каждого своя схема и
 * своя привязка полей к сигналам реестра.
 *
 * Устройство появляется в реестре, когда собрана его схема: имя устройства
 * приходит вместе с ней. До этого сообщения потока только считаются.
 */

#include "core/datagram.h"
#include "core/registry.h"
#include "proto/udiagrx.h"

#include <QObject>

#include <array>
#include <map>

namespace um {

class Ingest : public QObject
{
    Q_OBJECT

public:
    struct Totals {
        quint64 datagrams = 0;
        quint64 binary = 0;
        quint64 unknown = 0;  // формат не опознан
        quint64 bad = 0;      // сигнатура есть, но сообщение разобрать не удалось
        quint64 noSchema = 0; // сообщения потоков, схема которых ещё не пришла
        quint64 badSchema = 0; // схемы, отвергнутые после сборки
    };

    explicit Ingest(Registry *registry, QObject *parent = nullptr);

    const Totals &totals() const { return m_totals; }

    /*
     * Начало захвата по монотонным часам ПК. Оно вычитается из меток датаграмм:
     * дальше время везде идёт от начала захвата. Датаграммы с меткой раньше
     * начала - хвост предыдущего захвата, они отбрасываются.
     */
    void setOrigin(TimeUs originMono) { m_origin = originMono; }

    /*
     * Вызывается после Registry::reset(): старые номера объектов забываются,
     * счётчики обнуляются. При keepSchemas схемы потоков остаются и применяются
     * заново с первым же сообщением потока - новому захвату с тех же устройств не
     * приходится ждать следующей рассылки схемы.
     */
    void reset(bool keepSchemas);

public slots:
    void onDatagrams(const QVector<um::Datagram> &batch);

private:
    struct FieldBinding {
        int field = 0;  // номер в схеме
        int signal = 0; // номер в реестре
    };

    struct RecordBinding {
        int group = -1;
        QVector<FieldBinding> fields;
    };

    struct Stream {
        int device = -1;
        bool hasSchema = false;
        udiagrx::Schema schema;
        QString name; // имя устройства из сообщений схемы
        udiagrx::SchemaAssembler assembler;
        QHash<quint8, RecordBinding> records;
        quint64 undecoded = 0; // данные, пришедшие до схемы: перейдут в счётчик устройства

        bool haveLast = false;
        quint16 lastSeq = 0;

        /* Последние принятые сообщения (номер и время): по ним узнаются повторы. */
        std::array<quint64, 64> recent = {};
        int recentCount = 0;
        int recentNext = 0;

        bool seenRecently(quint64 key) const;
        void remember(quint64 key);
        void forgetRecent();
    };

    void handleMessage(const Datagram &d, TimeUs pc, const uint8_t *data, size_t size);
    void decodeData(Stream &stream, const udiagrx::Header &h, TimeUs pc, const DeviceClock::Stamp &stamp,
                    const uint8_t *body, size_t size);

    /* Заводит устройство потока и сигналы по его схеме. */
    void bind(Stream &stream, quint64 key, const Datagram &d, const udiagrx::Header &h);
    QString uniqueDeviceName(const Stream &stream, quint64 key, const Datagram &d, const udiagrx::Header &h) const;

    static constexpr size_t kMaxStreams = 1024;

    Registry *m_registry;
    Totals m_totals;
    TimeUs m_origin = 0;
    std::map<quint64, Stream> m_streams;
    QHash<QString, quint64> m_nameOwner; // имя устройства в реестре -> ключ потока
};

} // namespace um
