#include "archive_internal.h"

#if HUXERUI_ARCHIVE_ENABLE_GZIP
#include <zlib.h>
#endif
#if HUXERUI_ARCHIVE_ENABLE_ZSTD
#include <zstd.h>
#include <zstd_errors.h>
#endif
#if HUXERUI_ARCHIVE_ENABLE_XZ
#include <lzma.h>
#endif
#if HUXERUI_ARCHIVE_ENABLE_BZIP2
#include <bzlib.h>
#endif

#include <chrono>
#include <limits>

namespace huxerui::archive {
namespace {

using namespace detail;

enum class Direction { Compress, Decompress };

struct Step {
  std::size_t consumed;
  std::size_t produced;
  bool frame_complete;
};

class Codec {
public:
  Codec(CompressionFormat format, Direction direction) : format_(format), direction_(direction) {}

  ~Codec() {
#if HUXERUI_ARCHIVE_ENABLE_GZIP
    if (gzip_initialized_) {
      if (direction_ == Direction::Compress)
        deflateEnd(&gzip_);
      else
        inflateEnd(&gzip_);
    }
#endif
#if HUXERUI_ARCHIVE_ENABLE_XZ
    lzma_end(&xz_);
#endif
#if HUXERUI_ARCHIVE_ENABLE_BZIP2
    if (bzip2_initialized_) {
      if (direction_ == Direction::Compress)
        BZ2_bzCompressEnd(&bzip2_);
      else
        BZ2_bzDecompressEnd(&bzip2_);
    }
#endif
  }

  ArchiveResult<void> Initialize() {
    if (!IsCompressionFormat(format_))
      return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::InvalidArgument, "Invalid compression format"));
    if (!IsCompressionFormatSupported(format_))
      return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::UnsupportedFormat, "Compression format unavailable"));
    switch (format_) {
#if HUXERUI_ARCHIVE_ENABLE_GZIP
    case CompressionFormat::Gzip: {
      constexpr int gzip_window_bits = MAX_WBITS + 16;
      const int result = direction_ == Direction::Compress ? deflateInit2(&gzip_, Z_DEFAULT_COMPRESSION, Z_DEFLATED,
                                                                          gzip_window_bits, 8, Z_DEFAULT_STRATEGY)
                                                           : inflateInit2(&gzip_, gzip_window_bits);
      gzip_initialized_ = result == Z_OK;
      if (!gzip_initialized_)
        return ArchiveResult<void>::Failure(GzipFailure(result));
      break;
    }
#endif
#if HUXERUI_ARCHIVE_ENABLE_ZSTD
    case CompressionFormat::Zstd:
      if (direction_ == Direction::Compress) {
        zstd_encoder_.reset(ZSTD_createCCtx());
        if (!zstd_encoder_)
          return ArchiveResult<void>::Failure(AllocationFailed());
        const auto status = ZSTD_CCtx_setParameter(zstd_encoder_.get(), ZSTD_c_checksumFlag, 1);
        if (ZSTD_isError(status))
          return ArchiveResult<void>::Failure(ZstdFailure(status));
      } else {
        zstd_decoder_.reset(ZSTD_createDCtx());
        if (!zstd_decoder_)
          return ArchiveResult<void>::Failure(AllocationFailed());
        constexpr int max_window_log = 27;
        const auto status = ZSTD_DCtx_setParameter(zstd_decoder_.get(), ZSTD_d_windowLogMax, max_window_log);
        if (ZSTD_isError(status))
          return ArchiveResult<void>::Failure(ZstdFailure(status));
      }
      break;
#endif
#if HUXERUI_ARCHIVE_ENABLE_XZ
    case CompressionFormat::Xz: {
      constexpr std::uint64_t decoder_memory_limit = 128ull << 20;
      const auto status = direction_ == Direction::Compress
                              ? lzma_easy_encoder(&xz_, 6, LZMA_CHECK_CRC64)
                              : lzma_stream_decoder(&xz_, decoder_memory_limit, LZMA_CONCATENATED);
      if (status != LZMA_OK)
        return ArchiveResult<void>::Failure(XzFailure(status));
      break;
    }
#endif
#if HUXERUI_ARCHIVE_ENABLE_BZIP2
    case CompressionFormat::Bzip2: {
      const auto status = direction_ == Direction::Compress ? BZ2_bzCompressInit(&bzip2_, 9, 0, 30)
                                                            : BZ2_bzDecompressInit(&bzip2_, 0, 0);
      bzip2_initialized_ = status == BZ_OK;
      if (!bzip2_initialized_)
        return ArchiveResult<void>::Failure(Bzip2Failure(status));
      break;
    }
#endif
    default:
      return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::InvalidArgument, "Invalid compression format"));
    }
    return ArchiveResult<void>::Success();
  }

  ArchiveResult<Step> Transform(std::span<const std::byte> input, std::span<std::byte> output, bool eof) {
    switch (format_) {
#if HUXERUI_ARCHIVE_ENABLE_GZIP
    case CompressionFormat::Gzip:
      return TransformGzip(input, output, eof);
#endif
#if HUXERUI_ARCHIVE_ENABLE_ZSTD
    case CompressionFormat::Zstd:
      return TransformZstd(input, output, eof);
#endif
#if HUXERUI_ARCHIVE_ENABLE_XZ
    case CompressionFormat::Xz:
      return TransformXz(input, output, eof);
#endif
#if HUXERUI_ARCHIVE_ENABLE_BZIP2
    case CompressionFormat::Bzip2:
      return TransformBzip2(input, output, eof);
#endif
    default:
      return ArchiveResult<Step>::Failure(Error(ArchiveErrorCode::UnsupportedFormat, "Compression format unavailable"));
    }
  }

