#include "archive_file.h"
#include "archive_source.h"
#include "zip_reader.h"

#include <algorithm>
#include <cstdio>
#include <limits>
#include <map>
#include <type_traits>
#include <unordered_set>

namespace huxerui::archive {
namespace {

using namespace detail;
using ReadHandle = std::unique_ptr<struct archive, decltype(&archive_read_free)>;

struct SessionInput {
  explicit SessionInput(std::shared_ptr<SharedInputSource> input_source)
      : source(std::move(input_source)), memory(source->MemoryView()),
        size(static_cast<la_int64_t>(source->Size())) {}

  std::shared_ptr<SharedInputSource> source;
  std::span<const std::byte> memory;
  la_int64_t size = 0;
  la_int64_t position = 0;
  Bytes buffer;
  std::optional<IoError> error;
};

la_ssize_t ReadInput(struct archive*, void* data, const void** buffer) {
  auto& input = *static_cast<SessionInput*>(data);
  const auto available = input.size - input.position;
  if (available == 0)
    return 0;
  if (!input.memory.empty()) {
    const auto count = static_cast<std::size_t>(std::min<la_int64_t>(available, ChunkSize));
    *buffer = input.memory.data() + static_cast<std::size_t>(input.position);
    input.position += static_cast<la_int64_t>(count);
    return static_cast<la_ssize_t>(count);
  }
  if (input.buffer.empty())
    input.buffer.resize(ChunkSize);
  const auto size = static_cast<std::size_t>(std::min<la_int64_t>(available, input.buffer.size()));
  auto result = input.source->ReadAt(static_cast<std::uint64_t>(input.position), std::span(input.buffer).first(size));
  if (!result.Succeeded()) {
    input.error = std::move(result).Error();
    return -1;
  }
  *buffer = input.buffer.data();
  input.position += static_cast<la_int64_t>(result.Value());
  return static_cast<la_ssize_t>(result.Value());
}

la_int64_t SkipInput(struct archive*, void* data, la_int64_t count) {
  if (count <= 0)
    return 0;
  auto& input = *static_cast<SessionInput*>(data);
  const auto skipped = std::min(count, input.size - input.position);
  input.position += skipped;
  return skipped;
}

la_int64_t SeekInput(struct archive*, void* data, la_int64_t offset, int origin) {
  auto& input = *static_cast<SessionInput*>(data);
  la_int64_t base = 0;
  switch (origin) {
  case SEEK_SET:
    break;
  case SEEK_CUR:
    base = input.position;
    break;
  case SEEK_END:
    base = input.size;
    break;
  default:
    return ARCHIVE_FAILED;
  }
  if (offset < -base || offset > input.size - base)
    return ARCHIVE_FAILED;
  input.position = base + offset;
  return input.position;
}

bool SupportedArchive(struct archive* handle) {
  const int format = archive_format(handle) & ARCHIVE_FORMAT_BASE_MASK;
  const int filter = archive_filter_code(handle, 0);
  if (archive_filter_count(handle) != (filter == ARCHIVE_FILTER_NONE ? 1 : 2))
    return false;
  std::optional<ArchiveFormat> detected;
  if (filter == ARCHIVE_FILTER_NONE) {
    switch (format) {
    case ARCHIVE_FORMAT_ZIP:
      detected = ArchiveFormat::Zip;
      break;
    case ARCHIVE_FORMAT_TAR:
      detected = ArchiveFormat::Tar;
      break;
    case ARCHIVE_FORMAT_7ZIP:
      detected = ArchiveFormat::SevenZip;
      break;
    case ARCHIVE_FORMAT_RAR:
    case ARCHIVE_FORMAT_RAR_V5:
      detected = ArchiveFormat::Rar;
      break;
    case ARCHIVE_FORMAT_CAB:
      detected = ArchiveFormat::Cab;
      break;
    }
  } else if (format == ARCHIVE_FORMAT_TAR) {
    switch (filter) {
    case ARCHIVE_FILTER_GZIP:
      detected = ArchiveFormat::TarGzip;
      break;
    case ARCHIVE_FILTER_ZSTD:
      detected = ArchiveFormat::TarZstd;
      break;
    case ARCHIVE_FILTER_XZ:
      detected = ArchiveFormat::TarXz;
      break;
    case ARCHIVE_FILTER_BZIP2:
      detected = ArchiveFormat::TarBzip2;
      break;
    }
  }
  return detected && GetArchiveCapabilities(*detected).can_read;
}

struct ReaderSession {
  explicit ReaderSession(std::shared_ptr<SharedInputSource> source) : input(std::move(source)) {}

