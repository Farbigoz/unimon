/*
 * Большой архив в окне unimon (A4): открытие по участкам, весь период по сводке,
 * подробный участок в фоне по приближению, значения и измерения, переход к
 * сменам, метки, экспорт, агент, отмена открытия, закрытие архива новым захватом.
 *
 * Архив - из tst_partindex и tst_archivereader (testarchive.h): четыре части двух
 * процессов с промежутком, перезапуски, перепрошивка, строки. Образец - тот же
 * архив, разобранный целиком (loadCaptureFiles), и график на его реестре: в
 * подробном участке отрезки лучей, значения и измерения должны совпасть.
 * Сравнение - по времени ПК (у времени устройств сдвиг эпохи в участке - на его
 * конец, а у полного разбора - на конец архива).
 */

#include "testarchive.h"

#include "unimon/agent/query.h"
#include "unimon/app/archiveview.h"
#include "unimon/app/mainwindow.h"
#include "unimon/app/plottab.h"
#include "unimon/app/signaltreemodel.h"
#include "unimon/app/waveformview.h"
#include "unimon/core/csvexport.h"
#include "unimon/engine/engine.h"
#include "unimon/io/archivereader.h"

#include <QAction>
#include <QFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTreeView>
#include <QUdpSocket>
#include <QtTest>

#include <atomic>

using namespace um;
using namespace testarchive;

namespace {

const QString kState = QStringLiteral("3A/CH/STATE");
const QString kUp = QStringLiteral("3A/CH/UP");
const QString kAdc = QStringLiteral("3A/CH/ADC");
const QString kTemp = QStringLiteral("3A/ENV/TEMP");
const QString kFsm = QStringLiteral("3A/LOGIC/FSM");
const QString kText = QStringLiteral("3A/LOG/TEXT");
const QString kState5 = QStringLiteral("5A/CH/STATE");

ArchiveOptions archiveOptions()
{
    ArchiveOptions o;

    o.index = testOptions();
    o.overviewBuckets = 10; // интервалы сводки в памяти по 25 с: разрешения и из памяти, и из индексов
    return o;
}

/* Окно, которое открывает архив по участкам при любом объёме; подробно - окно не шире 20 с. */
void setUpArchive(MainWindow &window)
{
    window.setArchiveThreshold(0);
    window.setArchiveOptions(archiveOptions());
    window.archiveView()->setDetailSpanUs(20 * kSec);
    window.archiveView()->setWindowLimits(10 * kSec, 60 * kSec);
}

QModelIndex signalByPath(const QAbstractItemModel *model, const QString &path, const QModelIndex &parent = QModelIndex())
{
    for (int row = 0; row < model->rowCount(parent); row++) {
        const QModelIndex index = model->index(row, 0, parent);

        if (index.data(SignalTreeModel::PathRole).toString() == path) {
            return index;
        }

        const QModelIndex found = signalByPath(model, path, index);

        if (found.isValid()) {
            return found;
        }
    }

    return QModelIndex();
}

QString runText(const TraceRun &r)
{
    return QStringLiteral("[%1, %2) n=%3 %4..%5 %6->%7")
        .arg(r.start)
        .arg(r.end)
        .arg(r.samples)
        .arg(r.min)
        .arg(r.max)
        .arg(r.first)
        .arg(r.last);
}

/* Первое различие отрезков; пусто - равны. */
QString compareRuns(const QVector<TraceRun> &got, const QVector<TraceRun> &expected)
{
    for (int i = 0; i < qMin(got.size(), expected.size()); i++) {
        const TraceRun &a = got[i];
        const TraceRun &b = expected[i];

        if (a.start != b.start || a.end != b.end || a.samples != b.samples || a.min != b.min || a.max != b.max
            || a.first != b.first || a.last != b.last) {
            return QStringLiteral("отрезок %1: %2, ожидался %3").arg(i).arg(runText(a), runText(b));
        }
    }

    if (got.size() != expected.size()) {
        return QStringLiteral("отрезков %1, ожидалось %2").arg(got.size()).arg(expected.size());
    }

    return QString();
}

/* Свободный порт UDP. */
quint16 freePort()
{
    QUdpSocket probe;

    return probe.bind(QHostAddress(QHostAddress::LocalHost), quint16(0)) ? probe.localPort() : quint16(0);
}

/* Указатель ушёл с графика: значения у имён - в X1 или на краю окна, а не под указателем. */
void leave(QWidget *widget)
{
    QEvent event(QEvent::Leave);

    QApplication::sendEvent(widget, &event);
}

QByteArray readAll(const QString &path)
{
    QFile file(path);

    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

} // namespace

class TestArchiveView : public QObject
{
    Q_OBJECT

private:
    QTemporaryDir m_dir;
    QStringList m_paths;
    Registry m_full;
    std::unique_ptr<Ingest> m_fullIngest;

