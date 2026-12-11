#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <xxhash.h>

#include <rex/hash.h>
#include <rex/kernel/export.h>
#include <rex/logging/log_category.h>
#include <rex/platform/file.h>
#include <rex/string/text.h>

// ---- Export tables (metadata only, no __imp__ function pointer refs) ----
#define REX_EXPORT_ROW_kFunction(ordinal, text, symbol) \
  ExportEntry { (ordinal), ExportType::kFunction, (text), nullptr }
#define REX_EXPORT_ROW_kVariable(ordinal, text, symbol) \
  ExportEntry { (ordinal), ExportType::kVariable, (text), nullptr }

namespace rex::kernel {
namespace {
constexpr ExportEntry kXboxkrnlExports[] = {
#include "kernel/export_table_pre.inc"
#include "kernel/xboxkrnl/export_table.inc"
#include "kernel/export_table_post.inc"
};
constexpr ExportEntry kXBDMExports[] = {
#include "kernel/export_table_pre.inc"
#include "kernel/xbdm/export_table.inc"
#include "kernel/export_table_post.inc"
};
constexpr ExportEntry kXAMExports[] = {
#include "kernel/export_table_pre.inc"
#include "kernel/xam/export_table.inc"
#include "kernel/export_table_post.inc"
};
struct ModuleName {
  ExportModule module;
  std::string_view short_name;
  std::string_view long_name;
};
constexpr ModuleName kModuleNames[] = {
    {ExportModule::kXboxkrnl, "xboxkrnl", "xboxkrnl.exe"},
    {ExportModule::kXAM, "xam", "xam.xex"},
    {ExportModule::kXBDM, "xbdm", "xbdm.xex"},
};
constexpr u16 kNoReturnXboxkrnl[] = {0x0019, 0x0028, 0x0052, 0x0053};
constexpr u16 kNoReturnXAM[] = {0x01A4, 0x01A5, 0x01A9};
}  // namespace

std::span<const ExportEntry> GetExports(ExportModule module) {
  switch (module) {
    case ExportModule::kXboxkrnl: return kXboxkrnlExports;
    case ExportModule::kXAM: return kXAMExports;
    case ExportModule::kXBDM: return kXBDMExports;
  }
  return {};
}

const ExportEntry* FindByOrdinal(ExportModule module, u16 ordinal) {
  const auto table = GetExports(module);
  const auto it = std::ranges::lower_bound(table, ordinal, {}, &ExportEntry::ordinal);
  return it != table.end() && it->ordinal == ordinal ? &*it : nullptr;
}

bool IsNoReturnExport(ExportModule module, u16 ordinal) {
  if (module == ExportModule::kXAM) {
    return std::ranges::find(kNoReturnXAM, ordinal) != std::end(kNoReturnXAM);
  }
  if (module == ExportModule::kXboxkrnl) {
    return std::ranges::find(kNoReturnXboxkrnl, ordinal) != std::end(kNoReturnXboxkrnl);
  }
  return false;
}

std::optional<ExportModule> ModuleFromName(std::string_view name) {
  for (const auto& entry : kModuleNames) {
    const bool is_short = name.size() == entry.short_name.size() &&
                          rex::string::utf8_starts_with_case(name, entry.short_name);
    if (is_short || rex::string::utf8_starts_with_case(name, entry.long_name)) {
      return entry.module;
    }
  }
  return std::nullopt;
}
}  // namespace rex::kernel

// ---- String / Hash / Log / Platform file stubs ----
namespace rex {
std::string HashBytes(std::string_view data) {
  const XXH64_hash_t h = XXH3_64bits(data.data(), data.size());
  return std::format("{:016x}", h);
}
}  // namespace rex

namespace rex::string {
bool utf8_starts_with_case(std::string_view haystack, std::string_view needle) {
  if (needle.size() > haystack.size()) return false;
  for (size_t i = 0; i < needle.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(haystack[i])) !=
        std::tolower(static_cast<unsigned char>(needle[i]))) {
      return false;
    }
  }
  return true;
}

std::string NormalizeGuestPath(std::string_view path) {
  std::string out(path);
  std::replace(out.begin(), out.end(), '\\', '/');
  return out;
}
}  // namespace rex::string

namespace rex::log {
bool LogCategory::IsEnabled(Level level) const {
  return level >= Level::kError;
}
namespace detail {
void WriteArgs(const LogCategory& /*cat*/, Level level, std::string_view fmt,
               std::format_args args) noexcept {
  if (level >= Level::kError) {
    auto s = std::vformat(fmt, args);
    std::fprintf(stderr, "[rex-lifter] %s\n", s.c_str());
  }
}
}  // namespace detail
}  // namespace rex::log

namespace rex::platform {
Result<std::vector<u8>> ReadHostFile(const std::filesystem::path& path, u64 offset,
                                     u64 max_bytes) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in) return Err<std::vector<u8>>(ErrorCategory::kIO, "Failed to open file");
  const u64 total = static_cast<u64>(in.tellg());
  if (offset > total) return Ok(std::vector<u8>{});
  const u64 avail = total - offset;
  const u64 n = max_bytes ? std::min(avail, max_bytes) : avail;
  in.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
  std::vector<u8> buf(static_cast<size_t>(n));
  if (n && !in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(n))) {
    return Err<std::vector<u8>>(ErrorCategory::kIO, "Failed to read file");
  }
  return Ok(std::move(buf));
}

Result<void> WriteHostFile(const std::filesystem::path& path, std::span<const u8> data) {
  if (path.has_parent_path()) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
  }
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) return Err(ErrorCategory::kIO, "Failed to create file");
  if (!data.empty()) {
    out.write(reinterpret_cast<const char*>(data.data()),
              static_cast<std::streamsize>(data.size()));
  }
  if (!out.good()) return Err(ErrorCategory::kIO, "Failed to write file");
  return Ok();
}

Result<void> WriteHostFile(const std::filesystem::path& path, std::string_view data) {
  return WriteHostFile(
      path, std::span<const u8>(reinterpret_cast<const u8*>(data.data()), data.size()));
}
}  // namespace rex::platform
