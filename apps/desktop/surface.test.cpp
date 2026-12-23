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

    void PresentStopAndRelaunch() {
        QStandardPaths::setTestModeEnabled(true);
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        const auto path = folder.filePath("Present.nro");
        QVERIFY(QFile::copy("window.nro", path));
        QFile guest(path);
        QVERIFY(guest.open(QIODevice::ReadWrite));
        QVERIFY(guest.seek(0x1fffc));
        QVERIFY(guest.putChar(4));
        guest.close();

        QQmlApplicationEngine engine;
        engine.setInitialProperties({{"folder", QUrl::fromLocalFile(folder.path())}});
        engine.loadFromModule("Lichii.Desktop", "Main");
        auto* library = qobject_cast<QQuickWindow*>(engine.rootObjects().value(0));
        QVERIFY(library && QTest::qWaitForWindowExposed(library));
        auto* display = library->findChild<QWindow*>("display");
        QVERIFY(display && !display->isVisible());
        QTRY_VERIFY(!library->property("scanning").toBool());
        QVERIFY(QMetaObject::invokeMethod(library, "launch"));
        QVERIFY(QTest::qWaitForWindowExposed(display));
        QTRY_COMPARE(library->property("phase").toString(), "running");
        const auto center = display->mapToGlobal(QPoint(display->width() / 2, display->height() / 2));
        QTRY_COMPARE_WITH_TIMEOUT(
            display->screen()->grabWindow(0, center.x(), center.y(), 1, 1).toImage().pixelColor(0, 0),
            QColor(Qt::red), 15000);

        QVERIFY(!display->close());
        QTRY_COMPARE(library->property("status").toString(), "Homebrew stopped");
        QVERIFY(!display->isVisible());
        QVERIFY(library->isExposed());

        QVERIFY(guest.remove());
        QVERIFY(QFile::copy("window.nro", path));
        QVERIFY(QMetaObject::invokeMethod(library, "launch"));
        QTRY_COMPARE_WITH_TIMEOUT(library->property("status").toString(), "Homebrew exited", 15000);
        QVERIFY(!display->isVisible());
    }
};

QTEST_MAIN(SurfaceTest)
#include "surface.test.moc"
