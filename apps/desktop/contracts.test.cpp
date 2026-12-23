#include <QTest>

#include "session/message.hpp"
#include "settings/store.hpp"

using namespace lichii;

namespace {

struct Group {
    i32 value;
    std::string text;
    static constexpr std::tuple kSettings{
        settings::Bind(&Group::value,
                       {"test.value", 7, 0, 10, settings::Scope::Global, settings::Apply::Now}),
        settings::Bind(&Group::text, {"test.text", "initial", settings::Scope::Global, settings::Apply::Now}),
    };
};

} // namespace

class ContractsTest : public QObject {
    Q_OBJECT

private slots:
    void MessageRoundTrip() {
        const session::ToFrontend message =
            session::AppletRequest{3, session::ErrorRequest{"2002-0001", "text", ""}};
        const auto bytes = session::Encode(message);
        QVERIFY(bytes.has_value());
        QVERIFY(session::DecodeToFrontend(*bytes) == message);
    }

    void SettingsStartAsDeclared() {
        const settings::SettingValues<Group> values;
        QCOMPARE(values.Get<Group>().value, 7);
        QCOMPARE(QString::fromStdString(values.Get<Group>().text), "initial");
    }

    void WorkerSettingsNeedNoFiles() {
        using namespace settings;
        Store store;
        QCOMPARE(store.Values().Get<Audio>().volume, 100);
        QVERIFY(store.Set(Source::CommandLine, "audio.volume", "90"));
        QVERIFY(!store.Set(Source::CommandLine, "audio.volume", "201"));
        QCOMPARE(store.Values().Get<Audio>().volume, 90);
        QVERIFY(!store.Save(Source::Global));
        QVERIFY(!store.Save(Source::Game));
    }
};

QTEST_APPLESS_MAIN(ContractsTest)
#include "contracts.test.moc"
