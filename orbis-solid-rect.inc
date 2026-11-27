// Position (float3, W=1) and an interpolated float4 color from vertex fetch register 0 (vf95 in the disassembly).
bool draw_solid_rect(bool null_texture_quad = false) {
    using namespace rex::xenos;
    auto reg_word = [](Register reg) { return xenos_registers[static_cast<u32>(reg)]; };
    const auto surface = xenos_reg<reg::RB_SURFACE_INFO>();
    const auto target = xenos_reg<reg::RB_COLOR_INFO>();
    const auto control = xenos_reg<reg::RB_COLORCONTROL>();
    const auto depth = xenos_reg<reg::RB_DEPTHCONTROL>();
    const auto depth_target = xenos_reg<reg::RB_DEPTH_INFO>();
    const auto stencil = xenos_reg<reg::RB_STENCILREFMASK>();
    if (unsigned(surface.msaa_samples) > 2 || !surface.surface_pitch ||
        target.color_format != ColorRenderTargetFormat::k_8_8_8_8 || target.color_exp_bias ||
        ((depth.z_enable || depth.stencil_enable) && depth.value != 0x8777) || control.alpha_test_enable || control.alpha_to_mask_enable ||
        reg_word(Register::RB_BLENDCONTROL0) != 0x10001 || reg_word(Register::PA_SC_VIZ_QUERY)) return false;

    VertexFetch fetch{};
    std::memcpy(&fetch, xenos_registers + static_cast<u32>(null_texture_quad ? Register::SHADER_CONSTANT_FETCH_31_4 : Register::SHADER_CONSTANT_FETCH_00_0), sizeof(fetch));
    const u32 first = reg_word(Register::VGT_INDX_OFFSET);
    const unsigned count_vertices = null_texture_quad ? 4 : 3;
    if (fetch.type != FetchConstantType::kVertex || (u64(first) + count_vertices) * 7 > fetch.size) return false;
    const u8* data = gpu_memory(fetch.address * 4 + first * 28, count_vertices * 28);
    if (!data) return false;
    float vertex[4][7];
    for (unsigned i = 0; i < count_vertices; ++i) {
        for (unsigned c = 0; c < 7; ++c) {
            u32 word;
            std::memcpy(&word, data + i * 28 + c * 4, 4);
            vertex[i][c] = std::bit_cast<float>(GPUSwap(word, fetch.endian));
            if (null_texture_quad && c >= 3) {
                if (c == 3 && vertex[i][c] != 1.f) return false;
                vertex[i][c] = 0;
            }
            if (c >= 3 && std::isnan(vertex[i][c])) vertex[i][c] = 0.f;
            if (!std::isfinite(vertex[i][c])) return false;
        }
    }
    if (null_texture_quad &&
        (vertex[0][0] != vertex[2][0] || vertex[1][0] != vertex[3][0] ||
         vertex[0][1] != vertex[1][1] || vertex[2][1] != vertex[3][1])) return false;
    const auto viewport = xenos_reg<reg::PA_CL_VTE_CNTL>();
    const auto offset = xenos_reg<reg::PA_SC_WINDOW_OFFSET>();
    const bool offset_enabled = xenos_reg<reg::PA_SU_SC_MODE_CNTL>().vtx_window_offset_enable;
    const auto tl = xenos_reg<reg::PA_SC_WINDOW_SCISSOR_TL>();
    const auto br = xenos_reg<reg::PA_SC_WINDOW_SCISSOR_BR>();
    const auto screen_tl = xenos_reg<reg::PA_SC_SCREEN_SCISSOR_TL>();
    const auto screen_br = xenos_reg<reg::PA_SC_SCREEN_SCISSOR_BR>();
    const float center = xenos_reg<reg::PA_SU_VTX_CNTL>().pix_center == PixelCenter::kD3DZero ? 0.f : 0.5f;
    auto reg_float = [&](Register reg) { return std::bit_cast<float>(reg_word(reg)); };
    const float scale_x = viewport.vport_x_scale_ena ? reg_float(Register::PA_CL_VPORT_XSCALE) : 1.f;
    const float scale_y = viewport.vport_y_scale_ena ? reg_float(Register::PA_CL_VPORT_YSCALE) : 1.f;
    const float bias_x = (viewport.vport_x_offset_ena ? reg_float(Register::PA_CL_VPORT_XOFFSET) : 0.f) +
                         (offset_enabled ? offset.window_x_offset : 0);
    const float bias_y = (viewport.vport_y_offset_ena ? reg_float(Register::PA_CL_VPORT_YOFFSET) : 0.f) +
                         (offset_enabled ? offset.window_y_offset : 0);
    float px[3], py[3];
    for (unsigned i = 0; i < 3; ++i) {
        px[i] = vertex[i][0] * scale_x + bias_x;
        py[i] = vertex[i][1] * scale_y + bias_y;
        if (!std::isfinite(px[i]) || !std::isfinite(py[i])) return false;
    }
    const int dx = tl.window_offset_disable ? 0 : offset.window_x_offset;
    const int dy = tl.window_offset_disable ? 0 : offset.window_y_offset;
    const int left = std::max({0, int(screen_tl.tl_x), tl.tl_x + dx});
    const int top = std::max({0, int(screen_tl.tl_y), tl.tl_y + dy});
    const int right = std::min({int(surface.surface_pitch), int(screen_br.br_x), br.br_x + dx});
    const int bottom = std::min(int(screen_br.br_y), br.br_y + dy);
    if (left >= right || top >= bottom) return true;
    auto bounds = [center](const float (&p)[3], int lower, int upper) {
        auto edge = [&](float v) {
            return int(std::ceil(std::clamp(v - center, float(lower), float(upper))));
        };
        return std::pair{edge(std::min({p[0],p[1],p[2]})), edge(std::max({p[0],p[1],p[2]}))};
    };
    const auto x = bounds(px, left, right);
    const auto y = bounds(py, top, bottom);
    // The three supplied corners span an axis-aligned rectangle.
    if ((px[0] != px[1] && px[0] != px[2] && px[1] != px[2]) ||
        (py[0] != py[1] && py[0] != py[2] && py[1] != py[2])) return false;
    const float area = (px[1]-px[0])*(py[2]-py[0]) - (px[2]-px[0])*(py[1]-py[0]);
    if (!area) return true;
    float gradient_x[4], gradient_y[4];
    u32 mask = 0;
    for (unsigned c = 0; c < 4; ++c) {
        const float d1 = vertex[1][3+c] - vertex[0][3+c];
        const float d2 = vertex[2][3+c] - vertex[0][3+c];
        gradient_x[c] = (d1*(py[2]-py[0]) - d2*(py[1]-py[0])) / area;
        gradient_y[c] = (d2*(px[1]-px[0]) - d1*(px[2]-px[0])) / area;
        if (reg_word(Register::RB_MODECONTROL) != 5 && (reg_word(Register::RB_COLOR_MASK) & (1u << c))) mask |= 255u << (8*c);
    }
    const unsigned sx = surface.msaa_samples == MSAASamples::k4X ? 2 : 1;
    const unsigned sy = surface.msaa_samples == MSAASamples::k1X ? 1 : 2;
    const u32 tiles = (surface.surface_pitch * sx + 79) / 80;
    u32 depth_word = 0;
    if (depth.z_write_enable) {
        if (vertex[0][2] != vertex[1][2] || vertex[0][2] != vertex[2][2]) return false;
        const float z = std::clamp(vertex[0][2] * (viewport.vport_z_scale_ena ? reg_float(Register::PA_CL_VPORT_ZSCALE) : 1.f) +
            (viewport.vport_z_offset_ena ? reg_float(Register::PA_CL_VPORT_ZOFFSET) : 0.f), 0.f, 1.f);
        if (depth_target.depth_format == DepthRenderTargetFormat::kD24S8) {
            depth_word = u32(std::nearbyint(double(z) * 16777215.0)) << 8;
        } else if (z == 1.f || z == 0.f) {
            depth_word = z == 1.f ? 0xf0000000 : 0;
        } else return false;
    }
    for (int row = y.first; row < y.second; ++row) {
        for (int col = x.first; col < x.second; ++col) {
            u32 pixel = 0;
            for (unsigned c = 0; c < 4; ++c) {
                const float v = vertex[0][3+c] + (col + center - px[0])*gradient_x[c] +
                                                 (row + center - py[0])*gradient_y[c];
                pixel |= u32(std::nearbyint(std::clamp(v, 0.f, 1.f) * 255)) << (8*c);
            }
            for (unsigned j = 0; j < sy; ++j) for (unsigned i = 0; i < sx; ++i) {
                u32& sample = edram_sample(target.color_base, tiles, col*sx+i, row*sy+j, false);
                sample = (sample & ~mask) | (pixel & mask);
                if (depth.z_write_enable) {
                    u32& ds = edram_sample(depth_target.depth_base, tiles, col*sx+i, row*sy+j, true);
                    ds = depth_word | (ds & (255u & ~stencil.stencilwritemask)) |
                         (stencil.stencilref & stencil.stencilwritemask);
                }
            }
        }
    }
    static unsigned count;
    if (++count <= 4) trace("OTOMEDIUS COLOR RECT %d,%d..%d,%d", x.first,y.first,x.second,y.second);
    return true;
}
