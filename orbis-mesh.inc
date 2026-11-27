#include "orbis-mesh-raster.inc"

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
    // b128..b131 guard all texture fetches in this material's pixel shader.
    if (xenos_registers[unsigned(Register::SHADER_CONSTANT_BOOL_128_159)] & 15)
        return false;
    static u32 pixel_program[65536];
    for (u32 w = 0; w < xenos_shaders[1].words; ++w)
        pixel_program[w] = read_word(xenos_shaders[1].code + w * 4);
    rex::gpu::ShaderInterpreter ps(register_file,
                                   [](u32 a, u32 n) -> const u8 * { return gpu_memory(a, n); });
    ps.SetShader(ShaderType::kPixel, pixel_program);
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
    static unsigned draws;
    if (++draws <= 3)
        trace("OTOMEDIUS MESH vertices=%u triangles=%u potentially_visible=%u", count, count / 3, visible);
    return true;
}
