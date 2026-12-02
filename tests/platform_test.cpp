#include <cmath>
#include <cstdio>
#include <filesystem>
#include <locale>
#include <string>

#include "base/threemf.h"
#include "platform.h"
#include "u1c/threemf_engine.hpp"
#include "util/fsio.h"
#include "util/scan.h"

namespace {

int failed = 0;

/** @brief Record a failure without skipping later platform checks. */
void check(bool ok, const char* label) {
  std::printf("%s %s\n", ok ? "OK  " : "FAIL", label);
  if (!ok) {
    ++failed;
  }
}

struct CommaDecimal : std::numpunct<char> {
  char do_decimal_point() const override { return ','; }
};

}  // namespace

int main(int argc, char** argv) {
  namespace fs = std::filesystem;
  const auto original_locale = std::locale();
  std::locale::global(std::locale(original_locale, new CommaDecimal));
  check(u1c::scan::decimal_number("1.25") == 1.25, "decimal parsing ignores the host C++ locale");
  check(u1c::scan::decimal_number("-2e-1") == -0.2, "signed exponent parsing");
  for (const char* invalid : {"", "+1", " 1", "1 ", "1,5", "0x1p0", "1e999", "1e-999", "2%", "1x"}) {
    check(!u1c::scan::decimal_number(invalid), invalid);
  }
  const auto nan = u1c::scan::decimal_number("nan");
  const auto inf = u1c::scan::decimal_number("inf");
  check(nan && std::isnan(*nan) && inf && std::isinf(*inf), "non-finite tokens remain available for validation");
  std::locale::global(original_locale);

  check(u1c::test::has_dir(u1c::test::exe_dir()), "executable directory is available");
  const fs::path folder = fs::temp_directory_path() / fs::u8path(u8"u1c-platform-路径");
  check(u1c::fsio::make_dirs(folder.u8string()), "create UTF-8 directory");
  const std::string archive_path = (folder / fs::u8path(u8"模型.3mf")).u8string();
  u1c::ThreemfDoc doc;
  doc.set_text("3D/3dmodel.model", "<model/>");
  doc.set_text("Metadata/binary.bin", std::string("A\0B", 3));
  const auto saved = doc.save(archive_path);
  check(saved.has_value(), "write archive through UTF-8 path");
  const auto loaded = u1c::ThreemfDoc::load_raw(archive_path);
  check(loaded && loaded.value().entries == doc.entries, "archive entry bytes survive UTF-8 file IO");

  if (argc > 1) {
    u1c::test::SharedLibrary library(argv[1]);
    check(static_cast<bool>(library), "load native shared library");
    if (!library) {
      std::fprintf(stderr, "%s\n", library.error().c_str());
    } else {
      using Version = const char*(U1C_CALL*)();
      using Init = int(U1C_CALL*)(const char*, const char*);
      using Free = void(U1C_CALL*)(void*);
      const auto version = library.symbol<Version>("u1c_version");
      const auto init = library.symbol<Init>("u1c_init");
      const auto release = library.symbol<Free>("u1c_free");
      check(version && init && release, "C ABI exports are visible");
      if (version && init && release) {
        check(version()[0] != '\0', "C ABI version is callable");
        check(init(nullptr, nullptr) != 0, "C ABI rejects an empty asset root");
        release(nullptr);
      }
      if (argc > 2) {
        const auto factory = library.symbol<decltype(&u1c_make_threemf_engine)>("u1c_make_threemf_engine");
        check(factory != nullptr, "C++ engine factory is exported");
        if (factory) {
          auto* engine = factory();
          check(engine != nullptr, "C++ engine factory is callable");
          if (engine) {
            check(!engine->version().empty(), "C++ vtable returns an owned string");
            check(!engine->init(""), "C++ vtable returns a validation error");
            check(engine->probe_3mf(archive_path).has_value(), "C++ vtable probes UTF-8 paths without assets");
          }
        }
      }
    }
  }
  std::error_code error;
  fs::remove(fs::u8path(archive_path), error);
  fs::remove(folder, error);
  std::printf(failed ? "\n%d FAILED\n" : "\nall passed\n", failed);
  return failed ? 1 : 0;
}
