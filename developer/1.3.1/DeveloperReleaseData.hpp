#pragma once

// Pinned developer distribution. Regenerate with wf run build <directory> --refresh-bootstrap.
#include <string_view>

namespace webfront::developer::release {
inline constexpr std::string_view version{"1.3.1"};
inline constexpr std::string_view environment{"https://dist.webfront.fr/developer/1.3.1/environment.tgz"};
inline constexpr std::string_view integrity{"sha512-amMhg6xwdps5qaPbiKhNg6f+1Fk7jh20cf6KDxIW2Offw7+Mp9N2H2+HSpR6vCZKT6rtVEIiKCKez6aMDLfqtQ=="};
} // namespace webfront::developer::release
