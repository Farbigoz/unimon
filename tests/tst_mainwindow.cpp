/*
 * Сквозная проверка: пакеты уходят в настоящий сокет UDP, проходят поток
 * ввода-вывода, разбор и реестр и появляются в дереве главного окна.
 *
 * Если задана переменная окружения UNIMON_TEST_SHOTS, в этот каталог
 * сохраняется снимок окна.
 */

#include "testcapture.h"
#include "testschema.h"

#include "unimon/engine/engine.h"
#include "unimon/app/exportdialog.h"
#include "unimon/app/mainwindow.h"
#include "unimon/app/recordingdialog.h"
#include "unimon/io/archivefolder.h"
#include "unimon/io/serialsource.h"
#include "unimon/app/markspanel.h"
#include "unimon/app/plottab.h"
#include "unimon/app/signaltreemodel.h"
#include "unimon/app/sourcespanel.h"
#include "unimon/app/waveformview.h"

#include <QAction>
#include <QCheckBox>
#include <QDir>
#include <QMimeData>
#include <QDropEvent>
#include <QUrl>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QTabBar>
#include <QToolBar>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QToolTip>
#include <QTreeView>
#include <QUdpSocket>
#include <QDialog>
#include <QDialogButtonBox>
#include <QPushButton>
#include <QTextBrowser>
#include <QDockWidget>
#include <QHeaderView>
#include <QtTest>
#include <QComboBox>
#include <QMenu>
#include <QRadioButton>
#include <QPointer>
#include <QTreeWidget>

#include <atomic>

namespace {

QAction *startAction(QWidget &root)
{
    return root.findChild<QAction *>(QStringLiteral("startAction"));
}

QAction *stopAction(QWidget &root)
{
    return root.findChild<QAction *>(QStringLiteral("stopAction"));
}

/* Строка состояния приёма: на экране может быть обрезана, целиком - в подсказке. */
QString sourcesStatus(QWidget &root)
{
    return root.findChild<QLabel *>(QStringLiteral("sourcesStatus"))->toolTip();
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

/* Последовательный порт без порта: его можно только открыть и закрыть. */
class FakePort : public QIODevice
{
public:
    bool isSequential() const override { return true; }

protected:
    qint64 readData(char *, qint64) override { return 0; }
    qint64 writeData(const char *, qint64) override { return -1; }
};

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
        QAction *start = startAction(window);
        QAction *stop = stopAction(window);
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
        start->trigger();
        QVERIFY(engine->captureState() == um::Engine::CaptureState::Running);
        QCOMPARE(asked, 0);
        QVERIFY(receive(1));

        stop->trigger();
        QVERIFY(engine->captureState() == um::Engine::CaptureState::Stopped);

        /* Отказ: захват цел, приём не начат, "Старт" доступен. */
        start->trigger();
        QCOMPARE(asked, 1);
        QVERIFY(engine->captureState() == um::Engine::CaptureState::Stopped);
        QVERIFY(!engine->sourcesActive());
        QVERIFY(start->isEnabled() && !stop->isEnabled());
        QVERIFY(signalByPath(tree->model(), statePath).isValid());

        /* Сохранённый захват терять не жалко: вопроса нет. */
        QVERIFY(window.saveCaptureFile(file));
        start->trigger();
        QCOMPARE(asked, 1);
        QVERIFY(engine->captureState() == um::Engine::CaptureState::Running);
        QVERIFY(receive(2));

        stop->trigger();
        QVERIFY(engine->captureState() == um::Engine::CaptureState::Stopped);

        /* Согласие: новый захват начат. */
        answer = true;
        start->trigger();
        QCOMPARE(asked, 2);
        QVERIFY(engine->captureState() == um::Engine::CaptureState::Running);
        QVERIFY(engine->sourcesActive());
        QVERIFY(!start->isEnabled() && stop->isEnabled());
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
        QTRY_VERIFY(start->isEnabled() && !stop->isEnabled());

        /* Захват из файла лежит в файле: новый захват начинается без вопроса. */
        start->trigger();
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
        QAction *start = startAction(window);

        QVERIFY(port && tree && query && start);

        const quint16 portNumber = freePort();

        QVERIFY(portNumber != 0);
        port->setValue(portNumber);
        start->trigger();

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

    /* Тема: по умолчанию тёмная, переключается на ходу, применяется к палитре и графикам, помнится в сеансе. */
    void themeSwitchesAndPersists()
    {
        const auto darkAction = [](um::MainWindow &w) { return w.findChild<QAction *>(QStringLiteral("themeDark")); };
        const auto lightAction = [](um::MainWindow &w) { return w.findChild<QAction *>(QStringLiteral("themeLight")); };
        const auto isDarkPalette = [] { return QApplication::palette().color(QPalette::Window).lightness() < 128; };

        {
            um::MainWindow window;

            window.show();
            QVERIFY(QTest::qWaitForWindowExposed(&window));

            /* Первый запуск: тёмная. */
            QVERIFY(window.darkTheme());
            QVERIFY(darkAction(window)->isChecked() && !lightAction(window)->isChecked());
            QVERIFY(isDarkPalette());
            QVERIFY(window.plot(0)->view()->darkTheme());

            window.addPlotTab();

            /* Переключение через меню; вкладки, и старые и новые, следуют за темой. */
            lightAction(window)->trigger();
            QVERIFY(!window.darkTheme());
            QVERIFY(lightAction(window)->isChecked() && !darkAction(window)->isChecked());
            QVERIFY(!isDarkPalette());
            QVERIFY(QToolTip::palette().color(QPalette::ToolTipBase).lightness() > 128);
            QVERIFY(!window.plot(0)->view()->darkTheme() && !window.plot(1)->view()->darkTheme());

            window.addPlotTab();
            QVERIFY(!window.plot(2)->view()->darkTheme());

            darkAction(window)->trigger();
            QVERIFY(window.darkTheme() && isDarkPalette());
            QVERIFY(QToolTip::palette().color(QPalette::ToolTipBase).lightness() < 128);
            QVERIFY(window.plot(0)->view()->darkTheme() && window.plot(2)->view()->darkTheme());

            const QString shots = qEnvironmentVariable("UNIMON_TEST_SHOTS");

            if (!shots.isEmpty()) {
                QDir().mkpath(shots);
                window.findChild<QTreeView *>(QStringLiteral("signalTree"))->expandAll();
                QTest::qWait(200);
                QVERIFY(window.grab().save(shots + QStringLiteral("/theme_dark.png")));
                lightAction(window)->trigger();
                QTest::qWait(200);
                QVERIFY(window.grab().save(shots + QStringLiteral("/theme_light.png")));
                darkAction(window)->trigger();
            }

            lightAction(window)->trigger();
            window.close();
        }

        /* Следующий запуск: светлая, как оставили. */
        {
            um::MainWindow window;

            QVERIFY(!window.darkTheme());
            QVERIFY(lightAction(window)->isChecked());
            QVERIFY(!isDarkPalette());
            QVERIFY(!window.plot(0)->view()->darkTheme());

            darkAction(window)->trigger();
            window.close();
        }

        {
            um::MainWindow window;

            QVERIFY(window.darkTheme());
            QVERIFY(window.plot(0)->view()->darkTheme());
        }
    }

    /* Выбор источников переживает перезапуск, но приём сам не начинается; отсутствующая карта отмечается, когда появится. */
    void sourceChoicePersists()
    {
        const auto panel = [](um::MainWindow &w) { return w.findChild<um::SourcesPanel *>(); };
        const auto adapter = [](const QString &id) { return um::NetAdapter{id, QStringLiteral("Карта ") + id}; };
        const auto item = [](um::MainWindow &w, const QString &id) -> QListWidgetItem * {
            auto *list = w.findChild<QListWidget *>(QStringLiteral("hsrAdapters"));

            for (int i = 0; i < list->count(); i++) {
                if (list->item(i)->data(Qt::UserRole).toString() == id) {
                    return list->item(i);
                }
            }

            return nullptr;
        };
        const QString a = QStringLiteral("A");
        const QString b = QStringLiteral("B");
        const quint16 port = freePort();

        {
            um::MainWindow window;

            /* Список карт подставляем сами и синхронно: настоящий наблюдатель отвечает только из цикла событий. */
            panel(window)->applyAdapters({adapter(a), adapter(b)}, QString());
            window.findChild<QCheckBox *>(QStringLiteral("udpEnabled"))->setChecked(false);
            window.findChild<QSpinBox *>(QStringLiteral("udpPort"))->setValue(port);
            item(window, a)->setCheckState(Qt::Checked);

            /* Отмеченная карта пропала из системы - выбор её остаётся. */
            panel(window)->applyAdapters({adapter(b)}, QString());
            QCOMPARE(panel(window)->choice().adapters, QStringList({a}));

            window.close();
        }

        {
            um::MainWindow window;

            const um::SourceChoice choice = panel(window)->choice();

            QVERIFY(!choice.udp);
            QCOMPARE(choice.port, int(port));
            QVERIFY(choice.adapters.contains(a));
            QVERIFY(!window.findChild<QCheckBox *>(QStringLiteral("udpEnabled"))->isChecked());

            /* Выбор запомнен, приём не идёт и не начинается. */
            QVERIFY(!window.engine()->sourcesActive());
            QVERIFY(window.engine()->captureState() == um::Engine::CaptureState::Empty);
            QVERIFY(startAction(window)->isEnabled() && !stopAction(window)->isEnabled());

            /* Карта появилась - отмечена; соседняя нет. */
            panel(window)->applyAdapters({adapter(a), adapter(b)}, QString());
            QCOMPARE(item(window, a)->checkState(), Qt::Checked);
            QCOMPARE(item(window, b)->checkState(), Qt::Unchecked);

            /* Снята руками - при следующем появлении сама уже не отмечается. */
            item(window, a)->setCheckState(Qt::Unchecked);
            panel(window)->applyAdapters({adapter(b)}, QString());
            QVERIFY(panel(window)->choice().adapters.isEmpty());
            panel(window)->applyAdapters({adapter(a), adapter(b)}, QString());
            QCOMPARE(item(window, a)->checkState(), Qt::Unchecked);

            QVERIFY(!window.engine()->sourcesActive());
            window.close();
        }
    }

    /* Старт без выбранных источников ничего не делает и говорит почему. */
    void startWithoutSources()
    {
        um::MainWindow window;

        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));

