#pragma once

#include <string_view>

#include "cache/cache_entry.hpp"
#include "common/config.hpp"
#include "network/http_reply.hpp"

namespace cdn::cache {

enum class Encoding { Identity, Gzip, Brotli };

/// True for text-like bodies of a size where compressing pays off, unless the
/// origin compressed the body itself or forbade changing it.
[[nodiscard]] bool isCompressible(const CacheEntry& entry,
                                  const common::CompressionConfig& options = {});

/// Fills in the compressed forms of the body. One that saves too little stays
/// null. Takes milliseconds of CPU time, so keep it off the I/O threads.
void addCompressedBodies(CacheEntry& entry, const common::CompressionConfig& options = {});

/// The best form of the entry that the client accepts. Brotli wins a tie.
[[nodiscard]] Encoding chooseEncoding(const network::Request& request, const CacheEntry& entry);

}  // namespace cdn::cache
