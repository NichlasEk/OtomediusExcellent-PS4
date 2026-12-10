// Return normalized channels in the order requested by a Xenos texture fetch.
using Sample4 = float __attribute__((ext_vector_type(4)));
struct TextureSampler {
    rex::xenos::TextureFetch fetch{};
    const u8 *bytes = nullptr;
    const Sample4 *decoded = nullptr;
    u32 storage_bytes = 0;
    unsigned width = 0, height = 0, pitch = 0, log_bytes = 2, block_size = 1, origin_x = 0, origin_y = 0;

    bool bind(unsigned slot, bool allow_invalid = false) {
        using namespace rex::xenos;
        std::memcpy(&fetch,
                    xenos_registers + static_cast<unsigned>(Register::SHADER_CONSTANT_FETCH_00_0) + slot * 6,
                    sizeof(fetch));
        const bool mapped_invalid = allow_invalid && fetch.type == FetchConstantType::kInvalidTexture &&
                                    fetch.base_address && fetch.pitch && gpu_memory(fetch.base_address << 12, 1);
        if (fetch.type == FetchConstantType::kInvalidTexture && !mapped_invalid)
            return true;
        if ((!mapped_invalid && fetch.type != FetchConstantType::kTexture) ||
            (fetch.format != TextureFormat::k_8 && fetch.format != TextureFormat::k_8_8_8_8 && fetch.format != TextureFormat::k_DXT1 &&
             fetch.format != TextureFormat::k_DXT2_3 && fetch.format != TextureFormat::k_DXT4_5 &&
             fetch.format != TextureFormat::k_CTX1) ||
            fetch.stacked || fetch.num_format || fetch.sign_x != TextureSign::kUnsigned ||
            fetch.sign_y != TextureSign::kUnsigned || fetch.sign_z != TextureSign::kUnsigned ||
            fetch.sign_w != TextureSign::kUnsigned ||
#ifndef OTOMEDIUS_GNM
            fetch.exp_adjust || fetch.mag_filter != fetch.min_filter ||
            unsigned(fetch.mag_filter) > 1 ||
            (fetch.clamp_x != ClampMode::kClampToEdge && fetch.clamp_x != ClampMode::kRepeat) ||
            (fetch.clamp_y != ClampMode::kClampToEdge && fetch.clamp_y != ClampMode::kRepeat))
#else
            unsigned(fetch.mag_filter) > 2 || unsigned(fetch.min_filter) > 2)
#endif
            return false;
        width = fetch.size_2d.width + 1;
        height = fetch.size_2d.height + 1;
        pitch = fetch.pitch << 5;
        if (pitch < width)
            return false;
        if (fetch.format == TextureFormat::k_8)
            log_bytes = 0;
        else if (fetch.format != TextureFormat::k_8_8_8_8) {
            block_size = 4;
            log_bytes = (fetch.format == TextureFormat::k_DXT1 || fetch.format == TextureFormat::k_CTX1) ? 3 : 4;
        }
        if (fetch.packed_mips && std::min(width, height) <= 16) {
            if (std::bit_width(width - 1) > std::bit_width(height - 1))
                origin_y = 16 / block_size;
            else
                origin_x = 16 / block_size;
        }
        pitch /= block_size;
        if (fetch.tiled)
            pitch = (pitch + 31) & ~31u;
        unsigned rows = origin_y + (height + block_size - 1) / block_size;
        if (fetch.tiled)
            rows = (rows + 31) & ~31u;
        storage_bytes = (pitch * rows) << log_bytes;
        if (!log_bytes && fetch.tiled)
            storage_bytes = scanout_tile_offset((origin_x + width - 1) & ~31u,
                                                (origin_y + height - 1) & ~31u, pitch, 0) + 0xa00;
        bytes = gpu_memory(fetch.base_address << 12, storage_bytes);
        return bytes != nullptr;
    }

    void prepare() {
        decoded = nullptr;
        // Recheck the source bytes on every draw: Xbox games may recycle an address
        // or repopulate an existing texture without changing the fetch descriptor.
        constexpr unsigned small = 512*512, medium = 1024*1024, large = 2048*1024;
        const unsigned texels = width*height;
        if (!bytes || texels > large || storage_bytes > large*4) return;
        struct Cache {
            rex::xenos::TextureFetch descriptor{};
            u8* original;
            Sample4* pixels;
            bool valid{};
        };
#ifdef OTOMEDIUS_GNM
        constexpr unsigned kMediumSlots = 1;
#else
        constexpr unsigned kMediumSlots = 6;
#endif
        static u8 small_original[4][small*4], medium_original[kMediumSlots][medium*4], large_original[large*4];
        static Sample4 small_pixels[4][small], medium_pixels[kMediumSlots][medium], large_pixels[large];
        static Cache entries[]{
            {{},small_original[0],small_pixels[0]}, {{},small_original[1],small_pixels[1]},
            {{},small_original[2],small_pixels[2]}, {{},small_original[3],small_pixels[3]},
            {{},medium_original[0],medium_pixels[0]},
#ifndef OTOMEDIUS_GNM
            {{},medium_original[1],medium_pixels[1]},
            {{},medium_original[2],medium_pixels[2]}, {{},medium_original[3],medium_pixels[3]},
            {{},medium_original[4],medium_pixels[4]}, {{},medium_original[5],medium_pixels[5]},
#endif
            {{},large_original,large_pixels}
        };
        static unsigned next_small, next_medium;
        const bool is_large = texels > medium || storage_bytes > medium*4;
        const bool is_medium = !is_large && (texels > small || storage_bytes > small*4);
        const unsigned begin = is_large ? 4u + kMediumSlots : is_medium ? 4u : 0u;
        const unsigned end = is_large ? 5u + kMediumSlots : is_medium ? 4u + kMediumSlots : 4u;
        for (unsigned i = begin; i < end; ++i) {
            auto& entry = entries[i];
            if (entry.valid && !std::memcmp(&entry.descriptor,&fetch,sizeof(fetch)) &&
                !std::memcmp(entry.original,bytes,storage_bytes)) {
                decoded = entry.pixels;
                return;
            }
        }
        const unsigned slot = is_large ? 4u + kMediumSlots : is_medium ? 4u + (next_medium++ % kMediumSlots) : (next_small++ % 4u);
        auto& entry = entries[slot];
        entry.descriptor = fetch;
        std::memcpy(entry.original,bytes,storage_bytes);
        for (unsigned row=0;row<height;++row)
            for (unsigned col=0;col<width;++col)
                entry.pixels[row*width+col] = texel(col,row);
        entry.valid = true;
        decoded = entry.pixels;
    }

    static unsigned address_texel(int index, unsigned size, rex::xenos::ClampMode mode) {
        if (mode == rex::xenos::ClampMode::kRepeat) {
            const int wrapped = index % int(size);
            return wrapped < 0 ? wrapped + int(size) : wrapped;
        }
        return std::clamp(index, 0, int(size)-1);
    }

    Sample4 texel(int x, int y) const {
        unsigned col = address_texel(x,width,fetch.clamp_x);
        unsigned row = address_texel(y,height,fetch.clamp_y);
        if (decoded) return decoded[row*width+col];
        const unsigned bx = origin_x + col / block_size, by = origin_y + row / block_size;
        const unsigned offset =
            fetch.tiled ? scanout_tile_offset(bx, by, pitch, log_bytes) : ((by * pitch + bx) << log_bytes);
        auto load = [&](unsigned n) {
            u32 raw;
            std::memcpy(&raw, bytes + offset + n * 4, 4);
            return rex::xenos::GPUSwap(raw, fetch.endianness);
        };
        u32 word;
        if (!log_bytes) {
            const u32 lane = offset & 3u;
            u32 raw;
            std::memcpy(&raw, bytes + (offset & ~3u), sizeof(raw));
            word = (rex::xenos::GPUSwap(raw, fetch.endianness) >> (8*lane)) & 255;
        } else {
            word = load(0);
        }
        if (block_size == 4) {
            using namespace rex::xenos;
            const unsigned index = 4 * (row & 3) + (col & 3);
            if (fetch.format == TextureFormat::k_CTX1) {
                const unsigned select = (load(1) >> (2 * index)) & 3;
                auto interp = [&](unsigned a, unsigned b) {
                    return select == 0 ? a : select == 1 ? b : select == 2 ? (2 * a + b) / 3 : (a + 2 * b) / 3;
                };
                const unsigned r = interp((word >> 8) & 255, (word >> 24) & 255);
                const unsigned g = interp(word & 255, (word >> 16) & 255);
                word = r | (g << 8) | (255u << 24);
            } else {
            const bool dxt1 = fetch.format == TextureFormat::k_DXT1;
            const u32 endpoints = dxt1 ? word : load(2);
            const unsigned a = endpoints & 65535, b = endpoints >> 16;
            unsigned select = (load(dxt1 ? 1 : 3) >> (2 * index)) & 3;
            unsigned alpha = 255;
            if (dxt1 && a <= b && select == 3)
                alpha = 0;
            if (fetch.format == TextureFormat::k_DXT2_3)
                alpha = ((load(index / 8) >> (4 * (index % 8))) & 15) * 17;
            if (fetch.format == TextureFormat::k_DXT4_5) {
                const unsigned a0 = word & 255, a1 = (word >> 8) & 255;
                const u64 selectors = (u64(load(1)) << 16) | (word >> 16);
                const unsigned s = (selectors >> (index * 3)) & 7;
                if (s < 2)
                    alpha = s ? a1 : a0;
                else if (a0 > a1)
                    alpha = ((8 - s) * a0 + (s - 1) * a1) / 7;
                else if (s < 6)
                    alpha = ((6 - s) * a0 + (s - 1) * a1) / 5;
                else
                    alpha = s == 7 ? 255 : 0;
            }
            word = alpha << 24;
            for (unsigned c = 0; c < 3; ++c) {
                const unsigned shift = c == 0 ? 11 : c == 1 ? 5 : 0;
                const unsigned bits = c == 1 ? 6 : 5;
                auto expand = [&](unsigned v) {
                    v = (v >> shift) & ((1u << bits) - 1);
                    return (v << (8 - bits)) | (v >> (2 * bits - 8));
                };
                const unsigned v0 = expand(a), v1 = expand(b);
                unsigned v = select == 0 ? v0 : v1;
                if (select >= 2) {
                    if (dxt1 && a <= b)
                        v = select == 2 ? (v0 + v1) / 2 : 0;
                    else
                        v = select == 2 ? (2 * v0 + v1) / 3 : (v0 + 2 * v1) / 3;
                }
                word |= v << (8 * c);
            }
            }
        }
        Sample4 output{};
        for (unsigned c = 0; c < 4; ++c) {
            const unsigned swizzle = (fetch.swizzle >> (3 * c)) & 7;
            output[c] =
                swizzle < 4 ? float((word >> (swizzle * 8)) & 255) * (1.f / 255.f) : float(swizzle == 5);
        }
        return output;
    }

