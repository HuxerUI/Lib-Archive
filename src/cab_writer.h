#pragma once

#include "archive_internal.h"

#if HUXERUI_ARCHIVE_ENABLE_CAB
#include <zlib.h>

namespace huxerui::archive::detail {

// A single-folder MSZIP writer using bounded buffers and the destination as staging storage.
// The borrowed destination must remain open for reading and writing through Finish().
class CabWriter final {
public:
  explicit CabWriter(RandomAccessStream& output) : output_(output) {}
  ~CabWriter();
  CabWriter(const CabWriter&) = delete;
  CabWriter& operator=(const CabWriter&) = delete;

  ArchiveResult<void> Begin(std::string_view path, std::uint64_t size);
  ArchiveResult<void> WriteBytes(std::span<const std::byte> bytes);
  // Checks the declared file size; MSZIP data blocks can span file boundaries.
  ArchiveResult<void> End();
  // Finalizes the cabinet once, after at least one file has been added.
  ArchiveResult<void> Finish();

private:
  ArchiveResult<void> WriteOutput(std::span<const std::byte> bytes);
  ArchiveResult<void> FlushBlock();

  RandomAccessStream& output_;
  Bytes files_;
  Bytes block_;
  Bytes dictionary_;
  z_stream encoder_{};
  bool encoder_initialized_ = false;
  std::uint32_t uncompressed_size_ = 0;
  std::uint32_t compressed_size_ = 0;
  std::uint32_t remaining_ = 0;
  std::uint16_t file_count_ = 0;
  std::uint16_t block_count_ = 0;
};

} // namespace huxerui::archive::detail
#endif
