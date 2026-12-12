#include <huxerui/archive.h>

#include <archive.h>
#include <archive_entry.h>

#ifdef CreateDirectory
#undef CreateDirectory
#endif

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>

using namespace huxerui;
using namespace huxerui::archive;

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
  if (!result.Succeeded()) {
    std::cerr << result.Error().message << '\n';
    std::exit(1);
  }
  return std::move(result).Value();
}

void WriteTarFixture(const File& file, std::span<const std::string_view> names, int type, bool hardlink = false) {
  std::array<std::byte, 8192> data;
  std::size_t size = 0;
  auto* writer = archive_write_new();
  Require(archive_write_set_format_pax_restricted(writer) == ARCHIVE_OK, "Set fixture format");
  Require(archive_write_open_memory(writer, data.data(), data.size(), &size) == ARCHIVE_OK, "Open fixture");
  for (const auto name : names) {
    auto* entry = archive_entry_new();
    archive_entry_set_pathname(entry, std::string(name).c_str());
    archive_entry_set_filetype(entry, type);
    archive_entry_set_perm(entry, 0644);
    archive_entry_set_size(entry, 0);
    if (type == AE_IFLNK)
      archive_entry_set_symlink(entry, "other");
    if (hardlink)
      archive_entry_set_hardlink(entry, "other");
    Require(archive_write_header(writer, entry) == ARCHIVE_OK, "Write fixture entry");
    archive_entry_free(entry);
  }
  Require(archive_write_free(writer) == ARCHIVE_OK, "Finish fixture");
  Require(file.WriteBytes(std::span(data).first(size)), "Save fixture");
}

void AppendLe16(Bytes& out, std::uint16_t value) {
  out.push_back(static_cast<std::byte>(value & 0xffu));
  out.push_back(static_cast<std::byte>((value >> 8) & 0xffu));
}

void AppendLe32(Bytes& out, std::uint32_t value) {
  AppendLe16(out, static_cast<std::uint16_t>(value & 0xffffu));
  AppendLe16(out, static_cast<std::uint16_t>((value >> 16) & 0xffffu));
}

void AppendLe64(Bytes& out, std::uint64_t value) {
  AppendLe32(out, static_cast<std::uint32_t>(value & 0xffffffffu));
  AppendLe32(out, static_cast<std::uint32_t>((value >> 32) & 0xffffffffu));
}

void AppendBytes(Bytes& out, std::string_view text) {
  const auto span = std::as_bytes(std::span(text));
  out.insert(out.end(), span.begin(), span.end());
}

std::uint32_t Crc32Bytes(std::span<const std::byte> data) {
  std::uint32_t crc = 0xffffffffu;
  for (const auto byte : data) {
    crc ^= std::to_integer<std::uint32_t>(byte);
    for (int bit = 0; bit < 8; ++bit)
      crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
  }
  return ~crc;
}

Bytes DeflateRaw(std::span<const std::byte> input) {
  std::size_t pos = 0;
  auto in = InputStream::FromReader([&](std::span<std::byte> dst) -> IoResult<std::size_t> {
    const auto count = (std::min)(dst.size(), input.size() - pos);
    if (count > 0) {
      std::copy_n(input.begin() + static_cast<std::ptrdiff_t>(pos), count, dst.begin());
      pos += count;
    }
    return IoResult<std::size_t>::Success(count);
  });
  Bytes gz;
  auto out = OutputStream::FromWriter([&](std::span<const std::byte> chunk) -> IoResult<void> {
    gz.insert(gz.end(), chunk.begin(), chunk.end());
    return IoResult<void>::Success();
  });
  Value(CompressStream(std::move(in), std::move(out), CompressionFormat::Gzip));
  Require(gz.size() >= 18, "Gzip frame includes 10-byte header and 8-byte trailer");
  return Bytes(gz.begin() + 10, gz.end() - 8);
}

struct ZipSpecEntry {
  std::string name;
  Bytes payload;
  std::uint16_t method = 8; // 0 = Stored, 8 = Deflate
  std::uint16_t flags = 0;
  std::uint16_t version_made_by = (3u << 8) | 20u; // Unix
  std::uint32_t external_attrs = (0100644u << 16);
  bool data_descriptor = false;
  bool use_zip64 = false;
  bool corrupt_crc = false;
  std::string unicode_extra_name;
};

