#include "cab_writer.h"

#if HUXERUI_ARCHIVE_ENABLE_CAB
#include <algorithm>
#include <limits>

namespace huxerui::archive::detail {
namespace {

constexpr std::uint32_t CabBlockSize = 32768;
constexpr std::uint32_t MaxCabData = CabBlockSize * std::numeric_limits<std::uint16_t>::max();

void Append16(Bytes& bytes, std::uint16_t value) {
  bytes.push_back(static_cast<std::byte>(value));
  bytes.push_back(static_cast<std::byte>(value >> 8));
}

void Append32(Bytes& bytes, std::uint32_t value) {
  Append16(bytes, static_cast<std::uint16_t>(value));
  Append16(bytes, static_cast<std::uint16_t>(value >> 16));
}

std::uint32_t BlockChecksum(std::span<const std::byte> data, std::uint16_t uncompressed) {
  std::uint32_t sum = static_cast<std::uint32_t>(data.size()) | (static_cast<std::uint32_t>(uncompressed) << 16);
  while (data.size() >= 4) {
    for (unsigned index = 0; index < 4; ++index)
      sum ^= std::to_integer<std::uint32_t>(data[index]) << (index * 8);
    data = data.subspan(4);
  }
  // MS-CAB reverses the remaining bytes when forming the final checksum word.
  std::uint32_t tail = 0;
  for (const auto byte : data)
    tail = (tail << 8) | std::to_integer<std::uint32_t>(byte);
  return sum ^ tail;
}

ArchiveResult<void> CabLimit() {
  return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::LimitExceeded, "CAB format limit exceeded"));
}

ArchiveResult<void> CodecFailure() {
  return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::Io, "Could not encode an MSZIP block"));
}

} // namespace

CabWriter::~CabWriter() {
  if (encoder_initialized_)
    deflateEnd(&encoder_);
}

ArchiveResult<void> CabWriter::Begin(std::string_view path, std::uint64_t size) {
  if (file_count_ == std::numeric_limits<std::uint16_t>::max() || path.size() > 255 ||
      size > MaxCabData - uncompressed_size_)
    return CabLimit();
  Append32(files_, static_cast<std::uint32_t>(size));
  Append32(files_, uncompressed_size_);
  Append16(files_, 0);
  Append16(files_, 0x21); // January 1, 1980 in DOS date encoding.
  Append16(files_, 0);
  Append16(files_, 0xa0); // Archive attribute and a UTF-8 filename.
  for (const auto character : path)
    files_.push_back(static_cast<std::byte>(character == '/' ? '\\' : character));
  files_.push_back(std::byte{0});
  uncompressed_size_ += static_cast<std::uint32_t>(size);
  remaining_ = static_cast<std::uint32_t>(size);
  ++file_count_;
  return ArchiveResult<void>::Success();
}

ArchiveResult<void> CabWriter::WriteBytes(std::span<const std::byte> bytes) {
  if (bytes.size() > remaining_)
    return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::InvalidState, "CAB entry exceeds its declared size"));
  remaining_ -= static_cast<std::uint32_t>(bytes.size());
  while (!bytes.empty()) {
    const auto count = std::min<std::size_t>(bytes.size(), CabBlockSize - block_.size());
    block_.insert(block_.end(), bytes.begin(), bytes.begin() + count);
    bytes = bytes.subspan(count);
    if (block_.size() == CabBlockSize) {
      auto flushed = FlushBlock();
      if (!flushed.Succeeded())
        return flushed;
    }
  }
  return ArchiveResult<void>::Success();
}

ArchiveResult<void> CabWriter::End() {
  if (remaining_)
    return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::Io, "CAB entry ended before its declared size"));
  return ArchiveResult<void>::Success();
}

ArchiveResult<void> CabWriter::WriteOutput(std::span<const std::byte> bytes) {
  if (bytes.size() > std::numeric_limits<std::uint32_t>::max() - compressed_size_)
    return CabLimit();
  auto result = output_.WriteAt(compressed_size_, bytes);
  if (!result.Succeeded())
    return ArchiveResult<void>::Failure(IoFailure(std::move(result).Error()));
  compressed_size_ += static_cast<std::uint32_t>(bytes.size());
  return ArchiveResult<void>::Success();
}

