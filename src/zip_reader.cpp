#include "zip_reader.h"

#if HUXERUI_ARCHIVE_ENABLE_ZIP
#include "archive_file.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <map>
#include <unordered_set>

namespace huxerui::archive::detail {
namespace {

constexpr std::uint32_t SigLocalFileHeader = 0x04034b50u;
constexpr std::uint32_t SigCentralDirectory = 0x02014b50u;
constexpr std::uint32_t SigEocd = 0x06054b50u;
constexpr std::uint32_t SigZip64Eocd = 0x06064b50u;
constexpr std::uint32_t SigZip64Locator = 0x07064b50u;

constexpr std::uint16_t MethodStored = 0;
constexpr std::uint16_t MethodDeflate = 8;
constexpr std::uint16_t MethodWinZipAes = 99;

constexpr std::uint16_t FlagEncrypted = 0x0001u;
constexpr std::uint16_t FlagStrongEncrypted = 0x0040u;

constexpr std::uint16_t ExtraZip64 = 0x0001u;
constexpr std::uint16_t ExtraUnicodePath = 0x7075u;
constexpr std::uint16_t ExtraWinZipAes = 0x9901u;

constexpr std::uint16_t U16Max = std::numeric_limits<std::uint16_t>::max();
constexpr std::uint32_t U32Max = std::numeric_limits<std::uint32_t>::max();
constexpr std::size_t EocdMinSize = 22;
constexpr std::size_t MaxZipComment = 65535;

std::uint16_t ReadLe16(std::span<const std::byte> data, std::size_t offset) noexcept {
  return static_cast<std::uint16_t>(std::to_integer<std::uint16_t>(data[offset]) |
                                    (std::to_integer<std::uint16_t>(data[offset + 1]) << 8));
}

std::uint32_t ReadLe32(std::span<const std::byte> data, std::size_t offset) noexcept {
  return static_cast<std::uint32_t>(ReadLe16(data, offset)) |
         (static_cast<std::uint32_t>(ReadLe16(data, offset + 2)) << 16);
}

std::uint64_t ReadLe64(std::span<const std::byte> data, std::size_t offset) noexcept {
  return static_cast<std::uint64_t>(ReadLe32(data, offset)) |
         (static_cast<std::uint64_t>(ReadLe32(data, offset + 4)) << 32);
}

std::uint32_t ComputeCrc32(std::span<const std::byte> bytes) noexcept {
  uLong crc = crc32(0L, Z_NULL, 0);
  while (!bytes.empty()) {
    const auto chunk = static_cast<uInt>(std::min<std::size_t>(bytes.size(), std::numeric_limits<uInt>::max()));
    crc = crc32(crc, reinterpret_cast<const Bytef*>(bytes.data()), chunk);
    bytes = bytes.subspan(chunk);
  }
  return static_cast<std::uint32_t>(crc);
}

EntryKind ClassifyZipEntry(std::uint16_t version_made_by, std::uint32_t external_attrs, std::string_view path) noexcept {
  const std::uint8_t host_os = static_cast<std::uint8_t>(version_made_by >> 8);
  std::uint32_t mode = 0;
  if (host_os == 3 || host_os == 19) {
    mode = (external_attrs >> 16) & 0xF000u;
  } else if (host_os == 0 || host_os == 10 || host_os == 14) {
    mode = (external_attrs & 0x10u) != 0 ? 0x4000u : 0x8000u;
  }

  if (mode == 0x4000u)
    return EntryKind::Directory;
  if (mode != 0 && mode != 0x8000u)
    return EntryKind::Other;
  if (!path.empty() && path.back() == '/')
    return EntryKind::Directory;
  return EntryKind::File;
}

/// Buffered forward reader over a bounded byte range of SharedInputSource.
class RangeReader final {
public:
  RangeReader(SharedInputSource& source, std::uint64_t start, std::uint64_t length)
      : source_(source), memory_(source.MemoryView()), offset_(start), remaining_(length) {}

  std::uint64_t Remaining() const noexcept {
    return remaining_ + (buffered_end_ - buffered_pos_);
  }

  ArchiveResult<void> ReadExact(std::span<std::byte> destination) {
    if (destination.size() > Remaining()) {
      return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::InvalidData, "Truncated ZIP central directory"));
    }
    if (!memory_.empty()) {
      std::memcpy(destination.data(), memory_.data() + static_cast<std::size_t>(offset_), destination.size());
      offset_ += destination.size();
      remaining_ -= destination.size();
      return ArchiveResult<void>::Success();
    }
    std::size_t written = 0;
    while (written < destination.size()) {
      if (buffered_pos_ == buffered_end_) {
        if (buffer_.empty())
          buffer_.resize(ChunkSize);
        const auto to_read = static_cast<std::size_t>(std::min<std::uint64_t>(buffer_.size(), remaining_));
        auto read = source_.ReadAt(offset_, std::span(buffer_).first(to_read));
        if (!read.Succeeded())
          return ArchiveResult<void>::Failure(IoFailure(std::move(read).Error()));
        if (read.Value() == 0) {
          return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::InvalidData, "Truncated ZIP central directory"));
        }
        offset_ += read.Value();
        remaining_ -= read.Value();
        buffered_pos_ = 0;
        buffered_end_ = read.Value();
      }
      const auto available = buffered_end_ - buffered_pos_;
      const auto copy = std::min(available, destination.size() - written);
      std::memcpy(destination.data() + written, buffer_.data() + buffered_pos_, copy);
      buffered_pos_ += copy;
      written += copy;
    }
    return ArchiveResult<void>::Success();
  }

  ArchiveResult<void> Skip(std::uint64_t count) {
    if (count > Remaining()) {
      return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::InvalidData, "Truncated ZIP central directory"));
    }
    if (!memory_.empty()) {
      offset_ += count;
      remaining_ -= count;
      return ArchiveResult<void>::Success();
    }
    const auto buffered = static_cast<std::uint64_t>(buffered_end_ - buffered_pos_);
    if (count <= buffered) {
      buffered_pos_ += static_cast<std::size_t>(count);
      return ArchiveResult<void>::Success();
    }
    count -= buffered;
    buffered_pos_ = buffered_end_;
    offset_ += count;
    remaining_ -= count;
    return ArchiveResult<void>::Success();
  }