        auto *udp = window.findChild<QCheckBox *>(QStringLiteral("udpEnabled"));
        int asked = 0;

        window.setEraseConfirm([&] {
            asked++;

            return true;
        });

        QVERIFY(udp->isChecked()); // по умолчанию сокет выбран
        QCOMPARE(sourcesStatus(window), QStringLiteral("Приём остановлен"));

        udp->setChecked(false);
        startAction(window)->trigger();

        QVERIFY(!window.engine()->sourcesActive());
        QVERIFY(window.engine()->captureState() == um::Engine::CaptureState::Empty);
        QVERIFY(startAction(window)->isEnabled());
        QVERIFY(sourcesStatus(window).contains(QStringLiteral("Не выбран источник")));
        QCOMPARE(asked, 0);

        /* Выбор изменился - подсказка устарела. */
        udp->setChecked(true);
        QCOMPARE(sourcesStatus(window), QStringLiteral("Приём остановлен"));
    }

    /* Старт и стоп переключают доступность кнопок и выбора; строка состояния следует за приёмом. */
    void startStopTogglesControls()
    {
        um::MainWindow window;

        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));

        auto *udp = window.findChild<QCheckBox *>(QStringLiteral("udpEnabled"));
        auto *port = window.findChild<QSpinBox *>(QStringLiteral("udpPort"));
        auto *list = window.findChild<QListWidget *>(QStringLiteral("hsrAdapters"));
        auto *bar = window.findChild<QToolBar *>(QStringLiteral("captureToolBar"));
        QAction *start = startAction(window);
        QAction *stop = stopAction(window);
        const quint16 portNumber = freePort();

        QVERIFY(udp && port && list && bar && start && stop);
        QVERIFY(bar->actions().contains(start) && bar->actions().contains(stop));

        port->setValue(portNumber);

        QVERIFY(start->isEnabled() && !stop->isEnabled());
        QVERIFY(udp->isEnabled() && port->isEnabled() && list->isEnabled());

        start->trigger();

        QVERIFY(window.engine()->sourcesActive());
        QVERIFY(!start->isEnabled() && stop->isEnabled());
        QVERIFY(!udp->isEnabled() && !port->isEnabled() && !list->isEnabled());
        QTRY_COMPARE(sourcesStatus(window), QStringLiteral("Приём: UDP %1").arg(portNumber));

        /* Второй Старт на ходу ничего не меняет. */
        start->trigger();
        QVERIFY(window.engine()->sourcesActive());

        stop->trigger();

        QVERIFY(!window.engine()->sourcesActive());
        QVERIFY(start->isEnabled() && !stop->isEnabled());
        QVERIFY(udp->isEnabled() && port->isEnabled() && list->isEnabled());
        QTRY_COMPARE(sourcesStatus(window), QStringLiteral("Приём остановлен"));

        /* Приём остановился сам - открыт файл захвата: кнопки вернулись в исходное. */
        QTemporaryDir dir;

        QVERIFY(dir.isValid());
        Module module(portNumber);

        window.setEraseConfirm([] { return true; });
        start->trigger();
        QVERIFY(!start->isEnabled());
        QTRY_VERIFY_WITH_TIMEOUT((module.burst(1), window.engine()->hasUnsavedCapture()), 5000);

        const QString file = dir.filePath(QStringLiteral("a.umrec"));
        QString error;

        QVERIFY2(window.saveCaptureFile(file, &error), qPrintable(error));
        window.openFile(file);
        QVERIFY(window.engine()->captureState() == um::Engine::CaptureState::File);
        QVERIFY(start->isEnabled() && !stop->isEnabled());
        QVERIFY(udp->isEnabled());
    }

    /* Сохранить и очистить недоступны, пока захват пуст; у всех кнопок панели есть значок и подсказка. */
    void captureActionsFollowCapture()
    {
        um::MainWindow window;

        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));

        auto *bar = window.findChild<QToolBar *>(QStringLiteral("captureToolBar"));
        QAction *save = nullptr;
        QAction *clear = nullptr;

        for (QAction *a : bar->actions()) {
            if (a->toolTip().startsWith(QStringLiteral("Сохранить захват"))) {
                save = a;
            } else if (a->toolTip().startsWith(QStringLiteral("Очистить захват"))) {
                clear = a;
            }

            if (!a->isSeparator()) {
                QVERIFY(!a->icon().isNull());
                QVERIFY(a->toolTip().contains(QLatin1Char('\n')));
            }
        }

        QVERIFY(save && clear);
        QVERIFY(!save->isEnabled() && !clear->isEnabled());

        window.findChild<QSpinBox *>(QStringLiteral("udpPort"))->setValue(freePort());
        startAction(window)->trigger();
        QVERIFY(save->isEnabled() && clear->isEnabled());

        stopAction(window)->trigger();
        window.engine()->clearCapture();
        QVERIFY(!save->isEnabled() && !clear->isEnabled());
    }

    /* Порт занят: ошибка видна в строке состояния и приём не начат. */
    void busyPortIsReported()
    {
        um::MainWindow window;

        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));

        QUdpSocket blocker;

        QVERIFY(blocker.bind(QHostAddress(QHostAddress::Any), quint16(0), QAbstractSocket::DontShareAddress));

        const quint16 busy = blocker.localPort();

        window.findChild<QSpinBox *>(QStringLiteral("udpPort"))->setValue(busy);
        startAction(window)->trigger();

        QTRY_VERIFY(sourcesStatus(window).startsWith(QStringLiteral("UDP %1 не открыт: ").arg(busy)));
        QVERIFY(!window.engine()->sourcesActive());
        QVERIFY(startAction(window)->isEnabled());
    }

    /*
     * Флажок переподключения: по умолчанию снят, доступен на ходу, запоминается
     * вместе с выбором источников. С ним выдернутый порт ждёт, захват идёт, а
     * строка состояния говорит, что порт ждёт; вернулся - обычная строка.
     */
    void autoReconnectOnSourcesPanel()
    {
        const auto panel = [](um::MainWindow &w) { return w.findChild<um::SourcesPanel *>(); };
        const auto reconnect = [](um::MainWindow &w) { return w.findChild<QCheckBox *>(QStringLiteral("autoReconnect")); };
        const QString name = QStringLiteral("COM43");

        {
            um::MainWindow window;
            um::SerialSource *serial = window.engine()->serialSource();
            std::atomic<bool> present{true};
            QPointer<QIODevice> current; // только в потоке ввода-вывода

            serial->setOpener([&](const QString &, int, QString *error) -> QIODevice * {
                if (!present) {
                    *error = QStringLiteral("порт не найден");

                    return nullptr;
                }

                auto *device = new FakePort;

                device->open(QIODevice::ReadOnly);
                current = device;

                return device;
            });

            /* Переходник выдернули: устройство закрывается само, в потоке ввода-вывода. */
            const auto pull = [&] {
                present = false;
                QMetaObject::invokeMethod(
                    serial, [&current] {
                        if (current) {
                            current->close();
                        }
                    },
                    Qt::BlockingQueuedConnection);
            };

            QVERIFY(reconnect(window));
            QVERIFY(!reconnect(window)->isChecked());
            QVERIFY(!window.engine()->autoReconnect());
            QVERIFY(!panel(window)->choice().reconnect);

            reconnect(window)->setChecked(true);
            QVERIFY(window.engine()->autoReconnect());
            QVERIFY(panel(window)->choice().reconnect);

            window.findChild<QCheckBox *>(QStringLiteral("udpEnabled"))->setChecked(false);

            auto *adapters = window.findChild<QListWidget *>(QStringLiteral("hsrAdapters"));

            for (int i = 0; i < adapters->count(); i++) {
                adapters->item(i)->setCheckState(Qt::Unchecked);
            }

            /*
             * Список и старт - без цикла событий между ними: наблюдатель не успеет
             * подставить настоящие порты машины. Если подставит позже, порт с
             * переподключением лишь переоткроется.
             */
            panel(window)->applyPorts({um::NetAdapter{name, name + QStringLiteral(" - переходник")}}, QString());

            auto *tree = window.findChild<QTreeWidget *>(QStringLiteral("serialPorts"));

            QCOMPARE(tree->topLevelItem(0)->data(0, Qt::UserRole).toString(), name);
            tree->topLevelItem(0)->setCheckState(0, Qt::Checked);
            window.setEraseConfirm([] { return true; });
            startAction(window)->trigger();
            QVERIFY(window.engine()->sourcesActive());

            /* Флажок - не выбор источника: на ходу он доступен, а выбор - нет. */
            QVERIFY(reconnect(window)->isEnabled());
            QVERIFY(!tree->isEnabled());
            reconnect(window)->setChecked(false);
            reconnect(window)->setChecked(true);
            QVERIFY(window.engine()->sourcesActive());
            QTRY_COMPARE(panel(window)->statusText(), QStringLiteral("Приём: COM43 115200"));

            pull();
            QTRY_VERIFY(panel(window)->statusText().contains(QStringLiteral("COM43: ждёт переподключения")));
            QVERIFY(panel(window)->statusText().startsWith(QStringLiteral("Приём: все источники ждут переподключения")));
            QVERIFY(window.engine()->captureState() == um::Engine::CaptureState::Running);
            QVERIFY(stopAction(window)->isEnabled());

            present = true;
            QTRY_COMPARE_WITH_TIMEOUT(panel(window)->statusText(), QStringLiteral("Приём: COM43 115200"), 5000);
            QVERIFY(window.engine()->captureState() == um::Engine::CaptureState::Running);

            /* Выключили, пока порт ждал: порт закрыт, захват остановлен. */
            pull();
            QTRY_VERIFY(panel(window)->statusText().contains(QStringLiteral("ждёт переподключения")));
            reconnect(window)->setChecked(false);
            QTRY_VERIFY(!window.engine()->sourcesActive());
            QVERIFY(window.engine()->captureState() == um::Engine::CaptureState::Stopped);
            QVERIFY(!panel(window)->statusText().contains(QStringLiteral("ждёт")));
            QVERIFY(startAction(window)->isEnabled());

            reconnect(window)->setChecked(true);
            window.close();
        }

        {
            um::MainWindow window;

            QVERIFY(reconnect(window)->isChecked());
            QVERIFY(window.engine()->autoReconnect());
            QVERIFY(panel(window)->choice().reconnect);
            window.close();
        }
    }

    /* Щелчок по заголовку имени в дереве сигналов: А-Я, Я-А, как в схеме; выбор переживает перезапуск. */
    void signalTreeNameSortByHeader()
    {
        {
            um::MainWindow window;
            auto *tree = window.findChild<QTreeView *>(QStringLiteral("signalTree"));
            QHeaderView *header = tree->header();

            window.show();
            QVERIFY(QTest::qWaitForWindowExposed(&window));

            const auto click = [header](const int section) {
                const QPoint at(header->sectionViewportPosition(section) + 10, header->height() / 2);

                QTest::mouseClick(header->viewport(), Qt::LeftButton, Qt::NoModifier, at);
            };

            QCOMPARE(window.signalSort(), um::NameSort::Schema);
            QVERIFY(!header->isSortIndicatorShown());

            click(um::SignalTreeModel::ColName);
            QCOMPARE(window.signalSort(), um::NameSort::Ascending);
            QVERIFY(header->isSortIndicatorShown());
            QCOMPARE(header->sortIndicatorOrder(), Qt::AscendingOrder);

            click(um::SignalTreeModel::ColName);
            QCOMPARE(window.signalSort(), um::NameSort::Descending);
            QCOMPARE(header->sortIndicatorOrder(), Qt::DescendingOrder);

            click(um::SignalTreeModel::ColName);
            QCOMPARE(window.signalSort(), um::NameSort::Schema);
            QVERIFY(!header->isSortIndicatorShown());

            /* Щелчок по другой колонке порядок не трогает. */
            click(um::SignalTreeModel::ColType);
            QCOMPARE(window.signalSort(), um::NameSort::Schema);

            click(um::SignalTreeModel::ColName);
            window.close();
        }

        {
            um::MainWindow window;
            auto *tree = window.findChild<QTreeView *>(QStringLiteral("signalTree"));

            QCOMPARE(window.signalSort(), um::NameSort::Ascending);
            QVERIFY(tree->header()->isSortIndicatorShown());
            window.close();
        }
    }

    /* Вкладка получает наименьший свободный номер. */
    void plotTabNumbering()
    {
        um::MainWindow window;
        auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("plotTabs"));

        QCOMPARE(window.plotCount(), 1);
        QCOMPARE(tabs->tabText(0), QStringLiteral("График 1"));

        /* Закрыли единственную - появилась "График 1", а не "График 2". */
        emit tabs->tabCloseRequested(0);
        QCOMPARE(window.plotCount(), 1);
        QCOMPARE(tabs->tabText(0), QStringLiteral("График 1"));

        window.addPlotTab();
        window.addPlotTab();
        QCOMPARE(tabs->tabText(1), QStringLiteral("График 2"));
        QCOMPARE(tabs->tabText(2), QStringLiteral("График 3"));

        /* Дырка заполняется первой. */
        emit tabs->tabCloseRequested(1);
        QCOMPARE(window.plotCount(), 2);
        window.addPlotTab();
        QCOMPARE(tabs->tabText(2), QStringLiteral("График 2"));

        /* Переименованная вкладка номер освобождает. */
        tabs->setTabText(0, QStringLiteral("Канал"));
        window.addPlotTab();
        QCOMPARE(tabs->tabText(3), QStringLiteral("График 1"));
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

        if (!adapter.isEmpty()) {
            /* UNIMON_LIVE_ADAPTER: вместо сокета слушать карты, в имени которых есть эта строка. */
            window.findChild<QCheckBox *>(QStringLiteral("udpEnabled"))->setChecked(false);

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

        startAction(window)->trigger();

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

    void shortcutsWindowListsMenuKeysAndGraphHelp()
    {
        um::MainWindow w;

        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));

        QAction *action = w.findChild<QAction *>(QStringLiteral("shortcutsAction"));

        QVERIFY(action);
        QCOMPARE(action->shortcut(), QKeySequence(Qt::Key_F1));
        action->trigger();

        auto *dialog = w.findChild<QDialog *>(QStringLiteral("shortcutsDialog"));

        QVERIFY(dialog);
        QVERIFY(dialog->isVisible());
        QVERIFY(!dialog->isModal());

        const QString text = dialog->findChild<QTextBrowser *>()->toPlainText();

        /* Клавиши окна - из действий меню, справка графика - из самого графика. */
        QVERIFY(text.contains(QStringLiteral("Ctrl+O")));
        QVERIFY(text.contains(QStringLiteral("Открыть захват")));
        QVERIFY(text.contains(QStringLiteral("F5")));
        QVERIFY(text.contains(QStringLiteral("F1")));
        QVERIFY(text.contains(QStringLiteral("колесо - масштаб вокруг указателя")));

        /* Повторный вызов второго окна не создаёт. */
        action->trigger();
        QCOMPARE(w.findChildren<QDialog *>(QStringLiteral("shortcutsDialog")).size(), 1);
    }

    /* Экспорт в CSV: пункт меню, умолчания диалога, пункт в меню графика, запись файла. */
    void exportToCsv()
    {
        um::MainWindow window;

        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));

        auto *tree = window.findChild<QTreeView *>(QStringLiteral("signalTree"));
        QAction *action = window.findChild<QAction *>(QStringLiteral("exportCsvAction"));
        const QString statePath = QStringLiteral("2A/CH/STATE");
        const QString adcPath = QStringLiteral("2A/CH/ADC");

        /* Пока захвата нет, выгружать нечего. */
        QVERIFY(action);
        QCOMPARE(action->shortcut(), QKeySequence(Qt::CTRL | Qt::Key_E));
        QVERIFY(!action->isEnabled());

        const quint16 port = freePort();
        Module module(port);

        window.engine()->startUdp(port);
        QTRY_VERIFY_WITH_TIMEOUT((module.burst(1), signalByPath(tree->model(), adcPath).isValid()), 5000);
        QVERIFY(action->isEnabled());

        window.addToPlot({statePath, QStringLiteral("9Z/NO/SUCH"), adcPath});

        /* Диалог модальный: смотрим его, когда он уже показан, и закрываем. */
        struct Seen {
            bool shown = false;
            bool plot = false;
            bool all = false;
            bool cursorsEnabled = false;
            bool treeEnabled = true;
            QString mode;
            QStringList paths;
            um::CsvExportOptions options;
        };

        const auto inspect = [&window](Seen &seen, const std::function<void(um::ExportDialog *)> &adjust = nullptr) {
            seen = Seen();
            QTimer::singleShot(0, &window, [&seen, adjust] {
                auto *dialog = qobject_cast<um::ExportDialog *>(QApplication::activeModalWidget());

                if (!dialog) {
                    return;
                }

                if (adjust) {
                    adjust(dialog);
                }

                seen.shown = true;
                seen.plot = dialog->findChild<QRadioButton *>(QStringLiteral("exportSignalsPlot"))->isChecked();
                seen.all = dialog->findChild<QRadioButton *>(QStringLiteral("exportRangeAll"))->isChecked();
                seen.cursorsEnabled = dialog->findChild<QRadioButton *>(QStringLiteral("exportRangeCursors"))->isEnabled();
                seen.treeEnabled = dialog->findChild<QRadioButton *>(QStringLiteral("exportSignalsTree"))->isEnabled();
                seen.mode = dialog->findChild<QLabel *>(QStringLiteral("exportTimeMode"))->text();
                seen.paths = dialog->signalPaths();
                seen.options = dialog->options();
                dialog->reject();
            });
        };

        /* Умолчания: найденные лучи текущего графика, весь захват; без курсоров участка X1–X2 нет. */
        Seen seen;

        inspect(seen);

        action->trigger();
        QVERIFY(seen.shown);
        QVERIFY(seen.plot);
        QCOMPARE(seen.paths, QStringList({statePath, adcPath}));
        QVERIFY(seen.all);
        QVERIFY(!seen.cursorsEnabled);
        QVERIFY(!seen.treeEnabled);
        QVERIFY(seen.mode.contains(QStringLiteral("устройств")));
        QVERIFY(!seen.options.hasFrom() && !seen.options.hasTo());
        QVERIFY(seen.options.form == um::CsvForm::Wide);
        QCOMPARE(seen.options.separator, QChar(QLatin1Char(';')));
        QCOMPARE(seen.options.decimal, QChar(QLatin1Char(',')));
        QVERIFY(seen.options.bom);

        /* С курсорами - участок X1–X2; режим времени - как на графике. Тот же диалог - из меню графика. */
        um::WaveformView *view = window.currentPlot()->view();

        view->placeCursorAt(0, 3000);
        view->placeCursorAt(1, 1000);
        view->setTimeMode(um::TimeMode::Pc);
        tree->selectionModel()->select(signalByPath(tree->model(), adcPath), QItemSelectionModel::Select | QItemSelectionModel::Rows);

        std::unique_ptr<QMenu> menu(view->createPlotMenu(QPoint(view->width() / 2, 10), false));
        QAction *plotExport = menu->findChild<QAction *>(QStringLiteral("plotMenuExport"));

        QVERIFY(plotExport && plotExport->isEnabled());
        inspect(seen, [](um::ExportDialog *dialog) {
            dialog->setRange(um::ExportDialog::Range::Cursors);
            dialog->setScope(um::ExportDialog::Scope::Tree);
        });
        plotExport->trigger();
        QVERIFY(seen.shown);
        QVERIFY(seen.cursorsEnabled);
        QVERIFY(seen.treeEnabled);
        QCOMPARE(seen.paths, QStringList({adcPath}));
        QCOMPARE(seen.options.from, um::TimeUs(1000));
        QCOMPARE(seen.options.to, um::TimeUs(3000));
        QVERIFY(seen.options.timeMode == um::TimeMode::Pc);
        QVERIFY(seen.mode.contains(QStringLiteral("ПК")));

        /* Запись идёт и на ходу захвата: выгружается принятое к этому моменту. */
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("опыт.csv"));
        um::CsvExportOptions options;
        QString error;

        options.signalPaths = QStringList({statePath, adcPath});
        QVERIFY(window.engine()->captureState() == um::Engine::CaptureState::Running);
        QVERIFY2(window.exportCsvFile(path, options, &error), qPrintable(error));

        QFile file(path);

        QVERIFY(file.open(QIODevice::ReadOnly));

        const QList<QByteArray> lines = file.readAll().split('\n');

        QCOMPARE(lines.first(), QByteArray("\xEF\xBB\xBF" "time, s;2A/CH/STATE;2A/CH/ADC\r"));
        QVERIFY(lines.size() >= 3);
        QVERIFY(lines.at(1).endsWith(";recv;100\r"));
        file.close();

        /* Ошибка записи - текст для окна, файла нет. */
        QVERIFY(!window.exportCsvFile(dir.filePath(QStringLiteral("нет/out.csv")), options, &error));
        QVERIFY(!error.isEmpty());

        window.engine()->stopUdp();
        QVERIFY(action->isEnabled());
        window.engine()->clearCapture();
        QVERIFY(!action->isEnabled());
    }

    void marksAndAgentServerAreWiredIntoWindow()
    {
        um::MainWindow w;

        w.resize(1500, 850);
        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));

        auto *panel = w.findChild<um::MarksPanel *>();
        auto *dock = w.findChild<QDockWidget *>(QStringLiteral("marksDock"));

        QVERIFY(panel);
        QVERIFY(dock);

        /* Метки относятся к захвату: у всех графиков одно хранилище - то, что ведёт движок. */
        um::PlotTab *first = w.currentPlot() ? w.currentPlot() : w.addPlotTab();
        um::PlotTab *second = w.addPlotTab();

        QCOMPARE(first->view()->marks(), w.engine()->marks());
        QCOMPARE(second->view()->marks(), w.engine()->marks());

        um::Mark mark;

        mark.start = 5000000;
        mark.text = QStringLiteral("здесь");

        const int id = w.engine()->marks()->add(mark);

        QCOMPARE(first->view()->marks()->marks().size(), 1);

        /* Строка в панели переносит текущий график к метке. */
        second->view()->setFollow(false);
        second->view()->setView(60000000, 1000000);
        emit panel->goToRequested(id);
        QVERIFY(second->view()->viewStart() <= 5000000);
        QVERIFY(second->view()->viewStart() + second->view()->viewSpan() >= 5000000);

        /* Метка, выбранная на графике, выделяется в панели. */
        emit second->view()->markActivated(id);
        QCOMPARE(panel->selectedIds(), QVector<int>({id}));

        /* Сервер для агента включается из меню; без включения порт не слушается. */
        QAction *mcp = w.findChild<QAction *>(QStringLiteral("mcpAction"));

        QVERIFY(mcp);
        QVERIFY(mcp->isCheckable());
        QVERIFY(w.findChild<QAction *>(QStringLiteral("mcpCopyCommand")));

        /* Снимок окна с метками на настоящем захвате: файл задаётся переменной UNIMON_TEST_CAPTURE. */
        const QString shots = qEnvironmentVariable("UNIMON_TEST_SHOTS");
        const QString capture = qEnvironmentVariable("UNIMON_TEST_CAPTURE");

        if (shots.isEmpty() || capture.isEmpty()) {
            return;
        }

        QString error;

        QVERIFY2(w.openCaptureFile(capture, &error), qPrintable(error));

        QStringList paths;
        const um::Registry *registry = w.engine()->registry();

        for (int i = 0; i < registry->signalCount() && paths.size() < 9; i++) {
            paths.append(registry->signal(i).path);
        }

        w.addToPlot(paths);

        um::WaveformView *view = w.currentPlot()->view();
        um::Mark point;
        um::Mark interval;
        um::Mark agent;

        view->setFollow(false);
        view->setView(0, 20000000);
        point.start = 4000000;
        point.signal = paths.value(0);
        point.text = QStringLiteral("странный переход");
        interval.interval = true;
        interval.start = 8000000;
        interval.end = 11000000;
        interval.signal = paths.value(2);
        interval.text = QStringLiteral("слишком долго");
        agent.interval = true;
        agent.start = 13500000;
        agent.end = 14200000;
        agent.author = um::MarkAuthor::Agent;
        agent.signal = paths.value(1);
        agent.text = QStringLiteral("причина: таймаут в FSM");
        w.engine()->marks()->clear();
        w.engine()->marks()->add(point);
        w.engine()->marks()->add(interval);
        w.engine()->marks()->add(agent);
        w.engine()->marks()->setNote(QStringLiteral("Стенд 2. На 0:08 выдернули кабель питания."));
        view->placeCursorAt(0, 8000000);
        view->placeCursorAt(1, 11000000);
        dock->show();
        dock->raise();
        QTest::qWait(300);
        QDir().mkpath(shots);
        QVERIFY(w.grab().save(shots + QStringLiteral("/marks.png")));

        /* Файл меток рядом с захватом тест за собой убирает. */
        w.engine()->marks()->clear();
    }

    /*
     * COM-порты на панели: у каждого своя скорость, выбор и скорость переживают
     * перезапуск и исчезновение порта, "Старт" открывает отмеченные порты с их скоростью.
     */
    void serialPortsOnSourcesPanel()
    {
        const auto panel = [](um::MainWindow &w) { return w.findChild<um::SourcesPanel *>(); };
        const auto port = [](const QString &id) { return um::NetAdapter{id, id + QStringLiteral(" - переходник")}; };
        const auto item = [](um::MainWindow &w, const QString &id) -> QTreeWidgetItem * {
            auto *tree = w.findChild<QTreeWidget *>(QStringLiteral("serialPorts"));

            for (int i = 0; i < tree->topLevelItemCount(); i++) {
                if (tree->topLevelItem(i)->data(0, Qt::UserRole).toString() == id) {
                    return tree->topLevelItem(i);
                }
            }

            return nullptr;
        };
        const auto baud = [&item](um::MainWindow &w, const QString &id) {
            return qobject_cast<QComboBox *>(item(w, id)->treeWidget()->itemWidget(item(w, id), 1));
        };
        const QString a = QStringLiteral("COM41");
        const QString b = QStringLiteral("COM42");

        {
            um::MainWindow window;

            panel(window)->applyPorts({port(a), port(b)}, QString());
            QVERIFY(item(window, a) && item(window, b));
            QCOMPARE(baud(window, a)->currentText(), QStringLiteral("115200"));

            item(window, a)->setCheckState(0, Qt::Checked);
            baud(window, a)->setCurrentText(QStringLiteral("921600"));
            baud(window, b)->setCurrentText(QStringLiteral("250000")); // не из списка, не отмечен

            if (!qEnvironmentVariable("UNIMON_TEST_SHOTS").isEmpty()) {
                window.show();
                QVERIFY(QTest::qWaitForWindowExposed(&window));
                panel(window)->applyPorts({port(a), port(b)}, QString());
                QDir().mkpath(qEnvironmentVariable("UNIMON_TEST_SHOTS"));
                QVERIFY(panel(window)->grab().save(qEnvironmentVariable("UNIMON_TEST_SHOTS") + QStringLiteral("/sources.png")));
            }

            /* Недописанная скорость прежнюю не затирает. */
            baud(window, a)->setEditText(QStringLiteral("92"));
            QCOMPARE(panel(window)->portBaud(a), 921600);

            /* Ввод закончен - в поле снова скорость, с которой порт откроют. */
            emit baud(window, a)->lineEdit()->editingFinished();
            QCOMPARE(baud(window, a)->currentText(), QStringLiteral("921600"));

            /* Набранная цифра не дополняется до скорости из списка. */
            baud(window, b)->lineEdit()->clear();
            QTest::keyClicks(baud(window, b)->lineEdit(), QStringLiteral("2"));
            QCOMPARE(baud(window, b)->currentText(), QStringLiteral("2"));
            QCOMPARE(panel(window)->portBaud(b), 250000);
            emit baud(window, b)->lineEdit()->editingFinished();
            QCOMPARE(baud(window, b)->currentText(), QStringLiteral("250000"));

            /* Порт пропал и вернулся - отметка и скорость на месте. */
            panel(window)->applyPorts({port(b)}, QString());
            QVERIFY(!item(window, a));
            panel(window)->applyPorts({port(a), port(b)}, QString());
            QCOMPARE(item(window, a)->checkState(0), Qt::Checked);
            QCOMPARE(baud(window, a)->currentText(), QStringLiteral("921600"));

            window.close();
        }

        {
            um::MainWindow window;
            QVector<QPair<QString, int>> opened;

            window.engine()->serialSource()->setOpener([&](const QString &name, int speed, QString *error) -> QIODevice * {
                opened.append({name, speed});
                *error = QStringLiteral("занят");

                return nullptr;
            });

            const um::SourceChoice choice = panel(window)->choice();

            QCOMPARE(choice.serial, QVector<um::SerialChoice>({um::SerialChoice{a, 921600, true},
                                                               um::SerialChoice{b, 250000, false}}));
            QVERIFY(!window.engine()->sourcesActive());

            panel(window)->applyPorts({port(a), port(b)}, QString());
            QCOMPARE(item(window, a)->checkState(0), Qt::Checked);
            QCOMPARE(item(window, b)->checkState(0), Qt::Unchecked);
            QCOMPARE(baud(window, b)->currentText(), QStringLiteral("250000"));

            /* Старт открывает только отмеченный порт, с его скоростью; отказ виден в строке состояния. */
            window.findChild<QCheckBox *>(QStringLiteral("udpEnabled"))->setChecked(false);

            auto *adapters = window.findChild<QListWidget *>(QStringLiteral("hsrAdapters"));

            for (int i = 0; i < adapters->count(); i++) {
                adapters->item(i)->setCheckState(Qt::Unchecked);
            }

            startAction(window)->trigger();
            QCOMPARE(opened, (QVector<QPair<QString, int>>({{a, 921600}})));
            QVERIFY(!window.engine()->sourcesActive());
            QTRY_VERIFY(panel(window)->statusText().contains(QStringLiteral("COM41: занят")));

            /* Пока ждали сообщения, наблюдатель мог подставить настоящие порты машины. */
            panel(window)->applyPorts({port(a), port(b)}, QString());
            item(window, a)->setCheckState(0, Qt::Unchecked);
            baud(window, b)->setCurrentText(QStringLiteral("115200"));
            window.close();
        }
    }

    void severalCaptureFilesOpenAsOne()
    {
        using testcapture::kSec;
        using testcapture::kWall;
        using testcapture::writeCapture;

        QTemporaryDir dir;
        const QString a = dir.filePath(QStringLiteral("run_14.umrec"));
        const QString b = dir.filePath(QStringLiteral("run_15.umrec"));
        const QString c = dir.filePath(QStringLiteral("run_16.umrec"));
        testcapture::Stream stream;
        QString error;

        /* Архив, нарезанный по часам: три файла подряд, схема только в первом. */
        QVERIFY(writeCapture(a, 5 * kSec, kWall, stream.schema(5 * kSec, kSec) + stream.data(5 * kSec, 15 * kSec, kSec)));
        QVERIFY(writeCapture(b, 15 * kSec, kWall + 10000, stream.data(15 * kSec, 25 * kSec, 11 * kSec)));
        QVERIFY(writeCapture(c, 25 * kSec, kWall + 20000, stream.data(25 * kSec, 35 * kSec, 21 * kSec)));

        um::MainWindow window;

        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));

        auto *tree = window.findChild<QTreeView *>(QStringLiteral("signalTree"));
        auto *state = window.findChild<QLabel *>(QStringLiteral("captureState"));

        QVERIFY(state);

        QVERIFY2(window.openCaptureFiles({b, a}, &error), qPrintable(error));
        QCOMPARE(window.engine()->captureFiles(), QStringList({a, b}));
        QVERIFY2(window.windowTitle().endsWith(QStringLiteral(" — run_14.umrec + 1 файл")), qPrintable(window.windowTitle()));
        QVERIFY2(state->text().startsWith(QStringLiteral("Захват из 2 файлов · ")), qPrintable(state->text()));
        QVERIFY(signalByPath(tree->model(), testcapture::kAdc).isValid());

        /* Перетащили три файла - открылись одним захватом. */
        QMimeData mime;

        mime.setUrls({QUrl::fromLocalFile(c), QUrl::fromLocalFile(a), QUrl::fromLocalFile(b)});

        QDragEnterEvent enter(QPoint(50, 50), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);

        QApplication::sendEvent(&window, &enter);
        QVERIFY(enter.isAccepted());

        QDropEvent drop(QPointF(50, 50), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);

        QApplication::sendEvent(&window, &drop);
        QTRY_COMPARE(window.engine()->captureFiles(), QStringList({a, b, c}));
        QVERIFY2(window.windowTitle().endsWith(QStringLiteral(" — run_14.umrec + 2 файла")), qPrintable(window.windowTitle()));
        QCOMPARE(window.engine()->registry()->now(), 29 * kSec + 9 * testcapture::kStep);

        /* Один файл - как прежде. */
        QVERIFY2(window.openCaptureFile(c, &error), qPrintable(error));
        QVERIFY2(window.windowTitle().endsWith(QStringLiteral(" — run_16.umrec")), qPrintable(window.windowTitle()));
        QVERIFY2(state->text().startsWith(QStringLiteral("Захват из файла · ")), qPrintable(state->text()));

        window.close();
    }

    /* Диалог "Запись захвата": умолчания, папка и кольцо, перевод в настройки записи. */
    void recordingDialogFields()
    {
        um::RecordingDialog dialog{um::RecordingChoice()};
        auto *temp = dialog.findChild<QRadioButton *>(QStringLiteral("recordTemp"));
        auto *folder = dialog.findChild<QRadioButton *>(QStringLiteral("recordFolder"));
        auto *path = dialog.findChild<QLineEdit *>(QStringLiteral("recordFolderPath"));
        auto *period = dialog.findChild<QComboBox *>(QStringLiteral("recordPeriod"));
        auto *partMb = dialog.findChild<QSpinBox *>(QStringLiteral("recordPartMb"));
        auto *ring = dialog.findChild<QRadioButton *>(QStringLiteral("recordLimitRing"));
        auto *stop = dialog.findChild<QRadioButton *>(QStringLiteral("recordLimitStop"));
        auto *ringGb = dialog.findChild<QSpinBox *>(QStringLiteral("recordRingGb"));
        auto *ringDays = dialog.findChild<QSpinBox *>(QStringLiteral("recordRingDays"));
        auto *minFree = dialog.findChild<QSpinBox *>(QStringLiteral("recordMinFreeGb"));
        auto *buttons = dialog.findChild<QDialogButtonBox *>();

        QVERIFY(temp && folder && path && period && partMb && ring && stop && ringGb && ringDays && minFree && buttons);

        /* По умолчанию - временный файл, как раньше. */
        QVERIFY(temp->isChecked());
        QVERIFY(!path->isEnabled());
        QCOMPARE(period->currentData().toInt(), 60);
        QCOMPARE(partMb->value(), 1024);
        QVERIFY(stop->isChecked());
        QCOMPARE(ringGb->value(), 100);
        QCOMPARE(ringDays->value(), 0);
        QCOMPARE(minFree->value(), 2);
        QVERIFY(dialog.choice() == um::RecordingChoice());

        /* В папку без папки - нельзя. */
        folder->setChecked(true);
        QVERIFY(path->isEnabled());
        QVERIFY(!ringGb->isEnabled());
        QVERIFY(!buttons->button(QDialogButtonBox::Ok)->isEnabled());

        path->setText(QDir::toNativeSeparators(QStringLiteral("D:/arch")));
        period->setCurrentIndex(period->findData(15));
        partMb->setValue(256);
        ring->setChecked(true);
        QVERIFY(ringGb->isEnabled() && ringDays->isEnabled());
        ringGb->setValue(500);
        ringDays->setValue(30);
        minFree->setValue(5);
        QVERIFY(buttons->button(QDialogButtonBox::Ok)->isEnabled());

        const um::RecordingChoice c = dialog.choice();

        QVERIFY(c.folder && c.ring);
        QCOMPARE(c.path, QStringLiteral("D:/arch"));
        QCOMPARE(c.periodMinutes, 15);

        const um::ArchiveFolderOptions o = um::RecordingDialog::options(c);

        QCOMPARE(o.folder, QStringLiteral("D:/arch"));
        QCOMPARE(o.prefix, QStringLiteral("unimon"));
        QCOMPARE(o.partSeconds, 15 * 60);
        QCOMPARE(o.maxPartBytes, 256LL * 1024 * 1024);
        QVERIFY(o.limit == um::ArchiveLimit::Ring);
        QCOMPARE(o.ringMaxBytes, 500 * um::kGiB);
        QCOMPARE(o.ringMaxDays, 30);
        QCOMPARE(o.minFreeBytes, 5 * um::kGiB);
        QCOMPARE(o.warnFreeBytes, 10 * um::kGiB);

        /* Выбор из сеанса открывается как был. */
        um::RecordingDialog again(c);

        QVERIFY(again.choice() == c);
    }

    /* Запись в папку архива: части, строка состояния, "сохранить" закрыто, ничего не спрашивается, выбор помнится. */
    void recordingToArchiveFolder()
    {
        QTemporaryDir dir;
        const QString folder = dir.filePath(QStringLiteral("arch"));
        um::RecordingChoice choice;
        QString error;

        choice.folder = true;
        choice.path = folder;

        {
            um::MainWindow window;
            bool asked = false;

            window.setEraseConfirm([&asked] {
                asked = true;
                return true;
            });
            window.show();
            QVERIFY(QTest::qWaitForWindowExposed(&window));

            auto *recording = window.findChild<QAction *>(QStringLiteral("recordingAction"));
            auto *openFolder = window.findChild<QAction *>(QStringLiteral("openArchiveFolderAction"));
            auto *archive = window.findChild<QLabel *>(QStringLiteral("archiveState"));
            auto *state = window.findChild<QLabel *>(QStringLiteral("captureState"));
            auto *bar = window.findChild<QToolBar *>(QStringLiteral("captureToolBar"));
            QAction *save = nullptr;

            for (QAction *a : bar->actions()) {
                if (a->toolTip().startsWith(QStringLiteral("Сохранить захват"))) {
                    save = a;
                }
            }

            QVERIFY(recording && openFolder && archive && state && save);
            QVERIFY(recording->isEnabled());
            QVERIFY(window.recordingChoice() == um::RecordingChoice());
            QVERIFY2(window.setRecordingChoice(choice, &error), qPrintable(error));
            QVERIFY(window.engine()->recordMode() == um::Engine::RecordMode::Folder);

            const quint16 port = freePort();

            window.findChild<QSpinBox *>(QStringLiteral("udpPort"))->setValue(port);
            startAction(window)->trigger();
            QVERIFY(window.engine()->captureState() == um::Engine::CaptureState::Running);
            QVERIFY(window.engine()->isFolderCapture());

            Module module(port);

            module.burst(1);
            QTRY_VERIFY(window.engine()->ingest()->totals().datagrams > 0);

            /* Строка состояния - про архив; сохранять нечего; куда писать - не меняется на ходу. */
            QTRY_VERIFY2(archive->text().startsWith(QStringLiteral("Архив: %1 · часть ").arg(QDir::toNativeSeparators(QDir(folder).absolutePath()))),
                         qPrintable(archive->text()));
            QVERIFY2(archive->text().contains(QStringLiteral(" · 1 часть · ")), qPrintable(archive->text()));
            QVERIFY2(archive->text().contains(QStringLiteral(" · свободно ")), qPrintable(archive->text()));
            QVERIFY(archive->isVisible());
            QVERIFY(!save->isEnabled());
            QVERIFY2(save->toolTip().contains(QStringLiteral("уже записан в папку архива")), qPrintable(save->toolTip()));
            QVERIFY(!recording->isEnabled());
            QVERIFY(!window.setRecordingChoice(um::RecordingChoice(), &error));
            QVERIFY2(state->text().contains(QStringLiteral("в папке архива")), qPrintable(state->text()));

            /* Метка ложится в файл меток части. */
            um::Mark mark;

            mark.start = window.engine()->registry()->now();
            mark.text = QStringLiteral("здесь");
            window.engine()->marks()->add(mark);

            const QStringList parts = um::archiveParts(folder);

            QCOMPARE(parts.size(), 1);
            QVERIFY(QFileInfo::exists(um::MarkStore::markFileFor(parts.first())));

            /* Новый захват не спрашивает о сохранении: данные уже в папке. */
            QVERIFY(window.confirmErase());
            QVERIFY(!asked);

            stopAction(window)->trigger();
            QVERIFY(recording->isEnabled());
            QVERIFY(!save->isEnabled());
            QTRY_VERIFY(archive->text().isEmpty());
            QVERIFY(window.confirmErase());
            QVERIFY(!asked);

            /* Папку открывают одним захватом. */
            QVERIFY2(window.openArchiveFolder(folder, QString(), &error), qPrintable(error));
            QVERIFY(window.engine()->captureState() == um::Engine::CaptureState::File);
            QCOMPARE(window.engine()->captureFiles(), parts);
            QCOMPARE(window.engine()->marks()->marks().size(), 1);
            QVERIFY(save->isEnabled());

            QVERIFY(!window.openArchiveFolder(dir.path(), QString(), &error));
            QVERIFY2(error.contains(QStringLiteral("нет частей архива")), qPrintable(error));

            window.close();
        }

        /* Выбор пережил перезапуск. */
        um::Session session;

        QVERIFY(um::Session::load(um::Session::defaultPath(), session));
        QVERIFY(session.recording == choice);

        um::MainWindow again;

        QVERIFY(again.recordingChoice() == choice);
        QVERIFY(again.engine()->recordMode() == um::Engine::RecordMode::Folder);
        QCOMPARE(again.engine()->recordOptions().folder, folder);
    }

    /* Временный файл: мало места - предупреждение в строке состояния; меньше минимума - запись остановлена. */
    void tempFileSpaceGuardInStatusBar()
    {
        std::atomic<qint64> free(3 * um::kGiB);
        um::MainWindow window;

        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        window.engine()->configureArchive([&free](um::ArchiveFolder *archive) {
            archive->setPollIntervalMs(0);
            archive->setFreeSpaceQuery([&free](const QString &) { return free.load(); });
        });

        auto *archive = window.findChild<QLabel *>(QStringLiteral("archiveState"));
        auto *state = window.findChild<QLabel *>(QStringLiteral("captureState"));
        const quint16 port = freePort();

        window.findChild<QSpinBox *>(QStringLiteral("udpPort"))->setValue(port);
        startAction(window)->trigger();
        QVERIFY(!window.engine()->isFolderCapture());

        /* По умолчанию минимум 2 ГБ, предупреждение - при 7 ГБ. */
        QTRY_VERIFY2(archive->text().startsWith(QStringLiteral("Мало места для временного файла захвата: свободно 3 ГБ")),
                     qPrintable(archive->text()));
        QVERIFY(archive->text().contains(QStringLiteral("запись остановится при 2 ГБ")));

        free = um::kGiB;
        window.engine()->configureArchive([](um::ArchiveFolder *a) { a->poll(); });
        QTRY_VERIFY(!window.engine()->recordError().isEmpty());
        QTRY_VERIFY2(state->text().contains(QStringLiteral("на диск не пишется, сохранить захват не получится: на диске")),
                     qPrintable(state->text()));
        QVERIFY(state->text().contains(QStringLiteral("запись остановлена")));
        QVERIFY(window.engine()->captureState() == um::Engine::CaptureState::Running);
        QTRY_VERIFY(archive->text().isEmpty());

        stopAction(window)->trigger();
        window.setEraseConfirm([] { return true; });
        window.close();
    }
};

QTEST_MAIN(TestMainWindow)
#include "tst_mainwindow.moc"
