#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>

#include "settings/store.hpp"

namespace {

class Preview {
public:
    Preview() {
        QStandardPaths::setTestModeEnabled(true);
        QGuiApplication::setOrganizationName(QUuid::createUuid().toString(QUuid::Id128));
        QGuiApplication::setApplicationName("Lichii");
    }

    ~Preview() {
        engine_.reset();
        QDir(QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation) + "/desktop-preview")
            .removeRecursively();
        QStandardPaths::setTestModeEnabled(false);
        QGuiApplication::setOrganizationName({});
    }

    bool File(QString name, QByteArray bytes = "synthetic") {
        QFile file(files_.filePath(name));
        return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
    }

    bool Open(QString fault = {}) {
        engine_ = std::make_unique<QQmlApplicationEngine>();
        engine_->setInitialProperties({{"folder", QUrl::fromLocalFile(files_.path())}, {"fault", fault}});
        engine_->loadFromModule("Lichii.Desktop", "Main");
        window = qobject_cast<QQuickWindow*>(engine_->rootObjects().value(0));
        return window && QTest::qWaitForWindowExposed(window);
    }

    QQuickItem* Item(const char* name) const { return window->findChild<QQuickItem*>(name); }

    void Click(const char* name) const {
        auto* item = Item(name);
        QVERIFY(item && item->isVisible() && item->isEnabled());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          item->mapToScene(item->boundingRect().center()).toPoint());
    }

    QString Phase() const { return window->property("phase").toString(); }

    QString Recorded(const QString& key) const {
        return window->property("recorded").toMap().value(key).toString();
    }

    QQuickWindow* window{};

private:
    QTemporaryDir files_;
    std::unique_ptr<QQmlApplicationEngine> engine_;
};

} // namespace

class WindowTest : public QObject {
    Q_OBJECT

private slots:
    static void initMain() { QQuickWindow::setGraphicsApi(QSGRendererInterface::Software); }

    void ShowsNameAndVersion() {
        QGuiApplication::setApplicationName("Lichii");
        QGuiApplication::setApplicationVersion("1.2.3");

        QQmlApplicationEngine engine;
        engine.loadFromModule("Lichii.Desktop", "Main");
        QCOMPARE(engine.rootObjects().size(), 1);

        auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().front());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QCOMPARE(window->title(), "Lichii");

