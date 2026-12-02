#pragma once

// Pinned developer distribution. Regenerate with wf run build <directory> --refresh-bootstrap.
#include <string_view>

namespace webfront::developer::release {
inline constexpr std::string_view version{"1.3.0"};
inline constexpr std::string_view environment{"https://dist.webfront.fr/developer/1.3.0/environment.tgz"};
inline constexpr std::string_view integrity{"sha512-X3yH4reVhzDwGKVKgw51I4OY/W0XBN+oGI2h3rGMh9+GZXeUOikJPfP+h84bCRNKeNummWdQ5arrtth8/2T3Kw=="};
} // namespace webfront::developer::release
