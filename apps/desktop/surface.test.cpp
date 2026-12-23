#include <QFile>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QScreen>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

class SurfaceTest : public QObject {
    Q_OBJECT

private slots:
    static void initMain() { QQuickWindow::setGraphicsApi(QSGRendererInterface::Software); }

    void PresentAfterRomFsReads() {
        QStandardPaths::setTestModeEnabled(true);
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        const auto fixture = QCoreApplication::applicationDirPath() + "/fixture/";
        for (const auto& name : {"main.npdm", "rtld", "subsdk3"}) {
            QVERIFY(QFile::copy(fixture + name, folder.filePath(name)));
        }
        QVERIFY(QFile::copy(fixture + "present", folder.filePath("main")));
        QQmlApplicationEngine engine;
        engine.setInitialProperties({{"folder", QUrl::fromLocalFile(folder.path())},
                                     {"exefs", true},
                                     {"romfs", QUrl::fromLocalFile(fixture + "plain data.romfs")}});
        engine.loadFromModule("Lichii.Desktop", "Main");
        auto* library = qobject_cast<QQuickWindow*>(engine.rootObjects().value(0));
        QVERIFY(library && QTest::qWaitForWindowExposed(library));
        auto* display = library->findChild<QWindow*>("display");
        QVERIFY(display && !display->isVisible());
        QTRY_VERIFY(!library->property("scanning").toBool());
        QVERIFY(QMetaObject::invokeMethod(library, "launch"));
        QVERIFY(QTest::qWaitForWindowExposed(display));
        QTRY_COMPARE_WITH_TIMEOUT(library->property("phase").toString(), "running", 15000);
        const auto center = display->mapToGlobal(QPoint(display->width() / 2, display->height() / 2));
        QTRY_COMPARE_WITH_TIMEOUT(
            display->screen()->grabWindow(0, center.x(), center.y(), 1, 1).toImage().pixelColor(0, 0),
            QColor(Qt::red), 15000);
        QVERIFY(!display->close());
        QTRY_COMPARE(library->property("status").toString(), "Homebrew stopped");
        QVERIFY(!display->isVisible());
    }

    void PresentStopAndRelaunch() {
        QStandardPaths::setTestModeEnabled(true);
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        const auto path = folder.filePath("Present.nro");
        QVERIFY(QFile::copy("window.nro", path));

        QQmlApplicationEngine engine;
        engine.setInitialProperties({{"folder", QUrl::fromLocalFile(folder.path())}});
        engine.loadFromModule("Lichii.Desktop", "Main");
        auto* library = qobject_cast<QQuickWindow*>(engine.rootObjects().value(0));
        QVERIFY(library && QTest::qWaitForWindowExposed(library));
        auto* display = library->findChild<QWindow*>("display");
        QVERIFY(display && !display->isVisible());
        QTRY_VERIFY(!library->property("scanning").toBool());
        const auto pixel = [](QWindow* window, QPoint local) {
            const auto point = window->mapToGlobal(local);
            return window->screen()->grabWindow(0, point.x(), point.y(), 1, 1).toImage().pixelColor(0, 0);
        };
        constexpr char wait_before_nvn = 5;
        constexpr char hold_red = 4;
        QFile guest(path);
        for (char mode : {wait_before_nvn, hold_red, wait_before_nvn}) {
            QVERIFY(guest.open(QIODevice::ReadWrite));
            QVERIFY(guest.seek(0x1fffc));
            QVERIFY(guest.putChar(mode));
            guest.close();
            QVERIFY(QMetaObject::invokeMethod(library, "launch"));
            QVERIFY(QTest::qWaitForWindowExposed(display));
            QTRY_COMPARE(library->property("phase").toString(), "running");
            const auto center = QPoint(display->width() / 2, display->height() / 2);
            const QColor expected = mode == hold_red ? Qt::red : Qt::black;
            QTRY_COMPARE_WITH_TIMEOUT(pixel(display, center), expected, 15000);

            QVERIFY(!display->close());
            QTRY_COMPARE(library->property("status").toString(), "Homebrew stopped");
            QVERIFY(!display->isVisible());
            QVERIFY(library->isExposed());
            QTRY_COMPARE(pixel(library, {1, 1}), QColor("#17171c"));
        }

        QVERIFY(guest.remove());
        QVERIFY(QFile::copy("window.nro", path));
        QVERIFY(QMetaObject::invokeMethod(library, "launch"));
        QTRY_COMPARE_WITH_TIMEOUT(library->property("status").toString(), "Homebrew exited", 15000);
        QVERIFY(!display->isVisible());
    }
};

QTEST_MAIN(SurfaceTest)
#include "surface.test.moc"