private:
#if HUXERUI_ARCHIVE_ENABLE_ZSTD
  ArchiveResult<Step> TransformZstd(std::span<const std::byte> input, std::span<std::byte> output, bool eof) {
    ZSTD_inBuffer source{input.data(), input.size(), 0};
    ZSTD_outBuffer destination{output.data(), output.size(), 0};
    const auto status =
        direction_ == Direction::Compress
            ? ZSTD_compressStream2(zstd_encoder_.get(), &destination, &source, eof ? ZSTD_e_end : ZSTD_e_continue)
            : ZSTD_decompressStream(zstd_decoder_.get(), &destination, &source);
    if (ZSTD_isError(status))
      return ArchiveResult<Step>::Failure(ZstdFailure(status));
    return ArchiveResult<Step>::Success(
        {source.pos, destination.pos, status == 0 && (direction_ == Direction::Decompress || eof)});
  }
#endif

  ArchiveError AllocationFailed() const {
    return Error(ArchiveErrorCode::Io, "Could not allocate a compression context");
  }

#if HUXERUI_ARCHIVE_ENABLE_GZIP
  ArchiveError GzipFailure(int status) const {
    if (status == Z_MEM_ERROR)
      return AllocationFailed();
    return Error(direction_ == Direction::Decompress ? ArchiveErrorCode::InvalidData : ArchiveErrorCode::Io,
                 gzip_.msg ? gzip_.msg : "gzip operation failed");
  }
#endif

#if HUXERUI_ARCHIVE_ENABLE_ZSTD
  ArchiveError ZstdFailure(std::size_t status) const {
    const auto code = ZSTD_getErrorCode(status);
    if (code == ZSTD_error_frameParameter_windowTooLarge) {
      return Error(ArchiveErrorCode::LimitExceeded, "Zstandard decoder window exceeds the supported limit");
    }
    if (code == ZSTD_error_memory_allocation)
      return AllocationFailed();
    return Error(direction_ == Direction::Decompress ? ArchiveErrorCode::InvalidData : ArchiveErrorCode::Io,
                 ZSTD_getErrorName(status));
  }
#endif

