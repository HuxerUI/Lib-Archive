#pragma once

/// @file
/// @brief Archive inspection, creation, extraction, and byte-stream compression for HuxerUI.
///
/// Include <huxerui/archive.h> and link HuxerUI::Archive. Archive operations use local files and are synchronous.
/// Stream operations accept SDK streams, with Task-based forms for asynchronous I/O.
/// Query the compiled library's format capabilities before offering optional formats.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <huxerui/data.h>
#include <huxerui/file.h>
#include <huxerui/stream.h>
#include <huxerui/task.h>

namespace huxerui::archive {

/// @brief Archive formats whose availability is reported by GetArchiveCapabilities().
enum class ArchiveFormat {
  Zip,      ///< ZIP archive.
  Tar,      ///< Uncompressed TAR archive.
  TarGzip,  ///< TAR archive wrapped in a gzip stream.
  TarZstd,  ///< TAR archive wrapped in a Zstandard stream.
  SevenZip, ///< 7z archive. Creation uses LZMA2 compression.
  TarXz,    ///< TAR archive wrapped in an XZ stream.
  TarBzip2, ///< TAR archive wrapped in a bzip2 stream.
  Rar,      ///< RAR or RAR5 archive. Reading only; creation is unsupported.
  Cab,      ///< Cabinet archive. Creation uses MSZIP and cannot store directory entries.
};

/// @brief Formats for a compressed byte stream, without archive entry names or directory structure.
enum class CompressionFormat {
  Gzip,  ///< gzip stream.
  Zstd,  ///< Zstandard stream.
  Xz,    ///< XZ stream.
  Bzip2, ///< bzip2 stream.
};

/// @brief The kind of entry recorded in an archive. Other includes links and special files.
enum class EntryKind { File, Directory, Other };

/// @brief Stable failure categories for archive and compression operations.
enum class ArchiveErrorCode {
  UnsupportedFormat,  ///< The requested or detected format or feature is unsupported.
  InvalidArgument,    ///< A caller supplied an invalid path, format, or option.
  InvalidState,       ///< The reader or writer is moved from, finished, or unusable after failure.
  InvalidData,        ///< The archive or compressed stream is malformed or truncated.
  EntryNotFound,      ///< No archive entry has the requested path.
  DuplicateEntryPath, ///< A path is ambiguous in the input or conflicts with an entry being written.
  UnsafeEntry,        ///< A path or entry kind cannot be handled safely.
  LimitExceeded,      ///< An entry count, output size, or decoder memory limit was exceeded.
  Io,                 ///< A file or byte stream operation failed.
};

/// @brief An archive or compression failure with an optional underlying SDK I/O error.
struct ArchiveError {
  /// Portable category suitable for application error handling.
  ArchiveErrorCode code;
  /// Diagnostic text for display or logging; its wording is not a stable error identifier.
  std::string message;
  /// The original I/O category and message when available.
  std::optional<IoError> io_error;
};

/// @brief An owned value or an archive error using the SDK Result contract.
/// Access Value() after success and Error() after failure, as determined by Succeeded().
/// @tparam T Owned success value type, or void for operations without a returned value.
template <class T> using ArchiveResult = huxerui::Result<T, ArchiveError>;

/// @brief Basic format support in the compiled library.
/// Individual compression methods, encryption, and archive variants may still be unsupported.
struct ArchiveCapabilities {
  /// Basic archive reading is available.
  bool can_read = false;
  /// Basic archive creation is available.
  bool can_write = false;
};

/// @brief Metadata reported by the archive, independent of whether the entry can be extracted.
struct ArchiveEntry {
  /// UTF-8 path reported by the archive backend, without further normalization. It may be repeated or unsafe.
  /// Pass this exact path to ReadEntry() or ExtractEntry(); those operations validate the selected path and entry kind.
  std::string path;
  /// Entry kind, including links and special files that extraction rejects.
  EntryKind kind;
  /// Uncompressed size declared by the archive, when available. Actual output is limited independently.
  std::optional<std::uint64_t> size;
};

/// @brief Limits for listing, reading, and extracting archive entries. Exceeding a limit returns LimitExceeded.
struct ArchiveReadOptions {
  /// Maximum entries per traversal, including directories and entries skipped during a path lookup.
  /// Defaults to 100,000.
  std::uint64_t max_entries = 100'000;
  /// Maximum bytes returned by ReadEntry() or written by ExtractEntry() per call.
  /// ExtractEntries(), ExtractAll(), and ExtractArchive() share one budget across all files in the call.
  /// Counts actual decompressed output, including zero-filled sparse ranges. Defaults to 1 GiB.
  /// Data discarded while scanning or decoding skipped entries does not consume this budget.
  std::uint64_t max_output_bytes = 1ull << 30;
};

/// @brief Reports basic read/write support without opening a file.
/// @param format Archive format to query.
/// @return Compiled capabilities. Unknown or disabled formats have both fields set to false.
ArchiveCapabilities GetArchiveCapabilities(ArchiveFormat format) noexcept;

/// @brief Reports support for synchronous and asynchronous compression and decompression.
/// @param format Compression format to query.
/// @return True when the codec is enabled; false for unknown or disabled formats.
bool IsCompressionFormatSupported(CompressionFormat format) noexcept;

/// @brief A move-only reader over an open local archive, random-access stream, or memory buffer.
/// Serialize operations on each reader.
/// ZIP archives build a Central Directory index at open time so entry lookup, indexed access, and
/// streaming decompression run in O(1) for Stored and Deflate entries. Other formats traverse the archive
/// per operation. ReadEntry(), ExtractEntry(), and OpenEntryStream() enforce strict path validation and
/// reject duplicate paths. ReadEntryAt() and OpenEntryStreamAt() access entries by their ListEntries()
/// archive-order index without applying filesystem path restrictions.
class ArchiveReader final {
public:
  /// @brief Opens a local archive and identifies its format from its contents.
  /// Probes the format and first header. Later headers and file data are processed by subsequent operations.
  /// @param source Archive file whose contents must stay unchanged while the reader is in use.
  /// @param options Entry count and decompressed output limits for the reader.
  static ArchiveResult<ArchiveReader> Open(const File& source, ArchiveReadOptions options = {});

