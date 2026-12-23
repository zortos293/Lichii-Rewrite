#include <filesystem>
#include <span>
#include <vector>

namespace lichii::session {
int Main(std::span<char*> args);
}

int wmain(int argc, wchar_t** argv) {
    std::vector<std::string> storage;
    for (int i = 1; i < argc; ++i) {
        const auto value = std::filesystem::path{argv[i]}.u8string();
        storage.emplace_back(value.begin(), value.end());
    }
    std::vector<char*> args;
    for (auto& value : storage) {
        args.push_back(value.data());
    }
    return lichii::session::Main(args);
}
