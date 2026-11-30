#include "MainWindow.h"

#include <QApplication>

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("LAN File Transfer"));
    QApplication::setOrganizationName(QStringLiteral("LAN File Transfer"));

    MainWindow window;
    window.show();
    return app.exec();
}