    /* График на реестре полного разбора: те же лучи, размер, окно и курсоры, что у view. */
    void match(WaveformView &reference, const WaveformView &view)
    {
        leave(const_cast<WaveformView *>(&view));
        reference.resize(view.size());
        reference.setNameWidth(view.nameWidthSetting());
        reference.setTimeMode(view.timeMode());
        reference.setTraceConfigs(view.traceConfigs());
        reference.setView(view.viewStart(), view.viewSpan());
        reference.clearCursors();

        for (int i = 0; i < 2; i++) {
            TimeUs t = 0;

            if (view.cursor(i, &t)) {
                reference.placeCursorAt(i, t);
            }
        }
    }

    WaveformView *openArchiveView(MainWindow &window)
    {
        QString error;

        setUpArchive(window);
        window.show();

        if (!QTest::qWaitForWindowExposed(&window)) {
            return nullptr;
        }

        if (!window.openCaptureFiles(m_paths, &error)) {
            qWarning("%s", qPrintable(error));
            return nullptr;
        }

        WaveformView *view = window.currentPlot()->view();

        view->setTimeMode(TimeMode::Pc);
        window.addToPlot({kState, kUp, kAdc, kTemp, kFsm, kText, kState5});
        view->setTraceStyle(view->tracePaths().indexOf(kAdc), TraceStyle::Analog);

        return view;
    }

private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QVERIFY(m_dir.isValid());
        m_paths = writeArchive(QDir(m_dir.path()));
        QCOMPARE(m_paths.size(), 4);
        m_fullIngest = std::make_unique<Ingest>(&m_full);
        QVERIFY(loadCaptureFiles(m_paths, &m_full, m_fullIngest.get()));
    }

    void init() { QFile::remove(Session::defaultPath()); }

    void cleanupTestCase() { QFile::remove(Session::defaultPath()); }