#if HUXERUI_ARCHIVE_ENABLE_GZIP
  ArchiveResult<Step> TransformGzip(std::span<const std::byte> input, std::span<std::byte> output, bool eof) {
    // Each gzip member has a separate trailer and checksum.
    if (gzip_member_complete_) {
      const int status = inflateReset(&gzip_);
      if (status != Z_OK)
        return ArchiveResult<Step>::Failure(GzipFailure(status));
    }
    gzip_.next_in = reinterpret_cast<Bytef*>(const_cast<std::byte*>(input.data()));
    gzip_.avail_in = static_cast<uInt>(input.size());
    gzip_.next_out = reinterpret_cast<Bytef*>(output.data());
    gzip_.avail_out = static_cast<uInt>(output.size());
    const int status =
        direction_ == Direction::Compress ? deflate(&gzip_, eof ? Z_FINISH : Z_NO_FLUSH) : inflate(&gzip_, Z_NO_FLUSH);
    if (status != Z_OK && status != Z_STREAM_END && status != Z_BUF_ERROR) {
      return ArchiveResult<Step>::Failure(GzipFailure(status));
    }
    gzip_member_complete_ = direction_ == Direction::Decompress && status == Z_STREAM_END;
    return ArchiveResult<Step>::Success(
        {input.size() - gzip_.avail_in, output.size() - gzip_.avail_out, status == Z_STREAM_END});
  }
#endif

#if HUXERUI_ARCHIVE_ENABLE_XZ
  ArchiveError XzFailure(lzma_ret status) const {
    if (status == LZMA_MEM_ERROR)
      return AllocationFailed();
    if (status == LZMA_MEMLIMIT_ERROR)
      return Error(ArchiveErrorCode::LimitExceeded, "XZ decoder memory limit exceeded");
    return Error(direction_ == Direction::Decompress ? ArchiveErrorCode::InvalidData : ArchiveErrorCode::Io,
                 "XZ operation failed (status " + std::to_string(status) + ")");
  }

  ArchiveResult<Step> TransformXz(std::span<const std::byte> input, std::span<std::byte> output, bool eof) {
    xz_.next_in = reinterpret_cast<const std::uint8_t*>(input.data());
    xz_.avail_in = input.size();
    xz_.next_out = reinterpret_cast<std::uint8_t*>(output.data());
    xz_.avail_out = output.size();
    const auto status = lzma_code(&xz_, eof ? LZMA_FINISH : LZMA_RUN);
    if (status != LZMA_OK && status != LZMA_STREAM_END && status != LZMA_BUF_ERROR)
      return ArchiveResult<Step>::Failure(XzFailure(status));
    return ArchiveResult<Step>::Success(
        {input.size() - xz_.avail_in, output.size() - xz_.avail_out, status == LZMA_STREAM_END});
  }
#endif

#if HUXERUI_ARCHIVE_ENABLE_BZIP2
  ArchiveError Bzip2Failure(int status) const {
    if (status == BZ_MEM_ERROR)
      return AllocationFailed();
    return Error(direction_ == Direction::Decompress ? ArchiveErrorCode::InvalidData : ArchiveErrorCode::Io,
                 "Bzip2 operation failed (status " + std::to_string(status) + ")");
  }

  ArchiveResult<Step> TransformBzip2(std::span<const std::byte> input, std::span<std::byte> output, bool eof) {
    if (bzip2_member_complete_) {
      BZ2_bzDecompressEnd(&bzip2_);
      bzip2_ = {};
      const auto status = BZ2_bzDecompressInit(&bzip2_, 0, 0);
      bzip2_initialized_ = status == BZ_OK;
      if (!bzip2_initialized_)
        return ArchiveResult<Step>::Failure(Bzip2Failure(status));
      bzip2_member_complete_ = false;
    }
    bzip2_.next_in = reinterpret_cast<char*>(const_cast<std::byte*>(input.data()));
    bzip2_.avail_in = static_cast<unsigned>(input.size());
    bzip2_.next_out = reinterpret_cast<char*>(output.data());
    bzip2_.avail_out = static_cast<unsigned>(output.size());
    const auto status = direction_ == Direction::Compress ? BZ2_bzCompress(&bzip2_, eof ? BZ_FINISH : BZ_RUN)
                                                          : BZ2_bzDecompress(&bzip2_);
    if (status != BZ_OK && status != BZ_RUN_OK && status != BZ_FINISH_OK && status != BZ_STREAM_END)
      return ArchiveResult<Step>::Failure(Bzip2Failure(status));
    bzip2_member_complete_ = direction_ == Direction::Decompress && status == BZ_STREAM_END;
    return ArchiveResult<Step>::Success(
        {input.size() - bzip2_.avail_in, output.size() - bzip2_.avail_out, status == BZ_STREAM_END});
  }
