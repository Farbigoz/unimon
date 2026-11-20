#include "unimon/app/mainwindow.h"

#include "unimon/app/markspanel.h"
#include "unimon/agent/query.h"
#include "unimon/agent/mcpserver.h"

#include "unimon/engine/engine.h"
#include "unimon/engine/player.h"
#include "unimon/app/archiveview.h"
#include "unimon/app/exportdialog.h"
#include "unimon/app/icons.h"
#include "unimon/app/plottab.h"
#include "unimon/app/recordingdialog.h"
#include "unimon/app/signaltreemodel.h"
#include "unimon/app/sourcespanel.h"
#include "unimon/app/theme.h"
#include "unimon/app/waveformview.h"
#include "unimon/core/timeformat.h"
#include "unimon/io/archivefolder.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QDockWidget>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QEventLoop>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QProgressDialog>
#include <QPushButton>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTabBar>
#include <QTabWidget>
#include <QTextBrowser>
#include <QThread>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QTreeView>
#include <QUrl>
#include <QVBoxLayout>

#include <atomic>

namespace um {

namespace {

constexpr int kRefreshMs = 200;
constexpr int kMessageMs = 10000;

const QString kCaptureSuffix = QStringLiteral(".umrec");
const QString kWorkspaceSuffix = QStringLiteral(".unimon");

/* Больше этого захват без единого индекса целиком не открываем: по участкам медленно, но в память влезает. */
constexpr qint64 kBigArchiveBytes = 4 * kGiB;

/* Поток для одной функции: открытие архива с построением индексов идёт, пока окно отвечает. */
class FnThread : public QThread
{
public:
    explicit FnThread(std::function<void()> fn) : m_fn(std::move(fn)) {}

protected:
    void run() override { m_fn(); }

private:
    std::function<void()> m_fn;
};

/* Приставка частей архива, который пишет сам unimon. */
const QString kArchivePrefix = QStringLiteral("unimon");

const QString kSaveTip = QStringLiteral(
    "Сохранить захват (Ctrl+S)\nСохранить всё принятое за захват: все сигналы, а не только выведенные на графики.");

QString captureFilter()
{
    return QStringLiteral("Захват unimon (*.umrec);;Все файлы (*)");
}

QString workspaceFilter()
{
    return QStringLiteral("Рабочее пространство unimon (*.unimon);;Все файлы (*)");
}

QString defaultDir()
{
    return QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) + QStringLiteral("/unimon");
}

/* Диалог сохранения расширение сам не дописывает. */
QString withSuffix(const QString &path, const QString &suffix)
{
    return path.endsWith(suffix, Qt::CaseInsensitive) ? path : path + suffix;
}

/* Локальные файлы из перетаскиваемого, которые захваты или рабочие пространства. */
QStringList droppedFiles(const QMimeData *mime)
{
    QStringList paths;

    if (!mime->hasUrls()) {
        return paths;
    }

    const QList<QUrl> urls = mime->urls();

    for (const QUrl &url : urls) {
        const QString path = url.toLocalFile();

        if (path.endsWith(kCaptureSuffix, Qt::CaseInsensitive) || path.endsWith(kWorkspaceSuffix, Qt::CaseInsensitive)) {
            paths.append(path);
        }
    }

    return paths;
}

/* "3 файла", "5 файлов", "21 файл". */
QString filesCount(const int n)
{
    if (n % 10 == 1 && n % 100 != 11) {
        return QStringLiteral("%1 файл").arg(n);
    }

    if (n % 10 >= 2 && n % 10 <= 4 && (n % 100 < 12 || n % 100 > 14)) {
        return QStringLiteral("%1 файла").arg(n);
    }

    return QStringLiteral("%1 файлов").arg(n);
}

/* "из 3 файлов", "из 21 файла". */
QString fromFilesCount(const int n)
{
    return (n % 10 == 1 && n % 100 != 11) ? QStringLiteral("из %1 файла").arg(n) : QStringLiteral("из %1 файлов").arg(n);
}

/* "1 часть", "3 части", "12 частей". */
QString partsCount(const int n)
{
    if (n % 10 == 1 && n % 100 != 11) {
        return QStringLiteral("%1 часть").arg(n);
    }

    if (n % 10 >= 2 && n % 10 <= 4 && (n % 100 < 12 || n % 100 > 14)) {
        return QStringLiteral("%1 части").arg(n);
    }

    return QStringLiteral("%1 частей").arg(n);
}

/* Имя захвата для заголовка: "a.umrec", у нескольких файлов - "a.umrec + 3 файла". */
QString captureName(const QStringList &files)
{
    QString name = QFileInfo(files.value(0)).fileName();

    if (files.size() > 1) {
        name += QStringLiteral(" + ") + filesCount(files.size() - 1);
    }

    return name;
}

} // namespace

