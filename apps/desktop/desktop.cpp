#include "apps/desktop/desktop.hpp"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QDir>
#include <QGuiApplication>
#include <QLocale>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QTimer>

#include "session/desktop.hpp"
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
    return {{"key", Text(entry.key)},
            {"group", Text(entry.Group())},
            {"name", Text(entry.Name()).replace('_', ' ')},
            {"source", source},
            {"resettable", current.source == layer},
            {"supported", homebrew::Supports(entry.key)},
            {"value", Format(current.value)},
            {"initial", Format(entry.initial)},
            {"choices", choices},
            {"range",
             entry.range ? QString("%1 to %2").arg(entry.range->low).arg(entry.range->high) : QString{}}};
}

QString FailureMessage(Exit exit) {
    switch (exit.reason) {
    case Reason::Hung:
        return "The worker stopped responding and was closed.";
    case Reason::Exited:
        return QString("The worker exited unexpectedly (code %1).").arg(exit.code);
    case Reason::Signal:
        return QString("The worker crashed (signal %1).").arg(exit.code);
    case Reason::VersionMismatch:
        return "The worker and desktop versions differ.";
    case Reason::ProtocolError:
        return "The worker sent an invalid message.";
    case Reason::LaunchFailed:
        return "Could not launch lichii-run. Check your installation.";
    case Reason::Normal:
        return {};
    }
    std::unreachable();
}

bool Publish(const QString& path, const QByteArray& report) {
    QTemporaryFile file(path + ".XXXXXX");
    if (!file.open() || file.write(report) != report.size() || !file.flush() || !file.rename(path)) {
        return false;
    }
    file.setAutoRemove(false);
    return true;
}

SetSurface InitialSurface(QWindow* display) {
    if (!display || QGuiApplication::platformName() != "xcb") {
        return {LX_SURFACE_OWN_WINDOW, 1280, 720, 1, 0};
    }
    display->show();
    const auto scale = display->devicePixelRatio();
    const auto size = display->size() * scale;
    return {LX_SURFACE_X11, static_cast<u32>(size.width()), static_cast<u32>(size.height()),
            static_cast<f32>(scale), display->winId()};
}

class Worker : public QObject {
    Q_OBJECT

public:
    Worker() {
        connect(poll_, &QTimer::timeout, this, [this] {
            if (client_->Poll()) {
                Finish();
            } else if (deadline_.hasExpired()) {
                error_ = pending_ ? "The worker did not confirm a real guest." : "Amberlith timed out.";
                Finish();
            }
        });
    }

