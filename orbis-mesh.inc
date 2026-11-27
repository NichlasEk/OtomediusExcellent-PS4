#include "orbis-mesh-raster.inc"

// A command processor executes one draw at a time. Bind each active fetch slot
// on its first use, so untaken shader branches need no texture descriptor.
struct MeshTextures {
    TextureSampler slots[32]{};
    u32 bound{};
};
static MeshTextures mesh_textures;
void read_mesh_texture(const rex::xenos::ucode::TextureFetchInstruction &instr, const float *source,
                       float *out) {
    using namespace rex::xenos;
    const unsigned slot = instr.GetFetchConstantIndex();
    auto &sampler = mesh_textures.slots[slot];
    if (!(mesh_textures.bound & (1u << slot))) {
        const bool stage_texture = xenos_shaders[1].hash == 0xea58fc1478f6e859ull;
        if (!sampler.bind(slot, stage_texture))
            stop("unsupported mesh texture descriptor");
        if (stage_texture && slot == 0) sampler.prepare();
        mesh_textures.bound |= 1u << slot;
    }
    if (instr.GetOpcode() != ucode::FetchOpcode::kTextureFetch)
        stop("unsupported mesh texture instruction");
    if (!sampler.bytes)
        return;
    if (instr.GetDimension() != FetchOpDimension::k2D || instr.HasRegisterGradients() ||
        instr.IsRegisterLODUsed() ||
        (instr.HasMagFilter() && instr.GetMagFilter() != sampler.fetch.mag_filter) ||
        (instr.HasMinFilter() && instr.GetMinFilter() != sampler.fetch.min_filter))
        stop("unsupported mesh sampler state");
    const unsigned swizzle = instr.GetSrcSwizzle();
    float u = source[swizzle & 3], v = source[(swizzle >> 2) & 3];
    if (instr.HasUnnormalizedCoordinates()) {
        u /= sampler.width;
        v /= sampler.height;
    }
    const auto pixel =
        sampler.sample(u + instr.GetOffsetX() / sampler.width, v + instr.GetOffsetY() / sampler.height);
    std::memcpy(out, &pixel, sizeof(pixel));
}

// The stage diffuse shader uses the first two interpolators, samples texture 0,
// and modulates the two color targets with separate draw constants.
struct StageDiffusePixel {
    static constexpr unsigned varying_count = 2;
    float input[8]{};
    MeshColors* colors{};
    Sample4 tint{};
    float light{}, opacity{};
    rex::xenos::ucode::TextureFetchInstruction fetch{};

    explicit StageDiffusePixel(const u32* program) {
        std::memcpy(&fetch, program + 6, sizeof(fetch));
        const auto range = xenos_reg<rex::xenos::reg::SQ_PS_CONST>();
        const auto constant = [&](unsigned i) {
            Sample4 value{};
            if (i <= range.size && range.base + i < 512)
                std::memcpy(&value, xenos_registers + unsigned(rex::xenos::Register::SHADER_CONSTANT_000_X) +
                            4 * (range.base + i), sizeof(value));
            return value;
        };
        tint = constant(0);
        light = constant(1)[0];
        opacity = constant(255)[0] - constant(2)[0];
    }
    float* GetTempRegisters() { return input; }
    void SetExportSink(MeshColors* output) { colors = output; }
    void Execute() {
        Sample4 texel{}, vertex_color;
        read_mesh_texture(fetch, input, reinterpret_cast<float*>(&texel));
        std::memcpy(&vertex_color, input + 4, sizeof(vertex_color));
        const Sample4 shaded = texel * tint;
        const Sample4 diffuse = shaded * vertex_color;
        const Sample4 primary = diffuse * opacity;
        const Sample4 secondary = diffuse * ((shaded[3] * light) * vertex_color[3]);
        std::memcpy(colors->rgba[0], &primary, sizeof(primary));
        std::memcpy(colors->rgba[1], &secondary, sizeof(secondary));
    }
};