  SessionInput input;
  ReadHandle handle{archive_read_new(), archive_read_free};

  ArchiveError Failure(ArchiveErrorCode code = ArchiveErrorCode::InvalidData) const {
    if (input.error)
      return IoFailure(*input.error);
    if (archive_format(handle.get()) != 0 && archive_read_has_encrypted_entries(handle.get()) > 0)
      return Error(ArchiveErrorCode::UnsupportedFormat, "Encrypted entries are unsupported");
    return ArchiveFailure(handle.get(), code, "Could not read the archive");
  }

  ArchiveResult<void> Open() {
    input.position = 0;
    input.error.reset();
    if (!handle)
      return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::Io, "Could not allocate an archive reader"));
    if (
#if HUXERUI_ARCHIVE_ENABLE_ZIP
        archive_read_support_format_zip_seekable(handle.get()) != ARCHIVE_OK ||
#endif
#if HUXERUI_ARCHIVE_ENABLE_TAR
        archive_read_support_format_tar(handle.get()) != ARCHIVE_OK ||
#endif
#if HUXERUI_ARCHIVE_ENABLE_7Z
        archive_read_support_format_7zip(handle.get()) != ARCHIVE_OK ||
#endif
#if HUXERUI_ARCHIVE_ENABLE_RAR
        archive_read_support_format_rar(handle.get()) != ARCHIVE_OK ||
        archive_read_support_format_rar5(handle.get()) != ARCHIVE_OK ||
#endif
#if HUXERUI_ARCHIVE_ENABLE_CAB
        archive_read_support_format_cab(handle.get()) != ARCHIVE_OK ||
#endif
#if HUXERUI_ARCHIVE_ENABLE_GZIP
        archive_read_support_filter_gzip(handle.get()) != ARCHIVE_OK ||
#endif
#if HUXERUI_ARCHIVE_ENABLE_ZSTD
        archive_read_support_filter_zstd(handle.get()) != ARCHIVE_OK ||
#endif
#if HUXERUI_ARCHIVE_ENABLE_XZ
        archive_read_support_filter_xz(handle.get()) != ARCHIVE_OK ||
#endif
#if HUXERUI_ARCHIVE_ENABLE_BZIP2
        archive_read_support_filter_bzip2(handle.get()) != ARCHIVE_OK ||
#endif
        archive_read_set_seek_callback(handle.get(), SeekInput) != ARCHIVE_OK) {
      return ArchiveResult<void>::Failure(Failure(ArchiveErrorCode::UnsupportedFormat));
    }
    if (archive_read_open2(handle.get(), &input, nullptr, ReadInput, SkipInput, nullptr) != ARCHIVE_OK) {
      return ArchiveResult<void>::Failure(Failure(
          archive_format(handle.get()) == 0 ? ArchiveErrorCode::UnsupportedFormat : ArchiveErrorCode::InvalidData));
    }
    return ArchiveResult<void>::Success();
  }

  ArchiveResult<archive_entry*> Next() {
    archive_entry* entry = nullptr;
    const int status = archive_read_next_header(handle.get(), &entry);
    if (status != ARCHIVE_OK && status != ARCHIVE_EOF)
      return ArchiveResult<archive_entry*>::Failure(Failure());
    if (!SupportedArchive(handle.get())) {
      return ArchiveResult<archive_entry*>::Failure(
          Error(ArchiveErrorCode::UnsupportedFormat, "The archive format or filter is unsupported"));
    }
    if (status == ARCHIVE_OK && archive_entry_is_encrypted(entry)) {
      return ArchiveResult<archive_entry*>::Failure(
          Error(ArchiveErrorCode::UnsupportedFormat, "Encrypted entries are unsupported"));
    }
    return ArchiveResult<archive_entry*>::Success(status == ARCHIVE_EOF ? nullptr : entry);
  }
};

