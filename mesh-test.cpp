#include "gpu/xenos/pipeline/shader/interpreter.h"
#include <cassert>
#include <cmath>
#include <cstdio>
using namespace rex::xenos;
u32 xenos_registers[RegisterFile::kRegisterCount]{};
template <class T> T xenos_reg() { return std::bit_cast<T>(xenos_registers[unsigned(T::kRegisterIndex)]); }
u32 tiles[4][8][8]{};
u32 &edram_sample(u32 base, u32 pitch, u32 x, u32 y, bool depth) {
    assert(pitch == 1 && x < 8 && y < 8 && base < 4 && depth == (base == 2));
    return tiles[base][y][x];
}
#include "orbis-mesh-raster.inc"
struct TestPixelShader {
    MeshColors *outputs{};
    float registers[64 * 4]{};
    unsigned invocations{};
    void SetExportSink(MeshColors *out) { outputs = out; }
    float *GetTempRegisters() { return registers; }
    void Execute() {
        ++invocations;
        float primary[]{registers[0], 0, 0, 1}, secondary[]{0, 1, 0, 1};
        outputs->Export(ucode::ExportRegister::kPSColor0, primary, 15);
        outputs->Export(ucode::ExportRegister::kPSColor1, secondary, 15);
    }
};
int main() {
    auto set = [](Register r, u32 v) { xenos_registers[unsigned(r)] = v; };
    set(Register::RB_SURFACE_INFO, 8);
    set(Register::RB_COLOR1_INFO, 1);
    set(Register::RB_DEPTH_INFO, 2);
    set(Register::RB_DEPTHCONTROL, 0x66);
    set(Register::RB_COLOR_MASK, 255);
    set(Register::RB_BLENDCONTROL0, 0x10001);
    set(Register::RB_BLENDCONTROL1, 0x10001);
    set(Register::PA_SC_SCREEN_SCISSOR_BR, 8 | (8 << 16));
    set(Register::PA_SC_WINDOW_SCISSOR_BR, 8 | (8 << 16));
    set(Register::PA_CL_VTE_CNTL, 0x43f);
    for (Register r :
         {Register::PA_CL_VPORT_XSCALE, Register::PA_CL_VPORT_YSCALE, Register::PA_CL_VPORT_ZSCALE})
        set(r, std::bit_cast<u32>(1.f));
    MeshVertex v[3];
    for (auto &p : v) {
        p.position[2] = 0.5f;
        p.position[3] = 1;
    }
    v[1].position[0] = 6;
    v[1].varyings[0][0] = 1;
    v[2].position[1] = 6;
    TestPixelShader ps;
    assert(raster_mesh_triangle(v, ps) && ps.invocations > 0);
    assert(tiles[0][2][2] == 0xff000055 && tiles[1][2][2] == 0xff00ff00);
    assert(tiles[2][2][2] == 0x80000000 && tiles[0][7][7] == 0);
    const unsigned first = ps.invocations;
    for (auto &p : v)
        p.position[2] = .25f;
    assert(raster_mesh_triangle(v, ps) && ps.invocations == first);
    set(Register::RB_DEPTHCONTROL, 0);
    const unsigned before_square = ps.invocations;
    assert(raster_mesh_triangle(v, ps));
    v[0].position[0] = v[0].position[1] = 6;
    assert(raster_mesh_triangle(v, ps));
    assert(ps.invocations - before_square == 36);
    // Same projected coverage, with one corner twice as far from the eye.
    v[0].position[0] = v[0].position[1] = 0;
    v[1].position[0] = 12;
    v[1].position[3] = 2;
    assert(raster_mesh_triangle(v, ps));
    assert(tiles[0][2][2] == 0xff000033);
    puts("triangle coverage, interpolated color, two render targets and reverse depth passed");
}
