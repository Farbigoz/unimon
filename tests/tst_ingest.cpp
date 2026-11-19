#include "testschema.h"

#include "unimon/core/ingest.h"

#include "unimon/core/value.h"

#include <QSignalSpy>
#include <QtTest>

#include <cstring>

using namespace um;

namespace {

constexpr TimeUs kMs = 1000;
constexpr TimeUs kSec = 1000000;

using testschema::Bytes;

/* Схема другой прошивки: те же состояния, но вместо ADC поле VOLT. */
namespace alt {

inline constexpr udiag::field_desc_t FIELDS[] = {
    udiag::field_enum("STATE", 0, 8, testschema::E_STATE),
    udiag::field_bit("UP", 9),
    udiag::field_int("VOLT", 16, 16),
};
inline constexpr uint16_t CH_FIELDS[] = {0, 1, 2};
inline constexpr udiag::record_desc_t RECORDS[] = {udiag::make_record("CH", 4, CH_FIELDS)};
inline constexpr udiag::enum_desc_t ENUMS[] = {udiag::make_enum(testschema::STATE_NAMES)};

UDIAG_SCHEMA(SCHEMA, ENUMS, FIELDS, RECORDS);

} // namespace alt

/* Схемы, в которых поле COUNTER записи LOGIC сменило вид: u32 -> float и u32 -> строка. */
namespace kinds {

inline constexpr udiag::enum_desc_t ENUMS[] = {udiag::make_enum(testschema::FSM_NAMES)};

inline constexpr udiag::field_desc_t FLOAT_FIELDS[] = {
    udiag::field_enum("FSM", 0, 8, 0),
    udiag::field_float("COUNTER", 8),
};
inline constexpr udiag::field_desc_t TEXT_FIELDS[] = {
    udiag::field_enum("FSM", 0, 8, 0),
    udiag::field_text("COUNTER", 1),
};
inline constexpr uint16_t LOGIC_FIELDS[] = {0, 1};
inline constexpr udiag::record_desc_t FLOAT_RECORDS[] = {udiag::make_record("LOGIC", 5, LOGIC_FIELDS)};
inline constexpr udiag::record_desc_t TEXT_RECORDS[] = {udiag::make_record("LOGIC", 1, LOGIC_FIELDS)};

UDIAG_SCHEMA(FLOAT_SCHEMA, ENUMS, FLOAT_FIELDS, FLOAT_RECORDS);
UDIAG_SCHEMA(TEXT_SCHEMA, ENUMS, TEXT_FIELDS, TEXT_RECORDS);

} // namespace kinds

/* Однобитные и узкие поля: вид сигнала зависит от знаковости. */
namespace narrow {

inline constexpr udiag::field_desc_t FIELDS[] = {
    udiag::field_int("S1", 0, 1),
    udiag::field_bit("B1", 1),
    udiag::field_uint("U2", 2, 2),
    udiag::field_int("I2", 4, 2),
};
inline constexpr uint16_t R_FIELDS[] = {0, 1, 2, 3};
inline constexpr udiag::record_desc_t RECORDS[] = {udiag::make_record("R", 1, R_FIELDS)};

UDIAG_SCHEMA_NO_ENUMS(SCHEMA, FIELDS, RECORDS);

} // namespace narrow

/* Числа разной разрядности с масштабом: от них зависит число значащих цифр. */
namespace wide {

inline constexpr udiag::field_desc_t FIELDS[] = {
    udiag::field_float("D", 0, 64),
    udiag::field_uint("V", 64, 32).with_unit("V").with_scale(0.001),
    udiag::field_int("W", 96, 16).with_unit("mV").with_scale(3300.0 / 4096.0),
};
inline constexpr uint16_t R_FIELDS[] = {0, 1, 2};
inline constexpr udiag::record_desc_t RECORDS[] = {udiag::make_record("R", 14, R_FIELDS)};

UDIAG_SCHEMA_NO_ENUMS(SCHEMA, FIELDS, RECORDS);

} // namespace wide

/* Сообщения схемы под любым именем устройства (testschema::schemaMessages имя задаёт сама). */
std::vector<Bytes> schemaMessagesOf(const udiag::schema_t &schema, const char *name, const uint16_t source, uint16_t &seq,
                                    const uint64_t timeUs, const size_t maxMessage = 40)
{
    const size_t parts = udiag::schema_parts(schema, name, maxMessage);
    std::vector<Bytes> out;

    for (size_t part = 0; part < parts; part++) {
        Bytes message(maxMessage);

        message.resize(udiag::build_schema_message(message.data(), maxMessage, schema, {source, seq++, timeUs}, name, part));
        out.push_back(std::move(message));
    }

    return out;
}

/* Устройство из тестовой схемы: шлёт сообщения в конвейер и ведёт свои счётчики. */
struct Sender {
    static constexpr size_t kMaxMessage = 40; // схема уходит несколькими частями

    Ingest &ingest;
    uint16_t source = 2;
    uint16_t seq = 0;
    uint64_t timeUs = 5000 * 1000;
    TimeUs pc = 100 * kSec;
    quint32 srcIp = 0xC0A80002;

    explicit Sender(Ingest &target) : ingest(target) {}

    void advance(const uint32_t ms)
    {
        timeUs += uint64_t(ms) * 1000;
        pc += TimeUs(ms) * kMs;
    }

    void deliver(const Bytes &bytes)
    {
        Datagram d = testschema::datagram(bytes, pc);

        d.srcIp = srcIp;
        ingest.onDatagrams({d});
    }

    size_t schemaParts() const
    {
        return udiag::schema_parts(testschema::SCHEMA, testschema::deviceName(source).toUtf8().constData(), kMaxMessage);
    }

    void sendSchema()
    {
        for (const Bytes &m : testschema::schemaMessages(source, seq, timeUs, kMaxMessage)) {
            deliver(m);
        }
    }

    Bytes channelMessage(const uint64_t state, const uint64_t up, const int adc)
    {
        return testschema::channelMessage(source, seq++, timeUs, state, up, adc);
    }

    void sendChannel(const uint64_t state, const uint64_t up, const int adc) { deliver(channelMessage(state, up, adc)); }

    void sendEnv(const float temp, const uint64_t volt, const uint64_t flags, const char *serial)
    {
        testschema::DataMessage m(source, seq++, timeUs);

        m.w.begin(testschema::R_ENV);
        m.w.set_float(testschema::F_TEMP, temp);
        m.w.set(testschema::F_VOLT, volt);
        m.w.set(testschema::F_FLAGS, flags);
        m.w.set_string(testschema::F_SERIAL, serial);
        m.w.end();
        deliver(m.bytes());
    }

    void sendLog(const int level, const char *text)
    {
        testschema::DataMessage m(source, seq++, timeUs);

        m.w.begin(testschema::R_LOG);
        m.w.set_int(testschema::F_LEVEL, level);
        m.w.set_string(testschema::F_TEXT, text);
        m.w.end();
        deliver(m.bytes());
    }

