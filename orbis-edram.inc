template<typename T>
T xenos_reg() {
    T result{};
    result.value = xenos_registers[static_cast<u32>(T::kRegisterIndex)];
    return result;
}

struct ResolveRect { int left, top, right, bottom; };

ResolveRect resolve_rect() {
    using namespace rex::xenos;
    VertexFetch fetch{};
    std::memcpy(&fetch, xenos_registers + static_cast<u32>(Register::SHADER_CONSTANT_FETCH_00_0), sizeof(fetch));
    const u8* data = gpu_memory(fetch.address * 4, 24);
    if (fetch.type != FetchConstantType::kVertex || fetch.size != 6 || !data)
        stop("invalid Xenos resolve vertices");
    const float center = xenos_reg<reg::PA_SU_VTX_CNTL>().pix_center == PixelCenter::kD3DZero ? 0.5f : 0.f;
    int xy[6];
    for (unsigned i = 0; i < 6; ++i) {
        u32 word;
        std::memcpy(&word, data + 4 * i, 4);
        const float value = std::bit_cast<float>(GPUSwap(word, fetch.endian)) + center;
        if (!std::isfinite(value) || std::fabs(value) > 32767) stop("invalid Xenos resolve coordinate");
        xy[i] = (static_cast<int>(std::nearbyint(value * 256.f)) + 127) >> 8;
    }
    const auto offset = xenos_reg<reg::PA_SC_WINDOW_OFFSET>();
    const auto tl = xenos_reg<reg::PA_SC_WINDOW_SCISSOR_TL>();
    const auto br = xenos_reg<reg::PA_SC_WINDOW_SCISSOR_BR>();
    const auto screen_tl = xenos_reg<reg::PA_SC_SCREEN_SCISSOR_TL>();
    const auto screen_br = xenos_reg<reg::PA_SC_SCREEN_SCISSOR_BR>();
    const bool shift = xenos_reg<reg::PA_SU_SC_MODE_CNTL>().vtx_window_offset_enable;
    auto extent = [&](int a, int b, int c, int start, int end, int screen_start, int screen_end, int off) {
        const int lo = std::max({0, start + (tl.window_offset_disable ? 0 : off), screen_start});
        const int hi = std::max(lo, std::min(end + (tl.window_offset_disable ? 0 : off), screen_end));
        const int delta = shift ? off : 0;
        const int first = std::clamp(std::min({a,b,c}) + delta, lo, hi);
        const int last = std::clamp(std::max({a,b,c}) + delta, lo, hi);
        return std::pair<int,int>{first & ~7, last == first ? first & ~7 : (last + 7) & ~7};
    };
    const auto x = extent(xy[0], xy[2], xy[4], tl.tl_x, br.br_x, screen_tl.tl_x, screen_br.br_x, offset.window_x_offset);
    const auto y = extent(xy[1], xy[3], xy[5], tl.tl_y, br.br_y, screen_tl.tl_y, screen_br.br_y, offset.window_y_offset);
    return {x.first, y.first, x.second, y.second};
}

// Color tiles contain 80 by 16 32-bit samples. Depth exchanges the two 40-sample halves.
u32 edram_words[rex::xenos::kEDRAMSizeBytes / sizeof(u32)];
u32& edram_sample(u32 base, u32 pitch_tiles, u32 x, u32 y, bool depth) {
    const u32 tile = (base + y / 16 * pitch_tiles + x / 80) % rex::xenos::kEDRAMTileCount;
    return edram_words[tile * 1280 + (y % 16) * 80 + ((x % 80 + (depth ? 40 : 0)) % 80)];
}

