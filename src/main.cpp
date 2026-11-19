#include "unimon/app/mainwindow.h"
#include "unimon/app/theme.h"

#include <QApplication>

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);

    QApplication::setApplicationName(QStringLiteral("unimon"));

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