ArchiveResult<void> CabWriter::FlushBlock() {
  if (block_.empty())
    return ArchiveResult<void>::Success();
  if (block_count_ == std::numeric_limits<std::uint16_t>::max())
    return CabLimit();
  if (!encoder_initialized_) {
    if (deflateInit2(&encoder_, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK)
      return CodecFailure();
    encoder_initialized_ = true;
  } else if (deflateReset(&encoder_) != Z_OK) {
    return CodecFailure();
  }
  if (!dictionary_.empty() && deflateSetDictionary(&encoder_, reinterpret_cast<const Bytef*>(dictionary_.data()),
                                                   static_cast<uInt>(dictionary_.size())) != Z_OK)
    return CodecFailure();

  Bytes compressed(deflateBound(&encoder_, static_cast<uLong>(block_.size())) + 2);
  compressed[0] = std::byte{'C'};
  compressed[1] = std::byte{'K'};
  encoder_.next_in = reinterpret_cast<Bytef*>(block_.data());
  encoder_.avail_in = static_cast<uInt>(block_.size());
  encoder_.next_out = reinterpret_cast<Bytef*>(compressed.data() + 2);
  encoder_.avail_out = static_cast<uInt>(compressed.size() - 2);
  if (deflate(&encoder_, Z_FINISH) != Z_STREAM_END)
    return CodecFailure();
  compressed.resize(compressed.size() - encoder_.avail_out);
  // MSZIP limits encoded blocks to 32 KiB plus 12 bytes, including the CK signature.
  if (compressed.size() > CabBlockSize + 12) {
    compressed = {std::byte{'C'}, std::byte{'K'}, std::byte{1}};
    Append16(compressed, static_cast<std::uint16_t>(block_.size()));
    Append16(compressed, static_cast<std::uint16_t>(block_.size() ^ 0xffff));
    compressed.insert(compressed.end(), block_.begin(), block_.end());
  }
  Bytes header;
  Append32(header, BlockChecksum(compressed, static_cast<std::uint16_t>(block_.size())));
  Append16(header, static_cast<std::uint16_t>(compressed.size()));
  Append16(header, static_cast<std::uint16_t>(block_.size()));
  auto written = WriteOutput(header);
  if (!written.Succeeded())
    return written;
  written = WriteOutput(compressed);
  if (!written.Succeeded())
    return written;
  dictionary_.swap(block_);
  block_.clear();
  ++block_count_;
  return ArchiveResult<void>::Success();
}

ArchiveResult<void> CabWriter::Finish() {
  if (!file_count_)
    return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::UnsupportedFormat, "CAB requires at least one file"));
  auto flushed = FlushBlock();
  if (!flushed.Succeeded())
    return flushed;
  const std::uint64_t header_size = 44 + files_.size();
  if (header_size + compressed_size_ > std::numeric_limits<std::uint32_t>::max())
    return CabLimit();

  // Move staged blocks backwards so their source is not overwritten by the header or earlier moves.
  Bytes buffer(ChunkSize);
  for (std::uint64_t end = compressed_size_; end;) {
    const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(end, buffer.size()));
    end -= count;
    std::size_t read = 0;
    while (read < count) {
      auto result = output_.ReadAt(end + read, std::span(buffer).subspan(read, count - read));
      if (!result.Succeeded())
        return ArchiveResult<void>::Failure(IoFailure(std::move(result).Error()));
      if (!result.Value())
        return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::Io, "CAB staging data ended unexpectedly"));
      read += result.Value();
    }
    auto written = output_.WriteAt(header_size + end, std::span<const std::byte>(buffer).first(count));
    if (!written.Succeeded())
      return ArchiveResult<void>::Failure(IoFailure(std::move(written).Error()));
  }

  Bytes header{std::byte{'M'}, std::byte{'S'}, std::byte{'C'}, std::byte{'F'}};
  Append32(header, 0);
  Append32(header, static_cast<std::uint32_t>(header_size + compressed_size_));
  Append32(header, 0);
  Append32(header, 44);
  Append32(header, 0);
  header.push_back(std::byte{3});
  header.push_back(std::byte{1});
  Append16(header, 1);
  Append16(header, file_count_);
  Append16(header, 0);
  Append16(header, 0);
  Append16(header, 0);
  Append32(header, static_cast<std::uint32_t>(header_size));
  Append16(header, block_count_);
  Append16(header, 1);
  header.insert(header.end(), files_.begin(), files_.end());
  auto written = output_.WriteAt(0, header);
  if (!written.Succeeded())
    return ArchiveResult<void>::Failure(IoFailure(std::move(written).Error()));
  return ArchiveResult<void>::Success();
}

} // namespace huxerui::archive::detail
#endif