MainWindow::MainWindow(QWidget *parent) : QMainWindow(parent)
{
    setAcceptDrops(true);
    resize(1500, 900);

    m_engine = new Engine(this);
    m_archiveView = new ArchiveView(this);
    m_archiveThreshold = Player::kWholeLimitBytes;
    m_model = new SignalTreeModel(m_engine->registry(), this);
    m_filter = new SignalFilterModel(this);
    m_filter->setSourceModel(m_model);

    /* В центре - вкладки графиков. */
    m_tabs = new QTabWidget;
    m_tabs->setObjectName(QStringLiteral("plotTabs"));
    m_tabs->setTabsClosable(true);
    m_tabs->setMovable(true);
    m_tabs->setDocumentMode(true);

    /*
     * Новый график - одно действие на всех: кнопка в углу вкладок, верхняя
     * панель и меню "Вид" вызывают его же.
     */
    m_newPlot = new QAction(icon(Icon::AddPlot, palette()), QStringLiteral("Новый график"), this);
    m_newPlot->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_T));
    m_newPlot->setToolTip(QStringLiteral("Новый график (Ctrl+T)\nНовая вкладка графика. Двойной щелчок по вкладке - переименовать."));

    auto *newTab = new QToolButton;

    newTab->setDefaultAction(m_newPlot);
    newTab->setToolButtonStyle(Qt::ToolButtonIconOnly);
    newTab->setAutoRaise(true);
    m_tabs->setCornerWidget(newTab, Qt::TopRightCorner);
    setCentralWidget(m_tabs);

    connect(m_newPlot, &QAction::triggered, this, [this] { addPlotTab(); });
    connect(m_tabs->tabBar(), &QTabBar::tabBarDoubleClicked, this, &MainWindow::renameTab);
    connect(m_tabs, &QTabWidget::currentChanged, this, &MainWindow::updateChecks);
    connect(m_tabs, &QTabWidget::tabCloseRequested, this, [this](const int index) {
        QWidget *page = m_tabs->widget(index);

        m_tabs->removeTab(index);
        page->deleteLater();

        /* Без вкладок полоса вкладок схлопывается вместе с кнопкой нового графика: одна вкладка есть всегда. */
        if (m_tabs->count() == 0) {
            addPlotTab();
        }
    });

    /* Слева - источники и дерево сигналов. */
    auto *sourcesDock = new QDockWidget(QStringLiteral("Источники"), this);

    sourcesDock->setObjectName(QStringLiteral("sourcesDock"));
    auto *sources = new SourcesPanel(m_engine);

    m_sources = sources;

    /* Старт начинает новый захват и стирает прежний. */
    sources->setStartGuard([this] { return confirmErase(); });
    connect(sources, &SourcesPanel::message, this, [this](const QString &text) { statusBar()->showMessage(text, kMessageMs); });
    sourcesDock->setWidget(sources);
    addDockWidget(Qt::LeftDockWidgetArea, sourcesDock);

    auto *signalsPanel = new QWidget;
    auto *layout = new QVBoxLayout(signalsPanel);
    auto *query = new QLineEdit;

    layout->setContentsMargins(4, 4, 4, 4);
    query->setObjectName(QStringLiteral("signalQuery"));
    query->setPlaceholderText(QStringLiteral("Поиск по пути: слова через пробел, например «k_ok state»"));
    query->setClearButtonEnabled(true);

    m_tree = new QTreeView;
    m_tree->setObjectName(QStringLiteral("signalTree"));
    m_tree->setModel(m_filter);
    m_tree->setUniformRowHeights(true);
    m_tree->setAlternatingRowColors(true);
    m_tree->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_tree->setContextMenuPolicy(Qt::CustomContextMenu);
    m_tree->setDragEnabled(true);
    m_tree->setDragDropMode(QAbstractItemView::DragOnly);
    m_tree->setExpandsOnDoubleClick(false);
    m_tree->header()->setStretchLastSection(false);
    m_tree->header()->setSectionResizeMode(SignalTreeModel::ColValue, QHeaderView::Stretch);
    m_tree->setColumnWidth(SignalTreeModel::ColName, 190);
    m_tree->setColumnWidth(SignalTreeModel::ColType, 70);
    m_tree->setColumnWidth(SignalTreeModel::ColStored, 90);
    m_tree->setColumnWidth(SignalTreeModel::ColAge, 80);

    /*
     * Щелчок по заголовку имени меняет порядок по кругу: А→Я, Я→А, как в схеме.
     * Сортировка представления (setSortingEnabled) не годится: у неё нет порядка схемы.
     */
    m_tree->header()->setSectionsClickable(true);
    connect(m_tree->header(), &QHeaderView::sectionClicked, this, [this](const int section) {
        if (section != SignalTreeModel::ColName) {
            return;
        }

        switch (m_filter->nameSort()) {
        case NameSort::Schema:
            setSignalSort(NameSort::Ascending);
            break;
        case NameSort::Ascending:
            setSignalSort(NameSort::Descending);
            break;
        case NameSort::Descending:
            setSignalSort(NameSort::Schema);
            break;
        }
    });

    layout->addWidget(query);
    layout->addWidget(m_tree, 1);

    auto *signalsDock = new QDockWidget(QStringLiteral("Сигналы"), this);

    signalsDock->setObjectName(QStringLiteral("signalsDock"));
    signalsDock->setWidget(signalsPanel);
    addDockWidget(Qt::LeftDockWidgetArea, signalsDock);

    /* Метки - закладкой рядом с сигналами: обе панели высокие, а смотрят в них по очереди. */
    auto *marksDock = new QDockWidget(QStringLiteral("Метки"), this);

    m_marksPanel = new MarksPanel(m_engine->marks());
    marksDock->setObjectName(QStringLiteral("marksDock"));
    marksDock->setWidget(m_marksPanel);
    addDockWidget(Qt::LeftDockWidgetArea, marksDock);
    tabifyDockWidget(signalsDock, marksDock);
    signalsDock->raise();

    connect(m_marksPanel, &MarksPanel::goToRequested, this, [this](const int id) {
        if (PlotTab *tab = currentPlot()) {
            tab->view()->showMark(id);
        }
    });
    connect(m_marksPanel, &MarksPanel::measureRequested, this, [this](const int id) {
        if (PlotTab *tab = currentPlot()) {
            tab->view()->measureMark(id);
        }
    });

    /* Запросы агента к захвату; сам сервер включается из меню "Агент". */
    m_query = new CaptureQuery(m_engine->registry(), m_engine->marks(), this);
    m_mcp = new McpServer(m_query, this);

    connect(m_query, &CaptureQuery::showRequested, this, [this](const TimeUs from, const TimeUs to) {
        if (PlotTab *tab = currentPlot()) {
            tab->view()->showRange(from, to);
        }
    });
    connect(m_mcp, &McpServer::requestHandled, this, [this](const QString &tool) {
        if (!tool.isEmpty()) {
            m_agentRequests++;
            updateAgentState();
        }
    });

    resizeDocks({signalsDock}, {560}, Qt::Horizontal);
    resizeDocks({sourcesDock, signalsDock}, {330, 570}, Qt::Vertical);

    m_capture = new QLabel;
    m_capture->setObjectName(QStringLiteral("captureState"));
    m_totals = new QLabel;
    statusBar()->addWidget(m_capture);
    m_archive = new QLabel;
    m_archive->setObjectName(QStringLiteral("archiveState"));
    statusBar()->addWidget(m_archive);
    m_agent = new QLabel;
    m_agent->setObjectName(QStringLiteral("agentState"));
    statusBar()->addPermanentWidget(m_agent);
    statusBar()->addPermanentWidget(m_totals);

    createMenus(sources);

    QMenu *view = menuBar()->addMenu(QStringLiteral("Вид"));

    view->addAction(m_newPlot);
    view->addSeparator();
    view->addAction(sourcesDock->toggleViewAction());
    view->addAction(signalsDock->toggleViewAction());
    view->addAction(marksDock->toggleViewAction());
    view->addSeparator();

    /* Две взаимоисключающие галочки: тема всегда одна из двух. */
    QMenu *theme = view->addMenu(QStringLiteral("Тема"));
    auto *themeGroup = new QActionGroup(this);

    m_themeLight = theme->addAction(QStringLiteral("Светлая"));
    m_themeDark = theme->addAction(QStringLiteral("Тёмная"));
    m_themeLight->setObjectName(QStringLiteral("themeLight"));
    m_themeDark->setObjectName(QStringLiteral("themeDark"));

    for (QAction *action : {m_themeLight, m_themeDark}) {
        action->setCheckable(true);
        themeGroup->addAction(action);
    }

    connect(m_themeLight, &QAction::triggered, this, [this] { setDarkTheme(false); });
    connect(m_themeDark, &QAction::triggered, this, [this] { setDarkTheme(true); });

    QMenu *agent = menuBar()->addMenu(QStringLiteral("Агент"));

    m_mcpAction = agent->addAction(QStringLiteral("Сервер MCP для агента"));
    m_mcpAction->setObjectName(QStringLiteral("mcpAction"));
    m_mcpAction->setCheckable(true);
    m_mcpAction->setToolTip(QStringLiteral(
        "Через сервер агент читает открытый захват (все сигналы, не только выведенные на график)\n"
        "и ставит свои метки. Сервер слушает только этот компьютер (127.0.0.1)."));
    agent->setToolTipsVisible(true);
    connect(m_mcpAction, &QAction::triggered, this, &MainWindow::setMcpEnabled);

    QAction *mcpPort = agent->addAction(QStringLiteral("Порт сервера…"));

    connect(mcpPort, &QAction::triggered, this, [this] {
        bool ok = false;
        const int port = QInputDialog::getInt(this, QStringLiteral("Сервер MCP"), QStringLiteral("Порт на 127.0.0.1:"),
                                              m_session.mcpPort, 1, 65535, 1, &ok);

        if (ok && port != m_session.mcpPort) {
            const bool on = m_mcp->isListening();

            m_session.mcpPort = port;

            if (on) {
                setMcpEnabled(false);
                setMcpEnabled(true);
            }
        }
    });

    agent->addSeparator();

    QAction *copyCommand = agent->addAction(QStringLiteral("Скопировать команду подключения Claude Code"));
    QAction *copyUrl = agent->addAction(QStringLiteral("Скопировать адрес сервера"));

    copyCommand->setObjectName(QStringLiteral("mcpCopyCommand"));
    connect(copyCommand, &QAction::triggered, this, [this] {
        QGuiApplication::clipboard()->setText(
            QStringLiteral("claude mcp add --transport http unimon %1").arg(mcpUrl()));
        statusBar()->showMessage(QStringLiteral("Команда скопирована: выполните её в каталоге проекта, где работает агент"),
                                 kMessageMs);
    });
    connect(copyUrl, &QAction::triggered, this, [this] { QGuiApplication::clipboard()->setText(mcpUrl()); });

    QMenu *help = menuBar()->addMenu(QStringLiteral("Справка"));
    QAction *shortcuts = help->addAction(QStringLiteral("Управление и клавиши"));

    shortcuts->setObjectName(QStringLiteral("shortcutsAction"));
    shortcuts->setShortcut(QKeySequence(Qt::Key_F1));
    connect(shortcuts, &QAction::triggered, this, &MainWindow::showShortcuts);

    connect(query, &QLineEdit::textChanged, this, &MainWindow::applyQuery);

    connect(m_tree, &QTreeView::customContextMenuRequested, this, &MainWindow::showTreeMenu);

    /* Двойной щелчок: сигнал встаёт на график, устройство и группа раскрываются. */
    connect(m_tree, &QTreeView::doubleClicked, this, [this](const QModelIndex &index) {
        const QModelIndex first = index.sibling(index.row(), 0);

        if (first.data(SignalTreeModel::PathRole).toString().isEmpty()) {
            m_tree->setExpanded(first, !m_tree->isExpanded(first));
        } else {
            addToPlot(m_filter->signalPaths({first}));
        }
    });

    /* Галочка в дереве ставит луч на текущий график и убирает его оттуда. */
    connect(m_model, &SignalTreeModel::signalToggled, this, [this](const QString &path, const bool on) {
        if (on) {
            addToPlot({path});
        } else if (PlotTab *tab = currentPlot()) {
            tab->view()->removeSignal(path);
        }
    });

    /* Запоминается только то, что раскрыл и свернул пользователь, и не во время поиска. */
    connect(m_tree, &QTreeView::expanded, this, [this](const QModelIndex &index) {
        if (!m_restoring && !m_queryActive) {
            m_expanded.insert(index.data(SignalTreeModel::KeyRole).toString());
        }
    });
    connect(m_tree, &QTreeView::collapsed, this, [this](const QModelIndex &index) {
        if (!m_restoring && !m_queryActive) {
            m_expanded.remove(index.data(SignalTreeModel::KeyRole).toString());
        }
    });

    /*
     * Дерево строится заново с каждым захватом. Впервые увиденное устройство
     * раскрываем сразу - пользователю не нужно искать, что появилось; дальше
     * узлы раскрыты так, как их оставил пользователь.
     */
    connect(m_filter, &QAbstractItemModel::rowsInserted, this,
            [this](const QModelIndex &parent, const int first, const int last) {
        const bool nested = m_restoring;

        m_restoring = true;

        for (int row = first; row <= last; row++) {
            const QModelIndex index = m_filter->index(row, 0, parent);

            if (!parent.isValid()) {
                const QString key = index.data(SignalTreeModel::KeyRole).toString();

                if (!m_seenDevices.contains(key)) {
                    m_seenDevices.insert(key);
                    m_expanded.insert(key);
                }
            }

            restoreExpansion(index);
        }

        /* Узел без строк раскрыть нельзя: раскрываем, когда строки появились. */
        if (parent.isValid()) {
            restoreExpansion(parent);
        }

        m_restoring = nested;
    });

    /* Выход из Windows окно может и не закрыть обычным путём. */
    connect(qApp, &QGuiApplication::commitDataRequest, this, [this] { saveSession(); });

    connect(m_engine, &Engine::spaceLow, this, [this](const qint64 freeBytes) {
        statusBar()->showMessage(QStringLiteral("Мало места на диске записи: свободно %1, запись остановится при %2")
                                     .arg(formatSize(freeBytes), formatSize(m_engine->recordOptions().minFreeBytes)),
                                 kMessageMs);
    });

    connect(m_engine, &Engine::captureChanged, this, [this] {
        QVector<CaptureQuery::File> files;

        for (const CapturePart &part : m_engine->captureParts()) {
            files.append({part.path, part.offsetUs, part.endUs(), part.damaged});
        }

        m_query->setFiles(files);

        /* Архив по участкам: графики рисуют его сводку и участки, агент получает обзор и load_window. */
        m_archiveView->setReader(m_engine->archive());

        if (m_query->archive() != m_engine->archive()) {
            m_query->setArchive(m_engine->archive(), m_engine->archive() != nullptr);
        }

        updateTitle();
        updateCaptureActions();
        updateAgentState();
        refresh();
    });

    auto *timer = new QTimer(this);

    connect(timer, &QTimer::timeout, this, &MainWindow::refresh);
    timer->start(kRefreshMs);

    /* Последний сеанс; при первом запуске файла нет и окно остаётся как собрано выше. */
    Session::load(Session::defaultPath(), m_session);

    /* Тема - до вкладок: они берут её при создании. Выбор источников только отмечается, приём не начинается. */
    setDarkTheme(m_session.darkTheme);
    setSignalSort(m_session.signalSort);
    m_sources->setChoice(m_session.sources);
    setRecordingChoice(m_session.recording);

    /* Сервер для агента - не приём с устройств: если он был включён, включается и после запуска. */
    if (m_session.mcpEnabled) {
        setMcpEnabled(true);
    }

    updateAgentState();
    applyWorkspace(m_session.workspace);
    rebuildRecentMenu();
    updateTitle();
    updateCaptureActions();
    refresh();
}