// The returned view borrows the current entry and must stay within its visit.
ArchiveResult<std::string_view> EntryPath(archive_entry* entry) {
  const char* path = archive_entry_pathname_utf8(entry);
  if (!path || !*path)
    return ArchiveResult<std::string_view>::Failure(Error(ArchiveErrorCode::InvalidData, "Entry has no UTF-8 path"));
  return ArchiveResult<std::string_view>::Success(path);
}

IoError MapArchiveErrorToIo(ArchiveError error) {
  if (error.io_error)
    return std::move(*error.io_error);
  if (error.code == ArchiveErrorCode::LimitExceeded)
    return {IoErrorCode::TooLarge, std::move(error.message)};
  return {IoErrorCode::Io, std::move(error.message)};
}

struct LibarchiveEntryStream {
  LibarchiveEntryStream(std::shared_ptr<SharedInputSource> source, std::uint64_t max_output_bytes)
      : session(std::move(source)), remaining(max_output_bytes) {}

  ReaderSession session;
  std::uint64_t remaining = 0;
  bool eof = false;

  ArchiveResult<void> PositionTo(std::size_t entry_index, std::uint64_t max_entries) {
    const Utf8Locale locale;
    auto opened = session.Open();
    if (!opened.Succeeded())
      return opened;
    for (std::uint64_t count = 0;; ++count) {
      auto next = session.Next();
      if (!next.Succeeded())
        return ArchiveResult<void>::Failure(std::move(next).Error());
      auto* entry = next.Value();
      if (!entry)
        return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::EntryNotFound, "Archive entry was not found"));
      if (count == max_entries) {
        return ArchiveResult<void>::Failure(
            Error(ArchiveErrorCode::LimitExceeded, "Archive entry count limit exceeded"));
      }
      auto path = EntryPath(entry);
      if (!path.Succeeded())
        return ArchiveResult<void>::Failure(std::move(path).Error());
      if (count == entry_index) {
        if (GetEntryKind(entry) != EntryKind::File) {
          return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::UnsafeEntry, "Entry is not an ordinary file"));
        }
        return ArchiveResult<void>::Success();
      }
    }
  }

  IoResult<std::size_t> Read(std::span<std::byte> buffer) {
    if (eof)
      return IoResult<std::size_t>::Success(0);
    if (remaining == 0) {
      std::byte probe{};
      const auto count = archive_read_data(session.handle.get(), &probe, 1);
      if (count < 0)
        return IoResult<std::size_t>::Failure(MapArchiveErrorToIo(session.Failure()));
      if (count > 0)
        return IoResult<std::size_t>::Failure({IoErrorCode::TooLarge, "Archive output limit exceeded"});
      eof = true;
      return IoResult<std::size_t>::Success(0);
    }
    const auto want = static_cast<std::size_t>(std::min<std::uint64_t>(buffer.size(), remaining));
    const auto count = archive_read_data(session.handle.get(), buffer.data(), want);
    if (count < 0)
      return IoResult<std::size_t>::Failure(MapArchiveErrorToIo(session.Failure()));
    if (count == 0) {
      eof = true;
      return IoResult<std::size_t>::Success(0);
    }
    remaining -= static_cast<std::uint64_t>(count);
    return IoResult<std::size_t>::Success(static_cast<std::size_t>(count));
  }
};

template <class Sink> ArchiveResult<void> CopyEntryData(ReaderSession& session, std::uint64_t& remaining, Sink&& sink) {
  Bytes buffer(ChunkSize);
  std::uint64_t offset = 0;
  while (true) {
    const auto count = archive_read_data(session.handle.get(), buffer.data(), buffer.size());
    if (count < 0)
      return ArchiveResult<void>::Failure(session.Failure());
    if (count == 0)
      return ArchiveResult<void>::Success();
    const auto size = static_cast<std::size_t>(count);
    if (size > remaining)
      return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::LimitExceeded, "Archive output limit exceeded"));
    auto written = sink(offset, std::span<const std::byte>(buffer).first(size));
    if (!written.Succeeded())
      return written;
    offset += size;
    remaining -= size;
  }
}