#endif

  CompressionFormat format_;
  Direction direction_;
#if HUXERUI_ARCHIVE_ENABLE_GZIP
  z_stream gzip_{};
  bool gzip_initialized_ = false;
  bool gzip_member_complete_ = false;
#endif
#if HUXERUI_ARCHIVE_ENABLE_ZSTD
  std::unique_ptr<ZSTD_CCtx, decltype(&ZSTD_freeCCtx)> zstd_encoder_{nullptr, ZSTD_freeCCtx};
  std::unique_ptr<ZSTD_DCtx, decltype(&ZSTD_freeDCtx)> zstd_decoder_{nullptr, ZSTD_freeDCtx};
#endif
#if HUXERUI_ARCHIVE_ENABLE_XZ
  lzma_stream xz_ = LZMA_STREAM_INIT;
#endif
#if HUXERUI_ARCHIVE_ENABLE_BZIP2
  bz_stream bzip2_{};
  bool bzip2_initialized_ = false;
  bool bzip2_member_complete_ = false;
#endif
};

class Transfer {
public:
  Transfer(CompressionFormat format, Direction direction, std::uint64_t limit)
      : codec(format, direction), direction_(direction), limit_(limit) {}

  ArchiveResult<std::size_t> Transform(std::span<const std::byte>& input, std::span<std::byte> output, bool eof) {
    if (eof && frame_complete_) {
      done = true;
      return ArchiveResult<std::size_t>::Success(0);
    }
    auto transformed = codec.Transform(input, output, eof);
    if (!transformed.Succeeded())
      return ArchiveResult<std::size_t>::Failure(std::move(transformed).Error());

    const auto& step = transformed.Value();
    input = input.subspan(step.consumed);
    frame_complete_ = step.frame_complete;
    done = eof && frame_complete_;
    needs_input = !eof && input.empty() && (frame_complete_ || step.produced < output.size());
    if (!done && !needs_input && step.consumed == 0 && step.produced == 0) {
      return ArchiveResult<std::size_t>::Failure(
          Error(direction_ == Direction::Decompress ? ArchiveErrorCode::InvalidData : ArchiveErrorCode::Io,
                direction_ == Direction::Decompress ? "Compressed stream ended before its trailer"
                                                    : "Encoder made no progress"));
    }
    if (step.produced > limit_ - written) {
      return ArchiveResult<std::size_t>::Failure(
          Error(ArchiveErrorCode::LimitExceeded, "Compression output limit exceeded"));
    }
    written += step.produced;
    return ArchiveResult<std::size_t>::Success(step.produced);
  }

  Codec codec;
  bool needs_input = true;
  bool done = false;
  std::uint64_t written = 0;

private:
  Direction direction_;
  std::uint64_t limit_;
  bool frame_complete_ = false;
};

using ByteCount = ArchiveResult<std::uint64_t>;
constexpr auto Unlimited = std::numeric_limits<std::uint64_t>::max();

