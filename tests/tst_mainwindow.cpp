/*
 * Сквозная проверка: пакеты уходят в настоящий сокет UDP, проходят поток
 * ввода-вывода, разбор и реестр и появляются в дереве главного окна.
 *
 * Если задана переменная окружения UNIMON_TEST_SHOTS, в этот каталог
 * сохраняется снимок окна.
 */

#include "testschema.h"

#include "app/engine.h"
#include "app/mainwindow.h"
#include "app/plottab.h"
#include "app/signaltreemodel.h"
#include "app/waveformview.h"

#include <QDir>
#include <QMimeData>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTreeView>
#include <QUdpSocket>
#include <QtTest>

namespace {

QPushButton *buttonByText(QWidget &root, const QString &text)
{
    for (QPushButton *b : root.findChildren<QPushButton *>()) {
        if (b->text() == text) {
            return b;
        }
    }

    return nullptr;
}

/* Свободный порт: занимаем сокетом на мгновение и отдаём. */
quint16 freePort()
{
    QUdpSocket probe;

    return probe.bind(QHostAddress(QHostAddress::LocalHost), quint16(0)) ? probe.localPort() : quint16(0);
}

QModelIndex childByName(const QAbstractItemModel *model, const QModelIndex &parent, const QString &name)
{
    for (int row = 0; row < model->rowCount(parent); row++) {
        const QModelIndex index = model->index(row, 0, parent);

        if (index.data().toString() == name) {
            return index;
        }
    }

    return QModelIndex();
}

/* Строка сигнала по пути, в какой бы группе она ни была. */
QModelIndex signalByPath(const QAbstractItemModel *model, const QString &path, const QModelIndex &parent = QModelIndex())
{
    for (int row = 0; row < model->rowCount(parent); row++) {
        const QModelIndex index = model->index(row, 0, parent);

        if (index.data(um::SignalTreeModel::PathRole).toString() == path) {
            return index;
        }

        const QModelIndex found = signalByPath(model, path, index);

        if (found.isValid()) {
            return found;
        }
    }

    return QModelIndex();
}

int checkState(const QAbstractItemModel *model, const QString &path)
{
    return signalByPath(model, path).data(Qt::CheckStateRole).toInt();
}

QString shownValue(const QAbstractItemModel *model, const QString &path)
{
    const QModelIndex index = signalByPath(model, path);

    return index.sibling(index.row(), um::SignalTreeModel::ColValue).data().toString();
}

/* "Модуль" 2A: шлёт на порт схему и одну запись CH. */
struct Module {
    quint16 port = 0;
    QUdpSocket socket;
    QElapsedTimer clock;
    uint16_t seq = 0;

    explicit Module(const quint16 target) : port(target) { clock.start(); }

    void send(const testschema::Bytes &message)
    {
        socket.writeDatagram(reinterpret_cast<const char *>(message.data()), static_cast<qint64>(message.size()),
                             QHostAddress::LocalHost, port);
    }

    void burst(const uint64_t state, const bool withSchema = true)
    {
        const uint64_t timeUs = 1000000 + static_cast<uint64_t>(clock.nsecsElapsed() / 1000);

        if (withSchema) {
            for (const testschema::Bytes &m : testschema::schemaMessages(2, seq, timeUs)) {
                send(m);
            }
        }

        testschema::DataMessage m(2, seq++, timeUs);

        m.w.begin(testschema::R_CH);
        m.w.set(testschema::F_STATE, state);
        m.w.set(testschema::F_UP, 1);
        m.w.set_int(testschema::F_ADC, 100);
        m.w.end();
        send(m.bytes());
    }
};

} // namespace