#if defined(__SSSE3__)
    static void store_bc1_rows(u32* dst, unsigned stride, unsigned rows, const u32 (&palette)[4], u32 selectors) {
        // Each byte selects the four colors of one BC1 row. Shuffle all RGBA channels together.
        alignas(16) static constexpr auto masks = [] {
            std::array<std::array<u8, 16>, 256> table{};
            for (unsigned bits = 0; bits < 256; ++bits) {
                for (unsigned pixel = 0; pixel < 4; ++pixel) {
                    const unsigned color = (bits >> (2 * pixel)) & 3;
                    for (unsigned c = 0; c < 4; ++c) table[bits][4 * pixel + c] = 4 * color + c;
                }
            }
            return table;
        }();
        const auto colors = _mm_loadu_si128(reinterpret_cast<const __m128i_u*>(palette));
        for (unsigned y = 0; y < rows; ++y) {
            const auto& mask = masks[(selectors >> (8 * y)) & 255];
            const auto indices = _mm_load_si128(reinterpret_cast<const __m128i*>(mask.data()));
            _mm_storeu_si128(reinterpret_cast<__m128i_u*>(dst + y * stride), _mm_shuffle_epi8(colors, indices));
        }
    }
#endif

    // Fast block-level integer decoder directly to GL_RGBA (u32 LE: R|G<<8|B<<16|A<<24).
    // 20-30x faster than per-pixel texel() for BC1/BC2/BC3/CTX1/8888 texture uploads.
    template<bool HalfWidth = false>
    void decode_rgba8_rows(u32* dst, unsigned first_row, unsigned end_row) const {
        using namespace rex::xenos;
        const unsigned sw[4]{
            (fetch.swizzle >> 0) & 7u,
            (fetch.swizzle >> 3) & 7u,
            (fetch.swizzle >> 6) & 7u,
            (fetch.swizzle >> 9) & 7u,
        };
        const bool identity_rgba = (sw[0] == 0 && sw[1] == 1 && sw[2] == 2 && sw[3] == 3);
        const bool bgra_swizzle = (sw[0] == 2 && sw[1] == 1 && sw[2] == 0 && sw[3] == 3);
        auto swizzle_word = [&](u32 w) -> u32 {
            if (identity_rgba) return w;
            if (bgra_swizzle) return (w & 0xff00ff00u) | ((w & 0xffu) << 16) | ((w >> 16) & 0xffu);
            u32 out = 0;
            for (unsigned c = 0; c < 4; ++c) {
                const unsigned s = sw[c];
                const u32 v = s < 4 ? ((w >> (s * 8)) & 255u) : (s == 5 ? 255u : 0u);
                out |= v << (c * 8);
            }
            return out;
        };
        const bool tiled = fetch.tiled;
        const Endian end = fetch.endianness;

        if (block_size == 4) {
            const unsigned bw = (width + 3u) >> 2;
            const TextureFormat fmt = fetch.format;
            for (unsigned by = first_row; by < end_row; ++by) {
                const unsigned py0 = by << 2;
                const unsigned max_dy = std::min(4u, height - py0);
                for (unsigned bx = 0; bx < bw; ++bx) {
                    const unsigned px0 = bx << 2;
                    const unsigned max_dx = std::min(4u, width - px0);
                    const unsigned obx = origin_x + bx, oby = origin_y + by;
                    const unsigned off = tiled ? scanout_tile_offset(obx, oby, pitch, log_bytes)
                                               : ((oby * pitch + obx) << log_bytes);
                    const u8* blk = bytes + off;
                    auto load = [&](unsigned n) -> u32 {
                        u32 raw;
                        std::memcpy(&raw, blk + n * 4, 4);
                        return GPUSwap(raw, end);
                    };
                    u32 px_rgba[16];
                    if (fmt == TextureFormat::k_CTX1) {
                        const u32 w0 = load(0), w1 = load(1);
                        const unsigned r0 = (w0 >> 8) & 255u, r1 = (w0 >> 24) & 255u;
                        const unsigned g0 = w0 & 255u, g1 = (w0 >> 16) & 255u;
                        const u32 pal[4]{
                            swizzle_word(r0 | (g0 << 8) | 0xff000000u),
                            swizzle_word(r1 | (g1 << 8) | 0xff000000u),
                            swizzle_word(((2 * r0 + r1) / 3) | (((2 * g0 + g1) / 3) << 8) | 0xff000000u),
                            swizzle_word(((r0 + 2 * r1) / 3) | (((g0 + 2 * g1) / 3) << 8) | 0xff000000u),
                        };
                        for (unsigned i = 0; i < 16; ++i)
                            px_rgba[i] = pal[(w1 >> (2 * i)) & 3u];
                    } else {
                        const bool dxt1 = (fmt == TextureFormat::k_DXT1);
                        const u32 ep = dxt1 ? load(0) : load(2);
                        const u32 sels = dxt1 ? load(1) : load(3);
                        const unsigned a = ep & 65535u, b = ep >> 16;
                        // The two-texel filter originally uses texel()'s replicated 565 bits.
                        auto expand5 = [](unsigned v) {
                            return HalfWidth ? ((v << 3) | (v >> 2)) : v * 255u / 31u;
                        };
                        auto expand6 = [](unsigned v) {
                            return HalfWidth ? ((v << 2) | (v >> 4)) : v * 255u / 63u;
                        };
                        const unsigned r0 = expand5((a >> 11) & 31u), r1 = expand5((b >> 11) & 31u);
                        const unsigned g0 = expand6((a >> 5) & 63u), g1 = expand6((b >> 5) & 63u);
                        const unsigned b0 = expand5(a & 31u), b1 = expand5(b & 31u);
                        u32 cpal[4];
                        cpal[0] = r0 | (g0 << 8) | (b0 << 16);
                        cpal[1] = r1 | (g1 << 8) | (b1 << 16);
                        if (dxt1 && a <= b) {
                            cpal[2] = ((r0 + r1) >> 1) | (((g0 + g1) >> 1) << 8) | (((b0 + b1) >> 1) << 16);
                            cpal[3] = 0u;
                        } else {
                            cpal[2] = ((2 * r0 + r1) / 3) | (((2 * g0 + g1) / 3) << 8) | (((2 * b0 + b1) / 3) << 16);
                            cpal[3] = ((r0 + 2 * r1) / 3) | (((g0 + 2 * g1) / 3) << 8) | (((b0 + 2 * b1) / 3) << 16);
                        }
                        if (dxt1) {
                            const u32 pal[4]{
                                swizzle_word(cpal[0] | 0xff000000u),
                                swizzle_word(cpal[1] | 0xff000000u),
                                swizzle_word(cpal[2] | 0xff000000u),
                                swizzle_word(cpal[3] | ((a <= b) ? 0u : 0xff000000u)),
                            };
#if defined(__SSSE3__)
                            if constexpr (!HalfWidth) {
                                if (max_dx == 4) {
                                    store_bc1_rows(dst + py0 * width + px0, width, max_dy, pal, sels);
                                    continue;
                                }
                            }
#endif
                            for (unsigned i = 0; i < 16; ++i)
                                px_rgba[i] = pal[(sels >> (2 * i)) & 3u];
                        } else if (fmt == TextureFormat::k_DXT2_3) {
                            const u32 a_lo = load(0), a_hi = load(1);
                            for (unsigned i = 0; i < 16; ++i) {
                                const unsigned al = (((i < 8 ? a_lo : a_hi) >> (4 * (i & 7))) & 15u) * 17u;
                                px_rgba[i] = swizzle_word(cpal[(sels >> (2 * i)) & 3u] | (al << 24));
                            }
                        } else { // k_DXT4_5
                            const u32 w0 = load(0), w1 = load(1);
                            const unsigned a0 = w0 & 255u, a1 = (w0 >> 8) & 255u;
                            u32 apal[8];
                            apal[0] = a0 << 24; apal[1] = a1 << 24;
                            if (a0 > a1) {
                                apal[2] = ((6 * a0 + 1 * a1) / 7) << 24;
                                apal[3] = ((5 * a0 + 2 * a1) / 7) << 24;
                                apal[4] = ((4 * a0 + 3 * a1) / 7) << 24;
                                apal[5] = ((3 * a0 + 4 * a1) / 7) << 24;
                                apal[6] = ((2 * a0 + 5 * a1) / 7) << 24;
                                apal[7] = ((1 * a0 + 6 * a1) / 7) << 24;
                            } else {
                                apal[2] = ((4 * a0 + 1 * a1) / 5) << 24;
                                apal[3] = ((3 * a0 + 2 * a1) / 5) << 24;
                                apal[4] = ((2 * a0 + 3 * a1) / 5) << 24;
                                apal[5] = ((1 * a0 + 4 * a1) / 5) << 24;
                                apal[6] = 0u;
                                apal[7] = 0xff000000u;
                            }
                            const u64 asel = (u64(w1) << 16) | (w0 >> 16);
                            for (unsigned i = 0; i < 16; ++i) {
                                const u32 col = cpal[(sels >> (2 * i)) & 3u] | apal[(asel >> (i * 3)) & 7u];
                                px_rgba[i] = swizzle_word(col);
                            }
                        }
                    }
                    for (unsigned dy = 0; dy < max_dy; ++dy) {
                        const u32* row_src = px_rgba + dy * 4;
                        if constexpr (HalfWidth) {
                            u32* row_dst = dst + (py0 + dy) * (width / 2) + px0 / 2;
                            for (unsigned dx = 0; dx + 1 < max_dx; dx += 2) {
                                const u32 l = row_src[dx], r = row_src[dx + 1];
                                // Rounded-up average of each independent RGBA byte.
                                row_dst[dx / 2] = (l | r) - (((l ^ r) & 0xfefefefeu) >> 1);
                            }
                        } else {
                            u32* row_dst = dst + (py0 + dy) * width + px0;
                            for (unsigned dx = 0; dx < max_dx; ++dx) row_dst[dx] = row_src[dx];
                        }
                    }
                }
            }
            return;
        }

        if (log_bytes == 2) { // k_8_8_8_8
            for (unsigned y = first_row; y < end_row; ++y) {
                u32* row_dst = dst + y * width;
                const unsigned oby = origin_y + y;
                for (unsigned x = 0; x < width; ++x) {
                    const unsigned obx = origin_x + x;
                    const unsigned off = tiled ? scanout_tile_offset(obx, oby, pitch, 2)
                                               : ((oby * pitch + obx) << 2);
                    u32 raw;
                    std::memcpy(&raw, bytes + off, 4);
                    row_dst[x] = swizzle_word(GPUSwap(raw, end));
                }
            }
            return;
        }

        // Four adjacent 8-bit texels occupy one endian-swapped word when aligned.
        const u32 fill = swizzle_word(0);
        // Each output byte sourced from the sample contributes one bit to the multiplier.
        const u32 channels = (swizzle_word(255) ^ fill) / 255u;
        for (unsigned y = first_row; y < end_row; ++y) {
            u32* row_dst = dst + y * width;
            const unsigned oby = origin_y + y;
            for (unsigned x = 0; x < width; ++x) {
                const unsigned obx = origin_x + x;
                const unsigned off = tiled ? scanout_tile_offset(obx, oby, pitch, 0) : oby * pitch + obx;
                u32 raw;
                std::memcpy(&raw, bytes + (off & ~3u), sizeof(raw));
                const u32 samples = GPUSwap(raw, end);
                if ((off & 3u) == 0 && (obx & 3u) == 0 && width - x >= 4) {
                    for (unsigned lane = 0; lane < 4; ++lane)
                        row_dst[x + lane] = fill | (((samples >> (8 * lane)) & 255u) * channels);
                    x += 3;
                } else {
                    row_dst[x] = fill | (((samples >> (8 * (off & 3u))) & 255u) * channels);
                }
            }
        }
    }

    Sample4 sample(float u, float v) const {
        if (!bytes)
            return {};
        auto coordinate = [](float value,rex::xenos::ClampMode mode) {
            if (!std::isfinite(value)) return 0.f;
            return mode == rex::xenos::ClampMode::kRepeat ? value-std::floor(value) : std::clamp(value,0.f,1.f);
        };
        const float s = coordinate(u,fetch.clamp_x) * width;
        const float t = coordinate(v,fetch.clamp_y) * height;
        if (fetch.mag_filter == rex::xenos::TextureFilter::kPoint)
            return texel(int(s), int(t));
        const int col = int(std::floor(s - 0.5f)), row = int(std::floor(t - 0.5f));
        const float x = s - 0.5f - col, y = t - 0.5f - row;
        if (decoded) {
            const unsigned left = address_texel(col,width,fetch.clamp_x), right = address_texel(col+1,width,fetch.clamp_x);
            const Sample4* top = decoded + address_texel(row,height,fetch.clamp_y)*width;
            const Sample4* bottom = decoded + address_texel(row+1,height,fetch.clamp_y)*width;
            if (x == 0 && y == 0) return top[left];
            const auto upper = top[left] + (top[right]-top[left])*x;
            const auto lower = bottom[left] + (bottom[right]-bottom[left])*x;
            return upper + (lower-upper)*y;
        }
        if (x == 0 && y == 0) return texel(col,row);
        const auto a = texel(col, row), b = texel(col + 1, row), c = texel(col, row + 1),
                   d = texel(col + 1, row + 1);
        return (a + (b - a) * x) * (1.f - y) + (c + (d - c) * x) * y;
    }
};