void MainWindow::createMenus(SourcesPanel *sources)
{
    QMenu *file = menuBar()->addMenu(QStringLiteral("Файл"));
    QMenu *capture = menuBar()->addMenu(QStringLiteral("Захват"));
    auto *bar = addToolBar(QStringLiteral("Захват"));

    /* Только значки: названия и клавиши - в подсказках. */
    bar->setObjectName(QStringLiteral("captureToolBar"));
    bar->setToolButtonStyle(Qt::ToolButtonIconOnly);
    bar->setIconSize(QSize(22, 22));

    const auto add = [this, file](const QString &text, const QKeySequence &shortcut, const auto slot) {
        QAction *action = file->addAction(text);

        action->setShortcut(shortcut);
        connect(action, &QAction::triggered, this, slot);

        return action;
    };

    QAction *open = add(QStringLiteral("Открыть захват…"), QKeySequence(Qt::CTRL | Qt::Key_O), &MainWindow::askOpenCapture);
    QAction *save = add(QStringLiteral("Сохранить захват…"), QKeySequence(Qt::CTRL | Qt::Key_S), &MainWindow::askSaveCapture);
    QAction *clear = add(QStringLiteral("Очистить захват"), QKeySequence(Qt::CTRL | Qt::Key_L), &MainWindow::askClearCapture);

    open->setIcon(icon(Icon::Open, palette()));
    save->setIcon(icon(Icon::Save, palette()));
    clear->setIcon(icon(Icon::Clear, palette()));
    open->setToolTip(QStringLiteral("Открыть захват (Ctrl+O)\nПоказать захват, сохранённый в файл. Приём при этом останавливается."));
    save->setToolTip(kSaveTip);
    clear->setToolTip(QStringLiteral(
        "Очистить захват (Ctrl+L)\nСтереть принятое. Идущий захват начнётся заново с нуля; графики и лучи останутся."));

    m_openCapture = open;
    m_saveCapture = save;
    m_clearCapture = clear;

    m_exportCsv = add(QStringLiteral("Экспорт в CSV…"), QKeySequence(Qt::CTRL | Qt::Key_E), &MainWindow::askExportCsv);
    m_exportCsv->setObjectName(QStringLiteral("exportCsvAction"));

    capture->addAction(sources->startAction());
    capture->addAction(sources->stopAction());
    capture->addSeparator();

    m_recording = capture->addAction(QStringLiteral("Запись захвата…"));
    m_recording->setObjectName(QStringLiteral("recordingAction"));
    m_recording->setToolTip(QStringLiteral(
        "Куда писать захват: во временный файл (сохранять вручную) или сразу в папку архива частями.\n"
        "Меняется, пока захват не идёт."));
    connect(m_recording, &QAction::triggered, this, &MainWindow::askRecording);

    m_openArchiveFolder = capture->addAction(QStringLiteral("Открыть папку архива…"));
    m_openArchiveFolder->setObjectName(QStringLiteral("openArchiveFolderAction"));
    m_openArchiveFolder->setToolTip(QStringLiteral("Открыть все части архива из папки одним захватом."));
    connect(m_openArchiveFolder, &QAction::triggered, this, &MainWindow::askOpenArchiveFolder);
    capture->setToolTipsVisible(true);

    file->addSeparator();
    add(QStringLiteral("Новое рабочее пространство"), QKeySequence(), &MainWindow::newWorkspace);
    add(QStringLiteral("Открыть рабочее пространство…"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_O),
        &MainWindow::askOpenWorkspace);
    add(QStringLiteral("Сохранить рабочее пространство"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_S),
        &MainWindow::saveWorkspaceOrAsk);
    add(QStringLiteral("Сохранить рабочее пространство как…"), QKeySequence(), &MainWindow::askSaveWorkspaceAs);
    m_recentMenu = file->addMenu(QStringLiteral("Недавние рабочие пространства"));

    file->addSeparator();

    QAction *quit = file->addAction(QStringLiteral("Выход"));

    quit->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Q));
    connect(quit, &QAction::triggered, this, &QWidget::close);

    bar->addAction(sources->startAction());
    bar->addAction(sources->stopAction());
    bar->addSeparator();
    bar->addAction(open);
    bar->addAction(save);
    bar->addAction(clear);
    bar->addSeparator();
    bar->addAction(m_newPlot);
}

QString MainWindow::mcpUrl() const
{
    return QStringLiteral("http://127.0.0.1:%1/mcp").arg(m_mcp->isListening() ? m_mcp->port() : m_session.mcpPort);
}

void MainWindow::setMcpEnabled(const bool on)
{
    if (on && !m_mcp->isListening()) {
        QString error;

        if (!m_mcp->listen(static_cast<quint16>(m_session.mcpPort), &error)) {
            QMessageBox::warning(this, QStringLiteral("Сервер MCP"),
                                 QStringLiteral("Не удалось открыть порт %1: %2").arg(m_session.mcpPort).arg(error));
        }
    } else if (!on) {
        m_mcp->close();
    }

    m_session.mcpEnabled = m_mcp->isListening();
    m_mcpAction->setChecked(m_mcp->isListening());
    updateAgentState();
}

