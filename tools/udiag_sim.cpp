/*
 * Имитатор устройств с диагностикой udiag.
 *
 * Шлёт на заданный адрес (UDP) или в последовательный порт (--serial, кадрами
 * байтового потока) поток от нескольких "модулей": схему раз в 2 с, полные
 * данные раз в 200 мс, события с собственным временем, счётчики, температуру,
 * строки журнала. По желанию один из модулей периодически "перезапускается":
 * молчит, затем начинает время и нумерацию сообщений с нуля.
 *
 * С ключом --file поток никуда не шлётся, а сразу пишется файлом захвата
 * (.umrec, формат UMREC2 - та же запись Recorder, что у программы) за заданное
 * число часов: так получается многочасовой захват для проверки программы на
 * больших объёмах, без ожидания в реальном времени.
 *
 * Сообщения собирает библиотека отправителя (proto/udiag) - та же, что встраивается
 * в прошивки. Схема здесь выдуманная и нужна только для проверки программы.
 */

#include "udiag/udiag.hpp"
#include "udiag/udiag_frame.hpp"

#include "unimon/io/recorder.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QSerialPort>
#include <QTimer>
#include <QUdpSocket>

#include <cmath>
#include <cstdio>
#include <functional>
#include <vector>

namespace {

enum EnumId : uint8_t {
    E_STATE,
    E_SETUP,
    E_FSM,
    E_LEVEL,
};

inline constexpr const char *const STATE_NAMES[] = {"idle", "recv_pos", "recv_neg", "tran_pos", "tran_neg"};
inline constexpr const char *const SETUP_NAMES[] = {"none", "shnt", "pos", "neg"};
inline constexpr const char *const FSM_NAMES[] = {"stop", "init", "idle", "exch", "exec", "lock"};
inline constexpr udiag::enum_value_t LEVEL_VALUES[] = {{10, "info"}, {20, "warning"}, {30, "error"}};

inline constexpr udiag::enum_desc_t ENUMS[] = {
    udiag::make_enum(STATE_NAMES),
    udiag::make_enum(SETUP_NAMES),
    udiag::make_enum(FSM_NAMES),
    udiag::make_enum(LEVEL_VALUES),
};

enum FieldId : uint16_t {
    F_STATE,
    F_SETUP,
    F_UP,
    F_UG,
    F_LP,
    F_ADC_A,
    F_FSM,
    F_FSM_LINE,
    F_RX_PACKETS,
    F_RX_ERRORS,
    F_LINK,
    F_TEMP,
    F_SERIAL,
    F_LEVEL,
    F_TEXT,
};

inline constexpr udiag::field_desc_t FIELDS[] = {
    /* K_OK, N_ON: 6 байт */
    udiag::field_enum("STATE", 0, 8, E_STATE),
    udiag::field_enum("SETUP", 8, 8, E_SETUP),
    udiag::field_bit("UP", 16),
    udiag::field_bit("UG", 17),
    udiag::field_bit("LP", 18),
    udiag::field_int("ADC_A", 32, 16).with_unit("mV").with_scale(3300.0 / 4096.0),

    /* LOGIC: 3 байта, время события - меткой времени */
    udiag::field_enum("FSM", 0, 8, E_FSM),
    udiag::field_uint("FSM_LINE", 8, 16),

    /* ETH: 10 байт */
    udiag::field_uint("RX_PACKETS", 0, 32),
    udiag::field_uint("RX_ERRORS", 32, 32),
    udiag::field_uint("LINK", 64, 16).as_hex(),

    /* ENV: 12 байт */
    udiag::field_float("TEMP", 0).with_unit("°C"),
    udiag::field_string("SERIAL", 4, 8),

    /* LOG: уровень и текст до конца записи */
    udiag::field_enum("LEVEL", 0, 8, E_LEVEL),
    udiag::field_text("TEXT", 1),
};

enum RecordId : uint8_t {
    R_K_OK,
    R_N_ON,
    R_LOGIC,
    R_ETH,
    R_ENV,
    R_LOG,
};

inline constexpr uint16_t CH_FIELDS[] = {F_STATE, F_SETUP, F_UP, F_UG, F_LP, F_ADC_A};
inline constexpr uint16_t LOGIC_FIELDS[] = {F_FSM, F_FSM_LINE};
inline constexpr uint16_t ETH_FIELDS[] = {F_RX_PACKETS, F_RX_ERRORS, F_LINK};
inline constexpr uint16_t ENV_FIELDS[] = {F_TEMP, F_SERIAL};
inline constexpr uint16_t LOG_FIELDS[] = {F_LEVEL, F_TEXT};

inline constexpr udiag::record_desc_t RECORDS[] = {
    udiag::make_record("K_OK", 6, CH_FIELDS),
    udiag::make_record("N_ON", 6, CH_FIELDS),
    udiag::make_record("LOGIC", 3, LOGIC_FIELDS),
    udiag::make_record("ETH", 10, ETH_FIELDS),
    udiag::make_record("ENV", 12, ENV_FIELDS),
    udiag::make_record("LOG", 1, LOG_FIELDS),
};

UDIAG_SCHEMA(SCHEMA, ENUMS, FIELDS, RECORDS);

/* Схему режем на мелкие части, чтобы сборка из частей тоже проверялась. */
constexpr size_t kSchemaMessage = 160;

struct Module {
    uint16_t number = 0;
    qint64 bootUs = 0; // момент "включения" по часам имитатора
    uint16_t seq = 0;
    qint64 lastSchemaUs = -1000000000;
    qint64 lastFullUs = -1000000000;
    qint64 lastDataUs = -1000000000;
    qint64 lastEventUs = 0;
    qint64 lastLogUs = 0;
    uint32_t rxPackets = 0;
    uint32_t fsm = 0;
    uint32_t logs = 0;
};

class Simulator : public QObject
{
public:
    /* Куда уходит готовое сообщение: в сокет или в файл захвата. */
    using Sink = std::function<void(const uint8_t *, size_t)>;