    /* Небольшой захват по-прежнему разбирается целиком; большой (здесь - порог 0) - по участкам, весь период сразу. */
    void opensWholePeriodBySummary()
    {
        {
            MainWindow window;
            QString error;

            QVERIFY2(window.openCaptureFiles(m_paths, &error), qPrintable(error));
            QVERIFY(!window.engine()->archive());
            QVERIFY(window.engine()->registry()->signal(window.engine()->registry()->findSignal(kAdc)).series.size() > 1);
        }

        MainWindow window;
        WaveformView *view = openArchiveView(window);

        QVERIFY(view);

        const std::shared_ptr<const ArchiveReader> reader = window.engine()->archive();

        QVERIFY(reader);
        QCOMPARE(window.engine()->captureState(), Engine::CaptureState::File);
        QCOMPARE(window.engine()->captureFiles(), m_paths);
        QCOMPARE(window.archiveView()->reader(), reader);

        /* Дерево - все сигналы архива, значение - на конец архива. */
        const QAbstractItemModel *model = window.findChild<QTreeView *>(QStringLiteral("signalTree"))->model();

        for (int i = 0; i < m_full.signalCount(); i++) {
            QVERIFY2(signalByPath(model, m_full.signal(i).path).isValid(), qPrintable(m_full.signal(i).path));
        }

        const QModelIndex state = signalByPath(model, kState);
        const SignalInfo &fullState = m_full.signal(m_full.findSignal(kState));

        QCOMPARE(state.sibling(state.row(), SignalTreeModel::ColValue).data().toString(),
                 Registry::formatValue(fullState, fullState.series.lastValue()));

        /* Весь период на шкале, лучи найдены, разрывы и перезапуски - из очертания архива. */
        QVERIFY(view->viewStart() <= 0);
        QVERIFY(view->viewStart() + view->viewSpan() >= reader->durationUs());

        for (int row = 0; row < view->traceCount(); row++) {
            QVERIFY(view->traceResolved(row));
        }

        view->repaint();
        QTest::qWait(50);
        QCOMPARE(window.archiveView()->loadsStarted(), 0);
        QVERIFY(!window.archiveView()->window());
        QVERIFY2(view->archiveBadgeText().startsWith(QStringLiteral("сводка по")), qPrintable(view->archiveBadgeText()));

        /*
         * Отрезки по сводке - по интервалам сводки читателя: у кривой - огибающая с
         * значением на начало, у состояний - значение на конец интервала; и в
         * пределах огибающей - все значения полного разбора.
         */
        const TimeUs resolution = view->archiveResolution();

        QVERIFY(resolution >= reader->bucketUs());

        for (const QString &path : {kState, kAdc, kTemp, kFsm}) {
            const int row = view->tracePaths().indexOf(path);
            const QVector<TraceRun> runs = view->traceRuns(row);
            const int signal = reader->findSignal(path);
            const QVector<SignalSummary> buckets =
                reader->signalSummary(signal, view->viewStart() - resolution, view->viewStart() + view->viewSpan(), resolution);
            const SignalInfo &full = m_full.signal(m_full.findSignal(path));
            const bool analog = view->traceStyle(row) == TraceStyle::Analog
                                || m_full.signal(m_full.findSignal(path)).kind == ValueKind::Float;

            QVERIFY2(!runs.isEmpty(), qPrintable(path));

            for (const TraceRun &run : runs) {
                int k = 0;

                while (k < buckets.size() && buckets[k].endUs <= run.start) {
                    k++;
                }

                QVERIFY2(k < buckets.size() && buckets[k].startUs <= run.start, qPrintable(path + runText(run)));

                const SignalSummary &b = buckets[k];

                if (analog) {
                    QVERIFY2(run.end <= b.endUs, qPrintable(path + runText(run)));

                    if (b.changes == 0) {
                        QCOMPARE(run.samples, 1);
                        QCOMPARE(run.first, b.last);
                    } else {
                        QVERIFY(run.samples > 1);
                        QVERIFY(run.min <= b.min && run.max >= b.max);
                        const bool carried = k > 0 && buckets[k - 1].known;

                        QCOMPARE(run.first, carried ? buckets[k - 1].last : run.min);
                        QCOMPARE(run.last, b.last);
                    }

                    /* Огибающая держит все отсчёты полного разбора в отрезке. */
                    for (int i = 0; i < full.series.size(); i++) {
                        const TimeUs t = full.series.pcAt(i);

                        if (t >= run.start && t < run.end) {
                            QVERIFY2(full.series.valueAt(i) >= run.min && full.series.valueAt(i) <= run.max,
                                     qPrintable(QStringLiteral("%1 %2 at %3").arg(path, runText(run)).arg(t)));
                        }
                    }
                } else {
                    /* Полоса - значение на конец каждого задетого интервала. */
                    for (int j = k; j < buckets.size() && buckets[j].startUs < run.end; j++) {
                        QVERIFY2(buckets[j].known && buckets[j].last == run.first, qPrintable(path + runText(run)));
                    }
                }
            }
        }

        /* Состояние в интервале без смен - то же, что у полного разбора на его конце. */
        const QVector<TraceRun> fsm = view->traceRuns(view->tracePaths().indexOf(kFsm));
        const SignalInfo &fullFsm = m_full.signal(m_full.findSignal(kFsm));

        QVERIFY(std::any_of(fsm.begin(), fsm.end(), [&](const TraceRun &r) {
            return r.start <= 100 * kSec && 100 * kSec < r.end && r.first == fullFsm.series.valueAt(0);
        }));

        /* Сохранить одним файлом нельзя: действие закрыто и объяснено. */
        QAction *save = nullptr;

        for (QAction *action : window.findChildren<QAction *>()) {
            save = action->text() == QStringLiteral("Сохранить захват…") ? action : save;
        }

        QVERIFY(save);
        QVERIFY(!save->isEnabled());
        QVERIFY(save->toolTip().contains(QStringLiteral("по участкам")));
    }

