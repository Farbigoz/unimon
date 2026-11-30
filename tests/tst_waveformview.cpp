/* Поведение экрана диаграмм: лучи, слежение, масштаб, курсоры, шкала, полоса прокрутки. Отрисовка сверяется только в нескольких местах. */

#include "testschema.h"

#include "unimon/app/plottab.h"
#include "unimon/app/waveformview.h"
#include "unimon/core/ingest.h"
#include "unimon/core/timeformat.h"

#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFocusEvent>
#include <QFontMetrics>
#include <QImage>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QPushButton>
#include <QScrollBar>
#include <QSignalSpy>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QToolTip>
#include <QWheelEvent>
#include <QClipboard>
#include <QtTest>

#include <cmath>
#include <limits>
#include <memory>

using namespace um;

namespace {

constexpr int kNameWidth = 280; // ширина колонки имён: левее - имена, правее - график
constexpr int kRuler = 28;

/* Часы захвата идут с нулевым началом: now() совпадает с monoNowUs(), как метки отсчётов в тестах. */
struct ClockedRegistry : Registry {
    ClockedRegistry() { startClock(0); }
};

/* Сигнал в реестре напрямую, без потока данных: путь "устройство/группа/имя". */
void define(Registry &registry, const QString &device, const QString &group, const QStringList &names)
{
    const int d = registry.ensureDevice(device, QStringLiteral("test"));
    const int g = registry.ensureGroup(d, group);

    for (const QString &name : names) {
        registry.defineSignal(g, name, ValueKind::Unsigned, 8, nullptr);
    }
}

/* Устройство 2A из тестовой схемы: его время идёт вровень с часами ПК, отсчёт - в микросекундах. */
struct Device {
    Ingest &ingest;
    uint16_t source = 2;
    uint16_t seq = 0;
    uint64_t bootUs = 5000000;
    TimeUs bootPc = monoNowUs();

    explicit Device(Ingest &target) : ingest(target) {}

    uint64_t timeUs() const { return bootUs + static_cast<uint64_t>(monoNowUs() - bootPc); }

    void deliver(const testschema::Bytes &bytes) { ingest.onDatagrams({testschema::datagram(bytes, monoNowUs())}); }

    void sendSchema()
    {
        for (const testschema::Bytes &m : testschema::schemaMessages(source, seq, timeUs())) {
            deliver(m);
        }
    }

    void sendChannel(const uint64_t state, const uint64_t up, const int adc)
    {
        deliver(testschema::channelMessage(source, seq++, timeUs(), state, up, adc));
    }
};

/* Движение мыши событием напрямую: QTest::mouseMove на Windows подставляет настоящее положение указателя. */
void sendMove(QWidget &widget, const QPoint &pos, const Qt::MouseButtons buttons,
              const Qt::KeyboardModifiers modifiers = Qt::NoModifier)
{
    QMouseEvent move(QEvent::MouseMove, QPointF(pos), QPointF(widget.mapToGlobal(pos)), Qt::NoButton, buttons,
                     modifiers);

    QApplication::sendEvent(&widget, &move);
}

/*
 * Ожидание без событий ввода: таймеры и перерисовка идут, а события настоящей мыши
 * остаются в очереди. Если указатель оказался над окном теста, система присылает
 * движение без нажатой кнопки, и виджет честно решает, что отпускание досталось не
 * ему, - перетаскивание, начатое тестом, кончается посреди ожидания.
 */
void waitWithoutInput(const int ms)
{
    QElapsedTimer timer;

    timer.start();

    while (timer.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
        QThread::msleep(2);
    }
}

/*
 * Ожидание условия без событий ввода (как waitWithoutInput). Таймер виджета под
 * нагрузкой (параллельная сборка) тикает реже обещанного, поэтому ждём результата,
 * а не срока; срок - только предел, после которого проверка честно падает.
 */
template <typename Condition>
bool waitWithoutInputUntil(Condition condition, const int timeoutMs = 10000)
{
    QElapsedTimer timer;

    timer.start();

    while (!condition()) {
        if (timer.elapsed() > timeoutMs) {
            return false;
        }

        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
        QThread::msleep(2);
    }

    return true;
}

/*
 * Щит от настоящего ввода. События настоящей мыши и клавиатуры приходят виджету
 * как "спонтанные"; в тестах со щитом нажатия и движения шлются напрямую
 * (sendPress, sendMove, sendKey - не спонтанные), а спонтанные виджету не
 * достаются вовсе, где бы их ни доставил цикл событий: при показе окна, в qWait,
 * между шагами теста. Потеря фокуса тоже не доходит: окно теста может потерять
 * активность, если пользователь в это время работает в другой программе, и
 * виджет честно отменил бы начатое тестом перетаскивание.
 */
class InputShield : public QObject
{
public:
    explicit InputShield(QWidget *widget) : m_widget(widget) { widget->installEventFilter(this); }
    ~InputShield() override { m_widget->removeEventFilter(this); }

protected:
    bool eventFilter(QObject *, QEvent *event) override
    {
        switch (event->type()) {
        case QEvent::MouseMove:
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonRelease:
        case QEvent::MouseButtonDblClick:
        case QEvent::Wheel:
        case QEvent::KeyPress:
        case QEvent::KeyRelease:
        case QEvent::Enter:
        case QEvent::Leave:
        case QEvent::ContextMenu:
            return event->spontaneous();
        case QEvent::FocusOut:
            return true;
        default:
            return false;
        }
    }

private:
    QWidget *m_widget;
};

/* Нажатие, отпускание и двойной щелчок событием напрямую (не спонтанным): проходят сквозь InputShield. */
void sendMouse(QWidget &widget, const QEvent::Type type, const QPoint &pos, const Qt::MouseButton button,
               const Qt::KeyboardModifiers modifiers = Qt::NoModifier)
{
    const Qt::MouseButtons buttons = (type == QEvent::MouseButtonRelease) ? Qt::MouseButtons() : Qt::MouseButtons(button);
    QMouseEvent event(type, QPointF(pos), QPointF(widget.mapToGlobal(pos)), button, buttons, modifiers);

    QApplication::sendEvent(&widget, &event);
}

void sendPress(QWidget &widget, const QPoint &pos, const Qt::MouseButton button = Qt::LeftButton,
               const Qt::KeyboardModifiers modifiers = Qt::NoModifier)
{
    sendMouse(widget, QEvent::MouseButtonPress, pos, button, modifiers);
}

void sendRelease(QWidget &widget, const QPoint &pos, const Qt::MouseButton button = Qt::LeftButton,
                 const Qt::KeyboardModifiers modifiers = Qt::NoModifier)
{
    sendMouse(widget, QEvent::MouseButtonRelease, pos, button, modifiers);
}

void sendKey(QWidget &widget, const int key, const Qt::KeyboardModifiers modifiers = Qt::NoModifier)
{
    QKeyEvent press(QEvent::KeyPress, key, modifiers);
    QKeyEvent release(QEvent::KeyRelease, key, modifiers);

    QApplication::sendEvent(&widget, &press);
    QApplication::sendEvent(&widget, &release);
}

/*
 * Отвечает на ближайший модальный запрос текста (QInputDialog): вписывает text и
 * нажимает OK. Вызывается до действия, которое откроет запрос: тот крутит свой цикл событий.
 */
void answerInputDialog(const QString &text)
{
    auto *timer = new QTimer;
    auto *tries = new int(0);

    timer->setInterval(10);
    QObject::connect(timer, &QTimer::timeout, [timer, tries, text] {
        auto *dialog = qobject_cast<QInputDialog *>(QApplication::activeModalWidget());

        if (dialog) {
            dialog->setTextValue(text);
            dialog->accept();
        }

        if (dialog || ++*tries > 300) {
            timer->stop();
            timer->deleteLater();
            delete tries;
        }
    });
    timer->start();
}

/* Выбирает в ближайшем всплывающем меню пункт, начинающийся с text. */
void chooseMenuItem(const QString &text)
{
    auto *timer = new QTimer;
    auto *tries = new int(0);

    timer->setInterval(10);
    QObject::connect(timer, &QTimer::timeout, [timer, tries, text] {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        bool done = false;

        if (menu) {
            const QList<QAction *> actions = menu->actions();

            for (QAction *action : actions) {
                if (action->text().startsWith(text)) {
                    menu->close();
                    action->trigger();
                    break;
                }
            }

            done = true;
        }

        if (done || ++*tries > 300) {
            timer->stop();
            timer->deleteLater();
            delete tries;
        }
    });
    timer->start();
}

/* Снимок для глаз: с UNIMON_TEST_SHOTS=<каталог> тесты сохраняют картинки туда. */
void saveShot(QWidget &widget, const QString &name)
{
    const QString shots = qEnvironmentVariable("UNIMON_TEST_SHOTS");

    if (!shots.isEmpty()) {
        QDir().mkpath(shots);
        widget.grab().save(QDir(shots).filePath(name + QStringLiteral(".png")));
    }
}

/*
 * Цена деления так, как её должна написать надпись масштаба. Шаги шкалы круглые,
 * поэтому единица - самая крупная, в которой шаг выходит целым.
 */
QString stepText(const TimeUs step)
{
    const TimeUs hour = TimeUs(3600) * 1000000;

    if (step % hour == 0) {
        return QStringLiteral("%1 ч").arg(step / hour);
    }

    if (step % 60000000 == 0) {
        return QStringLiteral("%1 мин").arg(step / 60000000);
    }

    if (step % 1000000 == 0) {
        return QStringLiteral("%1 с").arg(step / 1000000);
    }

    if (step % 1000 == 0) {
        return QStringLiteral("%1 мс").arg(step / 1000);
    }

    return QStringLiteral("%1 мкс").arg(step);
}

/* Середина имени луча row по вертикали, при лучах обычной высоты и без прокрутки. */
int nameY(const int row, const int offset = 10)
{
    return kRuler + row * 28 + offset;
}

/* Вертикальная полоса прокрутки лучей и полоса по времени. */
QScrollBar *rowScrollBar(WaveformView &view)
{
    const QList<QScrollBar *> bars = view.findChildren<QScrollBar *>();

    for (QScrollBar *bar : bars) {
        if (bar->orientation() == Qt::Vertical) {
            return bar;
        }
    }

    return nullptr;
}

QScrollBar *timeScrollBar(WaveformView &view)
{
    return view.findChild<QScrollBar *>(QStringLiteral("timeScroll"));
}

int plotWidth(WaveformView &view)
{
    return view.width() - kNameWidth - rowScrollBar(view)->width();
}

/* Время под пикселем x при текущем окне. */
TimeUs timeAtX(WaveformView &view, const int x)
{
    return view.viewStart()
           + static_cast<TimeUs>(std::llround(static_cast<double>(x - kNameWidth) * static_cast<double>(view.viewSpan())
                                              / plotWidth(view)));
}

/* Часы стоят на now: ничего не зависит от задержек. */
struct StoppedRegistry : Registry {
    explicit StoppedRegistry(const TimeUs now)
    {
        startClock(0);
        stopClock(now);
    }
};

/* Устройство с одним сегментом приёма [1 с, 9 с] и сигналами с заданными значениями на 2 с и 5 с. */
struct Fixture {
    StoppedRegistry registry{20000000};
    int group = 0;
    quint32 generation = 0;

    Fixture()
    {
        const int d = registry.ensureDevice(QStringLiteral("T"), QStringLiteral("test"));

        group = registry.ensureGroup(d, QStringLiteral("G"));

        for (int k = 1; k <= 9; k++) {
            generation = registry.device(d).clock.feed(TimeUs(k) * 1000000, TimeUs(k) * 1000000).generation;
        }
    }

    /* Сигнал с отсчётами на 2 с и 5 с; kind - Enum со словарём или другое. */
    void add(const QString &name, const ValueKind kind, const qint64 first, const qint64 second)
    {
        auto dict = std::make_shared<EnumDict>();

        dict->names = {{0, QStringLiteral("WWW")}, {1, QStringLiteral("WWW")}, {2, QStringLiteral("WWW")}, {3, QStringLiteral("WWW")}};

        const int id = registry.defineSignal(group, name, kind, 8, kind == ValueKind::Enum ? EnumDictPtr(dict) : nullptr);
        SignalSeries &series = registry.signal(id).series;

        series.append(2000000, 2000, first, generation);
        series.append(5000000, 5000, second, generation);
    }

    /* Сигнал по описанию: отсчёты - время (секунды) и сохранённое значение. */
    int addDesc(const QString &name, const SignalDesc &desc, const QVector<QPair<double, qint64>> &samples)
    {
        const int id = registry.defineSignal(group, name, desc);
        SignalSeries &series = registry.signal(id).series;

        for (const auto &sample : samples) {
            const TimeUs t = static_cast<TimeUs>(std::llround(sample.first * 1e6));

            series.append(t, t, sample.second, generation);
        }

        return id;
    }

    /*
     * Сигнал другого устройства (путь "<device>/G/<name>") с тем же сегментом приёма
     * [1 с, 9 с]: целое без знака, отсчёты - время (секунды) и значение.
     */
    int addOn(const QString &device, const QString &name, const QVector<QPair<double, qint64>> &samples)
    {
        const int d = registry.ensureDevice(device, QStringLiteral("test"));
        const int g = registry.ensureGroup(d, QStringLiteral("G"));

        if (!generations.contains(device)) {
            for (int k = 1; k <= 9; k++) {
                generations[device] = registry.device(d).clock.feed(TimeUs(k) * 1000000, TimeUs(k) * 1000000).generation;
            }
        }

        const int id = registry.defineSignal(g, name, ValueKind::Unsigned, 16, nullptr);
        SignalSeries &series = registry.signal(id).series;

        for (const auto &sample : samples) {
            const TimeUs t = static_cast<TimeUs>(std::llround(sample.first * 1e6));

            series.append(t, t, sample.second, generations[device]);
        }

        return id;
    }

    QHash<QString, quint32> generations;

    /* Сигнал вида Text: отсчёты - время (секунды) и строка. */
    int addText(const QString &name, const QVector<QPair<double, QString>> &samples)
    {
        SignalDesc desc;

        desc.kind = ValueKind::Text;

        const int id = registry.defineSignal(group, name, desc);
        SignalInfo &signal = registry.signal(id);

        for (const auto &sample : samples) {
            const TimeUs t = static_cast<TimeUs>(std::llround(sample.first * 1e6));

            signal.series.append(t, t, signal.texts->intern(sample.second), generation);
        }

        return id;
    }
};

} // namespace