void MainWindow::updateAgentState()
{
    /* Агент работает только с остановленным или открытым из файла захватом. */
    switch (m_engine->captureState()) {
    case Engine::CaptureState::Running:
        m_query->setBlocked(QStringLiteral(
            "The capture is still running. Ask the user to stop it (Stop button in unimon), then retry."));
        break;
    case Engine::CaptureState::Empty:
        m_query->setBlocked(QStringLiteral(
            "No capture is open in unimon. Ask the user to open a capture file or to record and stop a capture."));
        break;
    case Engine::CaptureState::Stopped:
    case Engine::CaptureState::File:
        m_query->setBlocked(QString());
        break;
    }

    if (!m_mcp->isListening()) {
        m_agent->clear();
        return;
    }

    m_agent->setText(QStringLiteral("MCP: порт %1 · запросов агента: %2").arg(m_mcp->port()).arg(m_agentRequests));
    m_agent->setToolTip(QStringLiteral("Сервер для агента включён: %1").arg(mcpUrl()));
}

QString MainWindow::shortcutsHtml() const
{
    QString html = QStringLiteral("<h3>Клавиши окна</h3><table cellspacing='0' cellpadding='3'>");

    /* Клавиши берутся из самих действий: список не разойдётся с меню. */
    for (const QAction *action : findChildren<QAction *>()) {
        if (action->shortcut().isEmpty()) {
            continue;
        }

        QString text = action->text();

        text.remove(QLatin1Char('&'));
        text.remove(QStringLiteral("…"));
        html += QStringLiteral("<tr><td><b>%1</b>&nbsp;&nbsp;</td><td>%2</td></tr>")
                    .arg(action->shortcut().toString(QKeySequence::NativeText).toHtmlEscaped(), text.toHtmlEscaped());
    }

    html += QStringLiteral("</table><h3>График</h3>");

    /* Справка графика: строка без отступа - заголовок раздела, с отступом - пункт. */
    bool list = false;

    for (const QString &line : WaveformView::helpText().split(QLatin1Char('\n'))) {
        const bool item = line.startsWith(QLatin1Char(' '));

        if (item != list) {
            html += item ? QStringLiteral("<ul>") : QStringLiteral("</ul>");
            list = item;
        }

        html += item ? QStringLiteral("<li>%1</li>").arg(line.trimmed().toHtmlEscaped())
                     : QStringLiteral("<p><b>%1</b></p>").arg(line.toHtmlEscaped());
    }

    if (list) {
        html += QStringLiteral("</ul>");
    }

    return html;
}

void MainWindow::showShortcuts()
{
    auto *dialog = findChild<QDialog *>(QStringLiteral("shortcutsDialog"));

    /* Окно не модальное: его можно держать рядом и работать с графиком. */
    if (!dialog) {
        dialog = new QDialog(this);
        dialog->setObjectName(QStringLiteral("shortcutsDialog"));
        dialog->setWindowTitle(QStringLiteral("Управление и клавиши"));
        dialog->setWindowFlags(dialog->windowFlags() & ~Qt::WindowContextHelpButtonHint);

        auto *text = new QTextBrowser(dialog);
        auto *layout = new QVBoxLayout(dialog);

        text->setObjectName(QStringLiteral("shortcutsText"));
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(text);
        dialog->resize(640, 620);
    }

    dialog->findChild<QTextBrowser *>()->setHtml(shortcutsHtml());
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
}

void MainWindow::setDarkTheme(const bool dark)
{
    m_session.darkTheme = dark;
    (dark ? m_themeDark : m_themeLight)->setChecked(true);

    applyTheme(dark);
    updateIcons();

    for (int i = 0; i < m_tabs->count(); i++) {
        plot(i)->view()->setDarkTheme(dark);
    }
}

void MainWindow::updateIcons()
{
    /* Значки рисуются цветом из палитры и сами за ней не следуют. */
    const QPalette p = QApplication::palette();

    m_newPlot->setIcon(icon(Icon::AddPlot, p));
    m_openCapture->setIcon(icon(Icon::Open, p));
    m_saveCapture->setIcon(icon(Icon::Save, p));
    m_clearCapture->setIcon(icon(Icon::Clear, p));
    m_sources->updateIcons();
}

void MainWindow::updateCaptureActions()
{
    /* Сохранять и стирать нечего, пока захвата нет. */
    const Engine::CaptureState state = m_engine->captureState();
    const bool any = state != Engine::CaptureState::Empty;

    /* Захват в папку уже на диске: сохранять нечего, части открываются одним захватом. */
    const bool inFolder = m_engine->isFolderCapture() && state != Engine::CaptureState::File;
    const bool byParts = state == Engine::CaptureState::File && m_engine->archive();

    m_saveCapture->setEnabled(any && !inFolder && !byParts);

    if (inFolder) {
        m_saveCapture->setToolTip(QStringLiteral("Сохранить захват (Ctrl+S)\nЗахват уже записан в папку архива %1 частями, "
                                                 "сохранять его не нужно.\nОткрыть части одним захватом - "
                                                 "«Захват → Открыть папку архива…».")
                                      .arg(QDir::toNativeSeparators(m_engine->captureFolder())));
    } else if (byParts) {
        m_saveCapture->setToolTip(QStringLiteral("Сохранить захват (Ctrl+S)\nАрхив открыт по участкам: он уже на диске "
                                                 "частями, одним файлом его не сохранить."));
    } else {
        m_saveCapture->setToolTip(kSaveTip);
    }
    m_clearCapture->setEnabled(any);
    m_exportCsv->setEnabled(any);

    /* Куда писать, меняется только между захватами. */
    m_recording->setEnabled(state != Engine::CaptureState::Running);
}

void MainWindow::updateArchiveState()
{
    const ArchiveStatus s = m_engine->archiveStatus();
    QString text;

    if (s.recording && !s.folder.isEmpty()) {
        text = QStringLiteral("Архив: %1 · часть %2 · %3 · %4")
                   .arg(QDir::toNativeSeparators(s.folder),
                        QDateTime::fromMSecsSinceEpoch(s.fileStartMs).toString(QStringLiteral("HH:mm")), partsCount(s.parts),
                        formatSize(s.totalBytes));

        if (s.freeBytes >= 0) {
            text += QStringLiteral(" · свободно %1").arg(formatSize(s.freeBytes));
        }

        if (s.spaceLow) {
            text += QStringLiteral(" · мало места: при %1 %2").arg(
                formatSize(s.minFreeBytes), m_engine->recordOptions().limit == ArchiveLimit::Ring
                                                ? QStringLiteral("удаляются старые части")
                                                : QStringLiteral("запись остановится"));
        }
    } else if (s.recording && s.spaceLow) {
        text = QStringLiteral("Мало места для временного файла захвата: свободно %1, запись остановится при %2")
                   .arg(formatSize(s.freeBytes), formatSize(s.minFreeBytes));
    }

    m_archive->setText(text);
    m_archive->setVisible(!text.isEmpty());
}

QString MainWindow::freePlotName() const
{
    /* Наименьший свободный номер: закрыл единственную вкладку - новая снова "График 1". */
    QSet<QString> used;

    for (int i = 0; i < m_tabs->count(); i++) {
        used.insert(m_tabs->tabText(i));
    }

    for (int n = 1;; n++) {
        const QString name = QStringLiteral("График %1").arg(n);

        if (!used.contains(name)) {
            return name;
        }
    }
}

PlotTab *MainWindow::createTab(const QString &name)
{
    auto *tab = new PlotTab(m_engine->registry());

    tab->view()->setDarkTheme(m_session.darkTheme);
    tab->view()->setArchive(m_archiveView);

    /* Метки относятся к захвату: у всех графиков они общие. Метка, выбранная на графике, выделяется в списке. */
    tab->view()->setMarks(m_engine->marks());
    connect(tab->view(), &WaveformView::markActivated, m_marksPanel, &MarksPanel::selectMark);
    connect(tab->view(), &WaveformView::exportRequested, this, &MainWindow::askExportCsv);

    connect(tab->view(), &WaveformView::tracesChanged, this, [this, tab] {
        if (tab == currentPlot()) {
            updateChecks();
        }
    });

    m_tabs->setCurrentIndex(m_tabs->addTab(tab, name.isEmpty() ? freePlotName() : name));

    return tab;
}

PlotTab *MainWindow::addPlotTab()
{
    return createTab(QString());
}

PlotTab *MainWindow::currentPlot() const
{
    return qobject_cast<PlotTab *>(m_tabs->currentWidget());
}