ArchiveResult<void> WriteExtractedFile(ReaderSession& session, const File& destination, std::uint64_t& remaining) {
  const auto path = FilePath(destination);
  auto status = PathStatus(path);
  if (!status.Succeeded())
    return ArchiveResult<void>::Failure(std::move(status).Error());
  if (std::filesystem::exists(status.Value())) {
    return ArchiveResult<void>::Failure(FileSystemError(path, std::make_error_code(std::errc::file_exists)));
  }
  auto opened = destination.OpenRandomAccess(FileAccessMode::WriteOnly, FileOpenMode::CreateNew);
  if (!opened.Succeeded())
    return ArchiveResult<void>::Failure(IoFailure(std::move(opened).Error()));

  auto result = [&]() -> ArchiveResult<void> {
    auto output = std::move(opened).Value();
    auto copied = CopyEntryData(session, remaining, [&](std::uint64_t offset, std::span<const std::byte> bytes) {
      auto written = output.WriteAt(offset, bytes);
      if (!written.Succeeded())
        return ArchiveResult<void>::Failure(IoFailure(std::move(written).Error()));
      return ArchiveResult<void>::Success();
    });
    if (!copied.Succeeded())
      return copied;
    auto closed = output.Close();
    if (!closed.Succeeded())
      return ArchiveResult<void>::Failure(IoFailure(std::move(closed).Error()));
    return ArchiveResult<void>::Success();
  }();
  if (!result.Succeeded())
    (void)destination.Delete();
  return result;
}

ArchiveResult<void> ExtractCurrentEntry(ReaderSession& session, archive_entry* entry, std::string_view path,
                                        const std::filesystem::path& root, std::uint64_t& remaining) {
  const auto kind = GetEntryKind(entry);
  const auto safe = SafeEntryPath(path);
  if (!safe || kind == EntryKind::Other || (safe->empty() && kind != EntryKind::Directory)) {
    return ArchiveResult<void>::Failure(
        Error(ArchiveErrorCode::UnsafeEntry, std::string("Unsafe archive entry: ").append(path)));
  }
  if (safe->empty())
    return ArchiveResult<void>::Success();

  const auto relative = Utf8Path(*safe);
  auto result = CreateEntryDirectories(root, kind == EntryKind::Directory ? relative : relative.parent_path());
  if (!result.Succeeded())
    return result;
  if (kind == EntryKind::File)
    return WriteExtractedFile(session, File((root / relative).u8string()), remaining);
  return ArchiveResult<void>::Success();
}

} // namespace

struct ArchiveReader::Impl {
  Impl(std::shared_ptr<SharedInputSource> input_source, ArchiveReadOptions read_options)
      : source(std::move(input_source)), options(read_options) {}

  std::shared_ptr<SharedInputSource> source;
  ArchiveReadOptions options;
#if HUXERUI_ARCHIVE_ENABLE_ZIP
  std::unique_ptr<ZipIndexReader> zip;
#endif

  template <class Operation> ArchiveResult<void> Visit(Operation&& operation) {
    const Utf8Locale locale;
    ReaderSession session(source);
    auto opened = session.Open();
    if (!opened.Succeeded())
      return opened;
    for (std::uint64_t count = 0;; ++count) {
      auto next = session.Next();
      if (!next.Succeeded())
        return ArchiveResult<void>::Failure(std::move(next).Error());
      auto* entry = next.Value();
      if (!entry)
        return ArchiveResult<void>::Success();
      if (count == options.max_entries) {
        return ArchiveResult<void>::Failure(
            Error(ArchiveErrorCode::LimitExceeded, "Archive entry count limit exceeded"));
      }
      auto path = EntryPath(entry);
      if (!path.Succeeded())
        return ArchiveResult<void>::Failure(std::move(path).Error());
      if constexpr (std::is_void_v<decltype(operation(session, entry, path.Value()))>) {
        operation(session, entry, path.Value());
      } else {
        auto result = operation(session, entry, path.Value());
        if (!result.Succeeded())
          return ArchiveResult<void>::Failure(std::move(result).Error());
        if (result.Value())
          return ArchiveResult<void>::Success();
      }
    }
  }

