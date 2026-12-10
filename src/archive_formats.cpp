#include "archive_internal.h"

namespace huxerui::archive {

ArchiveCapabilities GetArchiveCapabilities(ArchiveFormat format) noexcept {
  bool available = false;
  switch (format) {
  case ArchiveFormat::Zip:
    available = HUXERUI_ARCHIVE_ENABLE_ZIP;
    break;
  case ArchiveFormat::Tar:
    available = HUXERUI_ARCHIVE_ENABLE_TAR;
    break;
  case ArchiveFormat::TarGzip:
    available = HUXERUI_ARCHIVE_ENABLE_TAR && HUXERUI_ARCHIVE_ENABLE_GZIP;
    break;
  case ArchiveFormat::TarZstd:
    available = HUXERUI_ARCHIVE_ENABLE_TAR && HUXERUI_ARCHIVE_ENABLE_ZSTD;
    break;
  case ArchiveFormat::SevenZip:
    available = HUXERUI_ARCHIVE_ENABLE_7Z;
    break;
  case ArchiveFormat::TarXz:
    available = HUXERUI_ARCHIVE_ENABLE_TAR && HUXERUI_ARCHIVE_ENABLE_XZ;
    break;
  case ArchiveFormat::TarBzip2:
    available = HUXERUI_ARCHIVE_ENABLE_TAR && HUXERUI_ARCHIVE_ENABLE_BZIP2;
    break;
  case ArchiveFormat::Rar:
    return {HUXERUI_ARCHIVE_ENABLE_RAR != 0, false};
  case ArchiveFormat::Cab:
    available = HUXERUI_ARCHIVE_ENABLE_CAB;
    break;
  default:
    break;
  }
  return {available, available};
}

bool IsCompressionFormatSupported(CompressionFormat format) noexcept {
  switch (format) {
  case CompressionFormat::Gzip:
    return HUXERUI_ARCHIVE_ENABLE_GZIP;
  case CompressionFormat::Zstd:
    return HUXERUI_ARCHIVE_ENABLE_ZSTD;
  case CompressionFormat::Xz:
    return HUXERUI_ARCHIVE_ENABLE_XZ;
  case CompressionFormat::Bzip2:
    return HUXERUI_ARCHIVE_ENABLE_BZIP2;
  default:
    return false;
  }
}

} // namespace huxerui::archive