int MainWindow::plotCount() const
{
    return m_tabs->count();
}

PlotTab *MainWindow::plot(const int index) const
{
    return qobject_cast<PlotTab *>(m_tabs->widget(index));
}

void MainWindow::addToPlot(const QStringList &paths)
{
    if (paths.isEmpty()) {
        return;
    }

    PlotTab *tab = currentPlot();

    if (!tab) {
        tab = addPlotTab();
    }

    tab->view()->addSignals(paths);
}

void MainWindow::updateChecks()
{
    QSet<QString> checked;

    if (const PlotTab *tab = currentPlot()) {
        const QStringList paths = tab->view()->tracePaths();

        for (const QString &path : paths) {
            checked.insert(path);
        }
    }

    m_model->setCheckedPaths(checked);
}

void MainWindow::applyQuery(const QString &text)
{
    /* Флаг - до смены отбора: строки возвращаются в дерево уже внутри setQuery. */
    m_queryActive = !text.trimmed().isEmpty();
    m_restoring = true;
    m_filter->setQuery(text);

    if (m_queryActive) {
        m_tree->expandAll();
    } else {
        /* Поиск раскрывал всё подряд: возвращаем дерево к тому, как его оставил пользователь. */
        m_tree->collapseAll();

        for (int row = 0; row < m_filter->rowCount(); row++) {
            restoreExpansion(m_filter->index(row, 0));
        }
    }

    m_restoring = false;
}

void MainWindow::restoreExpansion(const QModelIndex &index)
{
    if (!index.isValid() || m_filter->rowCount(index) == 0) {
        return;
    }

    /* При поиске дерево раскрыто целиком, чтобы найденное было видно. */
    if (m_queryActive || m_expanded.contains(index.data(SignalTreeModel::KeyRole).toString())) {
        m_tree->expand(index);
    }

    for (int row = 0; row < m_filter->rowCount(index); row++) {
        restoreExpansion(m_filter->index(row, 0, index));
    }
}

Workspace MainWindow::workspace() const
{
    Workspace ws;

    for (int i = 0; i < m_tabs->count(); i++) {
        PlotConfig config = plot(i)->config();

        config.name = m_tabs->tabText(i);
        ws.plots.append(config);
    }

    ws.current = qMax(0, m_tabs->currentIndex());
    ws.windowGeometry = saveGeometry();
    ws.windowState = saveState();

    return ws;
}

void MainWindow::applyWorkspace(const Workspace &workspace)
{
    while (m_tabs->count() > 0) {
        QWidget *page = m_tabs->widget(0);

        m_tabs->removeTab(0);
        page->deleteLater();
    }

    for (const PlotConfig &config : workspace.plots) {
        createTab(config.name)->applyConfig(config);
    }

    if (m_tabs->count() == 0) {
        addPlotTab();
    }

    m_tabs->setCurrentIndex(qBound(0, workspace.current, m_tabs->count() - 1));

    if (!workspace.windowGeometry.isEmpty()) {
        restoreGeometry(workspace.windowGeometry);
    }

    if (!workspace.windowState.isEmpty()) {
        restoreState(workspace.windowState);
    }

    /* У открытого или остановленного захвата слежение показало бы только его конец. */
    if (!m_engine->registry()->clockRunning()) {
        for (int i = 0; i < m_tabs->count(); i++) {
            plot(i)->view()->fitAll();
        }
    }

    updateChecks();
}

bool MainWindow::openWorkspaceFile(const QString &path, QString *error)
{
    Workspace ws;

    if (!Workspace::load(path, ws, error)) {
        return false;
    }

    applyWorkspace(ws);

    m_session.workspacePath = path;
    m_session.workspaceDir = QFileInfo(path).absolutePath();
    m_session.touchRecent(path);
    rebuildRecentMenu();
    updateTitle();

    return true;
}

bool MainWindow::saveWorkspaceFile(const QString &path, QString *error)
{
    if (!workspace().save(path, error)) {
        return false;
    }

    m_session.workspacePath = path;
    m_session.workspaceDir = QFileInfo(path).absolutePath();
    m_session.touchRecent(path);
    rebuildRecentMenu();
    updateTitle();
    statusBar()->showMessage(QStringLiteral("Рабочее пространство сохранено: %1").arg(QDir::toNativeSeparators(path)),
                             kMessageMs);

    return true;
}

bool MainWindow::openArchiveFolder(const QString &folder, const QString &prefix, QString *error)
{
    QString chosen = prefix;

    if (chosen.isEmpty()) {
        const QStringList prefixes = archivePrefixes(folder);

        if (prefixes.contains(kArchivePrefix) || prefixes.size() == 1) {
            chosen = prefixes.contains(kArchivePrefix) ? kArchivePrefix : prefixes.first();
        } else {
            if (error) {
                *error = prefixes.isEmpty() ? QStringLiteral("в папке нет частей архива (файлов вида приставка_ГГГГ-ММ-ДД_чч-мм-сс.umrec)")
                                            : QStringLiteral("в папке части нескольких архивов: %1").arg(prefixes.join(QStringLiteral(", ")));
            }

            return false;
        }
    }

    const QStringList parts = archiveParts(folder, chosen);

    if (parts.isEmpty()) {
        if (error) {
            *error = QStringLiteral("в папке нет частей архива «%1»").arg(chosen);
        }

        return false;
    }

    return openCaptureFiles(parts, error);
}

bool MainWindow::setRecordingChoice(const RecordingChoice &choice, QString *error)
{
    const Engine::RecordMode mode = choice.folder ? Engine::RecordMode::Folder : Engine::RecordMode::TempFile;

    if (!m_engine->setRecordMode(mode, RecordingDialog::options(choice), error)) {
        return false;
    }

    m_session.recording = choice;
    updateCaptureActions();

    return true;
}

bool MainWindow::openCaptureFile(const QString &path, QString *error)
{
    return openCaptureFiles(QStringList{path}, error);
}

bool MainWindow::wantsByParts(const QStringList &paths, qint64 *bytes) const
{
    QVector<CapturePart> parts;

    /* Файлы, которые не складываются, - ошибка обычного открытия, с его текстом. */
    if (!planCaptureFiles(paths, &parts)) {
        return false;
    }

    qint64 total = 0;

    for (const CapturePart &part : qAsConst(parts)) {
        total += QFileInfo(part.path).size();
    }

    if (bytes) {
        *bytes = total;
    }

    return total > m_archiveThreshold;
}

bool MainWindow::openCaptureFiles(const QStringList &paths, QString *error)
{
    return wantsByParts(paths, nullptr) ? openArchiveFiles(paths, error) : openWhole(paths, error);
}

bool MainWindow::openArchiveFiles(const QStringList &paths, QString *error)
{
    /* Пока индексы строятся, окно отвечает: второе открытие поверх первого не начинаем. */
    if (m_openingArchive) {
        if (error) {
            *error = QStringLiteral("архив уже открывается");
        }

        return false;
    }

    m_openingArchive = true;

    const bool ok = openArchiveNow(paths, error);

    m_openingArchive = false;

    return ok;
}

bool MainWindow::openArchiveNow(const QStringList &paths, QString *error)
{
    auto reader = std::make_shared<ArchiveReader>();
    std::atomic<bool> cancel{false};
    std::atomic<qint64> done{0};
    std::atomic<qint64> total{0};
    bool ok = false;
    QString text;
    const IndexProgress hook = m_archiveProgress;
    const ArchiveOptions options = m_archiveOptions;

    /* Индексы строятся в потоке (0,1 с на час записи): окно отвечает, полоса хода крутится, отмена работает. */
    FnThread thread([&] {
        ok = reader->open(paths, options,
                          [&](const qint64 d, const qint64 t) {
                              done = d;
                              total = t;

                              if (hook && !hook(d, t)) {
                                  cancel = true;
                              }

                              return !cancel;
                          },
                          &text);
    });

    QProgressDialog progress(QStringLiteral("Открытие архива: индексы частей…"), QStringLiteral("Отмена"), 0, 1000, this);
    QEventLoop loop;
    QTimer poll;

    progress.setWindowTitle(QStringLiteral("Открыть архив"));
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(400);
    progress.setAutoReset(false);
    progress.setAutoClose(false);
    progress.setValue(0);

    poll.setInterval(50);
    connect(&poll, &QTimer::timeout, &loop, [&] {
        const qint64 all = total;

        progress.setValue(all > 0 ? static_cast<int>(qBound<qint64>(0, done * 1000 / all, 1000)) : 0);

        if (progress.wasCanceled()) {
            cancel = true;
        }
    });

    /* Сигнал из потока приходит очередью: и если поток кончится раньше exec, выход из цикла не потеряется. */
    connect(&thread, &QThread::finished, &loop, &QEventLoop::quit, Qt::QueuedConnection);
    thread.start();
    poll.start();
    loop.exec();
    thread.wait();
    poll.stop();
    progress.reset();

    if (!ok) {
        if (error) {
            *error = cancel ? QString() : text;
        }

        if (cancel) {
            statusBar()->showMessage(QStringLiteral("Открытие архива отменено"), kMessageMs);
        }

        return false;
    }

    /* Ни одного индекса: по участкам каждый участок разбирался бы с начала архива. Небольшой - целиком, как раньше. */
    const bool indexed = std::any_of(reader->parts().begin(), reader->parts().end(),
                                     [](const ArchivePart &part) { return part.indexed; });
    qint64 bytes = 0;

    for (const ArchivePart &part : reader->parts()) {
        bytes += QFileInfo(part.capture.path).size();
    }

    if (!indexed && bytes <= kBigArchiveBytes) {
        return openWhole(paths, error);
    }

    if (!m_engine->openArchive(reader, error)) {
        return false;
    }

    m_session.captureDir = QFileInfo(m_engine->captureFile()).absolutePath();

    /* Весь период сразу: по сводке, подробности - по приближению. */
    for (int i = 0; i < m_tabs->count(); i++) {
        plot(i)->view()->fitAll();
    }

    return true;
}