  ArchiveResult<std::size_t> ResolveStrictPathIndex(std::string_view entry_path) {
    if (entry_path.empty() || entry_path.find('\0') != std::string_view::npos) {
      return ArchiveResult<std::size_t>::Failure(Error(ArchiveErrorCode::InvalidArgument, "Invalid archive entry path"));
    }
    std::optional<std::pair<std::size_t, EntryKind>> match;
    std::size_t current_index = 0;
    auto scan = Visit([&](ReaderSession&, archive_entry* entry, std::string_view path) -> ArchiveResult<bool> {
      const std::size_t index = current_index++;
      if (path == entry_path) {
        if (match) {
          return ArchiveResult<bool>::Failure(
              Error(ArchiveErrorCode::DuplicateEntryPath, "Archive contains multiple entries at this path"));
        }
        match = {index, GetEntryKind(entry)};
      }
      return ArchiveResult<bool>::Success(false);
    });
    if (!scan.Succeeded())
      return ArchiveResult<std::size_t>::Failure(std::move(scan).Error());
    if (!match)
      return ArchiveResult<std::size_t>::Failure(Error(ArchiveErrorCode::EntryNotFound, "Archive entry was not found"));
    const auto safe = SafeEntryPath(entry_path);
    if (match->second != EntryKind::File || !safe || safe->empty()) {
      return ArchiveResult<std::size_t>::Failure(
          Error(ArchiveErrorCode::UnsafeEntry, "Entry is not a safe ordinary file"));
    }
    return ArchiveResult<std::size_t>::Success(match->first);
  }

  template <class Operation> ArchiveResult<void> WithEntry(std::string_view entry_path, Operation&& operation) {
    auto resolved = ResolveStrictPathIndex(entry_path);
    if (!resolved.Succeeded())
      return ArchiveResult<void>::Failure(std::move(resolved).Error());

    auto remaining = options.max_output_bytes;
    bool found = false;
    auto result =
        Visit([&](ReaderSession& session, archive_entry* entry, std::string_view path) -> ArchiveResult<bool> {
          if (path != entry_path)
            return ArchiveResult<bool>::Success(false);
          if (GetEntryKind(entry) != EntryKind::File)
            return ArchiveResult<bool>::Failure(Error(ArchiveErrorCode::UnsafeEntry, "Entry kind changed"));
          auto processed = operation(session, remaining);
          if (!processed.Succeeded())
            return ArchiveResult<bool>::Failure(std::move(processed).Error());
          found = true;
          return ArchiveResult<bool>::Success(true);
        });
    if (result.Succeeded() && !found)
      return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::EntryNotFound, "Archive entry was not found"));
    return result;
  }

  ArchiveResult<InputStream> OpenLibarchiveStreamAt(std::size_t entry_index) {
    auto state = std::make_shared<LibarchiveEntryStream>(source, options.max_output_bytes);
    auto positioned = state->PositionTo(entry_index, options.max_entries);
    if (!positioned.Succeeded())
      return ArchiveResult<InputStream>::Failure(std::move(positioned).Error());
    return ArchiveResult<InputStream>::Success(InputStream::FromReader(
        [state = std::move(state)](std::span<std::byte> buffer) mutable -> IoResult<std::size_t> {
          return state->Read(buffer);
        }));
  }

  static ArchiveResult<ArchiveReader> OpenFromSource(std::shared_ptr<SharedInputSource> input_source,
                                                     ArchiveReadOptions options) {
    if (input_source->Size() > static_cast<std::uint64_t>(std::numeric_limits<la_int64_t>::max())) {
      return ArchiveResult<ArchiveReader>::Failure(
          Error(ArchiveErrorCode::LimitExceeded, "Archive input size is unavailable or out of range"));
    }
    auto impl = std::make_unique<Impl>(std::move(input_source), options);
#if HUXERUI_ARCHIVE_ENABLE_ZIP
    auto indexed = ZipIndexReader::TryOpen(impl->source, options);
    if (!indexed.Succeeded())
      return ArchiveResult<ArchiveReader>::Failure(std::move(indexed).Error());
    if (indexed.Value()) {
      impl->zip = std::move(indexed).Value();
      return ArchiveResult<ArchiveReader>::Success(ArchiveReader(std::move(impl)));
    }
#endif
    const Utf8Locale locale;
    ReaderSession session(impl->source);
    auto ready = session.Open();
    if (!ready.Succeeded())
      return ArchiveResult<ArchiveReader>::Failure(std::move(ready).Error());
    auto first = session.Next();
    if (!first.Succeeded())
      return ArchiveResult<ArchiveReader>::Failure(std::move(first).Error());
    return ArchiveResult<ArchiveReader>::Success(ArchiveReader(std::move(impl)));
  }
};