    /* Один большой файл - тоже по участкам. */
    void singleFileByParts()
    {
        MainWindow window;
        QString error;

        setUpArchive(window);
        QVERIFY2(window.openCaptureFile(m_paths[1], &error), qPrintable(error));
        QVERIFY(window.engine()->archive());
        QCOMPARE(window.engine()->archive()->parts().size(), 1);
        QVERIFY(window.engine()->registry()->findSignal(kAdc) >= 0);
    }

    /* Приближение: участок грузится в фоне (поток интерфейса не ждёт), потом в его пределах - отсчёты как у полного разбора. */
    void zoomInLoadsDetailInBackground()
    {
        MainWindow window;
        WaveformView *view = openArchiveView(window);
        ArchiveView *archive = window.archiveView();

        QVERIFY(view);

        view->setView(100 * kSec, 10 * kSec);
        view->repaint();

        /* Запрос ушёл, а участка ещё нет: разбор идёт не в этом потоке. */
        QCOMPARE(archive->loadsStarted(), 1);
        QVERIFY(archive->isLoading());
        QVERIFY(!archive->window());
        QVERIFY2(view->archiveBadgeText().contains(QStringLiteral("загрузка участка")), qPrintable(view->archiveBadgeText()));

        QTRY_VERIFY_WITH_TIMEOUT(archive->window() != nullptr, 10000);
        QVERIFY(!archive->isLoading());
        QVERIFY(archive->window()->fromUs() <= 100 * kSec);
        QVERIFY(archive->window()->toUs() >= 110 * kSec);
        QVERIFY(archive->window()->toUs() - archive->window()->fromUs() <= 60 * kSec);
        QVERIFY2(view->archiveBadgeText().isEmpty(), qPrintable(view->archiveBadgeText()));

        WaveformView reference(&m_full);

        match(reference, *view);

        for (int row = 0; row < view->traceCount(); row++) {
            const QString diff = compareRuns(view->traceRuns(row), reference.traceRuns(row));

            QVERIFY2(diff.isEmpty(), qPrintable(view->tracePaths()[row] + QStringLiteral(": ") + diff));
        }

        /* Небольшой сдвиг и приближение - тот же участок. */
        view->setView(103 * kSec, 5 * kSec);
        view->repaint();
        QCOMPARE(archive->loadsStarted(), 1);
        match(reference, *view);

        for (int row = 0; row < view->traceCount(); row++) {
            QVERIFY(compareRuns(view->traceRuns(row), reference.traceRuns(row)).isEmpty());
        }

        /* Сдвиг дальше - новый запрос; ещё один сдвиг до его конца отменяет его, остаётся последний. */
        const quint64 generation = archive->windowGeneration();

        view->setView(180 * kSec, 10 * kSec);
        view->repaint();
        QCOMPARE(archive->loadsStarted(), 2);
        view->setView(225 * kSec, 10 * kSec);
        view->repaint();
        QCOMPARE(archive->loadsStarted(), 3);

        TimeUs from = 0;
        TimeUs to = 0;

        QVERIFY(archive->pending(&from, &to));
        QVERIFY(from <= 225 * kSec && to >= 235 * kSec);

        QTRY_VERIFY_WITH_TIMEOUT(!archive->isLoading(), 10000);
        QTest::qWait(50);
        QCOMPARE(archive->windowGeneration(), generation + 1);
        QVERIFY(archive->covers(225 * kSec, 235 * kSec));
        QVERIFY(!archive->covers(180 * kSec, 190 * kSec));

        /* Часть окна за участком - по сводке, в пределах участка - отсчёты. */
        view->setView(archive->window()->fromUs() - 8 * kSec, 16 * kSec);
        QVERIFY(view->archiveBadgeText().contains(QStringLiteral("сводка")));

        /* Отдаление: загрузка не нужна, начатая отменяется. */
        view->fitAll();
        view->repaint();
        QVERIFY(!archive->isLoading());
    }