    /* Данные по схеме alt: сообщение, которого схема устройства не знает. */
    void sendAltData(const uint64_t state, const int volt)
    {
        uint8_t buffer[udiag::UDP_MAX_MESSAGE] = {};
        udiag::data_writer w(alt::SCHEMA, buffer, sizeof(buffer), {source, seq++, timeUs});

        w.begin(0);
        w.set(0, state);
        w.set_int(2, volt);
        w.end();
        deliver(Bytes(buffer, buffer + w.size()));
    }
};

const SignalInfo *signalAt(const Registry &registry, const QString &path)
{
    const int id = registry.findSignal(path);

    return id >= 0 ? &registry.signal(id) : nullptr;
}

/* Сообщения схемы любой схемы под именем name от устройства dev. */
void announce(Sender &dev, const udiag::schema_t &schema, const char *name)
{
    for (const Bytes &m : schemaMessagesOf(schema, name, dev.source, dev.seq, dev.timeUs)) {
        dev.deliver(m);
    }
}

/* Сообщение данных по произвольной схеме: fill(udiag::data_writer &) заполняет записи. */
template <class Fill>
void sendWith(Sender &dev, const udiag::schema_t &schema, Fill &&fill)
{
    uint8_t buffer[udiag::UDP_MAX_MESSAGE] = {};
    udiag::data_writer w(schema, buffer, sizeof(buffer), {dev.source, dev.seq++, dev.timeUs});

    fill(w);
    dev.deliver(Bytes(buffer, buffer + w.size()));
}

/* Сообщение схемы из одной части с готовым телом и честным хешем. */
Bytes handmadeSchema(const Bytes &body, const char *name, const uint16_t source, const uint16_t seq, const uint64_t timeUs)
{
    Bytes message(udiag::HEADER_SIZE);

    udiag::put_header(message.data(), udiag::MSG_SCHEMA, udiagrx::crc32(body.data(), body.size()),
                      {source, seq, timeUs});
    message.push_back(0);
    message.push_back(1);
    message.push_back(static_cast<uint8_t>(std::strlen(name)));
    message.insert(message.end(), name, name + std::strlen(name));
    message.insert(message.end(), body.begin(), body.end());

    return message;
}

/* Тело: одно поле F (u8) и две записи с именами name1 и name2. */
Bytes twoRecordBody(const char *name1, const char *name2)
{
    Bytes body = {0, 1, 0, 1, 'F', 0, 0, 0, 8, 0, 0, 2};
    const char *names[] = {name1, name2};

    for (uint8_t id = 0; id < 2; id++) {
        body.push_back(id);
        body.push_back(static_cast<uint8_t>(std::strlen(names[id])));
        body.insert(body.end(), names[id], names[id] + std::strlen(names[id]));

        const Bytes tail = {1, 0, 1, 0, 0, 0}; // постоянная часть 1, одно поле с номером 0

        body.insert(body.end(), tail.begin(), tail.end());
    }

    return body;
}

/* Сколько значащих цифр в записи числа ("-0.0123 mV" -> 3). */
int significantDigits(const QString &text)
{
    const QString number = text.section(QLatin1Char(' '), 0, 0);
    QString digits;

    for (const QChar c : number) {
        if (c.isDigit()) {
            digits += c;
        }
    }

    int start = 0;

    while (start < digits.size() && digits[start] == QLatin1Char('0')) {
        start++;
    }

    return digits.size() - start;
}

/* Одна часть сообщения схемы с очередным номером пакета: части можно перемежать с данными. */
Bytes schemaPart(Sender &dev, const size_t part)
{
    const QByteArray name = testschema::deviceName(dev.source).toUtf8();
    Bytes message(Sender::kMaxMessage);

    message.resize(udiag::build_schema_message(message.data(), message.size(), testschema::SCHEMA,
                                               {dev.source, dev.seq++, dev.timeUs}, name.constData(), part));

    return message;
}

} // namespace
class TestIngest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase() { registerDatagramTypes(); }

    void dataWithoutSchemaIsHeld()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        dev.sendChannel(1, 1, 5);

        /* Имя устройства приходит со схемой: до неё устройства в реестре нет, сообщения ждут. */
        QCOMPARE(registry.deviceCount(), 0);
        QCOMPARE(registry.signalCount(), 0);
        QCOMPARE(ingest.totals().held, quint64(1));
        QCOMPARE(ingest.totals().noSchema, quint64(0));

        /* Схема приходит частями; пока она не собрана, части тоже ждут. */
        const size_t parts = dev.schemaParts();

        QVERIFY(parts > 1);
        dev.advance(10);
        dev.sendSchema();

        /* Схема собрана: всё придержанное разобрано, ничего не потеряно. */
        QCOMPARE(ingest.totals().held, quint64(0));
        QCOMPARE(ingest.totals().noSchema, quint64(0));
        QCOMPARE(registry.deviceCount(), 1);
        QCOMPARE(registry.device(0).name, QStringLiteral("2A"));
        QCOMPARE(registry.signalCount(), testschema::kSignalCount);
        QVERIFY(registry.device(0).stats.hasSchema);
        QCOMPARE(registry.device(0).stats.undecoded, quint64(0));
        QCOMPARE(registry.device(0).stats.packets, quint64(1 + parts));
        QCOMPARE(signalAt(registry, QStringLiteral("2A/CH/STATE"))->series.size(), 1);

        /* С появлением устройства сообщения больше не придерживаются. */
        dev.advance(10);
        dev.sendChannel(2, 1, 5);
        QCOMPARE(ingest.totals().held, quint64(0));
        QCOMPARE(ingest.totals().noSchema, quint64(0));
        QCOMPARE(registry.device(0).stats.undecoded, quint64(0));
        QCOMPARE(signalAt(registry, QStringLiteral("2A/CH/STATE"))->series.size(), 2);

        /* Данные по схеме, которой устройство не объявляло, ждут её и не разбираются. */
        dev.advance(10);
        dev.sendAltData(1, 5);
        QCOMPARE(ingest.totals().held, quint64(1));
        QCOMPARE(ingest.totals().noSchema, quint64(0));
        QCOMPARE(registry.device(0).stats.undecoded, quint64(0));
        QCOMPARE(signalAt(registry, QStringLiteral("2A/CH/STATE"))->series.size(), 2);
    }
    void schemaCreatesSignals()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);
        QSignalSpy added(&registry, &Registry::signalAdded);

        dev.sendSchema();

        QVERIFY(registry.device(0).stats.hasSchema);
        QCOMPARE(registry.device(0).stats.schemaHash, testschema::SCHEMA.hash);
        QCOMPARE(registry.groupCount(), testschema::kGroupCount);
        QCOMPARE(registry.signalCount(), testschema::kSignalCount);
        QCOMPARE(added.count(), testschema::kSignalCount);

        const int state = registry.findSignal(QStringLiteral("2A/CH/STATE"));
        const int up = registry.findSignal(QStringLiteral("2A/CH/UP"));
        const int adc = registry.findSignal(QStringLiteral("2A/CH/ADC"));
        const int counter = registry.findSignal(QStringLiteral("2A/LOGIC/COUNTER"));

        QVERIFY(state >= 0 && up >= 0 && adc >= 0 && counter >= 0);

        QCOMPARE(registry.signal(state).kind, ValueKind::Enum);
        QCOMPARE(registry.signal(up).kind, ValueKind::Bool);
        QCOMPARE(registry.signal(adc).kind, ValueKind::Signed);
        QCOMPARE(registry.signal(adc).bitWidth, 16);
        QCOMPARE(registry.signal(counter).kind, ValueKind::Unsigned);

        QCOMPARE(Registry::formatValue(registry.signal(state), 2), QStringLiteral("tran (2)"));
        QCOMPARE(Registry::formatValue(registry.signal(state), 9), QStringLiteral("?9"));
        QCOMPARE(Registry::formatValue(registry.signal(adc), -7), QStringLiteral("-7"));

        /* Повтор той же схемы ничего не меняет. */
        dev.advance(2000);
        dev.sendSchema();
        QCOMPARE(registry.signalCount(), testschema::kSignalCount);
        QCOMPARE(added.count(), testschema::kSignalCount);
        QCOMPARE(registry.deviceCount(), 1);
    }

    void valuesAreStoredOnChangeOnly()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        dev.sendSchema();

        const SignalSeries &state = registry.signal(registry.findSignal(QStringLiteral("2A/CH/STATE"))).series;
        const SignalSeries &adc = registry.signal(registry.findSignal(QStringLiteral("2A/CH/ADC"))).series;

        for (int i = 0; i < 10; i++) {
            dev.advance(10);
            dev.sendChannel(1, 0, -100 + i);
        }

        dev.advance(10);
        dev.sendChannel(2, 0, -90);

        QCOMPARE(state.received(), quint64(11));
        QCOMPARE(state.size(), 2);
        QCOMPARE(state.valueAt(0), qint64(1));
        QCOMPARE(state.valueAt(1), qint64(2));
        QCOMPARE(state.lastValue(), qint64(2));

        QCOMPARE(adc.size(), 11);
        QCOMPARE(adc.valueAt(0), qint64(-100));
        QCOMPARE(adc.lastValue(), qint64(-90));

        /* У отсчёта обе метки: приёма и устройства. */
        QCOMPARE(state.pcAt(1), dev.pc);
        QCOMPARE(state.devAt(1), TimeUs(dev.timeUs));
        QCOMPARE(state.lastSeenPc(), dev.pc);

        QCOMPARE(registry.group(registry.signal(0).group).records, quint64(11));
    }

    void timeMarksSetRecordTime()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        dev.sendSchema();
        dev.advance(100);

        testschema::DataMessage m(dev.source, dev.seq++, dev.timeUs);
        const uint64_t t = dev.timeUs;

        /* Запись до меток получает время из заголовка. */
        m.w.begin(testschema::R_CH);
        m.w.set(testschema::F_STATE, 1);
        m.w.end();

        /* Три события в одном сообщении, все случились до отправки. */
        for (uint64_t i = 0; i < 3; i++) {
            m.w.begin(testschema::R_LOGIC, t - 3000 + i * 1000);
            m.w.set(testschema::F_FSM, i + 1);
            m.w.set(testschema::F_COUNTER, 4000000000u + i);
            m.w.end();
        }

        /* Без своего времени запись берёт время предыдущей. */
        m.w.begin(testschema::R_LOGIC);
        m.w.set(testschema::F_FSM, 0);
        m.w.set(testschema::F_COUNTER, 7);
        m.w.end();
        dev.deliver(m.bytes());

        const SignalSeries &state = signalAt(registry, QStringLiteral("2A/CH/STATE"))->series;
        const SignalSeries &fsm = signalAt(registry, QStringLiteral("2A/LOGIC/FSM"))->series;
        const SignalInfo &counter = *signalAt(registry, QStringLiteral("2A/LOGIC/COUNTER"));

        QCOMPARE(state.size(), 1);
        QCOMPARE(state.devAt(0), TimeUs(t));

        QCOMPARE(fsm.size(), 4);

        for (int i = 0; i < 3; i++) {
            QCOMPARE(fsm.valueAt(i), qint64(i + 1));
            QCOMPARE(fsm.devAt(i), TimeUs(t - 3000 + i * 1000));
        }

        QCOMPARE(fsm.valueAt(3), qint64(0));
        QCOMPARE(fsm.devAt(3), TimeUs(t - 1000));

        /* Время приёма у всех записей сообщения одно. */
        for (int i = 0; i < fsm.size(); i++) {
            QCOMPARE(fsm.pcAt(i), dev.pc);
        }

        QCOMPARE(Registry::formatValue(counter, counter.series.valueAt(2)), QStringLiteral("4000000002"));
        QCOMPARE(counter.series.devAt(2), TimeUs(t - 1000));
    }
    void lossAndDuplicatesAreCounted()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        dev.sendSchema();
        dev.advance(10);

        const Bytes packet = dev.channelMessage(1, 1, 0);

        dev.deliver(packet);
        dev.deliver(packet); // тот же пакет вторым путём

        const DeviceStats &stats = registry.device(0).stats;
        const quint64 packets = stats.packets;

        QCOMPARE(stats.duplicates, quint64(1));
        QCOMPARE(stats.lostPackets, quint64(0));

        dev.seq += 3; // три пакета не дошли
        dev.advance(40);
        dev.sendChannel(1, 1, 0);

        QCOMPARE(stats.lostPackets, quint64(3));
        QCOMPARE(stats.packets, packets + 1);
    }

    void restartIsReportedAndBreaksCompression()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);
        QSignalSpy restarted(&registry, &Registry::deviceRestarted);

        dev.sendSchema();

        const SignalSeries &state = registry.signal(registry.findSignal(QStringLiteral("2A/CH/STATE"))).series;

        for (int i = 0; i < 5; i++) {
            dev.advance(10);
            dev.sendChannel(1, 0, 0);
        }

        QCOMPARE(state.size(), 1);

        /* Перезапуск: время и номера пакетов с нуля, значение прежнее. */
        dev.pc += 700 * kMs;
        dev.timeUs = 0;
        dev.seq = 0;
        dev.sendSchema();
        dev.advance(10);
        dev.sendChannel(1, 0, 0);

        QCOMPARE(restarted.count(), 1);
        QCOMPARE(registry.device(0).clock.restarts(), 1u);
        QCOMPARE(registry.device(0).stats.lostPackets, quint64(0));

        /* Значение то же, но после разрыва отсчёт записан заново. */
        QCOMPARE(state.size(), 2);
        QCOMPARE(state.devAt(1), TimeUs(10) * kMs);

        /* На общей оси новый отсчёт стоит там, где его приняли. */
        const DeviceClock &clock = registry.device(0).clock;

        QCOMPARE(clock.toAxis(state.pcAt(1), state.devAt(1)), state.pcAt(1));
    }

    void sourcesAreSeparateDevices()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender a(ingest);
        Sender b(ingest);

        b.source = 7;
        b.timeUs = 900000 * 1000;

        a.sendSchema();
        b.sendSchema();
        a.advance(10);
        b.advance(10);
        a.sendChannel(1, 0, 0);
        b.sendChannel(2, 1, 0);

        QCOMPARE(registry.deviceCount(), 2);
        QCOMPARE(registry.signalCount(), 2 * testschema::kSignalCount);
        QCOMPARE(registry.signal(registry.findSignal(QStringLiteral("2A/CH/STATE"))).series.lastValue(), qint64(1));
        QCOMPARE(registry.signal(registry.findSignal(QStringLiteral("7A/CH/STATE"))).series.lastValue(), qint64(2));
    }

    void foreignDatagramsAreCounted()
    {
        Registry registry;
        Ingest ingest(&registry);

        const Bytes text = {'T', 'I', 'M', 'E', '=', '1'};
        const Bytes broken = {0xD5, 0xB7, 2, 1, 0, 0}; // сигнатура есть, заголовок оборван

        ingest.onDatagrams({testschema::datagram(text, 1), testschema::datagram(broken, 2)});

        QCOMPARE(ingest.totals().datagrams, quint64(2));
        QCOMPARE(ingest.totals().unknown, quint64(1));
        QCOMPARE(ingest.totals().bad, quint64(1));
        QCOMPARE(registry.deviceCount(), 0);
    }

    void versionOneMessageIsBad()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        /* Сообщение нового формата, у которого версия сменена на первую. */
        Bytes old = dev.channelMessage(1, 1, 5);

        old[2] = 1;
        dev.deliver(old);

        /* Заголовок старого формата: D5 B7, версия 1, дальше другое устройство. */
        Bytes v1(40, 0);

        v1[0] = 0xD5;
        v1[1] = 0xB7;
        v1[2] = 1;
        v1[3] = 1;
        dev.deliver(v1);

        /* Оборванный заголовок текущей версии. */
        Bytes cut = dev.channelMessage(1, 1, 5);

        cut.resize(udiag::HEADER_SIZE - 1);
        dev.deliver(cut);

        QCOMPARE(ingest.totals().datagrams, quint64(3));
        QCOMPARE(ingest.totals().bad, quint64(3));
        QCOMPARE(ingest.totals().noSchema, quint64(0));
        QCOMPARE(registry.deviceCount(), 0);

        /* Поток после этого работает как обычно. */
        dev.sendSchema();
        dev.sendChannel(1, 1, 5);
        QCOMPARE(registry.deviceCount(), 1);
        QCOMPARE(ingest.totals().bad, quint64(3));
        QCOMPARE(signalAt(registry, QStringLiteral("2A/CH/STATE"))->series.size(), 1);
    }
    void timeCountsFromCaptureOrigin()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        ingest.setOrigin(dev.pc);
        dev.sendSchema();
        dev.advance(250);
        dev.sendChannel(1, 1, 5);

        const SignalSeries &state = registry.signal(registry.findSignal(QStringLiteral("2A/CH/STATE"))).series;

        QCOMPARE(state.size(), 1);
        QCOMPARE(state.pcAt(0), 250 * kMs);
        QCOMPARE(registry.device(0).clock.lastPc(), 250 * kMs);
    }

    void datagramsBeforeOriginAreDropped()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        /* Хвост предыдущего захвата: метка раньше начала нового. */
        ingest.setOrigin(dev.pc + kSec);
        dev.sendSchema();
        dev.sendChannel(1, 1, 5);

        QCOMPARE(ingest.totals().datagrams, quint64(0));
        QCOMPARE(registry.deviceCount(), 0);
    }

    void resetKeepingSchemasDecodesFirstPacket()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        dev.sendSchema();
        dev.advance(10);
        dev.sendChannel(1, 1, 5);
        QCOMPARE(registry.signalCount(), testschema::kSignalCount);

        registry.reset();
        ingest.reset(true);
        QCOMPARE(registry.deviceCount(), 0);
        QCOMPARE(ingest.totals().datagrams, quint64(0));

        /* Схему устройство пришлёт ещё не скоро, а данные нового захвата уже разбираются. */
        dev.advance(10);
        dev.sendChannel(2, 0, -7);

        QCOMPARE(registry.deviceCount(), 1);
        QCOMPARE(registry.signalCount(), testschema::kSignalCount);
        QCOMPARE(registry.device(0).stats.undecoded, quint64(0));
        QCOMPARE(registry.device(0).stats.lostPackets, quint64(0));
        QVERIFY(registry.device(0).stats.hasSchema);

        const SignalInfo &state = registry.signal(registry.findSignal(QStringLiteral("2A/CH/STATE")));
        const SignalInfo &adc = registry.signal(registry.findSignal(QStringLiteral("2A/CH/ADC")));

        QCOMPARE(state.series.size(), 1);
        QCOMPARE(state.series.lastValue(), qint64(2));
        QCOMPARE(Registry::formatValue(state, state.series.lastValue()), QStringLiteral("tran (2)"));
        QCOMPARE(adc.series.lastValue(), qint64(-7));

        /* Повторная рассылка той же схемы ничего не ломает и сигналов не добавляет. */
        dev.advance(10);
        dev.sendSchema();
        dev.sendChannel(1, 1, 0);
        QCOMPARE(registry.signalCount(), testschema::kSignalCount);
        QCOMPARE(state.series.size(), 2);
    }

    void staleSchemaIsNotAppliedAfterFirmwareChange()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        dev.sendSchema();
        dev.sendChannel(1, 1, 5);

        registry.reset();
        ingest.reset(true);

        /* Между захватами устройство перепрошили: схема другая (поле ADC стало VOLT). */
        dev.advance(10);
        dev.sendAltData(1, 8);

        /* Сигналы прежней схемы не заведены: сообщение ждёт новую схему. */
        QCOMPARE(registry.deviceCount(), 0);
        QCOMPARE(registry.signalCount(), 0);
        QCOMPARE(ingest.totals().held, quint64(1));
        QCOMPARE(ingest.totals().noSchema, quint64(0));

        dev.advance(10);

        for (const Bytes &m : schemaMessagesOf(alt::SCHEMA, "2A", dev.source, dev.seq, dev.timeUs)) {
            dev.deliver(m);
        }

        dev.advance(10);
        dev.sendAltData(2, 9);

        QCOMPARE(registry.deviceCount(), 1);
        QCOMPARE(registry.signalCount(), 3);
        QCOMPARE(registry.findSignal(QStringLiteral("2A/CH/ADC")), -1);
        QCOMPARE(signalAt(registry, QStringLiteral("2A/CH/VOLT"))->series.lastValue(), qint64(9));

        /* Данные, пришедшие до новой схемы, разобраны по ней: в истории оба значения. */
        QCOMPARE(signalAt(registry, QStringLiteral("2A/CH/VOLT"))->series.size(), 2);
        QCOMPARE(ingest.totals().held, quint64(0));
        QCOMPARE(ingest.totals().noSchema, quint64(0));
        QCOMPARE(registry.device(0).stats.undecoded, quint64(0));
    }
    void repeatedBatchIsDropped()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        dev.sendSchema();

        /* Второй путь отдаёт те же пакеты своей пачкой, позже. */
        QVector<Datagram> batch;

        for (int i = 0; i < 3; i++) {
            dev.advance(10);
            batch.append(testschema::datagram(dev.channelMessage(static_cast<uint64_t>(i), 1, i), dev.pc));
        }

        ingest.onDatagrams(batch);

        const quint64 packets = registry.device(0).stats.packets;
        const SignalSeries &state = registry.signal(registry.findSignal(QStringLiteral("2A/CH/STATE"))).series;

        QCOMPARE(state.size(), 3);

        for (Datagram &d : batch) {
            d.pcUs += 5 * kMs;
        }

        ingest.onDatagrams(batch);

        QCOMPARE(registry.device(0).stats.duplicates, quint64(3));
        QCOMPARE(registry.device(0).stats.packets, packets);
        QCOMPARE(registry.device(0).stats.lostPackets, quint64(0));
        QCOMPARE(registry.device(0).clock.restarts(), 0);
        QCOMPARE(state.size(), 3);
    }

    void fullResetForgetsSchemas()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        dev.sendSchema();
        dev.sendChannel(1, 1, 5);

        registry.reset();
        ingest.reset(false);

        dev.advance(10);
        dev.sendChannel(1, 0, 0);

        QCOMPARE(registry.deviceCount(), 0);
        QCOMPARE(registry.signalCount(), 0);
        QCOMPARE(ingest.totals().held, quint64(1));
        QCOMPARE(ingest.totals().noSchema, quint64(0));

        dev.advance(10);
        dev.sendSchema();
        dev.sendChannel(2, 0, 0);
        QCOMPARE(registry.deviceCount(), 1);
        QCOMPARE(registry.signalCount(), testschema::kSignalCount);
        QCOMPARE(registry.device(0).stats.undecoded, quint64(0));
        QCOMPARE(ingest.totals().held, quint64(0));

        /* Данные, пришедшие после сброса до схемы, разобраны вместе с новыми. */
        QCOMPARE(signalAt(registry, QStringLiteral("2A/CH/STATE"))->series.size(), 2);
    }

    void floatSignals()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        dev.sendSchema();

        const SignalInfo &temp = *signalAt(registry, QStringLiteral("2A/ENV/TEMP"));

        QCOMPARE(temp.kind, ValueKind::Float);
        QCOMPARE(temp.unit, QStringLiteral("C"));

        const QVector<float> sent = {36.5f, -10.25f, 0.0f, -0.5f, 100.0f, -273.15f};

        for (const float t : sent) {
            dev.advance(10);
            dev.sendEnv(t, 0, 0, "");
        }

        QCOMPARE(temp.series.size(), sent.size());

        for (int i = 0; i < sent.size(); i++) {
            QCOMPARE(decodeDouble(temp.series.valueAt(i)), double(sent[i]));
            QCOMPARE(Registry::toNumber(temp, temp.series.valueAt(i)), double(sent[i]));
        }

        /* Порядок ключей совпадает с порядком чисел, в том числе у отрицательных. */
        for (int i = 0; i < sent.size(); i++) {
            for (int j = 0; j < sent.size(); j++) {
                QCOMPARE(sent[i] < sent[j], temp.series.valueAt(i) < temp.series.valueAt(j));
            }
        }

        QCOMPARE(Registry::formatValue(temp, temp.series.valueAt(0)), QStringLiteral("36.5 C"));
        QCOMPARE(Registry::formatValue(temp, temp.series.valueAt(1)), QStringLiteral("-10.25 C"));
        QCOMPARE(Registry::formatNumber(temp, 36.5), QStringLiteral("36.5 C"));
    }

    void scaleUnitAndHex()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        dev.sendSchema();
        dev.sendEnv(1.0f, 1500, 0xA5, "");
        dev.advance(10);
        dev.sendEnv(1.0f, 3300, 0x0F, "");

        const SignalInfo &volt = *signalAt(registry, QStringLiteral("2A/ENV/VOLT"));
        const SignalInfo &flags = *signalAt(registry, QStringLiteral("2A/ENV/FLAGS"));

        /* Сырое значение хранится как есть, число для графика и текст - с масштабом и единицей. */
        QCOMPARE(volt.series.valueAt(0), qint64(1500));
        QVERIFY(qFuzzyCompare(Registry::toNumber(volt, 1500), 1.5));
        QVERIFY(qFuzzyCompare(Registry::toNumber(volt, volt.series.valueAt(1)), 3.3));
        QCOMPARE(Registry::formatValue(volt, 1500), QStringLiteral("1.5 V"));
        QCOMPARE(Registry::formatValue(volt, 3300), QStringLiteral("3.3 V"));
        QCOMPARE(volt.unit, QStringLiteral("V"));
        QVERIFY(volt.scaled());

        QCOMPARE(flags.format, NumberFormat::Hex);
        QCOMPARE(flags.series.valueAt(0), qint64(0xA5));
        QCOMPARE(Registry::formatValue(flags, 0xA5), QStringLiteral("0xA5"));
        QCOMPARE(Registry::formatValue(flags, 0x0F), QStringLiteral("0x0F"));
        QCOMPARE(Registry::toNumber(flags, 0xA5), 165.0);
    }

    void stringSignals()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        dev.sendSchema();

        /* Фиксированная строка. */
        for (const char *serial : {"AB12", "AB12", "XY", "AB12"}) {
            dev.advance(10);
            dev.sendEnv(0.0f, 0, 0, serial);
        }

        const SignalInfo &serial = *signalAt(registry, QStringLiteral("2A/ENV/SERIAL"));

        QCOMPARE(serial.kind, ValueKind::Text);
        QCOMPARE(serial.series.received(), quint64(4));
        QCOMPARE(serial.series.size(), 3);
        QCOMPARE(Registry::formatValue(serial, serial.series.valueAt(0)), QStringLiteral("AB12"));
        QCOMPARE(Registry::formatValue(serial, serial.series.valueAt(1)), QStringLiteral("XY"));
        QCOMPARE(Registry::formatValue(serial, serial.series.valueAt(2)), QStringLiteral("AB12"));
        QCOMPARE(serial.series.valueAt(0), serial.series.valueAt(2));
        QVERIFY(serial.series.valueAt(0) != serial.series.valueAt(1));
        QCOMPARE(serial.texts->size(), 2);

        /* Строка до конца записи: кириллица в UTF-8 и пустая строка. */
        const QString hello = QString::fromUtf8("привет");

        for (const char *text : {"привет", "привет", "", "ok", "привет"}) {
            dev.advance(10);
            dev.sendLog(10, text);
        }

        const SignalInfo &text = *signalAt(registry, QStringLiteral("2A/LOG/TEXT"));

        QCOMPARE(text.kind, ValueKind::Text);
        QCOMPARE(text.series.received(), quint64(5));
        QCOMPARE(text.series.size(), 4);
        QCOMPARE(Registry::formatValue(text, text.series.valueAt(0)), hello);
        QCOMPARE(Registry::formatValue(text, text.series.valueAt(1)), QString());
        QCOMPARE(Registry::formatValue(text, text.series.valueAt(2)), QStringLiteral("ok"));
        QCOMPARE(Registry::formatValue(text, text.series.valueAt(3)), hello);
        QCOMPARE(text.series.valueAt(0), text.series.valueAt(3));
        QCOMPARE(text.texts->size(), 3);
    }

    void enumWithExplicitValues()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        dev.sendSchema();

        for (const int level : {-1, 10, 5, 20}) {
            dev.advance(10);
            dev.sendLog(level, "");
        }

        const SignalInfo &level = *signalAt(registry, QStringLiteral("2A/LOG/LEVEL"));

        QCOMPARE(level.kind, ValueKind::Enum);
        QCOMPARE(level.series.size(), 4);
        QCOMPARE(level.series.valueAt(0), qint64(-1));
        QCOMPARE(level.series.valueAt(1), qint64(10));
        QCOMPARE(Registry::formatValue(level, level.series.valueAt(0)), QStringLiteral("fatal (-1)"));
        QCOMPARE(Registry::formatValue(level, level.series.valueAt(1)), QStringLiteral("info (10)"));
        QCOMPARE(Registry::formatValue(level, level.series.valueAt(2)), QStringLiteral("?5"));
        QCOMPARE(Registry::formatValue(level, level.series.valueAt(3)), QStringLiteral("warning (20)"));
    }

    void sameNameGetsSuffix()
    {
        Registry registry;
        Ingest ingest(&registry);

        const auto announce = [&](const quint32 ip, const uint16_t source, const char *name) {
            uint16_t seq = 0;

            for (const Bytes &m : schemaMessagesOf(testschema::SCHEMA, name, source, seq, 1000000)) {
                Datagram d = testschema::datagram(m, 100 * kSec);

                d.srcIp = ip;
                ingest.onDatagrams({d});
            }
        };

        constexpr quint32 ipA = 0xC0A80002;
        constexpr quint32 ipB = 0xC0A80003;
        constexpr quint32 ipC = 0xC0A80005;

        /* Разные источники с одного адреса. */
        announce(ipA, 2, "X");
        announce(ipA, 3, "X");

        QCOMPARE(registry.deviceCount(), 2);
        QCOMPARE(registry.device(0).name, QStringLiteral("X"));
        QCOMPARE(registry.device(1).name, QStringLiteral("X #3"));
        QVERIFY(signalAt(registry, QStringLiteral("X/CH/STATE")) != nullptr);
        QVERIFY(signalAt(registry, QStringLiteral("X #3/CH/STATE")) != nullptr);

        /* Тот же номер источника с других адресов. */
        announce(ipB, 2, "X");
        announce(ipC, 2, "X");

        QCOMPARE(registry.deviceCount(), 4);
        QCOMPARE(registry.device(2).name, QStringLiteral("X #2"));
        QCOMPARE(registry.device(3).name, QStringLiteral("X #2 @192.168.0.5"));
        QCOMPARE(registry.signalCount(), 4 * testschema::kSignalCount);

        /* Повторная рассылка схемы устройства не переименовывает. */
        announce(ipA, 2, "X");
        announce(ipC, 2, "X");
        QCOMPARE(registry.deviceCount(), 4);

        /* Пустое имя заменяется номером источника. */
        announce(ipA, 7, "");
        QCOMPARE(registry.deviceCount(), 5);
        QCOMPARE(registry.device(4).name, QStringLiteral("src7"));
        QVERIFY(signalAt(registry, QStringLiteral("src7/CH/STATE")) != nullptr);
    }

    /* ---------- события: записи с меткой времени ---------- */

    void labelledRecordsKeepOnlyChanges()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        dev.sendSchema();
        dev.advance(100);

        /* Три записи LOG с одним текстом и разными метками: в истории одна, с временем первой. */
        const uint64_t t = dev.timeUs;
        testschema::DataMessage m(dev.source, dev.seq++, t);

        for (uint64_t i = 0; i < 3; i++) {
            QVERIFY(m.w.begin(testschema::R_LOG, t - 3000 + i * 1000));
            m.w.set_int(testschema::F_LEVEL, 10);
            m.w.set_string(testschema::F_TEXT, "boom");
            m.w.end();
        }

        dev.deliver(m.bytes());

        const SignalInfo &text = *signalAt(registry, QStringLiteral("2A/LOG/TEXT"));
        const SignalInfo &level = *signalAt(registry, QStringLiteral("2A/LOG/LEVEL"));

        QCOMPARE(text.series.received(), quint64(3));
        QCOMPARE(text.series.size(), 1);
        QCOMPARE(level.series.size(), 1);
        QCOMPARE(text.series.devAt(0), TimeUs(t - 3000));
        QCOMPARE(level.series.devAt(0), TimeUs(t - 3000));
        QCOMPARE(Registry::formatValue(text, text.series.valueAt(0)), QStringLiteral("boom"));

        /* Второе сообщение: повтор значения не хранится ни с меткой, ни без неё; смена хранится. */
        dev.advance(100);

        const uint64_t t2 = dev.timeUs;
        testschema::DataMessage m2(dev.source, dev.seq++, t2);

        QVERIFY(m2.w.begin(testschema::R_LOG, t2 - 500)); // своё время, значение то же
        m2.w.set_int(testschema::F_LEVEL, 10);
        m2.w.set_string(testschema::F_TEXT, "boom");
        m2.w.end();

        QVERIFY(m2.w.begin(testschema::R_LOG, t2)); // метка вернула время отправки
        m2.w.set_int(testschema::F_LEVEL, 10);
        m2.w.set_string(testschema::F_TEXT, "boom");
        m2.w.end();

        QVERIFY(m2.w.begin(testschema::R_LOG)); // без времени: время предыдущей записи
        m2.w.set_int(testschema::F_LEVEL, 10);
        m2.w.set_string(testschema::F_TEXT, "boom");
        m2.w.end();

        QVERIFY(m2.w.begin(testschema::R_LOG)); // значение сменилось: сохраняется
        m2.w.set_int(testschema::F_LEVEL, 10);
        m2.w.set_string(testschema::F_TEXT, "other");
        m2.w.end();

        dev.deliver(m2.bytes());

        QCOMPARE(text.series.received(), quint64(7));
        QCOMPARE(text.series.size(), 2);
        QCOMPARE(text.series.devAt(1), TimeUs(t2));
        QCOMPARE(Registry::formatValue(text, text.series.valueAt(1)), QStringLiteral("other"));
        QCOMPARE(level.series.size(), 1);

        /* То же в отдельных сообщениях. */
        dev.advance(10);
        dev.sendLog(10, "other");
        dev.advance(10);
        dev.sendLog(10, "other");
        QCOMPARE(text.series.size(), 2);
        QCOMPARE(text.series.received(), quint64(9));

        dev.advance(10);
        dev.sendLog(10, "boom");
        QCOMPARE(text.series.size(), 3);
    }

    void deviceTimeNeverDecreasesInsideSignal()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        dev.sendSchema();
        dev.advance(10);
        dev.sendChannel(1, 0, 10);

        const uint64_t t1 = dev.timeUs;
        const SignalSeries &state = signalAt(registry, QStringLiteral("2A/CH/STATE"))->series;
        const SignalSeries &adc = signalAt(registry, QStringLiteral("2A/CH/ADC"))->series;

        /* Второе сообщение: запись той же группы с меткой раньше времени первого. */
        dev.advance(100);

        testschema::DataMessage m(dev.source, dev.seq++, dev.timeUs);

        QVERIFY(m.w.begin(testschema::R_CH, t1 - 5000));
        m.w.set(testschema::F_STATE, 2);
        m.w.set_int(testschema::F_ADC, 20);
        m.w.end();
        dev.deliver(m.bytes());

        QCOMPARE(state.size(), 2);
        QCOMPARE(state.valueAt(1), qint64(2));
        QCOMPARE(state.devAt(0), TimeUs(t1));
        QCOMPARE(state.devAt(1), TimeUs(t1)); // не раньше предыдущего отсчёта
        QCOMPARE(adc.devAt(1), TimeUs(t1));

        /* Несколько событий в одном сообщении не по порядку: каждое не раньше предыдущего. */
        dev.advance(100);

        const uint64_t t3 = dev.timeUs;
        testschema::DataMessage m3(dev.source, dev.seq++, t3);
        const uint64_t times[] = {t3 - 1000, t3 - 3000, t3 - 2000};

        for (int i = 0; i < 3; i++) {
            QVERIFY(m3.w.begin(testschema::R_CH, times[i]));
            m3.w.set(testschema::F_STATE, uint64_t(i % 2 == 0 ? 0 : 1));
            m3.w.set_int(testschema::F_ADC, 100 + i);
            m3.w.end();
        }

        dev.deliver(m3.bytes());

        QCOMPARE(state.size(), 5);
        QCOMPARE(state.devAt(2), TimeUs(t3 - 1000));
        QCOMPARE(state.devAt(3), TimeUs(t3 - 1000));
        QCOMPARE(state.devAt(4), TimeUs(t3 - 1000));

        for (int i = 1; i < state.size(); i++) {
            QVERIFY(state.devAt(i) >= state.devAt(i - 1));
            QVERIFY(adc.devAt(i) >= adc.devAt(i - 1));
        }

        /* Обычное, возрастающее время ничем не искажается. */
        dev.advance(100);
        dev.sendChannel(3, 0, 5);
        QCOMPARE(state.devAt(5), TimeUs(dev.timeUs));
    }

    /* ---------- смена схемы ---------- */

    void changedSignalKindClearsHistory_data()
    {
        QTest::addColumn<bool>("toText");

        QTest::newRow("u32 to float") << false;
        QTest::newRow("u32 to string") << true;
    }

    void changedSignalKindClearsHistory()
    {
        QFETCH(bool, toText);

        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        dev.sendSchema();

        for (int i = 0; i < 3; i++) {
            dev.advance(10);

            testschema::DataMessage m(dev.source, dev.seq++, dev.timeUs);

            m.w.begin(testschema::R_LOGIC);
            m.w.set(testschema::F_FSM, uint64_t(i % 2));
            m.w.set(testschema::F_COUNTER, 100u + uint64_t(i));
            m.w.end();
            m.w.begin(testschema::R_CH);
            m.w.set(testschema::F_STATE, 1);
            m.w.end();
            dev.deliver(m.bytes());
        }

        const SignalInfo &counter = *signalAt(registry, QStringLiteral("2A/LOGIC/COUNTER"));
        const SignalInfo &fsm = *signalAt(registry, QStringLiteral("2A/LOGIC/FSM"));
        const SignalInfo &state = *signalAt(registry, QStringLiteral("2A/CH/STATE"));

        QCOMPARE(counter.kind, ValueKind::Unsigned);
        QCOMPARE(counter.series.size(), 3);
        QCOMPARE(fsm.series.size(), 3);
        QCOMPARE(state.series.size(), 1);

        /* Прошивка обновилась: то же имя поля, другой вид. */
        const udiag::schema_t &schema = toText ? kinds::TEXT_SCHEMA : kinds::FLOAT_SCHEMA;

        dev.advance(10);
        announce(dev, schema, "2A");

        QCOMPARE(registry.deviceCount(), 1);
        QCOMPARE(registry.device(0).stats.schemaHash, schema.hash);
        QCOMPARE(counter.kind, toText ? ValueKind::Text : ValueKind::Float);

        /* История сигнала с новым видом стёрта сразу же. */
        QCOMPARE(counter.series.size(), 0);
        QCOMPARE(counter.series.received(), quint64(0));

        /* Сигналы, вид которых не изменился, историю сохранили. */
        QCOMPARE(fsm.kind, ValueKind::Enum);
        QCOMPARE(fsm.series.size(), 3);
        QCOMPARE(state.series.size(), 1);

        /* Дальше идут новые значения. */
        dev.advance(10);
        sendWith(dev, schema, [&](udiag::data_writer &w) {
            w.begin(0);
            w.set(0, 1);

            if (toText) {
                w.set_string(1, "hello");
            } else {
                w.set_float(1, 2.5f);
            }

            w.end();
        });

        QCOMPARE(counter.series.size(), 1);
        QCOMPARE(counter.series.received(), quint64(1));
        QCOMPARE(fsm.series.size(), 4);

        if (toText) {
            QVERIFY(counter.texts != nullptr);
            QCOMPARE(Registry::formatValue(counter, counter.series.lastValue()), QStringLiteral("hello"));
        } else {
            QVERIFY(counter.texts == nullptr);
            QCOMPARE(decodeDouble(counter.series.lastValue()), 2.5);
            QCOMPARE(Registry::formatValue(counter, counter.series.lastValue()), QStringLiteral("2.5"));
        }
    }

    void sameKindSchemaChangeKeepsHistory()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        dev.sendSchema();
        dev.advance(10);
        dev.sendChannel(1, 1, -5);
        dev.advance(10);
        dev.sendChannel(2, 0, -6);

        const SignalInfo &state = *signalAt(registry, QStringLiteral("2A/CH/STATE"));
        const SignalInfo &adc = *signalAt(registry, QStringLiteral("2A/CH/ADC"));

        QCOMPARE(state.series.size(), 2);
        QCOMPARE(adc.series.size(), 2);

        /* Другая прошивка: STATE и UP прежних видов, вместо ADC - VOLT; у STATE и ADC вид не меняется. */
        dev.advance(10);
        announce(dev, alt::SCHEMA, "2A");

        QCOMPARE(state.series.size(), 2);
        QCOMPARE(adc.series.size(), 2);
        QCOMPARE(signalAt(registry, QStringLiteral("2A/CH/VOLT"))->kind, ValueKind::Signed);
    }

    /* ---------- смена имени устройства ---------- */

    void deviceNameChangeCreatesNewDevice()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        dev.sendSchema();
        dev.advance(10);
        dev.sendChannel(1, 0, 1);

        QCOMPARE(registry.deviceCount(), 1);

        const SignalSeries &old = signalAt(registry, QStringLiteral("2A/CH/STATE"))->series;

        QCOMPARE(old.size(), 1);

        /* Та же схема (тот же хеш), но имя другое. */
        dev.advance(2000);
        announce(dev, testschema::SCHEMA, "2B");

        QCOMPARE(registry.deviceCount(), 2);
        QCOMPARE(registry.device(0).name, QStringLiteral("2A"));
        QCOMPARE(registry.device(1).name, QStringLiteral("2B"));
        QCOMPARE(registry.device(1).stats.schemaHash, testschema::SCHEMA.hash);
        QVERIFY(registry.device(1).stats.hasSchema);
        QCOMPARE(registry.signalCount(), 2 * testschema::kSignalCount);

        /* Дальше данные идут в новое устройство, старое остаётся как было. */
        dev.advance(10);
        dev.sendChannel(2, 1, 2);
        dev.advance(10);
        dev.sendChannel(1, 1, 3);

        const SignalSeries &fresh = signalAt(registry, QStringLiteral("2B/CH/STATE"))->series;

        QCOMPARE(fresh.size(), 2);
        QCOMPARE(fresh.valueAt(0), qint64(2));
        QCOMPARE(old.size(), 1);
        QCOMPARE(old.valueAt(0), qint64(1));
        QCOMPARE(registry.deviceCount(), 2);

        /* Повторная рассылка с тем же именем ничего не заводит. */
        dev.advance(2000);
        announce(dev, testschema::SCHEMA, "2B");
        QCOMPARE(registry.deviceCount(), 2);
        QCOMPARE(registry.signalCount(), 2 * testschema::kSignalCount);

        /* Имя вернулось: данные снова идут в первое устройство. */
        dev.advance(2000);
        announce(dev, testschema::SCHEMA, "2A");
        QCOMPARE(registry.deviceCount(), 2);

        dev.advance(10);
        dev.sendChannel(0, 0, 4);
        QCOMPARE(old.size(), 2);
        QCOMPARE(old.lastValue(), qint64(0));
        QCOMPARE(fresh.size(), 2);
    }

    void resetKeepingSchemasUsesLastKnownName()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        dev.sendSchema();
        dev.advance(2000);
        announce(dev, testschema::SCHEMA, "2B");
        dev.advance(10);
        dev.sendChannel(1, 0, 1);
        QCOMPARE(registry.deviceCount(), 2);

        registry.reset();
        ingest.reset(true);
        QCOMPARE(registry.deviceCount(), 0);

        /* Схему устройство пришлёт нескоро; данные заводят устройство под последним известным именем. */
        dev.advance(10);
        dev.sendChannel(2, 1, 5);

        QCOMPARE(registry.deviceCount(), 1);
        QCOMPARE(registry.device(0).name, QStringLiteral("2B"));
        QCOMPARE(registry.signalCount(), testschema::kSignalCount);
        QCOMPARE(signalAt(registry, QStringLiteral("2B/CH/STATE"))->series.lastValue(), qint64(2));
        QVERIFY(signalAt(registry, QStringLiteral("2A/CH/STATE")) == nullptr);
    }

    /* ---------- отвергнутые схемы ---------- */

    void corruptedSchemaIsCountedAndCreatesNoDevice()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        std::vector<Bytes> messages = testschema::schemaMessages(dev.source, dev.seq, dev.timeUs, Sender::kMaxMessage);

        QVERIFY(messages.size() > 1);

        /* Недособранная схема - не отвергнутая. */
        dev.deliver(messages.front());
        QCOMPARE(ingest.totals().badSchema, quint64(0));

        /* Байт тела испорчен: хеш не сходится. */
        messages.back().back() ^= 0x01;

        for (size_t i = 1; i < messages.size(); i++) {
            dev.deliver(messages[i]);
        }

        QCOMPARE(ingest.totals().badSchema, quint64(1));
        QCOMPARE(registry.deviceCount(), 0);
        QCOMPARE(registry.signalCount(), 0);
        QCOMPARE(ingest.totals().held, quint64(messages.size()));
        QCOMPARE(ingest.totals().noSchema, quint64(0));

        /* Данные по такой схеме не разобрать, они ждут целую. */
        dev.advance(10);
        dev.sendChannel(1, 1, 5);
        QCOMPARE(registry.deviceCount(), 0);
        QCOMPARE(ingest.totals().badSchema, quint64(1));
        QCOMPARE(ingest.totals().held, quint64(messages.size() + 1));

        /* Целая схема потом принимается, счётчик не растёт; ожидавшее разобрано. */
        dev.advance(10);
        dev.sendSchema();
        QCOMPARE(registry.deviceCount(), 1);
        QCOMPARE(registry.signalCount(), testschema::kSignalCount);
        QCOMPARE(ingest.totals().badSchema, quint64(1));
        QCOMPARE(ingest.totals().held, quint64(0));
        QCOMPARE(signalAt(registry, QStringLiteral("2A/CH/STATE"))->series.size(), 1);
    }

    void schemaWithDuplicateRecordNamesIsCounted()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        /* Хеш честный, но тело недопустимо: две записи с одним именем. */
        dev.deliver(handmadeSchema(twoRecordBody("R", "R"), "DUP", dev.source, dev.seq++, dev.timeUs));

        QCOMPARE(ingest.totals().badSchema, quint64(1));
        QCOMPARE(registry.deviceCount(), 0);
        QCOMPARE(registry.signalCount(), 0);

        /* Те же записи с разными именами - схема как схема. */
        dev.advance(10);
        dev.deliver(handmadeSchema(twoRecordBody("R", "S"), "DUP", dev.source, dev.seq++, dev.timeUs));

        QCOMPARE(ingest.totals().badSchema, quint64(1));
        QCOMPARE(registry.deviceCount(), 1);
        QCOMPARE(registry.device(0).name, QStringLiteral("DUP"));
        QVERIFY(signalAt(registry, QStringLiteral("DUP/R/F")) != nullptr);
        QVERIFY(signalAt(registry, QStringLiteral("DUP/S/F")) != nullptr);
    }

    /* ---------- вид сигнала ---------- */

    void oneBitSignedIsNotBool()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        announce(dev, narrow::SCHEMA, "N");

        QCOMPARE(registry.deviceCount(), 1);

        const SignalInfo &s1 = *signalAt(registry, QStringLiteral("N/R/S1"));
        const SignalInfo &b1 = *signalAt(registry, QStringLiteral("N/R/B1"));
        const SignalInfo &u2 = *signalAt(registry, QStringLiteral("N/R/U2"));
        const SignalInfo &i2 = *signalAt(registry, QStringLiteral("N/R/I2"));

        QCOMPARE(s1.kind, ValueKind::Signed);
        QCOMPARE(s1.bitWidth, 1);
        QCOMPARE(b1.kind, ValueKind::Bool);
        QCOMPARE(b1.bitWidth, 1);
        QCOMPARE(u2.kind, ValueKind::Unsigned);
        QCOMPARE(i2.kind, ValueKind::Signed);

        dev.advance(10);
        sendWith(dev, narrow::SCHEMA, [](udiag::data_writer &w) {
            w.begin(0);
            w.set(0, 1);
            w.set(1, 1);
            w.set(2, 3);
            w.set_int(3, -2);
            w.end();
        });

        /* Один бит со знаком - это 0 или -1. */
        QCOMPARE(s1.series.lastValue(), qint64(-1));
        QCOMPARE(Registry::formatValue(s1, s1.series.lastValue()), QStringLiteral("-1"));
        QCOMPARE(b1.series.lastValue(), qint64(1));
        QCOMPARE(Registry::formatValue(b1, b1.series.lastValue()), QStringLiteral("1"));
        QCOMPARE(u2.series.lastValue(), qint64(3));
        QCOMPARE(i2.series.lastValue(), qint64(-2));
    }

    /* ---------- таблица строк ---------- */

    void textTableTruncatesLongStrings()
    {
        TextTable table;

        QCOMPARE(int(TextTable::kMaxLength), 1024);

        const qint64 exact = table.intern(QString(1024, QLatin1Char('a')));
        const qint64 longer = table.intern(QString(1025, QLatin1Char('a')));
        const qint64 huge = table.intern(QString(100000, QLatin1Char('a')) + QStringLiteral("tail"));

        /* Длиннее предела - обрезано; обрезки совпали, поэтому это одна строка. */
        QVERIFY(exact >= 0);
        QCOMPARE(longer, exact);
        QCOMPARE(huge, exact);
        QCOMPARE(table.size(), 1);
        QCOMPARE(table.at(exact).size(), 1024);
        QCOMPARE(table.at(exact), QString(1024, QLatin1Char('a')));

        /* Различие после предела теряется, до предела - нет. */
        QString other(1024, QLatin1Char('a'));

        other[1023] = QLatin1Char('b');
        QVERIFY(table.intern(other) != exact);
        QCOMPARE(table.size(), 2);

        /* Строка покороче не трогается. */
        const qint64 shortId = table.intern(QStringLiteral("abc"));

        QCOMPARE(table.at(shortId), QStringLiteral("abc"));
    }

    void textTableCharLimit()
    {
        TextTable table;
        const qint64 maxChars = TextTable::kMaxChars;
        const int perText = TextTable::kMaxLength;
        const int fits = static_cast<int>(maxChars / perText);

        QCOMPARE(fits, 4096);

        const auto unique = [perText](const int i) {
            return QString::number(i).rightJustified(perText, QLatin1Char('x'));
        };

        for (int i = 0; i < fits; i++) {
            const qint64 id = table.intern(unique(i));

            if (id != i) {
                QFAIL(qPrintable(QStringLiteral("text %1 got id %2").arg(i).arg(id)));
            }
        }

        QCOMPARE(table.size(), fits);

        /* Сверх предела объёма - kOverflow, как для длинной, так и для короткой строки. */
        QCOMPARE(table.intern(unique(fits)), TextTable::kOverflow);
        QCOMPARE(table.intern(unique(fits + 1)), TextTable::kOverflow);
        QCOMPARE(table.intern(QStringLiteral("a")), TextTable::kOverflow);
        QCOMPARE(table.size(), fits);

        /* Уже известные строки находятся и дальше. */
        QCOMPARE(table.intern(unique(0)), qint64(0));
        QCOMPARE(table.intern(unique(fits - 1)), qint64(fits - 1));

        /* kOverflow и номера вне таблицы показываются многоточием. */
        const QString ellipsis = QString::fromUtf8("…");

        QCOMPARE(table.at(TextTable::kOverflow), ellipsis);
        QCOMPARE(table.at(fits), ellipsis);
        QCOMPARE(table.at(Q_INT64_C(1) << 40), ellipsis);
        QCOMPARE(table.at(-7), ellipsis);
        QCOMPARE(table.at(0), unique(0));

        /* Сигнал показывает такое значение так же. */
        SignalInfo signal;

        signal.kind = ValueKind::Text;
        signal.texts = std::make_shared<TextTable>();
        QCOMPARE(Registry::formatValue(signal, TextTable::kOverflow), ellipsis);
    }

    void textTableCountLimit()
    {
        TextTable table;

        for (int i = 0; i < TextTable::kMaxTexts; i++) {
            const qint64 id = table.intern(QStringLiteral("t%1").arg(i));

            if (id != i) {
                QFAIL(qPrintable(QStringLiteral("text %1 got id %2").arg(i).arg(id)));
            }
        }

        QCOMPARE(table.size(), TextTable::kMaxTexts);
        QCOMPARE(table.intern(QStringLiteral("new")), TextTable::kOverflow);
        QCOMPARE(table.intern(QString()), TextTable::kOverflow);
        QCOMPARE(table.size(), TextTable::kMaxTexts);
        QCOMPARE(table.intern(QStringLiteral("t0")), qint64(0));
        QCOMPARE(table.at(TextTable::kOverflow), QString::fromUtf8("…"));
    }

    /* ---------- число значащих цифр ---------- */

    void formatNumberDigitsFollowSignalPrecision()
    {
        const double pi = 3.14159265358979323846;
        SignalInfo number;

        number.kind = ValueKind::Float;
        number.bitWidth = 32;
        QCOMPARE(Registry::formatNumber(number, pi), QStringLiteral("3.141593"));
        QCOMPARE(Registry::formatNumber(number, double(0.1f)), QStringLiteral("0.1"));

        number.unit = QStringLiteral("C");
        QCOMPARE(Registry::formatNumber(number, pi), QStringLiteral("3.141593 C"));

        number.unit.clear();
        number.bitWidth = 64;
        QCOMPARE(Registry::formatNumber(number, pi), QStringLiteral("3.14159265358979"));
        QCOMPARE(Registry::formatNumber(number, double(0.1f)), QStringLiteral("0.100000001490116"));

        /* Целое с масштабом: по разрядности кода, с запасом. */
        SignalInfo scaled;

        scaled.kind = ValueKind::Unsigned;
        scaled.bitWidth = 32;
        scaled.scale = 0.001;
        QCOMPARE(Registry::formatValue(scaled, 4000000123ll), QStringLiteral("4000000.123"));

        scaled.unit = QStringLiteral("V");
        QCOMPARE(Registry::formatValue(scaled, 4000000123ll), QStringLiteral("4000000.123 V"));

        /* Узкий код не показывает лишних знаков: 8 бит - 6 цифр, а не 15. */
        SignalInfo byte;

        byte.kind = ValueKind::Unsigned;
        byte.bitWidth = 8;
        byte.scale = 1.0 / 3.0;
        QCOMPARE(Registry::formatValue(byte, 100), QStringLiteral("33.3333"));

        /* Предел сверху - 15 цифр, даже у 64-битного кода. */
        SignalInfo wide64;

        wide64.kind = ValueKind::Signed;
        wide64.bitWidth = 64;
        wide64.scale = 1.0 / 3.0;
        QCOMPARE(significantDigits(Registry::formatValue(wide64, 100000000000ll)), 15);
    }

    void formatNumberDigitsOfReceivedSignals()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        announce(dev, wide::SCHEMA, "W");

        const SignalInfo &d = *signalAt(registry, QStringLiteral("W/R/D"));
        const SignalInfo &v = *signalAt(registry, QStringLiteral("W/R/V"));
        const SignalInfo &w = *signalAt(registry, QStringLiteral("W/R/W"));

        QCOMPARE(d.kind, ValueKind::Float);
        QCOMPARE(d.bitWidth, 64);
        QCOMPARE(v.kind, ValueKind::Unsigned);
        QCOMPARE(w.kind, ValueKind::Signed);

        const auto send = [&](const double dv, const uint64_t vv, const int wv) {
            dev.advance(10);
            sendWith(dev, wide::SCHEMA, [&](udiag::data_writer &writer) {
                writer.begin(0);
                writer.set_double(0, dv);
                writer.set(1, vv);
                writer.set_int(2, wv);
                writer.end();
            });
        };

        send(3.141592653589793, 4000000123ull, 12345);
        QCOMPARE(Registry::formatValue(d, d.series.lastValue()), QStringLiteral("3.14159265358979"));
        QCOMPARE(Registry::formatValue(v, v.series.lastValue()), QStringLiteral("4000000.123 V"));
        QCOMPARE(Registry::formatValue(w, w.series.lastValue()), QStringLiteral("9945.923 mV"));

        send(-1234.56789012345678, 1, -32768);
        QCOMPARE(Registry::formatValue(d, d.series.lastValue()), QStringLiteral("-1234.56789012346"));
        QCOMPARE(Registry::formatValue(v, v.series.lastValue()), QStringLiteral("0.001 V"));
        QCOMPARE(Registry::formatValue(w, w.series.lastValue()), QStringLiteral("-26400 mV"));

        /* i16 с масштабом 3300/4096: не больше 7 значащих цифр ни при каком коде. */
        int worst = 0;

        for (int code = -32768; code <= 32767; code += 97) {
            worst = qMax(worst, significantDigits(Registry::formatValue(w, code)));
        }

        QVERIFY(worst >= 1 && worst <= 7);
        QCOMPARE(Registry::formatValue(w, 1), QStringLiteral("0.8056641 mV"));
        QCOMPARE(Registry::formatValue(w, 32767), QStringLiteral("26399.19 mV"));
    }

    void floatPrecisionIsSevenDigits()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        dev.sendSchema();
        dev.advance(10);
        dev.sendEnv(0.1f, 0, 0, "");

        const SignalInfo &temp = *signalAt(registry, QStringLiteral("2A/ENV/TEMP"));

        /* float32 0.1f - это 0.100000001490116...; монитор показывает то, что в нём было записано. */
        QCOMPARE(Registry::formatValue(temp, temp.series.lastValue()), QStringLiteral("0.1 C"));

        dev.advance(10);
        dev.sendEnv(123456.789f, 0, 0, "");
        QCOMPARE(Registry::formatValue(temp, temp.series.lastValue()), QStringLiteral("123456.8 C"));
    }

    /* ---------- потоки ---------- */

    void streamCountIsLimited()
    {
        Registry registry;
        Ingest ingest(&registry);

        constexpr int kSources = 1100;
        constexpr int kLimit = 1024; // Ingest::kMaxStreams

        QVector<Datagram> batch;

        for (int source = 0; source < kSources; source++) {
            batch.append(testschema::datagram(testschema::channelMessage(uint16_t(source), 0, 5000000, 1, 1, 5),
                                              100 * kSec + source));
        }

        ingest.onDatagrams(batch);

        /* Потоков хватает на первые kLimit источников; остальные не принимаются. */
        QCOMPARE(ingest.totals().datagrams, quint64(kSources));
        QCOMPARE(ingest.totals().binary, quint64(kSources));
        QCOMPARE(ingest.totals().held, quint64(kLimit));
        QCOMPARE(ingest.totals().noSchema, quint64(0));
        QCOMPARE(ingest.totals().bad, quint64(kSources - kLimit));
        QCOMPARE(registry.deviceCount(), 0);

        /* Уже заведённый поток по-прежнему работает: схема создаёт устройство. */
        Sender dev(ingest);

        dev.source = 5;
        dev.seq = 1000; // номер 0 с этим временем уже был у сообщения данных: это был бы повтор
        dev.pc = 200 * kSec;
        dev.sendSchema();
        QCOMPARE(registry.deviceCount(), 1);
        QCOMPARE(registry.device(0).name, QStringLiteral("5A"));

        dev.advance(10);
        dev.sendChannel(2, 1, 3);
        QCOMPARE(signalAt(registry, QStringLiteral("5A/CH/STATE"))->series.lastValue(), qint64(2));
        QCOMPARE(ingest.totals().bad, quint64(kSources - kLimit));

        /* А новый источник по-прежнему отвергается, и с другого адреса тоже. */
        Sender fresh(ingest);

        fresh.source = 5000;
        fresh.seq = 2000;
        fresh.pc = 200 * kSec;
        fresh.sendSchema();
        QCOMPARE(registry.deviceCount(), 1);
        QCOMPARE(ingest.totals().bad, quint64(kSources - kLimit) + fresh.schemaParts());

        fresh.source = 5;
        fresh.srcIp = 0xC0A80009;
        fresh.sendSchema();
        QCOMPARE(registry.deviceCount(), 1);

        /* После сброса места снова хватает. */
        registry.reset();
        ingest.reset(false);
        fresh.sendSchema();
        QCOMPARE(registry.deviceCount(), 1);
    }

    /* ---------- сообщения, пришедшие до схемы ---------- */

    void dataBeforeSchemaAppearsInHistory()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);
        const TimeUs start = dev.pc;
        const uint64_t startDev = dev.timeUs;

        /* Три сообщения до схемы: ждут, ничего не теряется. */
        for (int i = 0; i < 3; i++) {
            dev.sendChannel(static_cast<uint64_t>(i + 1), 1, 10 * (i + 1));
            QCOMPARE(ingest.totals().held, quint64(i + 1));
            dev.advance(10);
        }

        QCOMPARE(registry.deviceCount(), 0);
        QCOMPARE(ingest.totals().noSchema, quint64(0));

        dev.sendSchema();

        QCOMPARE(ingest.totals().held, quint64(0));
        QCOMPARE(ingest.totals().noSchema, quint64(0));
        QCOMPARE(registry.deviceCount(), 1);

        /* История с самого начала: значения, время приёма и время устройства - исходные, порядок прихода. */
        const SignalSeries &state = signalAt(registry, QStringLiteral("2A/CH/STATE"))->series;
        const SignalSeries &adc = signalAt(registry, QStringLiteral("2A/CH/ADC"))->series;

        QCOMPARE(state.size(), 3);
        QCOMPARE(adc.size(), 3);

        for (int i = 0; i < 3; i++) {
            QCOMPARE(state.valueAt(i), qint64(i + 1));
            QCOMPARE(adc.valueAt(i), qint64(10 * (i + 1)));
            QCOMPARE(state.pcAt(i), start + TimeUs(i) * 10 * kMs);
            QCOMPARE(state.devAt(i), TimeUs(startDev) + TimeUs(i) * 10 * kMs);
        }

        /* Придержанные сообщения считаются в пакетах устройства, как и обычные. */
        const DeviceStats &stats = registry.device(0).stats;

        QCOMPARE(stats.packets, quint64(3 + dev.schemaParts()));
        QCOMPARE(stats.undecoded, quint64(0));
        QCOMPARE(stats.lostPackets, quint64(0));
        QCOMPARE(stats.duplicates, quint64(0));
        QCOMPARE(registry.device(0).clock.restarts(), 0u);

        /* Дальше поток идёт как обычно, с продолжением истории. */
        dev.sendChannel(5, 1, 50);
        QCOMPARE(state.size(), 4);
        QCOMPARE(state.lastValue(), qint64(5));
    }

    void schemaPartsInterleavedWithDataLoseNothing()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);
        const size_t parts = dev.schemaParts();

        QVERIFY(parts > 2);

        /* Часть схемы, сообщение данных, часть, сообщение данных...: пакеты идут подряд, номера без дыр. */
        int sent = 0;

        for (size_t part = 0; part < parts; part++) {
            dev.deliver(schemaPart(dev, part));
            dev.advance(5);
            dev.sendChannel(static_cast<uint64_t>(sent % 3), 1, sent);
            sent++;
            dev.advance(5);
        }

        QCOMPARE(registry.deviceCount(), 1);
        QCOMPARE(ingest.totals().held, quint64(0));
        QCOMPARE(ingest.totals().noSchema, quint64(0));

        const DeviceStats &stats = registry.device(0).stats;

        QCOMPARE(stats.lostPackets, quint64(0));
        QCOMPARE(stats.duplicates, quint64(0));
        QCOMPARE(stats.undecoded, quint64(0));
        QCOMPARE(stats.packets, quint64(2 * parts));

        /* ADC меняется каждый раз: в истории все сообщения данных, включая пришедшие до сборки схемы. */
        const SignalSeries &adc = signalAt(registry, QStringLiteral("2A/CH/ADC"))->series;

        QCOMPARE(adc.size(), sent);

        for (int i = 0; i < sent; i++) {
            QCOMPARE(adc.valueAt(i), qint64(i));
        }
    }

    void lossInsideHeldIsCounted()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        dev.sendChannel(1, 1, 1);
        dev.advance(10);
        dev.sendChannel(2, 1, 2);
        dev.advance(10);
        dev.seq++; // одно сообщение не дошло
        dev.sendChannel(3, 1, 3);
        dev.advance(10);
        dev.sendSchema();

        QCOMPARE(ingest.totals().held, quint64(0));
        QCOMPARE(registry.device(0).stats.lostPackets, quint64(1));
        QCOMPARE(registry.device(0).stats.duplicates, quint64(0));
        QCOMPARE(registry.device(0).stats.packets, quint64(3 + dev.schemaParts()));
        QCOMPARE(signalAt(registry, QStringLiteral("2A/CH/STATE"))->series.size(), 3);
    }

    void restartInsideHeldStartsNewEpoch()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);
        QSignalSpy restarted(&registry, &Registry::deviceRestarted);

        for (int i = 0; i < 3; i++) {
            dev.sendChannel(1, 0, 0);
            dev.advance(10);
        }

        /* Перезапуск устройства до схемы: время и номера пакетов с нуля, значение прежнее. */
        dev.pc += 700 * kMs;
        dev.timeUs = 0;
        dev.seq = 0;
        dev.sendChannel(1, 0, 0);
        dev.advance(10);
        dev.sendChannel(1, 0, 0);
        dev.advance(10);
        QCOMPARE(restarted.count(), 0); // устройства ещё нет

        dev.sendSchema();

        QCOMPARE(ingest.totals().held, quint64(0));
        QCOMPARE(restarted.count(), 1);
        QCOMPARE(registry.device(0).clock.restarts(), 1u);
        QCOMPARE(registry.device(0).stats.lostPackets, quint64(0));

        /* Как при обычном приёме: после разрыва отсчёт пишется заново, хотя значение то же. */
        const SignalSeries &state = signalAt(registry, QStringLiteral("2A/CH/STATE"))->series;

        QCOMPARE(state.size(), 2);
        QCOMPARE(state.devAt(1), TimeUs(0));

        const DeviceClock &clock = registry.device(0).clock;

        QCOMPARE(clock.toAxis(state.pcAt(1), state.devAt(1)), state.pcAt(1));
    }

    void firmwareChangeHoldsDataUntilNewSchema()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        dev.sendSchema();
        dev.advance(10);
        dev.sendChannel(1, 1, 5);

        const quint64 packets = registry.device(0).stats.packets;
        const SignalSeries &state = signalAt(registry, QStringLiteral("2A/CH/STATE"))->series;

        /* Прошивка сменилась, новая схема ещё не пришла: данные ждут, но пакеты и часы учтены сразу. */
        dev.advance(10);
        dev.sendAltData(2, 20);
        dev.advance(10);
        dev.sendAltData(3, 30);

        QCOMPARE(ingest.totals().held, quint64(2));
        QCOMPARE(ingest.totals().noSchema, quint64(0));
        QCOMPARE(registry.device(0).stats.packets, packets + 2);
        QCOMPARE(registry.device(0).stats.undecoded, quint64(0));
        QCOMPARE(registry.device(0).clock.lastPc(), dev.pc);
        QCOMPARE(state.size(), 1);

        dev.advance(10);

        for (const Bytes &m : schemaMessagesOf(alt::SCHEMA, "2A", dev.source, dev.seq, dev.timeUs)) {
            dev.deliver(m);
        }

        const quint64 altParts = udiag::schema_parts(alt::SCHEMA, "2A", Sender::kMaxMessage);

        /* Имя прежнее: придержанное разобрано по новой схеме, в пакеты второй раз не попало. */
        QCOMPARE(registry.deviceCount(), 1);
        QCOMPARE(ingest.totals().held, quint64(0));
        QCOMPARE(ingest.totals().noSchema, quint64(0));
        QCOMPARE(registry.device(0).stats.packets, packets + 2 + altParts);
        QCOMPARE(registry.device(0).stats.undecoded, quint64(0));
        QCOMPARE(registry.device(0).stats.lostPackets, quint64(0));

        const SignalSeries &volt = signalAt(registry, QStringLiteral("2A/CH/VOLT"))->series;

        QCOMPARE(volt.size(), 2);
        QCOMPARE(volt.valueAt(0), qint64(20));
        QCOMPARE(volt.valueAt(1), qint64(30));
    }

    void heldOverflowDropsOldest()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        /* Сообщения LOG с длинной строкой: байты набираются за несколько тысяч сообщений. */
        const std::string text(1300, 'x');
        constexpr qint64 kMaxStream = 4 * 1024 * 1024; // Ingest::kMaxHeldStream
        constexpr qint64 kOverhead = 64;               // Ingest::kHeldOverhead
        constexpr int kCount = 3500;

        const auto logMessage = [&](const int level) {
            testschema::DataMessage m(dev.source, dev.seq++, dev.timeUs);

            m.w.begin(testschema::R_LOG);
            m.w.set_int(testschema::F_LEVEL, level);
            m.w.set_string(testschema::F_TEXT, text.c_str());
            m.w.end();

            return m.bytes();
        };

        const qint64 cost = static_cast<qint64>(logMessage(10).size()) + kOverhead;
        const qint64 fits = kMaxStream / cost;

        QVERIFY(fits < kCount);
        dev.seq = 0;

        /* Самое старое сообщение - с уровнем -1 (fatal), самое свежее - с уровнем 20. */
        for (int i = 0; i < kCount; i++) {
            const int level = (i == 0) ? -1 : (i == kCount - 1 ? 20 : 10);

            dev.deliver(logMessage(level));
            dev.advance(1);
        }

        QCOMPARE(registry.deviceCount(), 0);
        QCOMPARE(ingest.totals().held, quint64(fits));
        QCOMPARE(ingest.totals().noSchema, quint64(kCount - fits));

        dev.sendSchema();

        const quint64 lost = ingest.totals().noSchema;

        QVERIFY(lost >= quint64(kCount - fits));
        QCOMPARE(ingest.totals().held, quint64(0));

        /* Потерянные данные - неразобранные данные устройства. */
        QCOMPARE(registry.device(0).stats.undecoded, lost);

        /* Остались свежие: уровень 20 есть, самого старого (-1) нет. */
        const SignalSeries &level = signalAt(registry, QStringLiteral("2A/LOG/LEVEL"))->series;

        QVERIFY(level.size() > 0);
        QCOMPARE(level.lastValue(), qint64(20));

        for (int i = 0; i < level.size(); i++) {
            QVERIFY(level.valueAt(i) != -1);
        }

        QCOMPARE(registry.device(0).stats.packets + lost, quint64(kCount) + dev.schemaParts());
    }

    void resetDropsHeldMessages()
    {
        for (const bool keepSchemas : {true, false}) {
            Registry registry;
            Ingest ingest(&registry);
            Sender dev(ingest);

            dev.sendChannel(1, 1, 5);
            dev.advance(10);
            dev.sendChannel(2, 1, 6);
            QCOMPARE(ingest.totals().held, quint64(2));

            registry.reset();
            ingest.reset(keepSchemas);
            QCOMPARE(ingest.totals().held, quint64(0));
            QCOMPARE(ingest.totals().noSchema, quint64(0));

            /* Схема после сброса: придержанного больше нет, история пуста. */
            dev.advance(10);
            dev.sendSchema();
            QCOMPARE(registry.deviceCount(), 1);
            QCOMPARE(ingest.totals().held, quint64(0));
            QCOMPARE(ingest.totals().noSchema, quint64(0));
            QCOMPARE(registry.device(0).stats.packets, quint64(dev.schemaParts()));
            QCOMPARE(signalAt(registry, QStringLiteral("2A/CH/STATE"))->series.size(), 0);
        }
    }

    void repeatedMessageIsNotHeldTwice()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);
        const Bytes packet = dev.channelMessage(1, 1, 5);

        dev.deliver(packet);
        dev.deliver(packet); // тот же пакет вторым путём
        QCOMPARE(ingest.totals().held, quint64(1));

        dev.advance(10);
        dev.sendSchema();
        QCOMPARE(ingest.totals().held, quint64(0));
        QCOMPARE(signalAt(registry, QStringLiteral("2A/CH/STATE"))->series.size(), 1);
        QCOMPARE(registry.device(0).stats.packets, quint64(1 + dev.schemaParts()));
    }

    /* ---------- известные схемы ---------- */

    void knownSchemasAreEmptyWithoutSchemas()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        QVERIFY(ingest.knownSchemas().isEmpty());

        /* Данные и недособранная схема - ещё не схема. */
        dev.sendChannel(1, 1, 5);
        dev.deliver(schemaPart(dev, 0));
        QVERIFY(ingest.knownSchemas().isEmpty());

        for (size_t part = 1; part < dev.schemaParts(); part++) {
            dev.deliver(schemaPart(dev, part));
        }

        QVERIFY(!ingest.knownSchemas().isEmpty());
        registry.reset();
        ingest.reset(false);
        QVERIFY(ingest.knownSchemas().isEmpty());
    }

    void knownSchemasRestoreDeviceInNewIngest()
    {
        /* Схема исходно шла частями по 64 байта (testschema) и по 40 (Sender). */
        for (const size_t maxMessage : {size_t(64), size_t(40)}) {
            Registry source;
            Ingest sourceIngest(&source);
            Sender dev(sourceIngest);

            for (const Bytes &m : testschema::schemaMessages(dev.source, dev.seq, dev.timeUs, maxMessage)) {
                dev.deliver(m);
            }

            QVERIFY(udiag::schema_parts(testschema::SCHEMA, "2A", maxMessage) > 1);
            QCOMPARE(source.deviceCount(), 1);

            const QVector<Datagram> known = sourceIngest.knownSchemas();

            QVERIFY(!known.isEmpty());

            for (const Datagram &d : known) {
                QVERIFY(isKnownSchema(d));
                QCOMPARE(d.source, knownSchemaSource());
                QCOMPARE(d.source, QStringLiteral("<schema>"));
                QCOMPARE(d.srcIp, dev.srcIp);
            }

            /* Новый конвейер: схемы изучены, но устройства нет, и счётчики не тронуты. */
            Registry registry;
            Ingest ingest(&registry);

            ingest.onDatagrams(known);

            QCOMPARE(registry.deviceCount(), 0);
            QCOMPARE(registry.signalCount(), 0);
            QCOMPARE(ingest.totals().datagrams, quint64(0));
            QCOMPARE(ingest.totals().binary, quint64(0));
            QCOMPARE(ingest.totals().held, quint64(0));
            QCOMPARE(ingest.totals().noSchema, quint64(0));
            QCOMPARE(ingest.totals().badSchema, quint64(0));

            /* Схемы можно отдать дальше. */
            QCOMPARE(ingest.knownSchemas().size(), known.size());

            /* Первое же сообщение данных заводит устройство под прежним именем и разбирается. */
            Sender same(ingest);

            same.seq = 100;
            same.advance(10);
            same.sendChannel(2, 1, -3);

            QCOMPARE(registry.deviceCount(), 1);
            QCOMPARE(registry.device(0).name, QStringLiteral("2A"));
            QCOMPARE(registry.signalCount(), testschema::kSignalCount);
            QCOMPARE(ingest.totals().datagrams, quint64(1));
            QCOMPARE(ingest.totals().held, quint64(0));
            QCOMPARE(registry.device(0).stats.undecoded, quint64(0));
            QCOMPARE(registry.device(0).stats.packets, quint64(1));
            QCOMPARE(registry.device(0).stats.lostPackets, quint64(0));
            QCOMPARE(signalAt(registry, QStringLiteral("2A/CH/STATE"))->series.lastValue(), qint64(2));
            QCOMPARE(signalAt(registry, QStringLiteral("2A/CH/ADC"))->series.lastValue(), qint64(-3));
        }
    }

    void knownSchemasCoverEveryStream()
    {
        Registry source;
        Ingest sourceIngest(&source);
        Sender first(sourceIngest);
        Sender second(sourceIngest);

        second.source = 7;
        first.sendSchema();
        second.sendSchema();

        const QVector<Datagram> known = sourceIngest.knownSchemas();

        QVERIFY(known.size() >= 2);

        Registry registry;
        Ingest ingest(&registry);

        ingest.onDatagrams(known);

        Sender a(ingest);
        Sender b(ingest);

        b.source = 7;
        a.sendChannel(1, 1, 1);
        b.sendChannel(2, 1, 2);

        QCOMPARE(registry.deviceCount(), 2);
        QVERIFY(signalAt(registry, QStringLiteral("2A/CH/STATE")) != nullptr);
        QVERIFY(signalAt(registry, QStringLiteral("7A/CH/STATE")) != nullptr);
    }

    void knownSchemaDoesNotTouchExistingDevice()
    {
        Registry registry;
        Ingest ingest(&registry);
        Sender dev(ingest);

        dev.sendSchema();
        dev.advance(10);
        dev.sendChannel(1, 1, 5);

        const QVector<Datagram> own = ingest.knownSchemas();

        /* Схема другой прошивки того же потока, как её отдал бы другой конвейер. */
        Registry otherRegistry;
        Ingest other(&otherRegistry);
        Sender otherDev(other);

        announce(otherDev, alt::SCHEMA, "2A");

        const QVector<Datagram> foreign = other.knownSchemas();

        QVERIFY(!own.isEmpty());
        QVERIFY(!foreign.isEmpty());

        const Ingest::Totals before = ingest.totals();
        const DeviceStats stats = registry.device(0).stats;
        const quint32 hash = stats.schemaHash;

        ingest.onDatagrams(own);
        ingest.onDatagrams(foreign);

        QCOMPARE(ingest.totals().datagrams, before.datagrams);
        QCOMPARE(ingest.totals().binary, before.binary);
        QCOMPARE(ingest.totals().held, before.held);
        QCOMPARE(ingest.totals().noSchema, before.noSchema);
        QCOMPARE(ingest.totals().badSchema, before.badSchema);
        QCOMPARE(registry.deviceCount(), 1);
        QCOMPARE(registry.signalCount(), testschema::kSignalCount);
        QCOMPARE(registry.device(0).stats.schemaHash, hash);
        QCOMPARE(registry.device(0).stats.packets, stats.packets);
        QCOMPARE(registry.device(0).stats.lostPackets, stats.lostPackets);
        QCOMPARE(registry.device(0).clock.restarts(), 0u);
        QCOMPARE(registry.device(0).clock.lastPc(), dev.pc);

        /* Поток продолжает разбираться по прежней схеме. */
        dev.advance(10);
        dev.sendChannel(2, 0, 7);
        QCOMPARE(signalAt(registry, QStringLiteral("2A/CH/STATE"))->series.lastValue(), qint64(2));
        QCOMPARE(signalAt(registry, QStringLiteral("2A/CH/ADC"))->series.lastValue(), qint64(7));
        QCOMPARE(registry.device(0).stats.undecoded, quint64(0));
    }

    void registryResetAndClock()
    {
        Registry registry;
        QSignalSpy about(&registry, &Registry::aboutToReset);
        QSignalSpy done(&registry, &Registry::resetDone);

        const int device = registry.ensureDevice(QStringLiteral("1A"), QStringLiteral("test"));

        registry.defineSignal(registry.ensureGroup(device, QStringLiteral("G")), QStringLiteral("S"), ValueKind::Bool, 1,
                              nullptr);
        registry.startClock(monoNowUs() - 5 * kSec);
        QVERIFY(registry.clockRunning());
        QVERIFY(registry.now() >= 5 * kSec && registry.now() < 6 * kSec);

        registry.stopClock(7 * kSec);
        QVERIFY(!registry.clockRunning());
        QCOMPARE(registry.now(), 7 * kSec);

        const quint64 revision = registry.revision();

        registry.reset();
        QCOMPARE(about.count(), 1);
        QCOMPARE(done.count(), 1);
        QCOMPARE(registry.deviceCount(), 0);
        QCOMPARE(registry.groupCount(), 0);
        QCOMPARE(registry.signalCount(), 0);
        QCOMPARE(registry.findSignal(QStringLiteral("1A/G/S")), -1);
        QCOMPARE(registry.now(), TimeUs(0));
        QVERIFY(registry.revision() != revision);

        /* Номера после сброса раздаются заново. */
        QCOMPARE(registry.ensureDevice(QStringLiteral("2B"), QStringLiteral("test")), 0);
    }

    void historyBudgetIsSharedBetweenSignals()
    {
        Registry registry;
        const int group = registry.ensureGroup(registry.ensureDevice(QStringLiteral("1A"), QStringLiteral("test")),
                                               QStringLiteral("G"));
        const int fast = registry.defineSignal(group, QStringLiteral("FAST"), ValueKind::Unsigned, 32, nullptr);
        const int slow = registry.defineSignal(group, QStringLiteral("SLOW"), ValueKind::Unsigned, 32, nullptr);

        /* Своего предела у сигнала нет: два миллиона смен значения лежат целиком. */
        for (int i = 0; i < 2000000; i++) {
            registry.signal(fast).series.append(i, i, i, 1);
        }

        for (int i = 0; i < 100; i++) {
            registry.signal(slow).series.append(i * 20000, i * 20000, i, 1);
        }

        QCOMPARE(registry.signal(fast).series.size(), 2000000);
        QCOMPARE(registry.historySize(), quint64(2000100));
        QCOMPARE(registry.trimHistory(), quint64(0));
        QCOMPARE(registry.historyTrimmed(), quint64(0));

        /* Предел общий: режется самый большой сигнал, редкий остаётся целым. */
        registry.setHistoryBudget(1000000);

        const quint64 dropped = registry.trimHistory();

        QVERIFY(dropped > 0);
        QVERIFY(registry.historySize() <= quint64(1000000));
        QCOMPARE(registry.historySize(), quint64(2000100) - dropped);
        QCOMPARE(registry.historyTrimmed(), dropped);
        QCOMPARE(registry.signal(slow).series.size(), 100);
        QCOMPARE(registry.signal(slow).series.dropped(), quint64(0));
        QCOMPARE(registry.signal(fast).series.dropped(), dropped);

        /* Выброшено начало: конец истории на месте. */
        QCOMPARE(registry.signal(fast).series.lastValue(), qint64(1999999));
        QCOMPARE(registry.signal(fast).series.valueAt(0), qint64(dropped));

        /* Под пределом повторный вызов ничего не трогает. */
        QCOMPARE(registry.trimHistory(), quint64(0));

        /* Даже при пределе в один отсчёт у каждого сигнала остаётся последнее значение. */
        registry.setHistoryBudget(1);
        registry.trimHistory();
        QCOMPARE(registry.signal(fast).series.size(), 1);
        QCOMPARE(registry.signal(slow).series.size(), 1);
        QCOMPARE(registry.signal(slow).series.lastValue(), qint64(99));

        registry.reset();
        QCOMPARE(registry.historyTrimmed(), quint64(0));
    }
};

QTEST_GUILESS_MAIN(TestIngest)
#include "tst_ingest.moc"
