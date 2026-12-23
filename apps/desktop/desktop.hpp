#pragma once

#include <QObject>
#include <QThread>
#include <QUrl>
#include <QVariant>
#include <QWindow>
#include <QtQml/qqmlregistration.h>

namespace lichii::desktop {

class Desktop : public QObject {
    Q_OBJECT
    QML_ELEMENT

public:
    Desktop();
    ~Desktop() override;

Q_SIGNALS:
    void scan(QUrl folder, bool fake, bool exefs, QUrl romfs);
    void configure(QString path, QString key, QString input, bool reset);
    void start(QString path, QString fault, QString report, QWindow* display);
    void stop();

    void scanned(QVariantList games, QString error);
    void configured(QVariantList rows, QString error);
    void running();
    void metadata(QString title, QString build);
    void resuming(int launch);
    void finished(QString error, QVariantMap recorded);

private:
    QThread thread_;
};

} // namespace lichii::desktop
