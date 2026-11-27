// Position (float3, W=1) and an interpolated float4 color from vertex fetch register 0 (vf95 in the
// disassembly).
template<typename Sampler = TextureSampler>
bool draw_solid_rect(bool null_texture_quad = false, const Sampler *sampler = nullptr, u32 vertex_offset = 0, bool use_vertex_color = true) {
    using namespace rex::xenos;
    auto reg_word = [](Register reg) { return xenos_registers[static_cast<u32>(reg)]; };
    const bool quad = null_texture_quad || sampler;
    const u32 blend = reg_word(Register::RB_BLENDCONTROL0);
    const auto surface = xenos_reg<reg::RB_SURFACE_INFO>();
    const auto target = xenos_reg<reg::RB_COLOR_INFO>();
    const auto control = xenos_reg<reg::RB_COLORCONTROL>();
    const auto depth = xenos_reg<reg::RB_DEPTHCONTROL>();
    const auto depth_target = xenos_reg<reg::RB_DEPTH_INFO>();
    const auto stencil = xenos_reg<reg::RB_STENCILREFMASK>();
    if (unsigned(surface.msaa_samples) > 2 || !surface.surface_pitch ||
        target.color_format != ColorRenderTargetFormat::k_8_8_8_8 || target.color_exp_bias ||
        ((depth.z_enable || depth.stencil_enable) && depth.value != 0x8777) ||
        (control.alpha_test_enable && control.alpha_func != CompareFunction::kGreaterEqual) ||
        control.alpha_to_mask_enable ||
        (blend != 0x10001 && !(sampler && (blend == 0x01060106 || blend == 0x07060706))) ||
        reg_word(Register::PA_SC_VIZ_QUERY))
        return false;

    VertexFetch fetch{};
    std::memcpy(&fetch,
                xenos_registers + static_cast<u32>(quad ? Register::SHADER_CONSTANT_FETCH_31_4
                                                        : Register::SHADER_CONSTANT_FETCH_00_0),
                sizeof(fetch));
    const u64 first = u64(reg_word(Register::VGT_INDX_OFFSET)) + vertex_offset;
    constexpr bool movie = std::is_same_v<Sampler, MovieSampler>;
    const unsigned count_vertices = quad ? 4 : 3;
    const unsigned fetched = movie ? 6 : count_vertices;
    const unsigned stride = movie ? 5 : 7;
    if (fetch.type != FetchConstantType::kVertex || (u64(first) + fetched) * stride > fetch.size)
        return false;
    const u8 *data = gpu_memory(fetch.address * 4 + first * stride * 4, fetched * stride * 4);
    if (!data)
        return false;
    // The movie supplies two triangle-list primitives: TL, TR, BL and
    // the three corners of the complementary triangle, in winding order.
    unsigned fourth = 3;
    if constexpr (movie) {
        unsigned matches = 0;
        for (unsigned i = 3; i < 6; ++i) {
            if (!std::memcmp(data+i*20,data+20,20)) matches |= 1;
            else if (!std::memcmp(data+i*20,data+40,20)) matches |= 2;
            else fourth = i;
        }
        if (matches != 3) return false;
    }
    float vertex[4][7];
    float uv[4][2]{};
    for (unsigned i = 0; i < count_vertices; ++i) {
        auto word = [&](unsigned c) {
            u32 raw;
            std::memcpy(&raw, data + ((i == 3 ? fourth : i) * stride + c) * 4, 4);
            return GPUSwap(raw, fetch.endian);
        };
        for (unsigned c = 0; c < 3; ++c) {
            vertex[i][c] = std::bit_cast<float>(word(c));
            if (!std::isfinite(vertex[i][c]))
                return false;
        }
        if (quad && !movie && std::bit_cast<float>(word(3)) != 1.f)
            return false;
        if (sampler) {
            const u32 color = movie || !use_vertex_color ? UINT32_MAX : word(4);
            constexpr unsigned shift[]{16, 8, 0, 24};
            for (unsigned c = 0; c < 4; ++c)
                vertex[i][3 + c] = float((color >> shift[c]) & 255) / 255.f;
            uv[i][0] = std::bit_cast<float>(word(movie ? 3 : 5));
            uv[i][1] = std::bit_cast<float>(word(movie ? 4 : 6));
            if (!std::isfinite(uv[i][0]) || !std::isfinite(uv[i][1]))
                return false;
        } else {
            for (unsigned c = 3; c < 7; ++c) {
                const float channel = null_texture_quad ? 0.f : std::bit_cast<float>(word(c));
                vertex[i][c] = std::isnan(channel) ? 0.f : channel;
                if (!std::isfinite(vertex[i][c]))
                    return false;
            }
        }
    }
    if (quad && (vertex[0][0] != vertex[2][0] || vertex[1][0] != vertex[3][0] ||
                 vertex[0][1] != vertex[1][1] || vertex[2][1] != vertex[3][1]))
        return false;
    if (sampler &&
        (uv[0][0] != uv[2][0] || uv[1][0] != uv[3][0] || uv[0][1] != uv[1][1] || uv[2][1] != uv[3][1]))
        return false;
    if (sampler) {
        for (unsigned c = 3; c < 7; ++c)
            if (vertex[3][c] != vertex[1][c] + vertex[2][c] - vertex[0][c])
                return false;
    }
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
        if (!std::isfinite(px[i]) || !std::isfinite(py[i]))
            return false;
    }
    const int dx = tl.window_offset_disable ? 0 : offset.window_x_offset;
    const int dy = tl.window_offset_disable ? 0 : offset.window_y_offset;
    const int left = std::max({0, int(screen_tl.tl_x), tl.tl_x + dx});
    const int top = std::max({0, int(screen_tl.tl_y), tl.tl_y + dy});
    const int right = std::min({int(surface.surface_pitch), int(screen_br.br_x), br.br_x + dx});
    const int bottom = std::min(int(screen_br.br_y), br.br_y + dy);
    if (left >= right || top >= bottom)
        return true;
    auto bounds = [center](const float (&p)[3], int lower, int upper) {
        auto edge = [&](float v) {
            return int(std::ceil(std::clamp(v - center, float(lower), float(upper))));
        };
        return std::pair{edge(std::min({p[0], p[1], p[2]})), edge(std::max({p[0], p[1], p[2]}))};
    };
    const auto x = bounds(px, left, right);
    const auto y = bounds(py, top, bottom);
    // The three supplied corners span an axis-aligned rectangle.
    if ((px[0] != px[1] && px[0] != px[2] && px[1] != px[2]) ||
        (py[0] != py[1] && py[0] != py[2] && py[1] != py[2]))
        return false;
    const float area = (px[1] - px[0]) * (py[2] - py[0]) - (px[2] - px[0]) * (py[1] - py[0]);
    if (!area)
        return true;
    float gradient_x[4], gradient_y[4];
    u32 mask = 0;
    for (unsigned c = 0; c < 4; ++c) {
        const float d1 = vertex[1][3 + c] - vertex[0][3 + c];
        const float d2 = vertex[2][3 + c] - vertex[0][3 + c];
        gradient_x[c] = (d1 * (py[2] - py[0]) - d2 * (py[1] - py[0])) / area;
        gradient_y[c] = (d2 * (px[1] - px[0]) - d1 * (px[2] - px[0])) / area;
        if (reg_word(Register::RB_MODECONTROL) != 5 && (reg_word(Register::RB_COLOR_MASK) & (1u << c)))
            mask |= 255u << (8 * c);
    }
    const unsigned sx = surface.msaa_samples == MSAASamples::k4X ? 2 : 1;
    const unsigned sy = surface.msaa_samples == MSAASamples::k1X ? 1 : 2;
    const u32 tiles = (surface.surface_pitch * sx + 79) / 80;
    u32 depth_word = 0;
    if (depth.z_write_enable) {
        if (vertex[0][2] != vertex[1][2] || vertex[0][2] != vertex[2][2])
            return false;
        const float z = std::clamp(
            vertex[0][2] * (viewport.vport_z_scale_ena ? reg_float(Register::PA_CL_VPORT_ZSCALE) : 1.f) +
                (viewport.vport_z_offset_ena ? reg_float(Register::PA_CL_VPORT_ZOFFSET) : 0.f),
            0.f, 1.f);
        if (depth_target.depth_format == DepthRenderTargetFormat::kD24S8) {
            depth_word = u32(std::nearbyint(double(z) * 16777215.0)) << 8;
        } else if (z == 1.f || z == 0.f) {
            depth_word = z == 1.f ? 0xf0000000 : 0;
        } else
            return false;
    }
    // A one-to-one scene resolve samples texel centers. Transfer groups of four
    // pixels, which are contiguous in both the texture and EDRAM tile layouts.
    if constexpr (std::is_same_v<Sampler, TextureSampler>) {
        if (sampler && sampler->bytes && !use_vertex_color && sx == 1 && sy == 1 &&
            mask == UINT32_MAX && blend == 0x10001 && !depth.z_enable && !depth.z_write_enable &&
            !depth.stencil_enable && !control.alpha_test_enable && sampler->fetch.tiled &&
            sampler->fetch.format == TextureFormat::k_8_8_8_8 && !sampler->origin_x && !sampler->origin_y &&
            sampler->fetch.endianness == Endian::k8in32 && sampler->fetch.swizzle == REXGPU_SWIZZLE(B,G,R,A) &&
            px[0] == 0 && py[0] == 0 && px[1] == sampler->width && py[2] == sampler->height &&
            px[2] == 0 && py[1] == 0 && !((x.first | x.second) & 3) &&
            uv[0][0] == (0.5f-center)/px[1] && uv[0][1] == (0.5f-center)/py[2] &&
            uv[1][0] == 1.f+uv[0][0] && uv[2][1] == 1.f+uv[0][1]) {
            using Bytes = u8 __attribute__((ext_vector_type(16)));
            for (int row = y.first; row < y.second; ++row) {
                for (int col = x.first; col < x.second; col += 4) {
                    Bytes data;
                    std::memcpy(&data, sampler->bytes + scanout_tile_offset(col,row,sampler->pitch), sizeof(data));
                    // Byte-swap each word, then exchange red and blue.
                    data = __builtin_shufflevector(data,data,1,2,3,0,5,6,7,4,9,10,11,8,13,14,15,12);
                    std::memcpy(&edram_sample(target.color_base,tiles,col,row,false), &data, sizeof(data));
                }
            }
            return true;
        }
    }
    // An unbound texture supplies (0,0,0,0). Alpha blends therefore preserve
    // every destination channel, while the unblended postprocess overwrites it.
    const bool zero_source = null_texture_quad || (sampler && !sampler->bytes);
    if (zero_source && !depth.z_write_enable && !depth.stencil_enable) {
        if (control.alpha_test_enable && 0.f < reg_float(Register::RB_ALPHA_REF)) return true;
        if (blend == 0x01060106 || blend == 0x07060706) return true;
        if (mask == UINT32_MAX && blend == 0x10001) {
            for (unsigned row = unsigned(y.first)*sy; row < unsigned(y.second)*sy; ++row) {
                unsigned col = unsigned(x.first)*sx;
                const unsigned end = unsigned(x.second)*sx;
                while (col < end) {
                    const unsigned length = std::min(80-col%80, end-col);
                    std::fill_n(&edram_sample(target.color_base, tiles, col, row, false), length, 0u);
                    col += length;
                }
            }
            return true;
        }
    }
    if (sampler && sx == 1 && sy == 1 && mask == UINT32_MAX && !depth.z_enable && !depth.stencil_enable &&
        std::all_of(gradient_x,gradient_x+4,[](float d){return d==0;}) &&
        std::all_of(gradient_y,gradient_y+4,[](float d){return d==0;})) {
        using Channels = u8 __attribute__((ext_vector_type(4)));
        const Sample4 tint{vertex[0][3],vertex[0][4],vertex[0][5],vertex[0][6]};
        const float du = (uv[1][0]-uv[0][0])/(px[1]-px[0]);
        const float dv = (uv[2][1]-uv[0][1])/(py[2]-py[0]);
        const float ref = reg_float(Register::RB_ALPHA_REF);
        for (int row = y.first; row < y.second; ++row) {
            const float v = uv[0][1] + (row+center-py[0])*dv;
            for (int col = x.first; col < x.second;) {
                const int end = std::min(x.second,col+80-col%80);
                u32* target_pixel = &edram_sample(target.color_base,tiles,col,row,false);
                for (;col<end;++col,++target_pixel) {
                    const float u = uv[0][0] + (col+center-px[0])*du;
                    const Sample4 source = sampler->sample(u,v)*tint;
                    const float alpha = source[3];
                    if ((control.alpha_test_enable && alpha < ref) || (!alpha && blend != 0x10001)) continue;
                    Sample4 out = source*255.f;
                    if (blend != 0x10001 && (blend == 0x01060106 || alpha != 1.f)) {
                        const Sample4 dest = __builtin_convertvector(std::bit_cast<Channels>(*target_pixel),Sample4);
                        out = out*alpha + dest*(blend == 0x01060106 ? 1.f : 1.f-alpha);
                    }
                    out = (out < 255.f ? out : Sample4{255,255,255,255});
                    *target_pixel = std::bit_cast<u32>(__builtin_convertvector(__builtin_elementwise_roundeven(out),Channels));
                }
            }
        }
        return true;
    }
    for (int row = y.first; row < y.second; ++row) {
        for (int col = x.first; col < x.second; ++col) {
            Sample4 tex = {1.f, 1.f, 1.f, 1.f};
            if (sampler) {
                const float u = uv[0][0] + (col + center - px[0]) * (uv[1][0] - uv[0][0]) / (px[1] - px[0]);
                const float v = uv[0][1] + (row + center - py[0]) * (uv[2][1] - uv[0][1]) / (py[2] - py[0]);
                tex = sampler->sample(u, v);
            }
            u32 pixel = 0;
            float alpha_value = 0.f;
            for (unsigned c = 0; c < 4; ++c) {
                const float v = vertex[0][3 + c] + (col + center - px[0]) * gradient_x[c] +
                                (row + center - py[0]) * gradient_y[c];
                if (c == 3)
                    alpha_value = v * tex[c];
                pixel |= u32(std::nearbyint(std::clamp(v * tex[c], 0.f, 1.f) * 255)) << (8 * c);
            }
            if (control.alpha_test_enable && alpha_value < reg_float(Register::RB_ALPHA_REF))
                continue;
            for (unsigned j = 0; j < sy; ++j)
                for (unsigned i = 0; i < sx; ++i) {
                    u32 &sample = edram_sample(target.color_base, tiles, col * sx + i, row * sy + j, false);
                    u32 combined = pixel;
                    if (blend != 0x10001) {
                        combined = 0;
                        const unsigned alpha = pixel >> 24;
                        const unsigned dest_weight = blend == 0x01060106 ? 255 : 255 - alpha;
                        for (unsigned c = 0; c < 4; ++c) {
                            const unsigned src = (pixel >> (c * 8)) & 255, dst = (sample >> (c * 8)) & 255;
                            combined |= std::min(255u, (src * alpha + dst * dest_weight + 127) / 255)
                                        << (c * 8);
                        }
                    }
                    sample = (sample & ~mask) | (combined & mask);
                    if (depth.z_write_enable) {
                        u32 &ds =
                            edram_sample(depth_target.depth_base, tiles, col * sx + i, row * sy + j, true);
                        ds = depth_word | (ds & (255u & ~stencil.stencilwritemask)) |
                             (stencil.stencilref & stencil.stencilwritemask);
                    }
                }
        }
    }
    static unsigned count;
    if (++count <= 4)
        trace("OTOMEDIUS COLOR RECT %d,%d..%d,%d", x.first, y.first, x.second, y.second);
    return true;
}

