#pragma once
#include <cstdint>
struct PPCRegister { uint64_t u64; };
struct PPCVRegister { uint64_t u64[2]; };
struct PPCCRRegister { uint32_t u32; };
struct PPCXERRegister { uint32_t u32; };
struct PPCFPSCRRegister { uint32_t u32; };
struct PPCContext {};