bool MainWindow::openWhole(const QStringList &paths, QString *error)
{
    QApplication::setOverrideCursor(Qt::WaitCursor);

    const bool ok = m_engine->openCaptures(paths, error);

    QApplication::restoreOverrideCursor();

    if (!ok) {
        return false;
    }

    m_session.captureDir = QFileInfo(m_engine->captureFile()).absolutePath();

    /* Запись показывается целиком, как захват логического анализатора. */
    for (int i = 0; i < m_tabs->count(); i++) {
        plot(i)->view()->fitAll();
    }

    return true;
}

bool MainWindow::saveCaptureFile(const QString &path, QString *error)
{
    QApplication::setOverrideCursor(Qt::WaitCursor);

    const bool ok = m_engine->saveCapture(path, error);

    QApplication::restoreOverrideCursor();

    if (!ok) {
        return false;
    }

    m_session.captureDir = QFileInfo(path).absolutePath();
    statusBar()->showMessage(QStringLiteral("Захват сохранён: %1").arg(QDir::toNativeSeparators(path)), kMessageMs);

    return true;
}

void MainWindow::openFiles(const QStringList &paths)
{
    /* Рабочее пространство из списка открывается само по себе, файлы захвата - одним захватом. */
    QStringList captures;

    for (const QString &path : paths) {
        if (path.endsWith(kWorkspaceSuffix, Qt::CaseInsensitive)) {
            openFile(path);
        } else {
            captures.append(path);
        }
    }

    if (captures.size() == 1) {
        openFile(captures.first());
    }

    if (captures.size() <= 1 || !confirmErase()) {
        return;
    }

    QString error;

    /* Отменённое открытие архива (пустой текст) - не ошибка. */
    if (!openCaptureFiles(captures, &error) && !error.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("unimon"),
                             QStringLiteral("Не удалось открыть захват %1:\n%2").arg(fromFilesCount(captures.size()), error));
    }
}

void MainWindow::openFile(const QString &path)
{
    const bool isWorkspace = path.endsWith(kWorkspaceSuffix, Qt::CaseInsensitive);
    QString error;

    /* Открытый файл захвата заменит то, что принято сейчас. */
    if (!isWorkspace && !confirmErase()) {
        return;
    }

    if (isWorkspace ? openWorkspaceFile(path, &error) : openCaptureFile(path, &error)) {
        return;
    }

    /* Открытие архива отменили: прежний захват на месте, сообщать не о чем. */
    if (!isWorkspace && error.isEmpty()) {
        return;
    }

    /* Недавний файл, которого больше нет, из списка уходит. */
    if (isWorkspace && !QFileInfo::exists(path) && m_session.recentWorkspaces.removeAll(path) > 0) {
        rebuildRecentMenu();
    }

    QMessageBox::warning(this, QStringLiteral("unimon"),
                         QStringLiteral("Не удалось открыть %1:\n%2").arg(QDir::toNativeSeparators(path), error));
}

bool MainWindow::confirmErase()
{
    if (!m_engine->hasUnsavedCapture()) {
        return true;
    }

    if (m_eraseConfirm) {
        return m_eraseConfirm();
    }

    /* Захват, который не писался на диск, сохранить нельзя: и предлагать нечего. */
    const bool canSave = m_engine->recordError().isEmpty();
    QMessageBox box(QMessageBox::Question, QStringLiteral("Несохранённый захват"), QString(),
                    QMessageBox::Discard | QMessageBox::Cancel, this);

    if (canSave) {
        box.setText(QStringLiteral("Принятые данные не сохранены и будут стёрты.\nСохранить захват в файл?"));
        box.addButton(QMessageBox::Save)->setText(QStringLiteral("Сохранить…"));
        box.button(QMessageBox::Discard)->setText(QStringLiteral("Не сохранять"));
        box.setDefaultButton(QMessageBox::Save);
    } else {
        box.setText(QStringLiteral("Принятые данные будут стёрты. Сохранить их нельзя: захват записан на диск не целиком (%1).")
                        .arg(m_engine->recordError()));
        box.button(QMessageBox::Discard)->setText(QStringLiteral("Стереть"));
        box.setDefaultButton(QMessageBox::Cancel);
    }

    box.button(QMessageBox::Cancel)->setText(QStringLiteral("Отмена"));

    switch (box.exec()) {
    case QMessageBox::Save:
        return askSaveCapture();
    case QMessageBox::Discard:
        return true;
    default:
        break;
    }

    return false;
}

void MainWindow::setSignalSort(const NameSort sort)
{
    QHeaderView *header = m_tree->header();

    m_filter->setNameSort(sort);
    m_session.signalSort = sort;
    header->setSortIndicatorShown(sort != NameSort::Schema);

    if (sort != NameSort::Schema) {
        header->setSortIndicator(SignalTreeModel::ColName,
                                 sort == NameSort::Ascending ? Qt::AscendingOrder : Qt::DescendingOrder);
    }
}

void MainWindow::saveSession()
{
    m_session.workspace = workspace();
    m_session.sources = m_sources->choice();
    m_session.save(Session::defaultPath());
}

void MainWindow::askOpenArchiveFolder()
{
    const QString start = !m_session.recording.path.isEmpty() ? m_session.recording.path
                          : !m_session.captureDir.isEmpty()  ? m_session.captureDir
                                                             : defaultDir();
    const QString folder = QFileDialog::getExistingDirectory(this, QStringLiteral("Открыть папку архива"), start);

    if (folder.isEmpty()) {
        return;
    }

    const QStringList prefixes = archivePrefixes(folder);
    QString prefix;

    if (prefixes.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("unimon"),
                             QStringLiteral("В папке %1 нет частей архива (файлов вида приставка_ГГГГ-ММ-ДД_чч-мм-сс.umrec).")
                                 .arg(QDir::toNativeSeparators(folder)));
        return;
    }

    if (prefixes.size() == 1) {
        prefix = prefixes.first();
    } else {
        bool ok = false;

        prefix = QInputDialog::getItem(this, QStringLiteral("Открыть папку архива"),
                                       QStringLiteral("В папке части нескольких архивов. Какой открыть?"), prefixes,
                                       qMax(0, prefixes.indexOf(kArchivePrefix)), false, &ok);

        if (!ok) {
            return;
        }
    }

    /* Большой архив открывается по участкам (openCaptureFiles): спрашивать об объёме не нужно. */
    if (!confirmErase()) {
        return;
    }

    QString error;

    if (!openArchiveFolder(folder, prefix, &error) && !error.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("unimon"),
                             QStringLiteral("Не удалось открыть архив из папки %1:\n%2").arg(QDir::toNativeSeparators(folder), error));
    }
}

void MainWindow::askRecording()
{
    if (m_engine->captureState() == Engine::CaptureState::Running) {
        statusBar()->showMessage(QStringLiteral("Куда писать захват, меняется только между захватами: остановите приём"),
                                 kMessageMs);
        return;
    }

    RecordingDialog dialog(m_session.recording, this);

    if (dialog.exec() != QDialog::Accepted) {
        return;
    }

    QString error;

    if (!setRecordingChoice(dialog.choice(), &error)) {
        QMessageBox::warning(this, QStringLiteral("unimon"), QStringLiteral("Настройка записи не изменена:\n%1").arg(error));
    }
}

