# Lib-Archive

Lib-Archive provides C++20 archive and stream compression APIs for HuxerUI applications.
Create archives from files, directories, or in-memory data. List entries, read individual
files into memory, or extract them to disk.

## Formats

| Format | Operations |
| --- | --- |
| ZIP (`.zip`), TAR (`.tar`), compressed TAR (`.tar.gz`, `.tar.zst`) | Create, list, read an entry, extract selected entries, or extract the full archive |
| 7z (`.7z`), compressed TAR (`.tar.xz`, `.tar.bz2`) | The same archive operations, enabled at build time |
| RAR / RAR5 (`.rar`) | List, read, and extract; creation is unavailable |
| CAB (`.cab`) | List, read, extract, and create MSZIP cabinets, enabled at build time |
| gzip (`.gz`), Zstandard (`.zst`), XZ (`.xz`), Bzip2 (`.bz2`) | Compress or decompress a byte stream using synchronous or asynchronous HuxerUI streams |

Support covers single-volume, unencrypted archives. Specific compression methods
remain dependent on the compiled codecs and backend. 7z creation uses LZMA2.
RAR support retains libarchive's restrictions, including unsupported solid RAR4
archives. Solid RAR5 entries can be selected and extracted in a single traversal.

## Installation

Use the HuxerUI SDK, CMake 3.20 or newer, and a toolchain with C and C++20 support.
Add one of the following `huxerui_use_library()` calls after `huxerui_add_app()` in
your application's `CMakeLists.txt`. Replace `my_app` with your application target.

### Pin a commit

Set `LIB_ARCHIVE_COMMIT` to the full 40-character SHA of the Lib-Archive revision you want to build.

```cmake
huxerui_use_library(my_app
    TARGET HuxerUI::Archive
    URL "https://github.com/HuxerUI/Lib-Archive.git"
    COMMIT "${LIB_ARCHIVE_COMMIT}"
)
```

### Pin a tag

Use `v0.1.0` to pin the first Lib-Archive release.
Choose a newer commit containing configurable formats to use the options and
capability queries described below; the first release contains the original API.

```cmake
huxerui_use_library(my_app
    TARGET HuxerUI::Archive
    URL "https://github.com/HuxerUI/Lib-Archive.git"
    TAG "v0.1.0"
)
```

### Use a local checkout

```cmake
huxerui_use_library(my_app
    TARGET HuxerUI::Archive
    PATH "${CMAKE_CURRENT_SOURCE_DIR}/../Lib-Archive"
)
```

Include `<huxerui/archive.h>` to use the `huxerui::archive` namespace. The first
configure downloads the pinned dependencies required by the selected features.
The C++ module interface is available as `import huxerui.archive;`.

## Format configuration

Set these CMake options before `huxerui_use_library()`. Public declarations and
enum values remain available when a feature is disabled; operations that require
it return `UnsupportedFormat`.

| CMake option | Default | Capability |
| --- | --- | --- |
| `HUXERUI_ARCHIVE_ENABLE_ZIP` | ON | ZIP reading and creation |
| `HUXERUI_ARCHIVE_ENABLE_TAR` | ON | TAR reading and creation |
| `HUXERUI_ARCHIVE_ENABLE_GZIP` | ON | gzip streams and gzip-filtered TAR |
| `HUXERUI_ARCHIVE_ENABLE_ZSTD` | ON | Zstandard streams and Zstandard-filtered TAR |
| `HUXERUI_ARCHIVE_ENABLE_7Z` | OFF | 7z reading and creation |
| `HUXERUI_ARCHIVE_ENABLE_RAR` | OFF | RAR and RAR5 reading |
| `HUXERUI_ARCHIVE_ENABLE_XZ` | OFF | XZ streams and XZ-filtered TAR |
| `HUXERUI_ARCHIVE_ENABLE_BZIP2` | OFF | Bzip2 streams and Bzip2-filtered TAR |
| `HUXERUI_ARCHIVE_ENABLE_CAB` | OFF | CAB reading and MSZIP creation |

Compressed TAR requires both TAR and its compression option. Dependencies are
derived from all consumers: ZIP, gzip, 7z, and CAB need zlib; 7z and XZ need
liblzma; Zstandard needs libzstd; Bzip2 needs libbz2. Disabling gzip alone therefore
keeps zlib when ZIP is enabled. Reading 7z archives that use Bzip2 or Zstandard
additionally requires the corresponding codec options.