private:
  SharedInputSource& source_;
  std::span<const std::byte> memory_;
  std::uint64_t offset_ = 0;
  std::uint64_t remaining_ = 0;
  Bytes buffer_;
  std::size_t buffered_pos_ = 0;
  std::size_t buffered_end_ = 0;
};

/// Stateful per-entry decoder supporting Stored (0) and raw Deflate (8) with CRC32 and output limit checks.
class ZipEntryDecoder final {
public:
  ZipEntryDecoder(std::shared_ptr<SharedInputSource> source, const ZipEntryRecord& record,
                  std::uint64_t max_output_bytes)
      : source_(std::move(source)), memory_(source_->MemoryView()), record_(record),
        max_output_remaining_(max_output_bytes) {}

  ~ZipEntryDecoder() {
    if (inflate_initialized_)
      inflateEnd(&inflate_);
  }

  ZipEntryDecoder(const ZipEntryDecoder&) = delete;
  ZipEntryDecoder& operator=(const ZipEntryDecoder&) = delete;

  ArchiveResult<void> Initialize() {
    if (record_.encrypted) {
      return ArchiveResult<void>::Failure(
          Error(ArchiveErrorCode::UnsupportedFormat, "Encrypted entries are unsupported"));
    }
    if (record_.method != MethodStored && record_.method != MethodDeflate) {
      return ArchiveResult<void>::Failure(
          Error(ArchiveErrorCode::UnsupportedFormat, "Unsupported ZIP compression method"));
    }
    std::array<std::byte, 30> lfh{};
    auto header = source_->ReadExact(record_.local_header_offset, lfh);
    if (!header.Succeeded())
      return header;
    if (ReadLe32(lfh, 0) != SigLocalFileHeader) {
      return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::InvalidData, "Invalid ZIP local file header"));
    }
    const std::uint16_t lfh_flags = ReadLe16(lfh, 6);
    if ((lfh_flags & (FlagEncrypted | FlagStrongEncrypted)) != 0) {
      return ArchiveResult<void>::Failure(
          Error(ArchiveErrorCode::UnsupportedFormat, "Encrypted entries are unsupported"));
    }
    const std::uint64_t name_len = ReadLe16(lfh, 26);
    const std::uint64_t extra_len = ReadLe16(lfh, 28);
    const std::uint64_t header_total = 30 + name_len + extra_len;
    if (record_.local_header_offset > source_->Size() || header_total > source_->Size() - record_.local_header_offset) {
      return ArchiveResult<void>::Failure(
          Error(ArchiveErrorCode::InvalidData, "ZIP local file header exceeds archive size"));
    }
    data_offset_ = record_.local_header_offset + header_total;
    if (record_.compressed_size > source_->Size() - data_offset_) {
      return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::InvalidData, "ZIP entry data exceeds archive size"));
    }
    compressed_remaining_ = record_.compressed_size;
    if (record_.method == MethodStored) {
      if (record_.compressed_size != record_.uncompressed_size) {
        return ArchiveResult<void>::Failure(
            Error(ArchiveErrorCode::InvalidData, "Stored ZIP entry size mismatch"));
      }
      return ArchiveResult<void>::Success();
    }
    if (inflateInit2(&inflate_, -15) != Z_OK) {
      return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::Io, "Could not initialize ZIP deflate decoder"));
    }
    inflate_initialized_ = true;
    return ArchiveResult<void>::Success();
  }

  std::uint64_t TotalProduced() const noexcept {
    return total_produced_;
  }

  ArchiveResult<std::size_t> Read(std::span<std::byte> output) {
    if (eof_)
      return ArchiveResult<std::size_t>::Success(0);
    if (record_.method == MethodStored)
      return ReadStored(output);
    return ReadDeflate(output);
  }

