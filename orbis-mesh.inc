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
        if (!sampler.bind(slot))
            stop("unsupported mesh texture descriptor");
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

bool draw_mesh(u32 address, u32 count, rex::xenos::IndexFormat format, rex::xenos::reg::VGT_DMA_SIZE dma) {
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
    ps.SetTextureRead(read_mesh_texture);
    vs.SetTextureRead(read_mesh_texture);
    unsigned visible = 0;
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
            if (!raster_mesh_triangle(triangle, ps))
                return false;
            ++visible;
        }
    }
    static bool stage_draw_logged = false;
    if (!stage_draw_logged && xenos_shaders[1].hash == 0xfb09318d7970ff0eull) {
        trace("OTOMEDIUS STAGE MESH indices=%u triangles=%u potentially_visible=%u textures=%08x",
              count, count / 3, visible, mesh_textures.bound);
        stage_draw_logged = true;
    }
    static unsigned draws;
    if (++draws <= 3)
        trace("OTOMEDIUS MESH vertices=%u triangles=%u potentially_visible=%u", count, count / 3, visible);
    return true;
}