ArchiveResult<ArchiveReader> ArchiveReader::Open(const File& source, ArchiveReadOptions options) {
  auto opened = source.OpenRandomAccess();
  if (!opened.Succeeded())
    return ArchiveResult<ArchiveReader>::Failure(IoFailure(std::move(opened).Error()));
  return Open(std::move(opened).Value(), options);
}

ArchiveResult<ArchiveReader> ArchiveReader::Open(RandomAccessStream source, ArchiveReadOptions options) {
  auto size = source.Size();
  if (!size.Succeeded())
    return ArchiveResult<ArchiveReader>::Failure(IoFailure(std::move(size).Error()));
  if (!size.Value() || *size.Value() > static_cast<std::uint64_t>(std::numeric_limits<la_int64_t>::max())) {
    return ArchiveResult<ArchiveReader>::Failure(
        Error(ArchiveErrorCode::LimitExceeded, "Archive input size is unavailable or out of range"));
  }
  auto shared = std::make_shared<SharedInputSource>(std::move(source), *size.Value());
  return Impl::OpenFromSource(std::move(shared), options);
}

ArchiveResult<ArchiveReader> ArchiveReader::Open(BufferReference source, ArchiveReadOptions options) {
  auto shared = std::make_shared<SharedInputSource>(std::move(source));
  return Impl::OpenFromSource(std::move(shared), options);
}

ArchiveResult<ArchiveReader> ArchiveReader::Open(Bytes source, ArchiveReadOptions options) {
  auto owned = std::make_shared<Bytes>(std::move(source));
  BufferReference reference(*owned, owned);
  return Open(std::move(reference), options);
}

ArchiveReader::ArchiveReader(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}
ArchiveReader::ArchiveReader(ArchiveReader&&) noexcept = default;
ArchiveReader& ArchiveReader::operator=(ArchiveReader&&) noexcept = default;
ArchiveReader::~ArchiveReader() = default;

ArchiveResult<std::vector<ArchiveEntry>> ArchiveReader::ListEntries() {
  if (!impl_)
    return ArchiveResult<std::vector<ArchiveEntry>>::Failure(
        Error(ArchiveErrorCode::InvalidState, "Archive reader has been moved"));
#if HUXERUI_ARCHIVE_ENABLE_ZIP
  if (impl_->zip)
    return impl_->zip->ListEntries();
#endif
  std::vector<ArchiveEntry> entries;
  auto result = impl_->Visit([&](ReaderSession&, archive_entry* entry, std::string_view path) {
    std::optional<std::uint64_t> size;
    if (archive_entry_size_is_set(entry) && archive_entry_size(entry) >= 0) {
      size = static_cast<std::uint64_t>(archive_entry_size(entry));
    }
    entries.push_back({std::string(path), GetEntryKind(entry), size});
  });
  if (!result.Succeeded())
    return ArchiveResult<std::vector<ArchiveEntry>>::Failure(std::move(result).Error());
  return ArchiveResult<std::vector<ArchiveEntry>>::Success(std::move(entries));
}

