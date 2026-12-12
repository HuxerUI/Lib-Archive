#include <huxerui/archive.h>

#include "../src/archive_config.h"

#ifdef CreateDirectory
#undef CreateDirectory
#endif

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <type_traits>

#ifndef ARCHIVE_TEST_FIXTURES
#define ARCHIVE_TEST_FIXTURES "tests/fixtures"
#endif

using namespace huxerui;
using namespace huxerui::archive;

namespace {

void Require(bool condition, const char* message) {
  if (!condition) {
    std::cerr << message << '\n';
    std::exit(1);
  }
}

template <class T> T Value(ArchiveResult<T> result) {
  if (!result.Succeeded()) {
    std::cerr << result.Error().message << '\n';
    std::exit(1);
  }
  if constexpr (!std::is_void_v<T>)
    return std::move(result).Value();
}

template <class T> T IoValue(IoResult<T> result) {
  Require(result.Succeeded(), "Test I/O failed");
  if constexpr (!std::is_void_v<T>)
    return std::move(result).Value();
}

constexpr std::string_view Name = "nested/\xe8\xb5\x84\xe6\x96\x99.bin";

void CheckCapabilities() {
  const std::array<std::pair<ArchiveFormat, bool>, 9> expected{{
      {ArchiveFormat::Zip, HUXERUI_ARCHIVE_ENABLE_ZIP != 0},
      {ArchiveFormat::Tar, HUXERUI_ARCHIVE_ENABLE_TAR != 0},
      {ArchiveFormat::TarGzip, HUXERUI_ARCHIVE_ENABLE_TAR && HUXERUI_ARCHIVE_ENABLE_GZIP},
      {ArchiveFormat::TarZstd, HUXERUI_ARCHIVE_ENABLE_TAR && HUXERUI_ARCHIVE_ENABLE_ZSTD},
      {ArchiveFormat::SevenZip, HUXERUI_ARCHIVE_ENABLE_7Z != 0},
      {ArchiveFormat::TarXz, HUXERUI_ARCHIVE_ENABLE_TAR && HUXERUI_ARCHIVE_ENABLE_XZ},
      {ArchiveFormat::TarBzip2, HUXERUI_ARCHIVE_ENABLE_TAR && HUXERUI_ARCHIVE_ENABLE_BZIP2},
      {ArchiveFormat::Rar, HUXERUI_ARCHIVE_ENABLE_RAR != 0},
      {ArchiveFormat::Cab, HUXERUI_ARCHIVE_ENABLE_CAB != 0},
  }};
  for (const auto& [format, enabled] : expected) {
    const auto capabilities = GetArchiveCapabilities(format);
    Require(capabilities.can_read == enabled && capabilities.can_write == (enabled && format != ArchiveFormat::Rar),
            "Report the capabilities selected by the build");
  }
  const auto unknown = GetArchiveCapabilities(static_cast<ArchiveFormat>(-1));
  Require(!unknown.can_read && !unknown.can_write && !IsCompressionFormatSupported(static_cast<CompressionFormat>(-1)),
          "Unknown formats have no capabilities");
}

void CheckArchive(ArchiveFormat format, const File& root, const Bytes& payload) {
  Require(root.CreateDirectory(), "Create format test directory");
  File archive(root, "archive");
  auto created = ArchiveWriter::Create(archive, format);
  if (!GetArchiveCapabilities(format).can_write) {
    Require(!created.Succeeded() && created.Error().code == ArchiveErrorCode::UnsupportedFormat && !archive.Exists(),
            "Unavailable writers fail before creating a file");
    return;
  }
  auto writer = Value(std::move(created));
  Value(writer.AddEntry(Name, payload));
  Value(writer.AddEntry("nested/empty", {}));
  Value(writer.AddEntry("other.bin", payload));
  if (format == ArchiveFormat::Cab) {
    auto directory = writer.AddDirectory("empty-directory");
    Require(!directory.Succeeded() && directory.Error().code == ArchiveErrorCode::UnsupportedFormat,
            "CAB rejects explicit directory entries without poisoning the writer");
  } else {
    Value(writer.AddDirectory("empty-directory"));
  }
  Value(writer.Finish());
  Value(writer.Finish());

  auto reader = Value(ArchiveReader::Open(archive));
  const auto entries = Value(reader.ListEntries());
  Require(entries.size() == (format == ArchiveFormat::Cab ? 3 : 4), "List all written entries");
  Require(Value(reader.ReadEntry(Name)) == payload && Value(reader.ReadEntry("nested/empty")).empty(),
          "Read Unicode paths and empty files");

  auto limited = Value(ArchiveReader::Open(archive, {.max_output_bytes = payload.size()}));
  File selected(root, "selected");
  Require(selected.CreateDirectory(), "Create selected output");
  const std::array<std::string_view, 3> paths{"nested/", Name, "nested"};
  Value(limited.ExtractEntries(paths, selected));
  Require(IoValue(selected.Resolve(Name).ReadBytes()) == payload && File(File(selected, "nested"), "empty").Exists() &&
              !File(selected, "other.bin").Exists(),
          "Recursively extract overlapping selections with a shared byte budget");

  auto bounded = Value(ArchiveReader::Open(archive, {.max_output_bytes = payload.size() - 1}));
  auto oversized = bounded.ReadEntry(Name);
  Require(!oversized.Succeeded() && oversized.Error().code == ArchiveErrorCode::LimitExceeded,
          "Enforce the decompressed byte limit for every archive format");

  File all(root, "all");
  Require(all.CreateDirectory(), "Create full output");
  Value(ExtractArchive(archive, all));
  Require(IoValue(File(all, "other.bin").ReadBytes()) == payload, "Extract a complete archive");
  if (format != ArchiveFormat::Cab)
    Require(File(all, "empty-directory").IsDirectory(), "Preserve explicit empty directories");

  // Exercise RandomAccessStream, BufferReference, Bytes, indexed reads, and streaming entry decompression.
  auto stream_reader = Value(ArchiveReader::Open(IoValue(archive.OpenRandomAccess())));
  Require(Value(stream_reader.ReadEntryAt(0)) == payload, "Read first entry by index from RandomAccessStream");
  auto out_of_bounds = stream_reader.ReadEntryAt(entries.size());
  Require(!out_of_bounds.Succeeded() && out_of_bounds.Error().code == ArchiveErrorCode::EntryNotFound,
          "Reject out-of-range entry index");

  auto archive_bytes = IoValue(archive.ReadBytes());
  auto owned_buf = std::make_shared<Bytes>(archive_bytes);
  auto buf_reader = Value(ArchiveReader::Open(BufferReference(*owned_buf, owned_buf)));
  auto entry_stream = Value(buf_reader.OpenEntryStream(Name));
  buf_reader = Value(ArchiveReader::Open(Bytes(archive_bytes))); // Drop original reader while stream stays alive.
  Bytes streamed;
  Bytes scratch(113);
  while (true) {
    const auto n = IoValue(entry_stream.Read(scratch));
    if (n == 0)
      break;
    streamed.insert(streamed.end(), scratch.begin(), scratch.begin() + static_cast<std::ptrdiff_t>(n));
  }
  Require(streamed == payload, "Stream-decompress an entry even after the reader is replaced");

  auto bounded_stream_reader =
      Value(ArchiveReader::Open(Bytes(archive_bytes), {.max_output_bytes = payload.size() - 1}));
  auto bounded_stream = Value(bounded_stream_reader.OpenEntryStreamAt(0));
  bool saw_too_large = false;
  while (true) {
    auto r = bounded_stream.Read(scratch);
    if (!r.Succeeded()) {
      Require(r.Error().code == IoErrorCode::TooLarge, "Streaming entry read maps limit exceeded to TooLarge");
      saw_too_large = true;
      break;
    }
    if (r.Value() == 0)
      break;
  }
  Require(saw_too_large, "Enforce output byte limit during streaming entry decompression");

  Bytes mem_archive;
  bool mem_closed = false;
  auto mem_sink = OutputStream::FromWriter(
      [&mem_archive](std::span<const std::byte> chunk) -> IoResult<void> {
        mem_archive.insert(mem_archive.end(), chunk.begin(), chunk.end());
        return IoResult<void>::Success();
      },
      [&mem_closed]() -> IoResult<void> {
        mem_closed = true;
        return IoResult<void>::Success();
      });
  auto stream_created = ArchiveWriter::Create(std::move(mem_sink), format);
  if (format == ArchiveFormat::Cab) {
    Require(!stream_created.Succeeded() && stream_created.Error().code == ArchiveErrorCode::UnsupportedFormat &&
                !mem_closed && mem_archive.empty(),
            "CAB rejects sequential OutputStream writers without touching the stream");
  } else {
    auto mem_writer = Value(std::move(stream_created));
    Value(mem_writer.AddEntry(Name, payload));
    Value(mem_writer.Finish());
    Require(mem_closed && !mem_archive.empty(), "OutputStream writer closes destination on Finish");
    auto mem_reader = Value(ArchiveReader::Open(std::move(mem_archive)));
    Require(Value(mem_reader.ReadEntry(Name)) == payload, "Round-trip archive created through OutputStream");
  }

  if (format == ArchiveFormat::Cab) {
    File empty(root, "empty");
    Require(empty.CreateDirectory(), "Create empty CAB source");
    File invalid(root, "empty.cab");
    auto result = CreateArchive(empty, invalid, format);
    Require(!result.Succeeded() && result.Error().code == ArchiveErrorCode::UnsupportedFormat && !invalid.Exists(),
            "Fail and clean up when CAB cannot preserve an empty directory");
    auto empty_writer = Value(ArchiveWriter::Create(invalid, format));
    auto finished = empty_writer.Finish();
    Require(!finished.Succeeded() && finished.Error().code == ArchiveErrorCode::UnsupportedFormat,
            "Report an empty CAB as unsupported");
    File empty_file_archive(root, "empty-file.cab");
    auto empty_file_writer = Value(ArchiveWriter::Create(empty_file_archive, format));
    Value(empty_file_writer.AddEntry("empty", {}));
    Value(empty_file_writer.Finish());
    Require(Value(Value(ArchiveReader::Open(empty_file_archive)).ReadEntry("empty")).empty(),
            "Create a CAB containing only an empty file");
    Bytes history;
    for (unsigned index = 0; index < 3; ++index)
      history.insert(history.end(), payload.begin(), payload.begin() + 32768);
    File dictionary_archive(root, "history.cab");
    auto dictionary_writer = Value(ArchiveWriter::Create(dictionary_archive, format));
    Value(dictionary_writer.AddEntry("history.bin", history));
    Value(dictionary_writer.Finish());
    Require(Value(Value(ArchiveReader::Open(dictionary_archive)).ReadEntry("history.bin")) == history,
            "Preserve MSZIP history across independently encoded blocks");
    File packaged(root, "tree.cab");
    Value(CreateArchive(selected, packaged, format));
    auto packed = Value(ArchiveReader::Open(packaged));
    Require(Value(packed.ReadEntry("selected/" + std::string(Name))) == payload,
            "Package non-empty directory trees in CAB");
    auto long_name = Value(ArchiveWriter::Create(File(root, "long.cab"), format));
    auto too_long = long_name.AddEntry(std::string(256, 'a'), {});
    Require(!too_long.Succeeded() && too_long.Error().code == ArchiveErrorCode::LimitExceeded,
            "Reject names beyond the CAB representation limit");
  }
}

void CheckStream(CompressionFormat format, const File& root, const Bytes& payload) {
  Require(root.CreateDirectory(), "Create stream test directory");
  File plain(root, "plain");
  File compressed(root, "compressed");
  File output(root, "output");
  Require(plain.WriteBytes(payload), "Write stream payload");
  auto encoded = CompressStream(IoValue(plain.OpenRead()), IoValue(compressed.OpenWrite()), format);
  if (!IsCompressionFormatSupported(format)) {
    Require(!encoded.Succeeded() && encoded.Error().code == ArchiveErrorCode::UnsupportedFormat,
            "Disabled stream encoders report UnsupportedFormat");
    auto decoded = DecompressStream(IoValue(plain.OpenRead()), IoValue(output.OpenWrite()), format);
    Require(!decoded.Succeeded() && decoded.Error().code == ArchiveErrorCode::UnsupportedFormat,
            "Disabled stream decoders report UnsupportedFormat");
    return;
  }
  Require(Value(std::move(encoded)) > 0, "Encode a complete stream");
  Require(Value(DecompressStream(IoValue(compressed.OpenRead()), IoValue(output.OpenWrite()), format,
                                 payload.size())) == payload.size() &&
              IoValue(output.ReadBytes()) == payload,
          "Round trip a stream at the exact byte limit");
  auto limited =
      DecompressStream(IoValue(compressed.OpenRead()), IoValue(output.OpenWrite()), format, payload.size() - 1);
  Require(!limited.Succeeded() && limited.Error().code == ArchiveErrorCode::LimitExceeded, "Apply stream byte limits");
  const auto frame = IoValue(compressed.ReadBytes());
  auto joined = frame;
  joined.insert(joined.end(), frame.begin(), frame.end());
  Require(compressed.WriteBytes(joined), "Write concatenated frames");
  Require(Value(DecompressStream(IoValue(compressed.OpenRead()), IoValue(output.OpenWrite()), format)) ==
              2 * payload.size(),
          "Decode concatenated streams");
  auto expected = payload;
  expected.insert(expected.end(), payload.begin(), payload.end());
  Require(IoValue(output.ReadBytes()) == expected, "Preserve both concatenated stream payloads");
  auto corrupt = frame;
  corrupt.front() ^= std::byte{1};
  Require(compressed.WriteBytes(corrupt), "Corrupt the frame signature");
  auto invalid = DecompressStream(IoValue(compressed.OpenRead()), IoValue(output.OpenWrite()), format);
  Require(!invalid.Succeeded() && invalid.Error().code == ArchiveErrorCode::InvalidData, "Reject corrupt stream data");
  corrupt = frame;
  corrupt[corrupt.size() / 2] ^= std::byte{1};
  Require(compressed.WriteBytes(corrupt), "Corrupt encoded frame contents");
  auto checksum = DecompressStream(IoValue(compressed.OpenRead()), IoValue(output.OpenWrite()), format);
  Require(!checksum.Succeeded() && checksum.Error().code == ArchiveErrorCode::InvalidData,
          "Verify decoded frame checksums");
  auto truncated = frame;
  truncated.pop_back();
  Require(compressed.WriteBytes(truncated), "Truncate the frame trailer");
  auto incomplete = DecompressStream(IoValue(compressed.OpenRead()), IoValue(output.OpenWrite()), format);
  Require(!incomplete.Succeeded() && incomplete.Error().code == ArchiveErrorCode::InvalidData,
          "Reject truncated streams");
  Require(plain.WriteBytes({}), "Write empty source");
  Value(CompressStream(IoValue(plain.OpenRead()), IoValue(compressed.OpenWrite()), format));
  Require(Value(DecompressStream(IoValue(compressed.OpenRead()), IoValue(output.OpenWrite()), format, 0)) == 0,
          "Round trip empty streams");
}

void CheckRar(const File& root) {
  const File fixtures(ARCHIVE_TEST_FIXTURES);
  for (const auto& [filename, entry, text] :
       std::array{std::array<std::string_view, 3>{"rar4.rar", "test.txt", "test text document\r\n"},
                  std::array<std::string_view, 3>{"rar4-compressed.rar", "testdir/test.txt", "test text document\r\n"},
                  std::array<std::string_view, 3>{"rar5.rar", "helloworld.txt", "hello libarchive test suite!\n"}}) {
    auto opened = ArchiveReader::Open(File(fixtures, std::string(filename)));
    if (!GetArchiveCapabilities(ArchiveFormat::Rar).can_read) {
      Require(!opened.Succeeded() && opened.Error().code == ArchiveErrorCode::UnsupportedFormat,
              "Disabled RAR readers report UnsupportedFormat");
      continue;
    }
    auto reader = Value(std::move(opened));
    const auto bytes = Value(reader.ReadEntry(entry));
    Require(bytes == Bytes(std::as_bytes(std::span(text)).begin(), std::as_bytes(std::span(text)).end()),
            "Read externally produced RAR files");
  }
  if (GetArchiveCapabilities(ArchiveFormat::Rar).can_read) {
    auto solid = Value(ArchiveReader::Open(File(fixtures, "rar5-solid.rar")));
    File destination(root, "rar5-solid");
    Require(destination.CreateDirectory(), "Create solid RAR output");
    const std::array<std::string_view, 2> paths{"test2.bin", "test4.bin"};
    Value(solid.ExtractEntries(paths, destination));
    for (const auto& [name, magic] : std::array{std::pair{"test2.bin", 2}, std::pair{"test4.bin", 4}}) {
      const auto data = IoValue(File(destination, name).ReadBytes());
      Require(data.size() == 4096, "Extract a selected solid RAR entry");
      for (std::uint32_t index = 0; index < 1024; ++index) {
        const auto k = index + 1;
        const auto expected = static_cast<std::int32_t>(k * k - 3 * k + 1 + magic);
        std::uint32_t actual = 0;
        for (unsigned byte = 0; byte < 4; ++byte)
          actual |= std::to_integer<std::uint32_t>(data[index * 4 + byte]) << (byte * 8);
        Require(actual == static_cast<std::uint32_t>(std::max(0, expected)), "Verify solid RAR entry contents");
      }
    }
  }
}

void CheckExternalArchives() {
  const File fixtures(ARCHIVE_TEST_FIXTURES);
  constexpr std::string_view text = "Hello archive!\n";
  const auto expected = std::as_bytes(std::span(text));
  for (const auto& [filename, format] : std::array{
           std::pair{"external.zip", ArchiveFormat::Zip}, std::pair{"external.tar", ArchiveFormat::Tar},
           std::pair{"external.tar.gz", ArchiveFormat::TarGzip}, std::pair{"external.tar.zst", ArchiveFormat::TarZstd},
           std::pair{"external.tar.xz", ArchiveFormat::TarXz}, std::pair{"external.tar.bz2", ArchiveFormat::TarBzip2},
           std::pair{"external.7z", ArchiveFormat::SevenZip}, std::pair{"external.cab", ArchiveFormat::Cab}}) {
    auto opened = ArchiveReader::Open(File(fixtures, filename));
    if (!GetArchiveCapabilities(format).can_read) {
      Require(!opened.Succeeded() && opened.Error().code == ArchiveErrorCode::UnsupportedFormat,
              "Disabled readers reject externally produced archives");
      continue;
    }
    auto reader = Value(std::move(opened));
    const auto data = Value(reader.ReadEntry(format == ArchiveFormat::SevenZip ? "file1" : "external.txt"));
    if (format == ArchiveFormat::SevenZip) {
      const std::string_view contents(reinterpret_cast<const char*>(data.data()), data.size());
      Require(data.size() == 2844 && contents.starts_with("The libarchive distribution "),
              "Read the externally encoded LZMA2 7z fixture");
    } else {
      Require(data == Bytes(expected.begin(), expected.end()), "Read externally produced archive contents");
    }
  }
}

} // namespace