    Simulator(Sink sink, const int modules, const int restartSeconds, const int schemaSeconds, const int dataMs)
        : m_sink(std::move(sink)),
          m_restartUs(qint64(restartSeconds) * 1000000),
          m_schemaUs(qint64(schemaSeconds) * 1000000),
          m_dataUs(qint64(dataMs) * 1000)
    {
        for (int i = 0; i < modules; i++) {
            Module m;

            m.number = static_cast<uint16_t>(i + 1);
            /* Модули "включены" в разное время: часы у всех свои. */
            m.bootUs = -qint64(i) * 37000000 - 5000000;
            m_modules.push_back(m);
        }

        m_nextRestartUs = m_restartUs;
    }

    /* Работа в реальном времени: шаг раз в 10 мс по часам ПК. */
    void run()
    {
        m_clock.start();
        connect(&m_timer, &QTimer::timeout, this, [this] { tick(m_clock.nsecsElapsed() / 1000); });
        m_timer.setTimerType(Qt::PreciseTimer);
        m_timer.start(10);
    }

private:
    static udiag::header_t header(Module &m, const qint64 nowUs)
    {
        return {m.number, m.seq++, static_cast<uint64_t>(nowUs - m.bootUs)};
    }

    void send(const uint8_t *data, const size_t size)
    {
        m_sink(data, size);
    }

    void sendSchema(Module &m, const qint64 nowUs)
    {
        const QByteArray name = QStringLiteral("sim %1/A").arg(m.number).toUtf8();
        const size_t parts = udiag::schema_parts(SCHEMA, name.constData(), kSchemaMessage);

        for (size_t part = 0; part < parts; part++) {
            const size_t len = udiag::build_schema_message(m_buffer, kSchemaMessage, SCHEMA, header(m, nowUs),
                                                           name.constData(), part);

            send(m_buffer, len);
        }
    }