    /* Значения у имени, измерение и переход к сменам: по сводке и в участке. */
    void cursorReadouts()
    {
        MainWindow window;
        WaveformView *view = openArchiveView(window);
        ArchiveView *archive = window.archiveView();
        WaveformView reference(&m_full);

        QVERIFY(view);

        const int fsm = view->tracePaths().indexOf(kFsm);
        const int adc = view->tracePaths().indexOf(kAdc);

        /* По сводке: без смен в интервале значение точное, со сменами у чисел - размах. */
        view->placeCursorAt(0, 100 * kSec);
        match(reference, *view);
        QCOMPARE(view->traceValueText(fsm), reference.traceValueText(fsm));
        QVERIFY2(view->traceValueText(adc).contains(QStringLiteral(" … ")), qPrintable(view->traceValueText(adc)));

        /* Измерение по сводке - примерное. */
        view->placeCursorAt(1, 200 * kSec);
        QVERIFY2(view->traceMeasureText(fsm).contains(QStringLiteral("≈")), qPrintable(view->traceMeasureText(fsm)));
        QVERIFY(view->traceChangeCount(fsm) >= 1);

        /* В участке - как у полного разбора. */
        view->clearCursors();
        view->setView(100 * kSec, 10 * kSec);
        view->repaint();
        QTRY_VERIFY_WITH_TIMEOUT(archive->window() != nullptr, 10000);
        view->placeCursorAt(0, 103300 * kMs);
        view->placeCursorAt(1, 107 * kSec);
        match(reference, *view);

        for (int row = 0; row < view->traceCount(); row++) {
            QCOMPARE(view->traceValueText(row), reference.traceValueText(row));
            QCOMPARE(view->traceMeasureText(row), reference.traceMeasureText(row));
            QCOMPARE(view->traceChangeCount(row), reference.traceChangeCount(row));
        }

        /* Переход к сменам - по всему архиву, через промежуток и части без загруженного участка. */
        const SignalInfo &full = m_full.signal(m_full.findSignal(kFsm));

        QVERIFY(full.series.size() >= 2);
        view->clearCursors();
        view->fitAll();

        /* Выбор луча щелчком по имени (колонка имён у левого края). */
        QTest::mouseClick(view, Qt::LeftButton, Qt::NoModifier, QPoint(20, view->traceRect(fsm).center().y()));
        leave(view);
        QCOMPARE(view->selectedTrace(), fsm);
        view->placeCursorAt(0, 0);

        TimeUs t = 0;

        for (int k = 0; k < full.series.size(); k++) {
            QVERIFY(view->stepToChange(true));
            QVERIFY(view->cursor(0, &t));
            QCOMPARE(t, full.series.pcAt(k));
        }

        QVERIFY(!view->stepToChange(true));

        view->placeCursorAt(0, 240 * kSec);
        QVERIFY(view->stepToChange(false));
        QVERIFY(view->cursor(0, &t));
        QCOMPARE(t, full.series.pcAt(full.series.size() - 1));
    }

