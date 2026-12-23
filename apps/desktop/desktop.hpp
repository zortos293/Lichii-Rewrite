#pragma once

#include <QObject>
#include <QThread>
#include <QUrl>
#include <QVariant>
#include <QtQml/qqmlregistration.h>

namespace lichii::desktop {

class Desktop : public QObject {
    Q_OBJECT
    QML_ELEMENT

public:
    Desktop();
    ~Desktop() override;

Q_SIGNALS:
    void scan(QUrl folder);
    void configure(QString path, QString key, QString input, bool reset);
    void start(QString path, QString fault);
    void stop();

    void scanned(QVariantList games, QString error);
    void configured(QVariantList rows, QString error);
    void running();
    void finished(QString error, QVariantMap recorded);

private:
    QThread thread_;
};

} // namespace lichii::desktop
