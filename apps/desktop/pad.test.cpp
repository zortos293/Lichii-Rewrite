#include <QDir>
#include <QFile>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QScreen>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

class PadTest : public QObject {
    Q_OBJECT

private slots:
    static void initMain() { QQuickWindow::setGraphicsApi(QSGRendererInterface::Software); }

    void GuestSelectsColor() {
        QStandardPaths::setTestModeEnabled(true);
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        const auto path = folder.filePath("Pad.nro");
        QVERIFY(QFile::copy("window.nro", path));
        QFile guest(path);
        QVERIFY(guest.open(QIODevice::ReadWrite));
        QVERIFY(guest.seek(0x1fffc));
        constexpr char pad_mode = 6;
        QVERIFY(guest.putChar(pad_mode));
        guest.close();

        const auto restore = qScopeGuard([cwd = QDir::currentPath()] { QDir::setCurrent(cwd); });
        QVERIFY(QDir::setCurrent(folder.path()));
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

        const auto capture = [display] {
            const auto origin = display->mapToGlobal(QPoint{});
            return display->screen()
                ->grabWindow(0, origin.x(), origin.y(), display->width(), display->height())
                .toImage()
                .convertToFormat(QImage::Format_RGB32);
        };
        QImage expected(1280, 720, QImage::Format_RGB32);
        expected.fill(Qt::magenta);
        QTRY_COMPARE_WITH_TIMEOUT(capture(), expected, 15000);
        QFile east("east"), south("south");
        QVERIFY(east.open(QIODevice::WriteOnly));
        expected.fill(Qt::white);
        QTRY_COMPARE(capture(), expected);
        QVERIFY(east.remove());
        expected.fill(Qt::magenta);
        QTRY_COMPARE(capture(), expected);
        QVERIFY(south.open(QIODevice::WriteOnly));
        expected.fill(Qt::red);
        QTRY_COMPARE(capture(), expected);
        QVERIFY(east.open(QIODevice::WriteOnly));
        expected.fill(Qt::yellow);
        QTRY_COMPARE(capture(), expected);
        QVERIFY(east.remove());
        expected.fill(Qt::red);
        QTRY_COMPARE(capture(), expected);
        QVERIFY(south.remove());
        expected.fill(Qt::magenta);
        QTRY_COMPARE(capture(), expected);
        QVERIFY(!display->close());
        QTRY_COMPARE(library->property("status").toString(), "Homebrew stopped");
        QVERIFY(!display->isVisible());
    }
};

QTEST_MAIN(PadTest)
#include "pad.test.moc"