private:
  ArchiveResult<void> VerifyIntegrity() const {
    if (total_produced_ != record_.uncompressed_size) {
      return ArchiveResult<void>::Failure(
          Error(ArchiveErrorCode::InvalidData, "ZIP entry uncompressed size mismatch"));
    }
    if (static_cast<std::uint32_t>(running_crc_) != record_.crc32) {
      return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::InvalidData, "ZIP entry CRC32 checksum mismatch"));
    }
    return ArchiveResult<void>::Success();
  }

  ArchiveResult<std::size_t> ReadStored(std::span<std::byte> output) {
    if (compressed_remaining_ == 0) {
      auto checked = VerifyIntegrity();
      if (!checked.Succeeded())
        return ArchiveResult<std::size_t>::Failure(std::move(checked).Error());
      eof_ = true;
      return ArchiveResult<std::size_t>::Success(0);
    }
    if (max_output_remaining_ == 0) {
      return ArchiveResult<std::size_t>::Failure(
          Error(ArchiveErrorCode::LimitExceeded, "Archive output limit exceeded"));
    }
    const auto want = static_cast<std::size_t>(std::min<std::uint64_t>(
        {output.size(), compressed_remaining_, max_output_remaining_, std::numeric_limits<uInt>::max()}));
    auto read = source_->ReadAt(data_offset_, output.first(want));
    if (!read.Succeeded())
      return ArchiveResult<std::size_t>::Failure(IoFailure(std::move(read).Error()));
    if (read.Value() == 0) {
      return ArchiveResult<std::size_t>::Failure(
          Error(ArchiveErrorCode::InvalidData, "ZIP entry ended unexpectedly"));
    }
    const std::size_t count = read.Value();
    data_offset_ += count;
    compressed_remaining_ -= count;
    max_output_remaining_ -= count;
    total_produced_ += count;
    running_crc_ = crc32(running_crc_, reinterpret_cast<const Bytef*>(output.data()), static_cast<uInt>(count));
    if (compressed_remaining_ == 0) {
      auto checked = VerifyIntegrity();
      if (!checked.Succeeded())
        return ArchiveResult<std::size_t>::Failure(std::move(checked).Error());
      eof_ = true;
    }
    return ArchiveResult<std::size_t>::Success(count);
  }

  ArchiveResult<std::size_t> ReadDeflate(std::span<std::byte> output) {
    while (true) {
      if (input_pos_ == input_end_ && compressed_remaining_ > 0) {
        if (!memory_.empty()) {
          const auto count =
              static_cast<std::size_t>(std::min<std::uint64_t>(compressed_remaining_, 1u << 20));
          input_view_ = memory_.subspan(static_cast<std::size_t>(data_offset_), count);
          input_pos_ = 0;
          input_end_ = count;
          data_offset_ += count;
          compressed_remaining_ -= count;
        } else {
          if (input_buffer_.empty())
            input_buffer_.resize(ChunkSize);
          const auto want = static_cast<std::size_t>(std::min<std::uint64_t>(input_buffer_.size(), compressed_remaining_));
          auto read = source_->ReadAt(data_offset_, std::span(input_buffer_).first(want));
          if (!read.Succeeded())
            return ArchiveResult<std::size_t>::Failure(IoFailure(std::move(read).Error()));
          if (read.Value() == 0) {
            return ArchiveResult<std::size_t>::Failure(
                Error(ArchiveErrorCode::InvalidData, "Truncated ZIP deflate stream"));
          }
          input_view_ = std::span<const std::byte>(input_buffer_).first(read.Value());
          input_pos_ = 0;
          input_end_ = read.Value();
          data_offset_ += read.Value();
          compressed_remaining_ -= read.Value();
        }
      }

      const std::size_t avail_in = input_end_ - input_pos_;
      inflate_.next_in =
          avail_in > 0 ? reinterpret_cast<Bytef*>(const_cast<std::byte*>(input_view_.data() + input_pos_)) : Z_NULL;
      inflate_.avail_in = static_cast<uInt>(avail_in);

      std::byte probe_byte{};
      const bool probing_limit = (max_output_remaining_ == 0);
      uInt out_cap = 0;
      if (probing_limit) {
        inflate_.next_out = reinterpret_cast<Bytef*>(&probe_byte);
        out_cap = 1;
      } else {
        out_cap = static_cast<uInt>(std::min<std::uint64_t>(
            {output.size(), max_output_remaining_, std::numeric_limits<uInt>::max()}));
        inflate_.next_out = reinterpret_cast<Bytef*>(output.data());
      }
      inflate_.avail_out = out_cap;

      const int status = inflate(&inflate_, Z_NO_FLUSH);
      const std::size_t consumed = avail_in - inflate_.avail_in;
      const std::size_t produced = out_cap - inflate_.avail_out;
      input_pos_ += consumed;

      if (status != Z_OK && status != Z_STREAM_END && status != Z_BUF_ERROR) {
        return ArchiveResult<std::size_t>::Failure(
            Error(ArchiveErrorCode::InvalidData, inflate_.msg ? inflate_.msg : "Corrupt ZIP deflate stream"));
      }

      if (probing_limit) {
        if (produced > 0) {
          return ArchiveResult<std::size_t>::Failure(
              Error(ArchiveErrorCode::LimitExceeded, "Archive output limit exceeded"));
        }
        if (status == Z_STREAM_END) {
          auto checked = VerifyIntegrity();
          if (!checked.Succeeded())
            return ArchiveResult<std::size_t>::Failure(std::move(checked).Error());
          eof_ = true;
          return ArchiveResult<std::size_t>::Success(0);
        }
        if (consumed == 0 && compressed_remaining_ == 0) {
          return ArchiveResult<std::size_t>::Failure(
              Error(ArchiveErrorCode::InvalidData, "Truncated ZIP deflate stream"));
        }
        continue;
      }

      if (produced > 0) {
        running_crc_ = crc32(running_crc_, reinterpret_cast<const Bytef*>(output.data()), static_cast<uInt>(produced));
        total_produced_ += produced;
        max_output_remaining_ -= produced;
      }

      if (status == Z_STREAM_END) {
        auto checked = VerifyIntegrity();
        if (!checked.Succeeded())
          return ArchiveResult<std::size_t>::Failure(std::move(checked).Error());
        eof_ = true;
        return ArchiveResult<std::size_t>::Success(produced);
      }

      if (produced > 0)
        return ArchiveResult<std::size_t>::Success(produced);

      if (consumed == 0 && compressed_remaining_ == 0) {
        return ArchiveResult<std::size_t>::Failure(
            Error(ArchiveErrorCode::InvalidData, "Truncated ZIP deflate stream"));
      }
    }
  }

  std::shared_ptr<SharedInputSource> source_;
  std::span<const std::byte> memory_;
  ZipEntryRecord record_;
  std::uint64_t data_offset_ = 0;
  std::uint64_t compressed_remaining_ = 0;
  std::uint64_t max_output_remaining_ = 0;
  std::uint64_t total_produced_ = 0;
  uLong running_crc_ = crc32(0L, Z_NULL, 0);
  z_stream inflate_{};
  bool inflate_initialized_ = false;
  Bytes input_buffer_;
  std::span<const std::byte> input_view_;
  std::size_t input_pos_ = 0;
  std::size_t input_end_ = 0;
  bool eof_ = false;
};