void MainWindow::askOpenCapture()
{
    const QString dir = m_session.captureDir.isEmpty() ? defaultDir() : m_session.captureDir;

    /* Несколько файлов - архив, нарезанный по времени: они открываются одним захватом. */
    const QStringList paths = QFileDialog::getOpenFileNames(this, QStringLiteral("Открыть захват"), dir, captureFilter());

    if (!paths.isEmpty()) {
        openFiles(paths);
    }
}

bool MainWindow::askSaveCapture()
{
    if (m_engine->captureState() == Engine::CaptureState::Empty) {
        statusBar()->showMessage(QStringLiteral("Сохранять нечего: захват пуст"), kMessageMs);

        return false;
    }

    if (m_engine->isFolderCapture() && m_engine->captureState() != Engine::CaptureState::File) {
        statusBar()->showMessage(QStringLiteral("Захват уже записан в папку архива %1; открыть его целиком - «Захват → Открыть папку архива…»")
                                     .arg(QDir::toNativeSeparators(m_engine->captureFolder())),
                                 kMessageMs);

        return false;
    }

    if (m_engine->archive()) {
        statusBar()->showMessage(QStringLiteral("Архив открыт по участкам: он уже на диске частями, одним файлом его не сохранить"),
                                 kMessageMs);

        return false;
    }

    const QString dir = m_session.captureDir.isEmpty() ? defaultDir() : m_session.captureDir;
    const QDateTime started = QDateTime::fromMSecsSinceEpoch(m_engine->captureStartWallMs());

    QDir().mkpath(dir);

    QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("Сохранить захват"),
        QStringLiteral("%1/%2.umrec").arg(dir, started.toString(QStringLiteral("yyyyMMdd_HHmmss"))), captureFilter());

    if (path.isEmpty()) {
        return false;
    }

    path = withSuffix(path, kCaptureSuffix);

    QString error;

    if (!saveCaptureFile(path, &error)) {
        QMessageBox::warning(this, QStringLiteral("unimon"),
                             QStringLiteral("Не удалось сохранить %1:\n%2").arg(QDir::toNativeSeparators(path), error));

        return false;
    }

    return true;
}

void MainWindow::askClearCapture()
{
    if (m_engine->captureState() == Engine::CaptureState::Empty) {
        return;
    }

    const auto answer = QMessageBox::question(
        this, QStringLiteral("Очистить захват"),
        QStringLiteral("Стереть все принятые данные?\nГрафики и лучи останутся. Несохранённый захват будет потерян."),
        QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);

    if (answer == QMessageBox::Yes) {
        m_engine->clearCapture();
    }
}

void MainWindow::askExportCsv()
{
    if (m_engine->captureState() == Engine::CaptureState::Empty) {
        statusBar()->showMessage(QStringLiteral("Экспортировать нечего: захват пуст"), kMessageMs);

        return;
    }

    const Registry *registry = m_engine->registry();
    ExportDialog::Context context;

    for (int id = 0; id < registry->signalCount(); id++) {
        context.allSignals.append(registry->signal(id).path);
    }

    context.treeSignals = m_filter->signalPaths(m_tree->selectionModel()->selectedRows());

    if (const PlotTab *tab = currentPlot()) {
        const WaveformView *view = tab->view();

        /* Лучи, ожидающие своего сигнала, выгружать нечем. */
        for (const QString &path : view->tracePaths()) {
            if (registry->findSignal(path) >= 0) {
                context.plotSignals.append(path);
            }
        }

        context.cursors = view->cursor(0, &context.x1) && view->cursor(1, &context.x2);
        context.windowFrom = view->viewStart();
        context.windowTo = view->viewStart() + view->viewSpan();
        context.mode = view->timeMode();
    }

    ExportDialog dialog(context, m_session.exportChoice, this);

    if (dialog.exec() != QDialog::Accepted) {
        return;
    }

    m_session.exportChoice = dialog.choice();

    /* Имя по захвату: файл захвата или время его начала. */
    QString dir = m_session.exportChoice.dir;

    if (dir.isEmpty()) {
        dir = m_session.captureDir.isEmpty() ? defaultDir() : m_session.captureDir;
    }

    const QString base = !m_engine->captureFile().isEmpty()
                             ? QFileInfo(m_engine->captureFile()).completeBaseName()
                             : QDateTime::fromMSecsSinceEpoch(m_engine->captureStartWallMs()).toString(QStringLiteral("yyyyMMdd_HHmmss"));

    QDir().mkpath(dir);

    QString path = QFileDialog::getSaveFileName(this, QStringLiteral("Экспорт в CSV"), QStringLiteral("%1/%2.csv").arg(dir, base),
                                                QStringLiteral("Таблица CSV (*.csv);;Все файлы (*)"));

    if (path.isEmpty()) {
        return;
    }

    path = withSuffix(path, QStringLiteral(".csv"));
    m_session.exportChoice.dir = QFileInfo(path).absolutePath();

    QString error;

    if (!exportCsvFile(path, dialog.options(), &error) && !error.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("unimon"),
                             QStringLiteral("Не удалось экспортировать в %1:\n%2").arg(QDir::toNativeSeparators(path), error));
    }
}

bool MainWindow::exportCsvFile(const QString &path, const CsvExportOptions &options, QString *error)
{
    /* Архив по участкам: кусками по 10 минут, в памяти один кусок. */
    if (const std::shared_ptr<const ArchiveReader> reader = m_engine->archive()) {
        QProgressDialog progress(QStringLiteral("Экспорт в CSV: %1").arg(QFileInfo(path).fileName()), QStringLiteral("Отмена"),
                                 0, 1000, this);

        progress.setWindowTitle(QStringLiteral("Экспорт в CSV"));
        progress.setWindowModality(Qt::WindowModal);
        progress.setMinimumDuration(500);
        progress.setAutoReset(false);

        const CsvExportResult result = reader->exportCsv(options, path, [&progress](const qint64 done, const qint64 total) {
            progress.setValue(total > 0 ? static_cast<int>(qBound<qint64>(0, done * 1000 / total, 1000)) : 0);

            return !progress.wasCanceled();
        });

        if (result.ok) {
            statusBar()->showMessage(QStringLiteral("Экспортировано строк: %1 → %2").arg(result.rows).arg(QDir::toNativeSeparators(path)),
                                     kMessageMs);

            return true;
        }

        if (error) {
            *error = result.cancelled ? QString() : result.error;
        }

        if (result.cancelled) {
            statusBar()->showMessage(QStringLiteral("Экспорт отменён"), kMessageMs);
        }

        return false;
    }

    const Registry *registry = m_engine->registry();
    const quint64 trimmed = registry->historyTrimmed();
    QProgressDialog progress(QStringLiteral("Экспорт в CSV: %1").arg(QFileInfo(path).fileName()), QStringLiteral("Отмена"), 0,
                             1000, this);
    bool broken = false;

    progress.setWindowTitle(QStringLiteral("Экспорт в CSV"));
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(500);
    progress.setAutoReset(false);

    /*
     * Полоса хода обрабатывает события, и идущий захват тем временем пополняется:
     * выгружается принятое к началу экспорта. Сброс реестра или обрезка истории
     * сдвинули бы отсчёты под ногами - тогда экспорт прерывается.
     */
    const QMetaObject::Connection reset = connect(registry, &Registry::aboutToReset, this, [&broken] { broken = true; });
    const CsvExportResult result =
        um::exportCsvFile(*registry, options, path, [&](const qint64 done, const qint64 total) {
            progress.setValue(total > 0 ? static_cast<int>(done * 1000 / total) : 0);

            broken = broken || registry->historyTrimmed() != trimmed;

            return !broken && !progress.wasCanceled();
        });

    disconnect(reset);

    if (result.ok) {
        statusBar()->showMessage(QStringLiteral("Экспортировано строк: %1 → %2").arg(result.rows).arg(QDir::toNativeSeparators(path)),
                                 kMessageMs);

        return true;
    }

    if (error) {
        *error = broken ? QStringLiteral("захват изменился во время экспорта (очищен или обрезана история); повторите экспорт")
                 : result.cancelled ? QString()
                                    : result.error;
    }

    if (result.cancelled && !broken) {
        statusBar()->showMessage(QStringLiteral("Экспорт отменён"), kMessageMs);
    }

    return false;
}

void MainWindow::askOpenWorkspace()
{
    const QString dir = m_session.workspaceDir.isEmpty() ? defaultDir() : m_session.workspaceDir;
    const QString path = QFileDialog::getOpenFileName(this, QStringLiteral("Открыть рабочее пространство"), dir,
                                                      workspaceFilter());

    if (!path.isEmpty()) {
        openFile(path);
    }
}

