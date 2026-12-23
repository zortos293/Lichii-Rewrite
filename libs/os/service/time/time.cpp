// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
// Snapshot arithmetic: Lichii src/core/hle/service/psc/time/static.cpp at
// 594633570716b0b4fe34a395952b26990382266e.
#include "os/service/time/register.hpp"

#include <bit>

#include "os/kernel/kernel.results.hpp"
#include "os/kernel/memory/memory.hpp"
#include "os/service/time/time.results.hpp"
#include "os/service/time/time.swipc.hpp"

namespace lichii::os::service::time {
namespace {

using namespace std::chrono;
using namespace nn::timesrv::detail::service;
using namespace nn::time;
using namespace result::time;
using ipc::InBuffer;
using ipc::OutBuffer;
using nn::time::sf::CalendarAdditionalInfo;
using nn::time::sf::ClockSnapshot;

constexpr LocationName kUtc{{'U', 'T', 'C'}};
constexpr TimeZoneRule kRule = [] {
    TimeZoneRule rule{};
    // Tz::Rule: no transitions, one zero-offset type, four bytes of abbreviations.
    rule.bytes[4] = 1;
    rule.bytes[8] = 4;
    std::copy_n(kUtc.bytes.begin(), 4, rule.bytes.begin() + 0x2b38);
    return rule;
}();

Result Calendar(i64 timestamp, CalendarTime& calendar, CalendarAdditionalInfo& info) {
    const sys_seconds time{seconds{timestamp}};
    if (time < sys_days{year::min() / January / 1} ||
        time >= sys_days{year::max() / December / 31} + days{1}) {
        return kOutOfRange;
    }
    const auto day = floor<days>(time);
    const year_month_day date{day};
    const hh_mm_ss tod{time - day};
    calendar = {static_cast<i16>(int(date.year())),
                static_cast<i8>(unsigned(date.month())),
                static_cast<i8>(unsigned(date.day())),
                static_cast<i8>(tod.hours().count()),
                static_cast<i8>(tod.minutes().count()),
                static_cast<i8>(tod.seconds().count()),
                0};
    info = {static_cast<i32>(weekday{day}.c_encoding()),
            static_cast<i32>((day - sys_days{date.year() / January / 1}).count()),
            {{'U', 'T', 'C'}},
            0,
            0};
    return kSuccess;
}

class Zone final : public ITimeZoneService {
public:
    explicit Zone(SteadyClockTimePoint start) : start_(start) {}

    Result GetDeviceLocationName(LocationName& name) override {
        name = kUtc;
        return kSuccess;
    }
    Result SetDeviceLocationName(const LocationName&) override { return kNoCapability; }
    Result GetTotalLocationNameCount(i32& count) override {
        count = 1;
        return kSuccess;
    }
    Result LoadLocationNameList(i32 index, OutBuffer<LocationName> names, i32& count) override {
        if (index < 0) {
            return kOutOfRange;
        }
        count = index == 0 && names.Write(kUtc) ? 1 : 0;
        return kSuccess;
    }
    Result LoadTimeZoneRule(const LocationName& name, OutBuffer<TimeZoneRule> rule) override {
        if (!std::equal(name.bytes.begin(), name.bytes.begin() + 4, kUtc.bytes.begin())) {
            return kNotFound;
        }
        return rule.Write(kRule) ? kSuccess : kInvalidPointer;
    }
    Result GetTimeZoneRuleVersion(TimeZoneRuleVersion& version) override {
        version = {{'U', 'T', 'C', '-', '1'}};
        return kSuccess;
    }
    Result GetDeviceLocationNameAndUpdatedTime(LocationName& name, SteadyClockTimePoint& point) override {
        point = start_;
        return GetDeviceLocationName(name);
    }
    Result ToCalendarTime(i64 time, InBuffer<TimeZoneRule> rule, CalendarTime& calendar,
                          CalendarAdditionalInfo& info) override {
        if (!std::ranges::equal(rule.Bytes(), kRule.bytes)) {
            return kOutOfRange;
        }
        return Calendar(time, calendar, info);
    }
    Result ToCalendarTimeWithMyRule(i64 time, CalendarTime& calendar, CalendarAdditionalInfo& info) override {
        return Calendar(time, calendar, info);
    }
    Result ToPosixTime(const CalendarTime& calendar, InBuffer<TimeZoneRule> rule, OutBuffer<i64> times,
                       i32& count) override {
        if (!std::ranges::equal(rule.Bytes(), kRule.bytes)) {
            return kOutOfRange;
        }
        return ToPosixTimeWithMyRule(calendar, times, count);
    }
    Result ToPosixTimeWithMyRule(const CalendarTime& calendar, OutBuffer<i64> times, i32& count) override {
        const auto date = year{calendar.year} / calendar.month / calendar.day;
        if (!date.ok() || calendar.hour < 0 || calendar.hour > 23 || calendar.minute < 0 ||
            calendar.minute > 59 || calendar.second < 0 || calendar.second > 59) {
            return kOutOfRange;
        }
        const auto time =
            sys_days{date} + hours{calendar.hour} + minutes{calendar.minute} + seconds{calendar.second};
        count = times.Write(time.time_since_epoch().count()) ? 1 : 0;
        return kSuccess;
    }

private:
    SteadyClockTimePoint start_;
};

struct Clocks {
    explicit Clocks(TickSource source) : ticks(std::move(source)) {
        const auto now = system_clock::now().time_since_epoch();
        const auto counter = ticks();
        const std::array<i64, 2> identity{duration_cast<nanoseconds>(now).count(), counter.count()};
        context.timestamp = {floor<seconds>(counter).count(), std::bit_cast<nn::util::Uuid>(identity)};
        context.offset = floor<seconds>(now).count() - context.timestamp.value;
    }

