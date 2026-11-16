#include "app/mainwindow.h"

#include <QApplication>

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);

    QApplication::setApplicationName(QStringLiteral("unimon"));

    um::MainWindow window;

    window.show();

    /* Файл захвата или рабочего пространства можно передать аргументом (в том числе "Открыть с помощью"). */
    const QStringList args = QApplication::arguments();

    if (args.size() > 1) {
        window.openFile(args.at(1));
    }

    return QApplication::exec();
}