ArchiveResult<Bytes> ArchiveReader::ReadEntry(std::string_view entry_path) {
  if (!impl_)
    return ArchiveResult<Bytes>::Failure(Error(ArchiveErrorCode::InvalidState, "Archive reader has been moved"));
#if HUXERUI_ARCHIVE_ENABLE_ZIP
  if (impl_->zip)
    return impl_->zip->ReadEntry(entry_path);
#endif
  Bytes bytes;
  auto result = impl_->WithEntry(entry_path, [&](ReaderSession& session, std::uint64_t& remaining) {
    return CopyEntryData(session, remaining, [&](std::uint64_t, std::span<const std::byte> chunk) {
      if (chunk.size() > bytes.max_size() - bytes.size())
        return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::LimitExceeded, "Entry cannot fit in memory"));
      bytes.insert(bytes.end(), chunk.begin(), chunk.end());
      return ArchiveResult<void>::Success();
    });
  });
  if (!result.Succeeded())
    return ArchiveResult<Bytes>::Failure(std::move(result).Error());
  return ArchiveResult<Bytes>::Success(std::move(bytes));
}

ArchiveResult<Bytes> ArchiveReader::ReadEntryAt(std::size_t entry_index) {
  if (!impl_)
    return ArchiveResult<Bytes>::Failure(Error(ArchiveErrorCode::InvalidState, "Archive reader has been moved"));
#if HUXERUI_ARCHIVE_ENABLE_ZIP
  if (impl_->zip)
    return impl_->zip->ReadEntryAt(entry_index);
#endif
  Bytes bytes;
  auto remaining = impl_->options.max_output_bytes;
  std::size_t current_index = 0;
  bool found = false;
  auto result = impl_->Visit([&](ReaderSession& session, archive_entry* entry, std::string_view) -> ArchiveResult<bool> {
    if (current_index++ != entry_index)
      return ArchiveResult<bool>::Success(false);
    if (GetEntryKind(entry) != EntryKind::File)
      return ArchiveResult<bool>::Failure(Error(ArchiveErrorCode::UnsafeEntry, "Entry is not an ordinary file"));
    auto copied = CopyEntryData(session, remaining, [&](std::uint64_t, std::span<const std::byte> chunk) {
      if (chunk.size() > bytes.max_size() - bytes.size())
        return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::LimitExceeded, "Entry cannot fit in memory"));
      bytes.insert(bytes.end(), chunk.begin(), chunk.end());
      return ArchiveResult<void>::Success();
    });
    if (!copied.Succeeded())
      return ArchiveResult<bool>::Failure(std::move(copied).Error());
    found = true;
    return ArchiveResult<bool>::Success(true);
  });
  if (!result.Succeeded())
    return ArchiveResult<Bytes>::Failure(std::move(result).Error());
  if (!found)
    return ArchiveResult<Bytes>::Failure(Error(ArchiveErrorCode::EntryNotFound, "Archive entry was not found"));
  return ArchiveResult<Bytes>::Success(std::move(bytes));
}

ArchiveResult<InputStream> ArchiveReader::OpenEntryStream(std::string_view entry_path) {
  if (!impl_)
    return ArchiveResult<InputStream>::Failure(Error(ArchiveErrorCode::InvalidState, "Archive reader has been moved"));
#if HUXERUI_ARCHIVE_ENABLE_ZIP
  if (impl_->zip)
    return impl_->zip->OpenEntryStream(entry_path);
#endif
  auto resolved = impl_->ResolveStrictPathIndex(entry_path);
  if (!resolved.Succeeded())
    return ArchiveResult<InputStream>::Failure(std::move(resolved).Error());
  return impl_->OpenLibarchiveStreamAt(resolved.Value());
}

ArchiveResult<InputStream> ArchiveReader::OpenEntryStreamAt(std::size_t entry_index) {
  if (!impl_)
    return ArchiveResult<InputStream>::Failure(Error(ArchiveErrorCode::InvalidState, "Archive reader has been moved"));
#if HUXERUI_ARCHIVE_ENABLE_ZIP
  if (impl_->zip)
    return impl_->zip->OpenEntryStreamAt(entry_index);
#endif
  return impl_->OpenLibarchiveStreamAt(entry_index);
}

