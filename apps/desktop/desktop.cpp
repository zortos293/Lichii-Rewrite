#include "apps/desktop/desktop.hpp"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QLocale>
#include <QStandardPaths>
#include <QTimer>

#include "session/message.hpp"
#include "session/transport/launcher.hpp"
#include "settings/store.hpp"

namespace lichii::desktop {
namespace {

using namespace session;
using namespace settings;

QString Text(std::string_view value) {
    return QString::fromUtf8(QByteArrayView{value});
}

QString Format(const Value& value) {
    if (const auto* string = std::get_if<std::string>(&value)) {
        return Text(*string);
    }
    return Text(ToToml(value));
}

QString Problem(const Error& error) {
    if (error.failure == Failure::Write) {
        return "Could not save settings. Check folder permissions.";
    }
    const auto file = error.source == Source::Game ? "game settings" : "settings.toml";
    return error.key.empty() ? QString("Could not read %1.").arg(file)
                             : QString("Check %1 in %2.").arg(Text(error.key), file);
}

auto Load(const QString& path) {
    const QDir root(QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation));
    std::optional<u64> game;
    if (!path.isEmpty()) {
        const auto digest = QCryptographicHash::hash(path.toUtf8(), QCryptographicHash::Sha256);
        game = digest.first(8).toHex().toULongLong(nullptr, 16);
    }
    return Store::Load(QFileInfo(root, "desktop-preview").filesystemFilePath(), game);
}

QString Edit(Store& store, Source source, const std::string& key, const QString& input, bool reset) {
    const auto entry = store.Inspect(key);
    if (!entry) {
        return "Unknown setting.";
    }
    if (reset) {
        if (!store.Reset(source, key)) {
            return "Cannot reset this setting.";
        }
    } else {
        Value value = input.toStdString();
        if (std::holds_alternative<i64>(entry->value)) {
            bool valid = false;
            value = static_cast<i64>(input.toLongLong(&valid));
            if (!valid) {
                return "Enter a whole number in the allowed range.";
            }
        } else if (std::holds_alternative<bool>(entry->value)) {
            value = input == "true";
        }
        if (!store.Set(source, key, ToToml(value))) {
            return "Choose a value in the allowed range.";
        }
    }
    if (const auto saved = store.Save(source); !saved) {
        return Problem(saved.error());
    }
    return {};
}

QVariantMap Describe(const Description& entry, const Resolved& current, Source layer) {
    QStringList choices;
    for (const auto choice : entry.choices) {
        choices.append(Text(choice));
    }
    if (std::holds_alternative<bool>(entry.initial)) {
        choices = {"true", "false"};
    }
    const QString source = current.source == Source::Game     ? "Game override"
                           : current.source == Source::Global ? "Global"
                                                              : "Default";
    const QString timing = entry.apply == Apply::Now        ? "Immediately"
                           : entry.apply == Apply::NextGame ? "Next launch"
                                                            : "After restart";
    return {{"key", Text(entry.key)},
            {"group", Text(entry.Group())},
            {"name", Text(entry.Name()).replace('_', ' ')},
            {"source", source},
            {"resettable", current.source == layer},
            {"timing", timing},
            {"value", Format(current.value)},
            {"initial", Format(entry.initial)},
            {"choices", choices},
            {"range",
             entry.range ? QString("%1 to %2").arg(entry.range->low).arg(entry.range->high) : QString{}}};
}

QString FailureMessage(Exit exit) {
    switch (exit.reason) {
    case Reason::Hung:
        return "The test core stopped responding and was closed.";
    case Reason::Exited:
        return QString("The test core exited unexpectedly (code %1).").arg(exit.code);
    case Reason::Signal:
        return QString("The test core crashed (signal %1).").arg(exit.code);
    case Reason::VersionMismatch:
        return "The test core and desktop versions differ.";
    case Reason::ProtocolError:
        return "The test core sent an invalid message.";
    case Reason::LaunchFailed:
        return "Could not launch lichii-run. Check your installation.";
    case Reason::Normal:
        return {};
    }
    std::unreachable();
}

class Worker : public QObject {
    Q_OBJECT

public:
    Worker() {
        connect(poll_, &QTimer::timeout, this, [this] {
            if (client_->Poll()) {
                Finish();
            }
        });
    }

    void Scan(QUrl folder) {
        if (folder.isEmpty()) {
            folder = QUrl::fromLocalFile(QCoreApplication::applicationDirPath() + "/samples");
        }
        const QDir dir(folder.toLocalFile());
        if (!folder.isLocalFile() || !dir.isReadable()) {
            Q_EMIT Scanned({}, "Cannot read this folder.");
            return;
        }
        QVariantList games;
        for (const auto& file : dir.entryInfoList({"*.bin"}, QDir::Files, QDir::Name | QDir::IgnoreCase)) {
            games.append(QVariantMap{{"name", file.completeBaseName()},
                                     {"art", games.size()},
                                     {"path", file.absoluteFilePath()},
                                     {"size", QLocale().formattedDataSize(file.size())}});
        }
        Q_EMIT Scanned(games, {});
    }