        auto* version = window->findChild<QQuickItem*>("version");
        QVERIFY(version);
        QCOMPARE(version->property("text").toString(), "Lichii 1.2.3");
        QCOMPARE(window->grabWindow().pixelColor(1, 1), QColor("#17171c"));
    }

    void LibraryAndOverrides() {
        Preview ui;
        QVERIFY(ui.File("Alpine.bin"));
        QVERIFY(ui.File("Blue Hour.bin"));
        QVERIFY(ui.File("ignore.txt"));
        QVERIFY(ui.Open());
        auto* window = ui.window;
        window->resize(740, 500);
        auto* library = ui.Item("library");
        QTRY_COMPARE(library->property("count").toInt(), 2);
        QTRY_VERIFY(ui.Item("detail")->width() > 360);
        QTRY_VERIFY(ui.Item("detail")->mapToScene(ui.Item("detail")->boundingRect().topRight()).x() <= 740);
        QTest::keyClick(window, Qt::Key_F, Qt::ControlModifier);
        QTRY_VERIFY(ui.Item("search")->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_B);
        QTRY_COMPARE(library->property("count").toInt(), 1);
        ui.Click("globalSettings");
        auto* panel = ui.Item("preferences");
        auto* filter = ui.Item("settingsFilter");
        auto* list = ui.Item("settingsList");
        auto* value = ui.Item("value");
        QTRY_COMPARE(list->property("count").toUInt(), lichii::settings::Descriptions().size());
        filter->setProperty("text", "audio.sound");
        QTRY_COMPARE(ui.Item("choice")->property("currentText").toString(), "stereo");
        filter->setProperty("text", "audio.volume");
        QTRY_COMPARE(value->property("text").toString(), "100");
        value->setProperty("text", "201");
        ui.Click("save");
        QTRY_VERIFY(!panel->property("error").toString().isEmpty());
        value->setProperty("text", "50");
        ui.Click("save");
        QTRY_COMPARE(panel->property("feedback").toString(), "Saved");
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!panel->isVisible());
        ui.Click("gameSettings");
        QTRY_VERIFY(panel->isVisible() && !panel->property("saving").toBool());
        filter->setProperty("text", "audio.microphone_volume");
        QTRY_COMPARE(list->property("count").toInt(), 0);
        filter->setProperty("text", "audio.volume");
        QTRY_COMPARE(value->property("text").toString(), "50");
        value->setProperty("text", "90");
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(value->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(panel->property("feedback").toString(), "Saved");
        QTest::keyClick(window, Qt::Key_Escape);
        ui.Click("launch");
        QTRY_COMPARE_WITH_TIMEOUT(ui.Phase(), "running", 15000);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_COMPARE(ui.Phase(), "idle");
        QCOMPARE(ui.Recorded("audio.volume"), "90");
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_COMPARE(library->property("count").toInt(), 2);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(ui.Phase(), "running", 15000);
        ui.Click("launch");
        QTRY_COMPARE(ui.Phase(), "idle");
        QCOMPARE(ui.Recorded("audio.volume"), "50");
        QTest::keyClick(window, Qt::Key_Down);
        ui.Click("gameSettings");
        QTRY_VERIFY(panel->isVisible() && !panel->property("saving").toBool());
        filter->setProperty("text", "audio.volume");
        QTRY_COMPARE(value->property("text").toString(), "90");
        ui.Click("reset");
        QTRY_COMPARE(value->property("text").toString(), "50");
        QVERIFY(!ui.Item("reset")->isEnabled());
    }

    void RefreshAndSendTypedValues() {
        Preview ui;
        QVERIFY(ui.Open());
        auto* window = ui.window;
        QTRY_VERIFY(!window->property("scanning").toBool());
        QCOMPARE(ui.Item("library")->property("count").toInt(), 0);
        QVERIFY(ui.File("Sample.bin"));
        QTest::keyClick(window, Qt::Key_F5);
        QTRY_COMPARE(ui.Item("library")->property("count").toInt(), 1);
        ui.Click("globalSettings");
        auto* panel = ui.Item("preferences");
        QTRY_VERIFY(panel->isVisible() && !panel->property("saving").toBool());
        auto* filter = ui.Item("settingsFilter");
        auto* choice = ui.Item("choice");
        filter->setProperty("text", "audio.muted");
        QTRY_COMPARE(choice->property("currentText").toString(), "false");
        choice->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Up);
        QTRY_COMPARE(choice->property("currentText").toString(), "true");
        ui.Click("save");
        QTRY_COMPARE(panel->property("feedback").toString(), "Saved");
        filter->setProperty("text", "audio.sound");
        QTRY_COMPARE(choice->property("currentText").toString(), "stereo");
        choice->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Down);
        QTRY_COMPARE(choice->property("currentText").toString(), "surround");
        ui.Click("save");
        QTRY_COMPARE(panel->property("feedback").toString(), "Saved");
        filter->setProperty("text", "audio.output_device");
        QTRY_COMPARE(ui.Item("value")->property("text").toString(), "auto");
        ui.Item("value")->setProperty("text", "Speakers \"B\"");
        ui.Click("save");
        QTRY_COMPARE(panel->property("feedback").toString(), "Saved");
        QTest::keyClick(window, Qt::Key_Escape);
        ui.Click("launch");
        QTRY_COMPARE_WITH_TIMEOUT(ui.Phase(), "running", 15000);
        ui.Click("launch");
        QTRY_COMPARE(ui.Phase(), "idle");
        QCOMPARE(ui.Recorded("audio.muted"), "true");
        QCOMPARE(ui.Recorded("audio.sound"), "\"surround\"");
        QCOMPARE(ui.Recorded("audio.output_device"), "\"Speakers \\\"B\\\"\"");
    }

    void CloseWaitsForSave() {
        Preview ui;
        QVERIFY(ui.Open());
        ui.Click("globalSettings");
        auto* panel = ui.Item("preferences");
        QTRY_VERIFY(panel->isVisible() && !panel->property("saving").toBool());
        ui.Item("settingsFilter")->setProperty("text", "audio.volume");
        auto* value = ui.Item("value");
        QTRY_COMPARE(value->property("text").toString(), "100");
        value->setProperty("text", "201");
        QVERIFY(QMetaObject::invokeMethod(ui.Item("save"), "clicked"));
        QVERIFY(panel->property("saving").toBool());
        QVERIFY(!ui.window->close());
        QTRY_VERIFY(!panel->property("error").toString().isEmpty());
        QVERIFY(ui.window->isVisible());
        value->setProperty("text", "73");
        QVERIFY(QMetaObject::invokeMethod(ui.Item("save"), "clicked"));
        QVERIFY(!ui.window->close());
        QTRY_VERIFY(!ui.window->isVisible());
        QVERIFY(ui.Open());
        ui.Click("globalSettings");
        QTRY_VERIFY(!ui.Item("preferences")->property("saving").toBool());
        ui.Item("settingsFilter")->setProperty("text", "audio.volume");
        QTRY_COMPARE(ui.Item("value")->property("text").toString(), "73");
    }

    void SurvivesFailure_data() {
        QTest::addColumn<QString>("fault");
        QTest::addColumn<QString>("expected");
        QTest::newRow("empty file") << QString{} << QString("nonempty");
        QTest::newRow("crash") << QString("crash") << QString("86");
        QTest::newRow("hang") << QString("hang") << QString("stopped responding");
    }

    void SurvivesFailure() {
        QFETCH(QString, fault);
        QFETCH(QString, expected);
        Preview ui;
        QVERIFY(ui.File("Test.bin", fault.toUtf8()));
        QVERIFY(ui.Open(fault));
        auto* window = ui.window;
        QTRY_VERIFY(ui.Item("library")->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Return);
        if (fault == "hang") {
            QTRY_COMPARE_WITH_TIMEOUT(ui.Phase(), "running", 15000);
            ui.Click("globalSettings");
            QTRY_VERIFY(ui.Item("preferences")->isVisible() &&
                        !ui.Item("preferences")->property("saving").toBool());
            QTest::keyClick(window, Qt::Key_Escape);
            QTRY_VERIFY(!ui.Item("preferences")->isVisible());
            QCOMPARE(ui.Phase(), "running");
        }
        QTRY_VERIFY_WITH_TIMEOUT(window->property("problem").toString().contains(expected), 15000);
        QCOMPARE(ui.Phase(), "idle");
        QVERIFY(ui.File("Test.bin"));
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(ui.Phase(), "running", 15000);
        QVERIFY(window->property("problem").toString().isEmpty());
        window->close();
        QTRY_VERIFY(!window->isVisible());
        QCOMPARE(ui.Phase(), "idle");
    }
};

QTEST_MAIN(WindowTest)
#include "window.test.moc"