  /// @brief Opens an archive from an open readable random-access stream (such as FileReference::OpenRandomAccess()).
  /// The stream is owned by the reader and shared with any active entry streams opened from it.
  /// @param source Readable random-access stream whose size is known and whose contents remain unchanged.
  /// @param options Entry count and decompressed output limits for the reader.
  static ArchiveResult<ArchiveReader> Open(RandomAccessStream source, ArchiveReadOptions options = {});

  /// @brief Opens an archive directly from retained read-only memory without copying.
  /// @param source Address-stable read-only memory buffer whose contents remain unchanged while in use.
  /// @param options Entry count and decompressed output limits for the reader.
  static ArchiveResult<ArchiveReader> Open(BufferReference source, ArchiveReadOptions options = {});

  /// @brief Opens an archive from owned memory, transferring the bytes into the reader.
  /// @param source Owned archive bytes.
  /// @param options Entry count and decompressed output limits for the reader.
  static ArchiveResult<ArchiveReader> Open(Bytes source, ArchiveReadOptions options = {});

  ArchiveReader(const ArchiveReader&) = delete;
  ArchiveReader& operator=(const ArchiveReader&) = delete;
  ArchiveReader(ArchiveReader&&) noexcept;
  ArchiveReader& operator=(ArchiveReader&&) noexcept;
  ~ArchiveReader();

  /// Lists metadata in archive order, including repeated or unsafe paths and special entry kinds.
  /// Use ReadEntry(), ReadEntryAt(), OpenEntryStream(), OpenEntryStreamAt(), or extraction to read file data.
  ArchiveResult<std::vector<ArchiveEntry>> ListEntries();

  /// @brief Reads an ordinary file into owned memory using the same entry validation as ExtractEntry().
  /// Use a lower output limit when memory is constrained.
  /// @param entry_path Exact, case-sensitive path returned by ListEntries(). The path must identify one entry.
  /// @return The complete decompressed contents or an error. An empty file returns empty Bytes.
  ArchiveResult<Bytes> ReadEntry(std::string_view entry_path);

  /// @brief Reads an ordinary file by its 0-based index in ListEntries() into owned memory.
  /// Does not reject duplicate paths or non-portable path characters, while still rejecting directories,
  /// links, special files, encrypted entries, and output exceeding max_output_bytes.
  /// @param entry_index 0-based archive-order index corresponding to ListEntries().
  /// @return The complete decompressed contents or an error. An empty file returns empty Bytes.
  ArchiveResult<Bytes> ReadEntryAt(std::size_t entry_index);

  /// @brief Opens a synchronous stream that incrementally decompresses one ordinary file.
  /// Applies the same strict path validation and duplicate rejection as ReadEntry().
  /// The returned stream retains the underlying archive source and may outlive this reader.
  /// During streaming reads, exceeding max_output_bytes reports IoErrorCode::TooLarge and
  /// corrupt compressed data or checksum mismatches report IoErrorCode::Io.
  /// @param entry_path Exact, case-sensitive path returned by ListEntries(). The path must identify one entry.
  ArchiveResult<InputStream> OpenEntryStream(std::string_view entry_path);

