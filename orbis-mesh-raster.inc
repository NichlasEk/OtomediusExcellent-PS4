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
    MeshColors colors;
    ps.SetExportSink(&colors);
    for (int py = top; py < bottom; ++py)
        for (int px = left; px < right; ++px) {
            float weight[3];
            bool covered = true;
            for (unsigned j = 0; j < 3; ++j) {
                weight[j] = edge((j + 1) % 3, (j + 2) % 3, px + center, py + center) / area;
                if (weight[j] < 0 || (weight[j] == 0 && !inclusive[j]))
                    covered = false;
            }
            if (!covered)
                continue;
            const float ndc_z = weight[0] * z[0] + weight[1] * z[1] + weight[2] * z[2];
            if (!clip.clip_disable && (ndc_z < (clip.dx_clip_space_def ? 0.f : -1.f) || ndc_z > 1.f))
                continue;
            const float frag_z = std::clamp(ndc_z * number(Register::PA_CL_VPORT_ZSCALE) +
                                                number(Register::PA_CL_VPORT_ZOFFSET),
                                            0.f, 1.f);
            const u32 bits = ds.depth_format == DepthRenderTargetFormat::kD24S8
                                 ? u32(std::nearbyint(double(frag_z) * 16777215.))
                                 : Float32To20e4(frag_z, true);
            auto &depth_sample = edram_sample(ds.depth_base, tiles, px, py, true);
            if (depth.z_enable && !mesh_compare(unsigned(depth.zfunc), float(bits), float(depth_sample >> 8)))
                continue;
            if (!mode.persp_corr_dis) {
                for (unsigned j = 0; j < 3; ++j)
                    weight[j] *= iw[j];
                const float sum = weight[0] + weight[1] + weight[2];
                for (float &w : weight)
                    w /= sum;
            }
            auto *temps = ps.GetTempRegisters();
            constexpr unsigned varyings = [] {
                if constexpr (requires { PixelStage::varying_count; }) return PixelStage::varying_count;
                else return 16u;
            }();
            for (unsigned j = 0; j < varyings; ++j)
                for (unsigned c = 0; c < 4; ++c)
                    temps[j * 4 + c] = weight[0] * v[0].varyings[j][c] + weight[1] * v[1].varyings[j][c] +
                                       weight[2] * v[2].varyings[j][c];
            ps.Execute();
            if (control.alpha_test_enable &&
                !mesh_compare(unsigned(control.alpha_func), colors.rgba[0][3], ref))
                continue;
            if (depth.z_enable && depth.z_write_enable)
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
    return true;
}