ByteCount Run(InputStream input, OutputStream output, CompressionFormat format, Direction direction,
              std::uint64_t limit) {
  Transfer transfer(format, direction, limit);
  auto initialized = transfer.codec.Initialize();
  if (!initialized.Succeeded())
    return ByteCount::Failure(std::move(initialized).Error());

  Bytes incoming(ChunkSize);
  Bytes outgoing(ChunkSize);
  std::span<const std::byte> pending;
  bool eof = false;
  while (!transfer.done) {
    if (transfer.needs_input) {
      auto result = input.Read(incoming);
      if (!result.Succeeded())
        return ByteCount::Failure(IoFailure(std::move(result).Error()));
      pending = std::span(incoming).first(result.Value());
      eof = pending.empty();
    }
    auto result = transfer.Transform(pending, outgoing, eof);
    if (!result.Succeeded())
      return ByteCount::Failure(std::move(result).Error());
    if (result.Value() != 0) {
      auto written = output.Write(std::span(outgoing).first(result.Value()));
      if (!written.Succeeded())
        return ByteCount::Failure(IoFailure(std::move(written).Error()));
    }
  }
  auto closed = output.Close();
  if (!closed.Succeeded())
    return ByteCount::Failure(IoFailure(std::move(closed).Error()));
  return ByteCount::Success(transfer.written);
}

Task<ByteCount> RunAsync(AsyncInputStream input, AsyncOutputStream output, CompressionFormat format,
                         Direction direction, std::uint64_t limit) {
  Transfer transfer(format, direction, limit);
  auto initialized = transfer.codec.Initialize();
  if (!initialized.Succeeded())
    co_return ByteCount::Failure(std::move(initialized).Error());

  Bytes incoming;
  std::span<const std::byte> pending;
  bool eof = false;
  std::size_t iterations = 0;
  while (!transfer.done) {
    if (++iterations == 64) {
      // Bound synchronous coroutine chains and let the UI process pending work.
      iterations = 0;
      co_await Delay(std::chrono::milliseconds(0));
    }
    if (transfer.needs_input) {
      auto result = co_await input.ReadAsync(ChunkSize);
      if (!result.Succeeded())
        co_return ByteCount::Failure(IoFailure(std::move(result).Error()));
      incoming = std::move(result).Value();
      pending = incoming;
      eof = pending.empty();
    }
    Bytes outgoing(ChunkSize);
    auto result = transfer.Transform(pending, outgoing, eof);
    if (!result.Succeeded())
      co_return ByteCount::Failure(std::move(result).Error());
    if (result.Value() != 0) {
      outgoing.resize(result.Value());
      auto written = co_await output.WriteAsync(std::move(outgoing));
      if (!written.Succeeded())
        co_return ByteCount::Failure(IoFailure(std::move(written).Error()));
    }
  }
  auto closed = co_await output.CloseAsync();
  if (!closed.Succeeded())
    co_return ByteCount::Failure(IoFailure(std::move(closed).Error()));
  co_return ByteCount::Success(transfer.written);
}

} // namespace

ArchiveResult<std::uint64_t> CompressStream(InputStream input, OutputStream output, CompressionFormat format) {
  return Run(std::move(input), std::move(output), format, Direction::Compress, Unlimited);
}

Task<ArchiveResult<std::uint64_t>> CompressStreamAsync(AsyncInputStream input, AsyncOutputStream output,
                                                       CompressionFormat format) {
  return RunAsync(std::move(input), std::move(output), format, Direction::Compress, Unlimited);
}

ArchiveResult<std::uint64_t> DecompressStream(InputStream input, OutputStream output, CompressionFormat format,
                                              std::uint64_t max_output_bytes) {
  return Run(std::move(input), std::move(output), format, Direction::Decompress, max_output_bytes);
}

Task<ArchiveResult<std::uint64_t>> DecompressStreamAsync(AsyncInputStream input, AsyncOutputStream output,
                                                         CompressionFormat format, std::uint64_t max_output_bytes) {
  return RunAsync(std::move(input), std::move(output), format, Direction::Decompress, max_output_bytes);
}

} // namespace huxerui::archive
