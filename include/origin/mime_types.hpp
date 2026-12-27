#pragma once

#include <string_view>

namespace cdn::origin {

/// Content type for a file extension such as ".html", ignoring case. Unknown
/// types are served as opaque bytes so that browsers never execute them.
[[nodiscard]] std::string_view mimeTypeFor(std::string_view extension);

}  // namespace cdn::origin