bool resolve_color_surface() {
    using namespace rex::xenos;
    const auto control = xenos_reg<reg::RB_COPY_CONTROL>();
    const auto dest = xenos_reg<reg::RB_COPY_DEST_INFO>();
    const auto pitch = xenos_reg<reg::RB_COPY_DEST_PITCH>();
    const auto surface = xenos_reg<reg::RB_SURFACE_INFO>();
    constexpr Register targets[]{Register::RB_COLOR_INFO, Register::RB_COLOR1_INFO, Register::RB_COLOR2_INFO, Register::RB_COLOR3_INFO};
    reg::RB_COLOR_INFO color{};
    if (control.copy_src_select < 4) color.value = xenos_registers[static_cast<u32>(targets[control.copy_src_select])];
    const auto depth = xenos_reg<reg::RB_DEPTH_INFO>();
    const bool is_depth = control.copy_src_select == 4;
    const u32 address = xenos_registers[static_cast<u32>(Register::RB_COPY_DEST_BASE)];
#ifdef OTOMEDIUS_GNM
    if (control.color_clear_enable && control.copy_src_select == 0 && color.color_base == 0) {
        const u32 cc = xenos_registers[static_cast<u32>(Register::RB_COLOR_CLEAR)];
        const float r = float((cc >> 16) & 255u) * (1.f / 255.f);
        const float g = float((cc >> 8) & 255u) * (1.f / 255.f);
        const float b = float(cc & 255u) * (1.f / 255.f);
        float* dst_rgb = nullptr;
        if (pitch.copy_dest_pitch >= 1280 && pitch.copy_dest_height >= 720) dst_rgb = gnm_scene::scene_clear_rgb;
        else if (pitch.copy_dest_pitch == 320 && pitch.copy_dest_height >= 180 && pitch.copy_dest_height <= 192) dst_rgb = gnm_scene::refl_clear_rgb;
        if (dst_rgb) {
            if (dest.copy_dest_swap) { dst_rgb[0] = b; dst_rgb[1] = g; dst_rgb[2] = r; }
            else { dst_rgb[0] = r; dst_rgb[1] = g; dst_rgb[2] = b; }
        }
    }
    if (!is_depth && control.copy_src_select == 0 && color.color_base == 0) {
        if (gnm_scene::scene_drawn_this_frame && pitch.copy_dest_pitch >= 1280 && pitch.copy_dest_height >= 720) {
            if (!gnm_scene::scene_resolved_addr) gnm_scene::scene_resolved_addr = address;
        } else if (pitch.copy_dest_pitch == 320 &&
                   pitch.copy_dest_height >= 180 && pitch.copy_dest_height <= 192) {
            gnm_scene::flush_refl_if_active();
            if (!gnm_scene::refl_resolved_this_frame && gnm_scene::refl_drawn_this_frame) {
                gnm_scene::refl_resolved_addr = address;
                gnm_scene::refl_resolved_this_frame = true;
            }
        }
    }
    return true;
#endif
    if (control.copy_src_select > 4 || static_cast<u32>(control.copy_command) > 1 ||
        surface.msaa_samples != MSAASamples::k1X || static_cast<u32>(control.copy_sample_select) ||
        (!is_depth && (color.color_format != ColorRenderTargetFormat::k_8_8_8_8 ||
        static_cast<u32>(dest.copy_dest_format) != static_cast<u32>(TextureFormat::k_8_8_8_8) ||
        static_cast<u32>(dest.copy_dest_number))) || dest.copy_dest_array || dest.copy_dest_exp_bias ||
        static_cast<u32>(dest.copy_dest_endian) > 3) return false;
    const ResolveRect rect = resolve_rect();
    if (rect.left >= rect.right || rect.top >= rect.bottom) return true;
    const u32 stride = (pitch.copy_dest_pitch + 31u) & ~31u;
    if (rect.right > pitch.copy_dest_pitch || rect.bottom > pitch.copy_dest_height ||
        rect.right > surface.surface_pitch) return false;
    const u32 rows = (rect.bottom + 31u) & ~31u;
    u8* target = gpu_memory(address, stride * rows * 4);
    if (!target) return false;
    const u32 color_clear = xenos_registers[static_cast<u32>(Register::RB_COLOR_CLEAR)];
    const u32 depth_clear = xenos_registers[static_cast<u32>(Register::RB_DEPTH_CLEAR)];
    const u32 tiles = (surface.surface_pitch + 79) / 80;
    for (int y = rect.top; y < rect.bottom; ++y) {
        // Four adjacent 32-bit texels are contiguous in both tile layouts.
        // Resolve bounds are aligned to eight, including clipped rectangles.
        using Pixels = u32 __attribute__((ext_vector_type(4)));
        for (int x = rect.left; x < rect.right; x += 4) {
            Pixels pixels;
            std::memcpy(&pixels, &edram_sample(is_depth ? depth.depth_base : color.color_base,
                                              tiles, x, y, is_depth), sizeof(pixels));
            if (!is_depth && dest.copy_dest_swap)
                pixels = (pixels & 0xff00ff00u) | ((pixels >> 16) & 255u) | ((pixels & 255u) << 16);
            for (unsigned i = 0; i < 4; ++i)
                pixels[i] = GPUSwap(pixels[i], static_cast<Endian>(dest.copy_dest_endian));
            std::memcpy(target + scanout_tile_offset(x, y, stride), &pixels, sizeof(pixels));
        }
    }
    // Finish reading before clearing potentially overlapping color and depth tiles.
    if (control.color_clear_enable || control.depth_clear_enable) {
        for (int y = rect.top; y < rect.bottom; ++y) {
            for (int x = rect.left; x < rect.right;) {
                const int count = std::min(rect.right - x, 40 - x % 40);
                if (control.color_clear_enable)
                    std::fill_n(&edram_sample(color.color_base, tiles, x, y, false), count, color_clear);
                if (control.depth_clear_enable)
                    std::fill_n(&edram_sample(depth.depth_base, tiles, x, y, true), count, depth_clear);
                x += count;
            }
        }
    }
    static unsigned copies;
    if (++copies <= 3) trace("OTOMEDIUS EDRAM RESOLVE count=%u rect=%d,%d..%d,%d gpu=%08x", copies,
                            rect.left, rect.top, rect.right, rect.bottom, address);
    return true;
}