    static void fillChannel(udiag::data_writer &w, const RecordId rec, const Module &m, const qint64 tMs,
                            const int phase)
    {
        const qint64 shifted = tMs + phase * 333 + m.number * 91;

        if (!w.begin(rec)) {
            return;
        }

        w.set(F_STATE, static_cast<uint64_t>((shifted / 1300) % 5));
        w.set(F_SETUP, static_cast<uint64_t>((shifted / 4100) % 4));
        w.set(F_UP, static_cast<uint64_t>((shifted / 500) % 2));
        w.set(F_UG, static_cast<uint64_t>((shifted / 700) % 2));
        w.set(F_LP, static_cast<uint64_t>((shifted / 1100) % 2));
        w.set_int(F_ADC_A, std::lround(1500.0 * std::sin(static_cast<double>(shifted) / 800.0)));
        w.end();
    }

public:
    /* Один шаг имитации в момент now (мкс от начала работы имитатора). */
    void tick(const qint64 now)
    {
        if (m_restartUs > 0 && now >= m_nextRestartUs && !m_modules.empty()) {
            Module &m = m_modules.front();

            /* Перезапуск: 800 мс тишины, затем время и номера сообщений с нуля. */
            m = Module();
            m.number = 1;
            m.bootUs = now + 800000;
            m_nextRestartUs = now + m_restartUs;

            std::printf("module 1 restarted\n");
            std::fflush(stdout);
        }

        for (Module &m : m_modules) {
            const qint64 t = now - m.bootUs;

            if (t < 0) {
                continue;
            }

            if (now - m.lastSchemaUs >= m_schemaUs) {
                m.lastSchemaUs = now;
                sendSchema(m, now);
            }

            const qint64 tMs = t / 1000;
            const bool full = (now - m.lastFullUs >= 200000);
            const bool event = (now - m.lastEventUs >= 700000);
            const bool log = (now - m.lastLogUs >= 3100000);

            if (!full && !event && !log && now - m.lastDataUs < m_dataUs) {
                continue;
            }

            m.lastDataUs = now;

            udiag::data_writer w(SCHEMA, m_buffer, sizeof(m_buffer), header(m, now));

            fillChannel(w, R_K_OK, m, tMs, 0);
            fillChannel(w, R_N_ON, m, tMs, 1);

            if (event) {
                m.lastEventUs = now;

                /*
                 * Два события случились раньше, чем ушло сообщение, и в разное
                 * время: у каждой записи своё время, меткой времени.
                 */
                for (const qint64 ago : {7350, 2125}) {
                    m.fsm = (m.fsm + 1) % 6;

                    if (w.begin(R_LOGIC, static_cast<uint64_t>(qMax<qint64>(0, t - ago)))) {
                        w.set(F_FSM, m.fsm);
                        w.set(F_FSM_LINE, 100 + m.fsm * 12);
                        w.end();
                    }
                }
            }

            if (log) {
                m.lastLogUs = now;
                m.logs++;

                const QByteArray text =
                    QStringLiteral("событие %1 модуля %2").arg(m.logs % 4).arg(m.number).toUtf8();

                if (w.begin(R_LOG, static_cast<uint64_t>(qMax<qint64>(0, t - 500)))) {
                    w.set(F_LEVEL, 10 + 10 * (m.logs % 3));
                    w.set_string(F_TEXT, text.constData(), static_cast<size_t>(text.size()));
                    w.end();
                }
            }

            if (full) {
                m.lastFullUs = now;
                m.rxPackets += 17;

                /* Запись без времени после записей с меткой: возвращаем время отправки. */
                if (w.begin(R_ETH, static_cast<uint64_t>(t))) {
                    w.set(F_RX_PACKETS, m.rxPackets);
                    w.set(F_RX_ERRORS, m.rxPackets / 400);
                    w.set(F_LINK, 0xA500u | (m.rxPackets & 0xFFu));
                    w.end();
                }

                if (w.begin(R_ENV, static_cast<uint64_t>(t))) {
                    const QByteArray serial = QStringLiteral("SN%1").arg(m.number, 4, 10, QLatin1Char('0')).toLatin1();

                    w.set_float(F_TEMP, static_cast<float>(36.6 + 4.0 * std::sin(static_cast<double>(tMs) / 5000.0)));
                    w.set_string(F_SERIAL, serial.constData(), static_cast<size_t>(serial.size()));
                    w.end();
                }
            }

            send(m_buffer, w.size());
        }
    }

private:
    Sink m_sink;
    qint64 m_restartUs;
    qint64 m_schemaUs;
    qint64 m_dataUs;
    qint64 m_nextRestartUs = 0;

