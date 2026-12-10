#pragma once

#include <huxerui/archive.h>

#include "archive_config.h"

#include <string>
#include <utility>

namespace huxerui::archive::detail {

inline constexpr std::size_t ChunkSize = 64 * 1024;

inline bool IsArchiveFormat(ArchiveFormat format) noexcept {
  return static_cast<unsigned>(format) <= static_cast<unsigned>(ArchiveFormat::Cab);
}

inline bool IsCompressionFormat(CompressionFormat format) noexcept {
  return static_cast<unsigned>(format) <= static_cast<unsigned>(CompressionFormat::Bzip2);
}

inline ArchiveError Error(ArchiveErrorCode code, std::string message) {
  return {code, std::move(message), std::nullopt};
}

inline ArchiveError IoFailure(IoError error) {
  return {ArchiveErrorCode::Io, error.message, std::move(error)};
}

} // namespace huxerui::archive::detail
