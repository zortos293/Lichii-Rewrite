#include "session/transport/pipe.hpp"

using namespace lichii;
using namespace lichii::session;

namespace {

#include "programs.inc"

}

int main(int argc, char** argv) {
    auto control = Inherited(std::span{argv, static_cast<size_t>(argc)}.subspan(2));
    const LxHost host{LX_API_VERSION, nullptr, [](void*, const u8*, size_t) {}};
    auto client = Launch(kRunner, host);
    if (!control || !client) {
        return 1;
    }
    const auto hang = Encode(ToEmulator{DebugRequest{1, R"({"method":"fake.hang"})"}});
    if ((*client)->Send(*hang) != LX_OK || !control->output.WriteWord((*client)->Pid())) {
        return 1;
    }
    control->input.ReadWord();
    return 0;
}
