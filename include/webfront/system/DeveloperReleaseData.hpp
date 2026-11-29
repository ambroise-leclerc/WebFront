#pragma once

// Pinned developer distribution. Regenerate with wf run build <directory> --refresh-bootstrap.
#include <string_view>

namespace webfront::developer::release {
inline constexpr std::string_view version{"1.3.0"};
inline constexpr std::string_view environment{"https://dist.webfront.fr/developer/1.3.0/environment.tgz"};
inline constexpr std::string_view integrity{"sha512-x+qxAz9KjfAyfPhevtgishmwtwvIXxizBnQBIbxcxIi8oenqBRUwCHChwKz1+MUp9yx9S5fUQvhRyJb0RlTJmg=="};
} // namespace webfront::developer::release