    void Scan(QUrl folder, bool fake, bool exefs, QUrl romfs) {
        fake_ = fake;
        exefs_ = exefs;
        romfs_ = romfs.toLocalFile();
        if (exefs) {
            const auto path = folder.toLocalFile();
            if (fake || path.isEmpty() || (!romfs.isEmpty() && romfs_.isEmpty())) {
                Q_EMIT Scanned({}, "Choose a local ExeFS directory and an optional local RomFS file.");
                return;
            }
            Q_EMIT Scanned(
                {QVariantMap{{"name", QDir(path).dirName()}, {"art", 0}, {"path", path}, {"romfs", romfs_}}},
                {});
            return;
        }
        if (!romfs.isEmpty()) {
            Q_EMIT Scanned({}, "RomFS requires an ExeFS directory.");
            return;
        }
        if (folder.isEmpty() && !fake) {
            Q_EMIT Scanned({}, {});
            return;
        }
        if (folder.isEmpty()) {
            folder = QUrl::fromLocalFile(QCoreApplication::applicationDirPath() + "/samples");
        }
        const QDir dir(folder.toLocalFile());
        if (!folder.isLocalFile() || !dir.isReadable()) {
            Q_EMIT Scanned({}, "Cannot read this folder.");
            return;
        }
        QVariantList games;
        const QStringList filters{fake ? "*.bin" : "*.nro"};
        for (const auto& file : dir.entryInfoList(filters, QDir::Files, QDir::Name | QDir::IgnoreCase)) {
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

    void Start(QString path, QString fault, QString report, SetSurface surface) {
        if (!report.isEmpty() && (fake_ || exefs_ || QFileInfo::exists(report))) {
            Q_EMIT Finished("Amberlith needs a real worker and a new output file.", {});
            return;
        }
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
        fault_ = std::move(fault);
        report_path_ = std::move(report);
        pending_.emplace(Boot{path.toStdString(), 0, {}}, std::move(*store));
        deadline_ = QDeadlineTimer(5000);
        poll_->start(50);
        if (report_path_.isEmpty() && !Send(surface)) {
            return;
        }
        if (fake_) {
            BootPending();
        } else {
            Send(DebugRequest{homebrew::kSelect, exefs_ ? homebrew::kDesktopExeFs : homebrew::kDesktop});
        }
    }

    void Stop() {
        if (client_ && !stopping_) {
            stopping_ = true;
            if (pending_) {
                Finish();
            } else {
                Send(session::Stop{});
            }
        }
    }

Q_SIGNALS:
    void Scanned(QVariantList games, QString error);
    void Configured(QVariantList rows, QString error);
    void Running();
    void Metadata(QString title, QString build);
    void Resuming(int launch);
    void Finished(QString error, QVariantMap recorded);

private:
    struct Pending {
        Boot boot;
        Store store;
    };

    void BootPending() {
        auto launch = std::exchange(pending_, {});
        deadline_ = QDeadlineTimer(QDeadlineTimer::Forever);
        if (!romfs_.isEmpty()) {
            const auto path = romfs_.toUtf8().toHex().toStdString();
            if (!Send(DebugRequest{homebrew::kRomFs, homebrew::kRomFsPrefix + path + "\"}"})) {
                return;
            }
        }
        if (!report_path_.isEmpty()) {
            deadline_ = QDeadlineTimer(15 * 60 * 1000);
            const auto mode = QByteArray("quick notime cpu fs kernel service\n").toHex().toStdString();
            if (!Send(DebugRequest{homebrew::kCard, homebrew::kModePrefix + mode + "\"}"})) {
                return;
            }
        }
        for (const auto& entry : Descriptions()) {
            if (!fake_ && !homebrew::Supports(entry.key)) {
                continue;
            }
            auto resolved = launch->store.Inspect(entry.key);
            if (resolved->source != Source::Default &&
                !Send(SetSetting{std::string(entry.key), ToToml(resolved->value)})) {
                return;
            }
        }
        Send(launch->boot);
    }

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
        if (pending_) {
            const auto* reply = std::get_if<DebugReply>(&event);
            if (!reply || reply->id != homebrew::kSelect || reply->json != homebrew::kReal ||
                !reply->attachment.empty()) {
                error_ = "The worker did not confirm a real guest.";
                Finish();
                return;
            }
            BootPending();
        } else if (const auto* request = std::get_if<AppletRequest>(&event); request && !stopping_) {
            Send(AppletAnswer{request->id, AppletCancelled{}});
        } else if (fake_ && std::holds_alternative<FrameStats>(event) && !playing_ && !stopping_) {
            playing_ = true;
            Q_EMIT Running();
            if (!fault_.isEmpty()) {
                Send(DebugRequest{1, fault_ == "crash" ? R"({"method":"fake.crash"})"
                                                       : R"({"method":"fake.hang"})"});
            }
        } else if (const auto* fatal = std::get_if<Fatal>(&event)) {
            error_ = Text(fatal->message);
        } else if (const auto* snapshot = std::get_if<SessionSnapshot>(&event)) {
            if (!fake_ && !snapshot->build_ids.empty()) {
                Q_EMIT Metadata(snapshot->title_name == "Homebrew" ? QString{} : Text(snapshot->title_name),
                                Text(snapshot->build_ids.front()));
            }
            for (const auto& [key, value] : snapshot->settings) {
                recorded_.insert(Text(key), Text(value));
            }
        } else if (const auto* reply = std::get_if<DebugReply>(&event); reply && !report_path_.isEmpty()) {
            if (reply->id == homebrew::kCard && reply->json == homebrew::kRelaunch && report_.isEmpty()) {
                Q_EMIT Resuming(++launch_);
            } else if (reply->id == homebrew::kCard && reply->json == homebrew::kReport &&
                       report_.isEmpty() && !reply->attachment.empty()) {
                report_ = QByteArray(reinterpret_cast<const char*>(reply->attachment.data()),
                                     static_cast<qsizetype>(reply->attachment.size()));
            } else {
                error_ = "Unexpected Amberlith response.";
                Finish();
            }
        } else if (const auto* state = std::get_if<State>(&event)) {
            if (state->state == SessionState::Running && !fake_ && !stopping_) {
                playing_ = true;
                Q_EMIT Running();
            } else if (state->state == SessionState::Ended) {
                Finish();
            }
        }
    }

    bool Send(const ToEmulator& message) {
        const auto bytes = Encode(message);
        const auto status = bytes ? client_->Send(*bytes) : LX_BAD_MESSAGE;
        if (status == LX_OK || (status == LX_REFUSED && std::holds_alternative<session::Stop>(message))) {
            return true;
        }
        error_ =
            pending_ ? "This worker does not support real desktop boot." : "The worker refused a request.";
        Finish();
        return false;
    }

    void Finish() {
        const auto exit = client_->Close();
        client_.reset();
        ++generation_;
        poll_->stop();
        if (exit.reason != Reason::Normal) {
            error_ = FailureMessage(exit);
        } else if (!stopping_ && error_.isEmpty() && !report_path_.isEmpty()) {
            if (report_.isEmpty()) {
                error_ = "Amberlith did not produce a complete report.";
            } else if (!Publish(report_path_, report_)) {
                error_ = "Could not save the Amberlith report.";
            }
        }
        pending_.reset();
        report_.clear();
        launch_ = 1;
        playing_ = stopping_ = false;
        Q_EMIT Finished(std::exchange(error_, {}), std::exchange(recorded_, {}));
    }

    QTimer* poll_ = new QTimer(this);
    QDeadlineTimer deadline_;
    std::optional<Pending> pending_;
    bool fake_{};
    bool exefs_{};
    QString romfs_;
    QString report_path_;
    QByteArray report_;
    int launch_ = 1;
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
    connect(this, &Desktop::start, this,
            [worker](QString path, QString fault, QString report, QWindow* display) {
                QMetaObject::invokeMethod(worker, &Worker::Start, Qt::QueuedConnection, std::move(path),
                                          std::move(fault), std::move(report), InitialSurface(display));
            });
    connect(this, &Desktop::stop, worker, &Worker::Stop);
    connect(worker, &Worker::Scanned, this, &Desktop::scanned);
    connect(worker, &Worker::Configured, this, &Desktop::configured);
    connect(worker, &Worker::Running, this, &Desktop::running);
    connect(worker, &Worker::Metadata, this, &Desktop::metadata);
    connect(worker, &Worker::Resuming, this, &Desktop::resuming);
    connect(worker, &Worker::Finished, this, &Desktop::finished);
    thread_.start();
}

Desktop::~Desktop() {
    thread_.quit();
    thread_.wait();
}

} // namespace lichii::desktop

#include "desktop.moc"