    /* Метки частей, экспорт кусками, агент на архиве, закрытие архива новым захватом. */
    void marksExportAgentAndClose()
    {
        QTemporaryDir out;

        {
            MainWindow window;
            WaveformView *view = openArchiveView(window);

            QVERIFY(view);

            /* Метка ложится в файл меток своей части и видна после повторного открытия. */
            Mark mark;

            mark.start = mark.end = 70 * kSec;
            mark.text = QStringLiteral("архив");
            QVERIFY(window.engine()->marks()->add(mark) > 0);
            QVERIFY(QFileInfo::exists(MarkStore::markFileFor(m_paths[1])));
        }

        MainWindow window;
        WaveformView *view = openArchiveView(window);

        QVERIFY(view);
        QCOMPARE(window.engine()->marks()->marks().size(), 1);
        QCOMPARE(window.engine()->marks()->marks().first().start, 70 * kSec);
        QVERIFY(view->showMark(window.engine()->marks()->marks().first().id));
        QVERIFY(view->viewStart() <= 70 * kSec && 70 * kSec <= view->viewStart() + view->viewSpan());

        /* Экспорт - тот же файл, что у захвата, разобранного целиком. */
        CsvExportOptions options;
        QString error;

        options.signalPaths = QStringList{kState, kAdc, kFsm, kText, kState5};
        options.timeMode = TimeMode::Pc;

        for (const CsvForm form : {CsvForm::Wide, CsvForm::Long}) {
            options.form = form;

            for (const bool bounded : {false, true}) {
                options.from = bounded ? 50 * kSec : -CsvExportOptions::kUnbounded;
                options.to = bounded ? 170 * kSec : CsvExportOptions::kUnbounded;

                const QString got = out.filePath(QStringLiteral("got.csv"));
                const QString expected = out.filePath(QStringLiteral("expected.csv"));

                QVERIFY2(window.exportCsvFile(got, options, &error), qPrintable(error));
                QVERIFY(exportCsvFile(m_full, options, expected).ok);
                QVERIFY(!readAll(expected).isEmpty());
                QCOMPARE(readAll(got), readAll(expected));
            }
        }

        /* Агент: архив по участкам - обзор и сводка без разбора. */
        auto *query = window.findChild<CaptureQuery *>();

        QVERIFY(query);
        QCOMPARE(query->archive(), window.engine()->archive());
        QVERIFY(query->isWindowed());
        QVERIFY(query->blocked().isEmpty());

        const QJsonObject overview = query->call(QStringLiteral("archive_overview"), QJsonObject(), &error);

        QVERIFY2(error.isEmpty(), qPrintable(error));
        QCOMPARE(overview.value(QStringLiteral("parts")).toArray().size(), 4);

        /* Новый захват закрывает архив: графики снова рисуют реестр, агент ждёт остановки. */
        window.engine()->startUdp(freePort());
        QCOMPARE(window.engine()->captureState(), Engine::CaptureState::Running);
        QVERIFY(!window.engine()->archive());
        QVERIFY(!window.archiveView()->isActive());
        QVERIFY(!query->archive());
        QVERIFY(view->archiveBadgeText().isEmpty());
        QCOMPARE(window.engine()->registry()->signalCount(), 0);
        window.engine()->stopUdp();
    }

    /* Отмена открытия: прежний захват остаётся. */
    void cancelKeepsPreviousCapture()
    {
        MainWindow window;
        QString error;

        QVERIFY2(window.openCaptureFile(m_paths[0], &error), qPrintable(error));
        QVERIFY(!window.engine()->archive());

        const int signalsBefore = window.engine()->registry()->signalCount();
        std::atomic<int> calls{0};

        setUpArchive(window);
        window.setArchiveOpenProgress([&calls](qint64, qint64) {
            calls++;
            return false;
        });
        QVERIFY(!window.openCaptureFiles(m_paths, &error));
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QVERIFY(calls > 0);
        QVERIFY(!window.engine()->archive());
        QCOMPARE(window.engine()->captureFiles(), QStringList{m_paths[0]});
        QCOMPARE(window.engine()->registry()->signalCount(), signalsBefore);

        window.setArchiveOpenProgress(IndexProgress());
        QVERIFY2(window.openCaptureFiles(m_paths, &error), qPrintable(error));
        QVERIFY(window.engine()->archive());

        /* Рабочее пространство на открытом архиве: лучи находят свои сигналы. */
        Workspace ws = window.workspace();

        ws.plots = {PlotConfig()};
        ws.plots[0].traces = {TraceConfig{kState, TraceStyle::Auto, 0, QString()}, TraceConfig{kTemp, TraceStyle::Auto, 1, QString()}};
        window.applyWorkspace(ws);
        QCOMPARE(window.currentPlot()->view()->traceCount(), 2);
        QVERIFY(window.currentPlot()->view()->traceResolved(0));
        QVERIFY(window.currentPlot()->view()->traceResolved(1));
        QVERIFY(window.currentPlot()->view()->viewStart() <= 0);
    }
};

QTEST_MAIN(TestArchiveView)
#include "tst_archiveview.moc"
