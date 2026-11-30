#include "unimon/app/mainwindow.h"
#include "unimon/app/theme.h"

#include <QApplication>
#include <QFont>

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);

    QApplication::setApplicationName(QStringLiteral("unimon"));

#if defined(Q_OS_WIN) && QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    /*
     * Qt 5 берёт старый шрифт диалогов "MS Shell Dlg 2" 8 пт - мельче системного.
     * Окна Windows (и Qt 6) пишут Segoe UI 9 пт.
     */
    QApplication::setFont(QFont(QStringLiteral("Segoe UI"), 9));
#endif

    /* Стиль - до окна: окно строится уже в нём. Тема из сеанса применится окном и поправит палитру. */
    um::applyTheme(true);

    um::MainWindow window;

    window.show();

    /*
     * Файл захвата или рабочего пространства можно передать аргументом (в том числе
     * "Открыть с помощью"); несколько файлов захвата открываются одним захватом.
     */
    const QStringList args = QApplication::arguments();

    if (args.size() > 1) {
        window.openFiles(args.mid(1));
    }

    return QApplication::exec();
}
