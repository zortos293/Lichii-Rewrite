#include <memory>

#include <QCommandLineParser>
#include <QDir>
#include <QEvent>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QUrl>

#include "base/version.hpp"

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    QGuiApplication::setApplicationName("Lichii");
    QGuiApplication::setApplicationVersion(QString::fromUtf8(lichii::kVersion));

    QCommandLineParser parser;
    parser.setApplicationDescription("Test the desktop with synthetic .bin files and the fake core.");
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addOption({"library", "Browse a folder of test files.", "folder"});
    parser.addOption({"fake-crash", "Crash the first test after one synthetic frame."});
    parser.addOption({"fake-hang", "Hang the first test after one synthetic frame."});
    parser.process(app);
    if (parser.isSet("fake-crash") && parser.isSet("fake-hang")) {
        parser.showHelp(2);
    }
    auto engine = std::make_unique<QQmlApplicationEngine>();
    QVariantMap initial;
    if (parser.isSet("library")) {
        initial["folder"] = QUrl::fromLocalFile(QDir(parser.value("library")).absolutePath());
    }
    initial["fault"] = parser.isSet("fake-crash") ? "crash" : parser.isSet("fake-hang") ? "hang" : "";
    engine->setInitialProperties(initial);
    engine->loadFromModule("Lichii.Desktop", "Main");
    if (engine->rootObjects().isEmpty()) {
        return 1;
    }
    const int status = QGuiApplication::exec();
    engine.reset();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    return status;
}