Bytes BuildCustomZip(std::span<const ZipSpecEntry> specs, bool force_zip64_eocd = false, std::string_view comment = {}) {
  Bytes zip;
  Bytes cd;
  for (const auto& spec : specs) {
    const std::uint64_t lfh_offset = zip.size();
    const Bytes encoded = spec.method == 8 ? DeflateRaw(spec.payload) : spec.payload;
    std::uint32_t crc = Crc32Bytes(spec.payload);
    if (spec.corrupt_crc)
      crc ^= 1u;
    const std::uint16_t flags = static_cast<std::uint16_t>(spec.flags | (spec.data_descriptor ? 0x0008u : 0u));

    AppendLe32(zip, 0x04034b50u);
    AppendLe16(zip, spec.use_zip64 ? 45u : 20u);
    AppendLe16(zip, flags);
    AppendLe16(zip, spec.method);
    AppendLe16(zip, 0);
    AppendLe16(zip, 0);
    AppendLe32(zip, spec.data_descriptor ? 0u : crc);
    AppendLe32(zip, spec.data_descriptor ? 0u : static_cast<std::uint32_t>(encoded.size()));
    AppendLe32(zip, spec.data_descriptor ? 0u : static_cast<std::uint32_t>(spec.payload.size()));
    AppendLe16(zip, static_cast<std::uint16_t>(spec.name.size()));
    AppendLe16(zip, 0);
    AppendBytes(zip, spec.name);
    zip.insert(zip.end(), encoded.begin(), encoded.end());
    if (spec.data_descriptor) {
      AppendLe32(zip, 0x08074b50u);
      AppendLe32(zip, crc);
      AppendLe32(zip, static_cast<std::uint32_t>(encoded.size()));
      AppendLe32(zip, static_cast<std::uint32_t>(spec.payload.size()));
    }

    Bytes cd_extra;
    if (spec.use_zip64) {
      AppendLe16(cd_extra, 0x0001u);
      AppendLe16(cd_extra, 24u);
      AppendLe64(cd_extra, spec.payload.size());
      AppendLe64(cd_extra, encoded.size());
      AppendLe64(cd_extra, lfh_offset);
    }
    if (!spec.unicode_extra_name.empty()) {
      AppendLe16(cd_extra, 0x7075u);
      AppendLe16(cd_extra, static_cast<std::uint16_t>(5 + spec.unicode_extra_name.size()));
      cd_extra.push_back(std::byte{1});
      AppendLe32(cd_extra, Crc32Bytes(std::as_bytes(std::span(spec.name))));
      AppendBytes(cd_extra, spec.unicode_extra_name);
    }

    AppendLe32(cd, 0x02014b50u);
    AppendLe16(cd, spec.version_made_by);
    AppendLe16(cd, spec.use_zip64 ? 45u : 20u);
    AppendLe16(cd, flags);
    AppendLe16(cd, spec.method);
    AppendLe16(cd, 0);
    AppendLe16(cd, 0);
    AppendLe32(cd, crc);
    AppendLe32(cd, spec.use_zip64 ? 0xffffffffu : static_cast<std::uint32_t>(encoded.size()));
    AppendLe32(cd, spec.use_zip64 ? 0xffffffffu : static_cast<std::uint32_t>(spec.payload.size()));
    AppendLe16(cd, static_cast<std::uint16_t>(spec.name.size()));
    AppendLe16(cd, static_cast<std::uint16_t>(cd_extra.size()));
    AppendLe16(cd, 0);
    AppendLe16(cd, 0);
    AppendLe16(cd, 0);
    AppendLe32(cd, spec.external_attrs);
    AppendLe32(cd, spec.use_zip64 ? 0xffffffffu : static_cast<std::uint32_t>(lfh_offset));
    AppendBytes(cd, spec.name);
    cd.insert(cd.end(), cd_extra.begin(), cd_extra.end());
  }

  const std::uint64_t cd_offset = zip.size();
  const std::uint64_t cd_size = cd.size();
  zip.insert(zip.end(), cd.begin(), cd.end());

  if (force_zip64_eocd) {
    const std::uint64_t zip64_eocd_offset = zip.size();
    AppendLe32(zip, 0x06064b50u);
    AppendLe64(zip, 44u);
    AppendLe16(zip, 45u);
    AppendLe16(zip, 45u);
    AppendLe32(zip, 0u);
    AppendLe32(zip, 0u);
    AppendLe64(zip, specs.size());
    AppendLe64(zip, specs.size());
    AppendLe64(zip, cd_size);
    AppendLe64(zip, cd_offset);

    AppendLe32(zip, 0x07064b50u);
    AppendLe32(zip, 0u);
    AppendLe64(zip, zip64_eocd_offset);
    AppendLe32(zip, 1u);
  }

  AppendLe32(zip, 0x06054b50u);
  AppendLe16(zip, 0u);
  AppendLe16(zip, 0u);
  AppendLe16(zip, force_zip64_eocd ? 0xffffu : static_cast<std::uint16_t>(specs.size()));
  AppendLe16(zip, force_zip64_eocd ? 0xffffu : static_cast<std::uint16_t>(specs.size()));
  AppendLe32(zip, force_zip64_eocd ? 0xffffffffu : static_cast<std::uint32_t>(cd_size));
  AppendLe32(zip, force_zip64_eocd ? 0xffffffffu : static_cast<std::uint32_t>(cd_offset));
  AppendLe16(zip, static_cast<std::uint16_t>(comment.size()));
  AppendBytes(zip, comment);
  return zip;
}

Bytes DrainStream(InputStream& stream, std::size_t chunk_size) {
  Bytes result;
  Bytes buffer(chunk_size);
  while (true) {
    const auto count = IoValue(stream.Read(buffer));
    if (count == 0)
      break;
    result.insert(result.end(), buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(count));
  }
  return result;
}

