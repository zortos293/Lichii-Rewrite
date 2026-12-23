#include <QGuiApplication>
#include <QQmlApplicationEngine>

#include "base/version.hpp"

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    QGuiApplication::setApplicationName("Lichii");
    QGuiApplication::setApplicationVersion(QString::fromUtf8(lichii::kVersion));

    QQmlApplicationEngine engine;
    engine.loadFromModule("Lichii.Desktop", "Main");
    if (engine.rootObjects().isEmpty()) {
        return 1;
    }
    return QGuiApplication::exec();
}
