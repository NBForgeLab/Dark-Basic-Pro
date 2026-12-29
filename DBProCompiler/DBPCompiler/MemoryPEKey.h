#pragma once

#include <string>
#include <string_view>

namespace dbp::memory_pe {

[[nodiscard]] std::string AsciiLower(std::string_view value);
[[nodiscard]] std::string CanonicalModuleKey(std::string_view name);

} // namespace dbp::memory_pe
