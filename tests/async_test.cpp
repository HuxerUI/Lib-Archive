#include <huxerui/archive.h>
#include <huxerui/huxerui.h>
#include <huxerui/testing/ui_test.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iostream>

using namespace huxerui;
using namespace huxerui::archive;
using namespace huxerui::testing;

namespace {

void Require(bool condition, const char* message) {
  if (!condition) {
    std::cerr << message << '\n';
    std::exit(1);
  }
}

AsyncInputStream Input(const Bytes& bytes) {
  return AsyncInputStream::FromReader(
      [&bytes, position = std::size_t{0}](std::stop_token, std::size_t maximum) mutable -> Task<IoResult<Bytes>> {
        const auto count = std::min({maximum, std::size_t{111}, bytes.size() - position});
        Bytes chunk(bytes.begin() + position, bytes.begin() + position + count);
        position += count;
        co_return IoResult<Bytes>::Success(std::move(chunk));
      });
}

AsyncOutputStream Output(Bytes& bytes, bool& closed) {
  return AsyncOutputStream::FromWriter(
      [&bytes](std::stop_token, Bytes chunk) -> Task<IoResult<void>> {
        bytes.insert(bytes.end(), chunk.begin(), chunk.end());
        co_return IoResult<void>::Success();
      },
      [&closed](std::stop_token) -> Task<IoResult<void>> {
        closed = true;
        co_return IoResult<void>::Success();
      });
}

Task<void> CheckCodecs(const Bytes& payload) {
  for (const auto format :
       {CompressionFormat::Gzip, CompressionFormat::Zstd, CompressionFormat::Xz, CompressionFormat::Bzip2}) {
    Bytes encoded;
    bool encoded_closed = false;
    auto compressed = co_await CompressStreamAsync(Input(payload), Output(encoded, encoded_closed), format);
    if (!IsCompressionFormatSupported(format)) {
      Require(!compressed.Succeeded() && compressed.Error().code == ArchiveErrorCode::UnsupportedFormat &&
                  !encoded_closed && encoded.empty(),
              "Disabled async encoders reject the format");
      auto rejected = co_await DecompressStreamAsync(Input(payload), Output(encoded, encoded_closed), format);
      Require(!rejected.Succeeded() && rejected.Error().code == ArchiveErrorCode::UnsupportedFormat,
              "Disabled async decoders reject the format");
      continue;
    }
    Require(compressed.Succeeded() && compressed.Value() == encoded.size() && encoded_closed,
            "Async compression reports its byte count and closes the output");
    Bytes decoded;
    bool decoded_closed = false;
    auto decompressed =
        co_await DecompressStreamAsync(Input(encoded), Output(decoded, decoded_closed), format, payload.size());
    Require(decompressed.Succeeded() && decompressed.Value() == payload.size() && decoded == payload && decoded_closed,
            "Async codecs round trip irregular input chunks at the exact limit");

    decoded.clear();
    decoded_closed = false;
    auto limited =
        co_await DecompressStreamAsync(Input(encoded), Output(decoded, decoded_closed), format, payload.size() - 1);
    Require(!limited.Succeeded() && limited.Error().code == ArchiveErrorCode::LimitExceeded &&
                decoded.size() <= payload.size() - 1 && !decoded_closed,
            "Async decompression enforces its output limit without finalizing partial output");

    auto failing = AsyncOutputStream::FromWriter([](std::stop_token, Bytes) -> Task<IoResult<void>> {
      co_return IoResult<void>::Failure({IoErrorCode::PermissionDenied, "Test output failure"});
    });
    auto failed = co_await CompressStreamAsync(Input(payload), std::move(failing), format);
    Require(!failed.Succeeded() && failed.Error().code == ArchiveErrorCode::Io && failed.Error().io_error &&
                failed.Error().io_error->code == IoErrorCode::PermissionDenied,
            "Async codecs preserve the original stream error");
  }
}

struct TestRun {
  const Bytes& payload;
  bool complete = false;
};

TestRun* current_run = nullptr;

View Root() {
  const auto tasks = UseTaskScope();
  auto* run = current_run;
  return Button("Run codecs").OnClick([tasks, run] {
    tasks.Launch([run]() -> Task<void> {
      co_await CheckCodecs(run->payload);
      run->complete = true;
    });
  });
}

} // namespace

int main() {
  Bytes payload(128 * 1024);
  std::uint32_t random = 1;
  for (auto& byte : payload) {
    random = random * 1664525 + 1013904223;
    byte = static_cast<std::byte>(random >> 24);
  }
  TestRun run{payload};
  current_run = &run;
  const Application application(Root);
  UiTest ui(application);
  ui.Find(UiSelector::Text("Run codecs")).Tap();
  ui.PumpUntil([&] { return run.complete; }, {.step = std::chrono::milliseconds(1)});
  std::cout << "Asynchronous codec checks passed.\n";
}
