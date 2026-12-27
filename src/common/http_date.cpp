#include "common/http_date.hpp"

#include <algorithm>
#include <array>
#include <charconv>

#include <spdlog/fmt/fmt.h>

namespace cdn::common {
namespace {

using namespace std::chrono;

constexpr std::array<std::string_view, 7> kDays{"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
constexpr std::array<std::string_view, 12> kMonths{"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                                   "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

std::optional<int> number(std::string_view digits) {
    int value = 0;
    const auto* const last = digits.data() + digits.size();
    const auto [end, error] = std::from_chars(digits.data(), last, value);
    if (error != std::errc{} || end != last || value < 0) {
        return std::nullopt;
    }
    return value;
}

}  // namespace

std::string formatHttpDate(sys_seconds time) {
    const auto day = floor<days>(time);
    const year_month_day date{day};
    const hh_mm_ss clock{time - day};
    return fmt::format("{}, {:02} {} {:04} {:02}:{:02}:{:02} GMT", kDays[weekday{day}.c_encoding()],
                       static_cast<unsigned>(date.day()),
                       kMonths[static_cast<unsigned>(date.month()) - 1],
                       static_cast<int>(date.year()), clock.hours().count(),
                       clock.minutes().count(), clock.seconds().count());
}

std::optional<sys_seconds> parseHttpDate(std::string_view text) {
    // Fixed layout: "Sun, 06 Nov 1994 08:49:37 GMT"
    if (text.size() != 29) {
        return std::nullopt;
    }
    const auto monthName = std::ranges::find(kMonths, text.substr(8, 3));
    const auto dayNumber = number(text.substr(5, 2));
    const auto yearNumber = number(text.substr(12, 4));
    const auto hour = number(text.substr(17, 2));
    const auto minute = number(text.substr(20, 2));
    const auto second = number(text.substr(23, 2));
    if (monthName == kMonths.end() || !dayNumber || !yearNumber || !hour || !minute || !second) {
        return std::nullopt;
    }
    const year_month_day date{
        year{*yearNumber}, month{static_cast<unsigned>(monthName - kMonths.begin()) + 1},
        day{static_cast<unsigned>(*dayNumber)}};
    if (!date.ok() || *hour > 23 || *minute > 59 || *second > 60) {
        return std::nullopt;
    }
    const sys_seconds time = sys_days{date} + hours{*hour} + minutes{*minute} + seconds{*second};
    // Comparing the round trip checks the weekday and every separator at once.
    if (formatHttpDate(time) != text) {
        return std::nullopt;
    }
    return time;
}

}  // namespace cdn::common