IoError MapStreamError(ArchiveError error) {
  if (error.io_error)
    return std::move(*error.io_error);
  if (error.code == ArchiveErrorCode::LimitExceeded)
    return {IoErrorCode::TooLarge, std::move(error.message)};
  return {IoErrorCode::Io, std::move(error.message)};
}

ArchiveResult<Bytes> DecodeAllToBytes(std::shared_ptr<SharedInputSource> source, const ZipEntryRecord& record,
                                      std::uint64_t max_output_bytes) {
  ZipEntryDecoder decoder(std::move(source), record, max_output_bytes);
  auto ready = decoder.Initialize();
  if (!ready.Succeeded())
    return ArchiveResult<Bytes>::Failure(std::move(ready).Error());

  Bytes result;
  if (record.uncompressed_size <= max_output_bytes && record.uncompressed_size <= (16ull << 20) &&
      record.uncompressed_size <= result.max_size()) {
    result.reserve(static_cast<std::size_t>(record.uncompressed_size));
  }
  Bytes chunk(ChunkSize);
  while (true) {
    auto read = decoder.Read(chunk);
    if (!read.Succeeded())
      return ArchiveResult<Bytes>::Failure(std::move(read).Error());
    if (read.Value() == 0)
      return ArchiveResult<Bytes>::Success(std::move(result));
    if (read.Value() > result.max_size() - result.size()) {
      return ArchiveResult<Bytes>::Failure(Error(ArchiveErrorCode::LimitExceeded, "Entry cannot fit in memory"));
    }
    result.insert(result.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(read.Value()));
  }
}

ArchiveResult<InputStream> CreateEntryInputStream(std::shared_ptr<SharedInputSource> source,
                                                  const ZipEntryRecord& record, std::uint64_t max_output_bytes) {
  auto decoder = std::make_shared<ZipEntryDecoder>(std::move(source), record, max_output_bytes);
  auto ready = decoder->Initialize();
  if (!ready.Succeeded())
    return ArchiveResult<InputStream>::Failure(std::move(ready).Error());
  return ArchiveResult<InputStream>::Success(InputStream::FromReader(
      [decoder = std::move(decoder)](std::span<std::byte> buffer) mutable -> IoResult<std::size_t> {
        auto read = decoder->Read(buffer);
        if (!read.Succeeded())
          return IoResult<std::size_t>::Failure(MapStreamError(std::move(read).Error()));
        return IoResult<std::size_t>::Success(read.Value());
      }));
}

ArchiveResult<void> WriteExtractedFile(std::shared_ptr<SharedInputSource> source, const ZipEntryRecord& record,
                                       const File& destination, std::uint64_t& remaining) {
  const auto path = FilePath(destination);
  auto status = PathStatus(path);
  if (!status.Succeeded())
    return ArchiveResult<void>::Failure(std::move(status).Error());
  if (std::filesystem::exists(status.Value())) {
    return ArchiveResult<void>::Failure(FileSystemError(path, std::make_error_code(std::errc::file_exists)));
  }

  ZipEntryDecoder decoder(std::move(source), record, remaining);
  auto ready = decoder.Initialize();
  if (!ready.Succeeded())
    return ready;

  auto opened = destination.OpenRandomAccess(FileAccessMode::WriteOnly, FileOpenMode::CreateNew);
  if (!opened.Succeeded())
    return ArchiveResult<void>::Failure(IoFailure(std::move(opened).Error()));

  auto result = [&]() -> ArchiveResult<void> {
    auto output = std::move(opened).Value();
    Bytes chunk(ChunkSize);
    std::uint64_t offset = 0;
    while (true) {
      auto read = decoder.Read(chunk);
      if (!read.Succeeded())
        return ArchiveResult<void>::Failure(std::move(read).Error());
      if (read.Value() == 0)
        break;
      auto written = output.WriteAt(offset, std::span<const std::byte>(chunk).first(read.Value()));
      if (!written.Succeeded())
        return ArchiveResult<void>::Failure(IoFailure(std::move(written).Error()));
      offset += read.Value();
    }
    auto closed = output.Close();
    if (!closed.Succeeded())
      return ArchiveResult<void>::Failure(IoFailure(std::move(closed).Error()));
    return ArchiveResult<void>::Success();
  }();
  if (!result.Succeeded()) {
    (void)destination.Delete();
    return result;
  }
  remaining -= decoder.TotalProduced();
  return ArchiveResult<void>::Success();
}

} // namespace

