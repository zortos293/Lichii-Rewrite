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
    parser.setApplicationDescription("Run plain NRO or ExeFS homebrew in a separate Lichii process.");
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addOption({"library", "Browse a folder of homebrew.", "folder"});
    parser.addOption({"exefs", "Open one plain ExeFS directory instead of a library.", "folder"});
    parser.addOption({"romfs", "Mount a plain read-only RomFS file with --exefs.", "file"});
    parser.addOption({"amberlith-os", "Run the pinned Amberlith OS checks and save a new report.", "file"});
    parser.addOption({"fake", "Use synthetic .bin files and the fake core."});
    parser.addOption({"fake-crash", "Crash the first test after one synthetic frame."});
    parser.addOption({"fake-hang", "Hang the first test after one synthetic frame."});
    parser.process(app);
    const bool fake = parser.isSet("fake") || parser.isSet("fake-crash") || parser.isSet("fake-hang");
    const auto valid_path = [&](const QString& option) {
        const auto paths = parser.values(option);
        return paths.size() == 1 && !paths.front().isEmpty() && !paths.front().startsWith('-');
    };
    if ((parser.isSet("fake-crash") && parser.isSet("fake-hang")) ||
        (parser.isSet("romfs") && (!parser.isSet("exefs") || !valid_path("romfs"))) ||
        (parser.isSet("exefs") &&
         (!valid_path("exefs") || fake || parser.isSet("library") || parser.isSet("amberlith-os") ||
          !parser.positionalArguments().isEmpty())) ||
        (parser.isSet("amberlith-os") && (fake || parser.value("amberlith-os").isEmpty()))) {
        parser.showHelp(2);
    }
    auto engine = std::make_unique<QQmlApplicationEngine>();
    QVariantMap initial;
    if (parser.isSet("exefs")) {
        initial["exefs"] = true;
        initial["folder"] = QUrl::fromLocalFile(QDir::current().absoluteFilePath(parser.value("exefs")));
        if (parser.isSet("romfs")) {
            initial["romfs"] = QUrl::fromLocalFile(QDir::current().absoluteFilePath(parser.value("romfs")));
        }
    } else if (parser.isSet("library")) {
        initial["folder"] = QUrl::fromLocalFile(QDir(parser.value("library")).absolutePath());
    }
    initial["fake"] = fake;
    initial["report"] = parser.value("amberlith-os");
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
