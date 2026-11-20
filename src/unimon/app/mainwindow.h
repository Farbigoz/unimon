#pragma once

/*
 * Главное окно: вкладки графиков в центре, слева источники и дерево сигналов.
 *
 * Два вида файлов. Захват (.umrec) - принятые данные: сохраняется и открывается
 * целиком, как захват логического анализатора. Рабочее пространство (.unimon) -
 * какие графики открыты и какие лучи на них стоят; данных в нём нет. Последнее
 * рабочее пространство запоминается между запусками само, источники - нет.
 *
 * Захват пишется во временный файл (сохраняет пользователь) или сразу в папку
 * архива частями - "Захват → Запись захвата…" (RecordingDialog); выбор
 * запоминается в сеансе. Части папки открываются одним захватом:
 * "Захват → Открыть папку архива…".
 *
 * Большой захват (файлы вместе больше archiveThreshold(), по умолчанию 256 МБ, как
 * Player::ArchiveMode::Auto) открывается по участкам: индексы частей строятся в
 * фоне с полосой хода и отменой (отмена оставляет прежний захват), дальше на
 * графиках сразу весь период по сводке, а подробный участок грузится по
 * приближению (ArchiveView, Engine::openArchive). Если ни одного индекса нет и
 * не построилось (например, папка только для чтения), захват до 4 ГБ
 * открывается целиком, как раньше. Сохранить такой архив одним файлом нельзя
 * (действие закрыто), экспорт в CSV идёт кусками, агент работает с архивом по
 * участкам (archive_overview, archive_summary, load_window).
 */

#include "unimon/app/workspace.h"
#include "unimon/io/archivereader.h"

#include <QMainWindow>
#include <QSet>

#include <functional>

class QAction;
class QActionGroup;
class QLabel;
class QMenu;
class QTabWidget;
class QTreeView;

namespace um {

class ArchiveView;
class Engine;
class PlotTab;
class SignalFilterModel;
class SignalTreeModel;
class CaptureQuery;
class MarksPanel;
class McpServer;
class SourcesPanel;

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);

    Engine *engine() const { return m_engine; }

    /* Новая вкладка графика; становится текущей. */
    PlotTab *addPlotTab();

    /* Текущая вкладка графика или nullptr, если вкладок нет. */
    PlotTab *currentPlot() const;

    int plotCount() const;
    PlotTab *plot(int index) const;

    /* Ставит сигналы на текущий график; если вкладок нет, заводит новую. */
    void addToPlot(const QStringList &paths);

    /* Графики и лучи как они есть сейчас, с положением окна и панелей. */
    Workspace workspace() const;
    void applyWorkspace(const Workspace &workspace);

    /* Без диалогов: false и текст в error при неудаче. */
    bool openWorkspaceFile(const QString &path, QString *error = nullptr);
    bool saveWorkspaceFile(const QString &path, QString *error = nullptr);
    bool openCaptureFile(const QString &path, QString *error = nullptr);

    /*
     * Несколько последовательных файлов одним захватом (Engine::openCaptures); вместе
     * больше archiveThreshold() - по участкам (openArchiveFiles). Отмена открытия
     * архива - false с пустым error.
     */
    bool openCaptureFiles(const QStringList &paths, QString *error = nullptr);

    /*
     * Файлы по участкам при любом объёме: индексы частей строятся в потоке, пока
     * полоса хода крутится (отмена - false с пустым error, прежний захват остаётся).
     * Если ни одного индекса нет и захват не больше 4 ГБ - целиком.
     */
    bool openArchiveFiles(const QStringList &paths, QString *error = nullptr);

    /* С какого объёма файлов захват открывается по участкам; по умолчанию Player::kWholeLimitBytes (256 МБ). */
    qint64 archiveThreshold() const { return m_archiveThreshold; }
    void setArchiveThreshold(qint64 bytes) { m_archiveThreshold = bytes; }

    /* Настройки чтения архива по участкам (индексы, сводка в памяти). */
    void setArchiveOptions(const ArchiveOptions &options) { m_archiveOptions = options; }

    /* Ход открытия архива сверх полосы хода: зовётся из потока открытия, false - прервать. Нужно тестам. */
    void setArchiveOpenProgress(IndexProgress progress) { m_archiveProgress = std::move(progress); }

    /* Архив на графиках: сводка и подробный участок, общие для всех вкладок. */
    ArchiveView *archiveView() const { return m_archiveView; }
    bool saveCaptureFile(const QString &path, QString *error = nullptr);

    /*
     * Части архива из папки одним захватом (archiveParts). Пустая приставка -
     * "unimon", если такие части есть, иначе единственная в папке; если в папке
     * части нескольких архивов, а приставка не задана - ошибка.
     */
    bool openArchiveFolder(const QString &folder, const QString &prefix = QString(), QString *error = nullptr);

    /*
     * Куда писать захват (диалог "Запись захвата"): применяется к следующему
     * захвату и запоминается в сеансе. false и текст в error, пока захват идёт.
     */
    RecordingChoice recordingChoice() const { return m_session.recording; }
    bool setRecordingChoice(const RecordingChoice &choice, QString *error = nullptr);

    /*
     * Экспорт в CSV (core/csvexport.h) с полосой хода и отменой; файл пишется целиком
     * или не пишется. false при ошибке (текст в error) и при отмене (error пуст).
     */
    bool exportCsvFile(const QString &path, const CsvExportOptions &options, QString *error = nullptr);

    /* Захват или рабочее пространство - по расширению; об ошибке сообщает окном. */
    void openFile(const QString &path);

    /*
     * Несколько файлов (выбор в диалоге, перетаскивание, аргументы командной
     * строки): рабочее пространство открывается само по себе, файлы захвата -
     * одним захватом. Один файл - то же, что openFile.
     */
    void openFiles(const QStringList &paths);

    /*
     * Тема всего приложения (светлая или тёмная); графики всех вкладок и
     * значки действий перекрашиваются на ходу. Запоминается в сеансе.
     */
    bool darkTheme() const { return m_session.darkTheme; }
    void setDarkTheme(bool dark);

    /* Порядок строк дерева сигналов (щелчок по заголовку имени меняет его по кругу). Запоминается в сеансе. */
    NameSort signalSort() const { return m_session.signalSort; }
    void setSignalSort(NameSort sort);

    /* Запоминает рабочее пространство и недавние файлы до следующего запуска. */
    void saveSession();

    /*
     * Можно ли стереть текущий захват (новым захватом или открытием файла).
     * Если несохранённых данных нет - да; иначе спрашивает пользователя и по
     * его желанию сначала сохраняет.
     */
    bool confirmErase();

    /* Подменяет вопрос к пользователю из confirmErase(); нужно тестам. */
    void setEraseConfirm(std::function<bool()> handler) { m_eraseConfirm = std::move(handler); }