ArchiveResult<std::unique_ptr<ZipIndexReader>> ZipIndexReader::TryOpen(std::shared_ptr<SharedInputSource> source,
                                                                       ArchiveReadOptions options) {
  using Result = ArchiveResult<std::unique_ptr<ZipIndexReader>>;
  const std::uint64_t file_size = source->Size();
  if (file_size < EocdMinSize)
    return Result::Success(nullptr);

  const std::size_t tail_len =
      static_cast<std::size_t>(std::min<std::uint64_t>(file_size, EocdMinSize + MaxZipComment));
  const std::uint64_t tail_start = file_size - tail_len;
  Bytes tail_storage;
  std::span<const std::byte> tail;
  if (const auto mem = source->MemoryView(); !mem.empty()) {
    tail = mem.subspan(static_cast<std::size_t>(tail_start), tail_len);
  } else {
    tail_storage.resize(tail_len);
    auto read = source->ReadExact(tail_start, tail_storage);
    if (!read.Succeeded())
      return Result::Failure(std::move(read).Error());
    tail = tail_storage;
  }

  std::optional<std::size_t> eocd_pos;
  for (std::size_t pos = tail_len - EocdMinSize;; --pos) {
    if (ReadLe32(tail, pos) == SigEocd) {
      const std::uint16_t comment_len = ReadLe16(tail, pos + 20);
      if (pos + EocdMinSize + comment_len == tail_len) {
        eocd_pos = pos;
        break;
      }
    }
    if (pos == 0)
      break;
  }
  if (!eocd_pos)
    return Result::Success(nullptr);

  const std::uint64_t eocd_offset = tail_start + *eocd_pos;
  std::uint32_t disk_number = ReadLe16(tail, *eocd_pos + 4);
  std::uint32_t cd_start_disk = ReadLe16(tail, *eocd_pos + 6);
  std::uint64_t entries_on_disk = ReadLe16(tail, *eocd_pos + 8);
  std::uint64_t total_entries = ReadLe16(tail, *eocd_pos + 10);
  std::uint64_t cd_size = ReadLe32(tail, *eocd_pos + 12);
  std::uint64_t cd_offset = ReadLe32(tail, *eocd_pos + 16);
  std::uint64_t cd_end_limit = eocd_offset;
  bool has_zip64 = false;

  if (eocd_offset >= 20) {
    std::array<std::byte, 20> locator{};
    auto read = source->ReadExact(eocd_offset - 20, locator);
    if (!read.Succeeded())
      return Result::Failure(std::move(read).Error());
    if (ReadLe32(locator, 0) == SigZip64Locator) {
      has_zip64 = true;
      const std::uint32_t locator_disk = ReadLe32(locator, 4);
      const std::uint64_t zip64_eocd_offset = ReadLe64(locator, 8);
      const std::uint32_t total_disks = ReadLe32(locator, 16);
      if (locator_disk != 0 || total_disks > 1) {
        return Result::Failure(
            Error(ArchiveErrorCode::UnsupportedFormat, "Multi-volume ZIP archives are unsupported"));
      }
      if (zip64_eocd_offset > eocd_offset - 20 || (eocd_offset - 20) - zip64_eocd_offset < 56) {
        return Result::Success(nullptr);
      }
      std::array<std::byte, 56> zip64_eocd{};
      auto read64 = source->ReadExact(zip64_eocd_offset, zip64_eocd);
      if (!read64.Succeeded())
        return Result::Failure(std::move(read64).Error());
      if (ReadLe32(zip64_eocd, 0) != SigZip64Eocd)
        return Result::Success(nullptr);
      const std::uint64_t record_size = ReadLe64(zip64_eocd, 4);
      if (record_size < 44 || record_size > (eocd_offset - 20) - zip64_eocd_offset - 12)
        return Result::Success(nullptr);
      disk_number = ReadLe32(zip64_eocd, 16);
      cd_start_disk = ReadLe32(zip64_eocd, 20);
      entries_on_disk = ReadLe64(zip64_eocd, 24);
      total_entries = ReadLe64(zip64_eocd, 32);
      cd_size = ReadLe64(zip64_eocd, 40);
      cd_offset = ReadLe64(zip64_eocd, 48);
      cd_end_limit = zip64_eocd_offset;
    }
  }

  if (disk_number != 0 || cd_start_disk != 0 || entries_on_disk != total_entries) {
    return Result::Failure(Error(ArchiveErrorCode::UnsupportedFormat, "Multi-volume ZIP archives are unsupported"));
  }
  if (!has_zip64 && (cd_size == U32Max || cd_offset == U32Max))
    return Result::Success(nullptr);
  if (cd_size > cd_end_limit)
    return Result::Success(nullptr);

  std::uint64_t sfx_correction = 0;
  if (cd_offset > cd_end_limit - cd_size) {
    return Result::Success(nullptr);
  }
  if (cd_size > 0) {
    std::array<std::byte, 4> sig{};
    auto peek = source->ReadExact(cd_offset, sig);
    if (!peek.Succeeded())
      return Result::Failure(std::move(peek).Error());
    if (ReadLe32(sig, 0) != SigCentralDirectory) {
      const std::uint64_t shifted = cd_end_limit - cd_size;
      if (shifted <= cd_offset)
        return Result::Success(nullptr);
      auto peek_shifted = source->ReadExact(shifted, sig);
      if (!peek_shifted.Succeeded())
        return Result::Failure(std::move(peek_shifted).Error());
      if (ReadLe32(sig, 0) != SigCentralDirectory)
        return Result::Success(nullptr);
      sfx_correction = shifted - cd_offset;
      cd_offset = shifted;
    }
  }

  auto reader = std::unique_ptr<ZipIndexReader>(new ZipIndexReader(std::move(source), options));
  if (cd_size == 0) {
    if (total_entries != 0)
      return Result::Success(nullptr);
    return Result::Success(std::move(reader));
  }

  const std::uint64_t max_reserve = std::min<std::uint64_t>({total_entries, options.max_entries, 4096ull});
  reader->entries_.reserve(static_cast<std::size_t>(max_reserve));

  RangeReader cd(*reader->source_, cd_offset, cd_size);
  Bytes extra_buf;
  std::string raw_name;
  std::array<std::byte, 46> fixed{};

  while (cd.Remaining() > 0) {
    if (reader->entries_.size() == options.max_entries) {
      // Peek the signature to confirm another CD header exists rather than trailing padding.
      if (cd.Remaining() < 46)
        return Result::Success(nullptr);
      auto peek = cd.ReadExact(fixed);
      if (!peek.Succeeded())
        return Result::Failure(std::move(peek).Error());
      if (ReadLe32(fixed, 0) != SigCentralDirectory)
        return Result::Success(nullptr);
      const std::uint16_t flags = ReadLe16(fixed, 8);
      const std::uint16_t method = ReadLe16(fixed, 10);
      if (reader->entries_.empty() &&
          ((flags & (FlagEncrypted | FlagStrongEncrypted)) != 0 || method == MethodWinZipAes)) {
        return Result::Failure(Error(ArchiveErrorCode::UnsupportedFormat, "Encrypted entries are unsupported"));
      }
      reader->has_more_entries_ = true;
      break;
    }

    auto read_fixed = cd.ReadExact(fixed);
    if (!read_fixed.Succeeded()) {
      if (read_fixed.Error().code == ArchiveErrorCode::Io)
        return Result::Failure(std::move(read_fixed).Error());
      return Result::Success(nullptr);
    }
    if (ReadLe32(fixed, 0) != SigCentralDirectory)
      return Result::Success(nullptr);

    const std::uint16_t version_made_by = ReadLe16(fixed, 4);
    const std::uint16_t flags = ReadLe16(fixed, 8);
    const std::uint16_t method = ReadLe16(fixed, 10);
    const std::uint32_t entry_crc = ReadLe32(fixed, 16);
    std::uint64_t compressed_size = ReadLe32(fixed, 20);
    std::uint64_t uncompressed_size = ReadLe32(fixed, 24);
    const std::uint16_t name_len = ReadLe16(fixed, 28);
    const std::uint16_t extra_len = ReadLe16(fixed, 30);
    const std::uint16_t comment_len = ReadLe16(fixed, 32);
    std::uint32_t disk_start = ReadLe16(fixed, 34);
    const std::uint32_t external_attrs = ReadLe32(fixed, 38);
    std::uint64_t local_header_offset = ReadLe32(fixed, 42);

    if (name_len == 0)
      return Result::Failure(Error(ArchiveErrorCode::InvalidData, "Entry has no UTF-8 path"));

    raw_name.resize(name_len);
    auto read_name =
        cd.ReadExact(std::as_writable_bytes(std::span<char>(raw_name.data(), raw_name.size())));
    if (!read_name.Succeeded())
      return Result::Failure(std::move(read_name).Error());

    bool encrypted = (flags & (FlagEncrypted | FlagStrongEncrypted)) != 0 || method == MethodWinZipAes;
    std::string chosen_name;

    if (extra_len > 0) {
      extra_buf.resize(extra_len);
      auto read_extra = cd.ReadExact(extra_buf);
      if (!read_extra.Succeeded())
        return Result::Failure(std::move(read_extra).Error());

      std::size_t pos = 0;
      while (pos + 4 <= extra_buf.size()) {
        const std::uint16_t header_id = ReadLe16(extra_buf, pos);
        const std::uint16_t field_size = ReadLe16(extra_buf, pos + 2);
        pos += 4;
        if (field_size > extra_buf.size() - pos)
          break;
        const auto field = std::span<const std::byte>(extra_buf).subspan(pos, field_size);
        if (header_id == ExtraZip64) {
          std::size_t cursor = 0;
          if (uncompressed_size == U32Max) {
            if (cursor + 8 > field.size())
              return Result::Success(nullptr);
            uncompressed_size = ReadLe64(field, cursor);
            cursor += 8;
          }
          if (compressed_size == U32Max) {
            if (cursor + 8 > field.size())
              return Result::Success(nullptr);
            compressed_size = ReadLe64(field, cursor);
            cursor += 8;
          }
          if (local_header_offset == U32Max) {
            if (cursor + 8 > field.size())
              return Result::Success(nullptr);
            local_header_offset = ReadLe64(field, cursor);
            cursor += 8;
          }
          if (disk_start == U16Max) {
            if (cursor + 4 > field.size())
              return Result::Success(nullptr);
            disk_start = ReadLe32(field, cursor);
            cursor += 4;
          }
        } else if (header_id == ExtraUnicodePath && field.size() >= 5) {
          const auto version = std::to_integer<std::uint8_t>(field[0]);
          const std::uint32_t expected_name_crc = ReadLe32(field, 1);
          if (version == 1 &&
              ComputeCrc32(std::as_bytes(std::span<const char>(raw_name.data(), raw_name.size()))) ==
                  expected_name_crc) {
            const auto unicode_bytes = field.subspan(5);
            std::string_view unicode_view(reinterpret_cast<const char*>(unicode_bytes.data()), unicode_bytes.size());
            if (!unicode_view.empty() && unicode_view.find('\0') == std::string_view::npos && IsUtf8(unicode_view))
              chosen_name.assign(unicode_view);
          }
        } else if (header_id == ExtraWinZipAes) {
          encrypted = true;
        }
        pos += field_size;
      }
    }

    if (comment_len > 0) {
      auto skipped = cd.Skip(comment_len);
      if (!skipped.Succeeded())
        return Result::Failure(std::move(skipped).Error());
    }

    if (disk_start != 0) {
      return Result::Failure(Error(ArchiveErrorCode::UnsupportedFormat, "Multi-volume ZIP archives are unsupported"));
    }

    if (chosen_name.empty()) {
      if (raw_name.find('\0') != std::string::npos) {
        return Result::Failure(Error(ArchiveErrorCode::InvalidData, "Entry path contains a NUL byte"));
      }
      if (!IsUtf8(raw_name)) {
        // Defer non-UTF-8 legacy filenames to libarchive's locale handling.
        return Result::Success(nullptr);
      }
      chosen_name = raw_name;
    }

    if (reader->entries_.empty() && encrypted) {
      return Result::Failure(Error(ArchiveErrorCode::UnsupportedFormat, "Encrypted entries are unsupported"));
    }

    // Fall back to libarchive for uncommon compression methods (e.g. Deflate64, Bzip2, LZMA).
    if (!encrypted && method != MethodStored && method != MethodDeflate)
      return Result::Success(nullptr);

    if (sfx_correction > std::numeric_limits<std::uint64_t>::max() - local_header_offset)
      return Result::Success(nullptr);
    local_header_offset += sfx_correction;

    ZipEntryRecord record;
    record.kind = ClassifyZipEntry(version_made_by, external_attrs, chosen_name);
    record.path = std::move(chosen_name);
    record.local_header_offset = local_header_offset;
    record.compressed_size = compressed_size;
    record.uncompressed_size = uncompressed_size;
    record.crc32 = entry_crc;
    record.method = method;
    record.encrypted = encrypted;
    reader->entries_.push_back(std::move(record));
  }

  // Verify entry count when not truncated and not using a 16-bit saturated count without ZIP64.
  if (!reader->has_more_entries_ && (has_zip64 || total_entries != U16Max) &&
      reader->entries_.size() != total_entries) {
    return Result::Success(nullptr);
  }

  // Build exact-path hash index after entries_ is finalized so string_view keys stay stable.
  reader->path_index_.reserve(reader->entries_.size());
  for (std::size_t i = 0; i < reader->entries_.size(); ++i) {
    auto [it, inserted] = reader->path_index_.emplace(reader->entries_[i].path, PathSlot{i, false});
    if (!inserted)
      it->second.duplicate = true;
  }

  return Result::Success(std::move(reader));
}