    void Configure(QString path, QString key, QString input, bool reset) {
        auto store = Load(path);
        if (!store) {
            Q_EMIT Configured({}, Problem(store.error()));
            return;
        }
        const auto source = path.isEmpty() ? Source::Global : Source::Game;
        if (!key.isEmpty()) {
            auto error = Edit(*store, source, key.toStdString(), input, reset);
            if (!error.isEmpty()) {
                Q_EMIT Configured({}, error);
                return;
            }
        }
        QVariantList rows;
        for (const auto& entry : Descriptions()) {
            if (source == Source::Global || entry.scope == Scope::PerGame) {
                rows.append(Describe(entry, *store->Inspect(entry.key), source));
            }
        }
        Q_EMIT Configured(rows, {});
    }

    void Start(QString path, QString fault) {
        auto store = Load(path);
        if (!store) {
            Q_EMIT Finished(Problem(store.error()), {});
            return;
        }
        auto program = CurrentProgram();
        if (!program.is_absolute()) {
            Q_EMIT Finished(FailureMessage({Reason::LaunchFailed}), {});
            return;
        }
        program.replace_filename("lichii-run" + program.extension().string());
        std::error_code ec;
        if (!std::filesystem::exists(program, ec)) {
            program = program.parent_path().parent_path() / "run" / program.filename();
        }
        auto launched = Launch(program, {LX_API_VERSION, this, Receive});
        if (!launched) {
            Q_EMIT Finished(FailureMessage(launched.error()), {});
            return;
        }
        client_ = std::move(*launched);
        fault_ = fault;
        poll_->start(50);
        if (!Send(SetSurface{LX_SURFACE_OWN_WINDOW, 1280, 720, 1, 0})) {
            return;
        }
        for (const auto& entry : Descriptions()) {
            auto resolved = store->Inspect(entry.key);
            if (resolved->source != Source::Default &&
                !Send(SetSetting{std::string(entry.key), ToToml(resolved->value)})) {
                return;
            }
        }
        Send(Boot{path.toStdString(), 0, {}});
    }

    void Stop() {
        if (client_ && !stopping_) {
            stopping_ = true;
            Send(session::Stop{});
        }
    }

Q_SIGNALS:
    void Scanned(QVariantList games, QString error);
    void Configured(QVariantList rows, QString error);
    void Running();
    void Finished(QString error, QVariantMap recorded);

private:
    static void Receive(void* user, const u8* data, size_t size) {
        auto* self = static_cast<Worker*>(user);
        auto message = DecodeToFrontend({data, size});
        QMetaObject::invokeMethod(
            self,
            [self, generation = self->generation_, event = std::move(*message)] {
                if (generation == self->generation_) {
                    self->Handle(event);
                }
            },
            Qt::QueuedConnection);
    }

    void Handle(const ToFrontend& event) {
        if (const auto* request = std::get_if<AppletRequest>(&event); request && !stopping_) {
            Send(AppletAnswer{request->id, AppletCancelled{}});
        } else if (std::holds_alternative<FrameStats>(event) && !playing_ && !stopping_) {
            playing_ = true;
            Q_EMIT Running();
            if (!fault_.isEmpty()) {
                Send(DebugRequest{1, fault_ == "crash" ? R"({"method":"fake.crash"})"
                                                       : R"({"method":"fake.hang"})"});
            }
        } else if (const auto* fatal = std::get_if<Fatal>(&event)) {
            error_ = Text(fatal->message);
        } else if (const auto* snapshot = std::get_if<SessionSnapshot>(&event)) {
            for (const auto& [key, value] : snapshot->settings) {
                recorded_.insert(Text(key), Text(value));
            }
        } else if (const auto* state = std::get_if<State>(&event);
                   state && state->state == SessionState::Ended) {
            Finish();
        }
    }

    bool Send(const ToEmulator& message) {
        const auto bytes = Encode(message);
        if (bytes && client_->Send(*bytes) == LX_OK) {
            return true;
        }
        error_ = "The test core refused a request.";
        Finish();
        return false;
    }

    void Finish() {
        const auto exit = client_->Close();
        client_.reset();
        ++generation_;
        poll_->stop();
        playing_ = stopping_ = false;
        if (exit.reason != Reason::Normal) {
            error_ = FailureMessage(exit);
        }
        Q_EMIT Finished(std::exchange(error_, {}), std::exchange(recorded_, {}));
    }

    QTimer* poll_ = new QTimer(this);
    u64 generation_{};
    bool playing_{};
    bool stopping_{};
    QString fault_;
    QString error_;
    QVariantMap recorded_;
    std::unique_ptr<Client> client_;
};

} // namespace

Desktop::Desktop() {
    auto* worker = new Worker;
    worker->moveToThread(&thread_);
    connect(&thread_, &QThread::finished, worker, &QObject::deleteLater);
    connect(this, &Desktop::scan, worker, &Worker::Scan);
    connect(this, &Desktop::configure, worker, &Worker::Configure);
    connect(this, &Desktop::start, worker, &Worker::Start);
    connect(this, &Desktop::stop, worker, &Worker::Stop);
    connect(worker, &Worker::Scanned, this, &Desktop::scanned);
    connect(worker, &Worker::Configured, this, &Desktop::configured);
    connect(worker, &Worker::Running, this, &Desktop::running);
    connect(worker, &Worker::Finished, this, &Desktop::finished);
    thread_.start();
}

Desktop::~Desktop() {
    thread_.quit();
    thread_.wait();
}

} // namespace lichii::desktop

#include "desktop.moc"
