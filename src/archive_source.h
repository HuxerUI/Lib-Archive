#pragma once

#include "archive_internal.h"

#include <algorithm>
#include <cstring>
#include <mutex>
#include <optional>
#include <span>

namespace huxerui::archive::detail {

/// Thread-safe read-only random-access byte source backed by a RandomAccessStream or BufferReference.
/// Shared via std::shared_ptr between ArchiveReader and any active InputStream opened from it.
class SharedInputSource final {
public:
  SharedInputSource(RandomAccessStream stream, std::uint64_t size) : size_(size), stream_(std::move(stream)) {}

  explicit SharedInputSource(BufferReference buffer)
      : size_(static_cast<std::uint64_t>(buffer.AsBytes().size())), buffer_(std::move(buffer)) {}

  SharedInputSource(const SharedInputSource&) = delete;
  SharedInputSource& operator=(const SharedInputSource&) = delete;

  std::uint64_t Size() const noexcept {
    return size_;
  }

  /// Returns the complete read-only memory span when backed by BufferReference, or empty when stream-backed.
  std::span<const std::byte> MemoryView() const noexcept {
    return stream_.has_value() ? std::span<const std::byte>{} : buffer_.AsBytes();
  }

  IoResult<std::size_t> ReadAt(std::uint64_t offset, std::span<std::byte> destination) {
    if (offset >= size_ || destination.empty())
      return IoResult<std::size_t>::Success(0);
    const auto available = size_ - offset;
    const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(available, destination.size()));
    if (!stream_.has_value()) {
      const auto bytes = buffer_.AsBytes();
      std::memcpy(destination.data(), bytes.data() + static_cast<std::size_t>(offset), count);
      return IoResult<std::size_t>::Success(count);
    }
    std::scoped_lock lock(mutex_);
    return stream_->ReadAt(offset, destination.first(count));
  }

  /// Reads exactly destination.size() bytes at offset, or fails with InvalidData / Io on premature EOF or I/O error.
  ArchiveResult<void> ReadExact(std::uint64_t offset, std::span<std::byte> destination) {
    if (offset > size_ || destination.size() > size_ - offset) {
      return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::InvalidData, "Archive input ended unexpectedly"));
    }
    std::size_t total = 0;
    while (total < destination.size()) {
      auto read = ReadAt(offset + total, destination.subspan(total));
      if (!read.Succeeded())
        return ArchiveResult<void>::Failure(IoFailure(std::move(read).Error()));
      if (read.Value() == 0) {
        return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::InvalidData, "Archive input ended unexpectedly"));
      }
      total += read.Value();
    }
    return ArchiveResult<void>::Success();
  }

private:
  std::uint64_t size_ = 0;
  std::optional<RandomAccessStream> stream_;
  std::mutex mutex_;
  BufferReference buffer_;
};

} // namespace huxerui::archive::detail