  /// @brief Opens a synchronous stream that incrementally decompresses an ordinary file by its 0-based index.
  /// Does not reject duplicate paths or non-portable path characters, while still rejecting directories,
  /// links, special files, and encrypted entries. Multiple streams may be read concurrently or interleaved.
  /// The returned stream retains the underlying archive source and may outlive this reader.
  /// During streaming reads, exceeding max_output_bytes reports IoErrorCode::TooLarge and
  /// corrupt compressed data or checksum mismatches report IoErrorCode::Io.
  /// @param entry_index 0-based archive-order index corresponding to ListEntries().
  ArchiveResult<InputStream> OpenEntryStreamAt(std::size_t entry_index);

  /// @brief Extracts one ordinary file. A name collision in the archive is reported before opening the destination.
  /// An existing destination file is preserved and reported as IoErrorCode::AlreadyExists.
  /// @param entry_path Exact, case-sensitive path returned by ListEntries().
  /// @param destination Complete output file path. Its parent must exist and the caller must
  /// control the path throughout extraction.
  ArchiveResult<void> ExtractEntry(std::string_view entry_path, const File& destination);

  /// @brief Extracts selected files and directory trees in one traversal, preserving relative paths.
  /// Uses the same path safety and overwrite rules as ExtractAll(). Repeated input paths are ignored.
  /// Missing paths return EntryNotFound. Selected entries resolving to the same output path return DuplicateEntryPath.
  /// Scans to the end to check uniqueness. Completed entries remain on failure.
  /// All selected files share the output byte limit. Skipped entries count toward the entry count limit.
  /// @param entry_paths Safe, case-sensitive relative file or directory paths, borrowed until return.
  /// Redundant interior slashes and '.' segments are normalized before matching.
  /// Directory paths recursively include descendants, even without an explicit directory entry.
  /// A trailing slash is optional. Overlapping selections extract each entry once.
  /// Empty or NUL-containing paths return InvalidArgument. An empty list succeeds without accessing the destination.
  /// Parent traversal and other unsafe paths return UnsafeEntry.
  /// @param destination_directory Existing directory whose tree remains under the caller's control during extraction.
  ArchiveResult<void> ExtractEntries(std::span<const std::string_view> entry_paths, const File& destination_directory);

  /// @brief Extracts ordinary files and directories.
  /// Creates missing descendants and reuses existing directories. Archived permissions and timestamps are not applied.
  /// Entries with unsafe paths, links, or special file kinds cause failure. Existing files are preserved
  /// and reported as IoErrorCode::AlreadyExists. Completed entries remain on failure.
  /// @param destination_directory Existing directory whose tree remains under the caller's control during extraction.
  ArchiveResult<void> ExtractAll(const File& destination_directory);

private:
  struct Impl;
  explicit ArchiveReader(std::unique_ptr<Impl> impl) noexcept;

  std::unique_ptr<Impl> impl_;
};

/// @brief A move-only writer for a new local archive. Serialize operations on each writer.
/// Call Finish() to finalize the archive. Destruction releases resources, and an unfinished
/// writer can leave a partial archive.
/// CAB creation supports up to 65,535 files, 255-byte UTF-8 paths, and 65,535 data blocks of up to 32 KiB each.
/// Exceeding those representation limits returns LimitExceeded.
class ArchiveWriter final {
public:
  /// @brief Exclusively creates a new archive. An existing destination is preserved.
  /// Disabled formats and formats without creation support return UnsupportedFormat before creating a file.
  /// On Web, use an application temporary file or Create(OutputStream, format) for synchronous writes.
  /// @param destination Complete archive file path whose parent directory must exist.
  /// @param format Archive format to write.
  static ArchiveResult<ArchiveWriter> Create(const File& destination, ArchiveFormat format);

  /// @brief Creates an archive writing sequentially to an open OutputStream (including in-memory writers).
  /// Supported for all writable sequential formats; CAB requires random access and returns UnsupportedFormat.
  /// Ownership of destination transfers to the writer, and Finish() closes it on success.
  /// @param destination Open synchronous output stream.
  /// @param format Archive format to write.
  static ArchiveResult<ArchiveWriter> Create(OutputStream destination, ArchiveFormat format);

  ArchiveWriter(const ArchiveWriter&) = delete;
  ArchiveWriter& operator=(const ArchiveWriter&) = delete;
  ArchiveWriter(ArchiveWriter&&) noexcept;
  ArchiveWriter& operator=(ArchiveWriter&&) noexcept;
  ~ArchiveWriter();

  /// @brief Adds a regular file from memory.
  /// An existing entry at the same path causes DuplicateEntryPath.
  /// @param entry_path UTF-8, slash-separated relative path within the archive.
  /// @param bytes File contents borrowed until return. An empty span adds an empty file.
  ArchiveResult<void> AddEntry(std::string_view entry_path, std::span<const std::byte> bytes);

