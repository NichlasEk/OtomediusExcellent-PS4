#include <rex/xenos/register.h>
#include <cmath>
#include <cassert>
#include <cstdio>
#if defined(__SSSE3__)
#include <array>
#include <tmmintrin.h>
#endif
using namespace rex::xenos;
u32 xenos_registers[RegisterFile::kRegisterCount]{};
u8 memory[200000]{};
u8 *gpu_memory(u32 addr, u32 bytes) { return u64(addr) + bytes <= sizeof(memory) ? memory + addr : nullptr; }
void stop(const char *s) {
    puts(s);
    abort();
}
void trace(const char *, ...) {}
#include "orbis-texture-layout.inc"
#include "orbis-edram.inc"
#include "orbis-texture.inc"
#include "orbis-solid-rect.inc"
int main() {
    auto set = [](Register name, u32 val) { xenos_registers[static_cast<u32>(name)] = val; };
    set(Register::RB_COPY_CONTROL, 0x00100300);
    set(Register::RB_COPY_DEST_INFO, 0x01000300);
    set(Register::RB_COPY_DEST_PITCH, 0x00200060);
    set(Register::RB_COPY_DEST_BASE, 0x4000);
    set(Register::RB_SURFACE_INFO, 96);
    set(Register::RB_DEPTH_INFO, 128);
    set(Register::RB_COLOR_CLEAR, 0x12345678);
    set(Register::RB_DEPTH_CLEAR, 0x98765432);
    set(Register::PA_SC_WINDOW_SCISSOR_BR, 0x00200060);
    set(Register::PA_SC_SCREEN_SCISSOR_BR, 0x20002000);
    VertexFetch f{};
    f.type = FetchConstantType::kVertex;
    f.size = 6;
    f.address = 16;
    memcpy(xenos_registers + static_cast<u32>(Register::SHADER_CONSTANT_FETCH_00_0), &f, sizeof(f));
    float verts[]{7.5f, 7.5f, 87.5f, 7.5f, 87.5f, 23.5f};
    memcpy(memory + 64, verts, sizeof(verts));
    for (unsigned y = 8; y < 24; y++)
        for (unsigned x = 8; x < 88; x++)
            edram_sample(0, 2, x, y, false) = 0xaa110000 | x;
    assert(resolve_color_surface());
    for (unsigned y = 0; y < 32; y++)
        for (unsigned x = 0; x < 96; x++) {
            u32 value;
            memcpy(&value, memory + 0x4000 + scanout_tile_offset(x, y, 96), 4);
            bool inside = x >= 8 && x < 88 && y >= 8 && y < 24;
            assert(value == (inside ? (0xaa000011 | (x << 16)) : 0));
            assert(edram_sample(0, 2, x, y, false) == (inside ? 0x12345678u : 0));
            assert(edram_sample(128, 2, x, y, true) == (inside ? 0x98765432u : 0));
        }
    puts("EDRAM copy, channel swap, clipping, color and depth clears passed");

    set(Register::RB_BLENDCONTROL0, 0x10001);
    set(Register::RB_COLOR_MASK, 15);
    set(Register::RB_COLOR_INFO, 20);
    VertexFetch color{};
    color.type = FetchConstantType::kVertex;
    color.size = 21;
    color.address = 128;
    memcpy(xenos_registers + static_cast<u32>(Register::SHADER_CONSTANT_FETCH_00_0), &color, sizeof(color));
    float tri[3][7] = {{6, 7, 0, 1, 0.5f, 0, 1}, {16, 7, 0, 1, 0.5f, 0, 1}, {6, 20, 0, 1, 0.5f, 0, 1}};
    memcpy(memory + 512, tri, sizeof(tri));
    assert(draw_solid_rect());
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 40; x++)
            assert(edram_sample(20, 2, x, y, false) ==
                   (x >= 6 && x < 16 && y >= 7 && y < 20 ? 0xff0080ffu : 0));
    tri[1][3] = 0;
    tri[2][4] = 1;
    memcpy(memory + 512, tri, sizeof(tri));
    assert(draw_solid_rect());
    assert((edram_sample(20, 2, 11, 7, false) & 255) == 128);
    assert(((edram_sample(20, 2, 6, 19, false) >> 8) & 255) > 230);
    set(Register::RB_DEPTH_INFO, 128);
    set(Register::RB_DEPTHCONTROL, 0x8777);
    set(Register::RB_STENCILREFMASK, 0x00ff003c);
    set(Register::RB_SURFACE_INFO, 0x20000 | 96);
    set(Register::RB_MODECONTROL, 5);
    tri[0][2] = tri[1][2] = tri[2][2] = 1;
    memcpy(memory + 512, tri, sizeof(tri));
    assert(draw_solid_rect());
    for (int j = 0; j < 2; j++)
        for (int i = 0; i < 2; i++)
            assert(edram_sample(128, 3, 12 + i, 14 + j, true) == 0xffffff3c);
    set(Register::RB_SURFACE_INFO, 96);
    set(Register::RB_COPY_CONTROL, 4);
    set(Register::RB_COPY_DEST_INFO, 0x4302);
    f.size = 6;
    memcpy(xenos_registers + static_cast<u32>(Register::SHADER_CONSTANT_FETCH_00_0), &f, sizeof(f));
    edram_sample(128, 2, 8, 9, true) = 0xabcdef12;
    assert(resolve_color_surface());
    u32 depth;
    memcpy(&depth, memory + 0x4000 + scanout_tile_offset(8, 9, 96), 4);
    assert(depth == 0x12efcdab);
    puts("color interpolation, four-sample depth/stencil writes and tiled depth copy passed");

    set(Register::RB_MODECONTROL, 4);
    set(Register::RB_DEPTHCONTROL, 0);
    TextureFetch texture{};
    texture.type = FetchConstantType::kTexture;
    texture.format = TextureFormat::k_8_8_8_8;
    texture.base_address = 8;
    texture.pitch = 1;
    texture.size_2d.width = 1;
    texture.size_2d.height = 1;
    texture.swizzle = REXGPU_SWIZZLE_RGBA;
    texture.clamp_x = texture.clamp_y = ClampMode::kClampToEdge;
    texture.mag_filter = texture.min_filter = TextureFilter::kLinear;
    memcpy(xenos_registers + static_cast<u32>(Register::SHADER_CONSTANT_FETCH_00_0), &texture,
           sizeof(texture));
    u32 texels[2] = {0xff0000ff, 0xff00ff00};
    memcpy(memory + 32768, texels, 8);
    memcpy(memory + 32768 + 128, texels, 8);
    TextureSampler sampler;
    assert(sampler.bind(0));
    Sample4 mix = sampler.sample(0.5f, 0.5f);
    assert(mix[0] == 0.5f && mix[1] == 0.5f && mix[2] == 0 && mix[3] == 1);
    TextureSampler wrapped = sampler;
    wrapped.fetch.clamp_x = ClampMode::kRepeat;
    for (bool cached : {false,true}) {
        if (cached) wrapped.prepare();
        auto seam=wrapped.sample(-1.f,.5f);
        assert(seam[0]==.5f && seam[1]==.5f);
        auto repeated=wrapped.sample(1.25f,.5f);
        assert(repeated[0]==1.f && repeated[1]==0.f);
    }
    color.size = 28;
    memcpy(xenos_registers + static_cast<u32>(Register::SHADER_CONSTANT_FETCH_31_4), &color, sizeof(color));
    float sprite[4][7] = {
        {0, 0, 0, 1, 0, 0, 0}, {8, 0, 0, 1, 0, 1, 0}, {0, 8, 0, 1, 0, 0, 1}, {8, 8, 0, 1, 0, 1, 1}};
    for (auto &v : sprite)
        v[4] = std::bit_cast<float>(0xffffffffu);
    memcpy(memory + 512, sprite, sizeof(sprite));
    assert(draw_solid_rect(false, &sampler));
    assert(edram_sample(20, 2, 0, 3, false) == 0xff0000ff && edram_sample(20, 2, 7, 3, false) == 0xff00ff00);
    // The scene resolve supplies UV and position only. The unused color word can be zero.
    for (auto &v : sprite) v[4] = 0;
    memcpy(memory + 512, sprite, sizeof(sprite));
    auto resolved = texture;
    resolved.type = FetchConstantType::kInvalidTexture;
    auto* descriptor = xenos_registers + unsigned(Register::SHADER_CONSTANT_FETCH_00_0);
    memcpy(descriptor, &resolved, sizeof(resolved));
    TextureSampler unbound, scene;
    assert(unbound.bind(0) && !unbound.bytes);
    assert(scene.bind(0, true) && scene.bytes);
    edram_sample(20,2,7,3,false) = 0;
    assert(draw_solid_rect(false, &scene, 0, false));
    assert(edram_sample(20,2,7,3,false) == 0xff00ff00);
    // Exercise the aligned one-to-one transfer with the title's byte and channel order.
    resolved.base_address = 10;
    resolved.tiled = 1;
    resolved.endianness = Endian::k8in32;
    resolved.swizzle = REXGPU_SWIZZLE(B,G,R,A);
    resolved.size_2d.width = resolved.size_2d.height = 7;
    memcpy(descriptor, &resolved, sizeof(resolved));
    TextureSampler tiled_scene;
    assert(tiled_scene.bind(0,true));
    const float half_offset = xenos_reg<reg::PA_SU_VTX_CNTL>().pix_center == PixelCenter::kD3DZero ? 0.0625f : 0.f;
    for (auto &v : sprite) { v[5] += half_offset; v[6] += half_offset; }
    memcpy(memory+512,sprite,sizeof(sprite));
    for (unsigned y=0; y<8; ++y)
        for (unsigned x=0; x<8; ++x) {
            const u32 raw = 0x7a000034 | (x << 8) | (y << 16);
            memcpy(memory+(resolved.base_address << 12)+scanout_tile_offset(x,y,32), &raw, 4);
        }
    assert(draw_solid_rect(false,&tiled_scene,0,false));
    for (unsigned y=0; y<8; ++y)
        for (unsigned x=0; x<8; ++x)
            assert(edram_sample(20,2,x,y,false) == (0x347a0000 | (y << 8) | x));
    for (auto &v : sprite) { v[5] -= half_offset; v[6] -= half_offset; }
    resolved.base_address = 0;
    memcpy(descriptor, &resolved, sizeof(resolved));
    TextureSampler empty;
    assert(empty.bind(0, true) && !empty.bytes);
    memcpy(descriptor, &texture, sizeof(texture));
    for (auto &v : sprite) v[4] = std::bit_cast<float>(UINT32_MAX);
    float batch[8][7];
    std::memcpy(batch,sprite,sizeof(sprite));
    std::memcpy(batch+4,sprite,sizeof(sprite));
    for (unsigned i=4; i<8; ++i) batch[i][0] += 8;
    std::memcpy(memory+512,batch,sizeof(batch));
    color.size = 56;
    std::memcpy(xenos_registers+unsigned(Register::SHADER_CONSTANT_FETCH_31_4),&color,sizeof(color));
    for (bool wide : {false,true}) {
        const u32 ids[]{0,1,2,2,1,3,4,5,6,6,5,7};
        for (unsigned i=0;i<12;++i) {
            if (wide) { const u32 v=__builtin_bswap32(ids[i]); std::memcpy(memory+2048+4*i,&v,4); }
            else { const u16 v=__builtin_bswap16(u16(ids[i])); std::memcpy(memory+2048+2*i,&v,2); }
        }
        reg::VGT_DMA_SIZE dma{};
        dma.num_words = 12;
        dma.swap_mode = wide ? Endian::k8in32 : Endian::k8in16;
        edram_sample(20,2,15,3,false) = 0;
        assert(draw_indexed_sprites(2048,12,wide ? IndexFormat::kInt32 : IndexFormat::kInt16,dma,sampler));
        assert(edram_sample(20,2,15,3,false) == 0xff00ff00);
    }
    puts("bilinear sampling, vertex color and textured rectangle passed");

    texture.format = TextureFormat::k_DXT1;
    texture.tiled = 1;
    texture.packed_mips = 1;
    texture.size_2d.width = texture.size_2d.height = 7;
    texture.mag_filter = texture.min_filter = TextureFilter::kPoint;
    texture.endianness = Endian::k8in16;
    auto bind_format = [&] {
        memcpy(xenos_registers + static_cast<u32>(Register::SHADER_CONSTANT_FETCH_00_0), &texture,
               sizeof(texture));
        TextureSampler result;
        assert(result.bind(0));
        return result;
    };
    auto bc = bind_format();
    auto put = [&](unsigned n, u32 value) {
        const unsigned addr = 32768 + scanout_tile_offset(4, 0, 32, bc.log_bytes) + n * 4;
        value = GPUSwap(value, texture.endianness);
        memcpy(memory + addr, &value, 4);
    };
    put(0, 0x001ff800);
    put(1, 0xe4);
    assert(bc.texel(0, 0)[0] == 1 && bc.texel(1, 0)[2] == 1);
    assert(std::fabs(bc.texel(2, 0)[0] - 2.f / 3.f) < 0.00001f);
    texture.format = TextureFormat::k_DXT4_5;
    bc = bind_format();
    put(0, 0x0007ff00);
    put(1, 0);
    put(2, 0x001ff800);
    put(3, 0);
    assert(bc.texel(0, 0)[3] == 1 && bc.texel(1, 0)[3] == 0);
    // The wide BC3 upload must match the old pair filter, including 565 bit replication.
    put(0, 0x75319e42);
    put(1, 0x17ab642d);
    put(2, 0x9abc2345);
    put(3, 0xe44e1bb1);
    u32 half_width[32]{};
    bc.decode_rgba8_rows<true>(half_width, 0, 2);
    for (unsigned y = 0; y < 8; ++y) {
        for (unsigned x = 0; x < 4; ++x) {
            const auto average = (bc.texel(2 * x, y) + bc.texel(2 * x + 1, y)) * 0.5f;
            u32 expected = 0;
            for (unsigned c = 0; c < 4; ++c)
                expected |= u32(average[c] * 255.f + 0.5f) << (c * 8);
            assert(half_width[y * 4 + x] == expected);
        }
    }
    texture.format = TextureFormat::k_DXT2_3;
    bc = bind_format();
    put(0, 0x0f);
    put(1, 0);
    put(2, 0x001ff800);
    put(3, 0);
    assert(bc.texel(0, 0)[3] == 1 && bc.texel(1, 0)[3] == 0);
    bc.prepare();
    assert(bc.decoded && bc.texel(0,0)[3] == 1);
    put(0,0xf0);
    bc.prepare();
    assert(bc.texel(0,0)[3] == 0 && bc.texel(1,0)[3] == 1);
    texture.format = TextureFormat::k_CTX1;
    bc = bind_format();
    put(0, 0x0030ff90); // g0=0x90, r0=0xff, g1=0x30, r1=0x00
    put(1, 0xe4);       // selectors 0, 1, 2, 3 across first row
    assert(std::fabs(bc.texel(0, 0)[0] - 1.f) < 0.00001f &&
           std::fabs(bc.texel(0, 0)[1] - 0x90 / 255.f) < 0.00001f);
    assert(std::fabs(bc.texel(1, 0)[0] - 0.f) < 0.00001f &&
           std::fabs(bc.texel(1, 0)[1] - 0x30 / 255.f) < 0.00001f);
    assert(std::fabs(bc.texel(2, 0)[0] - 170 / 255.f) < 0.00001f &&
           std::fabs(bc.texel(2, 0)[1] - 0x70 / 255.f) < 0.00001f);
    assert(std::fabs(bc.texel(3, 0)[0] - 85 / 255.f) < 0.00001f &&
           std::fabs(bc.texel(3, 0)[1] - 0x50 / 255.f) < 0.00001f);
    puts("packed tiled BC1, BC2, BC3, CTX1 and texture cache invalidation passed");

    texture.format = TextureFormat::k_8;
    texture.packed_mips = 0;
    texture.size_2d.width = texture.size_2d.height = 31;
    texture.swizzle = 0;
    texture.endianness = Endian::k8in32;
    auto plane = bind_format();
    for (unsigned y = 0; y < 32; ++y)
        for (unsigned x = 0; x < 32; ++x)
            memory[32768 + (scanout_tile_offset(x,y,32,0) ^ 3)] = static_cast<u8>(x + 2*y);
    for (unsigned y = 0; y < 32; ++y)
        for (unsigned x = 0; x < 32; ++x)
            assert(std::fabs(plane.texel(x,y)[0] - float(x+2*y)/255.f) < 0.00001f);
    puts("tiled eight-bit video plane and byte order passed");

    texture.tiled = 0;
    texture.endianness = Endian::kNone;
    for (unsigned i = 0; i < 3; ++i) {
        texture.base_address = 8 + i;
        std::memset(memory + ((8+i)<<12), i == 0 ? 128 : i == 1 ? 32 : 64, 1024);
        std::memcpy(xenos_registers + unsigned(Register::SHADER_CONSTANT_FETCH_00_0) + i*6,
                    &texture, sizeof(texture));
    }
    float matrix[3][4]{{0,0,0,0}, {1,1,1,0}, {-1,-1,0,0}};
    std::memcpy(xenos_registers + unsigned(Register::SHADER_CONSTANT_000_X) + 253*4, matrix, sizeof(matrix));
    float triangles[6][5]{{0,0,0,0,0},{8,0,0,1,0},{0,8,0,0,1},
                          {0,8,0,0,1},{8,0,0,1,0},{8,8,0,1,1}};
    std::memcpy(memory + 512,triangles,sizeof(triangles));
    color.size = 30;
    std::memcpy(xenos_registers + unsigned(Register::SHADER_CONSTANT_FETCH_31_4),&color,sizeof(color));
    MovieSampler movie;
    assert(movie.bind() && draw_solid_rect(false,&movie));
    assert(edram_sample(20,2,3,3,false) == 0xffa020c0);
    texture.mag_filter = texture.min_filter = TextureFilter::kLinear;
    for (unsigned i=0; i<3; ++i) {
        texture.base_address = 8+i;
        for (unsigned xy=0; xy<1024; ++xy) memory[((8+i)<<12)+xy] = u8(xy*7+i);
        std::memcpy(xenos_registers+unsigned(Register::SHADER_CONSTANT_FETCH_00_0)+i*6,
                    &texture,sizeof(texture));
    }
    MovieSampler fast;
    assert(fast.bind() && fast.linear_planes);
    auto reference = fast;
    reference.linear_planes = false;
    for (float s : {0.f,.07f,.45f,1.f})
        for (float t : {0.f,.33f,.87f,1.f})
            for (unsigned c=0; c<4; ++c)
                assert(std::fabs(fast.sample(s,t)[c]-reference.sample(s,t)[c]) < .00001f);
    puts("three-plane movie shader, bilinear filtering and six-vertex draw passed");
}
