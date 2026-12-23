#include <span>

namespace lichii::session {
int Main(std::span<char*> args);
}

int main(int argc, char** argv) {
    return lichii::session::Main(std::span{argv, static_cast<std::size_t>(argc)}.subspan(1));
}