bool draw_indexed_sprites(u32 address, u32 count, rex::xenos::IndexFormat format,
                          rex::xenos::reg::VGT_DMA_SIZE dma, const TextureSampler& sampler) {
    using namespace rex::xenos;
    const bool wide = format == IndexFormat::kInt32;
    if (count % 6 || count > dma.num_words) {
        trace("OTOMEDIUS INDEX count=%u dma=%08x",count,dma.value);
        return false;
    }
    const u8* indices = gpu_memory(address & ~3u,count*(wide ? 4 : 2));
    if (!indices) return false;
    for (unsigned i=0; i<count; i+=6) {
        u32 vertices[6];
        for (unsigned j=0; j<6; ++j) {
            const unsigned offset = (i+j)*(wide ? 4 : 2);
            u32 raw;
            std::memcpy(&raw,indices+(offset & ~3u),4);
            const u32 value = GPUSwap(raw,dma.swap_mode);
            vertices[j] = wide ? value : (value >> (8*(offset & 2))) & 65535;
        }
        const u32 base = *std::min_element(vertices,vertices+6);
        unsigned masks[2]{};
        for (unsigned j=0; j<6; ++j) {
            const u32 v = vertices[j]-base;
            if (v >= 4) {
                trace("OTOMEDIUS INDEX group=%u values=%u,%u,%u,%u,%u,%u",i,vertices[0],vertices[1],vertices[2],vertices[3],vertices[4],vertices[5]);
                return false;
            }
            masks[j/3] |= 1u<<v;
        }
        const unsigned shared = masks[0]&masks[1];
        if (std::popcount(masks[0]) != 3 || std::popcount(masks[1]) != 3 ||
            (shared != 6 && shared != 9) || !draw_solid_rect(false,&sampler,base)) {
            trace("OTOMEDIUS INDEX base=%u masks=%x,%x",base,masks[0],masks[1]);
            return false;
        }
    }
    return true;
}