ArchiveResult<std::vector<ArchiveEntry>> ZipIndexReader::ListEntries() const {
  std::vector<ArchiveEntry> result;
  result.reserve(entries_.size());
  for (const auto& entry : entries_) {
    if (entry.encrypted) {
      return ArchiveResult<std::vector<ArchiveEntry>>::Failure(
          Error(ArchiveErrorCode::UnsupportedFormat, "Encrypted entries are unsupported"));
    }
    result.push_back({entry.path, entry.kind, entry.uncompressed_size});
  }
  if (has_more_entries_) {
    return ArchiveResult<std::vector<ArchiveEntry>>::Failure(
        Error(ArchiveErrorCode::LimitExceeded, "Archive entry count limit exceeded"));
  }
  return ArchiveResult<std::vector<ArchiveEntry>>::Success(std::move(result));
}

ArchiveResult<std::size_t> ZipIndexReader::ResolveStrictPath(std::string_view entry_path) const {
  if (entry_path.empty() || entry_path.find('\0') != std::string_view::npos) {
    return ArchiveResult<std::size_t>::Failure(Error(ArchiveErrorCode::InvalidArgument, "Invalid archive entry path"));
  }
  if (has_more_entries_) {
    return ArchiveResult<std::size_t>::Failure(
        Error(ArchiveErrorCode::LimitExceeded, "Archive entry count limit exceeded"));
  }
  const auto it = path_index_.find(entry_path);
  if (it == path_index_.end()) {
    return ArchiveResult<std::size_t>::Failure(Error(ArchiveErrorCode::EntryNotFound, "Archive entry was not found"));
  }
  if (it->second.duplicate) {
    return ArchiveResult<std::size_t>::Failure(
        Error(ArchiveErrorCode::DuplicateEntryPath, "Archive contains multiple entries at this path"));
  }
  const auto& record = entries_[it->second.index];
  if (record.encrypted) {
    return ArchiveResult<std::size_t>::Failure(
        Error(ArchiveErrorCode::UnsupportedFormat, "Encrypted entries are unsupported"));
  }
  const auto safe = SafeEntryPath(entry_path);
  if (record.kind != EntryKind::File || !safe || safe->empty()) {
    return ArchiveResult<std::size_t>::Failure(
        Error(ArchiveErrorCode::UnsafeEntry, "Entry is not a safe ordinary file"));
  }
  return ArchiveResult<std::size_t>::Success(it->second.index);
}

