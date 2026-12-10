#pragma once

// Defaults for builds that compile these sources directly; CMake and mcpp supply explicit values.
// Compile all library translation units with the same values. These are private library build settings.
#ifndef HUXERUI_ARCHIVE_ENABLE_ZIP
#define HUXERUI_ARCHIVE_ENABLE_ZIP 1
#endif
#ifndef HUXERUI_ARCHIVE_ENABLE_TAR
#define HUXERUI_ARCHIVE_ENABLE_TAR 1
#endif
#ifndef HUXERUI_ARCHIVE_ENABLE_GZIP
#define HUXERUI_ARCHIVE_ENABLE_GZIP 1
#endif
#ifndef HUXERUI_ARCHIVE_ENABLE_ZSTD
#define HUXERUI_ARCHIVE_ENABLE_ZSTD 1
#endif
#ifndef HUXERUI_ARCHIVE_ENABLE_7Z
#define HUXERUI_ARCHIVE_ENABLE_7Z 0
#endif
#ifndef HUXERUI_ARCHIVE_ENABLE_RAR
#define HUXERUI_ARCHIVE_ENABLE_RAR 0
#endif
#ifndef HUXERUI_ARCHIVE_ENABLE_XZ
#define HUXERUI_ARCHIVE_ENABLE_XZ 0
#endif
#ifndef HUXERUI_ARCHIVE_ENABLE_BZIP2
#define HUXERUI_ARCHIVE_ENABLE_BZIP2 0
#endif
#ifndef HUXERUI_ARCHIVE_ENABLE_CAB
#define HUXERUI_ARCHIVE_ENABLE_CAB 0
#endif
