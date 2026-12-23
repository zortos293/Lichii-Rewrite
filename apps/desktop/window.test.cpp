#include <algorithm>
#include <vector>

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

constexpr quint32 kExit = 0xd40000e1;
constexpr quint32 kBreak = 0xd4200000;
constexpr quint32 kLoop = 0x14000000;

QByteArray Homebrew(std::initializer_list<quint32> code) {
    constexpr quint32 segment = 65536;
    constexpr quint32 image = 3 * segment;
    constexpr quint32 assets = 0x38;
    constexpr quint32 nacp = 0x4000;
    std::vector<quint32> words((image + assets + nacp) / 4);
    words[0] = 0x14000020;
    words[0x10 / 4] = 0x304f524e;
    words[0x18 / 4] = image;
    for (quint32 i = 0; i < 3; ++i) {
        words[0x20 / 4 + 2 * i] = i * segment;
        words[0x24 / 4 + 2 * i] = segment;
    }
    words[0x38 / 4] = segment;
    words[0x40 / 4] = 0x12ab;
    std::ranges::copy(code, words.begin() + 0x80 / 4);
    words[image / 4] = 0x54455341;
    words[(image + 0x18) / 4] = assets;
    words[(image + 0x20) / 4] = nacp;
    QByteArray bytes(reinterpret_cast<const char*>(words.data()), image + assets + nacp);
    bytes.replace(image + assets, 9, "Test name");
    return bytes;
}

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

    bool Open(bool fake, QString fault = {}, QString report = {}, QUrl romfs = {}) {
        engine_ = std::make_unique<QQmlApplicationEngine>();
        engine_->setInitialProperties({{"folder", QUrl::fromLocalFile(files_.path())},
                                       {"exefs", !romfs.isEmpty()},
                                       {"romfs", romfs},
                                       {"fake", fake},
                                       {"fault", fault},
                                       {"report", report}});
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
        QVERIFY(ui.Open(true));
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
        QVERIFY(ui.Open(true));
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
        QVERIFY(ui.Open(true));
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
        QVERIFY(ui.Open(true));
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
        QVERIFY(ui.Open(true, fault));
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

    void RealGuestLifecycle() {
        Preview ui;
        QVERIFY(ui.File("Fake.bin"));
        QVERIFY(ui.File("First.nro", Homebrew({kBreak})));
        QVERIFY(ui.Open(false));
        QTRY_COMPARE(ui.Item("library")->property("count").toInt(), 1);
        QVERIFY(QMetaObject::invokeMethod(ui.window, "launch"));
        QVERIFY(QMetaObject::invokeMethod(ui.window, "stop"));
        QTRY_COMPARE_WITH_TIMEOUT(ui.window->property("status").toString(), "Homebrew stopped", 15000);
        ui.Click("launch");
        QTRY_COMPARE_WITH_TIMEOUT(ui.window->property("problem").toString(), "Guest breakpoint", 15000);
        QCOMPARE(ui.Phase(), "idle");
        QCOMPARE(ui.window->property("guestName").toString(), "Test name");
        QVERIFY(ui.window->property("buildId").toString().startsWith("AB12"));
        QVERIFY(ui.File("First.nro", Homebrew({kLoop})));
        ui.Click("launch");
        QTRY_COMPARE_WITH_TIMEOUT(ui.Phase(), "running", 15000);
        QVERIFY(ui.window->property("problem").toString().isEmpty());
        ui.Click("launch");
        QTRY_COMPARE_WITH_TIMEOUT(ui.window->property("status").toString(), "Homebrew stopped", 15000);
        QVERIFY(ui.File("First.nro", Homebrew({kExit})));
        ui.Click("launch");
        QTRY_COMPARE_WITH_TIMEOUT(ui.window->property("status").toString(), "Homebrew exited", 15000);
        QCOMPARE(ui.Phase(), "idle");
        QVERIFY(ui.File("First.nro"));
        ui.Click("launch");
        QTRY_VERIFY_WITH_TIMEOUT(ui.window->property("problem").toString().contains("NRO"), 15000);
        QCOMPARE(ui.Phase(), "idle");
    }

    void ExeFsMountAndRetry() {
        Preview ui;
        const auto fixture = QCoreApplication::applicationDirPath() + "/fixture/";
        for (const auto& name : {"main.npdm", "rtld", "main"}) {
            QFile file(fixture + name);
            QVERIFY(file.open(QIODevice::ReadOnly));
            QVERIFY(ui.File(name, file.readAll()));
        }
        QTemporaryDir data;
        QVERIFY(data.isValid());
        QFile image(data.filePath("plain data.romfs"));
        QVERIFY(QFile::copy(fixture + "plain data.romfs", image.fileName()));
        QVERIFY(image.open(QIODevice::ReadWrite));
        const auto bytes = image.readAll();
        QVERIFY(image.seek(0x207) && image.putChar('?'));
        image.close();
        QVERIFY(ui.Open(false, {}, {}, QUrl::fromLocalFile(image.fileName())));
        QTRY_COMPARE(ui.Item("library")->property("count").toInt(), 1);
        QVERIFY(!ui.Item("search")->isVisible());
        ui.Click("launch");
        QTRY_COMPARE_WITH_TIMEOUT(ui.window->property("problem").toString(), "Guest breakpoint", 15000);
        QCOMPARE(ui.window->property("guestName").toString(), "Synthetic");
        QCOMPARE(ui.Item("launch")->property("text").toString(), "Try again");
        QVERIFY(image.open(QIODevice::WriteOnly));
        QCOMPARE(image.write(bytes), bytes.size());
        image.close();
        ui.Click("launch");
        QTRY_COMPARE_WITH_TIMEOUT(ui.window->property("status").toString(), "Homebrew exited", 15000);
        QVERIFY(image.open(QIODevice::ReadOnly));
        QCOMPARE(image.readAll(), bytes);
        image.close();

        ui.Click("romfsAction");
        QTRY_COMPARE(ui.Item("romfsAction")->property("text").toString(), "Attach RomFS");
        QTRY_VERIFY(!ui.window->property("scanning").toBool());
        QFile unmounted(fixture + "unmounted");
        QVERIFY(unmounted.open(QIODevice::ReadOnly));
        QVERIFY(ui.File("main", unmounted.readAll()));
        ui.Click("launch");
        QTRY_COMPARE_WITH_TIMEOUT(ui.window->property("status").toString(), "Homebrew exited", 15000);
        QVERIFY(ui.File("unexpected.nro"));
        ui.Click("launch");
        QTRY_COMPARE_WITH_TIMEOUT(ui.window->property("problem").toString(), "Invalid ExeFS layout", 15000);
        QVERIFY(QMetaObject::invokeMethod(ui.window, "selectFolder",
                                          Q_ARG(QUrl, ui.window->property("folder").toUrl()),
                                          Q_ARG(bool, false)));
        QTRY_VERIFY(!ui.window->property("scanning").toBool());
        QVERIFY(ui.Item("search")->isVisible());
        QVERIFY(!ui.Item("romfsAction")->isVisible());
        QCOMPARE(ui.Item("library")->property("count").toInt(), 1);
    }

    void RealGuestOverrides() {
        Preview ui;
        QVERIFY(ui.File("A.nro", Homebrew({kExit})));
        QVERIFY(ui.File("B.nro", Homebrew({kExit})));
        QVERIFY(ui.Open(false));
        QTRY_COMPARE(ui.Item("library")->property("count").toInt(), 2);
        auto* panel = ui.Item("preferences");
        auto* filter = ui.Item("settingsFilter");
        auto* value = ui.Item("value");
        ui.Click("globalSettings");
        QTRY_VERIFY(!panel->property("saving").toBool());
        filter->setProperty("text", "audio.volume");
        QTRY_COMPARE(value->property("text").toString(), "100");
        value->setProperty("text", "50");
        ui.Click("save");
        QTRY_COMPARE(panel->property("feedback").toString(), "Saved");
        filter->setProperty("text", "core.speed_limit");
        QTRY_COMPARE(value->property("text").toString(), "100");
        value->setProperty("text", "80");
        ui.Click("save");
        QTRY_VERIFY(!panel->property("saving").toBool());
        QTest::keyClick(ui.window, Qt::Key_Escape);
        ui.Click("gameSettings");
        QTRY_VERIFY(!panel->property("saving").toBool());
        filter->setProperty("text", "audio.volume");
        QTRY_COMPARE(value->property("text").toString(), "50");
        value->setProperty("text", "90");
        ui.Click("save");
        QTRY_COMPARE(panel->property("feedback").toString(), "Saved");
        QTest::keyClick(ui.window, Qt::Key_Escape);
        ui.Click("launch");
        QTRY_COMPARE_WITH_TIMEOUT(ui.Recorded("audio.volume"), "90", 15000);
        QVERIFY(ui.Recorded("core.speed_limit").isEmpty());
        ui.Item("search")->setProperty("text", "B");
        QTRY_COMPARE(ui.Item("library")->property("count").toInt(), 1);
        QTRY_VERIFY(ui.window->property("guestName").toString().isEmpty());
        ui.Click("launch");
        QTRY_COMPARE_WITH_TIMEOUT(ui.Recorded("audio.volume"), "50", 15000);
    }

    void GuestReadsMemoryOverride() {
        Preview ui;
        const auto require_over_four_gib =
            Homebrew({0x528000c1, 0x128fffc2, 0xd2800003, 0xd4000521, 0x35000060, 0xb6000041, kExit, kBreak});
        QVERIFY(ui.File("Memory.nro", require_over_four_gib));
        QVERIFY(ui.Open(false));
        QTRY_COMPARE(ui.Item("library")->property("count").toInt(), 1);
        ui.Click("launch");
        QTRY_COMPARE_WITH_TIMEOUT(ui.window->property("problem").toString(), "Guest breakpoint", 15000);
        ui.Click("gameSettings");
        auto* panel = ui.Item("preferences");
        QTRY_VERIFY(!panel->property("saving").toBool());
        ui.Item("settingsFilter")->setProperty("text", "core.memory");
        auto* choice = ui.Item("choice");
        QTRY_COMPARE(choice->property("currentText").toString(), "auto");
        choice->forceActiveFocus();
        QTest::keyClick(ui.window, Qt::Key_Down);
        QTest::keyClick(ui.window, Qt::Key_Down);
        QTRY_COMPARE(choice->property("currentText").toString(), "gib6");
        ui.Click("save");
        QTRY_COMPARE(panel->property("feedback").toString(), "Saved");
        QTest::keyClick(ui.window, Qt::Key_Escape);
        ui.Click("launch");
        QTRY_COMPARE_WITH_TIMEOUT(ui.Recorded("core.memory"), "\"gib6\"", 15000);
        QCOMPARE(ui.window->property("status").toString(), "Homebrew exited");
    }

    void NoSyntheticReport() {
        Preview ui;
        QTemporaryDir output;
        const auto path = output.filePath("report.jsonl");
        QVERIFY(ui.File("Amberlith.nro", Homebrew({kExit})));
        QVERIFY(ui.Open(false, {}, path));
        QTRY_COMPARE(ui.Item("library")->property("count").toInt(), 1);
        ui.Click("launch");
        QTRY_VERIFY_WITH_TIMEOUT(ui.window->property("problem").toString().contains("Amberlith"), 15000);
        QVERIFY(!QFile::exists(path));
        QFile existing(path);
        QVERIFY(existing.open(QIODevice::WriteOnly));
        QCOMPARE(existing.write("old"), 3);
        existing.close();
        ui.Click("launch");
        QTRY_VERIFY(ui.window->property("problem").toString().contains("new output file"));
        QVERIFY(existing.open(QIODevice::ReadOnly));
        QCOMPARE(existing.readAll(), QByteArray("old"));
    }
};

QTEST_MAIN(WindowTest)
#include "window.test.moc"
