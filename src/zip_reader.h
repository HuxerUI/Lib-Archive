#pragma once

#include "archive_source.h"

#if HUXERUI_ARCHIVE_ENABLE_ZIP
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace huxerui::archive::detail {

struct ZipEntryRecord {
  std::string path;
  EntryKind kind = EntryKind::File;
  std::uint64_t local_header_offset = 0;
  std::uint64_t compressed_size = 0;
  std::uint64_t uncompressed_size = 0;
  std::uint32_t crc32 = 0;
  std::uint16_t method = 0;
  bool encrypted = false;
};

/// Indexed Central Directory reader for seekable ZIP archives (Stored and Deflate).
/// Provides O(1) lookup by exact path or 0-based archive index and independent entry InputStreams.
class ZipIndexReader final {
public:
  /// Probes source for a seekable ZIP Central Directory.
  /// Returns Success(nullptr) when the archive is not a ZIP or requires libarchive fallback (e.g. rare codec).
  /// Returns Failure for I/O errors, multi-volume ZIPs, or an encrypted first entry.
  static ArchiveResult<std::unique_ptr<ZipIndexReader>> TryOpen(std::shared_ptr<SharedInputSource> source,
                                                                ArchiveReadOptions options);

  ZipIndexReader(const ZipIndexReader&) = delete;
  ZipIndexReader& operator=(const ZipIndexReader&) = delete;

  ArchiveResult<std::vector<ArchiveEntry>> ListEntries() const;
  ArchiveResult<Bytes> ReadEntry(std::string_view entry_path) const;
  ArchiveResult<Bytes> ReadEntryAt(std::size_t entry_index) const;
  ArchiveResult<InputStream> OpenEntryStream(std::string_view entry_path) const;
  ArchiveResult<InputStream> OpenEntryStreamAt(std::size_t entry_index) const;
  ArchiveResult<void> ExtractEntry(std::string_view entry_path, const File& destination) const;
  ArchiveResult<void> ExtractEntries(std::span<const std::string_view> entry_paths,
                                     const File& destination_directory) const;
  ArchiveResult<void> ExtractAll(const File& destination_directory) const;

private:
  struct StringHash {
    using is_transparent = void;
    std::size_t operator()(std::string_view value) const noexcept {
      return std::hash<std::string_view>{}(value);
    }
    std::size_t operator()(const std::string& value) const noexcept {
      return std::hash<std::string_view>{}(value);
    }
  };

  struct PathSlot {
    std::size_t index = 0;
    bool duplicate = false;
  };

  ZipIndexReader(std::shared_ptr<SharedInputSource> source, ArchiveReadOptions options)
      : source_(std::move(source)), options_(options) {}

  ArchiveResult<std::size_t> ResolveStrictPath(std::string_view entry_path) const;
  ArchiveResult<const ZipEntryRecord*> ResolveIndex(std::size_t entry_index) const;
  ArchiveResult<void> ExtractRecord(const ZipEntryRecord& record, const std::filesystem::path& root,
                                    std::uint64_t& remaining) const;

  std::shared_ptr<SharedInputSource> source_;
  ArchiveReadOptions options_;
  std::vector<ZipEntryRecord> entries_;
  std::unordered_map<std::string_view, PathSlot, StringHash, std::equal_to<>> path_index_;
  bool has_more_entries_ = false;
};

} // namespace huxerui::archive::detail
#endif