void CheckOoxmlAndZipIndex(const File& root, const File& source_dir) {
  auto make_bytes = [](std::string_view text) {
    const auto span = std::as_bytes(std::span(text));
    return Bytes(span.begin(), span.end());
  };

  // 1. WPS/OOXML quirks: backslash paths, mixed case, duplicates (v1/v2), Data Descriptor, ZIP64, Unicode extra,
  //    ZIP comment, Stored & Deflate, directory & symlink rejection.
  const Bytes v1 = make_bytes("<w:document>v1</w:document>");
  const Bytes v2 = make_bytes("<w:document>v2-latest-wins</w:document>");
  const Bytes backslash_xml = make_bytes("<worksheet>from-wps-backslash</worksheet>");
  const Bytes unicode_data = make_bytes("unicode-extra-payload");
  const Bytes empty_deflate;

  const std::array specs{
      ZipSpecEntry{.name = "word/document.xml", .payload = v1, .method = 8, .data_descriptor = true},
      ZipSpecEntry{.name = "xl\\worksheets\\sheet1.xml", .payload = backslash_xml, .method = 0, .use_zip64 = true},
      ZipSpecEntry{.name = "word/document.xml", .payload = v2, .method = 8, .use_zip64 = true},
      ZipSpecEntry{.name = "fallback.txt", .payload = unicode_data, .method = 8, .unicode_extra_name = "xl/\xe6\x96\x87\xe6\xa1\xa3.xml"},
      ZipSpecEntry{.name = "empty.xml", .payload = empty_deflate, .method = 8},
      ZipSpecEntry{.name = "dir/", .payload = {}, .method = 0, .external_attrs = (0040755u << 16)},
      ZipSpecEntry{.name = "link", .payload = make_bytes("target"), .method = 0, .external_attrs = (0120777u << 16)},
  };
  const Bytes custom_zip = BuildCustomZip(specs, true, "ZIP comment with PK\x05\x06 noise");

  // Open from BufferReference & Bytes & RandomAccessStream.
  File custom_zip_file(root, "ooxml-quirks.zip");
  Require(custom_zip_file.WriteBytes(custom_zip), "Write custom ZIP fixture");
  auto mem_holder = std::make_shared<Bytes>(custom_zip);
  auto reader = Value(ArchiveReader::Open(BufferReference(*mem_holder, mem_holder)));

  const auto entries = Value(reader.ListEntries());
  Require(entries.size() == specs.size(), "List all custom ZIP entries in archive order");
  Require(entries[0].path == "word/document.xml" && entries[1].path == "xl\\worksheets\\sheet1.xml" &&
              entries[2].path == "word/document.xml" && entries[3].path == "xl/\xe6\x96\x87\xe6\xa1\xa3.xml" &&
              entries[5].kind == EntryKind::Directory && entries[6].kind == EntryKind::Other,
          "Preserve raw paths, apply Unicode extra field, and classify directory/symlink kinds");

  // Strict path APIs keep their existing security & uniqueness guarantees.
  auto dup_read = reader.ReadEntry("word/document.xml");
  Require(!dup_read.Succeeded() && dup_read.Error().code == ArchiveErrorCode::DuplicateEntryPath,
          "Strict ReadEntry rejects duplicate ZIP paths in O(1)");
  auto dup_stream = reader.OpenEntryStream("word/document.xml");
  Require(!dup_stream.Succeeded() && dup_stream.Error().code == ArchiveErrorCode::DuplicateEntryPath,
          "Strict OpenEntryStream rejects duplicate ZIP paths");
  auto unsafe_backslash = reader.ReadEntry("xl\\worksheets\\sheet1.xml");
  Require(!unsafe_backslash.Succeeded() && unsafe_backslash.Error().code == ArchiveErrorCode::UnsafeEntry,
          "Strict ReadEntry still rejects backslashes");
  File extract_dir(root, "ooxml-extract");
  Require(extract_dir.CreateDirectory(), "Create extract dir");
  auto unsafe_extract = reader.ExtractAll(extract_dir);
  Require(!unsafe_extract.Succeeded() && unsafe_extract.Error().code == ArchiveErrorCode::UnsafeEntry,
          "ExtractAll still rejects backslashes and links");

  // Indexed APIs allow OOXML/WPS callers to build custom normalized last-wins lookup tables safely.
  Require(Value(reader.ReadEntryAt(0)) == v1, "ReadEntryAt accesses first duplicate");
  Require(Value(reader.ReadEntryAt(1)) == backslash_xml, "ReadEntryAt reads Stored entry with backslash path");
  Require(Value(reader.ReadEntryAt(2)) == v2, "ReadEntryAt accesses last duplicate (last-wins)");
  Require(Value(reader.ReadEntry("xl/\xe6\x96\x87\xe6\xa1\xa3.xml")) == unicode_data,
          "ReadEntry resolves Info-ZIP Unicode Path extra field");
  Require(Value(reader.ReadEntryAt(4)).empty(), "ReadEntryAt reads empty Deflate entry");

  auto dir_at = reader.ReadEntryAt(5);
  Require(!dir_at.Succeeded() && dir_at.Error().code == ArchiveErrorCode::UnsafeEntry,
          "ReadEntryAt rejects directories");
  auto link_at = reader.OpenEntryStreamAt(6);
  Require(!link_at.Succeeded() && link_at.Error().code == ArchiveErrorCode::UnsafeEntry,
          "OpenEntryStreamAt rejects symlinks");

  // Interleaved concurrent InputStreams from a RandomAccessStream-backed ArchiveReader.
  auto file_reader = Value(ArchiveReader::Open(IoValue(custom_zip_file.OpenRandomAccess())));
  auto stream_a = Value(file_reader.OpenEntryStreamAt(1));
  auto stream_b = Value(file_reader.OpenEntryStreamAt(2));
  Bytes got_a;
  Bytes got_b;
  std::array<std::byte, 5> tiny{};
  bool done_a = false;
  bool done_b = false;
  while (!done_a || !done_b) {
    if (!done_a) {
      const auto n = IoValue(stream_a.Read(tiny));
      if (n == 0)
        done_a = true;
      else
        got_a.insert(got_a.end(), tiny.begin(), tiny.begin() + static_cast<std::ptrdiff_t>(n));
    }
    if (!done_b) {
      const auto n = IoValue(stream_b.Read(tiny));
      if (n == 0)
        done_b = true;
      else
        got_b.insert(got_b.end(), tiny.begin(), tiny.begin() + static_cast<std::ptrdiff_t>(n));
    }
  }
  Require(got_a == backslash_xml && got_b == v2, "Interleaved entry InputStreams do not interfere");

  // 2. Corrupt CRC32 detection on both ReadEntryAt and OpenEntryStreamAt.
  const std::array bad_crc_spec{ZipSpecEntry{.name = "bad.bin", .payload = v2, .method = 8, .corrupt_crc = true}};
  auto bad_crc_reader = Value(ArchiveReader::Open(BuildCustomZip(bad_crc_spec)));
  auto bad_read = bad_crc_reader.ReadEntry("bad.bin");
  Require(!bad_read.Succeeded() && bad_read.Error().code == ArchiveErrorCode::InvalidData,
          "Reject corrupt ZIP CRC32 in ReadEntry");
  auto bad_stream = Value(bad_crc_reader.OpenEntryStreamAt(0));
  bool saw_crc_error = false;
  while (true) {
    auto r = bad_stream.Read(tiny);
    if (!r.Succeeded()) {
      Require(r.Error().code == IoErrorCode::Io, "Report corrupt ZIP CRC32 as IoErrorCode::Io in InputStream");
      saw_crc_error = true;
      break;
    }
    if (r.Value() == 0)
      break;
  }
  Require(saw_crc_error, "Streaming ZIP reader checks CRC32 before reporting EOF");

  // 3. Encrypted ZIP entries are rejected at Open (entry 0) and on access (later entry).
  const std::array enc0_spec{ZipSpecEntry{.name = "secret.txt", .payload = v1, .method = 0, .flags = 0x0001u}};
  auto enc0 = ArchiveReader::Open(BuildCustomZip(enc0_spec));
  Require(!enc0.Succeeded() && enc0.Error().code == ArchiveErrorCode::UnsupportedFormat,
          "Reject ZIP whose first entry is encrypted at Open");
  const std::array enc1_spec{
      ZipSpecEntry{.name = "plain.txt", .payload = v1, .method = 0},
      ZipSpecEntry{.name = "secret.txt", .payload = v2, .method = 0, .flags = 0x0001u},
  };
  auto enc1_reader = Value(ArchiveReader::Open(BuildCustomZip(enc1_spec)));
  Require(Value(enc1_reader.ReadEntryAt(0)) == v1, "Unencrypted entry remains readable by index");
  auto enc1_fail = enc1_reader.OpenEntryStreamAt(1);
  Require(!enc1_fail.Succeeded() && enc1_fail.Error().code == ArchiveErrorCode::UnsupportedFormat,
          "Reject encrypted entry in OpenEntryStreamAt");
  auto enc1_list = enc1_reader.ListEntries();
  Require(!enc1_list.Succeeded() && enc1_list.Error().code == ArchiveErrorCode::UnsupportedFormat,
          "Reject encrypted later entry in ListEntries");

  // 4. Empty memory inputs fail cleanly.
  auto empty_mem = ArchiveReader::Open(Bytes{});
  Require(!empty_mem.Succeeded() && empty_mem.Error().code == ArchiveErrorCode::UnsupportedFormat,
          "Empty Bytes buffer is not a valid archive");
  auto empty_ref = ArchiveReader::Open(BufferReference{});
  Require(!empty_ref.Succeeded() && empty_ref.Error().code == ArchiveErrorCode::UnsupportedFormat,
          "Empty BufferReference is not a valid archive");

  // 5. Large-entry-count (1,000 parts) in-memory ZIP created via OutputStream and randomly read in O(1).
  Bytes ooxml_bytes;
  auto ooxml_sink = OutputStream::FromWriter([&ooxml_bytes](std::span<const std::byte> chunk) -> IoResult<void> {
    ooxml_bytes.insert(ooxml_bytes.end(), chunk.begin(), chunk.end());
    return IoResult<void>::Success();
  });
  auto ooxml_writer = Value(ArchiveWriter::Create(std::move(ooxml_sink), ArchiveFormat::Zip));
  constexpr std::size_t part_count = 1000;
  for (std::size_t i = 0; i < part_count; ++i) {
    const std::string name = "xl/part_" + std::to_string(i) + ".xml";
    const std::string body = "<part id=\"" + std::to_string(i) + "\"/>";
    Value(ooxml_writer.AddEntry(name, std::as_bytes(std::span(body))));
  }
  Value(ooxml_writer.AddPath("local-tree", source_dir));
  Value(ooxml_writer.Finish());

  auto big_reader = Value(ArchiveReader::Open(std::move(ooxml_bytes)));
  const auto big_entries = Value(big_reader.ListEntries());
  Require(big_entries.size() > part_count, "List all 1000+ entries including AddPath tree");
  for (std::size_t i = part_count; i-- > 0;) {
    const std::string name = "xl/part_" + std::to_string(i) + ".xml";
    const std::string expected_body = "<part id=\"" + std::to_string(i) + "\"/>";
    const Bytes expected = make_bytes(expected_body);
    if ((i & 1u) == 0u) {
      Require(Value(big_reader.ReadEntry(name)) == expected, "O(1) path lookup matches expected part");
    } else {
      auto s = Value(big_reader.OpenEntryStreamAt(i));
      Require(DrainStream(s, 64) == expected, "O(1) indexed stream lookup matches expected part");
    }
  }

  // 6. OutputStream writer error propagation (write failure and close failure).
  auto failing_write = OutputStream::FromWriter([](std::span<const std::byte>) -> IoResult<void> {
    return IoResult<void>::Failure({IoErrorCode::PermissionDenied, "Injected write failure"});
  });
  auto fw_created = ArchiveWriter::Create(std::move(failing_write), ArchiveFormat::Zip);
  if (fw_created.Succeeded()) {
    auto fw = std::move(fw_created).Value();
    auto added = fw.AddEntry("a.txt", v1);
    auto ended = added.Succeeded() ? fw.Finish() : std::move(added);
    Require(!ended.Succeeded() && ended.Error().code == ArchiveErrorCode::Io && ended.Error().io_error &&
                ended.Error().io_error->code == IoErrorCode::PermissionDenied,
            "Preserve OutputStream write error");
  } else {
    Require(fw_created.Error().code == ArchiveErrorCode::Io && fw_created.Error().io_error &&
                fw_created.Error().io_error->code == IoErrorCode::PermissionDenied,
            "Preserve OutputStream write error on open");
  }

  auto failing_close = OutputStream::FromWriter(
      [](std::span<const std::byte>) -> IoResult<void> { return IoResult<void>::Success(); },
      []() -> IoResult<void> { return IoResult<void>::Failure({IoErrorCode::NoSpace, "Injected close failure"}); });
  auto fc = Value(ArchiveWriter::Create(std::move(failing_close), ArchiveFormat::Zip));
  Value(fc.AddEntry("a.txt", v1));
  auto fc_finish = fc.Finish();
  Require(!fc_finish.Succeeded() && fc_finish.Error().code == ArchiveErrorCode::Io && fc_finish.Error().io_error &&
              fc_finish.Error().io_error->code == IoErrorCode::NoSpace,
          "Preserve OutputStream close error on Finish");

  // 7. Moved-from reader rejects new methods with InvalidState.
  auto moved_target = std::move(big_reader);
  auto r_idx = big_reader.ReadEntryAt(0);
  auto s_path = big_reader.OpenEntryStream("xl/part_0.xml");
  auto s_idx = big_reader.OpenEntryStreamAt(0);
  Require(!r_idx.Succeeded() && r_idx.Error().code == ArchiveErrorCode::InvalidState && !s_path.Succeeded() &&
              s_path.Error().code == ArchiveErrorCode::InvalidState && !s_idx.Succeeded() &&
              s_idx.Error().code == ArchiveErrorCode::InvalidState,
          "Moved-from ArchiveReader reports InvalidState for indexed and streaming reads");
}