bool draw_mesh(u32 address, u32 count, rex::xenos::IndexFormat format, rex::xenos::reg::VGT_DMA_SIZE dma,
               unsigned& visible) {
    using namespace rex::xenos;
    const unsigned width = format == IndexFormat::kInt32 ? 4 : 2;
    if (!count || count % 3 || count > dma.num_words)
        return false;
    const unsigned bytes = ((address & 3) + count * width + 3) & ~3u;
    const auto *indices = gpu_memory(address & ~3u, bytes);
    if (!indices)
        return false;
    static u32 program[65536];
    for (u32 w = 0; w < xenos_shaders[0].words; ++w)
        program[w] = read_word(xenos_shaders[0].code + 4 * w);
    rex::gpu::ShaderInterpreter vs(register_file,
                                   [](u32 a, u32 n) -> const u8 * { return gpu_memory(a, n); });
    vs.SetShader(ShaderType::kVertex, program);
    const auto clip = xenos_reg<reg::PA_CL_CLIP_CNTL>();
    mesh_textures = {};
    static u32 pixel_program[65536];
    for (u32 w = 0; w < xenos_shaders[1].words; ++w)
        pixel_program[w] = read_word(xenos_shaders[1].code + w * 4);
    rex::gpu::ShaderInterpreter ps(register_file,
                                   [](u32 a, u32 n) -> const u8 * { return gpu_memory(a, n); });
    ps.SetShader(ShaderType::kPixel, pixel_program);
    const bool stage_diffuse = xenos_shaders[1].hash == 0xea58fc1478f6e859ull;
    StageDiffusePixel stage_pixel(pixel_program);
    ps.SetTextureRead(read_mesh_texture);
    vs.SetTextureRead(read_mesh_texture);

    for (unsigned i = 0; i < count; i += 3) {
        MeshVertex triangle[3];
        unsigned outside = 63;
        for (unsigned corner = 0; corner < 3; ++corner) {
            const unsigned offset = (address & 3) + (i + corner) * width;
            u32 raw;
            std::memcpy(&raw, indices + (offset & ~3u), 4);
            u32 id = GPUSwap(raw, dma.swap_mode);
            if (width == 2)
                id = (id >> (8 * (offset & 2))) & 65535;
            auto &vertex = triangle[corner];
            vs.SetExportSink(&vertex);
            std::fill_n(vs.GetTempRegisters(), kMaxShaderTempRegisters * 4, 0.f);
            vs.GetTempRegisters()[0] =
                float((id + xenos_registers[unsigned(Register::VGT_INDX_OFFSET)]) & 0xffffff);
            vs.Execute();
            const auto &p = vertex.position;
            for (float c : p)
                if (!std::isfinite(c))
                    return false;
            unsigned flags =
                (p[0] < -p[3]) | ((p[0] > p[3]) << 1) | ((p[1] < -p[3]) << 2) | ((p[1] > p[3]) << 3);
            if (!clip.clip_disable)
                flags |= ((p[2] < (clip.dx_clip_space_def ? 0.f : -p[3])) << 4) | ((p[2] > p[3]) << 5);
            outside &= flags;
        }
        if (!outside) {
            if (!(stage_diffuse ? raster_mesh_triangle(triangle, stage_pixel) : raster_mesh_triangle(triangle, ps)))
                return false;
            ++visible;
        }
    }
    static unsigned draws;
    if (++draws <= 3)
        trace("OTOMEDIUS MESH vertices=%u triangles=%u potentially_visible=%u", count, count / 3, visible);
    return true;
}

bool draw_indexed_material(u32 address, u32 count, rex::xenos::IndexFormat format,
                           rex::xenos::reg::VGT_DMA_SIZE dma) {
    struct Material { u64 vertex, pixel; bool logged; };
    static Material materials[] = {
        {0x9ad1b357a2eba08full, 0xfae4b99e277848deull, false},
        {0x2f27433c74ff92aaull, 0x39f9d06bc798d164ull, false},
        {0x8a1c9e502f5da0e5ull, 0x7e5b32412ea3cd1bull, false},
        {0x1639c29e6440a3d3ull, 0xfb09318d7970ff0eull, false},
        {0x50f856c61cce2fc8ull, 0xea58fc1478f6e859ull, false},
    };
    for (auto& material : materials) {
        if (material.vertex != xenos_shaders[0].hash || material.pixel != xenos_shaders[1].hash) continue;
        unsigned visible = 0;
        if (!draw_mesh(address, count, format, dma, visible)) return false;
        if (!material.logged) {
            trace("OTOMEDIUS STAGE MESH vs=%016llx ps=%016llx indices=%u triangles=%u potentially_visible=%u textures=%08x",
                  static_cast<unsigned long long>(material.vertex), static_cast<unsigned long long>(material.pixel),
                  count, count / 3, visible, mesh_textures.bound);
            material.logged = true;
        }
        return true;
    }
    return false;
}
