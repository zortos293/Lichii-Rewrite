#include "base/unimplemented.hpp"

#include <catch2/catch_test_macros.hpp>

#include "base/log.hpp"

namespace {

int g_logged = 0;

void Count(lichii::LogLevel, std::string_view, std::string_view) {
    ++g_logged;
}

} // namespace

TEST_CASE("an unimplemented call is counted each time and logged once") {
    lichii::SetLogSink(Count);
    lichii::Unimplemented("nn::test::IService::Second");
    lichii::Unimplemented("nn::test::IService::First");
    lichii::Unimplemented("nn::test::IService::Second");
    lichii::SetLogSink(nullptr);

    CHECK(g_logged == 2);
    CHECK(lichii::UnimplementedCalls() == std::vector<lichii::UnimplementedCall>{
                                              {"nn::test::IService::First", 1},
                                              {"nn::test::IService::Second", 2},
                                          });
}
