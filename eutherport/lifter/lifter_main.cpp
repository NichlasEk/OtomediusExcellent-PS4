#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "codegen_context.h"
#include "codegen_writer.h"
#include "decoded_binary.h"
#include "manifest.h"
#include "pipeline.h"

namespace rex::codegen {

bool BuildBinaryViewFromXex(const std::vector<uint8_t>& xex_bytes,
                            BinaryView& view,
                            const std::filesystem::path& boot_out_dir);

CodegenContext CodegenContext::Create(BinaryView binary, RecompilerConfig config) {
  CodegenContext ctx;
  ctx.binary_ = std::move(binary);
  ctx.config_ = std::move(config);
  ctx.analysis_state_.format = "xex";
  ctx.analysis_state_.load_address = ctx.binary_.GetBaseAddress();
  ctx.analysis_state_.entry_point = ctx.binary_.GetEntryPoint();
  ctx.analysis_state_.image_size = ctx.binary_.GetImageSize();
  return ctx;
}

CodegenContext::~CodegenContext() = default;
CodegenContext::CodegenContext(CodegenContext&&) noexcept(false) = default;
CodegenContext& CodegenContext::operator=(CodegenContext&&) noexcept(false) = default;

DecodedBinary& CodegenContext::GetDecoded() {
  assert(decoded_ && "decoded_ is null until InitDecoded runs");
  return *decoded_;
}

const DecodedBinary& CodegenContext::GetDecoded() const {
  assert(decoded_ && "decoded_ is null until InitDecoded runs");
  return *decoded_;
}

void CodegenContext::InitDecoded() {
  decoded_ = std::make_unique<DecodedBinary>(binary_);
  decoded_->Decode();
}

}  // namespace rex::codegen

int main(int argc, char** argv) {
  if (argc < 3) {
    std::fprintf(stderr, "Usage: %s <manifest.toml> <default.xex> [boot_out_dir]\n", argv[0]);
    return 2;
  }
  const std::filesystem::path manifest_path = argv[1];
  const std::filesystem::path xex_path = argv[2];
  const std::filesystem::path boot_dir = argc >= 4 ? std::filesystem::path(argv[3]) : std::filesystem::path{};

  auto manifest = rex::codegen::ManifestConfig::Load(manifest_path);
  if (!manifest) {
    std::fprintf(stderr, "Failed to load manifest: %s\n", manifest_path.c_str());
    return 1;
  }

  std::ifstream in(xex_path, std::ios::binary | std::ios::ate);
  if (!in) {
    std::fprintf(stderr, "Failed to open XEX: %s\n", xex_path.c_str());
    return 1;
  }
  const auto sz = static_cast<size_t>(in.tellg());
  in.seekg(0, std::ios::beg);
  std::vector<uint8_t> xex_bytes(sz);
  if (!in.read(reinterpret_cast<char*>(xex_bytes.data()), static_cast<std::streamsize>(sz))) {
    std::fprintf(stderr, "Failed to read XEX\n");
    return 1;
  }

  rex::codegen::BinaryView binary;
  if (!rex::codegen::BuildBinaryViewFromXex(xex_bytes, binary, boot_dir)) {
    std::fprintf(stderr, "Failed to parse XEX\n");
    return 1;
  }

  rex::codegen::RecompilerConfig cfg = manifest->entrypoint.recompiler;
  if (cfg.project_name.empty()) {
    cfg.project_name = manifest->project_name;
  }

  auto ctx = rex::codegen::CodegenContext::Create(std::move(binary), std::move(cfg));
  ctx.SetConfigDir(manifest_path.parent_path());

  auto analyze_res = rex::codegen::Analyze(ctx);
  if (!analyze_res) {
    std::fprintf(stderr, "Analyze failed: %s\n", analyze_res.error().message.c_str());
    return 1;
  }

  rex::codegen::CodegenWriter writer(ctx);
  if (!writer.Write(true)) {
    std::fprintf(stderr, "CodegenWriter::Write failed\n");
    return 1;
  }

  std::printf("Lifted OK: %zu files written\n", writer.GetWrittenFiles().size());
  return 0;
}