```cmake
set(HUXERUI_ARCHIVE_ENABLE_7Z ON CACHE BOOL "")
set(HUXERUI_ARCHIVE_ENABLE_RAR ON CACHE BOOL "")
set(HUXERUI_ARCHIVE_ENABLE_XZ ON CACHE BOOL "")
set(HUXERUI_ARCHIVE_ENABLE_BZIP2 ON CACHE BOOL "")
set(HUXERUI_ARCHIVE_ENABLE_CAB ON CACHE BOOL "")
```

For a ZIP-only build, leave ZIP enabled and disable TAR, GZIP, and ZSTD. The new
options already default to OFF. Changes must rebuild Lib-Archive itself;
consumer-only preprocessor definitions cannot change a prebuilt library.
The format macros are private library build settings. Host code can query actual
support with the capability functions below.

### mcpp

The mcpp features are `zip`, `tar`, `gzip`, `zstd`, `7z`, `rar`, `xz`, `bzip2`, and
`cab`. The default set is `zip`, `tar`, `gzip`, and `zstd`. A dependency may opt
out of that set and select individual features:

```toml
[dependencies]
huxerui.archive = { path = "../Lib-Archive", default-features = false, features = ["zip", "7z", "rar", "xz"] }
```

The build program uses `mcpp.deps.cmake` to build and install the same pinned,
private dependencies with mcpp's resolved target toolchain and applies the same
format configuration to the library's translation units. CMake remains required for
the dependency build and is provisioned by the mcpp plugin.

## Capability queries

Query the compiled library without opening a file or handling an `ArchiveResult`:

```cpp
using namespace huxerui;

const auto rar = archive::GetArchiveCapabilities(archive::ArchiveFormat::Rar);
if (rar.can_read) {
  // Offer RAR extraction.
}

const bool xz = archive::IsCompressionFormatSupported(archive::CompressionFormat::Xz);
```

`GetArchiveCapabilities()` reports separate `can_read` and `can_write` values.
`IsCompressionFormatSupported()` covers both directions and both synchronous and
asynchronous stream APIs. Unknown enum values report no capabilities. Individual
operations still validate the actual input's features and integrity.

## Quick start

Package a file or directory as a ZIP. `CreateArchive()` stores the source under
its original name. Pass an `ArchiveFormat` as the third argument to select
another format.

```cpp
#include <huxerui/archive.h>

using namespace huxerui;

auto PackAssets() {
  return archive::CreateArchive(File("assets"), File("assets.zip"));
}
```

Extract an archive into an existing directory. `ExtractArchive()` recognizes
the format from the file contents.

```cpp
auto UnpackAssets() {
  return archive::ExtractArchive(File("assets.zip"), File("output"));
}
```

Check `Succeeded()` before accessing `Value()` or `Error()` on an `ArchiveResult`.

## Read and write entries

Open a local `File`, a readable `RandomAccessStream`, a zero-copy `BufferReference`,
or owned `Bytes` with `ArchiveReader::Open()` to detect the archive format. ZIP
archives index their Central Directory at open time so entry lookup, indexed access,
and streaming decompression run in O(1) for Stored and Deflate entries. Use
`ListEntries()` to obtain archive entries in archive order. `ReadEntry(path)` and
`OpenEntryStream(path)` match paths case-sensitively and report `DuplicateEntryPath`
when multiple entries match. `ReadEntryAt(index)` and `OpenEntryStreamAt(index)`
read or stream an ordinary file directly by its 0-based `ListEntries()` index,
allowing callers (such as OOXML/OPC readers) to implement custom path normalization
and duplicate resolution without filesystem path restrictions. Opened `InputStream`
handles retain the underlying source and may be read interleaved or after the reader
is destroyed. Compressed TAR may require a full scan followed by a second pass.

Use `ExtractEntries(paths, destination_directory)` to extract a selection in one
traversal, preserving relative paths and creating parent directories as needed.
Paths are case-sensitive. Selecting a directory recursively includes all descendants
and empty directories. A trailing slash is optional, and a directory can be selected
even when only its descendants have entries in the archive. Repeated and overlapping
selections extract each entry once. An empty selection succeeds without accessing
the destination. Extraction rules apply to selected entries. The scan continues
to the end to detect repeated selected paths. A missing path
returns `EntryNotFound`, and an ambiguous selected path returns `DuplicateEntryPath`.
Files already extracted remain if either error is found later in the scan.

For an open `ArchiveReader` named `reader`, select a directory tree and one file:

```cpp
const std::string_view paths[] = {"assets/", "config/settings.json"};
auto result = reader.ExtractEntries(paths, File("output"));
```

