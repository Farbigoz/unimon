#pragma once

/*
 * Конвейер приёма: датаграмма -> разбор udiag -> реестр.
 *
 * Формат определяется по сигнатуре в начале датаграммы. Поток устройства
 * различается по адресу отправителя и номеру источника: у каждого своя схема и
 * своя привязка полей к сигналам реестра.
 *
 * Устройство появляется в реестре, когда собрана его схема: имя устройства
 * приходит вместе с ней. Сообщения, пришедшие раньше схемы, придерживаются (в
 * пределах kMaxHeldStream и kMaxHeldTotal) и разбираются, когда схема собрана:
 * устройство появляется сразу со всей историей. Схему устройство рассылает
 * редко, и без этого начало захвата терялось бы.
 */

#include "unimon/core/datagram.h"
#include "unimon/core/registry.h"
#include "unimon/proto/udiagrx.h"

#include <QObject>

#include <array>
#include <deque>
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
        quint64 held = 0;     // сообщения, которые сейчас ждут свою схему
        quint64 noSchema = 0; // сообщения, оставшиеся без схемы: не разобраны и уже не будут
        quint64 badSchema = 0; // схемы, отвергнутые после сборки
    };

    /*
     * Состояние конвейера, с которого разбор можно продолжить в другом конвейере
     * (контрольная точка индекса части, см. unimon/io/partindex.h) - вместе с
     * состоянием реестра (Registry::State), на номера объектов которого оно
     * ссылается. По каждому потоку устройства: схема и привязка записей к
     * сигналам, начатая сборка схемы, придержанные сообщения, последний номер
     * сообщения (потери) и последние сообщения (повторы). Начало захвата
     * (setOrigin) и счёт до проверки объёма истории в состояние не входят.
     */
    struct State {
        struct Held {
            QByteArray payload;
            TimeUs pc = 0;
            bool clocked = false;
            DeviceClock::Stamp stamp;
        };

        struct Field {
            int field = 0;  // номер в схеме
            int signal = 0; // номер в реестре
        };

        struct Record {
            quint8 id = 0;
            int group = -1;
            QVector<Field> fields;
        };

        struct Stream {
            quint64 key = 0; // адрес отправителя << 16 | номер источника
            int device = -1;
            bool hasSchema = false;
            udiagrx::Schema schema; // с телом (Schema::body)
            QString name;
            udiagrx::SchemaAssembler::State assembler;
            QVector<Record> records; // по возрастанию номера записи
            quint64 undecoded = 0;
            QVector<Held> held;
            bool haveLast = false;
            quint16 lastSeq = 0;
            QVector<quint64> recent; // последние сообщения, от старых к новым
        };

        Totals totals;
        QVector<Stream> streams; // по возрастанию ключа
        QVector<QPair<QString, quint64>> nameOwners; // по имени

        /* Сдвигает время приёма придержанных сообщений на delta (другое начало оси). */
        void shift(TimeUs delta);
    };

    explicit Ingest(Registry *registry, QObject *parent = nullptr);

    State saveState() const;

    /* Конвейер становится таким, каким был при saveState; реестр должен быть восстановлен из того же момента. */
    void restoreState(const State &state);

    const Totals &totals() const { return m_totals; }

    /*
     * Наименьшее время приёма (на оси, от начала захвата) среди придержанных
     * сообщений; нет придержанных - наибольшее TimeUs. Читатель участка архива
     * по нему видит, что отсчёты внутри участка ещё могут появиться позже, когда
     * соберётся схема.
     */
    TimeUs oldestHeldPc() const;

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

signals:
    /*
     * Устройству назначена схема: signalIds - все сигналы, в которые теперь
     * раскладываются его записи. Сигналы устройства, которых в списке нет, по
     * новой схеме больше не приходят (поле убрали из прошивки). Испускается и
     * при первой схеме, и при каждой смене схемы.
     */
    void schemaBound(int device, const QVector<int> &signalIds);

private:
    struct FieldBinding {
        int field = 0;  // номер в схеме
        int signal = 0; // номер в реестре
    };

    struct RecordBinding {
        int group = -1;
        QVector<FieldBinding> fields;
    };

    /* Сообщение, ждущее схему. */
    struct Held {
        QByteArray payload;
        TimeUs pc = 0;
        bool clocked = false;     // время и номер уже учтены устройством: осталось разобрать записи
        DeviceClock::Stamp stamp; // для clocked
    };

    struct Stream {
        int device = -1;
        bool hasSchema = false;
        udiagrx::Schema schema;
        QString name; // имя устройства из сообщений схемы
        udiagrx::SchemaAssembler assembler;
        QHash<quint8, RecordBinding> records;
        quint64 undecoded = 0; // данные, не дождавшиеся схемы: перейдут в счётчик устройства
        std::deque<Held> held;
        qint64 heldBytes = 0;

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
    void handleKnownSchema(const Datagram &d);

    /* Учитывает сообщение устройством потока: часы, перезапуск, потери. */
    DeviceClock::Stamp account(Stream &stream, const udiagrx::Header &h, TimeUs pc);

    void hold(Stream &stream, const QByteArray &payload, TimeUs pc, bool clocked, const DeviceClock::Stamp &stamp);
    void dropOldestHeld(Stream &stream);
    void forgetHeld(Stream &stream);

    /* Разбирает придержанное по только что собранной схеме. sameDevice - устройство потока осталось прежним. */
    void flushHeld(Stream &stream, bool sameDevice);
    void decodeData(Stream &stream, const udiagrx::Header &h, TimeUs pc, const DeviceClock::Stamp &stamp,
                    const uint8_t *body, size_t size);

    /* Заводит устройство потока и сигналы по его схеме. */
    void bind(Stream &stream, quint64 key, const Datagram &d, const udiagrx::Header &h);
    QString uniqueDeviceName(const Stream &stream, quint64 key, const Datagram &d, const udiagrx::Header &h) const;

    static constexpr size_t kMaxStreams = 1024;

    /*
     * Сколько байт сообщений ждёт схему: на поток и всего. При переполнении
     * поток теряет самые старые свои сообщения. Поток УТР - до 20 КБ/с, так что
     * 4 МБ - это больше трёх минут.
     */
    static constexpr qint64 kMaxHeldStream = 4 * 1024 * 1024;
    static constexpr qint64 kMaxHeldTotal = 64 * 1024 * 1024;
    static constexpr qint64 kHeldOverhead = 64; // служебные расходы на одно сообщение

    Registry *m_registry;
    Totals m_totals;
    int m_sinceTrim = 0; // датаграмм с последней проверки объёма истории
    TimeUs m_origin = 0;
    std::map<quint64, Stream> m_streams;
    qint64 m_heldBytes = 0;
    QHash<QString, quint64> m_nameOwner; // имя устройства в реестре -> ключ потока
};

} // namespace um