class TestWaveformView : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase() { registerDatagramTypes(); }

    void tracesAreAddedOnceAndResolveLater()
    {
        ClockedRegistry registry;
        Ingest ingest(&registry);
        Device dev(ingest);
        WaveformView view(&registry);
        QSignalSpy changed(&view, &WaveformView::tracesChanged);

        /* Сигнала ещё нет: луч ждёт. */
        view.addSignals({QStringLiteral("2A/CH/STATE"), QStringLiteral("2A/CH/UP")});
        QCOMPARE(view.traceCount(), 2);
        QVERIFY(!view.traceResolved(0));

        dev.sendSchema();
        QVERIFY(view.traceResolved(0));
        QVERIFY(view.traceResolved(1));

        /* Повтор не дублируется, новый встаёт перед указанной строкой. */
        view.addSignals({QStringLiteral("2A/CH/UP"), QStringLiteral("2A/CH/ADC")}, 1);
        QCOMPARE(view.tracePaths(),
                 QStringList({QStringLiteral("2A/CH/STATE"), QStringLiteral("2A/CH/ADC"), QStringLiteral("2A/CH/UP")}));
        QVERIFY(view.traceResolved(1));

        view.addSignals({QStringLiteral("2A/CH/UP")});
        QCOMPARE(changed.count(), 2);

        view.removeTrace(0);
        QCOMPARE(view.tracePaths(), QStringList({QStringLiteral("2A/CH/ADC"), QStringLiteral("2A/CH/UP")}));

        view.clearTraces();
        QCOMPARE(view.traceCount(), 0);
    }

    void zoomKeepsRightEdgeWhileFollowing()
    {
        ClockedRegistry registry;

        /* Захват идёт давно: окно слежения не упирается в ноль. */
        registry.startClock(monoNowUs() - 60000000);

        WaveformView view(&registry);

        view.resize(1000, 400);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        QVERIFY(view.follow());

        const TimeUs span = view.viewSpan();

        view.zoomBy(0.5);
        QCOMPARE(view.viewSpan(), span / 2);
        QVERIFY(view.follow());

        /* Правый край стоит на текущем моменте. */
        QTest::qWait(100);

        const TimeUs edge = view.viewStart() + view.viewSpan();

        QVERIFY(qAbs(registry.now() - edge) < 200000);
    }

    void zoomWithoutFollowKeepsCentre()
    {
        ClockedRegistry registry;
        WaveformView view(&registry);

        view.resize(1000, 400);
        view.setView(10000000, 4000000);
        QVERIFY(!view.follow());

        view.zoomBy(0.5);
        QCOMPARE(view.viewSpan(), TimeUs(2000000));
        QCOMPARE(view.viewStart(), TimeUs(11000000));

        view.zoomBy(4.0);
        QCOMPARE(view.viewSpan(), TimeUs(8000000));
        QCOMPARE(view.viewStart(), TimeUs(8000000));
    }

    void draggingPansAndStopsFollowing()
    {
        ClockedRegistry registry;

        /* Захват идёт давно: окно слежения не упирается в ноль. */
        registry.startClock(monoNowUs() - 60000000);

        WaveformView view(&registry);
        QSignalSpy followChanged(&view, &WaveformView::followChanged);

        /*
         * Щит до показа окна: настоящая мышь над окном теста и потеря фокуса окном
         * (пользователь работает в другой программе) отменяли сдвиг, начатый тестом,
         * где бы цикл событий их ни доставил - при показе окна, в ожидании, в qWait.
         * Нажатие и отпускание поэтому тоже шлются напрямую, мимо щита.
         */
        InputShield shield(&view);

        view.resize(kNameWidth + 1000 + 40, 400);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QTest::qWait(100);

        const TimeUs start = view.viewStart();
        const QPoint from(kNameWidth + 500, 200);

        /* Движение шлём событием напрямую: QTest::mouseMove на Windows подставляет настоящее положение указателя. */
        const auto moveTo = [&view](const QPoint &pos) { sendMove(view, pos, Qt::LeftButton); };

        sendPress(view, from);

        /* Кнопку держат, не двигая: слежение ещё идёт, окно едет дальше. Настоящая мышь сюда не вмешивается. */
        waitWithoutInput(300);
        QVERIFY(view.follow());
        QVERIFY(view.viewStart() - start > 200000);

        /* Сдвиг начинается с места, где указатель тронулся: окно не прыгает назад на время удержания. */
        moveTo(from + QPoint(10, 0));
        QVERIFY(!view.follow());
        QCOMPARE(followChanged.count(), 1);

        const TimeUs grabbed = view.viewStart();

        QVERIFY(grabbed - start > 200000);

        const QPoint to = from + QPoint(110, 0);

        moveTo(to);
        sendRelease(view, to);

        /* Картинку потянули вправо на 100 пикселей: окно ушло в прошлое примерно на десятую часть ширины графика. */
        const TimeUs moved = grabbed - view.viewStart();

        QVERIFY2(moved > view.viewSpan() / 12 && moved < view.viewSpan() / 8, qPrintable(QString::number(moved)));

        /* Без слежения окно стоит на месте. */
        const TimeUs frozen = view.viewStart();

        QTest::qWait(150);
        QCOMPARE(view.viewStart(), frozen);

        view.setFollow(true);
        QTest::qWait(100);
        QVERIFY(view.viewStart() > frozen);
    }

    void rightClicksPlaceCursors()
    {
        ClockedRegistry registry;
        Ingest ingest(&registry);
        Device dev(ingest);
        WaveformView view(&registry);
        QSignalSpy status(&view, &WaveformView::statusChanged);

        dev.sendSchema();
        view.addSignals({QStringLiteral("2A/CH/STATE")});
        view.resize(kNameWidth + 1000 + 40, 400);
        view.setView(0, 10000000);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        /* Alt отключает примагничивание: курсор встаёт ровно под указателем. */
        QTest::mouseClick(&view, Qt::MiddleButton, Qt::AltModifier, QPoint(kNameWidth + 200, 200));
        QVERIFY(!status.isEmpty());
        QVERIFY(status.last()[0].toString().contains(QStringLiteral("X1 = ")));
        QVERIFY(!status.last()[0].toString().contains(QStringLiteral("X2")));

        QTest::mouseClick(&view, Qt::MiddleButton, Qt::AltModifier, QPoint(kNameWidth + 700, 200));

        const QString text = status.last()[0].toString();

        QVERIFY2(text.contains(QStringLiteral("X2 = ")), qPrintable(text));
        QVERIFY2(text.contains(QStringLiteral("ΔT = ")), qPrintable(text));

        /* Между курсорами половина графика шириной в 10 с. */
        QVERIFY2(text.contains(QStringLiteral(" с")), qPrintable(text));
        QVERIFY2(text.contains(QStringLiteral("Гц")), qPrintable(text));

        view.clearCursors();
        QVERIFY(!status.last()[0].toString().contains(QStringLiteral("X1")));
    }

    void cursorSnapsToValueChange()
    {
        ClockedRegistry registry;
        Ingest ingest(&registry);
        Device dev(ingest);
        WaveformView view(&registry);
        QSignalSpy status(&view, &WaveformView::statusChanged);

        dev.sendSchema();
        dev.sendChannel(1, 0, 0);
        QTest::qWait(300);
        dev.sendChannel(2, 0, 0);
        QTest::qWait(50);
        dev.sendChannel(2, 0, 0);

        const SignalSeries &series = registry.signal(registry.findSignal(QStringLiteral("2A/CH/STATE"))).series;

        QCOMPARE(series.size(), 2);

        const TimeUs edge = series.pcAt(1);

        view.addSignals({QStringLiteral("2A/CH/STATE")});
        view.setTimeMode(TimeMode::Pc);
        view.resize(kNameWidth + 1000 + 40, 400);

        /* 1 мс на пиксель; смена значения стоит в 500 пикселях от левого края графика. */
        view.setView(edge - 500000, 1000000);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        /* Где на экране стоит смена значения: середина графика. */
        const int plotWidth = view.width() - kNameWidth - view.findChild<QScrollBar *>()->width();
        const int edgeX = kNameWidth + plotWidth / 2;

        /* Щелчок в трёх пикселях от смены значения: курсор встаёт точно на неё. */
        TimeUs cursor = 0;

        QVERIFY(!view.cursor(0));
        QTest::mouseClick(&view, Qt::MiddleButton, Qt::NoModifier, QPoint(edgeX + 3, 200));
        QVERIFY(view.cursor(0, &cursor));
        QCOMPARE(cursor, edge);
        QVERIFY(!view.cursor(1));

        /* С Alt курсор остаётся под указателем. */
        view.clearCursors();
        QTest::mouseClick(&view, Qt::MiddleButton, Qt::AltModifier, QPoint(edgeX + 3, 200));
        QVERIFY(view.cursor(0, &cursor));
        QVERIFY(cursor != edge);
        QVERIFY(qAbs(cursor - edge) < 20000);

        /* Далеко от смены значения примагничивания нет. */
        view.clearCursors();
        QTest::mouseClick(&view, Qt::MiddleButton, Qt::NoModifier, QPoint(edgeX - 200, 200));
        QVERIFY(view.cursor(0, &cursor));
        QVERIFY(edge - cursor > 150000);

        QVERIFY(!status.isEmpty());
    }

    void timeModeSwitchKeepsView()
    {
        ClockedRegistry registry;
        WaveformView view(&registry);

        view.setView(5000000, 2000000);
        view.setTimeMode(TimeMode::Pc);
        QCOMPARE(view.timeMode(), TimeMode::Pc);
        QCOMPARE(view.viewStart(), TimeUs(5000000));
        QCOMPARE(view.viewSpan(), TimeUs(2000000));

        view.setTimeMode(TimeMode::Device);
        QCOMPARE(view.viewStart(), TimeUs(5000000));
    }

    void deleteRemovesSelectedTrace()
    {
        ClockedRegistry registry;
        WaveformView view(&registry);

        view.addSignals({QStringLiteral("a/b/c"), QStringLiteral("a/b/d"), QStringLiteral("a/b/e")});
        view.resize(kNameWidth + 600, 400);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        /* Щелчок по имени второго луча выбирает его. */
        QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, QPoint(40, kRuler + 28 + 10));
        QCOMPARE(view.selectedTrace(), 1);

        QTest::keyClick(&view, Qt::Key_Delete);
        QCOMPARE(view.tracePaths(), QStringList({QStringLiteral("a/b/c"), QStringLiteral("a/b/e")}));
    }

    void selectionFollowsItsTrace()
    {
        ClockedRegistry registry;
        WaveformView view(&registry);

        view.addSignals({QStringLiteral("a/b/c"), QStringLiteral("a/b/d"), QStringLiteral("a/b/e")});
        view.resize(kNameWidth + 600, 400);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, QPoint(40, kRuler + 28 + 10));
        QCOMPARE(view.selectedTrace(), 1);

        /* Новый луч встал выше выбранного: выбран по-прежнему тот же сигнал. */
        view.addSignals({QStringLiteral("a/b/x")}, 0);
        QCOMPARE(view.selectedTrace(), 2);
        QCOMPARE(view.tracePaths()[view.selectedTrace()], QStringLiteral("a/b/d"));

        view.removeTrace(0);
        QCOMPARE(view.selectedTrace(), 1);
        QCOMPARE(view.tracePaths()[view.selectedTrace()], QStringLiteral("a/b/d"));

        /* Луч ниже выбранного на выбор не влияет. */
        view.removeTrace(2);
        QCOMPARE(view.selectedTrace(), 1);

        /* Убрали сам выбранный: выбран занявший его место, а с последнего выбор уходит на предыдущий. */
        view.addSignals({QStringLiteral("a/b/e")});
        view.removeTrace(1);
        QCOMPARE(view.tracePaths()[view.selectedTrace()], QStringLiteral("a/b/e"));
        view.removeTrace(1);
        QCOMPARE(view.selectedTrace(), 0);
        view.removeTrace(0);
        QCOMPARE(view.selectedTrace(), -1);
    }

    void traceStyleChangesRowLayout()
    {
        ClockedRegistry registry;
        WaveformView view(&registry);

        view.addSignals({QStringLiteral("a/b/c"), QStringLiteral("a/b/d")});
        view.resize(kNameWidth + 600, 400);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        QCOMPARE(view.traceStyle(0), TraceStyle::Auto);
        view.setTraceStyle(0, TraceStyle::Analog);
        QCOMPARE(view.traceStyle(0), TraceStyle::Analog);

        /* Кривая выше обычного луча: второй луч съехал вниз, на прежнем месте теперь первый. */
        QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, QPoint(40, kRuler + 28 + 10));
        QCOMPARE(view.selectedTrace(), 0);
    }

    void followStartsFromZero()
    {
        Registry registry;

        /* Захват только начался: окно стоит на [0, ширина]. */
        registry.startClock(monoNowUs());

        WaveformView early(&registry);

        QCOMPARE(early.viewStart(), TimeUs(0));

        /* Часы встали на 5 с: окно в 2 с упирается в правый край, в 10 с - в ноль. */
        registry.stopClock(5000000);

        WaveformView view(&registry);

        QCOMPARE(view.viewSpan(), TimeUs(10000000));
        QCOMPARE(view.viewStart(), TimeUs(0));

        view.setViewSpan(2000000);
        QCOMPARE(view.viewStart(), TimeUs(3000000));

        view.setViewSpan(10000000);
        QCOMPARE(view.viewStart(), TimeUs(0));

        view.zoomBy(0.2);
        QCOMPARE(view.viewStart(), TimeUs(3000000));
    }

    void followTurnedOnAlignsWindow()
    {
        Registry registry;

        registry.startClock(0);
        registry.stopClock(5000000);

        WaveformView view(&registry);

        view.setView(100, 2000000);
        QVERIFY(!view.follow());

        view.setFollow(true);
        QCOMPARE(view.viewStart(), TimeUs(3000000));
    }

    void registryResetKeepsTracesAndWaitsForSignals()
    {
        ClockedRegistry registry;
        WaveformView view(&registry);
        QSignalSpy traces(&view, &WaveformView::tracesChanged);
        QSignalSpy follow(&view, &WaveformView::followChanged);
        const QStringList paths = {QStringLiteral("2A/CH/STATE"), QStringLiteral("2A/CH/UP")};

        define(registry, QStringLiteral("2A"), QStringLiteral("CH"), {QStringLiteral("STATE"), QStringLiteral("UP")});
        view.addSignals(paths);
        view.setTraceStyle(1, TraceStyle::Bit);
        traces.clear();

        view.resize(kNameWidth + 600, 400);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        QVERIFY(view.traceResolved(0));
        QVERIFY(view.traceResolved(1));

        view.setView(1000, 2000000);
        view.setTimeMode(TimeMode::Pc);
        QTest::mouseClick(&view, Qt::MiddleButton, Qt::AltModifier, QPoint(kNameWidth + 200, 200));
        QVERIFY(view.cursor(0));
        QVERIFY(!view.follow());
        follow.clear();

        const int color = view.traceColor(1);

        registry.reset();

        QCOMPARE(view.tracePaths(), paths);
        QCOMPARE(view.traceStyle(1), TraceStyle::Bit);
        QCOMPARE(view.traceColor(1), color);
        QVERIFY(!view.traceResolved(0));
        QVERIFY(!view.traceResolved(1));
        QVERIFY(!view.cursor(0));
        QVERIFY(!view.cursor(1));
        QVERIFY(view.follow());
        QCOMPARE(follow.count(), 1);
        QCOMPARE(traces.count(), 0);

        /* Между сбросом и привязкой отрисовка и "показать всё" в реестр по старым номерам не лезут. */
        view.grab();
        view.fitAll();
        QTest::mouseClick(&view, Qt::MiddleButton, Qt::NoModifier, QPoint(kNameWidth + 300, 100));
        view.grab();

        define(registry, QStringLiteral("2A"), QStringLiteral("CH"), {QStringLiteral("STATE"), QStringLiteral("UP")});
        QVERIFY(view.traceResolved(0));
        QVERIFY(view.traceResolved(1));
        QCOMPARE(traces.count(), 0);
        view.grab();
    }

    void traceConfigsRoundTrip()
    {
        ClockedRegistry registry;
        WaveformView view(&registry);
        QSignalSpy changed(&view, &WaveformView::tracesChanged);
        QVector<TraceConfig> configs;

        configs.append({QStringLiteral("a/b/c"), TraceStyle::Analog, 5, QString()});
        configs.append({QStringLiteral("a/b/d"), TraceStyle::Bit, 2, QString()});
        configs.append({QStringLiteral("a/b/e"), TraceStyle::State, 0, QString()});

        view.setTraceConfigs(configs);
        QCOMPARE(view.traceConfigs(), configs);
        QCOMPARE(changed.count(), 1);

        /* Пустые и повторные пути пропускаются; цвет < 0 - следующий свободный, после самого большого. */
        QVector<TraceConfig> messy;

        messy.append({QStringLiteral("x/y/1"), TraceStyle::Auto, 3, QString()});
        messy.append({QString(), TraceStyle::Bit, 9, QString()});
        messy.append({QStringLiteral("x/y/2"), TraceStyle::Auto, -1, QString()});
        messy.append({QStringLiteral("x/y/1"), TraceStyle::Bit, 7, QString()});
        messy.append({QStringLiteral("x/y/3"), TraceStyle::State, -1, QString()});

        view.setTraceConfigs(messy);
        QCOMPARE(changed.count(), 2);
        QCOMPARE(view.tracePaths(), QStringList({QStringLiteral("x/y/1"), QStringLiteral("x/y/2"), QStringLiteral("x/y/3")}));
        QCOMPARE(view.traceStyle(0), TraceStyle::Auto);
        QCOMPARE(view.traceColor(0), 3);
        QCOMPARE(view.traceColor(1), 4);
        QCOMPARE(view.traceColor(2), 5);

        /* Счётчик цветов больше любого использованного. */
        view.addSignals({QStringLiteral("x/y/4")});
        QCOMPARE(view.traceColor(3), 6);

        /* Выбор сбрасывается, лучи привязываются к уже существующим сигналам. */
        define(registry, QStringLiteral("x"), QStringLiteral("y"), {QStringLiteral("1")});
        view.resize(kNameWidth + 600, 400);
        QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, QPoint(40, kRuler + 10));
        QCOMPARE(view.selectedTrace(), 0);

        view.setTraceConfigs(messy);
        QCOMPARE(view.selectedTrace(), -1);
        QVERIFY(view.traceResolved(0));
        QVERIFY(!view.traceResolved(1));

        /* Пусто в пусто: ничего не изменилось. */
        view.setTraceConfigs({});
        QCOMPARE(view.traceCount(), 0);
        QCOMPARE(changed.count(), 5);

        view.setTraceConfigs({});
        view.setTraceConfigs({TraceConfig{QString(), TraceStyle::Auto, 0, QString()}});
        QCOMPARE(changed.count(), 5);
    }

    void removeSignalByPath()
    {
        ClockedRegistry registry;
        WaveformView view(&registry);
        QSignalSpy changed(&view, &WaveformView::tracesChanged);

        view.addSignals({QStringLiteral("a/b/c"), QStringLiteral("a/b/d")});
        changed.clear();

        view.removeSignal(QStringLiteral("a/b/zzz"));
        QCOMPARE(view.traceCount(), 2);
        QCOMPARE(changed.count(), 0);

        view.removeSignal(QStringLiteral("a/b/c"));
        QCOMPARE(view.tracePaths(), QStringList({QStringLiteral("a/b/d")}));
        QCOMPARE(changed.count(), 1);
    }

    void viewSpanKeepsFollowMode()
    {
        Registry registry;

        registry.startClock(0);
        registry.stopClock(20000000);

        WaveformView view(&registry);

        /* Слежение: правый край на "сейчас". */
        view.setViewSpan(4000000);
        QVERIFY(view.follow());
        QCOMPARE(view.viewSpan(), TimeUs(4000000));
        QCOMPARE(view.viewStart(), TimeUs(16000000));

        /* Без слежения начало окна остаётся на месте. */
        view.setView(1000000, 3000000);
        view.setViewSpan(6000000);
        QVERIFY(!view.follow());
        QCOMPARE(view.viewStart(), TimeUs(1000000));
        QCOMPARE(view.viewSpan(), TimeUs(6000000));

        /* Пределы те же, что у масштабирования. */
        view.setViewSpan(1);
        QVERIFY(view.viewSpan() > 1);
        view.setViewSpan(std::numeric_limits<TimeUs>::max());
        QVERIFY(view.viewSpan() < std::numeric_limits<TimeUs>::max());
    }

    void fitAllWithoutDataShowsWholeCapture()
    {
        Registry registry;

        WaveformView view(&registry);

        /* Захвата ещё нет: окно не трогаем. */
        view.setView(123, 456000);
        view.fitAll();
        QCOMPARE(view.viewStart(), TimeUs(123));
        QCOMPARE(view.viewSpan(), TimeUs(456000));

        /* Луч есть, данных нет, захват идёт до 10 с: окно от нуля до "сейчас" с полями. */
        registry.startClock(0);
        registry.stopClock(10000000);
        view.addSignals({QStringLiteral("a/b/c")});
        view.fitAll();
        QVERIFY(!view.follow());
        QCOMPARE(view.viewStart(), TimeUs(-200000));
        QCOMPARE(view.viewSpan(), TimeUs(10400000));
    }

    void plotTabConfigRoundTrip()
    {
        ClockedRegistry registry;
        PlotTab tab(&registry);
        auto *mode = tab.findChild<QComboBox *>(QStringLiteral("timeMode"));

        QVERIFY(mode);

        PlotConfig config;

        config.name = QStringLiteral("игнорируется");
        config.timeMode = TimeMode::Pc;
        config.spanUs = 4000000;
        config.traces.append({QStringLiteral("a/b/c"), TraceStyle::Analog, 4, QString()});
        config.traces.append({QStringLiteral("a/b/d"), TraceStyle::Bit, 1, QString()});

        tab.applyConfig(config);
        QCOMPARE(mode->currentIndex(), 1);
        QCOMPARE(tab.view()->timeMode(), TimeMode::Pc);
        QCOMPARE(tab.view()->viewSpan(), TimeUs(4000000));

        const PlotConfig got = tab.config();

        QVERIFY(got.name.isEmpty());
        QCOMPARE(got.timeMode, TimeMode::Pc);
        QCOMPARE(got.spanUs, TimeUs(4000000));
        QCOMPARE(got.traces, config.traces);

        /* Обратно на время устройств: список и вид по-прежнему согласованы. */
        config.timeMode = TimeMode::Device;
        tab.applyConfig(config);
        QCOMPARE(mode->currentIndex(), 0);
        QCOMPARE(tab.view()->timeMode(), TimeMode::Device);
        QCOMPARE(tab.config().timeMode, TimeMode::Device);

        /* Выбор в списке меняет и вид, и config(). */
        mode->setCurrentIndex(1);
        QCOMPARE(tab.view()->timeMode(), TimeMode::Pc);
        QCOMPARE(tab.config().timeMode, TimeMode::Pc);
    }

    void wallClockSwitchesAndKeepsView()
    {
        StoppedRegistry registry(20000000);
        WaveformView view(&registry);

        QVERIFY(!view.wallClock());
        view.setView(5000000, 2000000);

        view.setWallClock(true);
        QVERIFY(view.wallClock());
        QCOMPARE(view.viewStart(), TimeUs(5000000));
        QCOMPARE(view.viewSpan(), TimeUs(2000000));

        view.setWallClock(false);
        QVERIFY(!view.wallClock());
    }

    void majorTicksStandOnRoundValuesOfLabelTime()
    {
        StoppedRegistry registry(20000000);
        WaveformView view(&registry);

        /* Начало захвата не на круглой секунде местных суток: деления в двух режимах не совпадают. */
        registry.setOriginWallMs(1700000000123LL);

        const TimeUs offset =
            static_cast<TimeUs>(QDateTime::fromMSecsSinceEpoch(1700000000123LL).time().msecsSinceStartOfDay()) * 1000;

        view.resize(kNameWidth + 1000 + 40, 400);
        view.setView(0, 10000000);

        /* От начала захвата: кратные шагу значения самого t. */
        const QVector<TimeUs> elapsed = view.majorTicks();

        QVERIFY(elapsed.size() >= 2);

        const TimeUs elapsedStep = elapsed[1] - elapsed[0];

        QVERIFY(elapsedStep > 0);

        for (int i = 0; i < elapsed.size(); i++) {
            QVERIFY(elapsed[i] >= view.viewStart() && elapsed[i] <= view.viewStart() + view.viewSpan());
            QCOMPARE(elapsed[i] % elapsedStep, TimeUs(0));

            if (i > 0) {
                QCOMPARE(elapsed[i] - elapsed[i - 1], elapsedStep);
            }
        }

        /* Реальное время: кратные шагу значения t + offset. */
        view.setWallClock(true);

        const QVector<TimeUs> wall = view.majorTicks();

        QVERIFY(wall.size() >= 2);

        const TimeUs wallStep = wall[1] - wall[0];

        QVERIFY(wallStep > 0);

        /* Подписи длиннее: деления не чаще, чем в обычном режиме. */
        QVERIFY(wallStep >= elapsedStep);
        QVERIFY(offset % wallStep != 0);

        for (int i = 0; i < wall.size(); i++) {
            QVERIFY(wall[i] >= view.viewStart() && wall[i] <= view.viewStart() + view.viewSpan());
            QCOMPARE((wall[i] + offset) % wallStep, TimeUs(0));
            QVERIFY(wall[i] % wallStep != 0);

            if (i > 0) {
                QCOMPARE(wall[i] - wall[i - 1], wallStep);
            }
        }

        /* Начало захвата по часам ПК неизвестно: шкала как "от начала захвата", настройка остаётся. */
        registry.setOriginWallMs(0);
        QVERIFY(view.wallClock());
        QCOMPARE(view.majorTicks(), elapsed);

        /* Обратно: деления снова как в начале. */
        view.setWallClock(false);
        QCOMPARE(view.majorTicks(), elapsed);
    }

    void majorTicksCoverWindowAtLateTime()
    {
        StoppedRegistry registry(36000000000LL);
        WaveformView view(&registry);

        registry.setOriginWallMs(1700000000123LL);
        view.resize(kNameWidth + 1000 + 40, 400);
        view.setWallClock(true);
        view.setView(35990000000LL, 10000000);

        const QVector<TimeUs> ticks = view.majorTicks();
        const TimeUs offset =
            static_cast<TimeUs>(QDateTime::fromMSecsSinceEpoch(1700000000123LL).time().msecsSinceStartOfDay()) * 1000;

        QVERIFY(ticks.size() >= 2);

        const TimeUs step = ticks[1] - ticks[0];

        for (const TimeUs t : ticks) {
            QVERIFY(t >= view.viewStart() && t <= view.viewStart() + view.viewSpan());
            QCOMPARE((t + offset) % step, TimeUs(0));
        }

        /* Шкала рисуется в обоих режимах без падений. */
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        view.grab();
        view.setWallClock(false);
        view.grab();
    }

    void plotTabAxisModeRoundTrip()
    {
        StoppedRegistry registry(20000000);
        PlotTab tab(&registry);
        auto *axis = tab.findChild<QComboBox *>(QStringLiteral("axisMode"));

        QVERIFY(axis);
        QCOMPARE(axis->count(), 2);
        QVERIFY(!axis->toolTip().isEmpty());
        QCOMPARE(axis->currentIndex(), 0);
        QVERIFY(!tab.view()->wallClock());
        QVERIFY(!tab.config().wallClock);

        /* Выбор в списке меняет вид и config(). */
        axis->setCurrentIndex(1);
        QVERIFY(tab.view()->wallClock());
        QVERIFY(tab.config().wallClock);

        axis->setCurrentIndex(0);
        QVERIFY(!tab.view()->wallClock());
        QVERIFY(!tab.config().wallClock);

        /* applyConfig: список и вид согласованы в обе стороны, config() отдаёт то же. */
        PlotConfig config;

        config.wallClock = true;
        tab.applyConfig(config);
        QCOMPARE(axis->currentIndex(), 1);
        QVERIFY(tab.view()->wallClock());
        QVERIFY(tab.config().wallClock);

        PlotTab other(&registry);

        other.applyConfig(tab.config());
        QVERIFY(other.view()->wallClock());
        QVERIFY(other.config().wallClock);

        config.wallClock = false;
        tab.applyConfig(config);
        QCOMPARE(axis->currentIndex(), 0);
        QVERIFY(!tab.view()->wallClock());
        QVERIFY(!tab.config().wallClock);
    }

    void leftButtonDragsGrabbedCursor()
    {
        StoppedRegistry registry(20000000);
        WaveformView view(&registry);
        QSignalSpy followChanged(&view, &WaveformView::followChanged);

        view.resize(kNameWidth + 1000 + 40, 400);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        /* Слежение: окно [10 с, 20 с]. */
        QVERIFY(view.follow());

        const TimeUs start = view.viewStart();
        const int x1 = kNameWidth + 200;

        QTest::mouseClick(&view, Qt::MiddleButton, Qt::AltModifier, QPoint(x1, 200));

        TimeUs cursor = 0;

        QVERIFY(view.cursor(0, &cursor));
        QCOMPARE(cursor, timeAtX(view, x1));

        /* Над линией - стрелка изменения ширины, правее чем в пяти пикселях - прежняя. */
        sendMove(view, QPoint(x1 + 3, 200), Qt::NoButton);
        QCOMPARE(view.QWidget::cursor().shape(), Qt::SizeHorCursor);
        sendMove(view, QPoint(x1 + 40, 200), Qt::NoButton);
        QCOMPARE(view.QWidget::cursor().shape(), Qt::ArrowCursor);

        /* Нажали рядом с линией и повели: курсор едет за указателем, окно стоит, слежение идёт. */
        QTest::mousePress(&view, Qt::LeftButton, Qt::AltModifier, QPoint(x1 + 3, 200));

        /* Одно нажатие слежение не трогает. */
        QVERIFY(view.follow());

        sendMove(view, QPoint(x1 + 103, 200), Qt::LeftButton, Qt::AltModifier);
        QVERIFY(view.cursor(0, &cursor));
        QCOMPARE(cursor, timeAtX(view, x1 + 103));

        sendMove(view, QPoint(x1 + 303, 200), Qt::LeftButton, Qt::AltModifier);
        QTest::mouseRelease(&view, Qt::LeftButton, Qt::AltModifier, QPoint(x1 + 303, 200));

        QVERIFY(view.cursor(0, &cursor));
        QCOMPARE(cursor, timeAtX(view, x1 + 303));
        QVERIFY(!view.cursor(1));

        /* Первое движение выключило слежение, чтобы окно не уехало из-под курсора; само окно не сдвинуто. */
        QVERIFY(!view.follow());
        QCOMPARE(followChanged.count(), 1);
        QCOMPARE(view.viewStart(), start);

        /* После отпускания курсор больше не ведётся. */
        sendMove(view, QPoint(x1 + 50, 200), Qt::NoButton);
        QVERIFY(view.cursor(0, &cursor));
        QCOMPARE(cursor, timeAtX(view, x1 + 303));
    }

    void nearestCursorIsGrabbed()
    {
        StoppedRegistry registry(20000000);
        WaveformView view(&registry);

        view.resize(kNameWidth + 1000 + 40, 400);
        view.setView(0, 10000000);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        const int x = kNameWidth + 300;

        QTest::mouseClick(&view, Qt::MiddleButton, Qt::AltModifier, QPoint(x, 200));
        QTest::mouseClick(&view, Qt::MiddleButton, Qt::AltModifier, QPoint(x + 4, 200));

        TimeUs first = 0;
        TimeUs second = 0;

        QVERIFY(view.cursor(0, &first));
        QVERIFY(view.cursor(1, &second));

        /* Ближе к X2 (расстояние 1 против 3): едет он, X1 остаётся. */
        QTest::mousePress(&view, Qt::LeftButton, Qt::AltModifier, QPoint(x + 3, 200));
        sendMove(view, QPoint(x + 103, 200), Qt::LeftButton, Qt::AltModifier);
        QTest::mouseRelease(&view, Qt::LeftButton, Qt::AltModifier, QPoint(x + 103, 200));

        TimeUs now0 = 0;
        TimeUs now1 = 0;

        QVERIFY(view.cursor(0, &now0));
        QVERIFY(view.cursor(1, &now1));
        QCOMPARE(now0, first);
        QCOMPARE(now1, timeAtX(view, x + 103));

        /* Ближе к X1: едет X1. */
        QTest::mousePress(&view, Qt::LeftButton, Qt::AltModifier, QPoint(x - 1, 200));
        sendMove(view, QPoint(x - 101, 200), Qt::LeftButton, Qt::AltModifier);
        QTest::mouseRelease(&view, Qt::LeftButton, Qt::AltModifier, QPoint(x - 101, 200));

        QVERIFY(view.cursor(0, &now0));
        QCOMPARE(now0, timeAtX(view, x - 101));
    }

    void leftButtonFarFromCursorStillPansWindow()
    {
        StoppedRegistry registry(20000000);
        WaveformView view(&registry);

        view.resize(kNameWidth + 1000 + 40, 400);
        view.setView(5000000, 10000000);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        const int x = kNameWidth + 200;

        QTest::mouseClick(&view, Qt::MiddleButton, Qt::AltModifier, QPoint(x, 200));

        TimeUs cursor = 0;

        QVERIFY(view.cursor(0, &cursor));

        /* Шесть пикселей от линии: уже не у курсора. */
        const QPoint from(x + 6, 200);

        QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, from);
        sendMove(view, from + QPoint(60, 0), Qt::LeftButton);
        sendMove(view, from + QPoint(100, 0), Qt::LeftButton);
        QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier, from + QPoint(100, 0));

        QVERIFY(view.viewStart() < 5000000);
        QVERIFY(!view.follow());

        TimeUs after = 0;

        QVERIFY(view.cursor(0, &after));
        QCOMPARE(after, cursor);
    }

    void rulerPressPlacesAndDragsCursors()
    {
        StoppedRegistry registry(20000000);
        WaveformView view(&registry);

        view.resize(kNameWidth + 1000 + 40, 400);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        const TimeUs start = view.viewStart();
        const int y = kRuler / 2;
        TimeUs t = 0;

        /* Левая кнопка - X1, правая - X2. */
        QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, QPoint(kNameWidth + 300, y));
        QVERIFY(view.cursor(0, &t));
        QCOMPARE(t, timeAtX(view, kNameWidth + 300));
        QVERIFY(!view.cursor(1));

        QVERIFY(view.follow());

        /* Не отпуская, ведём; окно стоит, слежение выключается первым движением. */
        sendMove(view, QPoint(kNameWidth + 450, y), Qt::LeftButton);
        QVERIFY(view.cursor(0, &t));
        QCOMPARE(t, timeAtX(view, kNameWidth + 450));
        QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier, QPoint(kNameWidth + 450, y));

        QTest::mousePress(&view, Qt::RightButton, Qt::NoModifier, QPoint(kNameWidth + 700, y));
        QVERIFY(view.cursor(1, &t));
        QCOMPARE(t, timeAtX(view, kNameWidth + 700));
        sendMove(view, QPoint(kNameWidth + 800, y), Qt::RightButton);
        QVERIFY(view.cursor(1, &t));
        QCOMPARE(t, timeAtX(view, kNameWidth + 800));
        QTest::mouseRelease(&view, Qt::RightButton, Qt::NoModifier, QPoint(kNameWidth + 800, y));

        /* X1 остался там, где его оставили. */
        QVERIFY(view.cursor(0, &t));
        QCOMPARE(t, timeAtX(view, kNameWidth + 450));
        QVERIFY(!view.follow());
        QCOMPARE(view.viewStart(), start);

        /* Отпущенный курсор больше не ведётся. */
        sendMove(view, QPoint(kNameWidth + 900, y), Qt::NoButton);
        QVERIFY(view.cursor(1, &t));
        QCOMPARE(t, timeAtX(view, kNameWidth + 800));
    }

    void rulerCursorSnapsToValueChange()
    {
        Fixture f;
        WaveformView view(&f.registry);

        f.add(QStringLiteral("S"), ValueKind::Enum, 1, 2);
        view.addSignals({QStringLiteral("T/G/S")});
        view.setTimeMode(TimeMode::Pc);
        view.resize(kNameWidth + 1000 + 40, 400);
        view.setView(0, 10000000);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        /* Смена значения на 5 с стоит в 500 пикселях от левого края; щелчок в трёх пикселях от неё. */
        const int edgeX = kNameWidth + plotWidth(view) / 2;

        QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, QPoint(edgeX + 3, kRuler / 2));
        QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier, QPoint(edgeX + 3, kRuler / 2));

        TimeUs t = 0;

        QVERIFY(view.cursor(0, &t));
        QCOMPARE(t, TimeUs(5000000));
    }

    void timeScrollBarFollowsWindow()
    {
        StoppedRegistry registry(100000000);
        WaveformView view(&registry);

        view.resize(kNameWidth + 1000 + 40, 400);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        QScrollBar *bar = timeScrollBar(view);
        QScrollBar *rows = rowScrollBar(view);

        QVERIFY(bar);
        QVERIFY(bar->isVisible());
        QCOMPARE(bar->orientation(), Qt::Horizontal);

        /* Под графиком, правее колонки имён, вертикальную полосу не перекрывает. */
        QVERIFY(bar->geometry().left() >= kNameWidth);
        QVERIFY(bar->geometry().top() >= rows->geometry().bottom());
        QVERIFY(!bar->geometry().intersects(rows->geometry()));
        QVERIFY(bar->geometry().bottom() <= view.height() - 1);

        /* Слежение: окно у правого края захвата - ползунок тоже. */
        QVERIFY(view.follow());
        QCOMPARE(view.viewStart(), TimeUs(90000000));
        QVERIFY(bar->maximum() > 0);
        QCOMPARE(bar->value(), bar->maximum());

        /* Ползунок влево: окно ушло, слежение выключено. */
        bar->setValue(0);
        QVERIFY(!view.follow());
        QCOMPARE(view.viewStart(), TimeUs(0));
        QCOMPARE(view.viewSpan(), TimeUs(10000000));

        bar->setValue(bar->maximum() / 2);
        QVERIFY(view.viewStart() > 40000000 && view.viewStart() < 50000000);

        bar->setValue(bar->maximum());
        QCOMPARE(view.viewStart(), TimeUs(90000000));
        QVERIFY(!view.follow());

        /* Слежение снова - ползунок у правого края. */
        view.setView(10000000, 10000000);
        QVERIFY(bar->value() < bar->maximum());
        view.setFollow(true);
        QCOMPARE(bar->value(), bar->maximum());
    }

    void programmaticViewMovesBarWithoutMovingWindowBack()
    {
        StoppedRegistry registry(100000000);
        WaveformView view(&registry);

        view.resize(kNameWidth + 1000 + 40, 400);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        QScrollBar *bar = timeScrollBar(view);
        QSignalSpy changed(bar, &QScrollBar::valueChanged);

        view.setView(30000000, 10000000);
        QCOMPARE(view.viewStart(), TimeUs(30000000));

        const int low = bar->value();

        QVERIFY(low > 0 && low < bar->maximum());
        QCOMPARE(changed.count(), 0);

        view.setView(60000000, 10000000);
        QVERIFY(bar->value() > low);
        QCOMPARE(view.viewStart(), TimeUs(60000000));

        /* Масштаб меняет только размер ползунка. */
        const int page = bar->pageStep();

        view.zoomBy(0.5);
        QVERIFY(bar->pageStep() < page);
        QCOMPARE(changed.count(), 0);

        /* Время стоит и данных нет: ничего само не едет. */
        const TimeUs frozen = view.viewStart();
        const int value = bar->value();

        QTest::qWait(100);
        QCOMPARE(view.viewStart(), frozen);
        QCOMPARE(bar->value(), value);
        QCOMPARE(changed.count(), 0);
    }

    void timeScrollBarReachesBothEdgesOfLongCapture()
    {
        /* Десять часов в микросекундах в int не помещаются. */
        const TimeUs now = TimeUs(10) * 3600 * 1000000;
        StoppedRegistry registry(now);
        WaveformView view(&registry);

        view.resize(kNameWidth + 1000 + 40, 400);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        QScrollBar *bar = timeScrollBar(view);

        QVERIFY(now > std::numeric_limits<int>::max());
        QCOMPARE(view.viewStart(), now - view.viewSpan());
        QCOMPARE(bar->value(), bar->maximum());
        QVERIFY(bar->maximum() > 0);

        bar->setValue(0);
        QCOMPARE(view.viewStart(), TimeUs(0));
        QVERIFY(!view.follow());

        bar->setValue(bar->maximum());
        QCOMPARE(view.viewStart(), now - view.viewSpan());

        /* Окно в начале и в конце захвата, заданное программно, - те же края полосы. */
        view.setView(0, 10000000);
        QCOMPARE(bar->value(), 0);
        view.setView(now - 10000000, 10000000);
        QCOMPARE(bar->value(), bar->maximum());
    }

    void timeScrollBarRangeGrowsWithWindowOutsideCapture()
    {
        StoppedRegistry registry(100000000);
        WaveformView view(&registry);

        view.resize(kNameWidth + 1000 + 40, 400);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        QScrollBar *bar = timeScrollBar(view);

        /* Окно левее нуля: ползунок у левого края, а не врёт "посередине". */
        view.setView(-5000000, 10000000);
        QCOMPARE(bar->value(), 0);

        /* И правее "сейчас": у правого. */
        view.setView(120000000, 10000000);
        QCOMPARE(bar->value(), bar->maximum());

        /* Крайнее правое положение ползунка - правый край окна на правом краю расширенного диапазона. */
        bar->setValue(0);
        QCOMPARE(view.viewStart(), TimeUs(0));
        bar->setValue(bar->maximum());
        QCOMPARE(view.viewStart(), TimeUs(120000000));
    }

    void lostReleaseEndsWindowPan()
    {
        StoppedRegistry registry(20000000);
        WaveformView view(&registry);

        view.resize(kNameWidth + 1000 + 40, 400);
        view.setView(5000000, 10000000);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        const QPoint from(kNameWidth + 500, 200);

        QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, from);
        sendMove(view, from + QPoint(10, 0), Qt::LeftButton);
        sendMove(view, from + QPoint(60, 0), Qt::LeftButton);

        const TimeUs panned = view.viewStart();

        QVERIFY(panned < 5000000);

        /* Отпускание досталось не нам: движение без кнопки окно не двигает. */
        sendMove(view, from + QPoint(150, 0), Qt::NoButton);
        QCOMPARE(view.viewStart(), panned);
    }

    void lostReleaseEndsCursorDrag()
    {
        StoppedRegistry registry(20000000);
        WaveformView view(&registry);

        view.resize(kNameWidth + 1000 + 40, 400);
        view.setView(0, 10000000);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        const int x = kNameWidth + 300;

        QTest::mouseClick(&view, Qt::MiddleButton, Qt::AltModifier, QPoint(x, 200));
        QTest::mousePress(&view, Qt::LeftButton, Qt::AltModifier, QPoint(x, 200));
        sendMove(view, QPoint(x + 50, 200), Qt::LeftButton, Qt::AltModifier);

        TimeUs t = 0;

        QVERIFY(view.cursor(0, &t));
        QCOMPARE(t, timeAtX(view, x + 50));

        sendMove(view, QPoint(x + 150, 200), Qt::NoButton, Qt::AltModifier);
        QVERIFY(view.cursor(0, &t));
        QCOMPARE(t, timeAtX(view, x + 50));

        /* Так же с шкалой: правой кнопкой взяли X2 и потеряли отпускание. */
        QTest::mousePress(&view, Qt::RightButton, Qt::AltModifier, QPoint(x + 400, 10));
        sendMove(view, QPoint(x + 420, 10), Qt::NoButton, Qt::AltModifier);
        QVERIFY(view.cursor(1, &t));
        QCOMPARE(t, timeAtX(view, x + 400));
    }

    void focusLossEndsDrag()
    {
        StoppedRegistry registry(20000000);
        WaveformView view(&registry);

        view.resize(kNameWidth + 1000 + 40, 400);
        view.setView(5000000, 10000000);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        const QPoint from(kNameWidth + 500, 200);

        QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, from);
        sendMove(view, from + QPoint(10, 0), Qt::LeftButton);
        sendMove(view, from + QPoint(60, 0), Qt::LeftButton);

        const TimeUs panned = view.viewStart();

        QFocusEvent out(QEvent::FocusOut, Qt::ActiveWindowFocusReason);

        QApplication::sendEvent(&view, &out);

        /* Кнопка в событии осталась "нажатой", но сдвиг уже кончился. */
        sendMove(view, from + QPoint(150, 0), Qt::LeftButton);
        QCOMPARE(view.viewStart(), panned);
    }

    void rulerPressRightOfPlotIsIgnored()
    {
        StoppedRegistry registry(20000000);
        WaveformView view(&registry);

        view.resize(kNameWidth + 1000 + 40, 400);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        /* Над вертикальной полосой прокрутки: правее графика. */
        QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, QPoint(view.width() - 3, kRuler / 2));
        QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier, QPoint(view.width() - 3, kRuler / 2));
        QVERIFY(!view.cursor(0));

        QTest::mousePress(&view, Qt::RightButton, Qt::NoModifier, QPoint(view.width() - 3, kRuler / 2));
        QTest::mouseRelease(&view, Qt::RightButton, Qt::NoModifier, QPoint(view.width() - 3, kRuler / 2));
        QVERIFY(!view.cursor(1));
    }

    void clearCursorsDuringDragResetsDragAndShape()
    {
        StoppedRegistry registry(20000000);
        WaveformView view(&registry);

        view.resize(kNameWidth + 1000 + 40, 400);
        view.setView(0, 10000000);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        const int x = kNameWidth + 300;

        QTest::mouseClick(&view, Qt::MiddleButton, Qt::AltModifier, QPoint(x, 200));
        QTest::mousePress(&view, Qt::LeftButton, Qt::AltModifier, QPoint(x, 200));
        sendMove(view, QPoint(x + 20, 200), Qt::LeftButton, Qt::AltModifier);
        QCOMPARE(view.QWidget::cursor().shape(), Qt::SizeHorCursor);

        view.clearCursors();
        QCOMPARE(view.QWidget::cursor().shape(), Qt::ArrowCursor);

        /* Ведение сброшено: курсоров нет, и движение с нажатой кнопкой их не оживляет. */
        sendMove(view, QPoint(x + 60, 200), Qt::LeftButton, Qt::AltModifier);
        QVERIFY(!view.cursor(0));
        QCOMPARE(view.QWidget::cursor().shape(), Qt::ArrowCursor);
    }

    void unknownOriginDrawsElapsedScale()
    {
        StoppedRegistry registry(120000000);
        WaveformView plain(&registry);
        WaveformView wall(&registry);
        QSignalSpy plainStatus(&plain, &WaveformView::statusChanged);
        QSignalSpy wallStatus(&wall, &WaveformView::statusChanged);

        wall.setWallClock(true);

        for (WaveformView *view : {&plain, &wall}) {
            view->resize(kNameWidth + 1000 + 40, 400);
            view->setView(0, 60000000);
            view->show();
            QVERIFY(QTest::qWaitForWindowExposed(view));
        }

        /* Настройка осталась, а подписи и статус - от начала захвата. */
        QVERIFY(wall.wallClock());
        QCOMPARE(wall.majorTicks(), plain.majorTicks());
        QCOMPARE(wall.majorTickLabels(), plain.majorTickLabels());

        QTest::mouseClick(&plain, Qt::MiddleButton, Qt::AltModifier, QPoint(kNameWidth + 300, 200));
        QTest::mouseClick(&wall, Qt::MiddleButton, Qt::AltModifier, QPoint(kNameWidth + 300, 200));
        QVERIFY(!plainStatus.isEmpty());
        QCOMPARE(wallStatus.last()[0].toString(), plainStatus.last()[0].toString());

        /* Начало стало известно - шкала переключилась на время суток. */
        registry.setOriginWallMs(1700000000123LL);
        QVERIFY(wall.majorTickLabels() != plain.majorTickLabels());
    }

    void midnightTickIsLabeledWithDateAndStatusGetsDate()
    {
        StoppedRegistry registry(120000000);
        WaveformView view(&registry);
        QSignalSpy status(&view, &WaveformView::statusChanged);

        /* Захват начат за 30 с до местной полуночи. */
        const QDateTime origin(QDate(2024, 6, 15), QTime(23, 59, 30));

        registry.setOriginWallMs(origin.toMSecsSinceEpoch());
        view.setWallClock(true);
        view.resize(kNameWidth + 1000 + 40, 400);
        view.setView(0, 60000000);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        const QVector<TimeUs> ticks = view.majorTicks();
        const QStringList labels = view.majorTickLabels();

        QCOMPARE(labels.size(), ticks.size());
        QVERIFY(ticks.size() >= 3);

        const int midnight = ticks.indexOf(30000000);

        QVERIFY(midnight > 0 && midnight < ticks.size() - 1);

        /* На полночь - дата, вокруг - время суток. */
        const TimeUs step = ticks[1] - ticks[0];

        QCOMPARE(labels[midnight], QStringLiteral("16.06"));
        QCOMPARE(labels[midnight - 1], formatClockTime(origin.time().msecsSinceStartOfDay() * 1000LL + ticks[midnight - 1], step));
        QCOMPARE(labels[midnight + 1], formatClockTime(origin.time().msecsSinceStartOfDay() * 1000LL + ticks[midnight + 1], step));
        QVERIFY(!labels[midnight - 1].contains(QLatin1Char('.')) || step < 1000000);

        /* Окно переходит полночь: время в статусе с датой. */
        QTest::mouseClick(&view, Qt::MiddleButton, Qt::AltModifier, QPoint(kNameWidth + plotWidth(view) / 4, 200));
        QTest::mouseClick(&view, Qt::MiddleButton, Qt::AltModifier, QPoint(kNameWidth + plotWidth(view) * 3 / 4, 200));

        const QString text = status.last()[0].toString();

        QVERIFY2(text.contains(QStringLiteral("X1 = 15.06 23:59:")), qPrintable(text));
        QVERIFY2(text.contains(QStringLiteral("X2 = 16.06 00:00:")), qPrintable(text));

        /* Захват в пределах суток и окно тоже: даты нет. */
        registry.setOriginWallMs(QDateTime(QDate(2024, 6, 15), QTime(12, 0, 0)).toMSecsSinceEpoch());
        view.clearCursors();
        QTest::mouseClick(&view, Qt::MiddleButton, Qt::AltModifier, QPoint(kNameWidth + plotWidth(view) / 4, 200));

        const QString same = status.last()[0].toString();

        QVERIFY2(same.contains(QStringLiteral("X1 = 12:00:")), qPrintable(same));
        QVERIFY2(!same.contains(QStringLiteral("15.06")), qPrintable(same));

        /* Окно не переходит полночь, но захват перешёл её: дата есть. */
        registry.stopClock(TimeUs(13) * 3600 * 1000000);
        view.clearCursors();
        view.setView(1000000, 60000000);
        QTest::mouseClick(&view, Qt::MiddleButton, Qt::AltModifier, QPoint(kNameWidth + plotWidth(view) / 4, 200));
        QVERIFY2(status.last()[0].toString().contains(QStringLiteral("X1 = 15.06 12:00:")),
                 qPrintable(status.last()[0].toString()));
    }

    void timeScrollBarStepsByWindowOnLongCapture()
    {
        /* Сутки захвата, окно в 100 мкс: условная единица полосы шире окна. */
        const TimeUs now = TimeUs(24) * 3600 * 1000000;
        StoppedRegistry registry(now);
        WaveformView view(&registry);

        view.resize(kNameWidth + 1000 + 40, 400);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        QScrollBar *bar = timeScrollBar(view);
        const TimeUs start = now / 2;

        view.setView(start, 100);
        QCOMPARE(view.viewSpan(), TimeUs(100));

        bar->triggerAction(QAbstractSlider::SliderSingleStepAdd);
        QCOMPARE(view.viewStart(), start + 10);
        QVERIFY(!view.follow());

        bar->triggerAction(QAbstractSlider::SliderSingleStepSub);
        bar->triggerAction(QAbstractSlider::SliderSingleStepSub);
        QCOMPARE(view.viewStart(), start - 10);

        bar->triggerAction(QAbstractSlider::SliderPageStepAdd);
        QCOMPARE(view.viewStart(), start + 80);

        bar->triggerAction(QAbstractSlider::SliderPageStepSub);
        QCOMPARE(view.viewStart(), start - 10);

        /* В пределах диапазона: у левого края дальше нуля не уходим. */
        view.setView(5, 100);
        bar->triggerAction(QAbstractSlider::SliderSingleStepSub);
        QCOMPARE(view.viewStart(), TimeUs(0));

        /* Переход в конец - по абсолютному положению. */
        bar->triggerAction(QAbstractSlider::SliderToMaximum);
        QCOMPARE(view.viewStart(), now - 100);

        /* Из цикла событий полоса ставится по окну; значение не перескакивает назад. */
        QCoreApplication::processEvents();
        QCOMPARE(bar->value(), bar->maximum());
        QCOMPARE(view.viewStart(), now - 100);
    }

    void timeScrollBarHoldsStillWhileSliderIsDown()
    {
        StoppedRegistry registry(100000000);
        WaveformView view(&registry);

        view.resize(kNameWidth + 1000 + 40, 400);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        QScrollBar *bar = timeScrollBar(view);

        view.setView(30000000, 10000000);

        const int held = bar->value();

        bar->setSliderDown(true);
        view.setView(60000000, 10000000);
        QCOMPARE(bar->value(), held);

        /* Отпустили - полоса догнала окно. */
        bar->setSliderDown(false);
        QVERIFY(bar->value() > held);
        QCOMPARE(view.viewStart(), TimeUs(60000000));
    }

    void timeScrollBarReachesRightEdgeWhileFollowingRunningClock()
    {
        Registry registry;

        /* Захват идёт давно, часы живые: окно слежения едет вместе с "сейчас". */
        registry.startClock(monoNowUs() - 60000000);

        WaveformView view(&registry);

        view.resize(kNameWidth + 1000 + 40, 400);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        QScrollBar *bar = timeScrollBar(view);

        /* Несколько кадров: после каждого полоса стоит ровно у правого края. */
        for (int i = 0; i < 5; i++) {
            QTest::qWait(60);
            QVERIFY(view.follow());
            QVERIFY(bar->maximum() > 0);
            QCOMPARE(bar->value(), bar->maximum());
        }
    }

    void stateColorDependsOnValueOnly()
    {
        const QColor zero = stateValueColor(0);

        /* Ноль - приглушённый серый: нет перекоса по каналам. */
        QVERIFY(qAbs(zero.red() - zero.green()) < 16 && qAbs(zero.green() - zero.blue()) < 16);
        QVERIFY(zero.red() < 160);

        QCOMPARE(stateValueColor(3), stateValueColor(3));
        QVERIFY(stateValueColor(1) != stateValueColor(2));
        QVERIFY(stateValueColor(1) != zero);

        /* Палитра идёт по кругу: у ряда значений есть период, внутри периода цвета разные. */
        int period = 0;

        for (int p = 1; p <= 32 && period == 0; p++) {
            if (stateValueColor(1 + p) == stateValueColor(1)) {
                period = p;
            }
        }

        QVERIFY(period >= 4);

        for (int v = 1; v <= 3 * period; v++) {
            QCOMPARE(stateValueColor(v + period), stateValueColor(v));
            QVERIFY(stateValueColor(v) != zero);
        }

        for (int a = 1; a <= period; a++) {
            for (int b = a + 1; b <= period; b++) {
                QVERIFY(stateValueColor(a) != stateValueColor(b));
            }
        }

        /* Крайние значения: без переполнения, цвет из палитры. */
        QVERIFY(stateValueColor(std::numeric_limits<qint64>::min()) != zero);
        QVERIFY(stateValueColor(std::numeric_limits<qint64>::max()) != zero);

        /* Отрицательные значения тоже получают цвет из палитры. */
        QVERIFY(stateValueColor(-1) != zero);
        QCOMPARE(stateValueColor(-1), stateValueColor(-1 + period));
    }

    void enumStateBarsAreColoredByValue()
    {
        Fixture f;
        WaveformView view(&f.registry);

        f.add(QStringLiteral("A"), ValueKind::Enum, 1, 2);
        f.add(QStringLiteral("B"), ValueKind::Enum, 1, 3);
        f.add(QStringLiteral("C"), ValueKind::Enum, 0, 1);
        f.add(QStringLiteral("U"), ValueKind::Unsigned, 1, 2);
        view.addSignals({QStringLiteral("T/G/A"), QStringLiteral("T/G/B"), QStringLiteral("T/G/C"), QStringLiteral("T/G/U")});
        view.setTimeMode(TimeMode::Pc);
        view.resize(kNameWidth + 1000 + 40, 400);
        view.setView(0, 10000000);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        const QImage image = view.grab().toImage();

        if (image.width() != view.width()) {
            QSKIP("Экран с масштабированием: пиксели grab() не совпадают с координатами виджета");
        }

        const int pw = plotWidth(view);

        /* Верхняя рамка полосы - цвет полосы; первая полоса 2..5 с, вторая 5..9 с. */
        const auto barColor = [&](const int row, const double seconds) {
            const int x = kNameWidth + static_cast<int>(seconds * 1e6 * pw / 10000000.0);

            return image.pixelColor(x, kRuler + row * 28 + 4);
        };

        /* Одно значение - один цвет на разных лучах, это цвет значения. */
        QCOMPARE(barColor(0, 3.5), stateValueColor(1));
        QCOMPARE(barColor(1, 3.5), stateValueColor(1));

        /* Разные значения - разные цвета. */
        QCOMPARE(barColor(0, 7.0), stateValueColor(2));
        QCOMPARE(barColor(1, 7.0), stateValueColor(3));
        QVERIFY(barColor(0, 7.0) != barColor(1, 7.0));

        /* Ноль - серый, и тот же серый, что у функции выбора. */
        QCOMPARE(barColor(2, 3.5), stateValueColor(0));
        QCOMPARE(barColor(2, 7.0), stateValueColor(1));

        /* Сигнал другого типа: цвет луча, одинаковый для всех его значений. */
        QCOMPARE(barColor(3, 3.5), barColor(3, 7.0));
        QVERIFY(barColor(3, 3.5) != stateValueColor(1));
        QVERIFY(barColor(3, 3.5) != stateValueColor(2));
    }

    void stateLabelRectStartsAtVisibleEdge()
    {
        const QRect visible(280, 28, 1000, 28);

        /* Полоса целиком в окне: как раньше, отступ 4 слева и 3 справа. */
        QCOMPARE(stateLabelRect(QRect(400, 32, 100, 19), visible), QRect(404, 32, 93, 19));

        /* Начало ушло влево: подпись от видимого края с тем же отступом. */
        const QRect clipped = stateLabelRect(QRect(-500, 32, 1000, 19), visible);

        QCOMPARE(clipped.left(), 284);
        QCOMPARE(clipped.right(), 496);

        /* Правый край полосы дальше видимого: подпись не уезжает под край. */
        const QRect wide = stateLabelRect(QRect(-500, 32, 5000, 19), visible);

        QCOMPARE(wide.left(), 284);
        QCOMPARE(wide.right(), visible.right() - 3);

        /* Полоса целиком левее окна: подписи места нет. */
        QVERIFY(stateLabelRect(QRect(-500, 32, 100, 19), visible).width() < 9);
    }

    void stateLabelIsDrawnForBarStartingOffscreen()
    {
        Fixture f;
        WaveformView view(&f.registry);

        f.add(QStringLiteral("A"), ValueKind::Enum, 1, 2);
        view.addSignals({QStringLiteral("T/G/A")});
        view.setTimeMode(TimeMode::Pc);
        view.resize(kNameWidth + 1000 + 40, 400);

        /* Первая полоса (2..5 с) начинается левее окна [3 с, 5 с] и идёт до его правого края. */
        view.setView(3000000, 2000000);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        const QImage image = view.grab().toImage();

        if (image.width() != view.width()) {
            QSKIP("Экран с масштабированием: пиксели grab() не совпадают с координатами виджета");
        }

        /* Текст светлый, заливка полосы тёмная: ищем светлые точки у левого края видимой части. */
        int bright = 0;

        for (int y = kRuler + 4 + 3; y < kRuler + 4 + 16; y++) {
            for (int x = kNameWidth + 4; x < kNameWidth + 4 + 40; x++) {
                const QColor c = image.pixelColor(x, y);

                if (c.red() > 0xa0 && c.green() > 0xa0 && c.blue() > 0xa0) {
                    bright++;
                }
            }
        }

        QVERIFY2(bright > 10, qPrintable(QString::number(bright)));
    }

    void floatSignalIsCurveAndSurvivesNonFinite()
    {
        Fixture f;
        WaveformView view(&f.registry);
        SignalDesc desc;

        desc.kind = ValueKind::Float;
        desc.bitWidth = 32;

        const double nan = std::numeric_limits<double>::quiet_NaN();
        const double inf = std::numeric_limits<double>::infinity();

        f.addDesc(QStringLiteral("F"), desc,
                  {{2.0, encodeDouble(-1.5)},
                   {3.0, encodeDouble(nan)},
                   {4.0, encodeDouble(inf)},
                   {5.0, encodeDouble(-inf)},
                   {6.0, encodeDouble(2.25)},
                   {7.0, encodeDouble(0.125)}});
        f.add(QStringLiteral("U"), ValueKind::Unsigned, 1, 2);
        view.addSignals({QStringLiteral("T/G/F"), QStringLiteral("T/G/U")});
        view.setTimeMode(TimeMode::Pc);
        view.resize(kNameWidth + 1000 + 40, 400);
        view.setView(0, 10000000);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        /* Стиль не задан, но Float - кривая: строка высокая, второй луч ниже обычного положения. */
        QCOMPARE(view.traceStyle(0), TraceStyle::Auto);
        QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, QPoint(40, kRuler + 28 + 10));
        QCOMPARE(view.selectedTrace(), 0);

        const QImage image = view.grab().toImage();

        if (image.width() != view.width()) {
            QSKIP("Экран с масштабированием: пиксели grab() не совпадают с координатами виджета");
        }

        const int pw = plotWidth(view);
        const auto xAt = [&](const double seconds) { return kNameWidth + static_cast<int>(seconds * 1e6 * pw / 10000000.0); };
        const QColor green(0x6c, 0xc0, 0x4a);

        /* Шкала по конечным значениям: -1.5 внизу (6 пикселей от низа строки), 2.25 вверху. */
        QCOMPARE(image.pixelColor(xAt(2.5), kRuler + 65), green);
        QCOMPARE(image.pixelColor(xAt(6.5), kRuler + 6), green);

        /* NaN - пропуск: ни линии, ни полосы. */
        for (int y = kRuler; y < kRuler + 72; y++) {
            QVERIFY2(image.pixelColor(xAt(3.5), y) != green, qPrintable(QString::number(y)));
        }

        /* +Inf прижат к верху, -Inf к низу. */
        QCOMPARE(image.pixelColor(xAt(4.5), kRuler + 6), green);
        QCOMPARE(image.pixelColor(xAt(5.5), kRuler + 65), green);

        /* Подпись у курсора - число, а не ключ. */
        QTest::mouseClick(&view, Qt::MiddleButton, Qt::AltModifier, QPoint(xAt(2.5), 200));
        QCOMPARE(view.traceValueText(0), QStringLiteral("-1.5"));
    }

    void floatCurveHandlesHugeValuesAndAllNaN()
    {
        Fixture f;
        WaveformView view(&f.registry);
        SignalDesc desc;

        desc.kind = ValueKind::Float;
        desc.bitWidth = 64;

        /* Разность крайних значений не помещается в double: шкала всё равно строится. */
        const double big = std::numeric_limits<double>::max();

        f.addDesc(QStringLiteral("F"), desc,
                  {{2.0, encodeDouble(-big)},
                   {3.0, encodeDouble(big)},
                   {4.0, encodeDouble(1e-300)},
                   {5.0, encodeDouble(-0.0)}});
        view.addSignals({QStringLiteral("T/G/F")});
        view.setTimeMode(TimeMode::Pc);
        view.resize(kNameWidth + 1000 + 40, 400);
        view.setView(0, 10000000);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        view.grab();

        /* Крупный и мелкий масштаб, плотный режим. */
        view.setView(0, 100000);
        view.grab();
        view.setView(2000000, 4000000);
        view.grab();

        /* Все значения NaN: шкалы нет, рисовать нечего, но и падать нечему. */
        const double nan = std::numeric_limits<double>::quiet_NaN();

        f.addDesc(QStringLiteral("N"), desc, {{2.0, encodeDouble(nan)}, {5.0, encodeDouble(nan)}});
        view.addSignals({QStringLiteral("T/G/N")});
        view.setView(0, 10000000);
        view.grab();
    }

    void scaledSignalShowsUnitAtCursor()
    {
        Fixture f;
        WaveformView view(&f.registry);
        SignalDesc desc;

        desc.kind = ValueKind::Unsigned;
        desc.bitWidth = 16;
        desc.unit = QStringLiteral("V");
        desc.scale = 0.001;

        f.addDesc(QStringLiteral("V"), desc, {{2.0, 3300}, {5.0, 5000}});
        view.addSignals({QStringLiteral("T/G/V")});
        view.setTimeMode(TimeMode::Pc);
        view.resize(kNameWidth + 1000 + 40, 400);
        view.setView(0, 10000000);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        const int pw = plotWidth(view);

        QTest::mouseClick(&view, Qt::MiddleButton, Qt::AltModifier, QPoint(kNameWidth + pw * 3 / 10, 200));
        QCOMPARE(view.traceValueText(0), QStringLiteral("3.3 V"));

        view.clearCursors();
        QTest::mouseClick(&view, Qt::MiddleButton, Qt::AltModifier, QPoint(kNameWidth + pw * 7 / 10, 200));
        QCOMPARE(view.traceValueText(0), QStringLiteral("5 V"));

        /* Той же подписью, если целое с масштабом нарисовать кривой. */
        view.setTraceStyle(0, TraceStyle::Analog);
        view.grab();
        QCOMPARE(view.traceValueText(0), QStringLiteral("5 V"));
    }

    void negativeScaleKeepsCurveOrientation()
    {
        Fixture f;
        WaveformView view(&f.registry);
        SignalDesc desc;

        desc.kind = ValueKind::Signed;
        desc.bitWidth = 16;
        desc.scale = -1.0;
        desc.offset = 100.0;
        desc.unit = QStringLiteral("m");

        /* Число = 100 - код: код 10 даёт 90 (верх), код 20 даёт 80 (низ). */
        f.addDesc(QStringLiteral("D"), desc, {{2.0, 10}, {5.0, 20}});
        view.addSignals({QStringLiteral("T/G/D")});
        view.setTraceStyle(0, TraceStyle::Analog);
        view.setTimeMode(TimeMode::Pc);
        view.resize(kNameWidth + 1000 + 40, 400);
        view.setView(0, 10000000);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        const QImage image = view.grab().toImage();

        if (image.width() != view.width()) {
            QSKIP("Экран с масштабированием: пиксели grab() не совпадают с координатами виджета");
        }

        const int pw = plotWidth(view);
        const auto xAt = [&](const double seconds) { return kNameWidth + static_cast<int>(seconds * 1e6 * pw / 10000000.0); };
        const QColor green(0x6c, 0xc0, 0x4a);

        QCOMPARE(image.pixelColor(xAt(3.5), kRuler + 6), green);
        QCOMPARE(image.pixelColor(xAt(7.0), kRuler + 65), green);

        QTest::mouseClick(&view, Qt::MiddleButton, Qt::AltModifier, QPoint(xAt(3.0), 200));
        QCOMPARE(view.traceValueText(0), QStringLiteral("90 m"));
    }

    void textSignalDrawsStatesWithStringLabels()
    {
        Fixture f;
        WaveformView view(&f.registry);

        f.addText(QStringLiteral("MSG"),
                  {{2.0, QStringLiteral("alpha")}, {4.0, QStringLiteral("beta")}, {6.0, QString()}, {8.0, QStringLiteral("alpha")}});
        f.add(QStringLiteral("U"), ValueKind::Unsigned, 1, 2);
        view.addSignals({QStringLiteral("T/G/MSG"), QStringLiteral("T/G/U")});
        view.setTimeMode(TimeMode::Pc);
        view.resize(kNameWidth + 1000 + 40, 400);
        view.setView(0, 10000000);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        /* Строка - обычная высота, второй луч сразу под ней. */
        QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, QPoint(40, kRuler + 28 + 10));
        QCOMPARE(view.selectedTrace(), 1);

        const int pw = plotWidth(view);
        const auto xAt = [&](const double seconds) { return kNameWidth + static_cast<int>(seconds * 1e6 * pw / 10000000.0); };

        /* Подпись у курсора - сама строка, без номера и скобок. */
        QTest::mouseClick(&view, Qt::MiddleButton, Qt::AltModifier, QPoint(xAt(3.0), 200));
        QCOMPARE(view.traceValueText(0), QStringLiteral("alpha"));
        view.clearCursors();
        QTest::mouseClick(&view, Qt::MiddleButton, Qt::AltModifier, QPoint(xAt(5.0), 200));
        QCOMPARE(view.traceValueText(0), QStringLiteral("beta"));
        view.clearCursors();
        QTest::mouseClick(&view, Qt::MiddleButton, Qt::AltModifier, QPoint(xAt(7.0), 200));
        QCOMPARE(view.traceValueText(0), QString());
        view.clearCursors();

        const QImage image = view.grab().toImage();

        if (image.width() != view.width()) {
            QSKIP("Экран с масштабированием: пиксели grab() не совпадают с координатами виджета");
        }

        const auto barColor = [&](const double seconds) { return image.pixelColor(xAt(seconds), kRuler + 4); };

        /* Цвет полосы - по строке: одна строка - один цвет, разные - разные, пустая - серая. */
        QCOMPARE(barColor(3.0), barColor(9.0));
        QVERIFY(barColor(3.0) != barColor(5.0));
        QVERIFY(barColor(3.0) != stateValueColor(0));
        QVERIFY(barColor(5.0) != stateValueColor(0));
        QCOMPARE(barColor(7.0), stateValueColor(0));

        /* Подпись нарисована: у левого края первой полосы есть светлые точки текста. */
        int bright = 0;

        for (int y = kRuler + 4 + 3; y < kRuler + 4 + 16; y++) {
            for (int x = xAt(2.0) + 4; x < xAt(2.0) + 4 + 40; x++) {
                const QColor c = image.pixelColor(x, y);

                if (c.red() > 0xa0 && c.green() > 0xa0 && c.blue() > 0xa0) {
                    bright++;
                }
            }
        }

        QVERIFY2(bright > 10, qPrintable(QString::number(bright)));

        /* Явно выбранные "кривая" и "бит" строке не подходят: рисуется как состояния, ничего не падает. */
        view.setTraceStyle(0, TraceStyle::Analog);
        view.grab();
        view.setTraceStyle(0, TraceStyle::Bit);
        view.grab();
        QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, QPoint(40, kRuler + 28 + 10));
        QCOMPARE(view.selectedTrace(), 1);
    }

    void hexSignalShowsPrefixedValue()
    {
        Fixture f;
        WaveformView view(&f.registry);
        SignalDesc desc;

        desc.kind = ValueKind::Unsigned;
        desc.bitWidth = 8;
        desc.format = NumberFormat::Hex;

        f.addDesc(QStringLiteral("H"), desc, {{2.0, 0x1F}, {5.0, 0xA}});
        view.addSignals({QStringLiteral("T/G/H")});
        view.setTimeMode(TimeMode::Pc);
        view.resize(kNameWidth + 1000 + 40, 400);
        view.setView(0, 10000000);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        const int pw = plotWidth(view);

        QTest::mouseClick(&view, Qt::MiddleButton, Qt::AltModifier, QPoint(kNameWidth + pw * 3 / 10, 200));
        QCOMPARE(view.traceValueText(0), QStringLiteral("0x1F"));
        view.clearCursors();
        QTest::mouseClick(&view, Qt::MiddleButton, Qt::AltModifier, QPoint(kNameWidth + pw * 7 / 10, 200));
        QCOMPARE(view.traceValueText(0), QStringLiteral("0x0A"));
    }

    void hoverShowsValueOfTraceUnderPointer()
    {
        Fixture f;
        WaveformView view(&f.registry);

        f.add(QStringLiteral("U"), ValueKind::Unsigned, 7, 9);
        f.add(QStringLiteral("S"), ValueKind::Signed, -3, 4);
        view.addSignals({QStringLiteral("T/G/U"), QStringLiteral("T/G/S")});
        view.setTimeMode(TimeMode::Pc);
        view.resize(kNameWidth + 1000 + 40, 400);
        view.setView(0, 10000000);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        const int pw = plotWidth(view);
        const auto xAt = [&](const double seconds) { return kNameWidth + static_cast<int>(seconds * pw / 10.0); };

        /* Пока указателя над графиком нет, плашки нет. */
        QCOMPARE(view.hoverValueText(), QString());

        /* Первый луч, между отсчётами 2 с и 5 с. */
        sendMove(view, QPoint(xAt(3.5), kRuler + 10), Qt::NoButton);
        QCOMPARE(view.hoverValueText(), QStringLiteral("U: 7"));

        /* Второй луч, после 5 с. */
        sendMove(view, QPoint(xAt(7.0), kRuler + 38), Qt::NoButton);
        QCOMPARE(view.hoverValueText(), QStringLiteral("S: 4"));

        /* До первого отсчёта значения нет. */
        sendMove(view, QPoint(xAt(1.0), kRuler + 10), Qt::NoButton);
        QCOMPARE(view.hoverValueText(), QString());

        /* Ниже лучей и над шкалой времени - тоже. */
        sendMove(view, QPoint(xAt(3.5), kRuler + 200), Qt::NoButton);
        QCOMPARE(view.hoverValueText(), QString());
        sendMove(view, QPoint(xAt(3.5), kRuler / 2), Qt::NoButton);
        QCOMPARE(view.hoverValueText(), QString());

        /* Плашка рисуется без сбоев и у правого края (приём в тесте кончается на 9 с). */
        sendMove(view, QPoint(xAt(8.95), kRuler + 38), Qt::NoButton);
        view.grab();
        QCOMPARE(view.hoverValueText(), QStringLiteral("S: 4"));
    }

    void userGroupsOrderTracesAndHeaders()
    {
        ClockedRegistry registry;
        WaveformView view(&registry);
        const auto p = [](const char *name) { return QStringLiteral("d/g/%1").arg(QLatin1String(name)); };

        view.addSignals({p("a"), p("b"), p("c"), p("d"), p("e")});
        view.resize(kNameWidth + 600, 500);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        QSignalSpy changed(&view, &WaveformView::tracesChanged);

        /* Имя группы непустое и не повторяется. */
        QVERIFY(view.addGroup(QStringLiteral(" X ")));
        QVERIFY(!view.addGroup(QStringLiteral("X")));
        QVERIFY(!view.addGroup(QStringLiteral("  ")));
        QCOMPARE(view.groups(), QStringList({QStringLiteral("X")}));
        QCOMPARE(changed.count(), 1);

        /* Пустая группа видна: заголовок стоит под лучами вне групп. */
        QVERIFY(!view.groupHeaderRect(QStringLiteral("X")).isEmpty());
        QCOMPARE(view.groupHeaderRect(QStringLiteral("X")).top(), view.traceRect(4).bottom() + 1);

        /* Луч уходит в группу: в списке он встаёт после лучей вне групп, на экране - под заголовком. */
        view.setTraceGroup(1, QStringLiteral("X"));
        QCOMPARE(view.tracePaths(), QStringList({p("a"), p("c"), p("d"), p("e"), p("b")}));
        QCOMPARE(view.traceGroup(4), QStringLiteral("X"));
        QCOMPARE(view.traceRect(4).top(), view.groupHeaderRect(QStringLiteral("X")).bottom() + 1);

        /* Группа, которой ещё нет, заводится сама, в конце списка групп. */
        view.setTraceGroup(0, QStringLiteral("Y"));
        QCOMPARE(view.groups(), QStringList({QStringLiteral("X"), QStringLiteral("Y")}));
        QCOMPARE(view.tracePaths(), QStringList({p("c"), p("d"), p("e"), p("b"), p("a")}));

        /* Порядок групп задаёт пользователь. */
        view.moveGroup(QStringLiteral("Y"), 0);
        QCOMPARE(view.groups(), QStringList({QStringLiteral("Y"), QStringLiteral("X")}));
        QCOMPARE(view.tracePaths(), QStringList({p("c"), p("d"), p("e"), p("a"), p("b")}));
        QVERIFY(view.groupHeaderRect(QStringLiteral("Y")).top() < view.groupHeaderRect(QStringLiteral("X")).top());

        /* Переименование: лучи остаются в группе; занятое имя не берётся. */
        QVERIFY(view.renameGroup(QStringLiteral("X"), QStringLiteral("Z")));
        QCOMPARE(view.traceGroup(4), QStringLiteral("Z"));
        QVERIFY(!view.renameGroup(QStringLiteral("Z"), QStringLiteral("Y")));
        QVERIFY(!view.renameGroup(QStringLiteral("нет такой"), QStringLiteral("Q")));

        /* Свёрнутая группа прячет свои лучи и запоминается в описании групп. */
        view.setGroupCollapsed(QStringLiteral("Y"), true);
        QVERIFY(view.traceRect(3).isEmpty());
        QVERIFY(!view.traceRect(4).isEmpty());

        const QVector<GroupConfig> configs = view.groupConfigs();

        QCOMPARE(configs.size(), 2);
        QCOMPARE(configs[0].name, QStringLiteral("Y"));
        QVERIFY(configs[0].collapsed);
        QVERIFY(!configs[1].collapsed);

        /* Группировка по устройствам свои группы на время прячет, но не теряет. */
        view.setGrouped(true);
        QVERIFY(view.groupHeaderRect(QStringLiteral("Z")).isEmpty());
        QVERIFY(!view.groupHeaderRect(QStringLiteral("d")).isEmpty());
        view.setGrouped(false);
        QVERIFY(!view.groupHeaderRect(QStringLiteral("Z")).isEmpty());
        QCOMPARE(view.traceGroup(4), QStringLiteral("Z"));

        /* Расформировать: лучи остаются вне групп. Убрать с лучами: лучей нет. */
        view.removeGroup(QStringLiteral("Y"));
        QCOMPARE(view.groups(), QStringList({QStringLiteral("Z")}));
        QCOMPARE(view.tracePaths(), QStringList({p("c"), p("d"), p("e"), p("a"), p("b")}));
        QCOMPARE(view.traceGroup(3), QString());
        QVERIFY(!view.traceRect(3).isEmpty());

        view.removeGroup(QStringLiteral("Z"), true);
        QCOMPARE(view.groups(), QStringList());
        QCOMPARE(view.tracePaths(), QStringList({p("c"), p("d"), p("e"), p("a")}));

        view.grab();
    }

    void draggingTraceMovesItBetweenGroups()
    {
        ClockedRegistry registry;
        WaveformView view(&registry);
        const auto p = [](const char *name) { return QStringLiteral("d/g/%1").arg(QLatin1String(name)); };
        const QString g = QStringLiteral("G");

        view.addSignals({p("a"), p("b"), p("c")});
        view.addGroup(g);
        view.resize(kNameWidth + 600, 500);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        const auto drag = [&view](const int row, const QPoint &to) {
            QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, QPoint(40, view.traceRect(row).top() + 10));
            sendMove(view, to, Qt::LeftButton);
            view.grab();
            QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier, to);
        };

        /* На заголовок пустой группы: луч уходит в неё. */
        drag(0, QPoint(40, view.groupHeaderRect(g).center().y()));
        QCOMPARE(view.tracePaths(), QStringList({p("b"), p("c"), p("a")}));
        QCOMPARE(view.traceGroup(2), g);

        /* На нижнюю половину луча группы: встаёт после него и берёт его группу. */
        drag(0, QPoint(40, view.traceRect(2).bottom() - 3));
        QCOMPARE(view.tracePaths(), QStringList({p("c"), p("a"), p("b")}));
        QCOMPARE(view.traceGroup(2), g);
        QCOMPARE(view.selectedTrace(), 2);

        /* На верхнюю половину луча группы: встаёт перед ним. */
        drag(2, QPoint(40, view.traceRect(1).top() + 3));
        QCOMPARE(view.tracePaths(), QStringList({p("c"), p("b"), p("a")}));

        /* Ниже всего списка: луч выходит из группы. */
        drag(2, QPoint(40, view.traceRect(2).bottom() + 40));
        QCOMPARE(view.tracePaths(), QStringList({p("c"), p("a"), p("b")}));
        QCOMPARE(view.traceGroup(1), QString());
        QCOMPARE(view.traceGroup(2), g);

        /* На луч вне групп: луч группы выходит из неё и встаёт рядом. */
        drag(2, QPoint(40, view.traceRect(0).top() + 3));
        QCOMPARE(view.tracePaths(), QStringList({p("b"), p("c"), p("a")}));
        QCOMPARE(view.traceGroup(0), QString());

        /* В свёрнутую группу луч тоже бросается - на заголовок. */
        view.setGroupCollapsed(g, true);
        drag(0, QPoint(40, view.groupHeaderRect(g).center().y()));
        QCOMPARE(view.tracePaths(), QStringList({p("c"), p("a"), p("b")}));
        QCOMPARE(view.traceGroup(2), g);
        QCOMPARE(view.selectedTrace(), -1);

        /* Отпустили на своём же месте - ничего не изменилось. */
        QSignalSpy changed(&view, &WaveformView::tracesChanged);

        drag(0, QPoint(40, view.traceRect(0).top() + 25));
        QCOMPARE(changed.count(), 0);
    }

    void groupsSurviveTraceConfigRoundTrip()
    {
        ClockedRegistry registry;
        WaveformView view(&registry);

        view.addSignals({QStringLiteral("d/g/a"), QStringLiteral("d/g/b"), QStringLiteral("d/g/c")});
        view.addGroup(QStringLiteral("пустая"));
        view.setTraceGroup(0, QStringLiteral("K"));
        view.setGroupCollapsed(QStringLiteral("K"), true);

        WaveformView other(&registry);

        other.setGroupConfigs(view.groupConfigs());
        other.setTraceConfigs(view.traceConfigs());
        QCOMPARE(other.groups(), view.groups());
        QCOMPARE(other.tracePaths(), view.tracePaths());
        QCOMPARE(other.traceGroup(2), QStringLiteral("K"));
        QVERIFY(other.groupCollapsed(QStringLiteral("K")));
        QVERIFY(other.groupConfigs() == view.groupConfigs());

        /* Лучи со старой группой, которой в новом списке нет, выходят из групп. */
        other.setGroupConfigs({});
        QCOMPARE(other.groups(), QStringList());
        QCOMPARE(other.traceGroup(2), QString());

        /* Группа, названная только у луча, заводится сама; лучи встают в порядок экрана. */
        other.setTraceConfigs({TraceConfig{QStringLiteral("d/g/a"), TraceStyle::Auto, 0, QStringLiteral("N")},
                               TraceConfig{QStringLiteral("d/g/b"), TraceStyle::Auto, 1, QString()}});
        QCOMPARE(other.groups(), QStringList({QStringLiteral("N")}));
        QCOMPARE(other.tracePaths(), QStringList({QStringLiteral("d/g/b"), QStringLiteral("d/g/a")}));

        /* Сигнал, добавленный перед лучом группы, попадает в эту группу, добавленный в конец - нет. */
        other.addSignals({QStringLiteral("d/g/x")}, 1);
        other.addSignals({QStringLiteral("d/g/y")});
        QCOMPARE(other.tracePaths(), QStringList({QStringLiteral("d/g/b"), QStringLiteral("d/g/y"), QStringLiteral("d/g/x"),
                                                  QStringLiteral("d/g/a")}));
        QCOMPARE(other.traceGroup(2), QStringLiteral("N"));
        QCOMPARE(other.traceGroup(1), QString());
    }

    void rowsGetTallerWithCtrlWheelAndKeys()
    {
        ClockedRegistry registry;
        WaveformView view(&registry);

        view.addSignals({QStringLiteral("d/g/a"), QStringLiteral("d/g/b"), QStringLiteral("d/g/c")});
        view.resize(kNameWidth + 600, 400);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        const auto wheel = [&view](const QPoint &pos, const int delta, const Qt::KeyboardModifiers modifiers) {
            QWheelEvent event(QPointF(pos), QPointF(view.mapToGlobal(pos)), QPoint(), QPoint(0, delta), Qt::NoButton,
                              modifiers, Qt::NoScrollPhase, false);

            QApplication::sendEvent(&view, &event);
        };

        QCOMPARE(view.rowZoom(), 1.0);
        QCOMPARE(view.traceRect(1).height(), 28);

        /* Ctrl + колесо над графиком - лучи выше, масштаб по времени не меняется. */
        const TimeUs span = view.viewSpan();

        wheel(QPoint(kNameWidth + 100, 100), 120, Qt::ControlModifier);
        QCOMPARE(view.rowZoom(), 1.25);
        QCOMPARE(view.traceRect(1).height(), 35);
        QCOMPARE(view.traceRect(1).top(), kRuler + 35);
        QCOMPARE(view.viewSpan(), span);

        /* Над колонкой имён - так же, а не прокрутка списка. */
        wheel(QPoint(40, 100), -120, Qt::ControlModifier);
        QCOMPARE(view.rowZoom(), 1.0);

        /* Ниже обычной высоты лучи не становятся. */
        wheel(QPoint(40, 100), -240, Qt::ControlModifier);
        QCOMPARE(view.rowZoom(), 1.0);

        QTest::keyClick(&view, Qt::Key_Equal, Qt::ControlModifier);
        QTest::keyClick(&view, Qt::Key_Plus, Qt::ControlModifier);
        QCOMPARE(view.rowZoom(), 1.25 * 1.25);
        QTest::keyClick(&view, Qt::Key_Minus, Qt::ControlModifier);
        QCOMPARE(view.rowZoom(), 1.25);
        QTest::keyClick(&view, Qt::Key_0, Qt::ControlModifier);
        QCOMPARE(view.rowZoom(), 1.0);

        view.setRowZoom(100.0);
        QCOMPARE(view.rowZoom(), WaveformView::kMaxRowZoom);
        view.grab();

        /* Высота лучей входит в описание графика. */
        PlotTab tab(&registry);

        tab.view()->setRowZoom(3.0);

        const PlotConfig config = tab.config();

        QCOMPARE(config.rowZoom, 3.0);

        PlotTab other(&registry);

        other.applyConfig(config);
        QCOMPARE(other.view()->rowZoom(), 3.0);
    }

    void nameColumnIsResizedByDraggingItsBorder()
    {
        ClockedRegistry registry;
        WaveformView view(&registry);

        view.addSignals({QStringLiteral("d/g/a"), QStringLiteral("d/g/b")});
        view.resize(kNameWidth + 600, 400);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QCOMPARE(view.nameWidth(), kNameWidth);

        /* У границы указатель показывает, что её можно тянуть. */
        sendMove(view, QPoint(kNameWidth + 1, 150), Qt::NoButton);
        QCOMPARE(view.QWidget::cursor().shape(), Qt::SplitHCursor);

        /* Тянем границу вправо: колонка шире, график начинается правее. */
        QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, QPoint(kNameWidth, 150));
        sendMove(view, QPoint(kNameWidth + 120, 150), Qt::LeftButton);
        QCOMPARE(view.nameWidth(), kNameWidth + 120);
        QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier, QPoint(kNameWidth + 120, 150));
        QCOMPARE(view.nameWidth(), kNameWidth + 120);
        QCOMPARE(view.selectedTrace(), -1);

        /* Место, что раньше было графиком, теперь колонка имён: щелчок там выбирает луч. */
        QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, QPoint(kNameWidth + 60, view.traceRect(1).top() + 10));
        QCOMPARE(view.selectedTrace(), 1);

        /* Влево - не уже наименьшей ширины. */
        QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, QPoint(kNameWidth + 120, 150));
        sendMove(view, QPoint(10, 150), Qt::LeftButton);
        QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier, QPoint(10, 150));
        QCOMPARE(view.nameWidth(), 120);

        /* Заданная ширина больше окна: графику всё равно остаётся место, а после расширения окна колонка дорастает. */
        view.setNameWidth(800);
        QCOMPARE(view.nameWidthSetting(), 800);
        QVERIFY(view.nameWidth() < 800);
        QVERIFY(view.width() - view.nameWidth() >= 150);
        view.resize(1400, 400);
        QCOMPARE(view.nameWidth(), 800);
        view.grab();

        /* Ширина колонки входит в описание графика. */
        PlotTab tab(&registry);

        tab.view()->setNameWidth(345);

        const PlotConfig config = tab.config();

        QCOMPARE(config.nameWidth, 345);

        PlotTab other(&registry);

        other.applyConfig(config);
        QCOMPARE(other.view()->nameWidthSetting(), 345);
    }

    void severalTracesAreSelectedAndMovedTogether()
    {
        ClockedRegistry registry;
        WaveformView view(&registry);
        const auto p = [](const char *name) { return QStringLiteral("d/g/%1").arg(QLatin1String(name)); };
        const auto at = [&view](const int row, const int dy = 10) { return QPoint(40, view.traceRect(row).top() + dy); };

        view.addSignals({p("a"), p("b"), p("c"), p("d"), p("e")});
        view.resize(kNameWidth + 600, 500);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        /* Ctrl добавляет луч к выбранным. */
        QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, at(0));
        QCOMPARE(view.selectedTraces(), QVector<int>({0}));
        QTest::mouseClick(&view, Qt::LeftButton, Qt::ControlModifier, at(2));
        QCOMPARE(view.selectedTraces(), QVector<int>({0, 2}));
        QCOMPARE(view.selectedTrace(), 2);

        /* Shift выбирает подряд от последнего выбранного. */
        QTest::mouseClick(&view, Qt::LeftButton, Qt::ShiftModifier, at(4));
        QCOMPARE(view.selectedTraces(), QVector<int>({2, 3, 4}));

        /* Ctrl по выбранному снимает его. */
        QTest::mouseClick(&view, Qt::LeftButton, Qt::ControlModifier, at(3));
        QCOMPARE(view.selectedTraces(), QVector<int>({2, 4}));

        /* Взяли один из выбранных - едут оба, порядок между ними прежний. */
        QSignalSpy changed(&view, &WaveformView::tracesChanged);
        const QPoint to = at(0, 3);

        QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, at(4));
        sendMove(view, to, Qt::LeftButton);
        QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier, to);
        QCOMPARE(view.tracePaths(), QStringList({p("c"), p("e"), p("a"), p("b"), p("d")}));
        QCOMPARE(view.selectedTraces(), QVector<int>({0, 1}));
        QCOMPARE(view.selectedTrace(), 1);
        QCOMPARE(changed.count(), 1);

        /* Бросили на один из взятых - ничего не изменилось. */
        QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, at(0));
        sendMove(view, at(1, 20), Qt::LeftButton);
        QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier, at(1, 20));
        QCOMPARE(changed.count(), 1);
        QCOMPARE(view.selectedTraces(), QVector<int>({0, 1}));

        /* Вместе уходят и в группу - на заголовок. */
        view.addGroup(QStringLiteral("G"));

        const QPoint header(40, view.groupHeaderRect(QStringLiteral("G")).center().y());

        QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, at(0));
        sendMove(view, header, Qt::LeftButton);
        QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier, header);
        QCOMPARE(view.tracePaths(), QStringList({p("a"), p("b"), p("d"), p("c"), p("e")}));
        QCOMPARE(view.traceGroup(3), QStringLiteral("G"));
        QCOMPARE(view.traceGroup(4), QStringLiteral("G"));
        QCOMPARE(view.selectedTraces(), QVector<int>({3, 4}));

        /* Простой щелчок по одному из выбранных оставляет выбранным его одного. */
        QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, at(3));
        QCOMPARE(view.selectedTraces(), QVector<int>({3}));

        /* Delete убирает все выбранные. */
        QTest::mouseClick(&view, Qt::LeftButton, Qt::ControlModifier, at(0));
        QCOMPARE(view.selectedTraces(), QVector<int>({0, 3}));
        QTest::keyClick(&view, Qt::Key_Delete);
        QCOMPARE(view.tracePaths(), QStringList({p("b"), p("d"), p("e")}));

        /* Ctrl+A выбирает все лучи на экране; щелчок мимо лучей снимает выбор. */
        QTest::keyClick(&view, Qt::Key_A, Qt::ControlModifier);
        QCOMPARE(view.selectedTraces(), QVector<int>({0, 1, 2}));
        QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, QPoint(40, view.height() - 40));
        QCOMPARE(view.selectedTraces(), QVector<int>());
        view.grab();
    }

    void marksArePointsAndIntervalsOfTheCapture()
    {
        Fixture f;
        WaveformView view(&f.registry);

        f.add(QStringLiteral("U"), ValueKind::Unsigned, 7, 9);
        view.addSignals({QStringLiteral("T/G/U")});
        view.setTimeMode(TimeMode::Pc);
        view.resize(kNameWidth + 1000 + 40, 400);
        view.setView(0, 10000000);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        QSignalSpy changed(view.marks(), &MarkStore::changed);

        /* Точка на сигнале. */
        const int point = view.addPointMark(3000000, QStringLiteral("T/G/U"), QStringLiteral("странно"));

        QVERIFY(point > 0);
        QCOMPARE(changed.count(), 1);
        QCOMPARE(view.marks()->find(point)->signal, QStringLiteral("T/G/U"));
        QVERIFY(!view.marks()->find(point)->interval);

        /* Интервал ставится только между двумя курсорами, в любом их порядке. */
        QCOMPARE(view.addIntervalMark(QStringLiteral("рано")), 0);
        view.placeCursorAt(0, 6000000);
        QCOMPARE(view.addIntervalMark(QStringLiteral("рано")), 0);
        view.placeCursorAt(1, 4000000);

        const int interval = view.addIntervalMark(QStringLiteral("долго"));

        QVERIFY(interval > point);
        QVERIFY(view.marks()->find(interval)->interval);
        QCOMPARE(view.marks()->find(interval)->start, TimeUs(4000000));
        QCOMPARE(view.marks()->find(interval)->end, TimeUs(6000000));
        view.grab();

        /* Курсоры на метку: у точки один X1, у интервала оба. */
        TimeUs t = 0;

        QVERIFY(view.measureMark(point));
        QVERIFY(view.cursor(0, &t));
        QCOMPARE(t, TimeUs(3000000));
        QVERIFY(!view.cursor(1, &t));
        QVERIFY(view.measureMark(interval));
        QVERIFY(view.cursor(1, &t));
        QCOMPARE(t, TimeUs(6000000));
        QVERIFY(!view.measureMark(999));

        /* Показать метку вне окна: окно встаёт на неё, слежение выключается. */
        view.setView(15000000, 1000000);
        QVERIFY(view.showMark(point));
        QVERIFY(view.viewStart() <= 3000000 && view.viewStart() + view.viewSpan() >= 3000000);
        QCOMPARE(view.viewSpan(), TimeUs(1000000));
        QVERIFY(!view.follow());

        /* Интервал шире окна показывается целиком. */
        QVERIFY(view.showMark(interval));
        QVERIFY(view.viewStart() < 4000000 && view.viewStart() + view.viewSpan() > 6000000);

        /* Скрытая метка остаётся в хранилище, но переход по меткам её пропускает. */
        Mark hidden = *view.marks()->find(point);

        hidden.visible = false;
        view.marks()->update(hidden);
        view.setView(0, 1000000);
        QVERIFY(view.gotoMark(true));
        QCOMPARE(view.viewStart() + view.viewSpan() / 2, TimeUs(4000000));
        view.grab();
    }

    void sharedMarksBelongToTheirOwner()
    {
        Fixture f;
        MarkStore store;
        WaveformView a(&f.registry);
        WaveformView b(&f.registry);

        a.setMarks(&store);
        b.setMarks(&store);
        QCOMPARE(a.marks(), &store);

        /* Метка, поставленная на одном графике, есть и на другом. */
        QSignalSpy changed(&store, &MarkStore::changed);

        a.addPointMark(1000, QString(), QStringLiteral("общая"));
        QCOMPARE(changed.count(), 1);
        QCOMPARE(b.marks()->marks().size(), 1);

        /* Общее хранилище график при сбросе реестра не стирает, своё - стирает. */
        WaveformView own(&f.registry);

        own.addPointMark(1000, QString(), QStringLiteral("своя"));
        f.registry.reset();
        QCOMPARE(store.marks().size(), 1);
        QCOMPARE(own.marks()->marks().size(), 0);

        /* nullptr возвращает графику собственное хранилище. */
        a.setMarks(nullptr);
        QVERIFY(a.marks() != &store);
        QCOMPARE(a.marks()->marks().size(), 0);
    }

    void rightButtonMenuAndKeysPlaceCursorsAndMarks()
    {
        Fixture f;
        WaveformView view(&f.registry);

        f.add(QStringLiteral("U"), ValueKind::Unsigned, 7, 9);
        view.addSignals({QStringLiteral("T/G/U")});
        view.setTimeMode(TimeMode::Pc);
        view.resize(kNameWidth + 1000 + 40, 400);
        view.setView(0, 10000000);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        const int pw = plotWidth(view);
        const auto xAt = [&](const double seconds) { return kNameWidth + static_cast<int>(seconds * pw / 10.0); };
        const QPoint pos(xAt(3.5), kRuler + 10);
        TimeUs t = 0;

        /* Меню: курсоры сюда, метка здесь, интервал (пока нет обоих курсоров - выключен), ссылка. */
        {
            const QScopedPointer<QMenu> menu(view.createPlotMenu(pos, false));
            QAction *x1 = menu->findChild<QAction *>(QStringLiteral("plotMenuX1"));
            QAction *x2 = menu->findChild<QAction *>(QStringLiteral("plotMenuX2"));
            QAction *point = menu->findChild<QAction *>(QStringLiteral("plotMenuPoint"));
            QAction *interval = menu->findChild<QAction *>(QStringLiteral("plotMenuInterval"));
            QAction *copy = menu->findChild<QAction *>(QStringLiteral("plotMenuCopy"));
            QAction *clear = menu->findChild<QAction *>(QStringLiteral("plotMenuClearCursors"));
            QAction *exportCsv = menu->findChild<QAction *>(QStringLiteral("plotMenuExport"));

            QVERIFY(x1 && x2 && point && interval && copy && clear && exportCsv);
            QVERIFY(!interval->isEnabled());
            QVERIFY(!clear->isEnabled());

            x1->trigger();
            QVERIFY(view.cursor(0, &t));
            QCOMPARE(t, timeAtX(view, pos.x()));
            QVERIFY(!view.cursor(1, &t));

            /* Ссылка называет момент и луч, по которому щёлкнули. */
            copy->trigger();

            const QString reference = QGuiApplication::clipboard()->text();

            QVERIFY2(reference.startsWith(QStringLiteral("момент 3.")), qPrintable(reference));
            QVERIFY2(reference.endsWith(QStringLiteral("сигнал T/G/U")), qPrintable(reference));

            /* Экспорт в CSV просит окно программы показать диалог. */
            QSignalSpy exportRequested(&view, &WaveformView::exportRequested);

            QVERIFY(exportCsv->isEnabled());
            exportCsv->trigger();
            QCOMPARE(exportRequested.count(), 1);
        }

        {
            const QScopedPointer<QMenu> menu(view.createPlotMenu(QPoint(xAt(6.0), kRuler + 10), false));

            menu->findChild<QAction *>(QStringLiteral("plotMenuX2"))->trigger();
            QVERIFY(view.cursor(1, &t));
            QCOMPARE(t, timeAtX(view, xAt(6.0)));
        }

        {
            const QScopedPointer<QMenu> menu(view.createPlotMenu(pos, false));

            QVERIFY(menu->findChild<QAction *>(QStringLiteral("plotMenuInterval"))->isEnabled());
            menu->findChild<QAction *>(QStringLiteral("plotMenuClearCursors"))->trigger();
            QVERIFY(!view.cursor(0, &t));
        }

        /* Клавиши 1 и 2 ставят курсоры под указателем. */
        sendMove(view, QPoint(xAt(1.0), kRuler + 10), Qt::NoButton, Qt::AltModifier);
        QTest::keyClick(&view, Qt::Key_1, Qt::AltModifier);
        QVERIFY(view.cursor(0, &t));
        QCOMPARE(t, timeAtX(view, xAt(1.0)));
        sendMove(view, QPoint(xAt(8.0), kRuler + 10), Qt::NoButton, Qt::AltModifier);
        QTest::keyClick(&view, Qt::Key_2, Qt::AltModifier);
        QVERIFY(view.cursor(1, &t));
        QCOMPARE(t, timeAtX(view, xAt(8.0)));

        /* Средняя кнопка продолжает очередь: после X2 снова X1. */
        QTest::mouseClick(&view, Qt::MiddleButton, Qt::AltModifier, QPoint(xAt(2.0), 200));
        QVERIFY(view.cursor(0, &t));
        QCOMPARE(t, timeAtX(view, xAt(2.0)));

        /* Щелчок по флажку метки на шкале сообщает, какую метку выбрали. */
        const int id = view.addPointMark(timeAtX(view, xAt(5.0)), QString(), QStringLiteral("здесь"));
        QSignalSpy activated(&view, &WaveformView::markActivated);

        view.grab();
        QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, QPoint(xAt(5.0) + 3, 6));
        QCOMPARE(activated.count(), 1);
        QCOMPARE(activated.first().first().toInt(), id);
    }

    void enumAndBoolAutoStylesStayTheSame()
    {
        Fixture f;
        WaveformView view(&f.registry);

        f.add(QStringLiteral("E"), ValueKind::Enum, 1, 2);
        f.add(QStringLiteral("B"), ValueKind::Bool, 0, 1);
        f.add(QStringLiteral("S"), ValueKind::Signed, -3, 4);
        view.addSignals({QStringLiteral("T/G/E"), QStringLiteral("T/G/B"), QStringLiteral("T/G/S")});
        view.setTimeMode(TimeMode::Pc);
        view.resize(kNameWidth + 1000 + 40, 400);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        /* Все три - строки обычной высоты: третья начинается на 56 пикселей ниже шкалы. */
        QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, QPoint(40, kRuler + 56 + 10));
        QCOMPARE(view.selectedTrace(), 2);
        view.grab();
    }

    void draggingNameReordersTraces()
    {
        ClockedRegistry registry;
        WaveformView view(&registry);
        const QString a = QStringLiteral("a/b/a");
        const QString b = QStringLiteral("a/b/b");
        const QString c = QStringLiteral("a/b/c");
        const QString d = QStringLiteral("a/b/d");

        view.addSignals({a, b, c, d});
        view.setTraceStyle(1, TraceStyle::Bit);
        view.resize(kNameWidth + 600, 400);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        QSignalSpy changed(&view, &WaveformView::tracesChanged);
        const int colorA = view.traceColor(0);
        const int colorB = view.traceColor(1);

        /* Взяли первый луч за имя и повели вниз: до отпускания порядок прежний, указатель - "рука". */
        QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, QPoint(40, nameY(0)));
        QCOMPARE(view.selectedTrace(), 0);
        sendMove(view, QPoint(40, nameY(1, 20)), Qt::LeftButton);
        sendMove(view, QPoint(40, nameY(2, 20)), Qt::LeftButton);
        QCOMPARE(view.tracePaths(), QStringList({a, b, c, d}));
        QCOMPARE(view.QWidget::cursor().shape(), Qt::ClosedHandCursor);
        QCOMPARE(changed.count(), 0);

        /* Нижняя половина третьего луча: встаёт после него. */
        QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier, QPoint(40, nameY(2, 20)));
        QCOMPARE(view.tracePaths(), QStringList({b, c, a, d}));
        QCOMPARE(view.selectedTrace(), 2);
        QCOMPARE(changed.count(), 1);
        QCOMPARE(view.QWidget::cursor().shape(), Qt::ArrowCursor);

        /* Цвет и вид едут вместе с лучом. */
        QCOMPARE(view.traceColor(2), colorA);
        QCOMPARE(view.traceColor(0), colorB);
        QCOMPARE(view.traceStyle(0), TraceStyle::Bit);

        /* Последний - на самый верх: верхняя половина первого луча. */
        QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, QPoint(40, nameY(3)));
        sendMove(view, QPoint(40, nameY(1)), Qt::LeftButton);
        sendMove(view, QPoint(40, nameY(0, 3)), Qt::LeftButton);
        QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier, QPoint(40, nameY(0, 3)));
        QCOMPARE(view.tracePaths(), QStringList({d, b, c, a}));
        QCOMPARE(view.selectedTrace(), 0);
        QCOMPARE(changed.count(), 2);

        /* Ниже всех лучей - в конец; указатель может уйти и в область графика. */
        QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, QPoint(40, nameY(1)));
        sendMove(view, QPoint(kNameWidth + 300, nameY(4, 20)), Qt::LeftButton);
        QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier, QPoint(kNameWidth + 300, nameY(4, 20)));
        QCOMPARE(view.tracePaths(), QStringList({d, c, a, b}));
        QCOMPARE(view.selectedTrace(), 3);
        QCOMPARE(changed.count(), 3);

        /* Отпустили на прежнем месте: ничего не изменилось и сообщать не о чем. */
        QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, QPoint(40, nameY(1)));
        sendMove(view, QPoint(40, nameY(1, 20)), Qt::LeftButton);
        QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier, QPoint(40, nameY(1, 20)));
        QCOMPARE(view.tracePaths(), QStringList({d, c, a, b}));
        QCOMPARE(view.selectedTrace(), 1);
        QCOMPARE(changed.count(), 3);
    }

    void rowDragIsCancelledByEscapeFocusLossAndLostRelease()
    {
        ClockedRegistry registry;
        WaveformView view(&registry);
        const QStringList paths = {QStringLiteral("a/b/a"), QStringLiteral("a/b/b"), QStringLiteral("a/b/c")};

        view.addSignals(paths);
        view.resize(kNameWidth + 600, 400);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        QSignalSpy changed(&view, &WaveformView::tracesChanged);

        /* Esc: луч остаётся на месте, и дальнейшее движение с той же кнопкой его уже не берёт. */
        QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, QPoint(40, nameY(0)));
        sendMove(view, QPoint(40, nameY(2, 20)), Qt::LeftButton);
        QTest::keyClick(&view, Qt::Key_Escape);
        QCOMPARE(view.QWidget::cursor().shape(), Qt::ArrowCursor);
        sendMove(view, QPoint(40, nameY(2, 22)), Qt::LeftButton);
        QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier, QPoint(40, nameY(2, 22)));
        QCOMPARE(view.tracePaths(), paths);
        QCOMPARE(view.selectedTrace(), 0);

        /* Потеря фокуса. */
        QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, QPoint(40, nameY(0)));
        sendMove(view, QPoint(40, nameY(2, 20)), Qt::LeftButton);

        QFocusEvent out(QEvent::FocusOut, Qt::ActiveWindowFocusReason);

        QApplication::sendEvent(&view, &out);
        QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier, QPoint(40, nameY(2, 20)));
        QCOMPARE(view.tracePaths(), paths);

        /* Отпускание досталось не нам: движение без кнопки перестановку отменяет. */
        QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, QPoint(40, nameY(0)));
        sendMove(view, QPoint(40, nameY(2, 20)), Qt::LeftButton);
        sendMove(view, QPoint(40, nameY(2, 21)), Qt::NoButton);
        QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier, QPoint(40, nameY(2, 21)));
        QCOMPARE(view.tracePaths(), paths);
        QCOMPARE(changed.count(), 0);
    }

    void shortClickOnNameOnlySelects()
    {
        ClockedRegistry registry;
        WaveformView view(&registry);
        const QStringList paths = {QStringLiteral("a/b/a"), QStringLiteral("a/b/b"), QStringLiteral("a/b/c")};

        view.addSignals(paths);
        view.resize(kNameWidth + 600, 400);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        QSignalSpy changed(&view, &WaveformView::tracesChanged);

        QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, QPoint(40, nameY(1)));
        QCOMPARE(view.selectedTrace(), 1);

        /* Рука дрогнула на пару пикселей - это всё ещё щелчок, даже если указатель перешёл на соседний луч. */
        QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, QPoint(40, nameY(2, 26)));
        sendMove(view, QPoint(40, nameY(2, 26) + 3), Qt::LeftButton);
        QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier, QPoint(40, nameY(2, 26) + 3));
        QCOMPARE(view.selectedTrace(), 2);
        QCOMPARE(view.tracePaths(), paths);
        QCOMPARE(changed.count(), 0);
        QCOMPARE(view.QWidget::cursor().shape(), Qt::ArrowCursor);
    }

    void rowDragScrollsListAtEdge()
    {
        ClockedRegistry registry;
        WaveformView view(&registry);
        InputShield shield(&view);
        QStringList paths;

        for (int i = 0; i < 30; i++) {
            paths.append(QStringLiteral("x/y/%1").arg(i));
        }

        view.addSignals(paths);
        view.resize(kNameWidth + 600, 400);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        QScrollBar *rows = rowScrollBar(view);

        QVERIFY(rows->maximum() > 0);
        QCOMPARE(rows->value(), 0);

        const int bottom = rows->geometry().bottom() - 4;

        /* Держим первый луч у нижнего края: список едет сам, пока указатель там. */
        sendPress(view, QPoint(40, nameY(0)));
        sendMove(view, QPoint(40, bottom), Qt::LeftButton);
        QVERIFY(waitWithoutInputUntil([&] { return rows->value() > 0; }));

        /* Ушли от края: прокрутка встала. */
        sendMove(view, QPoint(40, 200), Qt::LeftButton);

        const int stopped = rows->value();

        waitWithoutInput(150);
        QCOMPARE(rows->value(), stopped);

        /* Опустили там, куда доехали (до конца списка): луч ушёл дальше, чем было видно в начале. */
        sendMove(view, QPoint(40, bottom), Qt::LeftButton);
        QVERIFY2(waitWithoutInputUntil([&] { return rows->value() == rows->maximum(); }),
                 qPrintable(QStringLiteral("%1 of %2").arg(rows->value()).arg(rows->maximum())));
        sendRelease(view, QPoint(40, bottom));

        const int row = view.tracePaths().indexOf(QStringLiteral("x/y/0"));

        QVERIFY2(row > 20, qPrintable(QString::number(row)));
        QCOMPARE(view.selectedTrace(), row);

        /* Вверх так же. */
        sendPress(view, QPoint(40, 200));

        const int taken = view.selectedTrace();
        const QString path = view.tracePaths()[taken];

        sendMove(view, QPoint(40, kRuler + 2), Qt::LeftButton);
        QVERIFY2(waitWithoutInputUntil([&] { return rows->value() == 0; }), qPrintable(QString::number(rows->value())));
        sendRelease(view, QPoint(40, kRuler + 2));
        QCOMPARE(view.tracePaths().indexOf(path), 0);
    }

    void dropFromTreeStillInsertsBeforeRow()
    {
        ClockedRegistry registry;
        WaveformView view(&registry);

        view.addSignals({QStringLiteral("a/b/a"), QStringLiteral("a/b/b")});
        view.resize(kNameWidth + 600, 400);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        QMimeData mime;

        mime.setData(WaveformView::signalMimeType(), QByteArrayLiteral("n/e/w"));

        /* Как при настоящем перетаскивании: вход, затем бросок; без входа Qt бросок виджету не отдаёт. */
        QDragEnterEvent enter(QPoint(40, nameY(1)), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QDropEvent drop(QPointF(40, nameY(1)), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);

        QApplication::sendEvent(&view, &enter);
        QVERIFY(enter.isAccepted());
        QApplication::sendEvent(&view, &drop);
        QCOMPARE(view.tracePaths(), QStringList({QStringLiteral("a/b/a"), QStringLiteral("n/e/w"), QStringLiteral("a/b/b")}));
    }

    void followWindowMovesByWholePixels()
    {
        ClockedRegistry registry;

        /* Захват идёт давно: окно слежения не упирается в ноль. */
        registry.startClock(monoNowUs() - 60000000);

        WaveformView view(&registry);

        view.resize(kNameWidth + 997 + 40, 400);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        /* Ширина окна не делится на ширину графика нацело: пиксель - дробное число микросекунд. */
        view.setViewSpan(7777777);
        QVERIFY(view.follow());

        const double pixel = static_cast<double>(view.viewSpan()) / plotWidth(view);

        QVERIFY(pixel != std::floor(pixel));

        TimeUs previous = view.viewStart();

        for (int i = 0; i < 6; i++) {
            QTest::qWait(30);

            const TimeUs start = view.viewStart();
            const double n = static_cast<double>(start) / pixel;

            /* Начало окна - целое число пикселей от нуля оси (с точностью до округления к микросекунде). */
            QVERIFY2(std::fabs(n - std::round(n)) * pixel <= 0.5 + 1e-6, qPrintable(QString::number(n, 'f', 6)));

            /* Сдвиг от кадра к кадру - целое число пикселей. */
            const double shift = static_cast<double>(start - previous) / pixel;

            QVERIFY2(std::fabs(shift - std::round(shift)) * pixel <= 1.0 + 1e-6, qPrintable(QString::number(shift, 'f', 6)));

            /* Правый край отстаёт от "сейчас" меньше чем на пиксель (плюс время между кадром и проверкой). */
            const TimeUs lag = registry.now() - (start + view.viewSpan());

            QVERIFY2(lag >= 0 && lag < static_cast<TimeUs>(pixel) + 100000, qPrintable(QString::number(lag)));

            previous = start;
        }
    }

    void plotTabButtonsAreIcons()
    {
        StoppedRegistry registry(20000000);
        PlotTab tab(&registry);

        const QStringList names = {QStringLiteral("followButton"), QStringLiteral("zoomInButton"),
                                   QStringLiteral("zoomOutButton"), QStringLiteral("fitButton"),
                                   QStringLiteral("clearCursorsButton"), QStringLiteral("groupButton")};

        for (const QString &name : names) {
            auto *button = tab.findChild<QToolButton *>(name);

            QVERIFY2(button, qPrintable(name));
            QVERIFY(!button->icon().isNull());
            QCOMPARE(button->toolButtonStyle(), Qt::ToolButtonIconOnly);

            /* Подсказка начинается с названия действия, дальше прежнее пояснение. */
            QVERIFY(!button->text().isEmpty());
            QVERIFY2(button->toolTip().startsWith(button->text() + QLatin1Char('\n')), qPrintable(button->toolTip()));
            QVERIFY(button->toolTip().length() > button->text().length() + 10);
        }

        QVERIFY(tab.findChild<QToolButton *>(QStringLiteral("followButton"))->isCheckable());

        /* Кнопки по-прежнему работают. */
        tab.view()->setView(0, 4000000);
        tab.findChild<QToolButton *>(QStringLiteral("zoomInButton"))->click();
        QCOMPARE(tab.view()->viewSpan(), TimeUs(2000000));
        tab.findChild<QToolButton *>(QStringLiteral("zoomOutButton"))->click();
        QCOMPARE(tab.view()->viewSpan(), TimeUs(4000000));

        /* Списки режима времени остаются текстовыми. */
        QCOMPARE(tab.findChild<QComboBox *>(QStringLiteral("timeMode"))->itemText(0), QStringLiteral("Время устройств"));
    }

    void scaleLabelShowsTickStepAndWindow()
    {
        StoppedRegistry registry(TimeUs(10) * 3600 * 1000000);
        PlotTab tab(&registry);
        WaveformView *view = tab.view();
        auto *label = tab.findChild<QLabel *>(QStringLiteral("scaleLabel"));

        QVERIFY(label);

        tab.resize(1400, 400);
        tab.show();
        QVERIFY(QTest::qWaitForWindowExposed(&tab));

        const auto check = [&](const QString &window) {
            const QVector<TimeUs> ticks = view->majorTicks();

            QVERIFY(ticks.size() >= 2);

            const QString expected = QStringLiteral("%1/дел · окно %2").arg(stepText(ticks[1] - ticks[0]), window);

            QCOMPARE(label->text(), expected);
            QCOMPARE(view->scaleText(), expected);

            /* Ширина надписи рассчитана на самую длинную: текст в неё помещается, соседи не сдвигаются. */
            QVERIFY(label->minimumWidth() >= label->fontMetrics().horizontalAdvance(label->text()));
        };

        view->setView(0, 2000000);
        check(QStringLiteral("2 с"));

        /* Любое изменение масштаба обновляет надпись. */
        view->zoomBy(0.05);
        check(QStringLiteral("100 мс"));

        view->setView(0, 500);
        check(QStringLiteral("500 мкс"));

        view->setViewSpan(90000000);
        check(QStringLiteral("1.5 мин"));

        view->setView(0, TimeUs(3) * 3600 * 1000000);
        check(QStringLiteral("3 ч"));

        view->setView(0, 7777777);
        check(QStringLiteral("7.78 с"));

        /*
         * Метрики шрифта после создания меняются: окно открылось на мониторе с другим
         * масштабом, сменили шрифт. Ширина пересчитывается вслед за ними.
         */
        QFont bigger = label->font();

        bigger.setPointSizeF(bigger.pointSizeF() * 2);
        label->setFont(bigger);
        check(QStringLiteral("7.78 с"));
        QVERIFY(label->minimumWidth() >= label->fontMetrics().horizontalAdvance(QStringLiteral("500 мкс/дел · окно 99.9 мкс")));
        label->setFont(QFont());

        const int minimum = label->minimumWidth();

        /* Уже график - реже деления, крупнее цена деления. */
        view->setView(0, 2000000);

        const QString wide = label->text();

        tab.resize(700, 400);
        QTRY_VERIFY(label->text() != wide);
        check(QStringLiteral("2 с"));
        QCOMPARE(label->minimumWidth(), minimum);

        /* Реальное время: деления по своему ряду, надпись - по ним же. */
        registry.setOriginWallMs(1700000000123LL);
        tab.findChild<QComboBox *>(QStringLiteral("axisMode"))->setCurrentIndex(1);
        check(QStringLiteral("2 с"));

        /* Слежение: окно едет, масштаб тот же. */
        view->setFollow(true);
        check(QStringLiteral("2 с"));

        const QString shots = qEnvironmentVariable("UNIMON_TEST_SHOTS");

        if (!shots.isEmpty()) {
            QDir().mkpath(shots);
            tab.grab().save(QDir(shots).filePath(QStringLiteral("plottab-scale.png")));
        }
    }

    void rowDragShowsDropLine()
    {
        Fixture f;
        PlotTab tab(&f.registry);
        WaveformView *view = tab.view();

        f.add(QStringLiteral("A"), ValueKind::Enum, 1, 2);
        f.add(QStringLiteral("B"), ValueKind::Bool, 0, 1);
        f.add(QStringLiteral("C"), ValueKind::Unsigned, 3, 4);
        view->addSignals({QStringLiteral("T/G/A"), QStringLiteral("T/G/B"), QStringLiteral("T/G/C")});
        view->setTimeMode(TimeMode::Pc);
        tab.resize(1400, 300);
        tab.show();
        QVERIFY(QTest::qWaitForWindowExposed(&tab));
        view->setView(0, 10000000);

        /* Взяли первый луч и держим над нижней половиной второго: линия между вторым и третьим. */
        QTest::mousePress(view, Qt::LeftButton, Qt::NoModifier, QPoint(40, nameY(0)));
        sendMove(*view, QPoint(40, nameY(1, 20)), Qt::LeftButton);

        const QImage image = view->grab().toImage();

        if (image.width() == view->width()) {
            const int y = kRuler + 2 * 28;

            QCOMPARE(image.pixelColor(20, y), QColor(Qt::white));
            QCOMPARE(image.pixelColor(kNameWidth + 100, y), QColor(Qt::white));
        }

        const QString shots = qEnvironmentVariable("UNIMON_TEST_SHOTS");

        if (!shots.isEmpty()) {
            QDir().mkpath(shots);
            tab.grab().save(QDir(shots).filePath(QStringLiteral("plottab-rowdrag.png")));
        }

        QTest::mouseRelease(view, Qt::LeftButton, Qt::NoModifier, QPoint(40, nameY(1, 20)));
        QCOMPARE(view->tracePaths(), QStringList({QStringLiteral("T/G/B"), QStringLiteral("T/G/A"), QStringLiteral("T/G/C")}));

        /* После отпускания линии нет. */
        const QImage after = view->grab().toImage();

        if (after.width() == view->width()) {
            QVERIFY(after.pixelColor(20, kRuler + 2 * 28) != QColor(Qt::white));
        }
    }

    /* Перечисление со словарём IDLE, RUN, STOP: для поиска и измерений. */
    static SignalDesc runStopDesc()
    {
        auto dict = std::make_shared<EnumDict>();
        SignalDesc desc;

        dict->names = {{0, QStringLiteral("IDLE")}, {1, QStringLiteral("RUN")}, {2, QStringLiteral("STOP")}};
        desc.kind = ValueKind::Enum;
        desc.bitWidth = 8;
        desc.dict = dict;

        return desc;
    }

    static SignalDesc numberDesc(const double scale = 1.0, const QString &unit = QString())
    {
        SignalDesc desc;

        desc.kind = ValueKind::Unsigned;
        desc.bitWidth = 16;
        desc.scale = scale;
        desc.unit = unit;

        return desc;
    }

    void cursorMeasurementsShowValuesDifferenceAndChanges()
    {
        Fixture f;
        PlotTab tab(&f.registry);
        WaveformView &view = *tab.view();
        QSignalSpy status(&view, &WaveformView::statusChanged);

        f.addDesc(QStringLiteral("N"), numberDesc(), {{2.0, 10}, {3.0, 12}, {4.0, 15}, {6.0, 7}});
        f.addDesc(QStringLiteral("E"), runStopDesc(), {{2.0, 1}, {5.0, 2}});
        f.addDesc(QStringLiteral("V"), numberDesc(0.5, QStringLiteral("V")), {{2.0, 10}, {4.0, 15}});
        view.addSignals({QStringLiteral("T/G/N"), QStringLiteral("T/G/E"), QStringLiteral("T/G/V")});
        view.setTimeMode(TimeMode::Pc);
        tab.resize(kNameWidth + 1000 + 40, 300);
        view.setView(0, 10000000);

        /* Без курсоров и с одним - измерения нет. */
        QCOMPARE(view.traceMeasureText(0), QString());
        QCOMPARE(view.traceChangeCount(0), -1);
        view.placeCursorAt(0, 2500000);
        QCOMPARE(view.traceMeasureText(0), QString());

        /* Оба курсора: значения, разность у чисел и смены между ними (3 с и 4 с). */
        view.placeCursorAt(1, 4500000);
        QCOMPARE(view.traceMeasureText(0), QStringLiteral("10 → 15 · Δ +5 · 2 смены"));
        QCOMPARE(view.traceChangeCount(0), 2);
        QCOMPARE(view.traceMeasureText(1), QStringLiteral("RUN → RUN · 0 смен"));
        QCOMPARE(view.traceMeasureText(2), QStringLiteral("5 V → 7.5 V · Δ +2.5 V · 1 смена"));

        /* Смена ровно на X2 считается, ровно на X1 - нет: между курсорами одна смена, со 2 до 5 с. */
        view.placeCursorAt(0, 2000000);
        view.placeCursorAt(1, 5000000);
        QCOMPARE(view.traceMeasureText(1), QStringLiteral("RUN → STOP · 1 смена"));

        /* X2 левее X1: разность - X2 минус X1, смены - между ними. */
        view.placeCursorAt(0, 4500000);
        view.placeCursorAt(1, 2500000);
        QCOMPARE(view.traceMeasureText(0), QStringLiteral("15 → 10 · Δ -5 · 2 смены"));

        /* До первого отсчёта значение неизвестно; появление значения - не смена. */
        view.placeCursorAt(1, 1500000);
        QCOMPARE(view.traceMeasureText(0), QStringLiteral("15 → — · 2 смены"));
        QCOMPARE(view.traceChangeCount(0), 2);

        /* Данные изменились - измерение пересчитано, хотя курсоры не двигались. */
        view.placeCursorAt(0, 2500000);
        view.placeCursorAt(1, 8500000);
        QCOMPARE(view.traceChangeCount(0), 3);
        f.registry.signal(f.registry.findSignal(QStringLiteral("T/G/N"))).series.append(8000000, 8000000, 20, f.generation);
        QCOMPARE(view.traceChangeCount(0), 3);
        f.registry.touch();
        QCOMPARE(view.traceChangeCount(0), 4);

        /* Выбранный луч - измерение целиком и в строке статуса; общий ΔT на месте. */
        tab.show();
        QVERIFY(QTest::qWaitForWindowExposed(&tab));
        view.placeCursorAt(0, 4500000);
        view.placeCursorAt(1, 6500000);
        sendPress(view, QPoint(40, nameY(0)));
        sendRelease(view, QPoint(40, nameY(0)));
        QVERIFY2(status.last()[0].toString().contains(QStringLiteral("ΔT = 2.00 с")), qPrintable(status.last()[0].toString()));
        QVERIFY2(status.last()[0].toString().contains(QStringLiteral("G/N: 15 → 7, Δ -8 · 1 смена")),
                 qPrintable(status.last()[0].toString()));

        view.placeCursorAt(0, 2500000);
        saveShot(tab, QStringLiteral("measure-dark"));
        view.setDarkTheme(false);
        saveShot(tab, QStringLiteral("measure-light"));
    }

    void changeCountOnLongHistoryUsesIndices()
    {
        Fixture f;
        WaveformView view(&f.registry);
        const int id = f.addDesc(QStringLiteral("N"), numberDesc(), {});
        SignalSeries &series = f.registry.signal(id).series;

        /* 200 тыс. смен между 1 и 9 с: каждые 40 мкс. */
        for (int i = 0; i < 200000; i++) {
            series.append(1000000 + TimeUs(i) * 40, 1000000 + TimeUs(i) * 40, i & 1, f.generation);
        }

        view.addSignals({QStringLiteral("T/G/N")});
        view.setTimeMode(TimeMode::Pc);
        view.placeCursorAt(0, 1000000);
        view.placeCursorAt(1, 9000000);
        QCOMPARE(view.traceChangeCount(0), 199999);

        /*
         * Сотня новых положений курсора: на каждое - деления пополам, а не проход истории.
         * Проход по 200 тыс. отсчётов сто раз занял бы заметно больше 50 мс.
         */
        QElapsedTimer timer;

        timer.start();

        for (int k = 0; k < 100; k++) {
            view.placeCursorAt(1, 9000000 - 20 - k * 40);
            QCOMPARE(view.traceChangeCount(0), 199999 - k);
        }

        QVERIFY2(timer.elapsed() < 50, qPrintable(QString::number(timer.elapsed())));
    }

    void arrowKeysStepThroughValueChanges()
    {
        Fixture f;
        WaveformView view(&f.registry);
        InputShield shield(&view);
        QSignalSpy status(&view, &WaveformView::statusChanged);

        f.addDesc(QStringLiteral("N"), numberDesc(), {{2.0, 10}, {3.0, 12}, {4.0, 15}, {6.0, 7}});
        view.addSignals({QStringLiteral("T/G/N")});
        view.setTimeMode(TimeMode::Pc);
        view.resize(kNameWidth + 1000 + 40, 300);
        view.setView(0, 10000000);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        TimeUs t = 0;

        /* Луч не выбран: курсор не ставится, в статусе подсказка. */
        sendKey(view, Qt::Key_Right);
        QVERIFY(!view.cursor(0));
        QVERIFY(status.last()[0].toString().contains(QStringLiteral("Выберите луч")));

        sendPress(view, QPoint(40, nameY(0)));
        sendRelease(view, QPoint(40, nameY(0)));
        QCOMPARE(view.selectedTrace(), 0);
        QVERIFY(!status.last()[0].toString().contains(QStringLiteral("Выберите луч")));

        /* Без X1 - от середины окна (5 с): правее смена на 6 с. */
        sendKey(view, Qt::Key_Right);
        QVERIFY(view.cursor(0, &t));
        QCOMPARE(t, TimeUs(6000000));

        /* Правее смен нет: курсор стоит, подсказка в статусе. */
        sendKey(view, Qt::Key_Right);
        QVERIFY(view.cursor(0, &t));
        QCOMPARE(t, TimeUs(6000000));
        QVERIFY(status.last()[0].toString().contains(QStringLiteral("Правее смен значения нет")));

        sendKey(view, Qt::Key_Left);
        QVERIFY(view.cursor(0, &t));
        QCOMPARE(t, TimeUs(4000000));
        sendKey(view, Qt::Key_Left);
        QVERIFY(view.cursor(0, &t));
        QCOMPARE(t, TimeUs(3000000));

        /* Shift - то же для X2, X1 не трогается. */
        sendKey(view, Qt::Key_Right, Qt::ShiftModifier);
        QVERIFY(view.cursor(1, &t));
        QCOMPARE(t, TimeUs(6000000));
        QVERIFY(view.cursor(0, &t));
        QCOMPARE(t, TimeUs(3000000));
        sendKey(view, Qt::Key_Left, Qt::ShiftModifier);
        QVERIFY(view.cursor(1, &t));
        QCOMPARE(t, TimeUs(4000000));

        /* Смена вне окна: окно встаёт на неё серединой, слежение выключено. */
        view.setView(0, 1000000);
        view.setFollow(true);
        view.setView(0, 1000000);
        sendKey(view, Qt::Key_Right);
        QVERIFY(view.cursor(0, &t));
        QCOMPARE(t, TimeUs(4000000));
        QVERIFY(!view.follow());
        QCOMPARE(view.viewStart(), TimeUs(3500000));
        QCOMPARE(view.viewSpan(), TimeUs(1000000));

        /* Смена в окне: окно стоит. */
        view.setView(0, 10000000);
        sendKey(view, Qt::Key_Right);
        QVERIFY(view.cursor(0, &t));
        QCOMPARE(t, TimeUs(6000000));
        QCOMPARE(view.viewStart(), TimeUs(0));
    }

    void shiftDragZoomsToSelection()
    {
        StoppedRegistry registry(20000000);
        WaveformView view(&registry);
        InputShield shield(&view);

        view.resize(kNameWidth + 1000 + 40, 300);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QVERIFY(view.follow());

        const TimeUs start = view.viewStart();
        const TimeUs span = view.viewSpan();
        const int y = 150;

        /* Узкое выделение - дрогнувшая рука: окно не меняется, слежение идёт. */
        sendPress(view, QPoint(kNameWidth + 100, y), Qt::LeftButton, Qt::ShiftModifier);
        sendMove(view, QPoint(kNameWidth + 103, y), Qt::LeftButton, Qt::ShiftModifier);
        sendRelease(view, QPoint(kNameWidth + 103, y), Qt::LeftButton, Qt::ShiftModifier);
        QVERIFY(view.follow());
        QCOMPARE(view.viewSpan(), span);

        /* Esc посреди выделения отменяет его. */
        sendPress(view, QPoint(kNameWidth + 100, y), Qt::LeftButton, Qt::ShiftModifier);
        sendMove(view, QPoint(kNameWidth + 400, y), Qt::LeftButton, Qt::ShiftModifier);
        sendKey(view, Qt::Key_Escape);
        sendRelease(view, QPoint(kNameWidth + 400, y), Qt::LeftButton, Qt::ShiftModifier);
        QVERIFY(view.follow());
        QCOMPARE(view.viewSpan(), span);

        /* Протяжка справа налево: окно - выделенный участок, слежение выключено, окно не сдвинуто протяжкой. */
        const TimeUs from = timeAtX(view, kNameWidth + 200);
        const TimeUs to = timeAtX(view, kNameWidth + 500);

        sendPress(view, QPoint(kNameWidth + 500, y), Qt::LeftButton, Qt::ShiftModifier);
        sendMove(view, QPoint(kNameWidth + 300, y), Qt::LeftButton, Qt::ShiftModifier);
        sendMove(view, QPoint(kNameWidth + 200, y), Qt::LeftButton, Qt::ShiftModifier);
        QCOMPARE(view.viewStart(), start);

        const QImage image = view.grab().toImage();

        if (image.width() == view.width()) {
            /* Полупрозрачная полоса над пустым графиком: там уже не фон. */
            QVERIFY(image.pixelColor(kNameWidth + 350, y) != image.pixelColor(kNameWidth + 700, y));
        }

        saveShot(view, QStringLiteral("selection"));
        sendRelease(view, QPoint(kNameWidth + 200, y), Qt::LeftButton, Qt::ShiftModifier);
        QVERIFY(!view.follow());
        QCOMPARE(view.viewStart(), from);
        QCOMPARE(view.viewSpan(), to - from);

        /* Отпускание досталось не нам: движение без кнопки выделение отменяет. */
        const TimeUs zoomed = view.viewSpan();

        sendPress(view, QPoint(kNameWidth + 100, y), Qt::LeftButton, Qt::ShiftModifier);
        sendMove(view, QPoint(kNameWidth + 600, y), Qt::LeftButton, Qt::ShiftModifier);
        sendMove(view, QPoint(kNameWidth + 610, y), Qt::NoButton);
        sendRelease(view, QPoint(kNameWidth + 610, y));
        QCOMPARE(view.viewSpan(), zoomed);

        /* Без Shift левая кнопка по-прежнему сдвигает окно. */
        const TimeUs before = view.viewStart();

        sendPress(view, QPoint(kNameWidth + 500, y));
        sendMove(view, QPoint(kNameWidth + 510, y), Qt::LeftButton);
        sendMove(view, QPoint(kNameWidth + 600, y), Qt::LeftButton);
        sendRelease(view, QPoint(kNameWidth + 600, y));
        QVERIFY(view.viewStart() < before);
        QCOMPARE(view.viewSpan(), zoomed);
    }

    void groupingKeepsDeviceTracesTogether()
    {
        Fixture f;
        PlotTab tab(&f.registry);
        WaveformView &view = *tab.view();
        InputShield shield(&view);
        const QString a = QStringLiteral("T/G/A");
        const QString b = QStringLiteral("U/G/B");
        const QString c = QStringLiteral("T/G/C");
        const QString d = QStringLiteral("U/G/D");

        f.add(QStringLiteral("A"), ValueKind::Enum, 1, 2);
        f.addOn(QStringLiteral("U"), QStringLiteral("B"), {{2.0, 1}, {6.0, 3}});
        f.add(QStringLiteral("C"), ValueKind::Bool, 0, 1);
        f.addOn(QStringLiteral("U"), QStringLiteral("D"), {{3.0, 5}});
        view.addSignals({a, b, c, d});
        view.setTimeMode(TimeMode::Pc);
        tab.resize(kNameWidth + 1000 + 40, 400);
        view.setView(0, 10000000);
        tab.show();
        QVERIFY(QTest::qWaitForWindowExposed(&tab));

        auto *button = tab.findChild<QToolButton *>(QStringLiteral("groupButton"));

        QVERIFY(button);
        QVERIFY(button->isCheckable());
        QVERIFY(!button->icon().isNull());
        QVERIFY(!view.grouped());

        /* Без группировки - как раньше: строки по порядку списка, заголовков нет, имена полные. */
        QCOMPARE(view.traceRect(1).top(), view.traceRect(0).bottom() + 1);
        QVERIFY(view.groupHeaderRect(QStringLiteral("T")).isEmpty());
        QCOMPARE(view.traceDisplayName(0), a);

        button->click();
        QVERIFY(view.grouped());

        /* Заголовок T, A, C, заголовок U, B, D: группы - в порядке первого луча устройства. */
        const QRect headerT = view.groupHeaderRect(QStringLiteral("T"));
        const QRect headerU = view.groupHeaderRect(QStringLiteral("U"));

        QCOMPARE(headerT.top(), kRuler);
        QCOMPARE(view.traceRect(0).top(), headerT.bottom() + 1);
        QCOMPARE(view.traceRect(2).top(), view.traceRect(0).bottom() + 1);
        QCOMPARE(headerU.top(), view.traceRect(2).bottom() + 1);
        QCOMPARE(view.traceRect(1).top(), headerU.bottom() + 1);
        QCOMPARE(view.traceRect(3).top(), view.traceRect(1).bottom() + 1);

        /* Сам список лучей не переставлен: его и сохраняют в рабочем пространстве. */
        QCOMPARE(view.tracePaths(), QStringList({a, b, c, d}));
        QCOMPARE(view.traceDisplayName(0), QStringLiteral("G/A"));

        /* Строка луча ведёт к своему лучу: щелчок по имени B выбирает B. */
        sendPress(view, QPoint(40, view.traceRect(1).center().y()));
        sendRelease(view, QPoint(40, view.traceRect(1).center().y()));
        QCOMPARE(view.selectedTrace(), 1);
        saveShot(tab, QStringLiteral("grouped-dark"));

        /* Щелчок по заголовку сворачивает группу в одну строку; выбранный в ней луч перестаёт быть выбранным. */
        sendPress(view, QPoint(40, headerU.center().y()));
        sendRelease(view, QPoint(40, headerU.center().y()));
        QVERIFY(view.groupCollapsed(QStringLiteral("U")));
        QVERIFY(view.traceRect(1).isEmpty());
        QVERIFY(view.traceRect(3).isEmpty());
        QCOMPARE(view.groupHeaderRect(QStringLiteral("U")), headerU);
        QCOMPARE(view.selectedTrace(), -1);
        saveShot(tab, QStringLiteral("grouped-collapsed"));

        sendPress(view, QPoint(40, headerU.center().y()));
        sendRelease(view, QPoint(40, headerU.center().y()));
        QVERIFY(!view.groupCollapsed(QStringLiteral("U")));
        QCOMPARE(view.traceRect(1).top(), headerU.bottom() + 1);

        /* D - над B: перестановка внутри группы. */
        const auto drag = [&view](const int row, const int y) {
            const int from = view.traceRect(row).center().y();

            sendPress(view, QPoint(40, from));
            sendMove(view, QPoint(40, (from + y) / 2), Qt::LeftButton);
            sendMove(view, QPoint(40, y), Qt::LeftButton);
            sendRelease(view, QPoint(40, y));
        };

        /* Лучи меняются местами в списке только на местах своей группы: чужие лучи и порядок групп не трогаются. */
        drag(3, view.traceRect(1).top() + 3);
        QCOMPARE(view.tracePaths(), QStringList({a, d, c, b}));
        QCOMPARE(view.selectedTrace(), 1);
        QVERIFY(view.traceRect(1).top() < view.traceRect(3).top());

        /* A утащили в группу U: он остаётся в своей группе, в её конце; группа T по-прежнему первая. */
        drag(0, view.traceRect(3).bottom() - 2);
        QCOMPARE(view.tracePaths(), QStringList({c, d, a, b}));
        QCOMPARE(view.selectedTrace(), 2);
        QCOMPARE(view.groupHeaderRect(QStringLiteral("T")).top(), kRuler);
        QVERIFY(view.traceRect(0).top() < view.traceRect(2).top());
        QVERIFY(view.traceRect(2).bottom() < view.groupHeaderRect(QStringLiteral("U")).top());

        /* Список восстанавливается в тот же вид. */
        const QVector<TraceConfig> configs = view.traceConfigs();
        const QRect before = view.traceRect(2);

        view.setTraceConfigs(configs);
        QCOMPARE(view.tracePaths(), QStringList({c, d, a, b}));
        QCOMPARE(view.traceRect(2), before);

        /* Выключили - всё по списку, без заголовков; имена снова полные (устройства разные). */
        button->click();
        QVERIFY(!view.grouped());
        QCOMPARE(view.traceRect(0).top(), kRuler);
        QCOMPARE(view.traceRect(3).top(), view.traceRect(2).bottom() + 1);
        QCOMPARE(view.traceDisplayName(0), c);
    }

    void shortNamesForSingleDeviceWithFullPathInTooltip()
    {
        Fixture f;
        WaveformView view(&f.registry);

        f.add(QStringLiteral("A"), ValueKind::Unsigned, 1, 2);
        view.addSignals({QStringLiteral("T/G/A"), QStringLiteral("T/K_OK/STATE")});
        view.resize(kNameWidth + 600, 300);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        /* Устройство у всех одно: имя без него. */
        QCOMPARE(view.traceDisplayName(0), QStringLiteral("G/A"));
        QCOMPARE(view.traceDisplayName(1), QStringLiteral("K_OK/STATE"));

        /* Полный путь - в подсказке над именем. */
        const QPoint pos(40, nameY(1));
        QHelpEvent help(QEvent::ToolTip, pos, view.mapToGlobal(pos));

        QApplication::sendEvent(&view, &help);
        QTRY_VERIFY(QToolTip::isVisible());
        QCOMPARE(QToolTip::text(), QStringLiteral("T/K_OK/STATE"));
        QToolTip::hideText();
        saveShot(view, QStringLiteral("short-names"));

        /* Появилось второе устройство - имена полные. */
        view.addSignals({QStringLiteral("U/G/B")});
        QCOMPARE(view.traceDisplayName(0), QStringLiteral("T/G/A"));
        QCOMPARE(view.traceDisplayName(2), QStringLiteral("U/G/B"));

        /* Группировка: устройство написано в заголовке, в именах его нет. */
        view.setGrouped(true);
        QCOMPARE(view.traceDisplayName(2), QStringLiteral("G/B"));
    }

    void findValueStartFindsSegmentStarts()
    {
        Fixture f;
        const int e = f.addDesc(QStringLiteral("E"), runStopDesc(), {{2.0, 1}, {3.0, 2}, {4.0, 1}, {6.0, 0}});
        const int n = f.addDesc(QStringLiteral("N"), numberDesc(0.5, QStringLiteral("V")),
                                {{2.0, 20}, {3.0, 24}, {4.0, 30}, {6.0, 14}});
        const int t = f.addText(QStringLiteral("S"), {{2.0, QStringLiteral("alpha")}, {3.0, QStringLiteral("beta")},
                                                     {4.0, QStringLiteral("Alphabet")}});
        const DeviceClock &clock = f.registry.device(0).clock;
        TimeUs found = 0;

        const auto find = [&](const int id, const ValueQuery &query, const double from, const bool forward,
                              const bool inclusive) -> double {
            const SignalInfo &s = f.registry.signal(id);
            const TraceReader reader(s.series, clock, TimeMode::Pc);

            if (!findValueStart(reader, s, query, static_cast<TimeUs>(from * 1e6), forward, inclusive, found)) {
                return -1.0;
            }

            return static_cast<double>(found) / 1e6;
        };

        /* Перечисление: RUN на 2 и 4 с. */
        ValueQuery run;

        run.code = 1;
        QCOMPARE(find(e, run, 0.0, true, false), 2.0);
        QCOMPARE(find(e, run, 2.0, true, true), 2.0);
        QCOMPARE(find(e, run, 2.0, true, false), 4.0);
        QCOMPARE(find(e, run, 4.0, true, false), -1.0);
        QCOMPARE(find(e, run, 5.0, false, false), 4.0);
        QCOMPARE(find(e, run, 4.0, false, false), 2.0);
        QCOMPARE(find(e, run, 4.0, false, true), 4.0);

        /* "Не RUN": STOP на 3 с, IDLE на 6 с. */
        run.op = ValueQuery::Op::NotEqual;
        QCOMPARE(find(e, run, 0.0, true, false), 3.0);
        QCOMPARE(find(e, run, 3.0, true, false), 6.0);

        /* Числа - в показываемых единицах (0.5 В на код): 10, 12, 15, 7 В. */
        ValueQuery number;

        number.op = ValueQuery::Op::Greater;
        number.number = 11.0;

        /* Больше 11 В - с 3 с; на 4 с отрезок продолжается, нового начала там нет. */
        QCOMPARE(find(n, number, 0.0, true, false), 3.0);
        QCOMPARE(find(n, number, 3.0, true, false), -1.0);

        number.op = ValueQuery::Op::Less;
        QCOMPARE(find(n, number, 2.5, true, false), 6.0);
        QCOMPARE(find(n, number, 6.0, false, false), 2.0);

        number.op = ValueQuery::Op::Equal;
        number.number = 12.0;
        QCOMPARE(find(n, number, 0.0, true, false), 3.0);
        number.number = 15.0;
        QCOMPARE(find(n, number, 0.0, true, false), 4.0);
        number.number = 7.0;
        QCOMPARE(find(n, number, 0.0, true, false), 6.0);
        number.op = ValueQuery::Op::NotEqual;
        number.number = 10.0;
        QCOMPARE(find(n, number, 0.0, true, false), 3.0);

        /* Текст: подстрока без учёта регистра. */
        ValueQuery text;

        text.op = ValueQuery::Op::Contains;
        text.text = QStringLiteral("ALPHA");
        QCOMPARE(find(t, text, 0.0, true, false), 2.0);
        QCOMPARE(find(t, text, 2.0, true, false), 4.0);
        text.text = QStringLiteral("gamma");
        QCOMPARE(find(t, text, 0.0, true, false), -1.0);
    }

    void findValueMovesX1AndShowsIt()
    {
        Fixture f;
        WaveformView view(&f.registry);
        QSignalSpy status(&view, &WaveformView::statusChanged);

        f.addDesc(QStringLiteral("E"), runStopDesc(), {{2.0, 1}, {3.0, 2}, {4.0, 1}, {6.0, 2}});
        view.addSignals({QStringLiteral("T/G/E")});
        view.setTimeMode(TimeMode::Pc);
        view.resize(kNameWidth + 1000 + 40, 300);
        view.setView(0, 1000000);

        ValueQuery stop;
        TimeUs t = 0;

        stop.code = 2;

        /* Без X1 - от начала окна; найденное вне окна - окно встаёт на него серединой. */
        QVERIFY(view.findValue(0, stop, true));
        QVERIFY(view.cursor(0, &t));
        QCOMPARE(t, TimeUs(3000000));
        QCOMPARE(view.viewStart(), TimeUs(2500000));
        QVERIFY(!view.follow());

        QVERIFY(view.findValue(0, stop, true));
        QVERIFY(view.cursor(0, &t));
        QCOMPARE(t, TimeUs(6000000));

        /* Дальше нет: X1 на месте, сообщение в статусе. */
        QVERIFY(!view.findValue(0, stop, true));
        QVERIFY(view.cursor(0, &t));
        QCOMPARE(t, TimeUs(6000000));
        QVERIFY2(status.last()[0].toString().contains(QStringLiteral("такого значения нет")),
                 qPrintable(status.last()[0].toString()));

        QVERIFY(view.findValue(0, stop, false));
        QVERIFY(view.cursor(0, &t));
        QCOMPARE(t, TimeUs(3000000));
        QVERIFY(!status.last()[0].toString().contains(QStringLiteral("такого значения нет")));
    }

    void findDialogFromTraceMenu()
    {
        Fixture f;
        WaveformView view(&f.registry);

        f.addDesc(QStringLiteral("E"), runStopDesc(), {{2.0, 1}, {3.0, 2}, {4.0, 1}, {6.0, 2}});
        f.addDesc(QStringLiteral("N"), numberDesc(0.5, QStringLiteral("V")), {{2.0, 20}, {3.0, 24}, {4.0, 30}});
        view.addSignals({QStringLiteral("T/G/E"), QStringLiteral("T/G/N")});
        view.setTimeMode(TimeMode::Pc);
        view.resize(kNameWidth + 1000 + 40, 300);
        view.setView(0, 10000000);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));

        /* Меню луча по правой кнопке на имени: "Найти значение..." открывает диалог. */
        chooseMenuItem(QStringLiteral("Найти значение"));
        sendPress(view, QPoint(40, nameY(0)), Qt::RightButton);
        sendRelease(view, QPoint(40, nameY(0)), Qt::RightButton);

        QDialog *dialog = nullptr;

        QTRY_VERIFY((dialog = view.findChild<QDialog *>(QStringLiteral("findValueDialog"))) != nullptr);

        /* У перечисления - список имён значений. */
        auto *values = dialog->findChild<QComboBox *>(QStringLiteral("findValues"));

        QVERIFY(values && values->isVisibleTo(dialog));
        QCOMPARE(values->count(), 3);
        values->setCurrentIndex(values->findText(QStringLiteral("STOP (2)")));
        QVERIFY(values->currentIndex() >= 0);

        dialog->findChild<QPushButton *>(QStringLiteral("findNext"))->click();

        TimeUs t = 0;

        QVERIFY(view.cursor(0, &t));
        QCOMPARE(t, TimeUs(3000000));
        dialog->findChild<QPushButton *>(QStringLiteral("findNext"))->click();
        QVERIFY(view.cursor(0, &t));
        QCOMPARE(t, TimeUs(6000000));
        dialog->findChild<QPushButton *>(QStringLiteral("findNext"))->click();
        QVERIFY(!dialog->findChild<QLabel *>(QStringLiteral("findMessage"))->text().isEmpty());
        dialog->findChild<QPushButton *>(QStringLiteral("findPrevious"))->click();
        QVERIFY(view.cursor(0, &t));
        QCOMPARE(t, TimeUs(3000000));
        dialog->close();
        QTRY_VERIFY(!view.findChild<QDialog *>(QStringLiteral("findValueDialog")));

        /* У чисел - условие и число в показываемых единицах, дробь и через запятую. */
        view.clearCursors();
        chooseMenuItem(QStringLiteral("Найти значение"));
        sendPress(view, QPoint(40, nameY(1)), Qt::RightButton);
        sendRelease(view, QPoint(40, nameY(1)), Qt::RightButton);
        QTRY_VERIFY((dialog = view.findChild<QDialog *>(QStringLiteral("findValueDialog"))) != nullptr);

        auto *op = dialog->findChild<QComboBox *>(QStringLiteral("findOp"));
        auto *input = dialog->findChild<QLineEdit *>(QStringLiteral("findInput"));

        QVERIFY(op && input);
        op->setCurrentIndex(op->findText(QStringLiteral(">")));
        input->setText(QStringLiteral("12,5"));
        dialog->findChild<QPushButton *>(QStringLiteral("findNext"))->click();
        QVERIFY(view.cursor(0, &t));
        QCOMPARE(t, TimeUs(4000000));

        input->setText(QStringLiteral("abc"));
        dialog->findChild<QPushButton *>(QStringLiteral("findPrevious"))->click();
        QCOMPARE(dialog->findChild<QLabel *>(QStringLiteral("findMessage"))->text(), QStringLiteral("Введите число"));
        dialog->close();
    }

    void bookmarksArePlacedNavigatedAndCleared()
    {
        Fixture f;
        PlotTab tab(&f.registry);
        WaveformView &view = *tab.view();
        InputShield shield(&view);
        QSignalSpy changed(view.marks(), &MarkStore::changed);

        f.add(QStringLiteral("A"), ValueKind::Enum, 1, 2);
        view.addSignals({QStringLiteral("T/G/A")});
        view.setTimeMode(TimeMode::Pc);
        tab.resize(kNameWidth + 1000 + 40, 250);
        view.setView(0, 2000000);
        tab.show();
        QVERIFY(QTest::qWaitForWindowExposed(&tab));

        /* По времени, независимо от порядка добавления. */
        QVERIFY(view.addPointMark(7000000, QString(), QStringLiteral("конец")) > 0);
        QVERIFY(view.addPointMark(3000000, QString(), QStringLiteral("начало")) > 0);
        QCOMPARE(view.marks()->marks().size(), 2);
        QCOMPARE(view.marks()->marks()[1].text, QStringLiteral("конец"));
        QCOMPARE(changed.count(), 2);

        /* Ctrl+стрелки: окно серединой на закладку, слежение выключено. */
        view.setFollow(true);
        view.setView(0, 2000000);
        sendKey(view, Qt::Key_Right, Qt::ControlModifier);
        QCOMPARE(view.viewStart(), TimeUs(2000000));
        QVERIFY(!view.follow());
        sendKey(view, Qt::Key_Right, Qt::ControlModifier);
        QCOMPARE(view.viewStart(), TimeUs(6000000));
        sendKey(view, Qt::Key_Right, Qt::ControlModifier);
        QCOMPARE(view.viewStart(), TimeUs(6000000));
        sendKey(view, Qt::Key_Left, Qt::ControlModifier);
        QCOMPARE(view.viewStart(), TimeUs(2000000));

        /* Ctrl со стрелкой курсоры не трогает. */
        QVERIFY(!view.cursor(0));

        /* B ставит закладку в X1, с подписью из запроса. */
        view.setView(0, 10000000);
        view.placeCursorAt(0, 5000000);
        answerInputDialog(QStringLiteral("пуск"));
        sendKey(view, Qt::Key_B);
        QCOMPARE(view.marks()->marks().size(), 3);
        QCOMPARE(view.marks()->marks()[1].start, TimeUs(5000000));
        QCOMPARE(view.marks()->marks()[1].text, QStringLiteral("пуск"));

        /* Двойной щелчок по шкале - закладка там (подпись можно не давать), X1 остаётся, где был. */
        view.addPointMark(5100000, QString(), QStringLiteral("очень длинная подпись, которая не помещается до соседа"));

        const int x = kNameWidth + 800;
        const TimeUs at = timeAtX(view, x);

        answerInputDialog(QString());
        sendPress(view, QPoint(x, 10));
        sendRelease(view, QPoint(x, 10));
        sendMouse(view, QEvent::MouseButtonDblClick, QPoint(x, 10), Qt::LeftButton);
        sendRelease(view, QPoint(x, 10));

        TimeUs t = 0;

        QCOMPARE(view.marks()->marks().size(), 5);
        QCOMPARE(view.marks()->marks()[4].start, at);
        QVERIFY(view.marks()->marks()[4].text.isEmpty());
        QVERIFY(view.cursor(0, &t));
        QCOMPARE(t, TimeUs(5000000));

        const QImage image = view.grab().toImage();

        if (image.width() == view.width()) {
            /* Флажок на шкале: цвет закладки, а не шкалы. */
            QVERIFY(image.pixelColor(x + 3, 3) != image.pixelColor(x + 40, 3));
        }

        saveShot(tab, QStringLiteral("bookmarks-dark"));
        view.setDarkTheme(false);
        saveShot(tab, QStringLiteral("bookmarks-light"));
        view.setDarkTheme(true);

        /* Правая кнопка по флажку - меню закладки, курсор X2 при этом не ставится. */
        chooseMenuItem(QStringLiteral("Удалить"));
        sendPress(view, QPoint(x + 2, 6), Qt::RightButton);
        sendRelease(view, QPoint(x + 2, 6), Qt::RightButton);
        QTRY_COMPARE(view.marks()->marks().size(), 4);
        QVERIFY(!view.cursor(1));

        /* Правая кнопка по шкале мимо флажков по-прежнему ставит X2. */
        sendPress(view, QPoint(kNameWidth + 50, 20), Qt::RightButton);
        sendRelease(view, QPoint(kNameWidth + 50, 20), Qt::RightButton);
        QVERIFY(view.cursor(1));

        Mark renamed = view.marks()->marks()[0];

        renamed.text = QStringLiteral("старт");
        view.marks()->update(renamed);
        QCOMPARE(view.marks()->marks()[0].text, QStringLiteral("старт"));
        view.marks()->remove(view.marks()->marks()[0].id);
        QCOMPARE(view.marks()->marks().size(), 3);

        /* Новый захват: закладки снимаются, как курсоры. */
        f.registry.reset();
        QVERIFY(view.marks()->marks().isEmpty());
        QVERIFY(!view.cursor(0));
    }

    void lightThemeRepaintsWithOwnColors()
    {
        Fixture f;
        PlotTab tab(&f.registry);
        WaveformView &view = *tab.view();

        f.add(QStringLiteral("A"), ValueKind::Enum, 1, 2);
        f.add(QStringLiteral("B"), ValueKind::Bool, 0, 1);
        f.add(QStringLiteral("C"), ValueKind::Unsigned, 3, 4);
        f.addDesc(QStringLiteral("F"), [] {
            SignalDesc desc;

            desc.kind = ValueKind::Float;
            desc.bitWidth = 64;
            return desc;
        }(), {{2.0, encodeDouble(1.5)}, {4.0, encodeDouble(-2.0)}, {6.0, encodeDouble(0.5)}});
        f.addOn(QStringLiteral("U"), QStringLiteral("D"), {{2.5, 1}, {7.0, 2}});
        view.addSignals({QStringLiteral("T/G/A"), QStringLiteral("T/G/B"), QStringLiteral("T/G/C"),
                         QStringLiteral("T/G/F"), QStringLiteral("U/G/D")});
        view.setTimeMode(TimeMode::Pc);
        tab.resize(kNameWidth + 1000 + 40, 330);
        view.setView(0, 10000000);
        view.placeCursorAt(0, 2500000);
        view.placeCursorAt(1, 5500000);
        view.addPointMark(8000000, QString(), QStringLiteral("метка"));
        tab.show();
        QVERIFY(QTest::qWaitForWindowExposed(&tab));

        QVERIFY(view.darkTheme());

        /* Справа внизу пустой график: там фон. */
        const QPoint empty(view.width() - 60, view.height() - 40);
        const QImage dark = view.grab().toImage();

        saveShot(tab, QStringLiteral("theme-dark"));
        view.setDarkTheme(false);
        QVERIFY(!view.darkTheme());

        const QImage light = view.grab().toImage();

        saveShot(tab, QStringLiteral("theme-light"));

        if (dark.width() == view.width()) {
            QCOMPARE(dark.pixelColor(empty), QColor(0x1b, 0x1d, 0x21));
            QVERIFY(light.pixelColor(empty).lightness() > 230);
        }

        /* У светлой темы свои цвета состояний, темнее; тёмная - прежний ряд. */
        for (qint64 v = 0; v < 12; v++) {
            QCOMPARE(stateValueColor(v), stateValueColor(v, true));
            QVERIFY(stateValueColor(v, false).lightness() < stateValueColor(v, true).lightness() || v == 0);
        }

        QVERIFY(stateValueColor(1, false) != stateValueColor(2, false));

        /* Значки панели перерисовываются при смене палитры (смена темы окна). */
        auto *group = tab.findChild<QToolButton *>(QStringLiteral("groupButton"));
        const qint64 before = group->icon().cacheKey();
        QPalette palette = tab.palette();

        palette.setColor(QPalette::ButtonText, QColor(0x10, 0x20, 0x30));
        tab.setPalette(palette);
        QVERIFY(group->icon().cacheKey() != before);
        QVERIFY(!group->icon().isNull());
    }

    void plotTabHasHelpWithAllControls()
    {
        StoppedRegistry registry(20000000);
        PlotTab tab(&registry);
        auto *help = tab.findChild<QToolButton *>(QStringLiteral("helpButton"));

        QVERIFY(help);
        QCOMPARE(help->text(), QStringLiteral("?"));

        const QString tip = help->toolTip();

        for (const char *word : {"колесо", "Shift", "Ctrl", "B -", "Delete", "Esc", "Alt", "двойной щелчок",
                                 "Найти значение", "заголовку группы", "правая кнопка"}) {
            QVERIFY2(tip.contains(QString::fromUtf8(word)), word);
        }
    }

    /*
     * Время кадра на длинной истории: 20 лучей по 200 тыс. смен значения (раз в миллисекунду,
     * 200 с захвата). Кадр рисуется в картинку, как при слежении: окно сдвигается на пиксель.
     * Проверяется только, что рисование не падает; время пишется в вывод теста для сравнения.
     */
    void longHistoryFrameTime()
    {
        StoppedRegistry registry(200000000);
        const int d = registry.ensureDevice(QStringLiteral("T"), QStringLiteral("test"));
        const int group = registry.ensureGroup(d, QStringLiteral("G"));
        quint32 generation = 0;

        for (int k = 0; k <= 200; k++) {
            generation = registry.device(d).clock.feed(TimeUs(k) * 1000000 + 700, TimeUs(k) * 1000000).generation;
        }

        auto dict = std::make_shared<EnumDict>();

        dict->names = {{0, QStringLiteral("IDLE")}, {1, QStringLiteral("RUN")}, {2, QStringLiteral("STOP")}, {3, QStringLiteral("ERR")}};

        QStringList paths;
        QVector<TraceConfig> configs;

        for (int s = 0; s < 20; s++) {
            const QString name = QStringLiteral("S%1").arg(s);
            int id = 0;

            switch (s % 4) {
            case 0:
                id = registry.defineSignal(group, name, ValueKind::Bool, 1, nullptr);
                break;
            case 1:
                id = registry.defineSignal(group, name, ValueKind::Enum, 8, EnumDictPtr(dict));
                break;
            case 2:
                id = registry.defineSignal(group, name, ValueKind::Unsigned, 16, nullptr);
                break;
            default: {
                SignalDesc desc;

                desc.kind = ValueKind::Float;
                desc.bitWidth = 64;
                id = registry.defineSignal(group, name, desc);
                break;
            }
            }

            SignalSeries &series = registry.signal(id).series;

            for (int i = 0; i < 200000; i++) {
                const TimeUs t = TimeUs(i) * 1000 + 1000;
                qint64 value = 0;

                switch (s % 4) {
                case 0:
                    value = i & 1;
                    break;
                case 1:
                    value = i % 4;
                    break;
                case 2:
                    value = i % 1000;
                    break;
                default:
                    value = encodeDouble(std::sin(i * 0.001) * 100.0 + (i & 1));
                    break;
                }

                series.append(t + 300, t, value, generation);
            }

            paths.append(QStringLiteral("T/G/%1").arg(name));
        }

        WaveformView view(&registry);

        view.addSignals(paths);
        view.resize(kNameWidth + 1200 + 40, 20 * 72 + 80);

        QImage image(view.size(), QImage::Format_ARGB32_Premultiplied);
        const int pw = plotWidth(view);

        /* Окно 1 с (около отсчёта на пиксель), 10 с (около 10) и весь захват (около 200). */
        for (const TimeUs span : {TimeUs(1000000), TimeUs(10000000), TimeUs(200000000)}) {
            for (const TimeMode mode : {TimeMode::Device, TimeMode::Pc}) {
                view.setTimeMode(mode);
                view.setView(190000000 - span, span);
                view.render(&image);

                const int frames = 30;
                QElapsedTimer timer;

                timer.start();

                for (int f = 0; f < frames; f++) {
                    view.setView(190000000 - span + span * f / pw, span);
                    view.render(&image);
                }

                qInfo("кадр: окно %lld с, %s - %.2f мс", static_cast<long long>(span / 1000000),
                      mode == TimeMode::Device ? "время устройств" : "время ПК",
                      static_cast<double>(timer.nsecsElapsed()) / 1e6 / frames);
            }
        }
    }
};

QTEST_MAIN(TestWaveformView)
#include "tst_waveformview.moc"
