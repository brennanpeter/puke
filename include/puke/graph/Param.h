#pragma once

#include <array>
#include <map>
#include <stdexcept>
#include <string>
#include <variant>

namespace puke {

struct Error : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// Thrown when a render is cancelled (RenderContext::cancel) before it
// finished. Not a failure: whoever cancelled it expects it.
struct Cancelled : Error {
    Cancelled() : Error("render cancelled") {}
};

using Vec2 = std::array<double, 2>;   // x, y
using Color = std::array<double, 4>;  // r, g, b, a

using ParamValue = std::variant<bool, int, double, std::string, Vec2, Color>;
using ParamMap = std::map<std::string, ParamValue>;

}  // namespace puke