ArchiveResult<const ZipEntryRecord*> ZipIndexReader::ResolveIndex(std::size_t entry_index) const {
  if (entry_index >= entries_.size()) {
    if (has_more_entries_) {
      return ArchiveResult<const ZipEntryRecord*>::Failure(
          Error(ArchiveErrorCode::LimitExceeded, "Archive entry count limit exceeded"));
    }
    return ArchiveResult<const ZipEntryRecord*>::Failure(
        Error(ArchiveErrorCode::EntryNotFound, "Archive entry was not found"));
  }
  const auto& record = entries_[entry_index];
  if (record.encrypted) {
    return ArchiveResult<const ZipEntryRecord*>::Failure(
        Error(ArchiveErrorCode::UnsupportedFormat, "Encrypted entries are unsupported"));
  }
  if (record.kind != EntryKind::File) {
    return ArchiveResult<const ZipEntryRecord*>::Failure(
        Error(ArchiveErrorCode::UnsafeEntry, "Entry is not an ordinary file"));
  }
  return ArchiveResult<const ZipEntryRecord*>::Success(&record);
}

ArchiveResult<Bytes> ZipIndexReader::ReadEntry(std::string_view entry_path) const {
  auto index = ResolveStrictPath(entry_path);
  if (!index.Succeeded())
    return ArchiveResult<Bytes>::Failure(std::move(index).Error());
  return DecodeAllToBytes(source_, entries_[index.Value()], options_.max_output_bytes);
}

ArchiveResult<Bytes> ZipIndexReader::ReadEntryAt(std::size_t entry_index) const {
  auto record = ResolveIndex(entry_index);
  if (!record.Succeeded())
    return ArchiveResult<Bytes>::Failure(std::move(record).Error());
  return DecodeAllToBytes(source_, *record.Value(), options_.max_output_bytes);
}

ArchiveResult<InputStream> ZipIndexReader::OpenEntryStream(std::string_view entry_path) const {
  auto index = ResolveStrictPath(entry_path);
  if (!index.Succeeded())
    return ArchiveResult<InputStream>::Failure(std::move(index).Error());
  return CreateEntryInputStream(source_, entries_[index.Value()], options_.max_output_bytes);
}

