#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#define private public
#include "binary_view.h"
#undef private

#include <rex/kernel/export.h>

extern "C" {
#include <aes.h>
#include <mspack.h>
#include <lzx.h>
}
#include <TinySHA1.hpp>
#include <xex.h>

namespace {

static const uint8_t kXex2RetailKey[16] = {
    0x20, 0xB1, 0x85, 0xA5, 0x9D, 0x28, 0xFD, 0xC3,
    0x40, 0x58, 0x3F, 0xBB, 0x08, 0x96, 0xBF, 0x91,
};
static const uint8_t kAesBlankIv[16] = {0};

struct MspackMemFile {
  const uint8_t* src;
  size_t src_size;
  size_t src_pos;
  uint8_t* dst;
  size_t dst_size;
  size_t dst_pos;
  bool is_read;
};

static int mspack_read(struct mspack_file* file, void* buffer, int bytes) {
  auto* f = reinterpret_cast<MspackMemFile*>(file);
  size_t rem = f->src_size - f->src_pos;
  size_t n = std::min(static_cast<size_t>(bytes), rem);
  if (n) {
    std::memcpy(buffer, f->src + f->src_pos, n);
    f->src_pos += n;
  }
  return static_cast<int>(n);
}

static int mspack_write(struct mspack_file* file, void* buffer, int bytes) {
  auto* f = reinterpret_cast<MspackMemFile*>(file);
  size_t rem = f->dst_size - f->dst_pos;
  size_t n = std::min(static_cast<size_t>(bytes), rem);
  if (n) {
    std::memcpy(f->dst + f->dst_pos, buffer, n);
    f->dst_pos += n;
  }
  return static_cast<int>(n);
}

static void* mspack_alloc(struct mspack_system*, size_t bytes) {
  return std::calloc(1, bytes);
}
static void mspack_free(void* ptr) {
  std::free(ptr);
}
static void mspack_copy(void* src, void* dst, size_t bytes) {
  std::memcpy(dst, src, bytes);
}

static int lzx_decompress(const uint8_t* src, size_t src_size, uint8_t* dst,
                          size_t dst_size, uint32_t window_size) {
  struct mspack_system sys{};
  sys.read = mspack_read;
  sys.write = mspack_write;
  sys.alloc = mspack_alloc;
  sys.free = mspack_free;
  sys.copy = mspack_copy;

  MspackMemFile in_f{src, src_size, 0, nullptr, 0, 0, true};
  MspackMemFile out_f{nullptr, 0, 0, dst, dst_size, 0, false};

  int window_bits = 0;
  uint32_t w = window_size;
  while (w > 1) {
    w >>= 1;
    window_bits++;
  }
  if (window_bits < 15) window_bits = 15;
  if (window_bits > 21) window_bits = 21;

  auto* state = lzxd_init(&sys, reinterpret_cast<struct mspack_file*>(&in_f),
                          reinterpret_cast<struct mspack_file*>(&out_f),
                          window_bits, 0, 0x8000, static_cast<off_t>(dst_size), 0);
  if (!state) return -1;
  int rc = lzxd_decompress(state, static_cast<off_t>(dst_size));
  lzxd_free(state);
  return rc;
}

static const void* find_opt_header(const uint8_t* data, uint32_t key) {
  const auto* hdr = reinterpret_cast<const Xex2Header*>(data);
  const auto* opt = reinterpret_cast<const Xex2OptHeader*>(hdr + 1);
  for (uint32_t i = 0; i < hdr->headerCount; ++i) {
    if (opt[i].key == key) {
      if ((key & 0xFF) == 0x00) {
        return &opt[i].value;
      }
      if ((key & 0xFF) == 0x01) {
        return &opt[i].value;
      }
      return data + opt[i].offset;
    }
  }
  return nullptr;
}

static uint32_t read_be32(const uint8_t* p) {
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
         (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}
static void write_be32(uint8_t* p, uint32_t v) {
  p[0] = uint8_t(v >> 24);
  p[1] = uint8_t(v >> 16);
  p[2] = uint8_t(v >> 8);
  p[3] = uint8_t(v);
}

#pragma pack(push, 1)
struct PeDosHeader {
  uint16_t e_magic;
  uint8_t pad[58];
  uint32_t e_lfanew;
};
struct PeFileHeader {
  uint16_t Machine;
  uint16_t NumberOfSections;
  uint32_t TimeDateStamp;
  uint32_t PointerToSymbolTable;
  uint32_t NumberOfSymbols;
  uint16_t SizeOfOptionalHeader;
  uint16_t Characteristics;
};
struct PeDataDir {
  uint32_t VirtualAddress;
  uint32_t Size;
};
struct PeOptHeader32 {
  uint16_t Magic;
  uint8_t pad[94];
  PeDataDir DataDirectory[16];
};
struct PeNtHeaders32 {
  uint32_t Signature;
  PeFileHeader FileHeader;
  PeOptHeader32 OptionalHeader;
};
struct PeSectionHeader {
  char Name[8];
  uint32_t VirtualSize;
  uint32_t VirtualAddress;
  uint32_t SizeOfRawData;
  uint32_t PointerToRawData;
  uint32_t PointerToRelocations;
  uint32_t PointerToLinenumbers;
  uint16_t NumberOfRelocations;
  uint16_t NumberOfLinenumbers;
  uint32_t Characteristics;
};
#pragma pack(pop)

constexpr uint32_t kImageScnMemExecute = 0x20000000u;

static bool write_file(const std::filesystem::path& path, const void* data, size_t size) {
  std::ofstream out(path, std::ios::binary);
  if (!out) return false;
  out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
  return out.good();
}

}  // namespace

namespace rex::codegen {

const u8* BinaryView::Translate(u32 addr) const {
  for (const auto& section : sections_) {
    if (auto* ptr = section.Translate(addr)) {
      return ptr;
    }
  }
  return nullptr;
}

bool BinaryView::IsExecutable(u32 addr) const {
  if (auto* section = FindSection(addr)) {
    return section->executable;
  }
  return false;
}

const SectionView* BinaryView::FindSection(u32 addr) const {
  for (const auto& section : sections_) {
    if (section.Contains(addr)) {
      return &section;
    }
  }
  return nullptr;
}

const SectionView* BinaryView::FindSectionByName(std::string_view name) const {
  for (const auto& section : sections_) {
    if (section.name == name) {
      return &section;
    }
  }
  return nullptr;
}

bool BuildBinaryViewFromXex(const std::vector<uint8_t>& xex_bytes,
                            BinaryView& view,
                            const std::filesystem::path& boot_out_dir) {
  if (xex_bytes.size() < sizeof(Xex2Header)) return false;
  const uint8_t* data = xex_bytes.data();
  const auto* header = reinterpret_cast<const Xex2Header*>(data);
  if (header->magic != 0x58455832u) {  // 'XEX2'
    std::fprintf(stderr, "Invalid XEX2 magic: 0x%08x\n", static_cast<uint32_t>(header->magic));
    return false;
  }
  const auto* security = reinterpret_cast<const Xex2SecurityInfo*>(data + header->securityOffset);
  const auto* file_format = reinterpret_cast<const Xex2OptFileFormatInfo*>(
      find_opt_header(data, XEX_HEADER_FILE_FORMAT_INFO));
  if (!file_format) {
    std::fprintf(stderr, "Missing XEX_HEADER_FILE_FORMAT_INFO\n");
    return false;
  }

  uint32_t image_size = security->imageSize;
  const uint32_t header_size = header->headerSize;
  std::vector<uint8_t> decrypted;
  const uint8_t* src_data = data + header_size;
  if (file_format->encryptionType == XEX_ENCRYPTION_NORMAL) {
    uint8_t key[16];
    std::memcpy(key, security->aesKey, 16);
    AES_ctx aes;
    AES_init_ctx_iv(&aes, kXex2RetailKey, kAesBlankIv);
    AES_CBC_decrypt_buffer(&aes, key, 16);

    decrypted.assign(data + header_size, data + xex_bytes.size());
    AES_init_ctx_iv(&aes, key, kAesBlankIv);
    AES_CBC_decrypt_buffer(&aes, decrypted.data(), decrypted.size());
    src_data = decrypted.data();
  }

  std::vector<uint8_t> image(image_size, 0);
  if (file_format->compressionType == XEX_COMPRESSION_NONE) {
    std::memcpy(image.data(), src_data, std::min<size_t>(image_size, xex_bytes.size() - header_size));
  } else if (file_format->compressionType == XEX_COMPRESSION_BASIC) {
    const auto* blocks = reinterpret_cast<const Xex2FileBasicCompressionBlock*>(file_format + 1);
    const size_t num_blocks = (file_format->infoSize / sizeof(Xex2FileBasicCompressionInfo)) - 1;
    size_t total = 0;
    for (size_t i = 0; i < num_blocks; ++i) total += blocks[i].dataSize + blocks[i].zeroSize;
    image.assign(total, 0);
    uint8_t* dst = image.data();
    const uint8_t* src = src_data;
    for (size_t i = 0; i < num_blocks; ++i) {
      std::memcpy(dst, src, blocks[i].dataSize);
      src += blocks[i].dataSize;
      dst += blocks[i].dataSize + blocks[i].zeroSize;
    }
    image_size = static_cast<uint32_t>(total);
  } else if (file_format->compressionType == XEX_COMPRESSION_NORMAL) {
    const auto* norm = reinterpret_cast<const Xex2FileNormalCompressionInfo*>(file_format + 1);
    const Xex2CompressedBlockInfo* block = &norm->firstBlock;
    const size_t exe_len = xex_bytes.size() - header_size;
    std::vector<uint8_t> comp(exe_len);
    const uint8_t* p = src_data;
    uint8_t* d = comp.data();
    sha1::SHA1 sha;
    uint8_t digest[20];
    while (block->blockSize) {
      const uint8_t* p_next = p + block->blockSize;
      const auto* next_block = reinterpret_cast<const Xex2CompressedBlockInfo*>(p);
      sha.reset();
      sha.processBytes(p, block->blockSize);
      sha.finalize(digest);
      if (std::memcmp(digest, block->blockHash, 20) != 0) {
        std::fprintf(stderr, "XEX compressed block SHA1 mismatch\n");
        return false;
      }
      p += 24;
      while (true) {
        const size_t chunk = (size_t(p[0]) << 8) | size_t(p[1]);
        p += 2;
        if (!chunk) break;
        std::memcpy(d, p, chunk);
        p += chunk;
        d += chunk;
      }
      p = p_next;
      block = next_block;
    }
    int rc = lzx_decompress(comp.data(), static_cast<size_t>(d - comp.data()),
                            image.data(), image_size, norm->windowSize);
    if (rc != 0) {
      std::fprintf(stderr, "LZX decompression failed (%d)\n", rc);
      return false;
    }
  } else {
    std::fprintf(stderr, "Unsupported XEX compression type %u\n",
                 static_cast<uint32_t>(file_format->compressionType));
    return false;
  }

  uint32_t base_addr = security->loadAddress;
  if (const auto* p = find_opt_header(data, XEX_HEADER_IMAGE_BASE_ADDRESS)) {
    base_addr = read_be32(reinterpret_cast<const uint8_t*>(p));
  }
  uint32_t entry_point = 0;
  if (const auto* p = find_opt_header(data, XEX_HEADER_ENTRY_POINT)) {
    entry_point = read_be32(reinterpret_cast<const uint8_t*>(p));
  }

  const auto* dos = reinterpret_cast<const PeDosHeader*>(image.data());
  const auto* nt = reinterpret_cast<const PeNtHeaders32*>(image.data() + dos->e_lfanew);

  // Align image_size to 64 KiB page boundary (matches rex::kernel::XEXModule)
  const uint32_t aligned_image_size = (image_size + 0xFFFFu) & ~0xFFFFu;
  if (aligned_image_size > image.size()) {
    image.resize(aligned_image_size, 0);
  }
  image_size = aligned_image_size;

  view = BinaryView{};
  view.base_address_ = base_addr;
  view.image_size_ = image_size;
  view.entry_point_ = entry_point;
  if (nt->OptionalHeader.DataDirectory[3].VirtualAddress) {
    view.exception_directory_addr_ = base_addr + nt->OptionalHeader.DataDirectory[3].VirtualAddress;
    view.exception_directory_size_ = nt->OptionalHeader.DataDirectory[3].Size;
  }
  if (nt->OptionalHeader.DataDirectory[0].VirtualAddress) {
    view.export_table_addr_ = base_addr + nt->OptionalHeader.DataDirectory[0].VirtualAddress;
  }

  // Parse XEX import libraries in the exact way rex::kernel::XEXModule does.
  std::vector<uint8_t> patched_image = image;
  uint32_t min_import_addr = std::numeric_limits<uint32_t>::max();
  if (const auto* imp_hdr = reinterpret_cast<const Xex2ImportHeader*>(
          find_opt_header(data, XEX_HEADER_IMPORT_LIBRARIES))) {
    std::vector<std::string> libs;
    const char* str_tab = reinterpret_cast<const char*>(imp_hdr + 1);
    size_t str_off = 0;
    for (uint32_t i = 0; i < imp_hdr->numImports; ++i) {
      libs.emplace_back(str_tab + str_off);
      str_off += ((libs.back().size() + 1) + 3) & ~size_t(3);
    }
    const auto* lib = reinterpret_cast<const Xex2ImportLibrary*>(
        reinterpret_cast<const uint8_t*>(imp_hdr) + sizeof(Xex2ImportHeader) +
        imp_hdr->sizeOfStringTable);
    for (size_t li = 0; li < libs.size(); ++li) {
      const auto* descs = reinterpret_cast<const Xex2ImportDescriptor*>(lib + 1);
      struct ImpInfo {
        uint32_t value_addr = 0;
        uint32_t thunk_addr = 0;
      };
      std::unordered_map<uint16_t, ImpInfo> imp_map;
      const auto exp_mod = rex::kernel::ModuleFromName(libs[li]);
      for (uint32_t k = 0; k < lib->numberOfImports; ++k) {
        uint32_t record_addr = descs[k].firstThunk;
        if (record_addr < base_addr || record_addr - base_addr + 4 > image_size) continue;
        uint32_t record_val = read_be32(image.data() + (record_addr - base_addr));
        uint32_t record_type = (record_val >> 24) & 0xFF;
        uint16_t ordinal = static_cast<uint16_t>(record_val & 0xFFFF);
        auto& info = imp_map[ordinal];
        if (record_type == 0) {
          info.value_addr = record_addr;
        } else if (record_type == 1) {
          info.thunk_addr = record_addr;
        }
      }
      std::vector<uint16_t> ordinals;
      ordinals.reserve(imp_map.size());
      for (const auto& [ord, info] : imp_map) {
        ordinals.push_back(ord);
        if (exp_mod && info.value_addr) {
          const auto* exp = rex::kernel::FindByOrdinal(*exp_mod, ord);
          if (exp && exp->type == rex::kernel::ExportType::kFunction && info.thunk_addr) {
            write_be32(patched_image.data() + (info.value_addr - base_addr), info.thunk_addr);
          } else if (exp && exp->type == rex::kernel::ExportType::kVariable &&
                     *exp_mod == rex::kernel::ExportModule::kXboxkrnl) {
            // Synthetic Xbox 360 kernel variable addresses matching rex::kernel::TitleRuntime
            uint32_t var_addr = 0;
            switch (ord) {
              case 0x0012: var_addr = 0x30002038u; break;
              case 0x001b: var_addr = 0x30002000u; break;
              case 0x0059: var_addr = 0x30004000u; break;
              case 0x00ad: var_addr = 0x3000c000u; break;
              case 0x0156: var_addr = 0x30006000u; break;
              case 0x0158: var_addr = 0x3000b000u; break;
              case 0x0193: var_addr = 0x30008000u; break;
              case 0x01ae: var_addr = 0x3000a000u; break;
              case 0x01be: var_addr = 0xffcae000u; break;
              case 0x01bf: var_addr = 0xffcad000u; break;
              case 0x01c0: var_addr = 0xffcac000u; break;
              case 0x01c1: var_addr = 0xffcab000u; break;
              case 0x0266: var_addr = 0x30005000u; break;
              default: break;
            }
            if (var_addr) {
              write_be32(patched_image.data() + (info.value_addr - base_addr), var_addr);
            }
          }
        }
      }
      std::sort(ordinals.begin(), ordinals.end());
      for (uint16_t ord : ordinals) {
        const auto& info = imp_map[ord];
        view.import_symbols_.push_back(
            ImportSymbol{.address = info.thunk_addr,
                         .name = libs[li] + "@" + std::to_string(ord)});
        if (info.thunk_addr != 0 && info.thunk_addr < min_import_addr) {
          min_import_addr = info.thunk_addr;
        }
      }
      lib = reinterpret_cast<const Xex2ImportLibrary*>(
          reinterpret_cast<const uint8_t*>(lib + 1) +
          lib->numberOfImports * sizeof(Xex2ImportDescriptor));
    }
  }

  // Sections from PE header
  const uint16_t num_sections = nt->FileHeader.NumberOfSections;
  const auto* pe_secs = reinterpret_cast<const PeSectionHeader*>(
      reinterpret_cast<const uint8_t*>(&nt->OptionalHeader) +
      nt->FileHeader.SizeOfOptionalHeader);

  view.section_names_.reserve(num_sections);
  view.section_data_.reserve(num_sections);
  view.sections_.reserve(num_sections);

  for (uint16_t i = 0; i < num_sections; ++i) {
    const auto& s = pe_secs[i];
    if (s.VirtualSize == 0) continue;
    uint32_t va = base_addr + s.VirtualAddress;
    if (s.VirtualAddress + s.VirtualSize > image_size) continue;
    char name_buf[9]{};
    std::memcpy(name_buf, s.Name, 8);
    view.section_names_.emplace_back(name_buf);
    view.section_data_.emplace_back(
        patched_image.begin() + s.VirtualAddress,
        patched_image.begin() + s.VirtualAddress + s.VirtualSize);
    view.sections_.push_back(SectionView{
        .name = view.section_names_.back(),
        .base_address = va,
        .size = s.VirtualSize,
        .data = view.section_data_.back().data(),
        .executable = (s.Characteristics & kImageScnMemExecute) != 0,
    });
  }

  if (min_import_addr != std::numeric_limits<uint32_t>::max()) {
    view.import_thunk_table_start_ = min_import_addr;
    for (const auto& s : view.sections_) {
      if (min_import_addr >= s.base_address && min_import_addr < s.GetEnd()) {
        view.import_export_range_end_ = s.GetEnd();
        break;
      }
    }
  }

  if (!boot_out_dir.empty()) {
    std::filesystem::create_directories(boot_out_dir);
    // Zero PE header before first mapped section (matches rex::kernel::XEXModule)
    uint32_t first_sec_rva = image_size;
    for (uint16_t i = 0; i < num_sections; ++i) {
      if (pe_secs[i].VirtualSize > 0 && pe_secs[i].VirtualAddress < first_sec_rva) {
        first_sec_rva = pe_secs[i].VirtualAddress;
      }
    }
    if (first_sec_rva < patched_image.size()) {
      std::memset(patched_image.data(), 0, first_sec_rva);
    }
    // Patch XexExecutableModuleHandle (0x82000628) -> 0x30008000 for orbis-boot.cpp
    if (0x628 + 4 <= patched_image.size()) {
      write_be32(patched_image.data() + 0x628, 0x30008000u);
    }
    if (!write_file(boot_out_dir / "image.bin", patched_image.data(), patched_image.size())) {
      return false;
    }
    if (!write_file(boot_out_dir / "header.bin", data, header_size)) {
      return false;
    }
    // Synthetic LDR_DATA_TABLE_ENTRY (96 bytes: 4-byte guest addr + 92-byte entry)
    uint8_t loader[96]{};
    write_be32(loader + 0, 0x3000f000u);
    write_be32(loader + 32, base_addr);
    write_be32(loader + 60, image_size);
    write_be32(loader + 64, entry_point);
    write_be32(loader + 68, 0x00010000u);
    write_be32(loader + 76, 0xf800001cu);
    write_be32(loader + 92, 0x30010000u);
    if (!write_file(boot_out_dir / "loader.bin", loader, sizeof(loader))) {
      return false;
    }
    // Synthetic KPCR (0x2d8 bytes)
    uint8_t pcr[0x2d8]{};
    write_be32(pcr + 0x000, 0x7017ff00u);
    write_be32(pcr + 0x034, 0x30022000u);
    write_be32(pcr + 0x070, 0x7017ff00u);
    write_be32(pcr + 0x074, 0x7013ff00u);
    write_be32(pcr + 0x100, 0x30020010u);
    write_be32(pcr + 0x2a8, 0x30022100u);
    if (!write_file(boot_out_dir / "pcr.bin", pcr, sizeof(pcr))) {
      return false;
    }
  }

  return true;
}

}  // namespace rex::codegen
