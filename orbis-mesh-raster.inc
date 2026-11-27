// Interpret the title's vertex microcode, including indexed skinning matrices.
struct MeshVertex final : rex::gpu::ShaderInterpreter::ExportSink {
    float position[4]{}, varyings[16][4]{};
    void Export(rex::xenos::ucode::ExportRegister reg, const float *value, u32 mask) override {
        const unsigned index = unsigned(reg);
        float *target = index == unsigned(rex::xenos::ucode::ExportRegister::kVSPosition) ? position
                        : index < 16                                                      ? varyings[index]
                                                                                          : nullptr;
        if (target)
            for (unsigned i = 0; i < 4; ++i)
                if (mask & (1u << i))
                    target[i] = value[i];
    }
};

// Rasterize a front-facing or back-facing projected triangle within both Xenos scissors.
struct MeshColors final : rex::gpu::ShaderInterpreter::ExportSink {
    float rgba[3][4]{};
    void Export(rex::xenos::ucode::ExportRegister reg, const float *value, u32 mask) override {
        if (unsigned(reg) < 3)
            for (unsigned c = 0; c < 4; ++c)
                if (mask & (1u << c))
                    rgba[unsigned(reg)][c] = value[c];
    }
};
bool mesh_compare(unsigned function, float a, float b) {
    return (function & (a < b ? 1u : a == b ? 2u : 4u)) != 0;
}