void CheckExtractEntries(ArchiveFormat format, const File& root, const Bytes& payload) {
  Require(root.CreateDirectory(), "Create batch test directory");
  File archive(root, "selection");
  auto writer = Value(ArchiveWriter::Create(archive, format));
  Value(writer.AddEntry("tree/nested/data", payload));
  Value(writer.AddEntry("tree/implicit/leaf", {}));
  Value(writer.AddEntry("tree/empty-file", {}));
  Value(writer.AddEntry("tree-other/file", {}));
  Value(writer.AddEntry("unselected", payload));
  Value(writer.AddDirectory("tree/empty"));
  Value(writer.AddDirectory("tree/nested"));
  Value(writer.AddDirectory("tree"));
  Value(writer.AddEntry("standalone", payload));
  Value(writer.Finish());

  auto reader = Value(ArchiveReader::Open(archive, {.max_output_bytes = 2 * payload.size()}));
  const std::array<std::string_view, 6> paths{
      "standalone", "tree/", "tree/nested/data", "tree", "tree/empty-file", "tree/"};
  File destination(root, "selected");
  Require(destination.CreateDirectory(), "Create batch destination");
  Value(reader.ExtractEntries(paths, destination));
  File tree(destination, "tree");
  Require(IoValue(File(File(tree, "nested"), "data").ReadBytes()) == payload &&
              IoValue(File(destination, "standalone").ReadBytes()) == payload,
          "Extract overlapping selections once within the shared byte budget");
  Require(File(tree, "empty").IsDirectory() && IoValue(File(tree, "empty-file").ReadBytes()).empty() &&
              File(File(tree, "implicit"), "leaf").Exists(),
          "Recursively extract empty entries and children preceding directory headers");
  Require(!File(destination, "tree-other").Exists() && !File(destination, "unselected").Exists(),
          "Match directory boundaries and skip unselected entries");

  auto conflict = reader.ExtractEntries(paths, destination);
  Require(!conflict.Succeeded() && conflict.Error().io_error &&
              conflict.Error().io_error->code == IoErrorCode::AlreadyExists &&
              IoValue(File(File(tree, "nested"), "data").ReadBytes()) == payload,
          "Preserve existing files during batch extraction");

  File absent(root, "absent");
  Value(reader.ExtractEntries({}, absent));
  Require(!absent.Exists(), "An empty selection does not access the destination");
  auto missing_destination = reader.ExtractEntries(paths, absent);
  Require(!missing_destination.Succeeded() && missing_destination.Error().io_error &&
              missing_destination.Error().io_error->code == IoErrorCode::NotFound && !absent.Exists(),
          "Require an existing batch destination");

  File invalid_destination(root, "invalid");
  Require(invalid_destination.CreateDirectory(), "Create invalid selection destination");
  for (const auto invalid : {std::string_view{}, std::string_view("bad\0path", 8)}) {
    const std::array<std::string_view, 2> invalid_paths{"tree", invalid};
    auto result = reader.ExtractEntries(invalid_paths, invalid_destination);
    Require(!result.Succeeded() && result.Error().code == ArchiveErrorCode::InvalidArgument &&
                !File(invalid_destination, "tree").Exists(),
            "Validate every requested path before extracting");
  }

  File file_only(root, "file-only");
  Require(file_only.CreateDirectory(), "Create file selection destination");
  const std::array<std::string_view, 1> file_path{"tree/nested/data"};
  Value(reader.ExtractEntries(file_path, file_only));
  Require(IoValue(File(File(File(file_only, "tree"), "nested"), "data").ReadBytes()) == payload &&
              !File(File(file_only, "tree"), "implicit").Exists(),
          "Extract an individual file and create its parents");

  File implicit(root, "implicit");
  Require(implicit.CreateDirectory(), "Create implicit directory destination");
  const std::array<std::string_view, 1> implicit_path{"tree/implicit/"};
  Value(reader.ExtractEntries(implicit_path, implicit));
  Require(File(File(File(implicit, "tree"), "implicit"), "leaf").Exists() &&
              !File(File(implicit, "tree"), "nested").Exists(),
          "Select a directory without an explicit directory entry");

  File missing(root, "missing");
  Require(missing.CreateDirectory(), "Create missing path destination");
  const std::array<std::string_view, 2> missing_paths{"TREE", "standalone"};
  auto not_found = reader.ExtractEntries(missing_paths, missing);
  Require(!not_found.Succeeded() && not_found.Error().code == ArchiveErrorCode::EntryNotFound &&
              IoValue(File(missing, "standalone").ReadBytes()) == payload && !File(missing, "tree").Exists(),
          "Match paths case-sensitively and retain completed files when a requested path is missing");

  File zero(root, "zero");
  Require(zero.CreateDirectory(), "Create zero byte budget destination");
  auto zero_reader = Value(ArchiveReader::Open(archive, {.max_output_bytes = 0}));
  const std::array<std::string_view, 1> empty_path{"tree/empty"};
  Value(zero_reader.ExtractEntries(empty_path, zero));
  Require(File(File(zero, "tree"), "empty").IsDirectory() &&
              !File(File(zero, "tree"), "empty-file").Exists(),
          "Skip file data outside the selection without using the output budget");

  File limited(root, "limited");
  Require(limited.CreateDirectory(), "Create bounded batch destination");
  auto limited_reader = Value(ArchiveReader::Open(archive, {.max_output_bytes = payload.size()}));
  auto oversized = limited_reader.ExtractEntries(paths, limited);
  Require(!oversized.Succeeded() && oversized.Error().code == ArchiveErrorCode::LimitExceeded &&
              IoValue(File(File(File(limited, "tree"), "nested"), "data").ReadBytes()) == payload &&
              !File(limited, "standalone").Exists(),
          "Share the output budget in archive order and remove an incomplete file");

  File count_limited(root, "count-limited");
  Require(count_limited.CreateDirectory(), "Create entry count limit destination");
  auto count_reader = Value(ArchiveReader::Open(archive, {.max_entries = 1}));
  auto too_many = count_reader.ExtractEntries(file_path, count_limited);
  Require(!too_many.Succeeded() && too_many.Error().code == ArchiveErrorCode::LimitExceeded &&
              File(File(File(count_limited, "tree"), "nested"), "data").Exists(),
          "Continue scanning after all selections match and count skipped entries");

  auto moved = std::move(reader);
  auto invalid_state = reader.ExtractEntries({}, absent);
  Require(!invalid_state.Succeeded() && invalid_state.Error().code == ArchiveErrorCode::InvalidState,
          "Reject batch extraction on a moved reader");
  Value(moved.ExtractEntries({}, absent));
}

