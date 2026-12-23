#include "os/fs/vfs/volume.hpp"

#include <iostream>

namespace lichii::os::fs::vfs {
namespace {

void Pause(std::string_view step) {
    std::cout << step << std::endl;
    std::cin.get();
}

bool Run(const std::filesystem::path& root, std::string_view action, u8 generation) {
    const auto volume = Volume::Save(root, 42, {7});
    if (!volume) {
        return false;
    }
    for (const auto path : {"/first", "/second"}) {
        const std::vector<u8> expected(40000, generation++);
        if (action == "seed" && !volume->Create(path, Kind::File, 40000).Ok()) {
            return false;
        }
        auto file = volume->Open(path, 3);
        if (!file) {
            return false;
        }
        if (action == "read") {
            i64 count = 0;
            std::vector<u8> actual(expected.size());
            if (!(*file)->Read(0, actual, count).Ok() || count != 40000 || actual != expected) {
                return false;
            }
        } else if (!(*file)->Write(0, expected).Ok()) {
            return false;
        }
    }
    if (action == "pause") {
        return volume->Commit(Pause).Ok();
    }
    return action == "read" || volume->Commit().Ok();
}

} // namespace
} // namespace lichii::os::fs::vfs

int main(int argc, char** argv) {
    return argc == 4 && lichii::os::fs::vfs::Run(argv[1], argv[2], static_cast<lichii::u8>(argv[3][0])) ? 0
                                                                                                        : 1;
}