ArchiveResult<void> ArchiveReader::ExtractEntry(std::string_view entry_path, const File& destination) {
  if (!impl_)
    return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::InvalidState, "Archive reader has been moved"));
#if HUXERUI_ARCHIVE_ENABLE_ZIP
  if (impl_->zip)
    return impl_->zip->ExtractEntry(entry_path, destination);
#endif
  return impl_->WithEntry(entry_path, [&](ReaderSession& session, std::uint64_t& remaining) {
    const auto output_path = FilePath(destination);
    auto parent = ResolveDirectory(output_path.parent_path());
    if (!parent.Succeeded())
      return ArchiveResult<void>::Failure(std::move(parent).Error());
    const File output((parent.Value() / output_path.filename()).u8string());
    return WriteExtractedFile(session, output, remaining);
  });
}

ArchiveResult<void> ArchiveReader::ExtractEntries(std::span<const std::string_view> entry_paths,
                                                  const File& destination_directory) {
  if (!impl_)
    return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::InvalidState, "Archive reader has been moved"));
#if HUXERUI_ARCHIVE_ENABLE_ZIP
  if (impl_->zip)
    return impl_->zip->ExtractEntries(entry_paths, destination_directory);
#endif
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
  auto remaining = impl_->options.max_output_bytes;
  std::unordered_set<std::string> extracted_paths;
  auto result = impl_->Visit([&](ReaderSession& session, archive_entry* entry, std::string_view path) -> ArchiveResult<bool> {
    const auto safe = SafeEntryPath(path);
    auto prefix = safe ? std::string_view(*safe) : path;
    while (prefix.starts_with("./"))
      prefix.remove_prefix(2);
    const auto output_path = prefix;
    bool selected = false;
    // Match ancestors before seeing their directory headers, including implicit directories.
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
      return ArchiveResult<bool>::Success(false);
    if (!extracted_paths.emplace(output_path).second) {
      return ArchiveResult<bool>::Failure(Error(
          ArchiveErrorCode::DuplicateEntryPath, std::string("Archive contains multiple entries at path: ").append(path)));
    }
    auto extracted = ExtractCurrentEntry(session, entry, path, root, remaining);
    if (!extracted.Succeeded())
      return ArchiveResult<bool>::Failure(std::move(extracted).Error());
    return ArchiveResult<bool>::Success(false);
  });
  if (!result.Succeeded())
    return result;
  for (const auto& [path, found] : requested) {
    if (!found)
      return ArchiveResult<void>::Failure(
          Error(ArchiveErrorCode::EntryNotFound, std::string("Archive entry was not found: ").append(path)));
  }
  return ArchiveResult<void>::Success();
}

ArchiveResult<void> ArchiveReader::ExtractAll(const File& destination_directory) {
  if (!impl_)
    return ArchiveResult<void>::Failure(Error(ArchiveErrorCode::InvalidState, "Archive reader has been moved"));
#if HUXERUI_ARCHIVE_ENABLE_ZIP
  if (impl_->zip)
    return impl_->zip->ExtractAll(destination_directory);
#endif
  auto directory = ResolveDirectory(FilePath(destination_directory));
  if (!directory.Succeeded())
    return ArchiveResult<void>::Failure(std::move(directory).Error());
  const auto& root = directory.Value();
  auto remaining = impl_->options.max_output_bytes;
  return impl_->Visit([&](ReaderSession& session, archive_entry* entry, std::string_view path) -> ArchiveResult<bool> {
    auto result = ExtractCurrentEntry(session, entry, path, root, remaining);
    if (!result.Succeeded())
      return ArchiveResult<bool>::Failure(std::move(result).Error());
    return ArchiveResult<bool>::Success(false);
  });
}

ArchiveResult<void> ExtractArchive(const File& source, const File& destination_directory, ArchiveReadOptions options) {
  auto reader = ArchiveReader::Open(source, options);
  if (!reader.Succeeded())
    return ArchiveResult<void>::Failure(std::move(reader).Error());
  return reader.Value().ExtractAll(destination_directory);
}

} // namespace huxerui::archive