Use `ArchiveWriter::Create(destination, format)` with a local `File` or a sequential
`OutputStream` (including in-memory writers created with `OutputStream::FromWriter()`)
to choose the entries in the archive. Add in-memory content with
`AddEntry("config/settings.json", bytes)`, local files and directory trees with
`AddPath()`, or an explicit directory with `AddDirectory()`. Check `Finish()` to
ensure the archive trailer and output have been finalized. Sequential `OutputStream`
creation supports all writable formats except CAB, which requires a random-access file.

CAB creation uses a portable MSZIP writer over HuxerUI random-access streams and
zlib. It supports up to 65,535 files, 255-byte UTF-8 entry paths, and 65,535 data
blocks of up to 32 KiB. The destination stages compressed blocks and is finalized by
`Finish()` without holding the archive contents in memory. CAB cannot represent
explicit or empty directories: `AddDirectory()` and empty directories encountered
by `AddPath()` return `UnsupportedFormat`. Non-empty directory trees are stored
through their file paths. An empty CAB also returns `UnsupportedFormat`.

## Extraction rules and limits

Extraction preserves existing files. It rejects archive links, special files, unsafe
paths, and links encountered below the extraction root. The caller controls the
destination tree for the duration of the operation. Completed files remain if a
later entry fails.
Extraction restores file contents and directory structure; archived permissions
and timestamps are not applied.

`ArchiveReadOptions` defaults to 100,000 entries per traversal and 1 GiB of actual
decompressed output per call. Batch and whole-archive extraction share the byte
limit across all selected files. Skipped entries still count toward the entry limit.
Data discarded while scanning or decoding skipped entries does not consume the
output byte budget, which also does not limit decoder memory or CPU work.
Pass custom options to `ArchiveReader::Open()` or `ExtractArchive()` to change
either limit. `ReadEntry()` holds the full output in memory.

## Stream compression

Use `CompressStream()` and `DecompressStream()` with synchronous HuxerUI streams.
Use `CompressStreamAsync()` and `DecompressStreamAsync()` with asynchronous streams.
Select gzip, Zstandard, XZ, or Bzip2 with `CompressionFormat`. Each operation takes ownership
of both streams and closes the destination on success. The result contains the
number of bytes written. The stream decompression functions default to a 256 MiB
output limit. Standalone XZ decoding additionally limits decoder memory to 128 MiB;
Zstandard limits its decoder window to 128 MiB. These are independent of the
decompressed output byte limit.

## Web

Use HuxerUI's `FileReference::OpenReadAsync()` and application temporary storage for
archives picked in a browser. The preview copies the input in chunks and caps it at
64 MiB before calling the synchronous archive API. The complete temporary file still
occupies browser memory. Archive creation and extraction can also target temporary
storage, then use `FilePicker::SaveFileAsync()` where available.

## Build and test

With a configured HuxerUI SDK, configure the library and run CTest on a desktop build.

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

The archive tests run with the default format set. Format/capability tests also
run in trimmed configurations. When the SDK testing component is available,
windowless async tests exercise the real Task execution context.

For the Emscripten format and async tests, use the Emscripten toolchain and enable
the desired features with the options above:

```sh
emcmake cmake -S tests/web -B build/formats-web -DHUXERUI_ARCHIVE_ENABLE_7Z=ON -DHUXERUI_ARCHIVE_ENABLE_RAR=ON -DHUXERUI_ARCHIVE_ENABLE_XZ=ON -DHUXERUI_ARCHIVE_ENABLE_BZIP2=ON -DHUXERUI_ARCHIVE_ENABLE_CAB=ON
cmake --build build/formats-web
node tests/web/run.mjs build/formats-web
```

These tests require the SDK's Web testing component. External archive fixtures
and their provenance are documented in [tests/fixtures](tests/fixtures).

The [preview application](examples/preview) opens and lists an archive, saves a
selected entry, and creates a sample ZIP from in-memory data.

## Third-party dependencies

The downloaded sources retain their upstream notices.
[libarchive 3.8.11](https://github.com/libarchive/libarchive/blob/v3.8.11/COPYING),
[zlib 1.4](https://github.com/madler/zlib/blob/v1.4/LICENSE), and
[Zstandard 1.5.7](https://github.com/facebook/zstd/blob/v1.5.7/LICENSE) are linked
as private dependencies when needed. Optional dependencies are
[XZ Utils / liblzma 5.8.5](https://github.com/tukaani-project/xz/blob/v5.8.5/COPYING) and
[bzip2 1.0.8](https://sourceware.org/bzip2/).
The CAB writer implements the [Microsoft Cabinet format](https://learn.microsoft.com/en-us/openspecs/windows_protocols/ms-cab/).
