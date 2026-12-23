#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace lichii::session::headless {

class Journal {
public:
    bool Resume(std::string_view mode, std::string_view journal, std::string_view report);
    bool Finished(std::string_view journal, std::string_view report) const;

private:
    std::string previous_;
    std::vector<std::string> crashes_;
};

} // namespace lichii::session::headless