void MainWindow::askSaveWorkspaceAs()
{
    const QString dir = m_session.workspaceDir.isEmpty() ? defaultDir() : m_session.workspaceDir;

    QDir().mkpath(dir);

    QString path = QFileDialog::getSaveFileName(this, QStringLiteral("Сохранить рабочее пространство"), dir,
                                                workspaceFilter());

    if (path.isEmpty()) {
        return;
    }

    path = withSuffix(path, kWorkspaceSuffix);

    QString error;

    if (!saveWorkspaceFile(path, &error)) {
        QMessageBox::warning(this, QStringLiteral("unimon"),
                             QStringLiteral("Не удалось сохранить %1:\n%2").arg(QDir::toNativeSeparators(path), error));
    }
}

void MainWindow::saveWorkspaceOrAsk()
{
    if (m_session.workspacePath.isEmpty()) {
        askSaveWorkspaceAs();
        return;
    }

    QString error;

    if (!saveWorkspaceFile(m_session.workspacePath, &error)) {
        QMessageBox::warning(this, QStringLiteral("unimon"),
                             QStringLiteral("Не удалось сохранить %1:\n%2")
                                 .arg(QDir::toNativeSeparators(m_session.workspacePath), error));
    }
}

void MainWindow::newWorkspace()
{
    Workspace empty;

    /* Окно и панели остаются как есть: новым становится только набор графиков. */
    applyWorkspace(empty);
    m_session.workspacePath.clear();
    updateTitle();
}

void MainWindow::rebuildRecentMenu()
{
    m_recentMenu->clear();

    const QStringList recent = m_session.recentWorkspaces;

    for (const QString &path : recent) {
        QAction *action = m_recentMenu->addAction(QDir::toNativeSeparators(path));

        /* Открытие перестраивает это же меню: делаем это не из обработчика его пункта. */
        connect(action, &QAction::triggered, this, [this, path] {
            QTimer::singleShot(0, this, [this, path] { openFile(path); });
        });
    }

    m_recentMenu->setEnabled(!m_session.recentWorkspaces.isEmpty());
}

void MainWindow::updateTitle()
{
    QString title = QStringLiteral("unimon");

    if (!m_session.workspacePath.isEmpty()) {
        title += QStringLiteral(" — ") + QFileInfo(m_session.workspacePath).completeBaseName();
    }

    if (!m_engine->captureFile().isEmpty()) {
        title += QStringLiteral(" — ") + captureName(m_engine->captureFiles());
    }

    setWindowTitle(title);
}

void MainWindow::renameTab(const int index)
{
    if (index < 0) {
        return;
    }

    bool ok = false;
    const QString name = QInputDialog::getText(this, QStringLiteral("Имя вкладки"), QStringLiteral("Имя:"),
                                               QLineEdit::Normal, m_tabs->tabText(index), &ok);

    if (ok && !name.trimmed().isEmpty()) {
        m_tabs->setTabText(index, name.trimmed());
    }
}

void MainWindow::refresh()
{
    m_model->refreshValues();

    const Ingest::Totals &t = m_engine->ingest()->totals();
    const Registry *r = m_engine->registry();
    const std::shared_ptr<const ArchiveReader> archive = m_engine->archive();
    QString text = QStringLiteral("Датаграмм: %1 · устройств: %2 · сигналов: %3")
                       .arg(t.datagrams)
                       .arg(r->deviceCount())
                       .arg(r->signalCount());

    /* Архив по участкам не разобран: счётчики - из индексов частей. */
    if (archive) {
        quint64 packets = 0;
        quint64 lost = 0;

        for (int i = 0; i < archive->deviceCount(); i++) {
            packets += archive->device(i).packets;
            lost += archive->device(i).lostPackets;
        }

        text = QStringLiteral("Пакетов: %1 · устройств: %2 · сигналов: %3").arg(packets).arg(r->deviceCount()).arg(r->signalCount());

        if (lost) {
            text += QStringLiteral(" · потеряно: %1").arg(lost);
        }
    }

    if (t.unknown) {
        text += QStringLiteral(" · неопознанных: %1").arg(t.unknown);
    }

    if (t.bad) {
        text += QStringLiteral(" · повреждённых: %1").arg(t.bad);
    }

    if (t.held) {
        text += QStringLiteral(" · ждут схему: %1").arg(t.held);
    }

    if (t.noSchema) {
        text += QStringLiteral(" · без схемы: %1").arg(t.noSchema);
    }

    if (t.badSchema) {
        text += QStringLiteral(" · схем отвергнуто: %1").arg(t.badSchema);
    }

    /* История не поместилась в отведённый объём: у самых частых сигналов нет начала. */
    if (r->historyTrimmed()) {
        text += QStringLiteral(" · история обрезана: %1 отсч.").arg(r->historyTrimmed());
    }

    m_totals->setText(text);

    const QString length = formatDuration(r->now());
    const QString started =
        QDateTime::fromMSecsSinceEpoch(m_engine->captureStartWallMs()).toString(QStringLiteral("dd.MM.yyyy HH:mm:ss"));
    QString capture;

    switch (m_engine->captureState()) {
    case Engine::CaptureState::Empty:
        capture = QStringLiteral("Захвата нет: включите источник или откройте файл захвата");
        break;
    case Engine::CaptureState::Running:
        capture = QStringLiteral("Идёт захват · %1 · начат %2").arg(length, started);
        break;
    case Engine::CaptureState::Stopped:
        capture = QStringLiteral("Захват остановлен · %1 · начат %2").arg(length, started);
        break;
    case Engine::CaptureState::File:
        if (archive) {
            capture = QStringLiteral("Архив по участкам · %1 · %2 · записан %3")
                          .arg(partsCount(archive->parts().size()), length, started);
        } else {
            capture = QStringLiteral("Захват %1 · %2 · записан %3")
                          .arg(m_engine->captureParts().size() > 1 ? fromFilesCount(m_engine->captureParts().size())
                                                                    : QStringLiteral("из файла"),
                               length, started);
        }
        break;
    }

    const bool inFolder = m_engine->isFolderCapture() && m_engine->captureState() != Engine::CaptureState::File;

    if (!m_engine->recordError().isEmpty()) {
        capture += inFolder ? QStringLiteral(" · в папку архива больше не пишется: %1").arg(m_engine->recordError())
                            : QStringLiteral(" · на диск не пишется, сохранить захват не получится: %1").arg(m_engine->recordError());
    } else if (inFolder) {
        capture += QStringLiteral(" · в папке архива %1").arg(QDir::toNativeSeparators(m_engine->captureFolder()));
    }

    if (!m_engine->captureNote().isEmpty()) {
        capture += QStringLiteral(" · ") + m_engine->captureNote();
    }

    m_capture->setText(capture);
    updateArchiveState();
}

void MainWindow::showTreeMenu(const QPoint &pos)
{
    const QStringList paths = m_filter->signalPaths(m_tree->selectionModel()->selectedRows());

    if (paths.isEmpty()) {
        return;
    }

    QMenu menu(this);

    connect(menu.addAction(QStringLiteral("Добавить на график")), &QAction::triggered, this,
            [this, paths] { addToPlot(paths); });
    connect(menu.addAction(QStringLiteral("Добавить на новый график")), &QAction::triggered, this, [this, paths] {
        addPlotTab();
        addToPlot(paths);
    });
    menu.addSeparator();
    connect(menu.addAction(QStringLiteral("Копировать путь")), &QAction::triggered, this,
            [paths] { QApplication::clipboard()->setText(paths.join(QLatin1Char('\n'))); });

    menu.exec(m_tree->viewport()->mapToGlobal(pos));
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    /* Временный файл захвата удаляется при выходе: несохранённое пропало бы молча. */
    if (!confirmErase()) {
        event->ignore();
        return;
    }

    saveSession();
    QMainWindow::closeEvent(event);
}

void MainWindow::dragEnterEvent(QDragEnterEvent *event)
{
    if (!droppedFiles(event->mimeData()).isEmpty()) {
        event->acceptProposedAction();
    }
}

void MainWindow::dropEvent(QDropEvent *event)
{
    const QStringList paths = droppedFiles(event->mimeData());

    if (paths.isEmpty()) {
        return;
    }

    event->acceptProposedAction();

    /* Диалог об ошибке не должен держать перетаскивание в проводнике. */
    QTimer::singleShot(0, this, [this, paths] { openFiles(paths); });
}

} // namespace um