template <class PixelStage> bool raster_mesh_triangle(const MeshVertex (&v)[3], PixelStage &ps) {
    using namespace rex::xenos;
    const auto surface = xenos_reg<reg::RB_SURFACE_INFO>();
    const auto control = xenos_reg<reg::RB_COLORCONTROL>();
    const auto mode = xenos_reg<reg::PA_SU_SC_MODE_CNTL>();
    const auto depth = xenos_reg<reg::RB_DEPTHCONTROL>();
    const auto ds = xenos_reg<reg::RB_DEPTH_INFO>();
    const auto clip = xenos_reg<reg::PA_CL_CLIP_CNTL>();
    if (surface.msaa_samples != MSAASamples::k1X || depth.stencil_enable || control.alpha_to_mask_enable ||
        clip.ucp_ena || mode.poly_offset_front_enable || mode.poly_offset_back_enable ||
        xenos_reg<reg::PA_CL_VTE_CNTL>().value != 0x43f)
        return false;
    auto number = [](Register r) { return std::bit_cast<float>(xenos_registers[unsigned(r)]); };
    const auto offset = xenos_reg<reg::PA_SC_WINDOW_OFFSET>();
    const auto tl = xenos_reg<reg::PA_SC_WINDOW_SCISSOR_TL>();
    const auto br = xenos_reg<reg::PA_SC_WINDOW_SCISSOR_BR>();
    const auto stl = xenos_reg<reg::PA_SC_SCREEN_SCISSOR_TL>();
    const auto sbr = xenos_reg<reg::PA_SC_SCREEN_SCISSOR_BR>();
    int ox = tl.window_offset_disable ? 0 : offset.window_x_offset;
    int oy = tl.window_offset_disable ? 0 : offset.window_y_offset;
    int left = std::max({0, int(stl.tl_x), tl.tl_x + ox}), top = std::max({0, int(stl.tl_y), tl.tl_y + oy});
    int right = std::min({int(surface.surface_pitch), int(sbr.br_x), br.br_x + ox});
    int bottom = std::min(int(sbr.br_y), br.br_y + oy);
    if (right <= left || bottom <= top)
        return true;
    const float center = xenos_reg<reg::PA_SU_VTX_CNTL>().pix_center == PixelCenter::kD3DZero ? 0.f : .5f;
    float x[3], y[3], z[3], iw[3];
    for (unsigned i = 0; i < 3; ++i) {
        if (!(v[i].position[3] > 0))
            return false;
        iw[i] = 1.f / v[i].position[3];
        x[i] = v[i].position[0] * iw[i] * number(Register::PA_CL_VPORT_XSCALE) +
               number(Register::PA_CL_VPORT_XOFFSET);
        y[i] = v[i].position[1] * iw[i] * number(Register::PA_CL_VPORT_YSCALE) +
               number(Register::PA_CL_VPORT_YOFFSET);
        if (mode.vtx_window_offset_enable) {
            x[i] += offset.window_x_offset;
            y[i] += offset.window_y_offset;
        }
        z[i] = v[i].position[2] * iw[i];
    }
    const auto edge = [&](int i, int j, float sx, float sy) {
        return (x[j] - x[i]) * (sy - y[i]) - (y[j] - y[i]) * (sx - x[i]);
    };
    const float area = edge(0, 1, x[2], y[2]);
    if (!std::isfinite(area))
        return false;
    if (!area || ((area > 0) == bool(mode.face) ? mode.cull_front : mode.cull_back))
        return true;
    auto bound = [&](float value, int lo, int hi) {
        return int(std::ceil(std::clamp(value - center, float(lo), float(hi))));
    };
    right = bound(std::nextafter(std::max({x[0], x[1], x[2]}), INFINITY), left, right);
    left = bound(std::min({x[0], x[1], x[2]}), left, right);
    bottom = bound(std::nextafter(std::max({y[0], y[1], y[2]}), INFINITY), top, bottom);
    top = bound(std::min({y[0], y[1], y[2]}), top, bottom);
    const unsigned tiles = (surface.surface_pitch + 79) / 80;
    reg::RB_COLOR_INFO targets[2];
    const u32 mask = xenos_registers[unsigned(Register::RB_COLOR_MASK)];
    const float ref = number(Register::RB_ALPHA_REF);
    const u32 blends[]{xenos_registers[unsigned(Register::RB_BLENDCONTROL0)],
                       xenos_registers[unsigned(Register::RB_BLENDCONTROL1)]};
    for (unsigned i = 0; i < 2; ++i) {
        targets[i].value = xenos_registers[unsigned(i ? Register::RB_COLOR1_INFO : Register::RB_COLOR_INFO)];
        if ((mask & (15u << (4 * i))) &&
            (targets[i].color_format != ColorRenderTargetFormat::k_8_8_8_8 || targets[i].color_exp_bias ||
             (blends[i] != 0x10001 && blends[i] != 0x07060706 && blends[i] != 0x01060106)))
            return false;
    }
    bool inclusive[3];
    for (unsigned j = 0; j < 3; ++j) {
        const unsigned a = (j + 1) % 3, b = (j + 2) % 3;
        const float dx = (x[b] - x[a]) * (area > 0 ? 1.f : -1.f),
                    dy = (y[b] - y[a]) * (area > 0 ? 1.f : -1.f);
        inclusive[j] = dy < 0 || (dy == 0 && dx > 0);
    }
    const float inv_area = 1.f / area;
    float dw_dx[3], dw_dy[3], w_row[3];
    for (unsigned j = 0; j < 3; ++j) {
        const unsigned a = (j + 1) % 3, b = (j + 2) % 3;
        dw_dx[j] = -(y[b] - y[a]) * inv_area;
        dw_dy[j] = (x[b] - x[a]) * inv_area;
        w_row[j] = edge(a, b, left + center, top + center) * inv_area;
    }
    const float vport_zscale = number(Register::PA_CL_VPORT_ZSCALE);
    const float vport_zoffset = number(Register::PA_CL_VPORT_ZOFFSET);
    const float clip_z_min = clip.dx_clip_space_def ? 0.f : -1.f;
    const bool check_clip = !clip.clip_disable;
    const bool d24s8 = ds.depth_format == DepthRenderTargetFormat::kD24S8;
    const bool z_enable = depth.z_enable;
    const bool z_write = depth.z_enable && depth.z_write_enable;
    const unsigned zfunc = unsigned(depth.zfunc);
    const bool alpha_test = control.alpha_test_enable;
    const unsigned alpha_func = unsigned(control.alpha_func);
    const bool persp = !mode.persp_corr_dis;
    constexpr unsigned varyings = [] {
        if constexpr (requires { PixelStage::varying_count; }) return PixelStage::varying_count;
        else return 16u;
    }();
    MeshColors colors;
    ps.SetExportSink(&colors);
    for (int py = top; py < bottom; ++py) {
        float w0 = w_row[0], w1 = w_row[1], w2 = w_row[2];
        for (int px = left; px < right; ++px, w0 += dw_dx[0], w1 += dw_dx[1], w2 += dw_dx[2]) {
            if ((w0 < 0 || (w0 == 0 && !inclusive[0])) ||
                (w1 < 0 || (w1 == 0 && !inclusive[1])) ||
                (w2 < 0 || (w2 == 0 && !inclusive[2])))
                continue;
            const float ndc_z = w0 * z[0] + w1 * z[1] + w2 * z[2];
            if (check_clip && (ndc_z < clip_z_min || ndc_z > 1.f))
                continue;
            const float frag_z = std::clamp(ndc_z * vport_zscale + vport_zoffset, 0.f, 1.f);
            const u32 bits = d24s8 ? u32(std::nearbyint(double(frag_z) * 16777215.)) : Float32To20e4(frag_z, true);
            auto &depth_sample = edram_sample(ds.depth_base, tiles, px, py, true);
            if (z_enable && !mesh_compare(zfunc, float(bits), float(depth_sample >> 8)))
                continue;
            if constexpr (varyings > 0) {
                float pw0 = w0, pw1 = w1, pw2 = w2;
                if (persp) {
                    pw0 *= iw[0];
                    pw1 *= iw[1];
                    pw2 *= iw[2];
                    const float inv_sum = 1.f / (pw0 + pw1 + pw2);
                    pw0 *= inv_sum;
                    pw1 *= inv_sum;
                    pw2 *= inv_sum;
                }
                auto *temps = ps.GetTempRegisters();
                for (unsigned j = 0; j < varyings; ++j)
                    for (unsigned c = 0; c < 4; ++c)
                        temps[j * 4 + c] = pw0 * v[0].varyings[j][c] + pw1 * v[1].varyings[j][c] +
                                           pw2 * v[2].varyings[j][c];
            }
            ps.Execute();
            if (alpha_test && !mesh_compare(alpha_func, colors.rgba[0][3], ref))
                continue;
            if (z_write)
                depth_sample = (bits << 8) | (depth_sample & 255);
            for (unsigned t = 0; t < 2; ++t) {
                if (!(mask & (15u << (4 * t))))
                    continue;
                auto &dst = edram_sample(targets[t].color_base, tiles, px, py, false);
                const float alpha = std::clamp(colors.rgba[t][3], 0.f, 1.f);
                for (unsigned c = 0; c < 4; ++c)
                    if (mask & (1u << (4 * t + c))) {
                        float component = std::clamp(colors.rgba[t][c], 0.f, 1.f) * 255.f;
                        if (blends[t] != 0x10001)
                            component = component * alpha + float((dst >> (8 * c)) & 255) *
                                                                (blends[t] == 0x01060106 ? 1.f : 1.f - alpha);
                        const unsigned byte = std::isfinite(component)
                                                  ? u32(std::nearbyint(std::clamp(component, 0.f, 255.f)))
                                                  : 0;
                        dst = (dst & ~(255u << (8 * c))) | (byte << (8 * c));
                    }
            }
        }
        w_row[0] += dw_dy[0];
        w_row[1] += dw_dy[1];
        w_row[2] += dw_dy[2];
    }
    return true;
}