int RunFormatTests(const File& root) {
  CheckCapabilities();
  Bytes payload(320 * 1024);
  std::uint32_t random = 1;
  for (auto& byte : payload) {
    random = random * 1664525 + 1013904223;
    byte = static_cast<std::byte>(random >> 24);
  }
  for (unsigned index = 0; index <= static_cast<unsigned>(ArchiveFormat::Cab); ++index)
    CheckArchive(static_cast<ArchiveFormat>(index), File(root, "archive-" + std::to_string(index)), payload);
  for (unsigned index = 0; index <= static_cast<unsigned>(CompressionFormat::Bzip2); ++index)
    CheckStream(static_cast<CompressionFormat>(index), File(root, "stream-" + std::to_string(index)), payload);
  CheckRar(root);
  CheckExternalArchives();
  auto invalid = ArchiveWriter::Create(File(root, "invalid"), static_cast<ArchiveFormat>(-1));
  Require(!invalid.Succeeded() && invalid.Error().code == ArchiveErrorCode::InvalidArgument,
          "Reject unknown archive values");
  std::cout << "Format capabilities and optional codecs passed.\n";
  return 0;
}

#if defined(__EMSCRIPTEN__)
int main() { return RunFormatTests(File("/test")); }
#else
int main(int argc, char** argv) {
  Require(argc == 2, "Missing format test directory");
  return RunFormatTests(File(argv[1]));
}
#endif