    SteadyClockTimePoint Now() const {
        return {floor<seconds>(ticks()).count(), context.timestamp.source_id};
    }

    TickSource ticks;
    SystemClockContext context{};
};

class System final : public ISystemClock {
public:
    explicit System(std::shared_ptr<const Clocks> clocks) : clocks_(std::move(clocks)) {}
    Result GetCurrentTime(i64& time) override {
        time = clocks_->context.offset + clocks_->Now().value;
        return kSuccess;
    }
    Result SetCurrentTime(i64) override { return kNoCapability; }
    Result GetSystemClockContext(SystemClockContext& context) override {
        context = clocks_->context;
        return kSuccess;
    }
    Result SetSystemClockContext(const SystemClockContext&) override { return kNoCapability; }

private:
    std::shared_ptr<const Clocks> clocks_;
};

class Steady final : public ISteadyClock {
public:
    explicit Steady(std::shared_ptr<const Clocks> clocks) : clocks_(std::move(clocks)) {}
    Result GetCurrentTimePoint(SteadyClockTimePoint& point) override {
        point = clocks_->Now();
        return kSuccess;
    }
    Result GetTestOffset(i64& offset) override {
        offset = 0;
        return kSuccess;
    }
    Result SetTestOffset(i64) override { return kNoCapability; }
    Result GetInternalOffset(i64& offset) override { return GetTestOffset(offset); }

private:
    std::shared_ptr<const Clocks> clocks_;
};

Result Difference(i64 a, i64 b, i64& span) {
    i64 delta;
    if (__builtin_sub_overflow(b, a, &delta) || __builtin_mul_overflow(delta, 1'000'000'000, &span)) {
        return kOverflowed;
    }
    return kSuccess;
}

class Time final : public IStaticService {
public:
    explicit Time(TickSource ticks) : clocks_(std::make_shared<Clocks>(std::move(ticks))) {
        if (page_) {
            // libnx time.c: counter at each record's start, active slot at +8 for counter zero.
            auto bytes = page_->Bytes();
            const SteadyClockTimePoint base{0, clocks_->context.timestamp.source_id};
            std::memcpy(&bytes[8], &base, sizeof(base));
            for (auto offset : {0x38u, 0x80u}) {
                std::memcpy(&bytes[offset + 8], &clocks_->context, sizeof(clocks_->context));
            }
        }
    }
    Result GetStandardUserSystemClock(std::shared_ptr<ISystemClock>& clock) override {
        clock = std::make_shared<System>(clocks_);
        return kSuccess;
    }
    Result GetStandardNetworkSystemClock(std::shared_ptr<ISystemClock>& clock) override {
        return GetStandardUserSystemClock(clock);
    }
    Result GetStandardLocalSystemClock(std::shared_ptr<ISystemClock>& clock) override {
        return GetStandardUserSystemClock(clock);
    }
    Result GetStandardSteadyClock(std::shared_ptr<ISteadyClock>& clock) override {
        clock = std::make_shared<Steady>(clocks_);
        return kSuccess;
    }
    Result GetTimeZoneService(std::shared_ptr<ITimeZoneService>& service) override {
        service = std::make_shared<Zone>(clocks_->context.timestamp);
        return kSuccess;
    }
    Result GetSharedMemoryNativeHandle(Ref<SharedMemory>& memory) override {
        memory = page_;
        return memory ? kSuccess : result::svc::kOutOfMemory;
    }
    Result SetStandardSteadyClockInternalOffset(i64) override { return kNoCapability; }
    Result IsStandardUserSystemClockAutomaticCorrectionEnabled(bool& enabled) override {
        enabled = false;
        return kSuccess;
    }
    Result SetStandardUserSystemClockAutomaticCorrectionEnabled(bool) override { return kNoCapability; }
    Result IsStandardNetworkSystemClockAccuracySufficient(bool& sufficient) override {
        sufficient = false;
        return kSuccess;
    }
    Result GetClockSnapshot(u8 type, OutBuffer<ClockSnapshot> out) override {
        return GetClockSnapshotFromSystemClockContext(type, clocks_->context, clocks_->context, out);
    }
    Result GetClockSnapshotFromSystemClockContext(u8 type, const SystemClockContext& user,
                                                  const SystemClockContext& network,
                                                  OutBuffer<ClockSnapshot> out) override {
        ClockSnapshot snapshot{};
        snapshot.user = user;
        snapshot.network = network;
        snapshot.steady = clocks_->Now();
        snapshot.location = kUtc;
        snapshot.type = type;
        if (user.timestamp.source_id != snapshot.steady.source_id ||
            network.timestamp.source_id != snapshot.steady.source_id) {
            return kOffsetInvalid;
        }
        if (__builtin_add_overflow(user.offset, snapshot.steady.value, &snapshot.user_time) ||
            __builtin_add_overflow(network.offset, snapshot.steady.value, &snapshot.network_time)) {
            return kOverflowed;
        }
        if (!Calendar(snapshot.user_time, snapshot.user_calendar, snapshot.user_info).Ok() ||
            !Calendar(snapshot.network_time, snapshot.network_calendar, snapshot.network_info).Ok()) {
            return kOutOfRange;
        }
        return out.Write(snapshot) ? kSuccess : kInvalidPointer;
    }
    Result CalculateStandardUserSystemClockDifferenceByUser(InBuffer<ClockSnapshot> first,
                                                            InBuffer<ClockSnapshot> second,
                                                            i64& difference) override {
        const auto a = first.Read();
        const auto b = second.Read();
        if (!a || !b) {
            return kInvalidPointer;
        }
        if (a->user.timestamp.source_id != b->user.timestamp.source_id ||
            (a->automatic && b->automatic &&
             (a->network.timestamp.source_id == a->steady.source_id ||
              b->network.timestamp.source_id == b->steady.source_id))) {
            difference = 0;
            return kSuccess;
        }
        return Difference(a->user.offset, b->user.offset, difference);
    }
    Result CalculateSpanBetween(InBuffer<ClockSnapshot> first, InBuffer<ClockSnapshot> second,
                                i64& span) override {
        const auto a = first.Read();
        const auto b = second.Read();
        if (!a || !b) {
            return kInvalidPointer;
        }
        if (a->steady.source_id == b->steady.source_id) {
            return Difference(a->steady.value, b->steady.value, span);
        }
        if (!a->network_time || !b->network_time) {
            return kNotFound;
        }
        return Difference(a->network_time, b->network_time, span);
    }

private:
    std::shared_ptr<const Clocks> clocks_;
    Ref<SharedMemory> page_ = memory::CreateShared(0x1000, MemoryPermission::Read);
};

} // namespace

void Register(ServiceRegistry& registry, TickSource ticks) {
    auto info = Time::kInfo;
    constexpr std::array<std::string_view, 1> names{"time:u"};
    info.services = names;
    registry.Register(info, [time = std::make_shared<Time>(std::move(ticks))](Process&) { return time; });
}

} // namespace lichii::os::service::time