int main(int argc, char** argv) {
  Require(argc == 2, "Missing test directory");
  File root(argv[1]);
  File source(root, "source");
  File plain(source, "file");
  File empty(source, "empty");
  File output(root, "output");
  Require(source.CreateDirectory() && empty.CreateDirectory() && output.CreateDirectory(), "Create directories");

  Bytes payload(320 * 1024);
  std::uint32_t random = 1;
  for (auto& byte : payload) {
    random = random * 1664525 + 1013904223;
    byte = static_cast<std::byte>(random >> 24);
  }
  Require(plain.WriteBytes(payload), "Write test payload");

  File default_archive(root, "default-archive");
  Value(CreateArchive(plain, default_archive));
  const auto zip_bytes = IoValue(default_archive.ReadBytes());
  Require(zip_bytes.size() >= 2 && zip_bytes[0] == std::byte{'P'} && zip_bytes[1] == std::byte{'K'},
          "Create ZIP by default");
  const auto single_file = Value(Value(ArchiveReader::Open(default_archive)).ListEntries());
  Require(single_file.size() == 1 && single_file.front().path == plain.Name(), "Keep source file name");

  File explicit_archive(root, "explicit-archive");
  Value(CreateArchive(source, explicit_archive, ArchiveFormat::TarGzip));
  const auto gzip_bytes = IoValue(explicit_archive.ReadBytes());
  Require(gzip_bytes.size() >= 2 && gzip_bytes[0] == std::byte{0x1f} && gzip_bytes[1] == std::byte{0x8b},
          "Select gzip-compressed TAR explicitly");
  Value(ExtractArchive(explicit_archive, output));
  Require(File(File(output, source.Name()), empty.Name()).IsDirectory(),
          "Keep the source directory and empty children");
  const File unpacked(File(output, source.Name()), plain.Name());
  const auto extract_conflict = ExtractArchive(explicit_archive, output);
  Require(!extract_conflict.Succeeded() && extract_conflict.Error().io_error &&
              extract_conflict.Error().io_error->code == IoErrorCode::AlreadyExists &&
              IoValue(unpacked.ReadBytes()) == payload,
          "Preserve existing files when extracting an archive");
  const auto missing_archive = ExtractArchive(File(root, "missing-archive"), output);
  Require(!missing_archive.Succeeded() && missing_archive.Error().io_error &&
              missing_archive.Error().io_error->code == IoErrorCode::NotFound,
          "Report an archive open failure");

  File bounded_output(root, "bounded-extraction");
  Require(bounded_output.CreateDirectory(), "Create bounded extraction destination");
  const auto too_many = ExtractArchive(default_archive, bounded_output, {.max_entries = 0});
  Require(!too_many.Succeeded() && too_many.Error().code == ArchiveErrorCode::LimitExceeded,
          "Apply the entry limit to whole-archive extraction");
  const auto too_large = ExtractArchive(default_archive, bounded_output, {.max_output_bytes = payload.size() - 1});
  Require(!too_large.Succeeded() && too_large.Error().code == ArchiveErrorCode::LimitExceeded &&
              !File(bounded_output, plain.Name()).Exists(),
          "Apply the output limit and remove the incomplete file");
  auto existing = CreateArchive(source, default_archive);
  Require(!existing.Succeeded() && existing.Error().io_error &&
              existing.Error().io_error->code == IoErrorCode::AlreadyExists &&
              IoValue(default_archive.ReadBytes()) == zip_bytes,
          "Preserve an existing destination");
  File incomplete(root, "incomplete.zip");
  auto missing_source = CreateArchive(File(root, "missing-source"), incomplete);
  Require(!missing_source.Succeeded() && !incomplete.Exists(), "Clean up an incomplete archive");

  constexpr std::string_view name = "entries/\xe8\xb5\x84\xe6\x96\x99.bin";
  const std::array formats{ArchiveFormat::Zip, ArchiveFormat::Tar, ArchiveFormat::TarGzip, ArchiveFormat::TarZstd};
  for (std::size_t index = 0; index < formats.size(); ++index) {
    File empty_archive(root, "empty-" + std::to_string(index));
    Value(Value(ArchiveWriter::Create(empty_archive, formats[index])).Finish());
    Require(Value(Value(ArchiveReader::Open(empty_archive)).ListEntries()).empty(), "List an empty archive");

    File archive(root, "archive-" + std::to_string(index));
    auto writer = Value(ArchiveWriter::Create(archive, formats[index]));
    Value(writer.AddEntry(name, payload));
    auto duplicate = writer.AddEntry(name, {});
    Require(!duplicate.Succeeded() && duplicate.Error().code == ArchiveErrorCode::DuplicateEntryPath,
            "Reject duplicate");
    Value(writer.AddDirectory("explicit-empty/"));
    Value(writer.AddEntry("empty-file", {}));
    Value(writer.AddPath("source", source));
    Value(writer.Finish());
    Value(writer.Finish());
    auto replacement = ArchiveWriter::Create(archive, formats[index]);
    Require(!replacement.Succeeded() && replacement.Error().io_error->code == IoErrorCode::AlreadyExists,
            "Preserve archive");

    auto reader = Value(ArchiveReader::Open(archive));
    const auto entries = Value(reader.ListEntries());
    Require(entries.size() == 6 && entries.front().path == name, "List file and directory entries");
    Require(Value(reader.ReadEntry(name)) == payload, "Read decompressed bytes");
    Require(Value(reader.ReadEntry("empty-file")).empty(), "Read an empty file");
    auto missing_read = reader.ReadEntry("missing");
    Require(!missing_read.Succeeded() && missing_read.Error().code == ArchiveErrorCode::EntryNotFound,
            "Report a missing entry when reading");
    auto directory_read = reader.ReadEntry(entries[1].path);
    Require(entries[1].kind == EntryKind::Directory && !directory_read.Succeeded() &&
                directory_read.Error().code == ArchiveErrorCode::UnsafeEntry,
            "Reject directories when reading");
    File extracted(root, "entry-" + std::to_string(index));
    Value(reader.ExtractEntry(name, extracted));
    Require(IoValue(extracted.ReadBytes()) == payload, "Single-entry byte round trip");
    auto conflict = reader.ExtractEntry(name, extracted);
    Require(!conflict.Succeeded() && conflict.Error().io_error->code == IoErrorCode::AlreadyExists,
            "Preserve existing entry");
    Require(IoValue(extracted.ReadBytes()) == payload, "Existing output unchanged");
    auto missing = reader.ExtractEntry("missing", extracted);
    Require(!missing.Succeeded() && missing.Error().code == ArchiveErrorCode::EntryNotFound, "Report missing entry");

    File directory(output, std::to_string(index));
    Require(directory.CreateDirectory(), "Create extraction destination");
    Value(reader.ExtractAll(directory));
    File subtree(directory, "source");
    Require(File(subtree, "empty").IsDirectory(), "Extract empty directory");
    Require(IoValue(File(directory, "empty-file").ReadBytes()).empty(), "Extract empty file");
    Require(IoValue(File(subtree, "file").ReadBytes()) == payload, "Full archive byte round trip");

    auto limited = Value(ArchiveReader::Open(archive, {.max_output_bytes = 100}));
    File limited_destination(root, "limited-" + std::to_string(index));
    auto over_limit = limited.ExtractEntry(name, limited_destination);
    Require(!over_limit.Succeeded() && over_limit.Error().code == ArchiveErrorCode::LimitExceeded,
            "Enforce extraction limit");
    Require(!limited_destination.Exists(), "Remove incomplete extraction");
    auto bounded = Value(ArchiveReader::Open(archive, {.max_output_bytes = payload.size() - 1}));
    auto oversized = bounded.ReadEntry(name);
    Require(!oversized.Succeeded() && oversized.Error().code == ArchiveErrorCode::LimitExceeded,
            "Enforce the cumulative read limit");
    auto exact = Value(ArchiveReader::Open(archive, {.max_output_bytes = payload.size()}));
    Require(Value(exact.ReadEntry(name)) == payload, "Read an entry exactly at the limit");

    CheckExtractEntries(formats[index], File(output, "batch-" + std::to_string(index)), payload);
  }

  for (const auto format : {CompressionFormat::Gzip, CompressionFormat::Zstd}) {
    const auto suffix = format == CompressionFormat::Gzip ? ".gz" : ".zst";
    File compressed(root, std::string("compressed") + suffix);
    File uncompressed(root, std::string("uncompressed") + suffix);
    Value(CompressStream(IoValue(plain.OpenRead()), IoValue(compressed.OpenWrite()), format));
    Require(Value(DecompressStream(IoValue(compressed.OpenRead()), IoValue(uncompressed.OpenWrite()), format)) ==
                payload.size(),
            "Report decompressed size");
    Require(IoValue(uncompressed.ReadBytes()) == payload, "Stream byte round trip");
    auto limited = DecompressStream(IoValue(compressed.OpenRead()), IoValue(uncompressed.OpenWrite()), format, 100);
    Require(!limited.Succeeded() && limited.Error().code == ArchiveErrorCode::LimitExceeded, "Enforce decoder limit");
    auto bytes = IoValue(compressed.ReadBytes());
    const auto frame = bytes;
    bytes.insert(bytes.end(), frame.begin(), frame.end());
    Require(compressed.WriteBytes(bytes), "Write concatenated frames");
    Require(Value(DecompressStream(IoValue(compressed.OpenRead()), IoValue(uncompressed.OpenWrite()), format)) ==
                2 * payload.size(),
            "Decode concatenated frames");
    bytes = frame;
    bytes.back() ^= std::byte{1};
    Require(compressed.WriteBytes(bytes), "Write corrupt checksum");
    auto corrupt = DecompressStream(IoValue(compressed.OpenRead()), IoValue(uncompressed.OpenWrite()), format);
    Require(!corrupt.Succeeded() && corrupt.Error().code == ArchiveErrorCode::InvalidData, "Reject corrupt checksum");
    bytes = frame;
    bytes.pop_back();
    Require(compressed.WriteBytes(bytes), "Write truncated compressed stream");
    auto truncated = DecompressStream(IoValue(compressed.OpenRead()), IoValue(uncompressed.OpenWrite()), format);
    Require(!truncated.Succeeded() && truncated.Error().code == ArchiveErrorCode::InvalidData, "Reject truncation");
  }

  File fixture(root, "fixture.tar");
  const std::array<std::string_view, 2> repeated{"duplicate", "duplicate"};
  WriteTarFixture(fixture, repeated, AE_IFREG);
  {
    auto reader = Value(ArchiveReader::Open(fixture));
    Require(Value(reader.ListEntries()).size() == repeated.size(), "Retain repeated paths in listings");
    File destination(output, "duplicate");
    auto extracted = reader.ExtractEntry(repeated.front(), destination);
    Require(!extracted.Succeeded() && extracted.Error().code == ArchiveErrorCode::DuplicateEntryPath &&
                !destination.Exists(),
            "Ambiguous extraction must leave the destination untouched");
    auto read = reader.ReadEntry(repeated.front());
    Require(!read.Succeeded() && read.Error().code == ArchiveErrorCode::DuplicateEntryPath,
            "Reject ambiguous paths when reading");
    auto batch = reader.ExtractEntries(repeated, output);
    Require(!batch.Succeeded() && batch.Error().code == ArchiveErrorCode::DuplicateEntryPath &&
                destination.Exists() && IoValue(destination.ReadBytes()).empty(),
            "Report a repeated selected path after retaining the first completed entry");
  }
  {
    const std::array<std::string_view, 2> repeated_children{"tree/file", "tree/./file"};
    WriteTarFixture(fixture, repeated_children, AE_IFREG);
    auto reader = Value(ArchiveReader::Open(fixture));
    File destination(output, "repeated-children");
    Require(destination.CreateDirectory(), "Create repeated children destination");
    const std::array<std::string_view, 1> paths{"tree"};
    auto result = reader.ExtractEntries(paths, destination);
    Require(!result.Succeeded() && result.Error().code == ArchiveErrorCode::DuplicateEntryPath &&
                File(File(destination, "tree"), "file").Exists(),
            "Detect repeated output paths within a recursive selection");
  }
  {
    const std::array<std::string_view, 4> names{"../outside", "duplicate", "duplicate", "safe"};
    WriteTarFixture(fixture, names, AE_IFREG);
    auto reader = Value(ArchiveReader::Open(fixture));
    File destination(output, "safe-selection");
    Require(destination.CreateDirectory(), "Create safe selection destination");
    const std::array<std::string_view, 1> paths{"safe"};
    Value(reader.ExtractEntries(paths, destination));
    Require(File(destination, "safe").Exists() && !File(destination, "duplicate").Exists(),
            "Skip unsafe and repeated entries outside the selection");
  }
  auto rejects_fixture = [&](std::string_view path, int type, bool hardlink = false) {
    WriteTarFixture(fixture, std::span(&path, 1), type, hardlink);
    auto reader = Value(ArchiveReader::Open(fixture));
    auto result = reader.ExtractAll(output);
    Require(!result.Succeeded() && result.Error().code == ArchiveErrorCode::UnsafeEntry, "Reject unsafe entry");
    auto read = reader.ReadEntry(path);
    Require(!read.Succeeded() && read.Error().code == ArchiveErrorCode::UnsafeEntry, "Reject unsafe reads");
    const auto selected_path = path.starts_with("tree/") ? std::string_view("tree") : path;
    auto batch = reader.ExtractEntries(std::span(&selected_path, 1), output);
    Require(!batch.Succeeded() && batch.Error().code == ArchiveErrorCode::UnsafeEntry,
            "Reject unsafe entries selected directly or through a directory");
  };
  rejects_fixture("../outside", AE_IFREG);
  rejects_fixture("symbolic", AE_IFLNK);
  rejects_fixture("hard", AE_IFREG, true);
  rejects_fixture("tree/../outside", AE_IFREG);
  rejects_fixture("tree/symbolic", AE_IFLNK);
  rejects_fixture("tree/hard", AE_IFREG, true);
  Require(!File(root, "outside").Exists(), "Extraction stayed under the destination");

  CheckOoxmlAndZipIndex(root, source);

  std::cout << "Archive and compression checks passed.\n";
}
