#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QTest>

class WindowTest : public QObject {
    Q_OBJECT

private slots:
    static void initMain() {
        QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
    }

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
};

QTEST_MAIN(WindowTest)
#include "window.test.moc"