protected:
    void closeEvent(QCloseEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;

private:
    void createMenus(SourcesPanel *sources);
    void refresh();
    void updateTitle();
    void updateChecks();
    void rebuildRecentMenu();
    void restoreExpansion(const QModelIndex &index);
    void applyQuery(const QString &text);
    void showTreeMenu(const QPoint &pos);
    void renameTab(int index);
    PlotTab *createTab(const QString &name);
    QString freePlotName() const;
    void updateCaptureActions();
    void updateArchiveState();
    void updateIcons();

    /* Окно "Управление и клавиши": клавиши окна собираются из действий меню, график - из WaveformView::helpText(). */
    void showShortcuts();

    /* Сервер MCP: через него агент читает открытый захват и ставит свои метки. */
    void setMcpEnabled(bool on);
    void updateAgentState();
    QString mcpUrl() const;
    QString shortcutsHtml() const;

    bool openWhole(const QStringList &paths, QString *error);
    bool openArchiveNow(const QStringList &paths, QString *error);
    bool wantsByParts(const QStringList &paths, qint64 *bytes) const;
    void askOpenCapture();
    void askOpenArchiveFolder();
    void askRecording();
    bool askSaveCapture();
    void askClearCapture();
    void askExportCsv();
    void askOpenWorkspace();
    void askSaveWorkspaceAs();
    void saveWorkspaceOrAsk();
    void newWorkspace();

    Engine *m_engine;
    SignalTreeModel *m_model;
    SignalFilterModel *m_filter;
    QTreeView *m_tree;
    QTabWidget *m_tabs;
    QLabel *m_totals;
    QLabel *m_agent = nullptr; // состояние сервера MCP в строке состояния
    QLabel *m_capture;
    QLabel *m_archive = nullptr; // запись на диск: папка архива, место
    QMenu *m_recentMenu = nullptr;
    QAction *m_newPlot = nullptr;
    QAction *m_openCapture = nullptr;
    QAction *m_saveCapture = nullptr;
    QAction *m_clearCapture = nullptr;
    QAction *m_exportCsv = nullptr;
    QAction *m_recording = nullptr;
    QAction *m_openArchiveFolder = nullptr;
    QAction *m_themeLight = nullptr;
    QAction *m_themeDark = nullptr;
    SourcesPanel *m_sources = nullptr;
    MarksPanel *m_marksPanel = nullptr;
    CaptureQuery *m_query = nullptr;
    ArchiveView *m_archiveView = nullptr;
    qint64 m_archiveThreshold = 256 * 1024 * 1024;
    ArchiveOptions m_archiveOptions;
    IndexProgress m_archiveProgress;
    bool m_openingArchive = false;
    McpServer *m_mcp = nullptr;
    QAction *m_mcpAction = nullptr;
    quint64 m_agentRequests = 0;

    Session m_session;
    std::function<bool()> m_eraseConfirm;

    /* Раскрытые узлы дерева по ключам: дерево строится заново с каждым захватом. */
    QSet<QString> m_expanded;
    QSet<QString> m_seenDevices;
    bool m_queryActive = false;
    bool m_restoring = false; // дерево раскрывает сама программа: в m_expanded это не попадает
};

} // namespace um