    std::vector<Module> m_modules;
    QElapsedTimer m_clock;
    QTimer m_timer;
    uint8_t m_buffer[udiag::UDP_MAX_MESSAGE] = {};
};

/* Пишет файл захвата за hours часов работы имитатора; время идёт шагами, без ожидания. */
int writeCapture(const QString &path, const double hours, const int modules, const int restart, const int schemaPeriod,
                 const int dataMs)
{
    um::Recorder recorder;
    QVector<um::Datagram> batch;
    qint64 now = 0;
    qint64 count = 0;
    QString failure;

    QObject::connect(&recorder, &um::Recorder::stateChanged,
                     [&failure](bool, const QString &, const QString &error) { failure = error; });
    recorder.start(path, 0);

    if (!recorder.isRecording()) {
        std::fprintf(stderr, "cannot write %s: %s\n", qPrintable(path), qPrintable(failure));
        return 1;
    }

    Simulator simulator(
        [&](const uint8_t *data, const size_t size) {
            um::Datagram d;

            d.pcUs = now;
            d.source = QStringLiteral("udp:12345");
            d.srcIp = 0x7f000001;
            d.srcPort = 40000;
            d.dstPort = 12345;
            d.payload = QByteArray(reinterpret_cast<const char *>(data), static_cast<int>(size));
            batch.append(d);
            count++;
        },
        modules, restart, schemaPeriod, dataMs);

    const qint64 end = static_cast<qint64>(hours * 3600e6);
    const qint64 step = qMin(10, dataMs) * 1000;

    for (now = 0; now < end; now += step) {
        simulator.tick(now);

        if (batch.size() >= 1000) {
            recorder.write(batch);
            batch.clear();
        }
    }

    recorder.write(batch);
    recorder.stop();

    if (!failure.isEmpty()) {
        std::fprintf(stderr, "cannot write %s: %s\n", qPrintable(path), qPrintable(failure));
        return 1;
    }

    std::printf("%lld datagrams, %.2f h -> %s\n", static_cast<long long>(count), hours, qPrintable(path));

    return 0;
}

/*
 * Вывод в последовательный порт: каждое сообщение обрамляется (COBS + CRC-16 + 0x00)
 * и пишется одним write(). Порт медленный, поэтому при очереди больше секунды передачи
 * новые сообщения данных пропускаются; схема не пропускается никогда.
 */
int runSerial(const QString &name, const int baud, const int modules, const int restart, const int schemaPeriod,
              const int dataMs)
{
    if (baud < 1) {
        std::fprintf(stderr, "bad baud rate\n");
        return 1;
    }

    QSerialPort port(name);

    port.setBaudRate(baud);
    port.setDataBits(QSerialPort::Data8);
    port.setParity(QSerialPort::NoParity);
    port.setStopBits(QSerialPort::OneStop);
    port.setFlowControl(QSerialPort::NoFlowControl);

    if (!port.open(QIODevice::WriteOnly)) {
        std::fprintf(stderr, "cannot open %s: %s\n", qPrintable(name), qPrintable(port.errorString()));
        return 1;
    }

    /* Секунда передачи: 10 бит на байт (старт + 8 + стоп). */
    const qint64 maxQueue = baud / 10;
    qint64 skipped = 0;
    qint64 skippedReported = 0;

    Simulator simulator(
        [&](const uint8_t *data, const size_t size) {
            /* Вид сообщения - байт 3 заголовка: 0 - схема, 1 - данные. */
            const bool isData = size > 3 && data[3] == 1;

            if (isData && port.bytesToWrite() > maxQueue) {
                skipped++;
                return;
            }

            QByteArray frame;

            frame.reserve(static_cast<int>(udiag::frame_max_size(size)));
            udiag::frame_write(data, size, [&frame](const uint8_t byte) { frame.append(static_cast<char>(byte)); });
            port.write(frame);
        },
        modules, restart, schemaPeriod, dataMs);

    /* Раз в 5 с сообщаем о пропусках, если они были. */
    QTimer report;

    QObject::connect(&report, &QTimer::timeout, [&] {
        if (skipped != skippedReported) {
            std::printf("skipped %lld data message(s) (serial queue full), %lld total\n",
                        static_cast<long long>(skipped - skippedReported), static_cast<long long>(skipped));
            std::fflush(stdout);
            skippedReported = skipped;
        }
    });
    report.start(5000);

    simulator.run();

    std::printf("sending %d module(s) to %s at %d baud\n", modules, qPrintable(name), baud);
    std::fflush(stdout);

    return QCoreApplication::exec();
}

} // namespace

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QCommandLineParser parser;

    parser.setApplicationDescription(QStringLiteral("udiag device simulator"));
    parser.addHelpOption();
    parser.addOption({QStringLiteral("host"), QStringLiteral("Destination address."), QStringLiteral("address"),
                      QStringLiteral("127.0.0.1")});
    parser.addOption({QStringLiteral("port"), QStringLiteral("Destination UDP port."), QStringLiteral("port"),
                      QStringLiteral("12345")});
    parser.addOption({QStringLiteral("modules"), QStringLiteral("Number of simulated modules."),
                      QStringLiteral("count"), QStringLiteral("3")});
    parser.addOption({QStringLiteral("restart"), QStringLiteral("Restart module 1 every N seconds (0 - never)."),
                      QStringLiteral("seconds"), QStringLiteral("0")});
    parser.addOption({QStringLiteral("schema-period"), QStringLiteral("Send the schema every N seconds."),
                      QStringLiteral("seconds"), QStringLiteral("2")});
    parser.addOption({QStringLiteral("period-ms"), QStringLiteral("Send a data message every N milliseconds."),
                      QStringLiteral("ms"), QStringLiteral("50")});
    parser.addOption({QStringLiteral("file"), QStringLiteral("Write a capture file instead of sending."),
                      QStringLiteral("path")});
    parser.addOption({QStringLiteral("hours"), QStringLiteral("Length of the capture file, hours."),
                      QStringLiteral("hours"), QStringLiteral("1")});
    parser.addOption({QStringLiteral("serial"),
                      QStringLiteral("Send framed byte stream to a serial port instead of UDP (e.g. COM7)."),
                      QStringLiteral("port")});
    parser.addOption({QStringLiteral("baud"), QStringLiteral("Serial port baud rate."), QStringLiteral("baud"),
                      QStringLiteral("115200")});
    parser.process(app);

    const QHostAddress host(parser.value(QStringLiteral("host")));
    const int port = parser.value(QStringLiteral("port")).toInt();
    const int modules = qBound(1, parser.value(QStringLiteral("modules")).toInt(), 200);
    const int restart = qMax(0, parser.value(QStringLiteral("restart")).toInt());
    const int schemaPeriod = qBound(1, parser.value(QStringLiteral("schema-period")).toInt(), 3600);
    const int dataMs = qBound(1, parser.value(QStringLiteral("period-ms")).toInt(), 10000);

    if (parser.isSet(QStringLiteral("file"))) {
        const double hours = qBound(0.001, parser.value(QStringLiteral("hours")).toDouble(), 1000.0);

        return writeCapture(parser.value(QStringLiteral("file")), hours, modules, restart, schemaPeriod, dataMs);
    }

    if (host.isNull() || port < 1 || port > 65535) {
        std::fprintf(stderr, "bad host or port\n");
        return 1;
    }

    if (parser.isSet(QStringLiteral("serial"))) {
        return runSerial(parser.value(QStringLiteral("serial")), parser.value(QStringLiteral("baud")).toInt(), modules,
                         restart, schemaPeriod, dataMs);
    }

    QUdpSocket socket;
    Simulator simulator(
        [&](const uint8_t *data, const size_t size) {
            socket.writeDatagram(reinterpret_cast<const char *>(data), static_cast<qint64>(size), host,
                                 static_cast<quint16>(port));
        },
        modules, restart, schemaPeriod, dataMs);

    simulator.run();

    std::printf("sending %d module(s) to %s:%d\n", modules, qPrintable(host.toString()), port);
    std::fflush(stdout);

    return QCoreApplication::exec();
}