class TestMainWindow : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        /* Сеанс окна пишется в каталог настроек: в тестах он не должен быть настоящим. */
        QStandardPaths::setTestModeEnabled(true);
    }

    void init() { QFile::remove(um::Session::defaultPath()); }

    void cleanupTestCase() { QFile::remove(um::Session::defaultPath()); }

    /* Галочка в дереве - это луч на текущем графике, в обе стороны. */
    void treeChecksFollowCurrentPlot()
    {
        um::MainWindow window;

        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));

        auto *tree = window.findChild<QTreeView *>(QStringLiteral("signalTree"));
        auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("plotTabs"));
        QAbstractItemModel *model = tree->model();
        const quint16 port = freePort();
        Module module(port);
        const QString statePath = QStringLiteral("2A/CH/STATE");
        const QString adcPath = QStringLiteral("2A/CH/ADC");

        window.engine()->startUdp(port);
        QTRY_VERIFY_WITH_TIMEOUT((module.burst(1), signalByPath(model, adcPath).isValid()), 5000);

        um::WaveformView *first = window.currentPlot()->view();

        QCOMPARE(checkState(model, statePath), int(Qt::Unchecked));

        /* Галочка ставит луч и снимает его. */
        QVERIFY(model->setData(signalByPath(model, statePath), Qt::Checked, Qt::CheckStateRole));
        QCOMPARE(first->tracePaths(), QStringList({statePath}));
        QCOMPARE(checkState(model, statePath), int(Qt::Checked));

        QVERIFY(model->setData(signalByPath(model, statePath), Qt::Unchecked, Qt::CheckStateRole));
        QVERIFY(first->tracePaths().isEmpty());
        QCOMPARE(checkState(model, statePath), int(Qt::Unchecked));

        /* Луч, поставленный другим способом, тоже отмечен; убранный - нет. */
        window.addToPlot({statePath, adcPath});
        QCOMPARE(checkState(model, adcPath), int(Qt::Checked));
        first->removeTrace(0);
        QCOMPARE(checkState(model, statePath), int(Qt::Unchecked));
        QCOMPARE(checkState(model, adcPath), int(Qt::Checked));

        /* Галочки показывают текущий график: на новой вкладке лучей нет. */
        window.addPlotTab();
        QCOMPARE(checkState(model, adcPath), int(Qt::Unchecked));
        window.addToPlot({statePath});
        QCOMPARE(checkState(model, statePath), int(Qt::Checked));

        tabs->setCurrentIndex(0);
        QCOMPARE(checkState(model, statePath), int(Qt::Unchecked));
        QCOMPARE(checkState(model, adcPath), int(Qt::Checked));

        /*
         * Очистка на ходу: дерево строится заново, лучи и галочки остаются, а
         * узел, раскрытый пользователем, раскрыт снова.
         */
        const QModelIndex group = signalByPath(model, adcPath).parent();

        tree->expand(group);
        QVERIFY(tree->isExpanded(group));

        /* Поиск раскрывает найденное, но на запомненное раскрытие не влияет. */
        auto *query = window.findChild<QLineEdit *>(QStringLiteral("signalQuery"));
        const auto logicGroup = [&] { return signalByPath(model, QStringLiteral("2A/LOGIC/FSM")).parent(); };

        QVERIFY(!tree->isExpanded(logicGroup()));
        query->setText(QStringLiteral("fsm"));
        QVERIFY(tree->isExpanded(logicGroup()));
        query->clear();
        QVERIFY(!tree->isExpanded(logicGroup()));
        QVERIFY(tree->isExpanded(signalByPath(model, adcPath).parent()));

        window.engine()->clearCapture();
        QCOMPARE(model->rowCount(), 0);
        QCOMPARE(first->tracePaths(), QStringList({adcPath}));
        QVERIFY(!first->traceResolved(0));

        /* Схему заново не шлём: она осталась от прежнего захвата. */
        QTRY_VERIFY_WITH_TIMEOUT((module.burst(2, false), signalByPath(model, adcPath).isValid()), 5000);
        QVERIFY(first->traceResolved(0));
        QCOMPARE(checkState(model, adcPath), int(Qt::Checked));
        QVERIFY(tree->isExpanded(signalByPath(model, adcPath).parent()));
        QVERIFY(tree->isExpanded(signalByPath(model, adcPath).parent().parent()));
        QVERIFY(!tree->isExpanded(logicGroup()));
    }

    /* Новый захват и открытие файла спрашивают, прежде чем стереть несохранённое. */
    void erasingUnsavedCaptureAsksFirst()
    {
        QTemporaryDir dir;

        QVERIFY(dir.isValid());

        um::MainWindow window;

        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));

        auto *tree = window.findChild<QTreeView *>(QStringLiteral("signalTree"));
        auto *port = window.findChild<QSpinBox *>(QStringLiteral("udpPort"));
        QPushButton *listen = buttonByText(window, QStringLiteral("Слушать"));
        const QString statePath = QStringLiteral("2A/CH/STATE");
        const QString file = dir.filePath(QStringLiteral("saved.umrec"));
        const quint16 portNumber = freePort();
        Module module(portNumber);
        um::Engine *engine = window.engine();
        int asked = 0;
        bool answer = false;

        window.setEraseConfirm([&] {
            asked++;

            return answer;
        });

        const auto receive = [&](const uint64_t state) {
            return QTest::qWaitFor([&] {
                module.burst(state);

                return shownValue(tree->model(), statePath).contains(QStringLiteral("(%1)").arg(state));
            }, 5000);
        };

        port->setValue(portNumber);

        /* Стирать нечего: вопроса нет. */
        listen->click();
        QVERIFY(engine->captureState() == um::Engine::CaptureState::Running);
        QCOMPARE(asked, 0);
        QVERIFY(receive(1));

        listen->click();
        QVERIFY(engine->captureState() == um::Engine::CaptureState::Stopped);

        /* Отказ: захват цел, источник не включён, кнопка отжата. */
        listen->click();
        QCOMPARE(asked, 1);
        QVERIFY(engine->captureState() == um::Engine::CaptureState::Stopped);
        QVERIFY(!listen->isChecked());
        QVERIFY(signalByPath(tree->model(), statePath).isValid());

        /* Сохранённый захват терять не жалко: вопроса нет. */
        QVERIFY(window.saveCaptureFile(file));
        listen->click();
        QCOMPARE(asked, 1);
        QVERIFY(engine->captureState() == um::Engine::CaptureState::Running);
        QVERIFY(receive(2));

        listen->click();
        QVERIFY(engine->captureState() == um::Engine::CaptureState::Stopped);

        /* Согласие: новый захват начат. */
        answer = true;
        listen->click();
        QCOMPARE(asked, 2);
        QVERIFY(engine->captureState() == um::Engine::CaptureState::Running);
        QVERIFY(listen->isChecked());
        QVERIFY(receive(1));

        /* Открытие файла поверх идущего захвата - тот же вопрос. */
        answer = false;
        window.openFile(file);
        QCOMPARE(asked, 3);
        QVERIFY(engine->captureState() == um::Engine::CaptureState::Running);

        answer = true;
        window.openFile(file);
        QCOMPARE(asked, 4);
        QVERIFY(engine->captureState() == um::Engine::CaptureState::File);
        QTRY_VERIFY(!listen->isChecked());

        /* Захват из файла лежит в файле: новый захват начинается без вопроса. */
        listen->click();
        QCOMPARE(asked, 4);
        QVERIFY(engine->captureState() == um::Engine::CaptureState::Running);

        /* Закрытие программы стирает временный файл захвата: тот же вопрос, отказ оставляет окно открытым. */
        QVERIFY(receive(2));
        answer = false;
        window.close();
        QCOMPARE(asked, 5);
        QVERIFY(window.isVisible());
        QVERIFY(engine->captureState() == um::Engine::CaptureState::Running);

        answer = true;
        window.close();
        QCOMPARE(asked, 6);
        QVERIFY(!window.isVisible());
    }

    /* Рабочее пространство и захват: сохранить, открыть, пережить перезапуск. */
    void workspaceAndCaptureFiles()
    {
        QTemporaryDir dir;

        QVERIFY(dir.isValid());

        const QString workspacePath = dir.filePath(QStringLiteral("стенд.unimon"));
        const QString capturePath = dir.filePath(QStringLiteral("опыт.umrec"));
        const QString statePath = QStringLiteral("2A/CH/STATE");
        const QString adcPath = QStringLiteral("2A/CH/ADC");
        const QString absentPath = QStringLiteral("9Z/NO/SUCH");
        QString error;

        {
            um::MainWindow window;

            window.show();
            QVERIFY(QTest::qWaitForWindowExposed(&window));

            auto *tree = window.findChild<QTreeView *>(QStringLiteral("signalTree"));
            auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("plotTabs"));
            const quint16 port = freePort();
            Module module(port);

            QCOMPARE(window.plotCount(), 1);
            QVERIFY(!window.saveCaptureFile(capturePath, &error));

            window.engine()->startUdp(port);
            QTRY_VERIFY_WITH_TIMEOUT((module.burst(1), signalByPath(tree->model(), adcPath).isValid()), 5000);

            window.addToPlot({statePath, adcPath, absentPath});
            window.currentPlot()->view()->setTraceStyle(1, um::TraceStyle::Analog);
            tabs->setTabText(0, QStringLiteral("Канал"));

            window.addPlotTab();
            window.addToPlot({adcPath});
            window.currentPlot()->view()->setTimeMode(um::TimeMode::Pc);

            module.burst(2, false);
            QTRY_COMPARE(shownValue(tree->model(), statePath), QStringLiteral("tran (2)"));

            QVERIFY2(window.saveWorkspaceFile(workspacePath, &error), qPrintable(error));
            QVERIFY(window.windowTitle().contains(QStringLiteral("стенд")));

            window.engine()->stopUdp();
            QVERIFY2(window.saveCaptureFile(capturePath, &error), qPrintable(error));

            /* Закрытие окна запоминает сеанс. */
            window.close();
        }

        /* Новый запуск: графики и лучи на месте, источники не включены, данных нет. */
        {
            um::MainWindow window;

            window.show();
            QVERIFY(QTest::qWaitForWindowExposed(&window));

            auto *tree = window.findChild<QTreeView *>(QStringLiteral("signalTree"));
            auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("plotTabs"));

            QVERIFY(window.engine()->captureState() == um::Engine::CaptureState::Empty);
            QCOMPARE(tree->model()->rowCount(), 0);
            QCOMPARE(window.plotCount(), 2);
            QCOMPARE(tabs->tabText(0), QStringLiteral("Канал"));
            QCOMPARE(tabs->currentIndex(), 1);
            QCOMPARE(window.plot(0)->view()->tracePaths(), QStringList({statePath, adcPath, absentPath}));
            QVERIFY(window.plot(0)->view()->traceStyle(1) == um::TraceStyle::Analog);
            QVERIFY(window.plot(0)->view()->timeMode() == um::TimeMode::Device);
            QCOMPARE(window.plot(1)->view()->tracePaths(), QStringList({adcPath}));
            QVERIFY(window.plot(1)->view()->timeMode() == um::TimeMode::Pc);
            QVERIFY(window.windowTitle().contains(QStringLiteral("стенд")));

            /* Захват открывается целиком: сигналы в дереве, лучи ожили, слежение снято. */
            QVERIFY2(window.openCaptureFile(capturePath, &error), qPrintable(error));
            QVERIFY(window.engine()->captureState() == um::Engine::CaptureState::File);
            QVERIFY(window.windowTitle().contains(QStringLiteral("опыт.umrec")));
            QCOMPARE(shownValue(tree->model(), statePath), QStringLiteral("tran (2)"));

            um::WaveformView *view = window.plot(0)->view();

            QVERIFY(view->traceResolved(0) && view->traceResolved(1));
            QVERIFY(!view->traceResolved(2));
            QVERIFY(!view->follow());
            QVERIFY(view->viewStart() + view->viewSpan() >= window.engine()->registry()->now());

            /* Галочки показывают лучи текущего (второго) графика. */
            QCOMPARE(checkState(tree->model(), adcPath), int(Qt::Checked));
            QCOMPARE(checkState(tree->model(), statePath), int(Qt::Unchecked));

            const QString shots = qEnvironmentVariable("UNIMON_TEST_SHOTS");

            if (!shots.isEmpty()) {
                tabs->setCurrentIndex(0);
                tree->expandAll();
                QTest::qWait(200);
                QDir().mkpath(shots);
                QVERIFY(window.grab().save(shots + QStringLiteral("/capture_file.png")));
            }

            /* Чужое рабочее пространство заменяет графики; битый файл ничего не трогает. */
            um::Workspace other;
            um::PlotConfig plot;
            um::TraceConfig trace;

            trace.path = QStringLiteral("5A/LOGIC/FSM");
            plot.name = QStringLiteral("Логика");
            plot.traces = {trace};
            other.plots = {plot};

            const QString otherPath = dir.filePath(QStringLiteral("other.unimon"));

            QVERIFY(other.save(otherPath));
            QVERIFY2(window.openWorkspaceFile(otherPath, &error), qPrintable(error));
            QCOMPARE(window.plotCount(), 1);
            QCOMPARE(tabs->tabText(0), QStringLiteral("Логика"));
            QCOMPARE(window.plot(0)->view()->tracePaths(), QStringList({QStringLiteral("5A/LOGIC/FSM")}));

            QVERIFY(!window.openWorkspaceFile(capturePath, &error));
            QCOMPARE(window.plotCount(), 1);

            /* Открытый захват от смены рабочего пространства не пострадал. */
            QVERIFY(window.engine()->captureState() == um::Engine::CaptureState::File);
            QVERIFY(signalByPath(tree->model(), statePath).isValid());
        }
    }

    void datagramsReachTheTree()
    {
        um::MainWindow window;

        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));

        auto *port = window.findChild<QSpinBox *>(QStringLiteral("udpPort"));
        auto *tree = window.findChild<QTreeView *>(QStringLiteral("signalTree"));
        auto *query = window.findChild<QLineEdit *>(QStringLiteral("signalQuery"));
        QPushButton *listen = buttonByText(window, QStringLiteral("Слушать"));

        QVERIFY(port && tree && query && listen);

        const quint16 portNumber = freePort();

        QVERIFY(portNumber != 0);
        port->setValue(portNumber);
        listen->click();

        const QAbstractItemModel *model = tree->model();
        QUdpSocket socket;
        QElapsedTimer clock;
        uint16_t seqs[2] = {0, 0};

        clock.start();

        const auto send = [&](const testschema::Bytes &message) {
            socket.writeDatagram(reinterpret_cast<const char *>(message.data()), static_cast<qint64>(message.size()),
                                 QHostAddress::LocalHost, portNumber);
        };

        /* Два модуля; сокет мог ещё не открыться, поэтому шлём, пока дерево не наполнится. */
        const auto burst = [&] {
            /* Часы "устройств" идут вровень с настоящими, как у живого модуля. */
            const uint64_t timeUs = 1000000 + static_cast<uint64_t>(clock.nsecsElapsed() / 1000);

            for (const uint16_t module : {uint16_t(2), uint16_t(5)}) {
                uint16_t &seq = seqs[module == 2 ? 0 : 1];

                for (const testschema::Bytes &m : testschema::schemaMessages(module, seq, timeUs)) {
                    send(m);
                }

                testschema::DataMessage m(module, seq++, timeUs);

                m.w.begin(testschema::R_CH);
                m.w.set(testschema::F_STATE, module == 2 ? 2 : 1);
                m.w.set(testschema::F_UP, 1);
                m.w.set_int(testschema::F_ADC, -250 - module);
                m.w.end();
                m.w.begin(testschema::R_LOGIC, timeUs - 3000);
                m.w.set(testschema::F_FSM, 2);
                m.w.set(testschema::F_COUNTER, 123456 + (timeUs / 1000));
                m.w.end();
                send(m.bytes());
            }
        };

        QTRY_VERIFY_WITH_TIMEOUT((burst(), model->rowCount() == 2), 5000);

        const QModelIndex device = childByName(model, QModelIndex(), QStringLiteral("2A"));

        QVERIFY(device.isValid());
        QVERIFY(childByName(model, QModelIndex(), QStringLiteral("5A")).isValid());
        QCOMPARE(model->rowCount(device), testschema::kGroupCount);

        const QModelIndex group = childByName(model, device, QStringLiteral("CH"));

        QVERIFY(group.isValid());
        QCOMPARE(model->rowCount(group), 3);

        const QModelIndex state = childByName(model, group, QStringLiteral("STATE"));
        const QModelIndex adc = childByName(model, group, QStringLiteral("ADC"));

        QVERIFY(state.isValid() && adc.isValid());

        /* Значения показываются по описанию из потока: имя из словаря, знаковое число. */
        QTRY_COMPARE(state.sibling(state.row(), 1).data().toString(), QStringLiteral("tran (2)"));
        QCOMPARE(adc.sibling(adc.row(), 1).data().toString(), QStringLiteral("-252"));
        QCOMPARE(adc.sibling(adc.row(), 2).data().toString(), QStringLiteral("i16"));

        /* Свежее устройство раскрыто само. */
        QVERIFY(tree->isExpanded(device));

        /* Перетаскивание группы несёт пути всех её сигналов. */
        {
            const std::unique_ptr<QMimeData> mime(model->mimeData({group}));

            QVERIFY(mime != nullptr);

            const QString text = QString::fromUtf8(mime->data(um::WaveformView::signalMimeType()));

            QCOMPARE(text.split(QLatin1Char('\n')),
                     QStringList({QStringLiteral("2A/CH/STATE"), QStringLiteral("2A/CH/UP"), QStringLiteral("2A/CH/ADC")}));
        }

        /* Выделение приходит в порядке щелчков, а пути отдаются в порядке дерева и без повторов. */
        {
            const auto *filter = qobject_cast<const um::SignalFilterModel *>(model);

            QVERIFY(filter != nullptr);
            QCOMPARE(filter->signalPaths({adc, group, state}),
                     QStringList({QStringLiteral("2A/CH/STATE"), QStringLiteral("2A/CH/UP"), QStringLiteral("2A/CH/ADC")}));
            QCOMPARE(filter->signalPaths({adc, state}),
                     QStringList({QStringLiteral("2A/CH/STATE"), QStringLiteral("2A/CH/ADC")}));
        }

        /* Сигналы встают на текущий график; повтор не дублируется, неизвестный путь ждёт своего сигнала. */
        QVERIFY(window.currentPlot() != nullptr);

        um::WaveformView *view = window.currentPlot()->view();

        window.addToPlot({QStringLiteral("2A/CH/STATE"), QStringLiteral("2A/CH/UP"), QStringLiteral("2A/CH/ADC"),
                          QStringLiteral("5A/LOGIC/FSM"), QStringLiteral("9Z/NO/SUCH")});
        window.addToPlot({QStringLiteral("2A/CH/UP")});
        QCOMPARE(view->traceCount(), 5);
        view->setTraceStyle(2, um::TraceStyle::Analog);

        tree->expandAll();

        for (int i = 0; i < 20; i++) {
            burst();
            QTest::qWait(50);
        }

        const QString shots = qEnvironmentVariable("UNIMON_TEST_SHOTS");

        if (!shots.isEmpty()) {
            QDir().mkpath(shots);
            QVERIFY(window.grab().save(shots + QStringLiteral("/mainwindow.png")));
        }

        view->removeTrace(4);
        QCOMPARE(view->tracePaths().size(), 4);

        /* Поиск по пути: остаются только сигналы, где встретились все слова. */
        query->setText(QStringLiteral("5a logic"));
        QCOMPARE(model->rowCount(), 1);

        const QModelIndex found = model->index(0, 0);

        QCOMPARE(found.data().toString(), QStringLiteral("5A"));
        QCOMPARE(model->rowCount(found), 1);
        QCOMPARE(model->index(0, 0, found).data().toString(), QStringLiteral("LOGIC"));
        QCOMPARE(model->rowCount(model->index(0, 0, found)), 2);

        if (!shots.isEmpty()) {
            QTest::qWait(100);
            QVERIFY(window.grab().save(shots + QStringLiteral("/mainwindow_filter.png")));
        }

        query->clear();
        QCOMPARE(model->rowCount(), 2);
    }

    /*
     * Ручная проверка на живом потоке, например от имитатора:
     *   UNIMON_LIVE_PORT=12345 UNIMON_LIVE_SECONDS=15 UNIMON_TEST_SHOTS=каталог
     * Окно слушает порт заданное время и сохраняет снимок.
     */
    void liveStream()
    {
        const int portNumber = qEnvironmentVariableIntValue("UNIMON_LIVE_PORT");
        const QString adapter = qEnvironmentVariable("UNIMON_LIVE_ADAPTER");

        if (portNumber <= 0) {
            QSKIP("UNIMON_LIVE_PORT не задан");
        }

        um::MainWindow window;

        window.resize(1300, 900);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));

        auto *tree = window.findChild<QTreeView *>(QStringLiteral("signalTree"));
        auto *filter = qobject_cast<um::SignalFilterModel *>(tree->model());

        QVERIFY(filter != nullptr);
        window.findChild<QSpinBox *>(QStringLiteral("udpPort"))->setValue(portNumber);

        if (adapter.isEmpty()) {
            buttonByText(window, QStringLiteral("Слушать"))->click();
        } else {
            /* UNIMON_LIVE_ADAPTER: вместо сокета слушать карты, в имени которых есть эта строка. */
            auto *list = window.findChild<QListWidget *>(QStringLiteral("hsrAdapters"));
            int opened = 0;

            for (int i = 0; i < list->count(); i++) {
                if (list->item(i)->text().contains(adapter, Qt::CaseInsensitive)) {
                    qInfo().noquote() << "карта:" << list->item(i)->text();
                    list->item(i)->setCheckState(Qt::Checked);
                    opened++;
                }
            }

            QVERIFY2(opened > 0, "нет сетевой карты с таким именем");
        }

        const int seconds = qMax(2, qEnvironmentVariableIntValue("UNIMON_LIVE_SECONDS"));

        /* Ждём схему (она приходит раз в пару секунд) и ставим на график всё, что подходит под UNIMON_LIVE_QUERY. */
        QElapsedTimer waited;
        QStringList paths;

        waited.start();
        filter->setQuery(qEnvironmentVariable("UNIMON_LIVE_QUERY", QStringLiteral("state")));

        while (paths.isEmpty() && waited.elapsed() < 6000) {
            QModelIndexList devices;

            QTest::qWait(250);

            for (int row = 0; row < filter->rowCount(); row++) {
                devices.append(filter->index(row, 0));
            }

            paths = filter->signalPaths(devices);
        }

        /* Имитатор шлёт схему частями: даём дойти остальным устройствам. */
        QTest::qWait(500);

        QModelIndexList devices;

        for (int row = 0; row < filter->rowCount(); row++) {
            devices.append(filter->index(row, 0));
        }

        window.addToPlot(filter->signalPaths(devices));
        filter->setQuery(QString());

        um::WaveformView *view = window.currentPlot()->view();

        for (int row = 0; row < view->traceCount(); row++) {
            if (view->tracePaths()[row].contains(QStringLiteral("ADC"))) {
                view->setTraceStyle(row, um::TraceStyle::Analog);
            }
        }

        qInfo() << "лучей на графике:" << view->traceCount();

        QTest::qWait(seconds * 1000);

        /* UNIMON_LIVE_WALL=1: шкала в реальном времени. */
        if (qEnvironmentVariableIntValue("UNIMON_LIVE_WALL") > 0) {
            view->setWallClock(true);
        }

        if (qEnvironmentVariableIntValue("UNIMON_LIVE_FIT") > 0) {
            view->fitAll();
        }

        tree->expandAll();
        QTest::qWait(300);

        const QString shots = qEnvironmentVariable("UNIMON_TEST_SHOTS");

        if (!shots.isEmpty()) {
            QDir().mkpath(shots);
            QVERIFY(window.grab().save(shots + QStringLiteral("/live.png")));
        }

        for (const QLabel *label : window.findChildren<QLabel *>()) {
            if (!label->text().isEmpty()) {
                qInfo().noquote() << "надпись:" << label->text();
            }
        }

        QVERIFY(tree->model()->rowCount() > 0);

        for (int row = 0; row < tree->model()->rowCount(); row++) {
            const QModelIndex device = tree->model()->index(row, 0);

            qInfo().noquote() << device.data().toString() << "|" << device.sibling(row, 1).data().toString();
        }
    }
};

QTEST_MAIN(TestMainWindow)
#include "tst_mainwindow.moc"