// Pixel shader c1849d826b3bdeb5 samples three video planes and applies
// the conversion matrix supplied by the title in c253..c255.
struct MovieSampler {
    TextureSampler planes[3];
    float constants[3][4];
    bool bytes = false;
    bool linear_planes = true;

    bool bind() {
        using namespace rex::xenos;
        for (unsigned slot = 0; slot < 3; ++slot) {
            auto& plane = planes[slot];
            if (!plane.bind(slot) || !plane.bytes || plane.fetch.format != TextureFormat::k_8) return false;
            linear_planes &= !plane.fetch.tiled && plane.fetch.endianness == Endian::kNone &&
                             !(plane.fetch.swizzle & 7) && plane.fetch.mag_filter == TextureFilter::kLinear &&
                             !plane.origin_x && !plane.origin_y;
        }
        const unsigned first = xenos_reg<reg::SQ_PS_CONST>().base + 253;
        if (first + 2 >= 512) return false;
        std::memcpy(constants, xenos_registers + unsigned(Register::SHADER_CONSTANT_000_X) + first*4,
                    sizeof(constants));
        bytes = true;
        return true;
    }

    Sample4 sample(float s, float t) const {
        auto channel = [&](const TextureSampler& p) {
            if (!linear_planes) return p.sample(s,t)[0];
            const float x = std::clamp(s*p.width-.5f,0.f,float(p.width-1));
            const float y = std::clamp(t*p.height-.5f,0.f,float(p.height-1));
            const int left = int(x), top = int(y);
            const int right = std::min(left+1,int(p.width)-1);
            const u8* a = p.bytes+top*p.pitch;
            const u8* b = p.bytes+std::min(top+1,int(p.height)-1)*p.pitch;
            const float upper = a[left]+(a[right]-a[left])*(x-left);
            const float lower = b[left]+(b[right]-b[left])*(x-left);
            return (upper+(lower-upper)*(y-top))*(1.f/255.f);
        };
        const float y = channel(planes[0]) * constants[1][0];
        const float u = channel(planes[1]);
        const float v = channel(planes[2]);
        return {std::clamp(y + constants[0][0] + v*constants[1][1],0.f,1.f),
                std::clamp(y + constants[0][2] + u*constants[2][0] + v*constants[2][1] +
                           constants[1][3] + constants[0][3],0.f,1.f),
                std::clamp(y + constants[0][1] + u*constants[1][2],0.f,1.f), 1.f};
    }
};
