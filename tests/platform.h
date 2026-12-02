#pragma once

#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#else
#include <dlfcn.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#else
#include <unistd.h>
#endif
#endif

namespace u1c::test {

/** @return Executable directory in UTF-8, independent of the current working directory. */
inline std::string exe_dir() {
#if defined(_WIN32)
  std::vector<wchar_t> path(512);
  for (;;) {
    const DWORD size = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!size) {
      throw std::runtime_error("GetModuleFileNameW failed");
    }
    if (size < path.size()) {
      return std::filesystem::path(std::wstring(path.data(), size)).parent_path().u8string();
    }
    path.resize(path.size() * 2);
  }
#elif defined(__APPLE__)
  uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  std::vector<char> path(size);
  if (_NSGetExecutablePath(path.data(), &size) != 0) {
    throw std::runtime_error("_NSGetExecutablePath failed");
  }
  return std::filesystem::canonical(std::filesystem::u8path(path.data())).parent_path().u8string();
#else
  std::vector<char> path(512);
  for (;;) {
    const auto size = readlink("/proc/self/exe", path.data(), path.size());
    if (size < 0) {
      throw std::runtime_error("readlink /proc/self/exe failed");
    }
    if (static_cast<size_t>(size) < path.size()) {
      return std::filesystem::u8path(std::string(path.data(), static_cast<size_t>(size))).parent_path().u8string();
    }
    path.resize(path.size() * 2);
  }
#endif
}

/** @return Whether a UTF-8 path names an existing directory. */
inline bool has_dir(const std::string& path) {
  std::error_code error;
  return std::filesystem::is_directory(std::filesystem::u8path(path), error);
}

/** @brief Preserve LF output for the reference dumper on Windows. */
inline void binary_stdout() {
#if defined(_WIN32)
  _setmode(_fileno(stdout), _O_BINARY);
#endif
}

class SharedLibrary {
 public:
  explicit SharedLibrary(const std::string& path) {
#if defined(_WIN32)
    handle_ = LoadLibraryW(std::filesystem::u8path(path).c_str());
    if (!handle_) {
      error_ = "LoadLibraryW: " + std::to_string(GetLastError());
    }
#else
    handle_ = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle_) {
      const char* message = dlerror();
      error_ = message ? message : "dlopen failed";
    }
#endif
  }

  ~SharedLibrary() {
    if (handle_) {
#if defined(_WIN32)
      FreeLibrary(handle_);
#else
      dlclose(handle_);
#endif
    }
  }

  SharedLibrary(const SharedLibrary&) = delete;
  SharedLibrary& operator=(const SharedLibrary&) = delete;
  explicit operator bool() const { return handle_ != nullptr; }
  const std::string& error() const { return error_; }

  /** @return A function export, or nullptr when the library or symbol is unavailable. */
  template <typename Function>
  Function symbol(const char* name) const {
    if (!handle_) {
      return nullptr;
    }
#if defined(_WIN32)
    return reinterpret_cast<Function>(GetProcAddress(handle_, name));
#else
    return reinterpret_cast<Function>(dlsym(handle_, name));
#endif
  }

 private:
#if defined(_WIN32)
  HMODULE handle_ = nullptr;
#else
  void* handle_ = nullptr;
#endif
  std::string error_;
};

}  // namespace u1c::test