ArchiveResult<InputStream> ZipIndexReader::OpenEntryStreamAt(std::size_t entry_index) const {
  auto record = ResolveIndex(entry_index);
  if (!record.Succeeded())
    return ArchiveResult<InputStream>::Failure(std::move(record).Error());
  return CreateEntryInputStream(source_, *record.Value(), options_.max_output_bytes);
}

ArchiveResult<void> ZipIndexReader::ExtractEntry(std::string_view entry_path, const File& destination) const {
  auto index = ResolveStrictPath(entry_path);
  if (!index.Succeeded())
    return ArchiveResult<void>::Failure(std::move(index).Error());
  const auto output_path = FilePath(destination);
  auto parent = ResolveDirectory(output_path.parent_path());
  if (!parent.Succeeded())
    return ArchiveResult<void>::Failure(std::move(parent).Error());
  const File output((parent.Value() / output_path.filename()).u8string());
  auto remaining = options_.max_output_bytes;
  return WriteExtractedFile(source_, entries_[index.Value()], output, remaining);
}

ArchiveResult<void> ZipIndexReader::ExtractRecord(const ZipEntryRecord& record, const std::filesystem::path& root,
                                                  std::uint64_t& remaining) const {
  if (record.encrypted) {
    return ArchiveResult<void>::Failure(
        Error(ArchiveErrorCode::UnsupportedFormat, "Encrypted entries are unsupported"));
  }
  const auto safe = SafeEntryPath(record.path);
  if (!safe || record.kind == EntryKind::Other || (safe->empty() && record.kind != EntryKind::Directory)) {
    return ArchiveResult<void>::Failure(
        Error(ArchiveErrorCode::UnsafeEntry, std::string("Unsafe archive entry: ").append(record.path)));
  }
  if (safe->empty())
    return ArchiveResult<void>::Success();

  const auto relative = Utf8Path(*safe);
  auto dirs = CreateEntryDirectories(root, record.kind == EntryKind::Directory ? relative : relative.parent_path());
  if (!dirs.Succeeded())
    return dirs;
  if (record.kind == EntryKind::File)
    return WriteExtractedFile(source_, record, File((root / relative).u8string()), remaining);
  return ArchiveResult<void>::Success();
}

ArchiveResult<void> ZipIndexReader::ExtractEntries(std::span<const std::string_view> entry_paths,
                                                   const File& destination_directory) const {
  std::map<std::string, bool, std::less<>> requested;
  for (const auto path : entry_paths) {
    if (path.empty() || path.find('\0') != std::string_view::npos)
      return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::InvalidArgument, "Invalid archive entry path"));
    auto safe = SafeEntryPath(path);
    if (!safe)
      return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::UnsafeEntry, "Unsafe archive entry path"));
    requested.emplace(std::move(*safe), false);
  }
  if (requested.empty())
    return ArchiveResult<void>::Success();

  auto directory = ResolveDirectory(FilePath(destination_directory));
  if (!directory.Succeeded())
    return ArchiveResult<void>::Failure(std::move(directory).Error());
  const auto& root = directory.Value();
  auto remaining = options_.max_output_bytes;
  std::unordered_set<std::string> extracted_paths;

  for (const auto& record : entries_) {
    if (record.encrypted) {
      return ArchiveResult<void>::Failure(
          Error(ArchiveErrorCode::UnsupportedFormat, "Encrypted entries are unsupported"));
    }
    const auto safe = SafeEntryPath(record.path);
    auto prefix = safe ? std::string_view(*safe) : std::string_view(record.path);
    while (prefix.starts_with("./"))
      prefix.remove_prefix(2);
    const auto output_path = prefix;
    bool selected = false;
    while (true) {
      if (auto match = requested.find(prefix); match != requested.end()) {
        match->second = true;
        selected = true;
      }
      if (prefix.empty())
        break;
      const auto slash = prefix.rfind('/');
      prefix = slash == std::string_view::npos ? std::string_view{} : prefix.substr(0, slash);
    }
    if (!selected)
      continue;
    if (!extracted_paths.emplace(output_path).second) {
      return ArchiveResult<void>::Failure(Error(
          ArchiveErrorCode::DuplicateEntryPath,
          std::string("Archive contains multiple entries at path: ").append(record.path)));
    }
    auto extracted = ExtractRecord(record, root, remaining);
    if (!extracted.Succeeded())
      return extracted;
  }

  if (has_more_entries_) {
    return ArchiveResult<void>::Failure(
        Error(ArchiveErrorCode::LimitExceeded, "Archive entry count limit exceeded"));
  }
  for (const auto& [path, found] : requested) {
    if (!found) {
      return ArchiveResult<void>::Failure(
          Error(ArchiveErrorCode::EntryNotFound, std::string("Archive entry was not found: ").append(path)));
    }
  }
  return ArchiveResult<void>::Success();
}

ArchiveResult<void> ZipIndexReader::ExtractAll(const File& destination_directory) const {
  auto directory = ResolveDirectory(FilePath(destination_directory));
  if (!directory.Succeeded())
    return ArchiveResult<void>::Failure(std::move(directory).Error());
  const auto& root = directory.Value();
  auto remaining = options_.max_output_bytes;
  for (const auto& record : entries_) {
    auto extracted = ExtractRecord(record, root, remaining);
    if (!extracted.Succeeded())
      return extracted;
  }
  if (has_more_entries_) {
    return ArchiveResult<void>::Failure(
        Error(ArchiveErrorCode::LimitExceeded, "Archive entry count limit exceeded"));
  }
  return ArchiveResult<void>::Success();
}

} // namespace huxerui::archive::detail
#endif