  /// @brief Adds an ordinary local file or recursively adds a directory and its descendants.
  /// Files are read incrementally. Empty directories are included. Symbolic links and special files are rejected.
  /// CAB stores non-empty directory trees through file paths; empty directories return UnsupportedFormat.
  /// @param entry_path UTF-8, slash-separated relative path for the file or the root of the directory tree.
  /// @param source Local file or directory. It must remain unchanged during the call and exclude the output archive.
  ArchiveResult<void> AddPath(std::string_view entry_path, const File& source);

  /// @brief Adds an explicit directory entry.
  /// CAB cannot represent explicit directory entries and returns UnsupportedFormat.
  /// @param entry_path UTF-8, slash-separated relative path within the archive.
  ArchiveResult<void> AddDirectory(std::string_view entry_path);

  /// Finalizes the archive and closes the output, reporting errors from both operations.
  /// Repeated calls after success also succeed. A writer that fails during a write cannot be resumed.
  /// CAB requires at least one file; finishing an empty CAB returns UnsupportedFormat.
  ArchiveResult<void> Finish();

private:
  struct Impl;
  explicit ArchiveWriter(std::unique_ptr<Impl> impl) noexcept;

  std::unique_ptr<Impl> impl_;
};

/// @brief Creates an archive containing one local file or directory under its own name.
/// An existing destination is preserved. On failure after creation, attempts to remove the incomplete archive.
/// CAB cannot preserve empty directories and returns UnsupportedFormat if any are encountered.
/// @param source Local file or directory to package. Includes all descendants and empty directories.
/// @param destination Complete archive file path whose parent directory must exist.
/// @param format Archive format to write. Defaults to ZIP.
ArchiveResult<void> CreateArchive(const File& source, const File& destination,
                                  ArchiveFormat format = ArchiveFormat::Zip);

/// @brief Extracts all entries according to ArchiveReader::ExtractAll() rules.
/// @param source Local archive file. The format is detected from its contents.
/// @param destination_directory Existing directory whose tree remains under the caller's control during extraction.
/// @param options Entry count and total decompressed output limits.
ArchiveResult<void> ExtractArchive(const File& source, const File& destination_directory,
                                   ArchiveReadOptions options = {});

/// @brief Compresses through EOF. An error can leave partial output.
/// @param input Source stream transferred to the operation, including on failure.
/// @param output Destination stream transferred to the operation and closed on success.
/// @param format Compression format to write.
/// @return The number of bytes written or an error.
ArchiveResult<std::uint64_t> CompressStream(InputStream input, OutputStream output, CompressionFormat format);

/// @brief Asynchronously compresses through EOF. Failure or cancellation can leave partial output.
/// Await from a running HuxerUI Task. Cancellation follows the SDK Task contract and delivers no result.
/// @param input Source stream transferred to the task.
/// @param output Destination stream transferred to the task and closed on success.
/// @param format Compression format to write.
/// @return A task yielding the number of bytes written or an error.
Task<ArchiveResult<std::uint64_t>> CompressStreamAsync(AsyncInputStream input, AsyncOutputStream output,
                                                       CompressionFormat format);

/// @brief Decompresses a complete stream with a byte limit on the output.
/// Malformed or truncated input returns InvalidData. An error can leave partial output.
/// Concatenated members or frames are decoded in order. XZ decoder memory and the Zstandard decoder window
/// are limited to 128 MiB; exceeding either decoder limit returns LimitExceeded.
/// @param input Compressed source stream transferred to the operation, including on failure.
/// @param output Destination stream transferred to the operation and closed on success.
/// @param format Expected compression format.
/// @param max_output_bytes Maximum actual bytes written. Defaults to 256 MiB.
/// @return The number of bytes written or an error.
ArchiveResult<std::uint64_t> DecompressStream(InputStream input, OutputStream output, CompressionFormat format,
                                              std::uint64_t max_output_bytes = 256ull << 20);

/// @brief Asynchronously decompresses a complete stream with a byte limit on the output.
/// Uses the same framing, integrity checks, and decoder limits as DecompressStream().
/// Await from a running HuxerUI Task. Failure or cancellation can leave partial output;
/// cancellation follows the SDK Task contract and delivers no result.
/// @param input Compressed source stream transferred to the task.
/// @param output Destination stream transferred to the task and closed on success.
/// @param format Expected compression format.
/// @param max_output_bytes Maximum actual bytes written. Defaults to 256 MiB.
/// @return A task yielding the number of bytes written or an error.
Task<ArchiveResult<std::uint64_t>> DecompressStreamAsync(AsyncInputStream input, AsyncOutputStream output,
                                                         CompressionFormat format,
                                                         std::uint64_t max_output_bytes = 256ull << 20);

} // namespace huxerui::archive
