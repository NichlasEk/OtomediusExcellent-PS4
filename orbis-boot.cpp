#include "otomedius_excellent_pch.h"

#include <rex/apu/audio_driver.h>
#include <rex/kernel/types/io.h>
#include <rex/kernel/types/memory.h>
#include <rex/kernel/types/status.h>
#include <rex/kernel/types/thread.h>
#include <rex/kernel/xboxkrnl.h>
#include <rex/xam/input.h>
#include <rex/xenos/fetch.h>
#include <rex/xenos/format.h>
#include <rex/xenos/packet.h>
#include <rex/xenos/register.h>
#include <rex/xenos/ucode.h>
#include "gpu/xenos/pipeline/shader/interpreter.h"
#include <rex/math.h>
#include "ntstatus.inc"
#include <orbis/AudioOut.h>
#include <orbis/Pad.h>
#include <orbis/SystemService.h>
#include <orbis/UserService.h>
#include <orbis/VideoOut.h>
#include <orbis/libkernel.h>
#include <orbis/_types/errors.h>
#include <errno.h>
#include <emmintrin.h>
#if defined(__SSSE3__)
#include <array>
#include <tmmintrin.h>
#endif

// OpenOrbis libc's stub access() always returns 0, which tricks ps4gl/gl_bridge into
// enabling slow diagnostic policies (scalar packing, native_vertex_fetch, disabled
// descriptor/dispatch/packed caches) while also enabling fast policies (retained upload
// pages, gpu_packed_cache, extended texture cache). Expose only the fast policies!
extern "C" int access(const char* path, int) {
    if (!path) { errno = EINVAL; return -1; }
    if (std::strcmp(path, "/app0/client-frame-profile") == 0 ||
        std::strcmp(path, "/data/cordial-frame-times-only") == 0 ||
        std::strcmp(path, "/data/cordial-batch-policy-poll") == 0 ||
        std::strcmp(path, "/data/cordial-frame-pipeline") == 0 ||
        std::strcmp(path, "/data/cordial-defer-flip") == 0 ||
        std::strcmp(path, "/data/cordial-upload-pages-retain") == 0 ||
        std::strcmp(path, "/data/cordial-upload-pages-large") == 0 ||
        std::strcmp(path, "/data/cordial-gpu-packed-cache") == 0 ||
        std::strcmp(path, "/data/cordial-gpu-packed-recycle") == 0 ||
        std::strcmp(path, "/data/cordial-gpu-packed-fit") == 0 ||
        std::strcmp(path, "/data/cordial-gpu-packed-suffix") == 0 ||
        std::strcmp(path, "/data/cordial-index-range-cache") == 0 ||
        std::strcmp(path, "/data/cordial-texture-cache-extended") == 0 ||
        std::strcmp(path, "/data/cordial-pack-skip-prefix-zero") == 0 ||
        std::strcmp(path, "/data/cordial-profile-no-api-time") == 0)
        return 0;
    if (std::strncmp(path, "/data/cordial-", 14) == 0) {
        errno = ENOENT;
        return -1;
    }
    const int fd = sceKernelOpen(path, 0, 0);
    if (fd >= 0) {
        sceKernelClose(fd);
        return 0;
    }
    errno = ENOENT;
    return -1;
}
#include <algorithm>
#include <bit>
#include <cerrno>
#include <chrono>
#include <cstdarg>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <pthread.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>

REX_EXTERN(xstart);
extern "C" {
extern const u8 _binary_image_bin_start[], _binary_image_bin_end[];
extern const u8 _binary_header_bin_start[], _binary_header_bin_end[];
extern const u8 _binary_pcr_bin_start[], _binary_pcr_bin_end[];
extern const u8 _binary_loader_bin_start[], _binary_loader_bin_end[];
}

#ifdef OTOMEDIUS_GNM
static std::atomic<int> main_video_port{-1};
// The SDK header declares this export without its handle parameter.
extern "C" int wait_video_vblank(int port) asm("sceVideoOutWaitVblank");

extern "C" int __real_sceVideoOutOpen(OrbisUserServiceUserId, int, int, const void*);
extern "C" int __wrap_sceVideoOutOpen(OrbisUserServiceUserId user, int bus, int index, const void* param) {
    const int port = __real_sceVideoOutOpen(user, bus, index, param);
    if (port >= 0 && bus == ORBIS_VIDEO_OUT_BUS_MAIN) main_video_port.store(port);
    return port;
}

extern "C" int __real_sceVideoOutClose(int);
extern "C" int __wrap_sceVideoOutClose(int port) {
    int expected = port;
    main_video_port.compare_exchange_strong(expected, -1);
    return __real_sceVideoOutClose(port);
}
#endif

namespace {
constexpr u32 page = 0x4000;
constexpr u64 address_space_size = 1ull << 32;
constexpr u32 image_header = 0x30010000;
constexpr u32 loader_slot = 0x30008000;
constexpr u32 pcr_address = 0x30022000;
constexpr u32 main_thread_object = 0x30020010;
constexpr u32 stack_low = 0x7013c000;
constexpr u32 stack_high = 0x70180000;
constexpr u32 stack_entry = 0x7017fe60;
constexpr u32 heap_address = 0x40000000;
constexpr u32 heap_limit = 0x08000000;
constexpr u32 heap_granularity = 0x10000;
constexpr u32 physical_start = 0x01000000;
constexpr u32 physical_end = 0x1f000000;
constexpr u32 physical_small_window = 0xe0000000;
constexpr u32 physical_large_window = 0xa0000000;
constexpr u32 physical_small_bias = 0x1000;
constexpr u32 dispatch_size = (2 * (REX_CODE_SIZE + REX_THUNK_RESERVE_SIZE) + page - 1) & -page;
constexpr u32 tls_slots = 64;
constexpr u32 xam_module = 0x3000d000;
constexpr u32 video_calibration_lock = 0x3000d100;
constexpr u32 video_calibration_import = 0x82000558;
constexpr u32 xam_thunks = 0x88000000;
constexpr u32 named_object_root = 0xfffffffc;
constexpr u32 first_handle = 0xf8000038;
constexpr u32 event_objects = 0x30024000;
constexpr u32 event_stride = 0x10;
constexpr u32 worker_base = 0x71000000;
constexpr u32 worker_stride = 0x80000;
constexpr u32 worker_capacity = 32;
constexpr u32 worker_stack_size = 0x40000;
constexpr u32 worker_stack_offset = 2 * page;
constexpr u32 worker_stack_mapping = worker_stack_size + page;
constexpr u32 worker_pcr_offset = 0x1000;
constexpr u32 interrupt_base = 0x72000000;
constexpr u32 interrupt_stride = 0x20000;
constexpr u32 interrupt_stack = 0x10000;
constexpr u32 audio_base = 0x73000000;
constexpr u32 audio_stride = 0x20000;
constexpr u32 audio_stack = 0x10000;
constexpr u32 audio_clients_count = 4;
static_assert(worker_base + worker_capacity * worker_stride <= interrupt_base);

std::atomic<u64> guest_sleep_us{0};
std::atomic<u64> main_wait_us{0};
std::atomic<u64> main_sleep_us{0};
std::atomic<u64> main_cs_wait_us{0};
std::atomic<u64> main_mmio_calls{0};
std::atomic<u64> main_mmio_us{0};
std::atomic<u64> main_cs_calls{0};
std::atomic<u64> main_imp_calls{0};
struct MainImpSlot {
    const char* name;
    std::atomic<u32> count;
};
constexpr unsigned kMaxMainImpSlots = 96;
MainImpSlot main_imp_slots[kMaxMainImpSlots];
std::atomic<unsigned> main_imp_slot_count{0};
unsigned register_main_imp(const char* name) {
    const unsigned idx = main_imp_slot_count.fetch_add(1, std::memory_order_relaxed);
    if (idx < kMaxMainImpSlots) {
        main_imp_slots[idx].name = name;
        return idx + 1;
    }
    return kMaxMainImpSlots + 1;
}
u8* guest_base;
struct HeapRegion {
    u32 address;
    u32 size;
};
enum HeapPage : u8 { unmapped_page, committed_page, decommitted_page };
std::atomic<HeapPage> heap_pages[heap_limit / heap_granularity];
HeapRegion heap_regions[64];
std::atomic<unsigned> heap_count;

struct PhysicalRegion {
    u32 cpu;
    u32 gpu;
    u32 size;
    u32 protection;
};
enum PhysicalState : u8 { active_physical, retiring_physical, reusable_physical };
constexpr unsigned physical_capacity = (physical_end - physical_start) / page;
constexpr u32 physical_chunk_size = 0x100000;
constexpr unsigned physical_chunk_count = (physical_end - physical_start) / physical_chunk_size;
PhysicalRegion physical_regions[physical_capacity];
std::atomic<PhysicalState> physical_state[physical_capacity];
std::atomic<u16> physical_page_owner[physical_end / 4096];
std::atomic<bool> physical_chunk_mapped[physical_chunk_count];
u64 physical_bitmap[(physical_capacity + 63) / 64];
static_assert(physical_capacity < UINT16_MAX);
static_assert((physical_end - physical_start) % physical_chunk_size == 0);
std::atomic<unsigned> physical_count;
u32 display_record;
std::atomic<unsigned> completed;
std::atomic<unsigned> worker_count;
std::atomic<u32> interrupt_cpu_mask;
std::atomic<u32> audio_mapped;
u64 tls_allocated;
unsigned event_count;
std::atomic<bool> events_mapped;
unsigned xam_references;
u32 next_handle = first_handle;
u32 event_handle_table[page / event_stride];
pthread_mutex_t kernel_lock;
pthread_mutex_t xenos_lock;
pthread_cond_t kernel_changed;
pthread_cond_t xenos_ring_cond;
bool xenos_ring_waiting;
#ifdef OTOMEDIUS_GNM
// While active, the low bits hold accumulated duration minus entry time.
// Adding the current timestamp then includes the ongoing outermost call.
constexpr u64 branch_active = 1ull << 63;
constexpr u64 branch_mask = branch_active - 1;
static std::atomic<bool> branch_profile_enabled{};
static std::atomic<u64> branch_clock{};
// Only the guest main thread accesses the scope flag and sample countdowns.
static bool inside_object_traversal;
struct EffectProbe {
    u32 countdown = 1, random;
    // Upper word counts timed calls, lower word sums their microseconds per scene.
    std::atomic<u64> measured{};
};
static EffectProbe effect_probes[] = {{1, 11}, {1, 23}, {1, 37}, {1, 53}, {1, 71}};
struct BranchSample { u64 wall, active; };
static BranchSample sample_branch() {
    u64 state, wall;
    do {
        state = branch_clock.load(std::memory_order_acquire);
        wall = sceKernelGetProcessTime();
    } while (state != branch_clock.load(std::memory_order_acquire));
    return {wall, ((state & branch_mask) + ((state & branch_active) ? wall : 0)) & branch_mask};
}
// Doorbell measurements are protected by kernel_lock.
static u64 doorbell_branch;
bool measuring_empty_ring;
u64 ring_doorbell_us;
// Main-thread edge-triggered wake state for the two verified effect queues (12B and 32B).
struct PendingEffectWake { u32 lr, sp, handle; };
static PendingEffectWake pending_effect_wake{};
static u32 first_effect_handle = 0;
static u32 secondary_effect_lock = 0;
static u32 secondary_effect_handle = 0;
static u32 redundant_effect_event = 0;
static u32 deferred_effect_mask = 0;
static u32 deferred_effect_count[2] = {0, 0};
static void flush_deferred_effect_wakes();
static std::atomic<bool> g_ring_empty{false};
static std::atomic<const PPCContext*> g_main_ctx{nullptr};
static std::atomic<u32> g_main_host_phase{0};
constexpr unsigned kMaxSampledWorkers = 32;
static std::atomic<const PPCContext*> g_worker_ctx[kMaxSampledWorkers]{};
static std::atomic<bool> g_worker_waiting[kMaxSampledWorkers]{};
static thread_local int g_tls_worker_slot = -1;

struct MainPhaseScope {
    u32 prev;
    bool active;
    MainPhaseScope(bool is_main, u32 phase) : prev(0), active(is_main) {
        if (active) prev = g_main_host_phase.exchange(phase, std::memory_order_relaxed);
    }
    ~MainPhaseScope() {
        if (active) g_main_host_phase.store(prev, std::memory_order_relaxed);
    }
};

struct WorkerWaitScope {
    int slot;
    WorkerWaitScope() : slot(g_tls_worker_slot) {
        if (slot >= 0 && slot < int(kMaxSampledWorkers))
            g_worker_waiting[slot].store(true, std::memory_order_relaxed);
    }
    ~WorkerWaitScope() {
        if (slot >= 0 && slot < int(kMaxSampledWorkers))
            g_worker_waiting[slot].store(false, std::memory_order_relaxed);
    }
};
#endif
bool worker_checkpoint;

struct Worker {
    u32 address;
    u32 handle;
    u32 entry;
    u32 argument;
    u32 startup;
    u32 wait_handle;
    unsigned references;
    u32 priority;
    u8 cpu;
    u8 suspended;
    bool entered;
    bool finished;
    bool handle_closed;
    bool resumed_by_title;
    pthread_t host_thread;

    u32 object() const { return address + 0x10; }
    u32 pcr() const { return address + worker_pcr_offset; }
    u32 stack() const { return address + worker_stack_offset; }
    u32 tls() const { return stack() + worker_stack_size; }
};
Worker workers[worker_capacity];
struct Mutant {
    char name[128];
    u32 handle;
    std::atomic<u32> owner{0};
    std::atomic<u32> waiters{0};
    u32 depth{0};
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
};
Mutant mutants[16];
std::atomic<unsigned> mutant_count{0};
struct XenosRing {
    u8* data;
    u8* writeback;
    u32 words;
    u32 read;
    unsigned submissions;
};
XenosRing xenos_ring;
bool xenos_executing;
bool xenos_display_enabled;
u32 xenos_irq_active;
u32 xenos_pending_interrupts;
unsigned xenos_vblanks;
OrbisKernelEventFlag present_wakeup{};
OrbisKernelEventFlag fence_wakeup{};
std::atomic<bool> main_polling_fence{};
std::atomic<u64> main_fence_sleep_us{0};



unsigned xenos_queued_swaps;
u32 xenos_micro_engine[0x4000];
u32 xenos_micro_engine_size;
unsigned xenos_masked_points;
u64 xenos_bin_mask = 0xffffffff;
u64 xenos_bin_select = 0xffffffff;
struct XenosShader {
    u32 words;
    u64 hash;
    const u8* src;
    u8 code[0xffff * 4];
    const u8* data() const { return src ? src : code; }
};
XenosShader xenos_shaders[2];
rex::xenos::RegisterFile register_file;
auto& xenos_registers = register_file.values;
u32 graphics_interrupt;
u32 graphics_interrupt_data;
u32 title_terminate_registrations[8];

// Write each complete line through libkernel. Concurrent guest callbacks must not share a stdio buffer.
__attribute__((format(printf, 1, 2))) void trace(const char* format, ...) {
    char line[768];
    va_list args;
    va_start(args, format);
    const int formatted = std::vsnprintf(line, sizeof(line) - 1, format, args);
    va_end(args);
    if (formatted < 0) return;
    size_t length = std::min<size_t>(formatted, sizeof(line) - 2);
    if (!length || line[length - 1] != '\n') line[length++] = '\n';
    sceKernelWrite(1, line, length);
}

[[noreturn]] void stop(const char* reason, unsigned status = 1, u32 lr = 0) {
    trace("OTOMEDIUS STOP %s completed=%u lr=%08x", reason, completed.load(), lr);
    std::exit(status);
}

void commit(u32 address, u32 size) {
    if ((address | size) & (page - 1) || !size || u64(address) + size > address_space_size)
        stop("invalid mapping");
    void* target = guest_base + address;
    off_t backing = 0;
    int result = sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(),
                                               size, page, 0, &backing);
    if (!result) {
        result = sceKernelMapNamedDirectMemory(
            &target, size, ORBIS_KERNEL_PROT_CPU_RW, MAP_FIXED, backing, page, "Otomedius guest");
        if (result || target != guest_base + address) {
            sceKernelReleaseDirectMemory(backing, size);
            target = guest_base + address;
        } else {
            return;
        }
    }
    result = sceKernelMapNamedFlexibleMemory(
        &target, size, ORBIS_KERNEL_PROT_CPU_RW, MAP_FIXED, "Otomedius guest");
    if (result || target != guest_base + address) {
        trace("OTOMEDIUS MAP %08x size=%08x rc=%08x\n", address, size, unsigned(result));
        stop("mapping failed");
    }
}

bool uncommit_guest(u32 address, u32 size) {
    if (sceKernelMunmap(guest_base + address, size)) return false;
    // Immediately re-reserve the unmapped hole inside the 4 GiB guest VA range so
    // non-fixed PS4 allocations (ps4gl VBOs/textures, Vulkan-PS4 GCN shader code)
    // can never be placed inside guest virtual memory and later overwritten.
    void* target = guest_base + address;
    const int rc = sceKernelReserveVirtualRange(&target, size, MAP_FIXED, page);
    return rc == 0 && target == guest_base + address;
}

bool contains(u32 address, u32 size, u32 start, u32 length) {
    return address >= start && u64(address) + size <= u64(start) + length;
}

bool in_worker(u32 address, u32 size) {
    if (address < worker_base) return false;
    const u32 index = (address - worker_base) / worker_stride;
    if (index >= worker_count.load()) return false;
    const Worker& worker = workers[index];
    return contains(address, size, worker.address, page) ||
           contains(address, size, worker.stack(), worker_stack_mapping);
}

bool in_interrupt(u32 address, u32 size) {
    if (address < interrupt_base) return false;
    const u32 cpu = (address - interrupt_base) / interrupt_stride;
    return cpu < 6 && (interrupt_cpu_mask.load() & (1u << cpu)) &&
           contains(address, size, interrupt_base + cpu * interrupt_stride, page + interrupt_stack);
}

bool in_audio(u32 address, u32 size) {
    if (address < audio_base) return false;
    const u32 slot = (address - audio_base) / audio_stride;
    return slot < audio_clients_count && (audio_mapped.load() & (1u << slot)) &&
           contains(address, size, audio_base + slot * audio_stride, page + audio_stack);
}

constexpr u32 pool_base = 0x50000000;
constexpr u32 pool_pages = 4096;
std::atomic<u32> pool_owner[pool_pages];
u32 pool_bytes[pool_pages];

bool in_pool(u32 address, u32 size) {
    if (!contains(address, size, pool_base, pool_pages * page) || !size) return false;
    const u32 first = (address - pool_base) / page;
    const u32 last = (address + size - 1 - pool_base) / page;
    const u32 owner = pool_owner[first];
    return owner && pool_owner[last] == owner;
}

bool in_heap(u32 address, u32 size) {
    if (!size || !contains(address, size, heap_address, heap_limit)) return false;
    const u32 first = (address - heap_address) / heap_granularity;
    const u32 last = (address + size - 1 - heap_address) / heap_granularity;
    for (u32 i = first; i <= last; ++i) {
        if (heap_pages[i].load() != committed_page) return false;
    }
    return true;
}

constexpr u32 uncached_window = 0xc0000000;

u32 physical_offset(const PhysicalRegion& region, u32 address) {
    if (contains(address, 1, region.cpu, region.size)) return address - region.cpu;
    return address - uncached_window - region.gpu;
}

const PhysicalRegion* physical_region(u32 address, u32 size, bool gpu = false) {
    u32 physical = address;
    if (!gpu) {
        if (address >= physical_small_window) physical = address - physical_small_window + physical_small_bias;
        else if (address >= uncached_window) physical = address - uncached_window;
        else if (address >= physical_large_window) physical = address - physical_large_window;
        else return nullptr;
    }
    if (physical >= physical_end) return nullptr;
    const unsigned owner = physical_page_owner[physical/4096].load();
    if (!owner) return nullptr;
    const auto state = physical_state[owner-1].load();
    const auto& region = physical_regions[owner-1];
    // Xenos addresses physical RAM even after the CPU frees its allocation.
    if (!gpu && state != active_physical) return nullptr;
    if (gpu) return contains(address,size,region.gpu,region.size) ? &region : nullptr;
    return contains(address,size,region.cpu,region.size) ||
           (region.cpu-region.gpu == physical_large_window &&
            contains(address,size,uncached_window+region.gpu,region.size)) ? &region : nullptr;
}

u8* gpu_memory(u32 address, u32 size) {
    if (address < physical_start || u64(address) + size > physical_end) return nullptr;
    if (!size) return guest_base + physical_large_window + address;
    const unsigned first = (address - physical_start) / physical_chunk_size;
    const unsigned last = (address + size - 1 - physical_start) / physical_chunk_size;
    for (unsigned c = first; c <= last; ++c)
        if (!physical_chunk_mapped[c].load(std::memory_order_acquire)) return nullptr;
    return guest_base + physical_large_window + address;
}

u8* checked(u32 address, u32 size) {
    if (!contains(address, size, REX_IMAGE_BASE, REX_IMAGE_SIZE) &&
        !contains(address, size, stack_low, stack_high - stack_low) &&
        !contains(address, size, pcr_address, 0x2d8) &&
        !contains(address, size, main_thread_object, sizeof(rex::kernel::X_KTHREAD)) &&
        !contains(address, size, video_calibration_lock, 28) &&
        !in_pool(address, size) && !in_heap(address, size) &&
        !physical_region(address, size) &&
        !contains(address, size, event_objects, events_mapped.load() ? page : 0) &&
        !in_worker(address, size) && !in_interrupt(address, size) && !in_audio(address, size)) {
        trace("OTOMEDIUS UNMAPPED address=%08x size=%08x\n", address, size);
        stop("unmapped import argument");
    }
    return guest_base + address;
}

u32 read_word(const u8* data) {
    u32 word;
    std::memcpy(&word, data, sizeof(word));
    return __builtin_bswap32(word);
}
void write_word(u8* data, u32 word) {
    word = __builtin_bswap32(word);
    std::memcpy(data, &word, sizeof(word));
}

u16 read_short(const u8* data) {
    return (u16(data[0]) << 8) | data[1];
}

void write_short(u8* data, u16 value) {
    data[0] = value >> 8;
    data[1] = value;
}

void load(const u8* bytes, const u8* end, u32 address, u32 size) {
    if (uintptr_t(end) - uintptr_t(bytes) != size) stop("boot input size mismatch");
    std::memcpy(guest_base + address, bytes, size);
}

u32 thread_address(const PPCContext& ctx) {
    return read_word(checked(ctx.r13.u32 + 0x100, 4));
}

u8* tls_slot(const PPCContext& ctx, u32 slot) {
    if (!thread_address(ctx)) stop("unexpected TLS thread");
    return checked(read_word(checked(ctx.r13.u32, 4)) + slot * 4, 4);
}

void notify_all_events();

struct KernelLock {
    KernelLock() { acquire(); }
    ~KernelLock() { release(); }
    void acquire() { if (pthread_mutex_lock(&kernel_lock)) stop("kernel lock failed"); }
    void release() { pthread_mutex_unlock(&kernel_lock); }
    void wait() { if (pthread_cond_wait(&kernel_changed, &kernel_lock)) stop("kernel wait failed"); }
    bool wait_until(const timespec& deadline) {
        const int result = pthread_cond_timedwait(&kernel_changed, &kernel_lock, &deadline);
        if (result && result != ETIMEDOUT) stop("timed kernel wait failed");
        return result == 0;
    }
    void notify() {
        if (pthread_cond_broadcast(&kernel_changed)) stop("kernel wake failed");
        notify_all_events();
    }
};

struct XenosLock {
    XenosLock() { acquire(); }
    ~XenosLock() { release(); }
    void acquire() { if (pthread_mutex_lock(&xenos_lock)) stop("xenos lock failed"); }
    void release() { pthread_mutex_unlock(&xenos_lock); }
};

u32 optional_word(const u8* header, u32 key) {
    const u32 count = read_word(header + 20);
    if (count > (0x5000 - 24) / 8) stop("invalid XEX optional header table");
    for (u32 i = 0; i < count; ++i) {
        const u8* record = header + 24 + 8 * i;
        if (read_word(record) == key) return read_word(record + 4);
    }
    return 0;
}

void initialize_critical_section(u8* cs, u8 spin_units) {
    cs[0] = 1;
    cs[1] = spin_units;
    write_word(cs + 4, 0);
    std::memset(cs + 16, 0xff, 4);
    write_word(cs + 20, 0);
    write_word(cs + 24, 0);
}

void object_name(u32 attributes, char (&name)[128]) {
    u8* object = checked(attributes, 12);
    const u32 root = read_word(object);
    if (root && root != named_object_root) stop("unsupported rooted object");
    u8* ansi = checked(read_word(object + 4), 8);
    const u16 length = read_short(ansi);
    if (!length || length >= sizeof(name) || length > read_short(ansi + 2))
        stop("invalid guest object name");
    const u8* source = checked(read_word(ansi + 4), length);
    if (std::memchr(source, 0, length)) stop("invalid guest object name");
    std::memcpy(name, source, length);
    name[length] = 0;
}

// Each import site identifies itself on first use. Hot polling imports can
// execute thousands of times per frame and console I/O serializes the workers.
void record_import(const char* name, const PPCContext& ctx, std::atomic<bool>& seen, std::atomic<unsigned>& slot_ref) {
    if (seen.load(std::memory_order_relaxed) && completed.load(std::memory_order_relaxed) > 57) return;
    const unsigned count = completed.fetch_add(1, std::memory_order_relaxed) + 1;
    if (ctx.r13.u32 == pcr_address) {
        main_imp_calls.fetch_add(1, std::memory_order_relaxed);
        unsigned slot = slot_ref.load(std::memory_order_relaxed);
        if (!slot) {
            slot = register_main_imp(name);
            unsigned expected = 0;
            if (!slot_ref.compare_exchange_strong(expected, slot, std::memory_order_relaxed)) slot = expected;
        }
        if (slot > 0 && slot <= kMaxMainImpSlots)
            main_imp_slots[slot - 1].count.fetch_add(1, std::memory_order_relaxed);
    }
    if (count <= 57 || (!seen.load(std::memory_order_relaxed) &&
                        !seen.exchange(true, std::memory_order_relaxed)))
        trace("OTOMEDIUS IMPORT %02u %s lr=%08x\n", count, name, u32(ctx.lr));
}
#define reached(name, ctx) do { static std::atomic<bool> seen{}; static std::atomic<unsigned> imp_slot{0}; record_import(name, ctx, seen, imp_slot); } while (false)

[[noreturn]] void unbound(const char* name, const PPCContext& ctx) {
    stop(name, 1, u32(ctx.lr));
}
} // namespace

REX_EXTERN(__imp__RtlImageXexHeaderField) {
    if (ctx.r3.u32 != image_header || ctx.r4.u32 != 0x00020401) stop("unexpected XEX field");
    ctx.r3.u64 = optional_word(base + image_header, ctx.r4.u32);
    reached("RtlImageXexHeaderField", ctx);
}

namespace {
bool heap_reserved(u32 address, u32 size) {
    for (unsigned i = 0; i < heap_count.load(); ++i)
        if (contains(address, size, heap_regions[i].address, heap_regions[i].size)) return true;
    return false;
}

void commit_heap(u32 address, u32 size) {
    while (size) {
        const u32 index = (address - heap_address) / heap_granularity;
        const HeapPage state = heap_pages[index].load();
        u32 length = heap_granularity;
        while (length < size && heap_pages[index + length / heap_granularity].load() == state)
            length += heap_granularity;
        if (state == unmapped_page) {
            commit(address, length);
        } else if (state == decommitted_page) {
            if (sceKernelMprotect(guest_base + address, length, ORBIS_KERNEL_PROT_CPU_RW))
                stop("guest heap recommit failed");
            std::memset(guest_base + address, 0, length);
        }
        for (u32 i = 0; i < length / heap_granularity; ++i) heap_pages[index + i] = committed_page;
        address += length;
        size -= length;
    }
}
} // namespace

namespace {
u32 allocate_pool(u32 bytes,u32 prefix,u32 tag) {
    if (!bytes || bytes > pool_pages*page-prefix) return 0;
    const u32 pages = (bytes + prefix + page - 1) / page;
    u32 consecutive = 0;
    for (u32 i = 0; i < pool_pages; ++i) {
        consecutive = pool_owner[i] ? 0 : consecutive + 1;
        if (consecutive != pages) continue;
        const u32 first = i + 1 - pages;
        const u32 addr = pool_base + first * page;
        commit(addr, pages * page);
        if (prefix) {
            guest_base[addr + 2] = 170;
            write_word(guest_base + addr + 4, tag);
        }
        pool_bytes[first] = bytes;
        for (u32 j = first; j <= i; ++j) pool_owner[j] = first + 1;
        return addr+prefix;
    }
    return 0;
}

void free_pool(u32 address, bool tagged, PPCContext& ctx) {
    if (!address) return;
    if (!in_pool(address, 1)) unbound("invalid pool release", ctx);
    const u32 first = (address - pool_base) / page;
    const u32 bytes = pool_bytes[first];
    const u32 prefix = tagged && bytes <= 0xfd8 ? 8 : 0;
    const u32 pages = (bytes + prefix + page - 1) / page;
    if (pool_owner[first] != first + 1 || address % page != prefix)
        unbound("invalid pool allocation base", ctx);
    if (!uncommit_guest(pool_base + first * page, pages * page))
        unbound("pool unmap failed", ctx);
    for (u32 i = first; i < first + pages; ++i) pool_owner[i] = 0;
    pool_bytes[first] = 0;
}
}

REX_EXTERN(__imp__ExAllocatePoolTypeWithTag) {
    KernelLock guard;
    const u32 bytes = ctx.r3.u32;
    ctx.r3.u64 = allocate_pool(std::max(bytes,1u),bytes <= 0xfd8 ? 8 : 0,ctx.r4.u32);
    reached("ExAllocatePoolTypeWithTag",ctx);
}

REX_EXTERN(__imp__ExFreePool) {
    KernelLock guard;
    free_pool(ctx.r3.u32,true,ctx);
    reached("ExFreePool",ctx);
}

REX_EXTERN(__imp__XamAlloc) {
    using namespace rex::kernel;
    KernelLock guard;
    const u32 flags = ctx.r3.u32;
    if (!ctx.r5.u32) { ctx.r3.u64 = X_E_INVALIDARG; return; }
    u8* out = checked(ctx.r5.u32,4);
    write_word(out,0);
    if (flags && !(flags & 0x14000000)) { ctx.r3.u64 = kXEUnexpected; return; }
    const u32 ptr = allocate_pool(std::max(1u,ctx.r4.u32),0,0);
    write_word(out,ptr);
    ctx.r3.u64 = ptr ? X_E_SUCCESS : kXEOutOfMemory;
    reached("XamAlloc",ctx);
}

REX_EXTERN(__imp__XamFree) {
    KernelLock guard;
    free_pool(ctx.r3.u32,false,ctx);
    reached("XamFree",ctx);
}

REX_EXTERN(__imp__NtAllocateVirtualMemory) {
    KernelLock guard;
    u8* addr_ptr = checked(ctx.r3.u32, 4);
    u8* size_ptr = checked(ctx.r4.u32, 4);
    u32 addr = read_word(addr_ptr);
    const u32 requested = read_word(size_ptr);
    if (ctx.r6.u32 != 4 || ctx.r7.u32 || !requested || requested > heap_limit ||
        (addr & (heap_granularity - 1))) stop("unsupported guest allocation type");
    const u32 size = (requested + heap_granularity - 1) & -heap_granularity;
    const u32 flags = ctx.r5.u32;
    if (!addr && (flags == 0x60002000 || flags == 0x60801000)) {
        const unsigned count = heap_count.load();
        unsigned index = 0;
        addr = heap_address;
        while (index < count && u64(addr) + size > heap_regions[index].address) {
            addr = heap_regions[index].address + heap_regions[index].size;
            ++index;
        }
        if (count == std::size(heap_regions) || u64(addr) + size > heap_address + heap_limit) {
            ctx.r3.u64 = rex::kernel::X_STATUS_NO_MEMORY;
            return;
        }
        std::move_backward(heap_regions+index,heap_regions+count,heap_regions+count+1);
        heap_regions[index] = {addr,size};
        if (flags == 0x60801000) commit_heap(addr,size);
        heap_count = count+1;
    } else if (flags == 0x60001000 && addr) {
        if (!heap_reserved(addr, size)) unbound("unsupported guest commit range", ctx);
        commit_heap(addr, size);
    } else {
        stop("unsupported guest allocation range");
    }
    write_word(addr_ptr, addr);
    write_word(size_ptr, size);
    ctx.r3.u64 = 0;
    reached("NtAllocateVirtualMemory", ctx);
}

REX_EXTERN(__imp__NtFreeVirtualMemory) {
    using namespace rex::kernel;
    KernelLock guard;
    u8* addr = checked(ctx.r3.u32, 4);
    u8* size = checked(ctx.r4.u32, 4);
    const u32 start = read_word(addr);
    const u32 bytes = read_word(size);
    if (ctx.r5.u32 == kXMemRelease && !ctx.r6.u32) {
        ctx.r3.u64 = X_STATUS_MEMORY_NOT_ALLOCATED;
        const unsigned count = heap_count.load();
        for (unsigned i=0; i<count; ++i) {
            const HeapRegion region = heap_regions[i];
            if (start < region.address || u64(start) >= u64(region.address)+region.size) continue;
            const u32 first = start & -heap_granularity;
            const u64 end = bytes ? (u64(start)+bytes+heap_granularity-1) & -u64(heap_granularity)
                                  : u64(region.address)+region.size;
            if ((!bytes && first != region.address) || end > u64(region.address)+region.size)
                return;
            const u32 head = first-region.address;
            const u32 tail = u32(region.address+region.size-end);
            if (head && tail && count == std::size(heap_regions)) { ctx.r3.u64 = X_STATUS_NO_MEMORY; return; }
            for (u32 p=first; p<end; p+=heap_granularity) {
                auto& state = heap_pages[(p-heap_address)/heap_granularity];
                if (state != unmapped_page && !uncommit_guest(p, heap_granularity))
                    unbound("guest heap release failed",ctx);
                state = unmapped_page;
            }
            if (head && tail) {
                std::move_backward(heap_regions+i+1,heap_regions+count,heap_regions+count+1);
                heap_regions[i+1] = {u32(end),tail};
                heap_count = count+1;
            }
            if (head) heap_regions[i].size = head;
            else if (tail) heap_regions[i] = {u32(end),tail};
            else {
                std::move(heap_regions+i+1,heap_regions+count,heap_regions+i);
                heap_count = count-1;
            }
            write_word(addr,first);
            write_word(size,u32(end-first));
            ctx.r3.u64 = X_STATUS_SUCCESS;
            reached("NtFreeVirtualMemory release",ctx);
            return;
        }
        return;
    }
    if (ctx.r5.u32 != kXMemDecommit || ctx.r6.u32)
        unbound("unsupported guest free type", ctx);
    ctx.r3.u64 = start ? X_STATUS_SUCCESS : X_STATUS_MEMORY_NOT_ALLOCATED;
    if (start && bytes) {
        const u32 first = start & -heap_granularity;
        const u64 end = (u64(start) + bytes + heap_granularity - 1) & -u64(heap_granularity);
        if (end > heap_address + heap_limit || !heap_reserved(first, static_cast<u32>(end - first)))
            unbound("unsupported guest decommit range", ctx);
        for (u32 page_addr = first; page_addr < end; page_addr += heap_granularity) {
            auto& state = heap_pages[(page_addr - heap_address) / heap_granularity];
            if (state != committed_page) continue;
            if (sceKernelMprotect(guest_base + page_addr, heap_granularity, 0))
                unbound("guest heap decommit failed", ctx);
            state = decommitted_page;
        }
        write_word(addr, first);
        write_word(size, static_cast<u32>(end - first));
    }
    reached("NtFreeVirtualMemory", ctx);
}

namespace {
u32 alloc_physical_pages(u32 pages_needed, u32 page_align) {
    u32 run = 0;
    for (u32 p = physical_capacity; p > 0;) {
        if ((p & 63) == 0 && physical_bitmap[(p - 1) >> 6] == ~u64{0}) {
            run = 0;
            p -= 64;
            continue;
        }
        --p;
        if (physical_bitmap[p >> 6] & (u64{1} << (p & 63))) {
            run = 0;
        } else {
            ++run;
            if (run >= pages_needed && (p % page_align) == 0) {
                for (u32 k = p; k < p + pages_needed; ++k)
                    physical_bitmap[k >> 6] |= (u64{1} << (k & 63));
                return p;
            }
        }
    }
    return UINT32_MAX;
}

void free_physical_pages(u32 gpu, u32 size) {
    const u32 first = (gpu - physical_start) / page;
    const u32 count = size / page;
    for (u32 k = first; k < first + count; ++k)
        physical_bitmap[k >> 6] &= ~(u64{1} << (k & 63));
}

bool ensure_physical_chunks(u32 gpu, u32 size) {
    const unsigned first = (gpu - physical_start) / physical_chunk_size;
    const unsigned last = (gpu + size - 1 - physical_start) / physical_chunk_size;
    for (unsigned c = first; c <= last; ++c) {
        if (physical_chunk_mapped[c].load(std::memory_order_relaxed)) continue;
        const u32 chunk_gpu = physical_start + c * physical_chunk_size;
        off_t backing = 0;
        if (sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(),
                                          physical_chunk_size, page, 0, &backing))
            return false;
        void* target = guest_base + physical_large_window + chunk_gpu;
        void* expected_target = target;
        if (sceKernelMapNamedDirectMemory(&target, physical_chunk_size, ORBIS_KERNEL_PROT_CPU_RW,
                                          MAP_FIXED, backing, page, "Otomedius physical") ||
            target != expected_target) {
            sceKernelReleaseDirectMemory(backing, physical_chunk_size);
            return false;
        }
        // D3D publishes software-list links and LockRect(D3DLOCK_READONLY) in the uncached C0000000 window.
        void* alias = guest_base + uncached_window + chunk_gpu;
        void* expected_alias = alias;
        if (sceKernelMapNamedDirectMemory(&alias, physical_chunk_size, ORBIS_KERNEL_PROT_CPU_RW,
                                          MAP_FIXED, backing, page, "Otomedius physical alias") ||
            alias != expected_alias) {
            sceKernelMunmap(expected_target, physical_chunk_size);
            sceKernelReleaseDirectMemory(backing, physical_chunk_size);
            return false;
        }
        physical_chunk_mapped[c].store(true, std::memory_order_release);
    }
    return true;
}
} // namespace

REX_EXTERN(__imp__MmAllocatePhysicalMemoryEx) {
    KernelLock guard;
    const u32 requested = ctx.r4.u32;
    const bool req_large = (ctx.r5.u32 & 0x20000000) != 0;
    const u32 protection = ctx.r5.u32 & ~0x20000000u;
    const u32 alignment = ctx.r8.u32;
    const u32 granularity = req_large ? 0x10000 : page;
    // Always place physical allocations in the 0xA0000000 window (bias=0) so the
    // 0xC0000000 read-only/uncached alias used by D3DTexture::LockRect(D3DLOCK_READONLY)
    // is 16 KiB-aligned and shares the exact same direct-memory backing.
    if (ctx.r3.u32 || !requested || requested > physical_end - physical_start ||
        (protection != 4 && protection != 0x204 && protection != 0x404) ||
        ctx.r6.u32 || ctx.r7.u32 != UINT32_MAX || alignment > granularity ||
        (alignment && (alignment & (alignment - 1))))
        unbound("unsupported physical allocation", ctx);

    // Back the Xbox 4 KiB physical window with Orbis 16 KiB pages in lazily-mapped 1 MiB chunks.
    const u32 size = (requested + granularity - 1) & -granularity;
    const u32 pages_needed = size / page;
    const u32 page_align = granularity / page;
    const u32 first_page = alloc_physical_pages(pages_needed, page_align);
    if (first_page == UINT32_MAX)
        unbound("diagnostic physical arena exhausted", ctx);
    const u32 gpu = physical_start + first_page * page;
    const u32 address = physical_large_window + gpu;

    const unsigned count = physical_count.load();
    unsigned slot = count;
    for (unsigned i = 0; i < count; ++i) {
        if (physical_state[i].load(std::memory_order_relaxed) == reusable_physical) {
            slot = i;
            break;
        }
    }
    if (slot == count && count == physical_capacity) {
        free_physical_pages(gpu, size);
        unbound("diagnostic physical region table exhausted", ctx);
    }
    if (!ensure_physical_chunks(gpu, size)) {
        free_physical_pages(gpu, size);
        unbound("Orbis direct allocation failed", ctx);
    }
    physical_regions[slot] = {address, gpu, size, protection};
    physical_state[slot].store(active_physical, std::memory_order_release);
    for (u32 p = gpu; p < gpu + size; p += 4096)
        physical_page_owner[p / 4096].store(static_cast<u16>(slot + 1), std::memory_order_release);
    if (slot == count) physical_count.store(count + 1, std::memory_order_release);
    std::memset(guest_base + address, 0, size);
    ctx.r3.u64 = address;
    trace("OTOMEDIUS PHYSICAL size=%08x address=%08x gpu=%08x\n", requested, address, gpu);
    reached("MmAllocatePhysicalMemoryEx", ctx);
}

REX_EXTERN(__imp__MmQueryStatistics) {
    KernelLock guard;
    const u32 size = read_word(checked(ctx.r3.u32,4));
    if (size < 104) { ctx.r3.u64 = rex::kernel::X_STATUS_BUFFER_TOO_SMALL; return; }
    constexpr u32 xenon_page = 4096, total = 0x20000, kernel = 0x2000;
    u32 physical = 0, heap = 0, pool = 0, reserved = 0;
    for (unsigned i=0; i<physical_count; ++i)
        if (physical_state[i] == active_physical || physical_state[i] == retiring_physical)
            physical += physical_regions[i].size / xenon_page;
    for (const auto& state : heap_pages)
        if (state == committed_page) heap += heap_granularity / xenon_page;
    for (const auto& owner : pool_owner) if (owner) pool += page / xenon_page;
    for (unsigned i=0; i<heap_count; ++i) reserved += heap_regions[i].size;
    const u32 stacks = (stack_high-stack_low + worker_count*worker_stack_size)/xenon_page;
    const u32 image = (REX_IMAGE_SIZE+xenon_page-1)/xenon_page;
    const u32 used = physical+heap+pool+stacks+image;
    const u32 values[26]{size,total,kernel, total-kernel-std::min(total-kernel,used),
                         heap_limit,reserved,physical,pool,stacks,image,heap,0,0,0,
                         0,0,0,0,0,0,0,0,0,0,0,total-1};
    u8* out = checked(ctx.r3.u32,sizeof(values));
    for (unsigned i=0; i<std::size(values); ++i) write_word(out+i*4,values[i]);
    ctx.r3.u64 = 0;
    reached("MmQueryStatistics", ctx);
}

REX_EXTERN(__imp__MmQueryAddressProtect) {
    using namespace rex::kernel;
    const u32 address = ctx.r3.u32;
    const auto* physical = physical_region(address, 1);
    if (physical) ctx.r3.u64 = physical->protection;
    else if (contains(address, 1, REX_IMAGE_BASE, REX_IMAGE_SIZE) ||
             contains(address, 1, stack_low, stack_high - stack_low) ||
             in_heap(address, 1) || in_worker(address, 1))
        ctx.r3.u64 = kXPageReadWrite;
    else ctx.r3.u64 = 0;
    reached("MmQueryAddressProtect", ctx);
}

REX_EXTERN(__imp__MmGetPhysicalAddress) {
    const u32 address = ctx.r3.u32;
    const auto* region = physical_region(address, 1);
    ctx.r3.u64 = region ? region->gpu + physical_offset(*region, address) : 0;
    reached("MmGetPhysicalAddress", ctx);
}

REX_EXTERN(__imp__XGetVideoMode) {
    rex::kernel::X_VIDEO_MODE mode;
    rex::kernel::FillXVideoMode(rex::VideoMode{}, mode);
    std::memcpy(checked(ctx.r3.u32, sizeof(mode)), &mode, sizeof(mode));
    reached("XGetVideoMode", ctx);
}

REX_EXTERN(__imp__VdInitializeEngines) {
    ctx.r3.u64 = 1;
    reached("VdInitializeEngines", ctx);
}

REX_EXTERN(__imp__VdQueryVideoMode) {
    rex::kernel::X_VIDEO_MODE mode;
    rex::kernel::FillXVideoMode(rex::VideoMode{}, mode);
    std::memcpy(checked(ctx.r3.u32, sizeof(mode)), &mode, sizeof(mode));
    reached("VdQueryVideoMode", ctx);
}

REX_EXTERN(__imp__VdQueryVideoFlags) {
    ctx.r3.u64 = 3; // Widescreen, 1280 pixels wide.
    reached("VdQueryVideoFlags", ctx);
}

REX_EXTERN(__imp__VdSetDisplayMode) {
    // The title retains the 720p mode reported by VdQueryVideoMode.
    KernelLock guard;
    xenos_display_enabled = true;
    ctx.r3.u64 = 0;
    reached("VdSetDisplayMode", ctx);
}

REX_EXTERN(__imp__VdPersistDisplay) {
    if (ctx.r4.u32) {
        u8* output = checked(ctx.r4.u32, 4);
        PPCContext request{};
        request.r4.u64 = 64;
        request.r5.u64 = 0x20000004;
        request.r7.u64 = UINT32_MAX;
        request.r8.u64 = 32;
        request.lr = ctx.lr;
        __imp__MmAllocatePhysicalMemoryEx(request, base);
        KernelLock guard;
        if (display_record) unbound("overlapping Xenos display records", ctx);
        display_record = request.r3.u32;
        write_word(output, display_record);
    }
    ctx.r3.u64 = 1;
    reached("VdPersistDisplay", ctx);
}

namespace {
void release_physical_region(const PhysicalRegion& region) {
    // Keep the backing 1 MiB chunks mapped so any lingering GPU reference remains safe,
    // while returning the page range and region slot for immediate coalesced reuse.
    const auto idx = static_cast<unsigned>(&region - physical_regions);
    physical_state[idx].store(reusable_physical, std::memory_order_release);
    for (u32 p = region.gpu; p < region.gpu + region.size; p += 4096)
        physical_page_owner[p / 4096].store(0, std::memory_order_release);
    free_physical_pages(region.gpu, region.size);
}

void finish_xenos_submission() {
    xenos_executing = false;
    for (unsigned i = 0; i < physical_count; ++i)
        if (physical_state[i] == retiring_physical) release_physical_region(physical_regions[i]);
}
} // namespace

REX_EXTERN(__imp__MmFreePhysicalMemory) {
    KernelLock guard;
    const u32 address = ctx.r4.u32;
    const auto* region = physical_region(address, 1);
    const bool display = ctx.r3.u32 == 1 && address == display_record;
    if ((ctx.r3.u32 && !display) || !region || region->cpu != address)
        unbound("unsupported Xenos physical release", ctx);
    for (const u8* pinned : {xenos_ring.data, xenos_ring.writeback}) {
        if (pinned && contains(static_cast<u32>(pinned - guest_base), 1, address, region->size))
            unbound("attempt to release active Xenos ring storage", ctx);
    }
    if (xenos_executing || xenos_ring.read != xenos_registers[static_cast<u32>(rex::xenos::Register::CP_RB_WPTR)])
        physical_state[region - physical_regions] = retiring_physical;
    else
        release_physical_region(*region);
    if (display) display_record = 0;
    reached("MmFreePhysicalMemory", ctx);
}

REX_EXTERN(__imp__VdGetCurrentDisplayInformation) {
    constexpr rex::VideoMode mode{};
    u8* display = checked(ctx.r3.u32, 0x58);
    std::memset(display, 0, 0x58);
    write_short(display, mode.width);
    write_short(display + 2, mode.height);
    write_word(display + 0x10, mode.width); // Scaler source rectangle right and bottom.
    write_word(display + 0x14, mode.height);
    write_word(display + 0x18, mode.width); // Scaled output dimensions.
    write_word(display + 0x1c, mode.height);
    write_word(display + 0x20, 1); // Vertical and horizontal filter types.
    write_word(display + 0x30, 1);
    write_short(display + 0x40, mode.width / 4);
    write_short(display + 0x42, mode.height / 4);
    write_short(display + 0x44, mode.width / 4);
    write_short(display + 0x46, mode.height / 4);
    write_short(display + 0x48, mode.width);
    write_short(display + 0x4a, mode.height);
    write_word(display + 0x4c, std::bit_cast<u32>(mode.refresh_rate));
    write_short(display + 0x56, mode.width);
    reached("VdGetCurrentDisplayInformation", ctx);
}

REX_EXTERN(__imp__VdInitializeScalerCommandBuffer) {
    const u32 address = read_word(checked(ctx.r1.u32 + 100, 4));
    const u32 count = read_word(checked(ctx.r1.u32 + 108, 4));
    if (count > 0x4000) unbound("invalid Xenos scaler buffer", ctx);
    if (count) {
        u8* commands = checked(address, count * 4);
        for (u32 i = 0; i < count; ++i) write_word(commands + i * 4, rex::xenos::BuildPacketType2());
    }
    ctx.r3.u64 = count;
    reached("VdInitializeScalerCommandBuffer", ctx);
}

REX_EXTERN(__imp__RtlFillMemoryUlong) {
    const u32 bytes = ctx.r4.u32 & ~3u;
    if (bytes) {
        u8* destination = checked(ctx.r3.u32, bytes);
        for (u32 i = 0; i < bytes; i += 4) write_word(destination + i, ctx.r5.u32);
    }
    reached("RtlFillMemoryUlong", ctx);
}

REX_EXTERN(__imp__VdCallGraphicsNotificationRoutines) {
    if (ctx.r3.u32 != 1) unbound("unsupported graphics notification", ctx);
    ctx.r3.u64 = 0;
    reached("VdCallGraphicsNotificationRoutines", ctx);
}

REX_EXTERN(__imp__VdGetCurrentDisplayGamma) {
    write_word(checked(ctx.r3.u32, 4), 2); // BT.709.
    write_word(checked(ctx.r4.u32, 4), std::bit_cast<u32>(2.22222233f));
    reached("VdGetCurrentDisplayGamma", ctx);
}

REX_EXTERN(__imp__VdRetrainEDRAMWorker) {
    ctx.r3.u64 = 0;
    reached("VdRetrainEDRAMWorker", ctx);
}

REX_EXTERN(__imp__VdRetrainEDRAM) {
    ctx.r3.u64 = 0;
    reached("VdRetrainEDRAM", ctx);
}

REX_EXTERN(__imp__VdIsHSIOTrainingSucceeded) {
    ctx.r3.u64 = 1;
    reached("VdIsHSIOTrainingSucceeded", ctx);
}

REX_EXTERN(__imp__ExRegisterTitleTerminateNotification) {
    KernelLock guard;
    const u32 address = ctx.r3.u32;
    checked(address, sizeof(rex::kernel::X_EX_TITLE_TERMINATE_REGISTRATION));
    for (u32& entry : title_terminate_registrations) {
        if (entry == address) {
            if (!ctx.r4.u32) entry = 0;
            reached("ExRegisterTitleTerminateNotification", ctx);
            return;
        }
    }
    if (ctx.r4.u32) {
        for (u32& entry : title_terminate_registrations) {
            if (entry) continue;
            entry = address;
            reached("ExRegisterTitleTerminateNotification", ctx);
            return;
        }
        unbound("title termination registration table full", ctx);
    }
    reached("ExRegisterTitleTerminateNotification", ctx);
}

REX_EXTERN(__imp__VdSetGraphicsInterruptCallback) {
    KernelLock guard;
    graphics_interrupt = ctx.r3.u32;
    graphics_interrupt_data = ctx.r4.u32;
    trace("OTOMEDIUS XENOS IRQ callback=%08x context=%08x\n",
                graphics_interrupt, graphics_interrupt_data);
    reached("VdSetGraphicsInterruptCallback", ctx);
}

REX_EXTERN(__imp__ExGetXConfigSetting) {
    using namespace rex::kernel;
    const u16 category = ctx.r3.u16, setting = ctx.r4.u16;
    // The title asks for all seven timezone fields when creating a session.
    const bool timezone = setting >= 1 && setting <= 7;
    const bool video = setting == 0x000a;
    const u32 out = ctx.r5.u32;
    const u16 capacity = ctx.r6.u16;
    const u32 required = ctx.r7.u32;
    ctx.r3.u64 = rex::kernel::X_STATUS_SUCCESS;
    if (category != 3) ctx.r3.u64 = X_STATUS_INVALID_PARAMETER_1;
    else if (!timezone && !video) ctx.r3.u64 = X_STATUS_INVALID_PARAMETER_2;
    else if (out && capacity >= 4) write_word(checked(out, 4), video ? 0x00040000 : 0);
    else if (out) ctx.r3.u64 = rex::kernel::X_STATUS_BUFFER_TOO_SMALL;
    else if (capacity) ctx.r3.u64 = rex::kernel::X_STATUS_INVALID_PARAMETER_3;
    if (required) write_short(checked(required, 2), ctx.r3.u64 ? 0 : 4);
    reached("ExGetXConfigSetting", ctx);
}

REX_EXTERN(__imp__VdSetSystemCommandBufferGpuIdentifierAddress) {
    // The ReXGlue Xenos backend has no system command buffer.
    reached("VdSetSystemCommandBufferGpuIdentifierAddress", ctx);
}

REX_EXTERN(__imp__VdGetSystemCommandBuffer) {
    u8* buffer = checked(ctx.r3.u32, 0x94);
    std::memset(buffer, 0, 0x94);
    write_word(buffer, 0xbeef0000);
    write_word(checked(ctx.r4.u32, 4), 0xbeef0001);
    reached("VdGetSystemCommandBuffer", ctx);
}

REX_EXTERN(__imp__VdSwap) {
    using namespace rex::xenos;
    KernelLock guard;
    const u32 address = read_word(checked(ctx.r8.u32, 4));
    const u32 format = read_word(checked(ctx.r9.u32, 4));
    const u32 color = read_word(checked(ctx.r10.u32, 4));
    const u32 width = read_word(checked(read_word(checked(ctx.r1.u32 + 84, 4)), 4));
    const u32 height = read_word(checked(read_word(checked(ctx.r1.u32 + 92, 4)), 4));
    const auto* region = physical_region(address, 1);
    const u8* fetch = checked(ctx.r4.u32, 24);
    const u32 fetch_address = read_word(fetch + 4);
    const u32 fetch_size = read_word(fetch + 8);
    if (!region || (fetch_address & 0xfffff000) != address || color ||
        (format != static_cast<u32>(TextureFormat::k_8_8_8_8) &&
         format != static_cast<u32>(TextureFormat::k_2_10_10_10_AS_16_16_16_16)) ||
        width != 1 + (fetch_size & 0x1fff) || height != 1 + ((fetch_size >> 13) & 0x1fff))
        unbound("unsupported Xenos swap layout", ctx);
    const u32 physical = region->gpu + physical_offset(*region, address);
    u8* commands = checked(ctx.r3.u32, 64 * 4);
    write_word(commands, BuildPacketType0(static_cast<u32>(Register::SHADER_CONSTANT_FETCH_00_0), 6));
    std::memcpy(commands + 4, fetch, 24);
    write_word(commands + 8, physical | (fetch_address & 0xfff));
    write_word(commands + 28, BuildPacketType3(PM4_XE_SWAP, 4));
    write_word(commands + 32, kSwapSignature);
    write_word(commands + 36, physical);
    write_word(commands + 40, width);
    write_word(commands + 44, height);
    for (u32 i = 12; i < 64; ++i) write_word(commands + i * 4, BuildPacketType2());
    ++xenos_queued_swaps;
    if (xenos_queued_swaps <= 3) trace("OTOMEDIUS XENOS SWAP QUEUED %ux%u gpu=%08x format=%u\n", width, height, physical, format);
    reached("VdSwap", ctx);
}

REX_EXTERN(__imp__VdInitializeRingBuffer) {
    KernelLock guard;
    const u32 gpu = ctx.r3.u32;
    const u32 exponent = ctx.r4.u32;
    if ((gpu & 3) || exponent > 22) unbound("invalid Xenos ring geometry", ctx);
    const u32 bytes = 8u << exponent;
    u8* buffer = gpu_memory(gpu, bytes);
    if (!buffer) unbound("unmapped Xenos ring", ctx);
    xenos_ring = {buffer, nullptr, bytes / 4, 0, 0};
    trace("OTOMEDIUS XENOS RING gpu=%08x bytes=%u\n", gpu, bytes);
    reached("VdInitializeRingBuffer", ctx);
}

REX_EXTERN(__imp__VdEnableRingBufferRPtrWriteBack) {
    KernelLock guard;
    const u32 gpu = ctx.r3.u32;
    const u32 exponent = ctx.r4.u32;
    if (!xenos_ring.data || (gpu & 3) || exponent > 19)
        unbound("invalid Xenos ring writeback geometry", ctx);
    xenos_ring.writeback = gpu_memory(gpu, 4);
    if (!xenos_ring.writeback) unbound("unmapped Xenos ring writeback", ctx);
    write_word(xenos_ring.writeback, xenos_ring.read);
    trace("OTOMEDIUS XENOS WRITEBACK gpu=%08x exponent=%u\n", gpu, exponent);
    reached("VdEnableRingBufferRPtrWriteBack", ctx);
}

namespace {
// Spin locks and critical sections use their own per-bucket mutex + condvar so
// they never contend on global kernel_lock or wake dispatcher/audio threads.
struct LockWaiters {
    pthread_mutex_t mutex{};
    pthread_cond_t condition{};
    std::atomic<u32> count{0};
    void lock() { if (pthread_mutex_lock(&mutex)) stop("guest lock acquire failed"); }
    void unlock() { pthread_mutex_unlock(&mutex); }
    void wait() {
        count.fetch_add(1, std::memory_order_seq_cst);
        if (pthread_cond_wait(&condition, &mutex)) stop("guest lock wait failed");
        count.fetch_sub(1, std::memory_order_relaxed);
    }
    void notify() {
        if (count.load(std::memory_order_seq_cst) && pthread_cond_broadcast(&condition)) stop("guest lock wake failed");
    }
};
LockWaiters lock_waiters[64];
LockWaiters& waiters_for(const u8* address) {
    return lock_waiters[(static_cast<u32>(address-guest_base) >> 2) % std::size(lock_waiters)];
}
struct BucketLock {
    LockWaiters& bucket;
    explicit BucketLock(LockWaiters& b) : bucket(b) { bucket.lock(); }
    ~BucketLock() { bucket.unlock(); }
};
void lock_guest_spin(PPCContext& ctx) {
    u8* lock = checked(ctx.r3.u32, 4);
    auto& bucket = waiters_for(lock);
    BucketLock guard(bucket);
    if (read_word(lock) == ctx.r13.u32) unbound("recursive guest spin lock", ctx);
    while (read_word(lock)) bucket.wait();
    write_word(lock, ctx.r13.u32);
}

void unlock_guest_spin(PPCContext& ctx) {
    u8* lock = checked(ctx.r3.u32, 4);
    auto& bucket = waiters_for(lock);
    BucketLock guard(bucket);
    if (read_word(lock) != ctx.r13.u32) unbound("guest spin lock owner mismatch", ctx);
    write_word(lock, 0);
    bucket.notify();
}
} // namespace

REX_EXTERN(__imp__KfAcquireSpinLock) {
    u8* irql = checked(ctx.r13.u32 + offsetof(rex::kernel::X_KPCR, current_irql), 1);
    const u8 previous = *irql;
    if (previous < rex::kernel::kIRQLDispatch) *irql = rex::kernel::kIRQLDispatch;
    lock_guest_spin(ctx);
    ctx.r3.u64 = previous;
    reached("KfAcquireSpinLock", ctx);
}

REX_EXTERN(__imp__KfReleaseSpinLock) {
    unlock_guest_spin(ctx);
    if (ctx.r4.u8 < rex::kernel::kIRQLDispatch)
        *checked(ctx.r13.u32 + offsetof(rex::kernel::X_KPCR, current_irql), 1) = ctx.r4.u8;
    reached("KfReleaseSpinLock", ctx);
}

REX_EXTERN(__imp__KeAcquireSpinLockAtRaisedIrql) {
    lock_guest_spin(ctx);
    reached("KeAcquireSpinLockAtRaisedIrql", ctx);
}

REX_EXTERN(__imp__KeReleaseSpinLockFromRaisedIrql) {
    unlock_guest_spin(ctx);
    reached("KeReleaseSpinLockFromRaisedIrql", ctx);
}

REX_EXTERN(__imp__KiApcNormalRoutineNop) {
    ctx.r3.u64 = 0;
    reached("KiApcNormalRoutineNop", ctx);
}

REX_EXTERN(__imp__KeInitializeDpc) {
    rex::kernel::X_KDPC dpc;
    dpc.Initialize(ctx.r4.u32, ctx.r5.u32);
    std::memcpy(checked(ctx.r3.u32, sizeof(dpc)), &dpc, sizeof(dpc));
    reached("KeInitializeDpc", ctx);
}

REX_EXTERN(__imp__KeGetCurrentProcessType) {
    if (!thread_address(ctx)) stop("unexpected guest thread");
    ctx.r3.u64 = 1; // Title process, verified in the host trace.
    reached("KeGetCurrentProcessType", ctx);
}

REX_EXTERN(__imp__RtlInitializeCriticalSection) {
    initialize_critical_section(checked(ctx.r3.u32, 28), 0);
    reached("RtlInitializeCriticalSection", ctx);
}

REX_EXTERN(__imp__RtlInitializeCriticalSectionAndSpinCount) {
    const u64 units = (u64(ctx.r4.u32) + 255) >> 8;
    initialize_critical_section(checked(ctx.r3.u32, 28), units > 255 ? 255 : u8(units));
    ctx.r3.u64 = 0;
    reached("RtlInitializeCriticalSectionAndSpinCount", ctx);
}

namespace {
void enter_critical_section(u8* cs, u32 owner) {
    const u32 depth = read_word(cs + 20);
    const i32 count = static_cast<i32>(depth);
    std::memcpy(cs + 16, &count, 4);
    write_word(cs + 20, depth + 1);
    write_word(cs + 24, owner);
}
} // namespace

REX_EXTERN(__imp__RtlEnterCriticalSection) {
    const bool is_main = ctx.r13.u32 == pcr_address;
#ifdef OTOMEDIUS_GNM
    MainPhaseScope phase_scope(is_main, 3);
#endif
    if (is_main) main_cs_calls.fetch_add(1, std::memory_order_relaxed);
    u8* cs = checked(ctx.r3.u32, 28);
    const u32 owner = thread_address(ctx);
    const u32 owner_be = __builtin_bswap32(owner);
    u32 expected = 0;
    if (__atomic_compare_exchange_n(reinterpret_cast<u32*>(cs + 24), &expected, owner_be,
                                    false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        const i32 zero = 0;
        std::memcpy(cs + 16, &zero, 4);
        write_word(cs + 20, 1);
        reached("RtlEnterCriticalSection", ctx);
        return;
    }
    if (expected == owner_be) {
        const u32 depth = read_word(cs + 20);
        const i32 cnt = static_cast<i32>(depth);
        std::memcpy(cs + 16, &cnt, 4);
        write_word(cs + 20, depth + 1);
        reached("RtlEnterCriticalSection", ctx);
        return;
    }
    auto& bucket = waiters_for(cs);
    BucketLock guard(bucket);
    const u64 wt0 = is_main ? sceKernelGetProcessTime() : 0;
    bucket.count.fetch_add(1, std::memory_order_seq_cst);
    for (;;) {
        expected = 0;
        if (__atomic_compare_exchange_n(reinterpret_cast<u32*>(cs + 24), &expected, owner_be,
                                        false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            break;
        }
        if (pthread_cond_wait(&bucket.condition, &bucket.mutex)) stop("guest lock wait failed");
    }
    bucket.count.fetch_sub(1, std::memory_order_relaxed);
    if (wt0) main_cs_wait_us.fetch_add(sceKernelGetProcessTime() - wt0, std::memory_order_relaxed);
    const i32 zero = 0;
    std::memcpy(cs + 16, &zero, 4);
    write_word(cs + 20, 1);
    reached("RtlEnterCriticalSection", ctx);
}

REX_EXTERN(__imp__RtlTryEnterCriticalSection) {
    u8* cs = checked(ctx.r3.u32, 28);
    const u32 owner = thread_address(ctx);
    const u32 owner_be = __builtin_bswap32(owner);
    u32 expected = 0;
    if (__atomic_compare_exchange_n(reinterpret_cast<u32*>(cs + 24), &expected, owner_be,
                                    false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        const i32 zero = 0;
        std::memcpy(cs + 16, &zero, 4);
        write_word(cs + 20, 1);
        ctx.r3.u64 = 1;
        reached("RtlTryEnterCriticalSection", ctx);
        return;
    }
    if (expected == owner_be) {
        const u32 depth = read_word(cs + 20);
        const i32 cnt = static_cast<i32>(depth);
        std::memcpy(cs + 16, &cnt, 4);
        write_word(cs + 20, depth + 1);
        ctx.r3.u64 = 1;
        reached("RtlTryEnterCriticalSection", ctx);
        return;
    }
    _mm_pause();
    ctx.r3.u64 = 0;
    reached("RtlTryEnterCriticalSection", ctx);
}

REX_EXTERN(__imp__RtlLeaveCriticalSection) {
#ifdef OTOMEDIUS_GNM
    MainPhaseScope phase_scope(ctx.r13.u32 == pcr_address, 3);
#endif
    u8* cs = checked(ctx.r3.u32, 28);
    const u32 owner = thread_address(ctx);
    const u32 owner_be = __builtin_bswap32(owner);
    const u32 depth = read_word(cs + 20);
    if (!depth || __atomic_load_n(reinterpret_cast<const u32*>(cs + 24), __ATOMIC_RELAXED) != owner_be)
        stop("unexpected critical section owner");
#ifdef OTOMEDIUS_GNM
    if (ctx.r13.u32 == pcr_address) {
        pending_effect_wake = {};
        const u32 lr = u32(ctx.lr);
        const u32 cs_addr = ctx.r3.u32;
        if (lr == 0x822a0478u && cs_addr == 0x8270a088u && ctx.r31.u32 == 0x84682540u) {
            const u32 handle = read_word(base + 0x8270a0a8u);
            const u32 queued = ctx.r11.u32;
            if (!first_effect_handle && queued == 1) {
                first_effect_handle = handle;
            } else if (queued >= 2 && handle && handle == first_effect_handle) {
                pending_effect_wake = {0x822a0484u, ctx.r1.u32, handle};
            }
        } else if (lr == 0x8228fea4u && cs_addr == ctx.r30.u32 + 0x1770c0u && ctx.r31.u32 == ctx.r30.u32 + 0x60u) {
            const u32 handle = read_word(base + cs_addr - 8u);
            const u32 queued = ctx.r11.u32;
            if (!secondary_effect_lock && queued == 1 && handle) {
                secondary_effect_lock = cs_addr;
                secondary_effect_handle = handle;
            } else if (queued >= 2 && cs_addr == secondary_effect_lock && handle == secondary_effect_handle) {
                pending_effect_wake = {0x8228feb4u, ctx.r1.u32, handle};
            }
        }
    }
#endif
    const i32 count = static_cast<i32>(depth) - 2;
    std::memcpy(cs + 16, &count, 4);
    write_word(cs + 20, depth - 1);
    if (depth == 1) {
        __atomic_store_n(reinterpret_cast<u32*>(cs + 24), 0u, __ATOMIC_SEQ_CST);
        auto& bucket = waiters_for(cs);
        if (bucket.count.load(std::memory_order_seq_cst)) {
            BucketLock guard(bucket);
            bucket.notify();
        }
    }
    reached("RtlLeaveCriticalSection", ctx);
}

REX_EXTERN(__imp__XexCheckExecutablePrivilege) {
    const u32 privilege = ctx.r3.u32;
    const u32 flags = optional_word(base + image_header, 0x00030000);
    ctx.r3.u64 = privilege < 32 && ((flags >> privilege) & 1);
    reached("XexCheckExecutablePrivilege", ctx);
}

REX_EXTERN(__imp__XGetAVPack) {
    ctx.r3.u64 = 6; // HD AV mode, consistent with the Linux reference runtime.
    reached("XGetAVPack", ctx);
}

namespace { u8* find_event(u32 handle); }

REX_EXTERN(__imp__XamUserReadProfileSettings) {
    using namespace rex::kernel;
    KernelLock guard;
    const u32 count = ctx.r7.u32;
    const u32 output = ctx.r10.u32;
    if (!count || count > 32 || !ctx.r8.u32 || !ctx.r9.u32 || ctx.r5.u32) {
        ctx.r3.u64 = X_ERROR_INVALID_PARAMETER;
        return;
    }
    const u8* ids = checked(ctx.r8.u32, count * 4);
    u32 required = 8 + count * 40;
    for (u32 i = 0; i < count; ++i) {
        const u32 id = read_word(ids + 4 * i);
        if ((id >> 28) == 4 || (id >> 28) == 6) required += (id >> 16) & 0xfff;
    }
    u8* size = checked(ctx.r9.u32, 4);
    if (!output || read_word(size) < required) {
        write_word(size, required);
        ctx.r3.u64 = X_ERROR_INSUFFICIENT_BUFFER;
        return;
    }
    const u32 user = ctx.r4.u32 == 0xff ? 0 : ctx.r4.u32;
    const u32 result = user ? X_ERROR_NO_SUCH_USER : X_ERROR_SUCCESS;
    if (!user) {
        u8* buffer = checked(output, required);
        std::memset(buffer, 0, required);
        write_word(buffer, count);
        write_word(buffer + 4, output + 8);
        for (u32 i = 0; i < count; ++i) {
            const u32 id = read_word(ids + i * 4);
            u8* entry = buffer + 8 + i * 40;
            write_word(entry + 16, id);
            if (id >= 0x1004000c && id <= 0x1004000e) {
                write_word(entry, 1);
                entry[24] = 1;
                write_word(entry + 32, id == 0x1004000e ? 100 : 0);
            }
        }
    }
    const u32 async = read_word(checked(ctx.r1.u32 + 84, 4));
    ctx.r3.u64 = result;
    if (async) {
        u8* ov = checked(async, sizeof(XOVERLAPPED));
        if (read_word(ov + 16)) unbound("profile completion callback", ctx);
        write_word(ov + 4, 0);
        write_word(ov + 24, result);
        XOverlappedSetResult(ov, result);
        if (const u32 handle = read_word(ov + 12)) {
            u8* event = find_event(handle);
            if (!event) unbound("invalid profile completion event", ctx);
            write_word(event + 4, 1);
            guard.notify();
        }
        ctx.r3.u64 = X_ERROR_IO_PENDING;
    }
    reached("XamUserReadProfileSettings", ctx);
}

REX_EXTERN(__imp__XamGetSystemVersion) {
    ctx.r3.u64 = 0;
    reached("XamGetSystemVersion", ctx);
}

namespace { u8 xnet_startup_params[13]{}; }

REX_EXTERN(__imp__NetDll_XNetStartup) {
    KernelLock guard;
    if (ctx.r4.u32) {
        const u8* data = checked(ctx.r4.u32, sizeof(xnet_startup_params));
        if (data[0] != sizeof(xnet_startup_params)) {
            ctx.r3.u64 = 10022;
            return;
        }
        std::memcpy(xnet_startup_params, data, sizeof(xnet_startup_params));
    }
    ctx.r3.u64 = 0;
    reached("NetDll_XNetStartup", ctx);
}

REX_EXTERN(__imp__NetDll_XNetGetOpt) {
    KernelLock guard;
    if (ctx.r4.u32 != 1 || !ctx.r6.u32) {
        ctx.r3.u64 = 10022;
        return;
    }
    u8* size = checked(ctx.r6.u32, 4);
    if (read_word(size) < sizeof(xnet_startup_params)) {
        write_word(size, sizeof(xnet_startup_params));
        ctx.r3.u64 = 10040;
        return;
    }
    std::memcpy(checked(ctx.r5.u32, sizeof(xnet_startup_params)), xnet_startup_params, sizeof(xnet_startup_params));
    ctx.r3.u64 = 0;
}

REX_EXTERN(__imp__NetDll_XNetGetEthernetLinkStatus) {
    ctx.r3.u64 = 0;
}

REX_EXTERN(__imp__NetDll_XNetCleanup) {
    ctx.r3.u64 = 0;
}

REX_EXTERN(__imp__NetDll_WSAStartup) {
    if (ctx.r5.u32) {
        u8* data = checked(ctx.r5.u32, 400);
        std::memset(data, 0, 400);
        write_short(data, ctx.r4.u16);
        write_short(data + 390, 100);
        write_short(data + 392, 1024);
    }
    ctx.r3.u64 = 0;
    reached("NetDll_WSAStartup", ctx);
}

REX_EXTERN(__imp__XamContentGetLicenseMask) {
    if (ctx.r4.u32) unbound("unsupported asynchronous license query", ctx);
    write_word(checked(ctx.r3.u32, 4), 0);
    ctx.r3.u64 = 0;
    reached("XamContentGetLicenseMask", ctx);
}

REX_EXTERN(__imp__XGetGameRegion) {
    ctx.r3.u64 = 0xffff;
    reached("XGetGameRegion", ctx);
}

REX_EXTERN(__imp__XNotifyPositionUI) {
    reached("XNotifyPositionUI", ctx);
}

// The local player can sign in offline without a voice service or headset.
REX_EXTERN(__imp__XamVoiceIsActiveProcess) { ctx.r3.u64 = 0; }
REX_EXTERN(__imp__XamVoiceHeadsetPresent) { ctx.r3.u64 = 0; }
REX_EXTERN(__imp__XamVoiceClose) { ctx.r3.u64 = 0; }
REX_EXTERN(__imp__XamVoiceCreate) {
    if (ctx.r5.u32) write_word(checked(ctx.r5.u32, 4), 0);
    ctx.r3.u64 = rex::kernel::X_ERROR_ACCESS_DENIED;
}

namespace {
constexpr u64 offline_xuid = 0xb13ebabebabebabeull;
constexpr char offline_name[] = "User";
}

REX_EXTERN(__imp__XamUserGetXUID) {
    using namespace rex::kernel;
    if (!ctx.r5.u32) { ctx.r3.u64 = X_E_INVALIDARG; return; }
    u8* out = checked(ctx.r5.u32, 8);
    const bool found = !ctx.r3.u32 && (ctx.r4.u32 & 3);
    write_word(out, found ? static_cast<u32>(offline_xuid >> 32) : 0);
    write_word(out + 4, found ? static_cast<u32>(offline_xuid) : 0);
    ctx.r3.u64 = ctx.r3.u32 >= 4 ? X_E_INVALIDARG : found ? 0 : X_E_NO_SUCH_USER;
}

REX_EXTERN(__imp__XamUserGetSigninInfo) {
    using namespace rex::kernel;
    if (!ctx.r5.u32) { ctx.r3.u64 = X_E_INVALIDARG; return; }
    u8* out = checked(ctx.r5.u32, 40);
    std::memset(out, 0, 40);
    if (ctx.r3.u32) { ctx.r3.u64 = X_E_NO_SUCH_USER; return; }
    write_word(out, static_cast<u32>(offline_xuid >> 32));
    write_word(out + 4, static_cast<u32>(offline_xuid));
    write_word(out + 12, 1);
    std::memcpy(out + 24, offline_name, sizeof(offline_name));
    ctx.r3.u64 = 0;
}

REX_EXTERN(__imp__XamUserGetSigninState) {
    ctx.r3.u64 = ctx.r3.u32 == 0 ? 1 : 0; // Local offline profile.
    reached("XamUserGetSigninState", ctx);
}

REX_EXTERN(__imp__XamUserGetName) {
    using namespace rex::kernel;
    const u32 user = ctx.r3.u32;
    const u32 buf_addr = ctx.r4.u32;
    const u32 buf_len = ctx.r5.u32;
    if (user >= 4 || !buf_addr || !buf_len) {
        ctx.r3.u64 = X_ERROR_INVALID_PARAMETER;
    } else if (user != 0) {
        ctx.r3.u64 = X_ERROR_NO_SUCH_USER;
    } else {
        u8* out = checked(buf_addr, buf_len);
        const u32 copy_len = std::min<u32>(buf_len - 1, sizeof(offline_name) - 1);
        std::memcpy(out, offline_name, copy_len);
        out[copy_len] = 0;
        ctx.r3.u64 = 0;
    }
    reached("XamUserGetName", ctx);
}

REX_EXTERN(__imp__XMsgInProcessCall) {
    using namespace rex::kernel;
    const u32 message = ctx.r4.u32;
    if (ctx.r3.u32 != 0xfc) { ctx.r3.u64 = X_ERROR_NOT_FOUND; return; }
    switch (message) {
    case 0x58004: // Local logon ID
    case 0x58006: // NAT type
        if (!ctx.r5.u32 || (ctx.r6.u32 && ctx.r6.u32 != 4)) { ctx.r3.u64 = X_E_INVALIDARG; return; }
        write_word(checked(ctx.r5.u32,4),1);
        ctx.r3.u64 = X_E_SUCCESS;
        break;
    case 0x58007: // No remote service information in the offline profile.
        ctx.r3.u64 = 0x80151802;
        break;
    case 0x58037: // Initialize presence
    case 0x58046:
        ctx.r3.u64 = X_E_SUCCESS;
        break;
    default:
        ctx.r3.u64 = X_E_FAIL;
        break;
    }
    reached("XMsgInProcessCall",ctx);
}

REX_EXTERN(__imp__RtlInitAnsiString) {
    u8* target = checked(ctx.r3.u32, 8);
    const u32 source = ctx.r4.u32;
    u16 length = 0;
    if (source) {
        while (length < 0x7fff && *checked(source + length, 1)) ++length;
        if (length == 0x7fff) stop("guest ANSI string too long");
    }
    write_short(target, length);
    write_short(target + 2, source ? length + 1 : 0);
    write_word(target + 4, source);
    reached("RtlInitAnsiString", ctx);
}

REX_EXTERN(__imp__RtlNtStatusToDosError) {
    const u32 status = ctx.r3.u32;
    ctx.r3.u64 = rex::kernel::xboxkrnl::RtlNtStatusToDosError(status);
    reached("RtlNtStatusToDosError", ctx);
}

REX_EXTERN(__imp__ObOpenObjectByName) {
    KernelLock guard;
    char name[128];
    object_name(ctx.r3.u32, name);
    u8* out = checked(ctx.r6.u32, 4);
    ctx.r3.u64 = rex::kernel::X_STATUS_OBJECT_NAME_NOT_FOUND;
    const unsigned mc = mutant_count.load(std::memory_order_relaxed);
    for (unsigned i = 0; i < mc; ++i) {
        if (!std::strcmp(mutants[i].name, name)) {
            write_word(out, mutants[i].handle);
            ctx.r3.u64 = 0;
            break;
        }
    }
    reached("ObOpenObjectByName", ctx);
}

REX_EXTERN(__imp__NtCreateMutant) {
    KernelLock guard;
    const unsigned mc = mutant_count.load(std::memory_order_relaxed);
    if (mc == sizeof(mutants) / sizeof(*mutants)) stop("mutant table full");
    Mutant& mutant = mutants[mc];
    object_name(ctx.r4.u32, mutant.name);
    for (unsigned i = 0; i < mc; ++i)
        if (!std::strcmp(mutants[i].name, mutant.name)) stop("duplicate diagnostic mutant");
    mutant.handle = next_handle;
    const u32 init_owner = ctx.r5.u32 ? thread_address(ctx) : 0;
    mutant.owner.store(init_owner, std::memory_order_relaxed);
    mutant.waiters.store(0, std::memory_order_relaxed);
    mutant.depth = init_owner ? 1 : 0;
    write_word(checked(ctx.r3.u32, 4), next_handle);
    next_handle += 4;
    mutant_count.store(mc + 1, std::memory_order_release);
    ctx.r3.u64 = 0;
    reached("NtCreateMutant", ctx);
}

REX_EXTERN(__imp__KeQueryPerformanceFrequency) {
    ctx.r3.u64 = 50'000'000;
    reached("KeQueryPerformanceFrequency", ctx);
}

REX_EXTERN(__imp__FscSetCacheElementCount) {
    trace("OTOMEDIUS FILE CACHE hint=%u\n", ctx.r4.u32);
    ctx.r3.u64 = 0;
    reached("FscSetCacheElementCount", ctx);
}

REX_EXTERN(__imp__KeTlsAlloc) {
    KernelLock guard;
    ctx.r3.u64 = UINT32_MAX;
    if (tls_allocated != UINT64_MAX) {
        const u32 slot = __builtin_ctzll(~tls_allocated);
        tls_allocated |= u64{1} << slot;
        write_word(tls_slot(ctx, slot), 0);
        ctx.r3.u64 = slot;
    }
    reached("KeTlsAlloc", ctx);
}

REX_EXTERN(__imp__KeTlsSetValue) {
    const u32 slot = ctx.r3.u32;
    ctx.r3.u64 = slot < tls_slots;
    if (ctx.r3.u32) write_word(tls_slot(ctx, slot), ctx.r4.u32);
    reached("KeTlsSetValue", ctx);
}

REX_EXTERN(__imp__KeTlsGetValue) {
    const u32 slot = ctx.r3.u32;
    ctx.r3.u64 = slot < tls_slots ? read_word(tls_slot(ctx, slot)) : 0;
    reached("KeTlsGetValue", ctx);
}

// Dynamic XAM exports looked up during startup. These services report the
// same offline statuses as the Linux reference runtime.
struct XamExport {
    u32 ordinal;
    u32 result;
};
constexpr XamExport xam_exports[]{
    {0xaff, 0x807d0003}, {0xb00, rex::kernel::X_ERROR_FUNCTION_FAILED},
    {0xb0b, rex::kernel::X_ERROR_FUNCTION_FAILED}, {0xb10, rex::kernel::X_ERROR_FUNCTION_FAILED},
    {0x305, rex::kernel::X_ERROR_FUNCTION_FAILED}, {0x30b, rex::kernel::X_ERROR_FUNCTION_FAILED},
};

void xam_entry(PPCContext& ctx, u8*) {
    const u32 index = (ctx.last_indirect_target - xam_thunks) / 4;
    if (index >= sizeof(xam_exports) / sizeof(*xam_exports)) stop("invalid XAM thunk");
    ctx.r3.u64 = xam_exports[index].result;
}

REX_EXTERN(__imp__XexLoadImage) {
    u8* out = checked(ctx.r6.u32, 4);
    const u8* module_name = checked(ctx.r3.u32, sizeof("xam.xex"));
    if (std::memcmp(module_name, "xam.xex", sizeof("xam.xex")) != 0) {
        write_word(out, 0);
        ctx.r3.u64 = rex::kernel::X_STATUS_DLL_NOT_FOUND;
    } else {
        ++xam_references;
        // Offset 24 is the entry point of the synthetic loader record.
        // A kernel-supplied module has no title entry point to execute.
        write_word(base + xam_module + 24, 0);
        write_word(out, xam_module);
        ctx.r3.u64 = 0;
    }
    reached("XexLoadImage", ctx);
}

REX_EXTERN(__imp__XexGetModuleHandle) {
    KernelLock guard;
    u32 handle = 0;
    if (!ctx.r3.u32) {
        handle = read_word(base + loader_slot);
    } else {
        char name[32]{};
        for (unsigned i = 0; i < sizeof(name) - 1; ++i) {
            name[i] = *checked(ctx.r3.u32 + i, 1);
            if (!name[i]) break;
        }
        if (!strcasecmp(name, "xam.xex")) handle = xam_module;
        else if (!strcasecmp(name, "default.xex")) handle = read_word(base + loader_slot);
    }
    write_word(checked(ctx.r4.u32, 4), handle);
    ctx.r3.u64 = handle ? 0 : rex::kernel::X_ERROR_NOT_FOUND;
    reached("XexGetModuleHandle", ctx);
}

REX_EXTERN(__imp__XexGetProcedureAddress) {
    const u32 module = ctx.r3.u32;
    u8* out = checked(ctx.r5.u32, 4);
    write_word(out, 0);
    ctx.r3.u64 = rex::kernel::X_STATUS_INVALID_HANDLE;
    if (xam_references && module == xam_module) {
        ctx.r3.u64 = rex::kernel::X_STATUS_DRIVER_ENTRYPOINT_NOT_FOUND;
        for (u32 i = 0; i < sizeof(xam_exports) / sizeof(*xam_exports); ++i) {
            if (ctx.r4.u32 == xam_exports[i].ordinal) {
                write_word(out, xam_thunks + i * 4);
                ctx.r3.u64 = 0;
                break;
            }
        }
    }
    reached("XexGetProcedureAddress", ctx);
}

namespace {
struct GuestTimer {
    u64 due;
    u64 period;
};
GuestTimer timers[page / event_stride];

std::atomic<u32> event_waiters[page / event_stride]{};
std::atomic<u64> event_last_signal_tsc[page / event_stride]{};
static inline u64 fast_tsc() {
#if defined(__x86_64__)
    return __builtin_ia32_rdtsc();
#else
    return sceKernelGetProcessTime() * 1600ull;
#endif
}
constexpr u64 kSpinWindowCycles = 500ull * 1600ull;   // ~500 us on 1.6 GHz Jaguar
constexpr u64 kSpinDurationCycles = 60ull * 1600ull;  // ~60 us selective spin
constexpr unsigned kEventCondPool = 64;
pthread_cond_t event_cond_pool[kEventCondPool];
u64 event_cond_in_use = 0;
constexpr unsigned kEventEvfPool = 8;
OrbisKernelEventFlag event_evf_pool[kEventEvfPool]{};
u32 event_evf_in_use = 0;
struct WaitingEvents {
    u8* const* events;
    u32 count;
    bool wait_all;
    unsigned cond_slot;
    pthread_cond_t* cond;
    int evf_slot = -1;
    OrbisKernelEventFlag evf{};
    bool using_evf = false;
    WaitingEvents* prev{};
    WaitingEvents* next{};
    static inline WaitingEvents* head = nullptr;
    void update(bool waiting) {
        for (u32 i = 0; i < count; ++i) {
            const auto offset = events[i] - (guest_base + event_objects);
            if (offset >= 0 && offset < page && offset % event_stride == 0) {
                auto& refs = event_waiters[offset / event_stride];
                if (waiting) refs.fetch_add(1, std::memory_order_seq_cst);
                else refs.fetch_sub(1, std::memory_order_seq_cst);
            }
        }
    }
    WaitingEvents(u8* const* objects, u32 n, bool all = false) : events(objects), count(n), wait_all(all) {
        const u64 free_mask = ~event_cond_in_use;
        if (!free_mask) stop("event cond pool exhausted");
        cond_slot = static_cast<unsigned>(__builtin_ctzll(free_mask));
        event_cond_in_use |= (1ull << cond_slot);
        cond = &event_cond_pool[cond_slot];
        update(true);
        next = head;
        if (head) head->prev = this;
        head = this;
    }
    ~WaitingEvents() {
        if (prev) prev->next = next;
        else head = next;
        if (next) next->prev = prev;
        if (evf_slot >= 0) event_evf_in_use &= ~(1u << unsigned(evf_slot));
        event_cond_in_use &= ~(1ull << cond_slot);
        update(false);
    }
    bool watches(const u8* event) const {
        for (u32 i = 0; i < count; ++i)
            if (events[i] == event) return true;
        return false;
    }
    bool all_ready() const {
        for (u32 i = 0; i < count; ++i)
            if (!read_word(events[i] + 4)) return false;
        return true;
    }
    void wait() {
#ifdef OTOMEDIUS_GNM
        WorkerWaitScope wscope;
#endif
        if (evf_slot < 0) {
            const u32 evf_free = (~event_evf_in_use) & ((1u << kEventEvfPool) - 1u);
            if (evf_free) {
                const unsigned es = static_cast<unsigned>(__builtin_ctz(evf_free));
                if (event_evf_pool[es]) {
                    event_evf_in_use |= (1u << es);
                    evf_slot = int(es);
                    evf = event_evf_pool[es];
                }
            }
        }
        if (evf) {
            sceKernelClearEventFlag(evf, ~1ull);
            using_evf = true;
            if (pthread_mutex_unlock(&kernel_lock)) stop("event evf unlock failed");
            sceKernelWaitEventFlag(evf, 1,
                ORBIS_KERNEL_EVF_WAITMODE_OR | ORBIS_KERNEL_EVF_WAITMODE_CLEAR_PAT,
                nullptr, nullptr);
            if (pthread_mutex_lock(&kernel_lock)) stop("event evf relock failed");
            using_evf = false;
            return;
        }
        if (pthread_cond_wait(cond, &kernel_lock)) stop("event wait failed");
    }
    bool wait_until(const timespec& deadline) {
#ifdef OTOMEDIUS_GNM
        WorkerWaitScope wscope;
#endif
        const int result = pthread_cond_timedwait(cond, &kernel_lock, &deadline);
        if (result && result != ETIMEDOUT) stop("event timed wait failed");
        return result == 0;
    }
};
struct PendingEvfWakes {
    OrbisKernelEventFlag flags[kEventEvfPool]{};
    unsigned count = 0;
    void add(OrbisKernelEventFlag f) {
        if (f && count < kEventEvfPool) flags[count++] = f;
    }
    void flush() const {
        for (unsigned i = 0; i < count; ++i) sceKernelSetEventFlag(flags[i], 1);
    }
};
void notify_event_collect(const u8* event, PendingEvfWakes& wakes) {
    for (WaitingEvents* w = WaitingEvents::head; w; w = w->next) {
        if (w->watches(event)) {
            if (w->wait_all && !w->all_ready()) continue;
            if (w->using_evf) wakes.add(w->evf);
            else if (pthread_cond_signal(w->cond)) stop("event wake failed");
        }
    }
}
void notify_event(const u8* event) {
    for (WaitingEvents* w = WaitingEvents::head; w; w = w->next) {
        if (w->watches(event)) {
            if (w->wait_all && !w->all_ready()) continue;
            if (w->using_evf) sceKernelSetEventFlag(w->evf, 1);
            else if (pthread_cond_signal(w->cond)) stop("event wake failed");
        }
    }
}
void notify_all_events() {
    for (WaitingEvents* w = WaitingEvents::head; w; w = w->next) {
        if (w->using_evf) sceKernelSetEventFlag(w->evf, 1);
        else if (pthread_cond_signal(w->cond)) stop("event wake all failed");
    }
}

static u16 event_slot_hint[256]{};

u32 allocate_event(u8 type, u32 initial) {
    unsigned slot = 0;
    while (slot < event_count && (event_handle_table[slot] || event_waiters[slot].load(std::memory_order_relaxed))) ++slot;
    if (slot == std::size(event_handle_table)) stop("event table full");
    if (!event_count) {
        commit(event_objects, page);
        events_mapped = true;
    }
    if (slot == event_count) ++event_count;
    timers[slot] = {};
    const u32 address = event_objects + slot * event_stride;
    u8* event = guest_base + address;
    std::memset(event,0,event_stride);
    event[0] = type;
    event[2] = 4;
    write_word(event + 4, initial);
    write_word(event + 8, address + 8);
    write_word(event + 12, address + 8);
    const u32 handle = next_handle;
    event_handle_table[slot] = handle;
    event_slot_hint[(handle >> 2) & 255u] = u16(slot);
    next_handle += 4;
    return handle;
}
} // namespace

REX_EXTERN(__imp__NtCreateEvent) {
    KernelLock guard;
    u8* out = checked(ctx.r3.u32, 4);
    if (ctx.r4.u32 || ctx.r5.u32 > 1 || ctx.r6.u32 > 1) stop("unsupported event arguments");
    write_word(out, allocate_event(ctx.r5.u8, ctx.r6.u32));
    ctx.r3.u64 = 0;
    reached("NtCreateEvent", ctx);
}

namespace {
Worker* find_worker(u32 id, bool by_address = false) {
    for (u32 i = 0; i < worker_count.load(); ++i)
        if ((by_address ? workers[i].object() == id : !workers[i].handle_closed && workers[i].handle == id)) return &workers[i];
    return nullptr;
}

int find_event_slot(u32 handle) {
    if (!handle) return -1;
    const u32 h = (handle >> 2) & 255u;
    const unsigned hint = event_slot_hint[h];
    if (hint < event_count && event_handle_table[hint] == handle) return int(hint);
    for (unsigned i = 0; i < event_count; ++i) {
        if (event_handle_table[i] == handle) {
            event_slot_hint[h] = u16(i);
            return int(i);
        }
    }
    return -1;
}

u8* find_event(u32 handle) {
    const int slot = find_event_slot(handle);
    return slot >= 0 ? (guest_base + event_objects + unsigned(slot) * event_stride) : nullptr;
}

struct NotifyListener { u32 handle; u32 pending; };
NotifyListener notify_listeners[8];
bool sent_startup_notifications;
constexpr u32 startup_notices[][2]{
    {0x09, 1}, {0x09, 0}, {0x0a, 1}, {0x0a, 1},
    {0x12, 0}, {0x12, 0}, {0x13, 0}, {0x13, 0},
};

NotifyListener* find_listener(u32 handle) {
    if (handle) for (auto& listener : notify_listeners)
        if (listener.handle == handle) return &listener;
    return nullptr;
}

PPCFunc* title_function(u32 address) {
    const u64 offset = u64(address) - REX_CODE_BASE;
    if ((offset & 3) || offset >= REX_CODE_SIZE) return nullptr;
    return REX_LOOKUP_FUNC(guest_base, address);
}

void observe_workers() {
    if (worker_checkpoint || worker_count.load() < 3) return;
    for (unsigned i = 0; i < 3; ++i) {
        const Worker& worker = workers[i];
        if (!worker.entered || !worker.resumed_by_title || !worker.wait_handle) return;
    }
    worker_checkpoint = true;
    trace("OTOMEDIUS WORKER CHECKPOINT PASS workers=3 waiting=3");
}

void finish_worker(Worker& worker, u32 status, KernelLock& guard) {
    using namespace rex::kernel;
    u8* object = guest_base + worker.object();
    object[offsetof(X_KTHREAD,terminated)] = 1;
    object[offsetof(X_KTHREAD,thread_state)] = kKThreadStateTerminated;
    write_word(object + offsetof(X_KTHREAD,exit_status), status);
    write_word(object + 4,1);
    worker.finished = true;
    notify_event(object);
}

u8* find_wait_object(u32 handle) {
    if (auto* event = find_event(handle)) return event;
    if (auto* worker = find_worker(handle)) return guest_base + worker->object();
    return nullptr;
}

void* worker_entry(void* argument) {
    auto& worker = *static_cast<Worker*>(argument);
    PPCContext ctx{};
    ctx.fpscr.InitHost();
    ctx.r1.u64 = worker.tls() - 0xa0;
    ctx.r13.u64 = worker.pcr();
    ctx.r3.u64 = worker.startup ? worker.entry : worker.argument;
    ctx.r4.u64 = worker.argument;
    ctx.lr = 0xbcbcbcbc;
    ctx.vscr.nj = 1;
#ifdef OTOMEDIUS_GNM
    const int worker_slot = int(&worker - workers);
    if (worker_slot >= 0 && worker_slot < int(kMaxSampledWorkers)) {
        g_tls_worker_slot = worker_slot;
        g_worker_waiting[worker_slot].store(false, std::memory_order_relaxed);
        g_worker_ctx[worker_slot].store(&ctx, std::memory_order_release);
    }
#endif
    {
        KernelLock guard;
        while (worker.suspended) guard.wait();
        worker.entered = true;
        trace("OTOMEDIUS WORKER ENTER handle=%08x entry=%08x pcr=%08x\n",
                    worker.handle, worker.entry, worker.pcr());
    }
    title_function(worker.startup ? worker.startup : worker.entry)(ctx, guest_base);
#ifdef OTOMEDIUS_GNM
    if (worker_slot >= 0 && worker_slot < int(kMaxSampledWorkers)) {
        g_worker_ctx[worker_slot].store(nullptr, std::memory_order_release);
        g_worker_waiting[worker_slot].store(false, std::memory_order_relaxed);
    }
#endif
    {
        KernelLock guard;
        finish_worker(worker, ctx.r3.u32, guard);
    }
    return nullptr;
}

void set_cpu(Worker& worker, u8 cpu) {
    worker.cpu = cpu;
    guest_base[worker.pcr() + 0x10c] = cpu;
    guest_base[worker.object() + offsetof(rex::kernel::X_KTHREAD, current_cpu)] = cpu;
    write_word(guest_base + worker.pcr() + 0x110, u32{1} << cpu);
}
} // namespace

REX_EXTERN(__imp__ExCreateThread) {
    KernelLock guard;
    static u32 next_thread_id = 2;
    const unsigned active = worker_count.load();
    unsigned index = active;
    bool recycled = false;
    for (unsigned i = 0; i < active; ++i) {
        if (workers[i].finished && workers[i].handle_closed && !workers[i].references) {
            index = i;
            recycled = true;
            break;
        }
    }
    const u32 flags = ctx.r9.u32;
    const u8 affinity = static_cast<u8>(flags >> 24);
    if (index >= worker_capacity || (flags & 0x00fffffe) || (affinity & ~0x3f) ||
        ctx.r4.u32 > worker_stack_size ||
        !title_function(ctx.r7.u32) || (ctx.r6.u32 && !title_function(ctx.r6.u32))) {
        unsigned fin = 0, closed = 0;
        for (unsigned i = 0; i < active; ++i) {
            fin += workers[i].finished;
            closed += workers[i].handle_closed;
        }
        trace("OTOMEDIUS THREAD count=%u fin=%u closed=%u stack=%08x startup=%08x entry=%08x flags=%08x\n",
                    index, fin, closed, ctx.r4.u32, ctx.r6.u32, ctx.r7.u32, flags);
        stop("unsupported guest thread parameters", 1, u32(ctx.lr));
    }
    u8* handle = ctx.r3.u32 ? checked(ctx.r3.u32, 4) : nullptr;
    u8* thread_id = ctx.r5.u32 ? checked(ctx.r5.u32, 4) : nullptr;
    Worker& worker = workers[index];
    worker = {};
    worker.address = worker_base + index * worker_stride;
    worker.handle = next_handle;
    next_handle += 4;
    worker.entry = ctx.r7.u32;
    worker.argument = ctx.r8.u32;
    worker.startup = ctx.r6.u32;
    worker.suspended = flags & 1;
    if (recycled) {
        std::memset(base + worker.address, 0, page);
        std::memset(base + worker.stack(), 0, worker_stack_mapping);
    } else {
        commit(worker.address, page);
        commit(worker.stack(), worker_stack_mapping);
    }
    u8* pcr = base + worker.pcr();
    write_word(pcr, worker.tls());
    write_word(pcr + 0x34, worker.pcr());
    write_word(pcr + 0x70, worker.tls());
    write_word(pcr + 0x74, worker.stack());
    write_word(pcr + 0x100, worker.object());
    write_word(pcr + 0x2a8, worker.pcr() + 0x100);
    u8* object = base + worker.object();
    using Thread = rex::kernel::X_KTHREAD;
    object[0] = rex::kernel::kDispatcherThread;
    object[offsetof(Thread, process_type)] = rex::kernel::kXProcTypeUser;
    object[offsetof(Thread, process_type_dup)] = rex::kernel::kXProcTypeUser;
    object[offsetof(Thread, suspend_count)] = worker.suspended;
    write_word(object + offsetof(Thread, stack_base), worker.tls());
    write_word(object + offsetof(Thread, stack_limit), worker.stack());
    write_word(object + offsetof(Thread, tls_address), worker.tls());
    write_word(object + offsetof(Thread, prcb), worker.pcr() + 0x100);
    write_word(object + offsetof(Thread, prcb_alias), worker.pcr() + 0x100);
    const u32 tid = next_thread_id++;
    write_word(object + offsetof(Thread, thread_id), tid);
    write_word(object + offsetof(Thread, start_address), worker.entry);
    write_word(object + offsetof(Thread, creation_flags), flags);
    const u8 cpu = affinity ? static_cast<u8>(std::bit_width(affinity) - 1) :
                              *checked(ctx.r13.u32 + 0x10c, 1);
    set_cpu(worker, cpu);
    if (!recycled) worker_count = index + 1;
    {
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 1u << 20);
        const int rc = pthread_create(&worker.host_thread, &attr, worker_entry, &worker);
        pthread_attr_destroy(&attr);
        if (rc || pthread_detach(worker.host_thread)) stop("host worker creation failed");
    }
    if (handle) write_word(handle, worker.handle);
    if (thread_id) write_word(thread_id, tid);
    ctx.r3.u64 = 0;
    reached("ExCreateThread", ctx);
}

REX_EXTERN(__imp__ExTerminateThread) {
    {
        KernelLock guard;
        auto* worker = find_worker(thread_address(ctx),true);
        if (!worker) unbound("termination outside a guest worker",ctx);
        finish_worker(*worker,ctx.r3.u32,guard);
        reached("ExTerminateThread",ctx);
    }
    pthread_exit(nullptr);
}

REX_EXTERN(__imp__ObReferenceObjectByHandle) {
    KernelLock guard;
    const bool current = ctx.r3.u32 == 0xfffffffe;
    Worker* worker = current ? find_worker(thread_address(ctx), true) : find_worker(ctx.r3.u32);
    const u32 object = worker ? worker->object() : current ? thread_address(ctx) : 0;
    if (!object || (ctx.r4.u32 && ctx.r4.u32 != 0x30002000)) {
        ctx.r3.u64 = rex::kernel::X_STATUS_INVALID_HANDLE;
    } else {
        if (ctx.r5.u32) write_word(checked(ctx.r5.u32, 4), object);
        if (worker) ++worker->references;
        ctx.r3.u64 = 0;
    }
    reached("ObReferenceObjectByHandle", ctx);
}

REX_EXTERN(__imp__ObDereferenceObject) {
    KernelLock guard;
    if (auto* worker = find_worker(ctx.r3.u32, true); worker && worker->references)
        --worker->references;
    else if (ctx.r3.u32 != main_thread_object) unbound("unsupported object dereference", ctx);
    ctx.r3.u64 = 0;
    reached("ObDereferenceObject", ctx);
}

REX_EXTERN(__imp__KeQueryBasePriorityThread) {
    KernelLock guard;
    const Worker* worker = find_worker(ctx.r3.u32,true);
    if (worker) ctx.r3.u64 = worker->priority;
    else if (ctx.r3.u32 == main_thread_object)
        ctx.r3.u64 = base[main_thread_object + offsetof(rex::kernel::X_KTHREAD, priority)];
    else ctx.r3.u64 = 0;
    reached("KeQueryBasePriorityThread",ctx);
}

REX_EXTERN(__imp__KeSetBasePriorityThread) {
    KernelLock guard;
    Worker* worker = find_worker(ctx.r3.u32, true);
    if (!worker && ctx.r3.u32 != main_thread_object) unbound("unsupported priority thread", ctx);
    u8& stored = base[ctx.r3.u32 + offsetof(rex::kernel::X_KTHREAD, priority)];
    const i32 priority = ctx.r4.s32;
    ctx.r3.u64 = worker ? worker->priority : stored;
    stored = std::clamp(priority,0,31);
    if (worker) worker->priority = stored;
    reached("KeSetBasePriorityThread", ctx);
}

REX_EXTERN(__imp__KeEnterCriticalRegion) {
    u8* count = checked(thread_address(ctx) + offsetof(rex::kernel::X_KTHREAD, apc_disable_count), 4);
    write_word(count, read_word(count) - 1);
    reached("KeEnterCriticalRegion", ctx);
}

REX_EXTERN(__imp__KeLeaveCriticalRegion) {
    u8* count = checked(thread_address(ctx) + offsetof(rex::kernel::X_KTHREAD, apc_disable_count), 4);
    const u32 previous = read_word(count);
    if (!previous) unbound("unbalanced guest critical region", ctx);
    write_word(count, previous + 1);
    reached("KeLeaveCriticalRegion", ctx);
}

REX_EXTERN(__imp__KeSetAffinityThread) {
    KernelLock guard;
    Worker* worker = find_worker(ctx.r3.u32, true);
    const u32 mask = ctx.r4.u32;
    if (!worker || !mask || (mask & ~0x3fu)) stop("unsupported thread affinity");
    if (ctx.r5.u32) write_word(checked(ctx.r5.u32, 4), u32{1} << worker->cpu);
    set_cpu(*worker, static_cast<u8>(__builtin_ctz(mask)));
    ctx.r3.u64 = 0;
    reached("KeSetAffinityThread", ctx);
}

REX_EXTERN(__imp__NtSuspendThread) {
    KernelLock guard;
    const u32 current = thread_address(ctx);
    Worker* worker = ctx.r3.u32 == 0xfffffffe ? find_worker(current,true) : find_worker(ctx.r3.u32);
    if (ctx.r4.u32) write_word(checked(ctx.r4.u32,4), worker ? worker->suspended : 0);
    if (!worker) ctx.r3.u64 = rex::kernel::X_STATUS_INVALID_HANDLE;
    else if (worker->finished) ctx.r3.u64 = rex::kernel::X_STATUS_THREAD_IS_TERMINATING;
    else if (worker->suspended == 127) ctx.r3.u64 = 0xc000004a; // STATUS_SUSPEND_COUNT_EXCEEDED
    else {
        if (worker->entered && !worker->suspended && worker->object() != current)
            unbound("external suspend of running guest thread",ctx);
        base[worker->object() + offsetof(rex::kernel::X_KTHREAD,suspend_count)] = ++worker->suspended;
        reached("NtSuspendThread",ctx);
        while (worker->object() == current && worker->suspended) guard.wait();
        ctx.r3.u64 = 0;
    }
}

REX_EXTERN(__imp__NtResumeThread) {
    KernelLock guard;
    Worker* worker = find_worker(ctx.r3.u32);
    if (ctx.r4.u32) write_word(checked(ctx.r4.u32, 4), worker ? worker->suspended : 0);
    if (!worker) {
        ctx.r3.u64 = rex::kernel::X_STATUS_INVALID_HANDLE;
    } else {
        if (worker->suspended) --worker->suspended;
        worker->resumed_by_title = true;
        base[worker->object() + offsetof(rex::kernel::X_KTHREAD, suspend_count)] = worker->suspended;
        ctx.r3.u64 = 0;
        guard.notify();
        observe_workers();
    }
    reached("NtResumeThread", ctx);
}

namespace {
u64 realtime_ticks() {
    timespec now{};
    if (clock_gettime(CLOCK_REALTIME, &now)) stop("timer clock unavailable");
    return u64(now.tv_sec) * 10'000'000 + now.tv_nsec / 100;
}

GuestTimer* event_timer(u8* event) {
    if (event[0] != rex::kernel::kDispatcherManualResetTimer &&
        event[0] != rex::kernel::kDispatcherAutoResetTimer) return nullptr;
    const auto offset = event - (guest_base + event_objects);
    if (offset < 0 || offset >= page || offset % event_stride) return nullptr;
    return timers + offset / event_stride;
}

u32 wait_events(u8* const*, u32, bool, u32, PPCContext&, KernelLock&);
}

REX_EXTERN(__imp__KeQuerySystemTime) {
    if (ctx.r3.u32) {
        const u64 ticks = realtime_ticks() + 11644473600ull * 10'000'000;
        u8* out = checked(ctx.r3.u32,8);
        write_word(out,ticks >> 32);
        write_word(out+4,u32(ticks));
    }
    reached("KeQuerySystemTime",ctx);
}

REX_EXTERN(__imp__RtlTimeToTimeFields) {
    using namespace std::chrono;
    const u8* in = checked(ctx.r3.u32,8);
    const u64 ms = ((u64(read_word(in)) << 32) | read_word(in+4)) / 10000;
    const sys_days date = sys_days{year{1601}/1/1} + days(ms / 86400000);
    const year_month_day ymd{date};
    const hh_mm_ss clock{milliseconds(ms % 86400000)};
    const u16 fields[]{u16(int(ymd.year())),u16(unsigned(ymd.month())),u16(unsigned(ymd.day())),
                       u16(clock.hours().count()),u16(clock.minutes().count()),u16(clock.seconds().count()),
                       u16(clock.subseconds().count()),u16(weekday(date).c_encoding())};
    u8* out = checked(ctx.r4.u32,16);
    for (unsigned i=0; i<8; ++i) write_short(out+2*i, fields[i]);
    reached("RtlTimeToTimeFields",ctx);
}

REX_EXTERN(__imp__RtlTimeFieldsToTime) {
    using namespace std::chrono;
    const u8* in = checked(ctx.r3.u32,16);
    const int yr = read_short(in);
    const unsigned mo = read_short(in+2), d = read_short(in+4), h = read_short(in+6),
                   m = read_short(in+8), sec = read_short(in+10), ms = read_short(in+12);
    ctx.r3.u64 = 0;
    const year_month_day ymd{year(yr),month(mo),day(d)};
    if (yr < 1601 || yr > 30828 || mo > 12 || d > 31 || !ymd.ok() || h>23 || m>59 || sec>59 || ms>999) return;
    const u64 elapsed = (sys_days(ymd)-sys_days{year{1601}/1/1}).count();
    const u64 ticks = ((((elapsed*24+h)*60+m)*60+sec)*1000+ms)*10000;
    u8* out = checked(ctx.r4.u32,8);
    write_word(out,ticks >> 32);
    write_word(out+4,u32(ticks));
    ctx.r3.u64 = 1;
    reached("RtlTimeFieldsToTime",ctx);
}

REX_EXTERN(__imp__NtCreateTimer) {
    KernelLock guard;
    if (ctx.r4.u32 || ctx.r5.u32 > 1) unbound("unsupported timer arguments", ctx);
    const u32 handle = allocate_event(rex::kernel::kDispatcherManualResetTimer + ctx.r5.u32, 0);
    write_word(checked(ctx.r3.u32, 4), handle);
    ctx.r3.u64 = 0;
    reached("NtCreateTimer", ctx);
}

REX_EXTERN(__imp__NtSetTimerEx) {
    KernelLock guard;
    u8* event = find_event(ctx.r3.u32);
    auto* timer = event ? event_timer(event) : nullptr;
    if (!timer) { ctx.r3.u64 = rex::kernel::X_STATUS_INVALID_HANDLE; return; }
    if (ctx.r5.u32 || ctx.r8.u32 || ctx.r10.u32) unbound("unsupported timer callback or wake request", ctx);
    const u8* value = checked(ctx.r4.u32, 8);
    const u64 ticks = u64(read_word(value)) << 32 | read_word(value + 4);
    constexpr u64 epoch = 11644473600ull * 10'000'000;
    timer->due = ticks >> 63 ? realtime_ticks() + (0 - ticks) : ticks > epoch ? ticks - epoch : 1;
    timer->period = u64(ctx.r9.u32) * 10000;
    write_word(event + 4, 0);
    notify_event(event);
    ctx.r3.u64 = 0;
    reached("NtSetTimerEx", ctx);
}

REX_EXTERN(__imp__NtCancelTimer) {
    KernelLock guard;
    u8* event = find_event(ctx.r3.u32);
    auto* timer = event ? event_timer(event) : nullptr;
    if (!timer) { ctx.r3.u64 = rex::kernel::X_STATUS_INVALID_HANDLE; return; }
    if (ctx.r4.u32) write_word(checked(ctx.r4.u32, 4), 0);
    *timer = {};
    notify_event(event);
    ctx.r3.u64 = 0;
    reached("NtCancelTimer", ctx);
}

REX_EXTERN(__imp__NtWaitForSingleObjectEx) {
#ifdef OTOMEDIUS_GNM
    if (ctx.r13.u32 == pcr_address && deferred_effect_mask) flush_deferred_effect_wakes();
#endif
    const u32 handle = ctx.r3.u32;
    if (ctx.r4.u32 > 1 || ctx.r5.u32 > 1)
        stop("unsupported event wait", 1, u32(ctx.lr));
    // Lock-free Dekker CAS fast-path for Mutants (never touches global kernel_lock).
    {
        const unsigned mc = mutant_count.load(std::memory_order_acquire);
        for (unsigned i = 0; i < mc; ++i) {
            Mutant& mutant = mutants[i];
            if (mutant.handle != handle) continue;
            const u32 owner = thread_address(ctx);
            u32 expected = 0;
            if (mutant.owner.compare_exchange_strong(expected, owner, std::memory_order_acquire, std::memory_order_relaxed)) {
                mutant.depth = 1;
                ctx.r3.u64 = 0;
                reached("NtWaitForSingleObjectEx", ctx);
                return;
            }
            if (expected == owner) {
                ++mutant.depth;
                ctx.r3.u64 = 0;
                reached("NtWaitForSingleObjectEx", ctx);
                return;
            }
            if (pthread_mutex_lock(&mutant.mutex)) stop("mutant lock failed");
            mutant.waiters.fetch_add(1, std::memory_order_seq_cst);
            for (;;) {
                expected = 0;
                if (mutant.owner.compare_exchange_strong(expected, owner, std::memory_order_acquire, std::memory_order_relaxed))
                    break;
                if (pthread_cond_wait(&mutant.cond, &mutant.mutex)) stop("mutant wait failed");
            }
            mutant.waiters.fetch_sub(1, std::memory_order_relaxed);
            pthread_mutex_unlock(&mutant.mutex);
            mutant.depth = 1;
            ctx.r3.u64 = 0;
            reached("NtWaitForSingleObjectEx", ctx);
            return;
        }
    }
    KernelLock guard;
    Worker* thread = find_worker(thread_address(ctx), true);
    u8* event = find_wait_object(handle);
    reached("NtWaitForSingleObjectEx", ctx);
    if (!event) stop("unsupported wait handle", 1, u32(ctx.lr));
    if (thread && !read_word(event + 4)) {
        thread->wait_handle = handle;
        observe_workers();
    }
    ctx.r3.u64 = wait_events(&event, 1, false, ctx.r6.u32, ctx, guard);
    if (thread) thread->wait_handle = 0;
}

namespace {
timespec dispatcher_deadline(u32 timeout_addr, PPCContext& ctx) {
    timespec deadline{};
    if (timeout_addr) {
        const u8* value = checked(timeout_addr, 8);
        const u64 ticks = (u64(read_word(value)) << 32) | read_word(value + 4);
        const u64 relative = 0 - ticks;
        if (relative > 36'000'000'000ull || clock_gettime(CLOCK_REALTIME, &deadline))
            unbound("unsupported dispatcher deadline", ctx);
        const u64 ns = deadline.tv_nsec + relative * 100;
        deadline.tv_sec += ns / 1'000'000'000;
        deadline.tv_nsec = ns % 1'000'000'000;
    }
    return deadline;
}

u32 wait_events(u8* const* events, u32 count, bool all, u32 timeout_addr,
                PPCContext& ctx, KernelLock& guard) {
    using namespace rex::kernel;
#ifdef OTOMEDIUS_GNM
    MainPhaseScope phase_scope(ctx.r13.u32 == pcr_address, 2);
#endif
    if (all) {
        for (u32 i = 1; i < count; ++i)
            for (u32 j = 0; j < i; ++j)
                if (events[i] == events[j]) return X_STATUS_INVALID_PARAMETER;
    }
    // Fast-path: return immediately if already signaled without constructing WaitingEvents.
    {
        u32 ready = 0;
        for (u32 i = 0; i < count; ++i) {
            if (read_word(events[i] + 4)) {
                ++ready;
                if (!all) {
                    if (events[i][0] == kDispatcherAutoResetEvent || events[i][0] == kDispatcherAutoResetTimer || events[i][0] == kDispatcherSemaphore)
                        write_word(events[i] + 4, read_word(events[i] + 4) - 1);
                    return i;
                }
            }
        }
        if (all && ready == count) {
            for (u32 i = 0; i < count; ++i)
                if (events[i][0] == kDispatcherAutoResetEvent || events[i][0] == kDispatcherAutoResetTimer || events[i][0] == kDispatcherSemaphore)
                    write_word(events[i] + 4, read_word(events[i] + 4) - 1);
            return X_STATUS_SUCCESS;
        }
    }
#ifdef OTOMEDIUS_GNM
    // Zero-syscall rdtsc selective brief spin (~60us) ONLY for worker threads on
    // recently-active auto-reset events (<500us since last signal).
    if (count == 1 && !timeout_addr && ctx.r13.u32 != pcr_address &&
        events[0][0] == kDispatcherAutoResetEvent) {
        const auto offset = events[0] - (guest_base + event_objects);
        if (offset >= 0 && offset < page && offset % event_stride == 0) {
            const u64 now = fast_tsc();
            const u64 last = event_last_signal_tsc[offset / event_stride].load(std::memory_order_relaxed);
            if (last && now - last < kSpinWindowCycles) {
                guard.release();
                const u64 spin_until = now + kSpinDurationCycles;
                const auto* sig = reinterpret_cast<const u32*>(events[0] + 4);
                for (;;) {
                    if (__atomic_load_n(sig, __ATOMIC_ACQUIRE)) break;
                    for (int k = 0; k < 32; ++k) _mm_pause();
                    if (__atomic_load_n(sig, __ATOMIC_ACQUIRE)) break;
                    if (fast_tsc() >= spin_until) break;
                }
                guard.acquire();
                if (read_word(events[0] + 4)) {
                    write_word(events[0] + 4, 0);
                    return 0;
                }
            }
        }
    }
#endif
    WaitingEvents pins(events, count, all);
    const timespec deadline = dispatcher_deadline(timeout_addr, ctx);
    const u64 timeout = timeout_addr ? u64(deadline.tv_sec) * 10000000 + deadline.tv_nsec / 100 : 0;
    for (;;) {
        u64 wake = timeout;
        u32 ready = 0;
        for (u32 i = 0; i < count; ++i) {
            if (auto* timer = event_timer(events[i]); timer && timer->due) {
                const u64 now = realtime_ticks();
                if (now >= timer->due) {
                    write_word(events[i] + 4, 1);
                    timer->due = timer->period ? now + timer->period - (now - timer->due) % timer->period : 0;
                }
                if (timer->due && (!wake || timer->due < wake)) wake = timer->due;
            }
            if (read_word(events[i] + 4)) {
                ++ready;
                if (!all) {
                    if (events[i][0] == kDispatcherAutoResetEvent || events[i][0] == kDispatcherAutoResetTimer || events[i][0] == kDispatcherSemaphore)
                        write_word(events[i] + 4, read_word(events[i] + 4) - 1);
                    return i;
                }
            }
        }
        if (all && ready == count) {
            for (u32 i = 0; i < count; ++i)
                if (events[i][0] == kDispatcherAutoResetEvent || events[i][0] == kDispatcherAutoResetTimer || events[i][0] == kDispatcherSemaphore)
                    write_word(events[i] + 4, read_word(events[i] + 4) - 1);
            return X_STATUS_SUCCESS;
        }
        if (timeout && realtime_ticks() >= timeout) return X_STATUS_TIMEOUT;
        if (wake) {
            timespec next{static_cast<time_t>(wake / 10000000), static_cast<long>(wake % 10000000 * 100)};
            const u64 wt0 = thread_address(ctx) == main_thread_object ? sceKernelGetProcessTime() : 0;
            pins.wait_until(next);
            if (wt0) main_wait_us.fetch_add(sceKernelGetProcessTime() - wt0, std::memory_order_relaxed);
        } else {
            const u64 wt0 = thread_address(ctx) == main_thread_object ? sceKernelGetProcessTime() : 0;
            pins.wait();
            if (wt0) main_wait_us.fetch_add(sceKernelGetProcessTime() - wt0, std::memory_order_relaxed);
        }
    }
}
} // namespace

REX_EXTERN(__imp__KeWaitForSingleObject) {
#ifdef OTOMEDIUS_GNM
    if (ctx.r13.u32 == pcr_address && deferred_effect_mask) flush_deferred_effect_wakes();
#endif
    using namespace rex::kernel;
    KernelLock guard;
    u8* event = checked(ctx.r3.u32, sizeof(X_DISPATCH_HEADER));
    const u32 timeout_addr = ctx.r7.u32;
    if ((event[0] > kDispatcherAutoResetEvent && event[0] != kDispatcherThread) || ctx.r5.u32 > 1 || ctx.r6.u32)
        unbound("unsupported dispatcher wait", ctx);
    const timespec deadline = dispatcher_deadline(timeout_addr, ctx);
    WaitingEvents pin(&event,1);
    reached("KeWaitForSingleObject", ctx);
    while (!read_word(event + 4)) {
        const u64 wt0 = thread_address(ctx) == main_thread_object ? sceKernelGetProcessTime() : 0;
        if (!timeout_addr) {
            pin.wait();
            if (wt0) main_wait_us.fetch_add(sceKernelGetProcessTime() - wt0, std::memory_order_relaxed);
        } else {
            const bool woken = pin.wait_until(deadline);
            if (wt0) main_wait_us.fetch_add(sceKernelGetProcessTime() - wt0, std::memory_order_relaxed);
            if (!woken && !read_word(event + 4)) {
                ctx.r3.u64 = X_STATUS_TIMEOUT;
                return;
            }
        }
    }
    if (event[0] == kDispatcherAutoResetEvent) write_word(event + 4, 0);
    ctx.r3.u64 = X_STATUS_SUCCESS;
}

REX_EXTERN(__imp__KeDelayExecutionThread) {
#ifdef OTOMEDIUS_GNM
    MainPhaseScope phase_scope(ctx.r13.u32 == pcr_address, 6);
#endif
    if (ctx.r3.u32 > 1 || ctx.r4.u32 > 1) unbound("unsupported guest delay mode", ctx);
    const u8* interval = checked(ctx.r5.u32, 8);
    const u64 guest_ticks = (u64(read_word(interval)) << 32) | read_word(interval + 4);
    u64 ticks;
    if (guest_ticks >> 63) {
        ticks = 0 - guest_ticks;
    } else if (guest_ticks) {
        constexpr u64 windows_epoch_seconds = 11'644'473'600ull;
        timespec now{};
        if (clock_gettime(CLOCK_REALTIME, &now)) unbound("guest delay clock unavailable", ctx);
        const u64 current = (windows_epoch_seconds + now.tv_sec) * 10'000'000 + now.tv_nsec / 100;
        ticks = guest_ticks > current ? guest_ticks - current : 0;
    } else {
        ticks = 0;
    }
    timespec delay{static_cast<time_t>(ticks / 10'000'000), static_cast<long>((ticks % 10'000'000) * 100)};
    reached("KeDelayExecutionThread", ctx);
    if (ticks) {
        const u64 st0 = sceKernelGetProcessTime();
        while (nanosleep(&delay, &delay)) {
            if (errno != EINTR) unbound("guest thread delay failed", ctx);
        }
        const u64 dt = sceKernelGetProcessTime() - st0;
        guest_sleep_us.fetch_add(dt, std::memory_order_relaxed);
        if (ctx.r13.u32 == pcr_address) main_sleep_us.fetch_add(dt, std::memory_order_relaxed);
    } else {
        sceKernelUsleep(0);
    }
    ctx.r3.u64 = rex::kernel::X_STATUS_SUCCESS;
}

REX_EXTERN(__imp__KeWaitForMultipleObjects) {
#ifdef OTOMEDIUS_GNM
    if (ctx.r13.u32 == pcr_address && deferred_effect_mask) flush_deferred_effect_wakes();
#endif
    using namespace rex::kernel;
    KernelLock guard;
    const u32 count = ctx.r3.u32;
    const u32 timeout_addr = ctx.r9.u32;
    if (!count || count > 64 || ctx.r5.u32 > 1 || ctx.r7.u32 > 1 || ctx.r8.u32)
        unbound("unsupported dispatcher wait arguments", ctx);
    const u8* objects = checked(ctx.r4.u32, count * 4);
    u8* events[64];
    for (u32 i = 0; i < count; ++i) {
        u8* event = checked(read_word(objects + i * 4), sizeof(X_DISPATCH_HEADER));
        if (event[0] > kDispatcherAutoResetEvent && event[0] != kDispatcherSemaphore && event[0] != kDispatcherThread)
            unbound("unsupported dispatcher wait object", ctx);
        events[i] = event;
    }
    reached("KeWaitForMultipleObjects", ctx);
    ctx.r3.u64 = wait_events(events, count, ctx.r5.u32 == 0, timeout_addr, ctx, guard);
}

REX_EXTERN(__imp__NtWaitForMultipleObjectsEx) {
#ifdef OTOMEDIUS_GNM
    if (ctx.r13.u32 == pcr_address && deferred_effect_mask) flush_deferred_effect_wakes();
#endif
    KernelLock guard;
    const u32 count = ctx.r3.u32;
    const u32 timeout_addr = ctx.r8.u32;
    if (!count || count > 64 || ctx.r5.u32 > 1 || ctx.r6.u32 > 1 || ctx.r7.u32 > 1) {
        trace("OTOMEDIUS WAIT count=%u type=%u mode=%u alertable=%u",
              count, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32);
        unbound("unsupported handle wait arguments", ctx);
    }
    const u8* handles = checked(ctx.r4.u32, count * 4);
    u8* events[64];
    for (u32 i = 0; i < count; ++i) {
        events[i] = find_wait_object(read_word(handles + i * 4));
        if (!events[i]) unbound("unsupported wait handle", ctx);
    }
    reached("NtWaitForMultipleObjectsEx", ctx);
    ctx.r3.u64 = wait_events(events, count, ctx.r5.u32 == 0, timeout_addr, ctx, guard);
}

REX_EXTERN(__imp__XamNotifyCreateListener) {
    KernelLock guard;
    const bool startup = !sent_startup_notifications && (ctx.r3.u64 & 1);
    ctx.r3.u64 = 0;
    for (auto& listener : notify_listeners) {
        if (listener.handle) continue;
        listener.handle = allocate_event(rex::kernel::kDispatcherManualResetEvent, startup);
        listener.pending = startup ? (1u << (sizeof(startup_notices) / sizeof(*startup_notices))) - 1 : 0;
        sent_startup_notifications |= startup;
        ctx.r3.u64 = listener.handle;
        break;
    }
    reached("XamNotifyCreateListener", ctx);
}

REX_EXTERN(__imp__XNotifyGetNext) {
    KernelLock guard;
    auto* listener = find_listener(ctx.r3.u32);
    const u32 match = ctx.r4.u32;
    u8* id = ctx.r5.u32 ? checked(ctx.r5.u32, 4) : nullptr;
    u8* param = ctx.r6.u32 ? checked(ctx.r6.u32, 4) : nullptr;
    ctx.r3.u64 = 0;
    if (param) write_word(param, 0);
    if (id) write_word(id, 0);
    if (listener && id) {
        for (u32 index = 0; index < sizeof(startup_notices) / sizeof(*startup_notices); ++index) {
            const auto& notice = startup_notices[index];
            if (!(listener->pending & (1u << index)) || (match && notice[0] != match)) continue;
            listener->pending &= ~(1u << index);
            write_word(id, notice[0]);
            if (param) write_word(param, notice[1]);
            if (!listener->pending) write_word(find_event(listener->handle) + 4, 0);
            ctx.r3.u64 = 1;
            break;
        }
    }
    reached("XNotifyGetNext", ctx);
}

REX_EXTERN(__imp__XAudioGetSpeakerConfig) {
    write_word(checked(ctx.r3.u32, 4), 1); // ReXGlue's non-5.1 configuration.
    ctx.r3.u64 = 0;
    reached("XAudioGetSpeakerConfig", ctx);
}

#include "orbis-audio.inc"
#include "orbis-storage.inc"
#include "orbis-files.inc"
#include "orbis-pad.inc"

#ifdef OTOMEDIUS_GNM
namespace {
void signal_event_handle(u32 handle) {
    if (!handle) return;
    PendingEvfWakes wakes;
    {
        KernelLock guard;
        const int slot = find_event_slot(handle);
        if (slot >= 0) {
            u8* event = guest_base + event_objects + unsigned(slot) * event_stride;
            const u32 prev = read_word(event + 4);
            event_last_signal_tsc[slot].store(fast_tsc(), std::memory_order_relaxed);
            if (!prev) {
                write_word(event + 4, 1);
                if (event_waiters[slot].load(std::memory_order_relaxed)) notify_event_collect(event, wakes);
            }
        }
    }
    wakes.flush();
}
void flush_deferred_effect_wakes() {
    const u32 mask = deferred_effect_mask;
    if (!mask) return;
    deferred_effect_mask = 0;
    deferred_effect_count[0] = 0;
    deferred_effect_count[1] = 0;
    if (mask & 1u) signal_event_handle(first_effect_handle);
    if (mask & 2u) signal_event_handle(secondary_effect_handle);
}
}
#endif

REX_EXTERN(__imp__NtSetEvent) {
#ifdef OTOMEDIUS_GNM
    if (ctx.r13.u32 == pcr_address && !ctx.r4.u32 && u32(ctx.lr) == 0x822b74ccu) {
        if (redundant_effect_event && ctx.r3.u32 == redundant_effect_event) {
            ctx.r3.u64 = 0;
            reached("NtSetEvent", ctx);
            return;
        }
        if (inside_object_traversal) {
            const u32 h = ctx.r3.u32;
            int idx = -1;
            if (first_effect_handle && h == first_effect_handle) idx = 0;
            else if (secondary_effect_handle && h == secondary_effect_handle) idx = 1;
            if (idx >= 0) {
                const u32 c = deferred_effect_count[idx]++;
                if ((c & 15u) != 0u) {
                    deferred_effect_mask |= (1u << unsigned(idx));
                    ctx.r3.u64 = 0;
                    reached("NtSetEvent", ctx);
                    return;
                }
                deferred_effect_mask &= ~(1u << unsigned(idx));
            }
        }
    }
    MainPhaseScope phase_scope(ctx.r13.u32 == pcr_address, 1);
#endif
    PendingEvfWakes wakes;
    {
        KernelLock guard;
        const int slot = find_event_slot(ctx.r3.u32);
        if (slot >= 0) {
            u8* event = guest_base + event_objects + unsigned(slot) * event_stride;
            const u32 prev = read_word(event + 4);
            if (ctx.r4.u32) write_word(checked(ctx.r4.u32, 4), prev);
#ifdef OTOMEDIUS_GNM
            event_last_signal_tsc[slot].store(fast_tsc(), std::memory_order_relaxed);
#endif
            if (!prev) {
                write_word(event + 4, 1);
                if (event_waiters[slot].load(std::memory_order_relaxed)) notify_event_collect(event, wakes);
            }
            ctx.r3.u64 = 0;
        } else {
            ctx.r3.u64 = rex::kernel::X_STATUS_INVALID_HANDLE;
        }
    }
    wakes.flush();
    reached("NtSetEvent", ctx);
}

REX_EXTERN(__imp__KeSetEvent) {
#ifdef OTOMEDIUS_GNM
    MainPhaseScope phase_scope(ctx.r13.u32 == pcr_address, 1);
#endif
    PendingEvfWakes wakes;
    {
        KernelLock guard;
        u8* event = checked(ctx.r3.u32, sizeof(rex::kernel::X_DISPATCH_HEADER));
        if (event[0] > rex::kernel::kDispatcherAutoResetEvent || ctx.r5.u32)
            unbound("unsupported dispatcher signal", ctx);
        ctx.r3.u64 = read_word(event + 4);
        write_word(event + 4, 1);
        notify_event_collect(event, wakes);
    }
    wakes.flush();
    reached("KeSetEvent", ctx);
}

REX_EXTERN(__imp__KeResetEvent) {
    KernelLock guard;
    u8* event = checked(ctx.r3.u32, sizeof(rex::kernel::X_DISPATCH_HEADER));
    if (event[0] > rex::kernel::kDispatcherAutoResetEvent) unbound("unsupported dispatcher reset", ctx);
    ctx.r3.u64 = read_word(event + 4);
    write_word(event + 4, 0);
    reached("KeResetEvent", ctx);
}

REX_EXTERN(__imp__NtReleaseMutant) {
    const u32 owner = thread_address(ctx);
    const unsigned mc = mutant_count.load(std::memory_order_acquire);
    for (unsigned i = 0; i < mc; ++i) {
        Mutant& mutant = mutants[i];
        if (mutant.handle != ctx.r3.u32) continue;
        if (mutant.owner.load(std::memory_order_relaxed) != owner || !mutant.depth)
            stop("unexpected mutant owner");
        if (!--mutant.depth) {
            mutant.owner.store(0, std::memory_order_seq_cst);
            if (mutant.waiters.load(std::memory_order_seq_cst)) {
                if (pthread_mutex_lock(&mutant.mutex)) stop("mutant unlock lock failed");
                pthread_cond_signal(&mutant.cond);
                pthread_mutex_unlock(&mutant.mutex);
            }
        }
        ctx.r3.u64 = 0;
        reached("NtReleaseMutant", ctx);
        return;
    }
    stop("unsupported mutant handle", 1, u32(ctx.lr));
}

namespace {
constexpr u32 coher_status = static_cast<u32>(rex::xenos::Register::COHER_STATUS_HOST);

void dispatch_xenos_interrupt(u32 mask, u32 source, KernelLock& guard) {
    if (mask & ~0x3fu) stop("invalid Xenos interrupt mask");
    if (!graphics_interrupt) return;
    PPCFunc* callback = title_function(graphics_interrupt);
    if (!callback) stop("invalid Xenos interrupt callback");
    const u32 data = graphics_interrupt_data;
    for (u32 cpu = 0; cpu < 6; ++cpu) {
        if (!(mask & (1u << cpu))) continue;
        if (xenos_irq_active & (1u << cpu)) {
            if (source) xenos_pending_interrupts |= 1u << cpu;
            continue;
        }
        const u32 pcr = interrupt_base + cpu * interrupt_stride;
        const u32 object = pcr + 0x1000;
        const u32 top = pcr + page + interrupt_stack;
        if (!(interrupt_cpu_mask.load() & (1u << cpu))) {
            commit(pcr, page + interrupt_stack);
            write_word(guest_base + pcr, pcr + 0x2000);
            write_word(guest_base + pcr + 0x34, pcr);
            write_word(guest_base + pcr + 0x70, top);
            write_word(guest_base + pcr + 0x74, pcr + page);
            write_word(guest_base + pcr + 0x100, object);
            guest_base[pcr + 0x10c] = static_cast<u8>(cpu);
            write_word(guest_base + pcr + 0x110, 1u << cpu);
            write_word(guest_base + pcr + 0x2a8, pcr + 0x100);
            guest_base[object + offsetof(rex::kernel::X_KTHREAD, process_type)] = rex::kernel::kXProcTypeUser;
            guest_base[pcr + offsetof(rex::kernel::X_KPCR, current_irql)] = rex::kernel::kIRQLDPC;
            interrupt_cpu_mask |= 1u << cpu;
        }
        PPCContext ctx{};
        const u32 host_fpscr = ctx.fpscr.GetCSR();
        ctx.fpscr.InitHost();
        ctx.vscr.nj = 1;
        ctx.r1.u64 = top - 0xa0;
        ctx.r13.u64 = pcr;
        ctx.r3.u64 = source;
        ctx.r4.u64 = data;
        xenos_irq_active |= 1u << cpu;
        guard.release();
        callback(ctx, guest_base);
        if (present_wakeup && !source && cpu == 2)
            sceKernelSetEventFlag(present_wakeup, 1);
        guard.acquire();
        xenos_irq_active &= ~(1u << cpu);
        ctx.fpscr.SetCSR(host_fpscr);
        if (source) {
            static unsigned reports;
            if (reports < 4) { ++reports; trace("OTOMEDIUS XENOS IRQ RETURN cpu=%u\n", cpu); }
        }
        else if (xenos_vblanks <= 3) trace("OTOMEDIUS XENOS VBLANK PASS cpu=%u count=%u", cpu, xenos_vblanks);
    }
}


void* run_vblank(void*) {
    constexpr u64 interval = 16667;
    unsigned observed_swaps = 0;
    u64 next_tick = sceKernelGetProcessTime();
#ifdef OTOMEDIUS_GNM
    int checked_port = -1;
    bool display_clock = false;
    unsigned check_in = 0;
#endif
    for (;;) {
        bool ticked = false;
#ifdef OTOMEDIUS_GNM
        const int port = main_video_port.load();
        if (port != checked_port || !check_in) {
            checked_port = port;
            check_in = 120;
            OrbisVideoOutResolutionStatus mode{};
            // 3 is the VideoOut 59.94 Hz mode, the guest's nominal 60 Hz clock.
            const bool native = port >= 0 && sceVideoOutGetResolutionStatus(port, &mode) == 0 &&
                                mode.refreshRate == 3;
            if (native != display_clock) trace("OTOMEDIUS VBLANK display_clock=%d", int(native));
            display_clock = native;
        }
        --check_in;
        if (display_clock) {
            ticked = wait_video_vblank(port) == 0;
            if (ticked) next_tick = sceKernelGetProcessTime();
            else display_clock = false;
        }
#endif
        if (!ticked) {
            next_tick += interval;
            const u64 now = sceKernelGetProcessTime();
            if (next_tick > now) sceKernelUsleep(static_cast<u32>(next_tick - now));
            else next_tick = now;
        }
        KernelLock guard;
        if (xenos_display_enabled) {
            const u32 pending = xenos_pending_interrupts;
            xenos_pending_interrupts = 0;
            if (pending) dispatch_xenos_interrupt(pending, 1, guard);
            ++xenos_vblanks;
            dispatch_xenos_interrupt(1u << 2, 0, guard);
            if (observed_swaps != xenos_queued_swaps && observed_swaps < 3 && graphics_interrupt_data) {
                observed_swaps = xenos_queued_swaps;
                const u8* device = checked(graphics_interrupt_data, 11040);
                const u32 fence = read_word(device + 11024);
                trace("OTOMEDIUS XENOS FENCE swap=%u word=%08x actual=%08x next=%08x submissions=%u",
                      observed_swaps, fence, read_word(checked(fence, 4)), read_word(device + 11036),
                      xenos_ring.submissions);
            }
        }
    }
}

#include "orbis-video.inc"
#include "orbis-edram.inc"
#include "orbis-texture.inc"
#include "orbis-solid-rect.inc"
#include "orbis-mesh.inc"

void write_xenos_register(u32 reg, u32 value) {
    using rex::xenos::Register;
    if (reg >= rex::xenos::RegisterFile::kRegisterCount) stop("unsupported Xenos register");
    if (reg == coher_status) value |= 0x80000000;
    xenos_registers[reg] = value;
    if (reg >= static_cast<u32>(Register::SCRATCH_REG0) &&
        reg <= static_cast<u32>(Register::SCRATCH_REG7)) {
        const u32 index = reg - static_cast<u32>(Register::SCRATCH_REG0);
        if (xenos_registers[static_cast<u32>(Register::SCRATCH_UMSK)] & (1u << index)) {
            const u32 address = xenos_registers[static_cast<u32>(Register::SCRATCH_ADDR)] & 0x1fffffff;
            u8* target = address & 3 ? nullptr : gpu_memory(address + index * 4, 4);
            if (!target) stop("unmapped Xenos scratch writeback");
            reinterpret_cast<be_u32*>(target)->Store(value, std::memory_order_release);
            if (!index && main_polling_fence.load(std::memory_order_seq_cst))
                sceKernelSetEventFlag(fence_wakeup, 1);
        }
    }
}

void copy_xenos_constants(u32 first, const u8* data, u32 count) {
    for (u32 i = 0; i < count; ++i)
        xenos_registers[first + i] = read_word(data + size_t(i) * 4);
}

struct PacketStream {
    const u8* data;
    u32 offset;
    u32 mask;
    u32 words;

    u32 word(u32 index) const { return read_word(data + ((offset + index) & mask) * 4); }
};

// Ordinary graphics state registers have no writeback or coherence side effects.
bool ordinary_graphics_range(u32 first, u32 count) {
    static_assert(coher_status < 0x2000);
    static_assert(static_cast<u32>(rex::xenos::Register::SCRATCH_REG7) < 0x2000);
    return first >= 0x2000 && first + count <= rex::xenos::RegisterFile::kRegisterCount;
}

void copy_packet_registers(const PacketStream& stream, u32 index, u32 first, u32 count) {
    const u32 start = (stream.offset + index) & stream.mask;
    const u32 leading = std::min<u64>(count, u64(stream.mask) + 1 - start);
    copy_xenos_constants(first, stream.data + size_t(start) * 4, leading);
    if (leading < count) copy_xenos_constants(first + leading, stream.data, count - leading);
}

u32 xenos_constant_register(u32 type_offset) {
    constexpr u32 bases[]{0x4000, 0x4800, 0x4900, 0x4908, 0x2000};
    const u32 type = (type_offset >> 16) & 0xff;
    if (type >= std::size(bases)) stop("invalid Xenos constant block");
    return bases[type] + (type_offset & 0x7ff);
}

// A fully clipped draw can still export memory from its vertex shader.
bool vertex_exports_only_to_rasterizer(const XenosShader& shader) {
    using namespace rex::xenos::ucode;
    u32 limit = shader.words / 3;
    const u8* base_code = shader.data();
    for (u32 i = 0; i < limit; ++i) {
        const u8* code = base_code + i * 12;
        const u32 words[]{read_word(code), read_word(code + 4), read_word(code + 8)};
        ControlFlowInstruction pair[2];
        UnpackControlFlowInstructions(words, pair);
        for (const auto& cf : pair) {
            switch (cf.opcode_value) {
            case ControlFlowOpcode::kNop:
                break;
            case ControlFlowOpcode::kAlloc:
                if (cf.alloc.GetAllocType() == AllocType::kMemory) return false;
                break;
            case ControlFlowOpcode::kExec:
            case ControlFlowOpcode::kExecEnd:
                if (cf.exec.GetAddress() <= i || cf.exec.GetAddress() + cf.exec.GetCount() > shader.words / 3)
                    return false;
                limit = std::min(limit, cf.exec.GetAddress());
                if (cf.opcode_value == ControlFlowOpcode::kExecEnd) return true;
                break;
            default:
                return false;
            }
        }
    }
    return false;
}

void finish_xenos_shader_load(u32 stage, u32 words) {
    auto& shader = xenos_shaders[stage];
    shader.words = words;
    shader.hash = 14695981039346656037ull;
    for (u32 i = 0; i < words * 4; ++i) {
        shader.hash ^= shader.code[i];
        shader.hash *= 1099511628211ull;
    }
    if (xenos_ring.submissions < 10)
        trace("OTOMEDIUS XENOS SHADER stage=%u words=%u hash=%016llx",
              stage, words, static_cast<unsigned long long>(shader.hash));
}


void execute_xenos_stream(PacketStream stream, unsigned depth, u32& budget) {
    using namespace rex::xenos;
    if (depth > 4 || stream.words > budget) stop("Xenos indirect stream limit");
    budget -= stream.words;
    while (stream.words) {
        const u32 header = stream.word(0);
        const u32 type = header >> 30;
        const u32 payload = !header || type == 2 ? 0 :
                            type == 1 ? 2 : ((header >> 16) & 0x3fff) + 1;
        if (payload >= stream.words) stop("incomplete Xenos packet");
        if (header && xenos_ring.submissions < 2) {
            char words[4 * 9 + 1]{};
            for (u32 i = 1; i <= payload && i <= 4; ++i)
                std::snprintf(words + (i - 1) * 9, 10, " %08x", stream.word(i));
            trace("OTOMEDIUS PM4 depth=%u offset=%u header=%08x payload=%u%s",
                  depth, stream.offset, header, payload, words);
        }
        if (header && type == 0) {
            const u32 reg = header & 0x7fff;
            const u32 stride = (header & 0x8000) ? 0 : 1;
            if (stride && ordinary_graphics_range(reg, payload))
                copy_packet_registers(stream, 1, reg, payload);
            else
                for (u32 i = 0; i < payload; ++i) write_xenos_register(reg + i * stride, stream.word(i + 1));
        } else if (type == 1) {
            write_xenos_register(header & 0x7ff, stream.word(1));
            write_xenos_register((header >> 11) & 0x7ff, stream.word(2));
        } else if (type == 3) {
            const u32 opcode = (header >> 8) & 0x7f;
            if ((header & 1) && (!(xenos_bin_mask & xenos_bin_select) || opcode == PM4_XE_SWAP)) {
                stream.offset = (stream.offset + payload + 1) & stream.mask;
                stream.words -= payload + 1;
                continue;
            }
            switch (opcode) {
            case PM4_ME_INIT:
                for (u32 i = 0; i < payload; ++i) xenos_micro_engine[i] = stream.word(i + 1);
                xenos_micro_engine_size = payload;
                break;
            case PM4_NOP:
                break;
            case PM4_SET_BIN_MASK:
            case PM4_SET_BIN_SELECT: {
                if (payload != 2) stop("invalid Xenos bin packet");
                u64& target = opcode == PM4_SET_BIN_MASK ? xenos_bin_mask : xenos_bin_select;
                target = (u64(stream.word(1)) << 32) | stream.word(2);
                break;
            }
            case PM4_SET_BIN_MASK_LO:
            case PM4_SET_BIN_MASK_HI:
            case PM4_SET_BIN_SELECT_LO:
            case PM4_SET_BIN_SELECT_HI: {
                if (payload != 1) stop("invalid Xenos bin half");
                u64& target = opcode <= PM4_SET_BIN_MASK_HI ? xenos_bin_mask : xenos_bin_select;
                const u32 shift = (opcode & 1) ? 32 : 0;
                target = (target & ~(0xffffffffull << shift)) | (u64(stream.word(1)) << shift);
                break;
            }
            case PM4_CONTEXT_UPDATE:
                if (payload != 1 || stream.word(1)) stop("unsupported Xenos context update");
                break;
            case PM4_INTERRUPT:
                if (payload != 1) stop("invalid Xenos interrupt packet");
                {
                    KernelLock intr_guard;
                    dispatch_xenos_interrupt(stream.word(1), 1, intr_guard);
                }
                break;
            case PM4_INVALIDATE_STATE:
                // Register and shader state is read directly from this processor's storage.
                if (payload != 1) stop("invalid Xenos state invalidation");
                break;
            case PM4_LOAD_ALU_CONSTANT: {
                if (payload != 3) stop("invalid Xenos constant load");
                const u32 address = stream.word(1) & 0x3fffffff;
                const u32 count = stream.word(3) & 0xfff;
                const u32 first = xenos_constant_register(stream.word(2));
                if (!count) break;
                const u8* data = gpu_memory(address, count * 4);
                if (!data || (address & 3)) stop("unmapped Xenos constant source");
                if (ordinary_graphics_range(first, count))
                    copy_xenos_constants(first, data, count);
                else
                    for (u32 i = 0; i < count; ++i) write_xenos_register(first + i, read_word(data + i * 4));
                break;
            }
            case PM4_SET_CONSTANT:
            case PM4_SET_CONSTANT2:
            case PM4_SET_SHADER_CONSTANTS: {
                const u32 offset = stream.word(1);
                const u32 first = opcode == PM4_SET_CONSTANT ? xenos_constant_register(offset) : offset & 0xffff;
                const u32 count = payload - 1;
                if (ordinary_graphics_range(first, count)) {
                    copy_packet_registers(stream, 2, first, count);
                } else {
                    for (u32 i = 1; i < payload; ++i) write_xenos_register(first + i - 1, stream.word(i + 1));
                }
                break;
            }
            case PM4_IM_LOAD_IMMEDIATE: {
                if (payload < 3) stop("short Xenos shader packet");
                const u32 stage = stream.word(1);
                const u32 words = stream.word(2);
                if (stage >= 2 || words != payload - 2) stop("invalid Xenos shader range");
                xenos_shaders[stage].src = nullptr;
                for (u32 i = 0; i < words; ++i) write_word(xenos_shaders[stage].code + i * 4, stream.word(i + 3));
                finish_xenos_shader_load(stage, words);
                break;
            }
            case PM4_IM_LOAD: {
                if (payload != 2) stop("invalid Xenos shader load");
                const u32 location = stream.word(1);
                const u32 stage = location & 3;
                const u32 words = stream.word(2);
                if (stage >= 2 || words > 0xffff) stop("invalid Xenos shader load range");
                if (words) {
                    const u32 gpu_addr = location & ~3u;
                    const u8* shader = gpu_memory(gpu_addr, words * 4);
                    if (!shader) stop("unmapped Xenos shader source");
                    struct ShaderHashSlot {
                        u32 addr, words, w0, wmid, wlast;
                        u64 hash;
                    };
                    static ShaderHashSlot shader_hash_cache[64]{};
                    const u32 w0 = read_word(shader);
                    const u32 wmid = read_word(shader + (words >> 1) * 4);
                    const u32 wlast = read_word(shader + (words - 1) * 4);
                    auto& slot = shader_hash_cache[((gpu_addr >> 4) ^ (words * 17u)) & 63u];
                    u64 h;
                    if (slot.addr == gpu_addr && slot.words == words &&
                        slot.w0 == w0 && slot.wmid == wmid && slot.wlast == wlast) {
                        h = slot.hash;
                    } else {
                        h = 14695981039346656037ull;
                        const u32 nbytes = words * 4;
                        for (u32 i = 0; i < nbytes; ++i) {
                            h ^= shader[i];
                            h *= 1099511628211ull;
                        }
                        slot = {gpu_addr, words, w0, wmid, wlast, h};
                    }
                    xenos_shaders[stage].words = words;
                    xenos_shaders[stage].hash = h;
                    xenos_shaders[stage].src = shader;
                    if (xenos_ring.submissions < 10)
                        trace("OTOMEDIUS XENOS SHADER stage=%u words=%u hash=%016llx",
                              stage, words, static_cast<unsigned long long>(h));
                } else {
                    xenos_shaders[stage].src = nullptr;
                    finish_xenos_shader_load(stage, 0);
                }
                break;
            }
            case PM4_WAIT_FOR_IDLE:
                if (payload != 1) stop("invalid Xenos wait-for-idle");
                break;
            case PM4_REG_RMW: {
                if (payload != 3) stop("invalid Xenos register update");
                const u32 info = stream.word(1);
                const u32 reg = info & 0x1fff;
                const u32 and_word = stream.word(2);
                const u32 or_word = stream.word(3);
                const u32 and_mask = info & 0x80000000 ? xenos_registers[and_word & 0x1fff] : and_word;
                const u32 or_mask = info & 0x40000000 ? xenos_registers[or_word & 0x1fff] : or_word;
                write_xenos_register(reg, (xenos_registers[reg] & and_mask) | or_mask);
                break;
            }
            case PM4_DRAW_INDX_2:
                // The D3D setup programs export only position, interpolator 0 and color 0.
                // With color and depth/stencil disabled this point has no visible side effects.
                if (payload == 1 && stream.word(1) == 0x00010081 &&
                    xenos_shaders[0].words == 24 && xenos_shaders[0].hash == 0x8bb7e189d92e3defull &&
                    xenos_shaders[1].words == 9 && xenos_shaders[1].hash == 0x438c2af84c78a133ull &&
                    xenos_registers[static_cast<u32>(Register::RB_MODECONTROL)] == 4 &&
                    !xenos_registers[static_cast<u32>(Register::RB_COLOR_MASK)] &&
                    !xenos_registers[static_cast<u32>(Register::RB_DEPTHCONTROL)]) {
                    ++xenos_masked_points;
                    break;
                }
                [[fallthrough]];
            case PM4_DRAW_INDX: {
                const u32 index = opcode == PM4_DRAW_INDX ? 2 : 1;
                if (payload < index) stop("short Xenos draw");
                reg::VGT_DRAW_INITIATOR draw{};
                draw.value = stream.word(index);
                write_xenos_register(static_cast<u32>(Register::VGT_DRAW_INITIATOR), draw.value);
                if (!draw.num_indices) break;
                const u32 mode = xenos_registers[static_cast<u32>(Register::RB_MODECONTROL)];
                if (!xenos_registers[static_cast<u32>(Register::PA_SC_SCREEN_SCISSOR_TL)] &&
                    !xenos_registers[static_cast<u32>(Register::PA_SC_SCREEN_SCISSOR_BR)] &&
                    !xenos_registers[static_cast<u32>(Register::PA_SC_VIZ_QUERY)] &&
                    ((mode == 6 && draw.prim_type == PrimitiveType::kRectangleList) ||
                     (mode == 4 && vertex_exports_only_to_rasterizer(xenos_shaders[0])))) {
                    static unsigned clipped;
                    if (++clipped <= 3) trace("OTOMEDIUS XENOS CLIPPED DRAW count=%u", clipped);
                    break;
                }
                if (mode == 6) {
                    auto reg = [](Register r) { return xenos_registers[static_cast<u32>(r)]; };
                    if (draw.prim_type == PrimitiveType::kRectangleList && draw.num_indices == 3 &&
                        draw.source_select == SourceSelect::kAutoIndex) {
                        const bool resolved = resolve_color_surface();
                        if (resolved) break;
                    }
                    trace("OTOMEDIUS RESOLVE control=%08x dest=%08x info=%08x pitch=%08x clear=%08x depth=%08x window=%08x..%08x offset=%08x",
                          reg(Register::RB_COPY_CONTROL), reg(Register::RB_COPY_DEST_BASE), reg(Register::RB_COPY_DEST_INFO),
                          reg(Register::RB_COPY_DEST_PITCH), reg(Register::RB_COLOR_CLEAR), reg(Register::RB_DEPTH_INFO),
                          reg(Register::PA_SC_WINDOW_SCISSOR_TL), reg(Register::PA_SC_WINDOW_SCISSOR_BR), reg(Register::PA_SC_WINDOW_OFFSET));
                }
                if ((mode == 4 || mode == 5) && draw.prim_type == PrimitiveType::kRectangleList && draw.num_indices == 3 &&
                    draw.source_select == SourceSelect::kAutoIndex && xenos_shaders[0].hash == 0x539ea9e08aa83f0cull &&
                    xenos_shaders[1].hash == 0x438c2af84c78a133ull) {
                    bool ok = false;
#ifdef OTOMEDIUS_GNM
                    ok = gnm_scene::clear_backbuffer_gpu(false);
#endif
                    if (!ok) ok = draw_solid_rect();
                    if (ok) break;
                }
                {
                    const bool textured = xenos_shaders[0].hash != 0x539ea9e08aa83f0cull;
                    TextureFetch tf{};
                    std::memcpy(&tf,xenos_registers+static_cast<u32>(Register::SHADER_CONSTANT_FETCH_00_0),sizeof(tf));
                    const bool scene_filter = xenos_shaders[0].hash == 0x66968c1b3699246dull &&
                                              xenos_shaders[1].hash == 0x7dcfaaa9cc694425ull;
                    const bool bloom_filter = xenos_shaders[0].hash == 0x32b05e30de97427aull &&
                                              xenos_shaders[1].hash == 0xdbcb35c62c32a0bdull;
                    if (mode == 4 && draw.prim_type == PrimitiveType::kTriangleStrip && draw.num_indices == 4 &&
                        draw.source_select == SourceSelect::kAutoIndex &&
                        xenos_registers[static_cast<u32>(Register::RB_COLOR_MASK)] == 15) {
                        if (scene_filter && tf.base_address && tf.pitch) {
                            const u32 scene_addr = tf.base_address << 12;
                            bool ok = false;
#ifdef OTOMEDIUS_GNM
                            ok = gnm_scene::present_scene_filter_gpu(scene_addr) ||
                                 gnm_scene::presenting_on_gpu ||
                                 gnm_scene::clear_backbuffer_gpu(true);
#endif
                            if (!ok) {
                                TextureSampler scene;
                                // Present the shader's center sample. The edge-directed
                                // antialiasing branch still needs a native implementation.
                                ok = scene.bind(0, true) && scene.bytes && draw_solid_rect(false,&scene,0,false);
                            }
                            if (ok) break;
                        }
                        if ((bloom_filter || (scene_filter && !tf.base_address)) &&
                            tf.type == FetchConstantType::kInvalidTexture) {
                            bool ok = false;
#ifdef OTOMEDIUS_GNM
                            ok = gnm_scene::presenting_on_gpu ||
                                 gnm_scene::clear_backbuffer_gpu(true);
#endif
                            if (!ok) ok = draw_solid_rect(true);
                            if (ok) break;
                        }
                    }
                    if (mode == 4 && xenos_shaders[0].hash == 0x2ea75db71d86aca8ull &&
                        xenos_shaders[1].hash == 0xe5fdb6117ef9aeeeull &&
                        xenos_reg<reg::RB_BLENDCONTROL>().value == 0x01060106 &&
                        !(xenos_reg<reg::RB_DEPTHCONTROL>().value & 7) &&
                        xenos_registers[static_cast<u32>(Register::RB_COLOR_MASK)] == 15 &&
                        !xenos_registers[static_cast<u32>(Register::PA_SC_VIZ_QUERY)]) {
                        bool all_null = true;
                        for (unsigned sampler : {0,1,2,3,5,6}) {
                            const auto word = xenos_registers[static_cast<u32>(Register::SHADER_CONSTANT_FETCH_00_0) + sampler*6];
                            all_null &= (word & 3) == unsigned(FetchConstantType::kInvalidTexture);
                        }
                        // A weighted sum of zero samples contributes zero to the additive blend.
                        if (all_null) break;
                    }
                    if (mode == 4 && draw.prim_type == PrimitiveType::kTriangleList &&
                        draw.source_select == SourceSelect::kAutoIndex && draw.num_indices == 6 &&
                        xenos_shaders[0].hash == 0xfda03f2287ec351cull &&
                        xenos_shaders[1].hash == 0xc1849d826b3bdeb5ull) {
                        bool ok = false;
#ifdef OTOMEDIUS_GNM
                        ok = gnm_scene::draw_movie_gpu();
                        if (!ok) gnm_scene::presenting_on_gpu = false;
#endif
                        if (!ok) {
                            MovieSampler movie;
                            ok = movie.bind() && draw_solid_rect(false, &movie);
                        }
                        if (ok) break;
                    }
                    const bool sprite_strip = draw.prim_type == PrimitiveType::kTriangleStrip && draw.num_indices == 4 &&
                                              draw.source_select == SourceSelect::kAutoIndex;
                    const bool sprite_list = draw.prim_type == PrimitiveType::kTriangleList &&
                                             draw.source_select == SourceSelect::kDMA && payload == index+2;
                    if (mode == 4 && (sprite_strip || sprite_list) && xenos_shaders[1].hash == 0x53b38b50a59b6c3cull &&
                        (xenos_shaders[0].hash == 0xfd61825076b3f98aull || xenos_shaders[0].hash == 0x2ea75db71d86aca8ull) &&
                        xenos_registers[static_cast<u32>(Register::RB_COLOR_MASK)] == 15) {
                        const u32 idx_addr = sprite_list ? stream.word(index+1) : 0;
                        reg::VGT_DMA_SIZE dma{};
                        if (sprite_list) dma.value = stream.word(index+2);
                        bool ok = false;
#ifdef OTOMEDIUS_GNM
                        if (sprite_strip) ok = gnm_scene::draw_sprite_quad_gpu(0);
                        else ok = gnm_scene::draw_indexed_sprites_gpu(idx_addr, draw.num_indices, draw.index_size, dma);
#endif
                        if (!ok) {
                            TextureSampler sampler;
                            if (sampler.bind(0)) {
                                sampler.prepare();
                                if (sprite_strip) ok = draw_solid_rect(false, &sampler);
                                else ok = draw_indexed_sprites(idx_addr, draw.num_indices, draw.index_size, dma, sampler);
                            }
                        }
                        if (ok) break;
                    }
                    if (sprite_list && mode == 4) {
                        reg::VGT_DMA_SIZE dma{};
                        dma.value = stream.word(index+2);
                        const u32 idx_addr = stream.word(index+1);
                        const bool drawn = draw_indexed_material(idx_addr,draw.num_indices,draw.index_size,dma);
                        if (drawn) break;
                    }
#ifdef OTOMEDIUS_GNM
                    if (mode == 4 && draw.prim_type == PrimitiveType::kQuadList &&
                        draw.source_select == SourceSelect::kAutoIndex && (draw.num_indices & 3u) == 0) {
                        const bool drawn = gnm_scene::draw_quad_list_gpu(draw.num_indices);
                        if (drawn) break;
                    }
                    if (mode == 4 && draw.prim_type == PrimitiveType::kTriangleStrip &&
                        draw.source_select == SourceSelect::kAutoIndex && draw.num_indices >= 3 &&
                        xenos_shaders[0].hash == 0x59dc7cd9c0bf8d9full &&
                        xenos_shaders[1].hash == 0xdd43f200c67b6563ull) {
                        if (gnm_scene::draw_particle_strip_gpu(draw.num_indices)) break;
                    }
#endif
                    if (sprite_list) {
                        TextureSampler check;
                        const bool bound = check.bind(0);
                        trace("OTOMEDIUS SPRITE tex=%u bytes=%u gpu=%08x dma=%08x addr=%08x query=%08x",unsigned(bound),check.storage_bytes,tf.base_address<<12,stream.word(index+2),stream.word(index+1),xenos_registers[static_cast<u32>(Register::PA_SC_VIZ_QUERY)]);
                    }
                    trace("OTOMEDIUS TEX bool=%08x fetch=%08x,%08x,%08x,%08x,%08x,%08x first=%u",
                        xenos_registers[static_cast<u32>(Register::SHADER_CONSTANT_BOOL_128_159)],tf.dword_0,tf.dword_1,tf.dword_2,tf.dword_3,tf.dword_4,tf.dword_5,
                        xenos_registers[static_cast<u32>(Register::VGT_INDX_OFFSET)]);
                    VertexFetch f{};
                    std::memcpy(&f, xenos_registers + static_cast<u32>(textured ? Register::SHADER_CONSTANT_FETCH_31_4 : Register::SHADER_CONSTANT_FETCH_00_0), sizeof(f));
                    const u8* v = gpu_memory(f.address * 4, 84);
                    trace("OTOMEDIUS RECT fetch=%08x size=%u endian=%u initiator=%08x viewport=%08x window=%08x..%08x blend=%08x control=%08x",
                          f.address * 4, f.size, unsigned(f.endian), draw.value, xenos_reg<reg::PA_CL_VTE_CNTL>().value,
                          xenos_reg<reg::PA_SC_WINDOW_SCISSOR_TL>().value, xenos_reg<reg::PA_SC_WINDOW_SCISSOR_BR>().value,
                          xenos_registers[static_cast<u32>(Register::RB_BLENDCONTROL0)], xenos_registers[static_cast<u32>(Register::RB_COLORCONTROL)]);
                    if (v) for (unsigned k = 0; k < 3; ++k) {
                        float vals[7];
                        for (unsigned j = 0; j < 7; ++j) {
                            u32 word;
                            std::memcpy(&word, v + 4 * (7*k+j), 4);
                            vals[j] = std::bit_cast<float>(GPUSwap(word, f.endian));
                        }
                        trace("OTOMEDIUS RECT vertex=%g,%g,%g color=%g,%g,%g,%g", vals[0],vals[1],vals[2],vals[3],vals[4],vals[5],vals[6]);
                    }
                }
                trace("OTOMEDIUS XENOS GEOMETRY primitive=%u source=%u indices=%u surface=%08x target=%08x scissor=%08x..%08x",
                      static_cast<u32>(draw.prim_type), static_cast<u32>(draw.source_select), draw.num_indices,
                      xenos_registers[static_cast<u32>(Register::RB_SURFACE_INFO)],
                      xenos_registers[static_cast<u32>(Register::RB_COLOR_INFO)],
                      xenos_registers[static_cast<u32>(Register::PA_SC_SCREEN_SCISSOR_TL)],
                      xenos_registers[static_cast<u32>(Register::PA_SC_SCREEN_SCISSOR_BR)]);
                trace("OTOMEDIUS XENOS DRAW opcode=%02x words=%u vs=%016llx ps=%016llx mode=%08x color=%08x depth=%08x\n",
                            opcode, payload, static_cast<unsigned long long>(xenos_shaders[0].hash),
                            static_cast<unsigned long long>(xenos_shaders[1].hash),
                            xenos_registers[static_cast<u32>(Register::RB_MODECONTROL)],
                            xenos_registers[static_cast<u32>(Register::RB_COLOR_MASK)],
                            xenos_registers[static_cast<u32>(Register::RB_DEPTHCONTROL)]);
                stop("Xenos draw backend unavailable");
            }
            case PM4_EVENT_WRITE:
                if (payload != 1) stop("invalid Xenos event");
                write_xenos_register(static_cast<u32>(Register::VGT_EVENT_INITIATOR), stream.word(1) & 63);
                break;
            case PM4_EVENT_WRITE_EXT: {
                if (payload != 2) stop("invalid Xenos screen extent event");
                const u32 address = stream.word(2);
                auto* target = gpu_memory(address & 0x1ffffffc, 12);
                if (!target) stop("unmapped Xenos screen extent event");
                // The SDK returns conservative XY extents in eight-pixel units.
                constexpr u32 extent = kTexture2DCubeMaxWidthHeight >> 3;
                const u32 bounds[]{extent << 16, extent << 16, 1u << 16};
                for (unsigned i = 0; i < 3; ++i) {
                    const u32 word = GPUSwap(bounds[i], static_cast<Endian>(address & 3));
                    std::memcpy(target + 4*i, &word, sizeof(word));
                }
                write_xenos_register(static_cast<u32>(Register::VGT_EVENT_INITIATOR),stream.word(1) & 63);
                break;
            }
            case PM4_EVENT_WRITE_SHD: {
                if (payload != 3) stop("invalid Xenos shader event");
                const u32 initiator = stream.word(1);
                const u32 address = stream.word(2);
                u8* target = gpu_memory(address & 0x1ffffffc, 4);
                if (!target) stop("unmapped Xenos shader event");
                const u32 data = initiator & 0x80000000 ? xenos_vblanks : stream.word(3);
                const u32 value = GPUSwap(data, static_cast<Endian>(address & 3));
                reinterpret_cast<be_u32*>(target)->Store(__builtin_bswap32(value), std::memory_order_release);
                write_xenos_register(static_cast<u32>(Register::VGT_EVENT_INITIATOR), initiator & 63);
                break;
            }
            case PM4_XE_SWAP: {
                if (payload != 4 || stream.word(1) != kSwapSignature || !gpu_memory(stream.word(2), 4))
                    stop("invalid Xenos swap packet");
                if (scanout.frame < 3) trace("OTOMEDIUS XENOS SWAP RECEIVED %ux%u gpu=%08x\n",
                            stream.word(3), stream.word(4), stream.word(2));
                const u32 addr = stream.word(2), w = stream.word(3), h = stream.word(4);
                present_xenos_scanout(addr, w, h);
                break;
            }
            case PM4_COND_WRITE:
            case PM4_WAIT_REG_MEM: {
                const bool conditional = opcode == PM4_COND_WRITE;
#ifdef OTOMEDIUS_GNM
                unsigned retries = 0;
                const u64 wt0 = (!conditional && gnm_scene::prof.enabled) ? sceKernelGetProcessTime() : 0;
#endif
                if (payload != (conditional ? 6u : 5u)) stop("invalid Xenos wait packet");
                const u32 info = stream.word(1);
                const u32 address = stream.word(2);
                const u32 reference = stream.word(3);
                const u32 mask = stream.word(4);
                const u32 scratch = xenos_registers[static_cast<u32>(Register::SCRATCH_ADDR)] & 0x1fffffff;
                const bool present_interval = !conditional && (info & 0x10) && scratch &&
                    (address & 0x1ffffffc) == scratch + sizeof(u32);
                const u64 deadline = sceKernelGetProcessTime() + 2'000'000;
                for (;;) {
                    u32 value;
                    if (info & 0x10) {
                        const u8* target = gpu_memory(address & 0x1ffffffc, 4);
                        if (!target) stop("unmapped Xenos memory wait");
                        const u32 stored = reinterpret_cast<const be_u32*>(target)->Load(std::memory_order_acquire);
                        value = GPUSwap(__builtin_bswap32(stored), static_cast<Endian>(address & 3));
                    } else {
                        if (address >= RegisterFile::kRegisterCount) stop("unsupported Xenos register wait");
                        // This processor executes work synchronously against the mapped backing.
                        if (!conditional && address == coher_status && (xenos_registers[address] & 0x80000000)) {
                            std::atomic_thread_fence(std::memory_order_seq_cst);
                            xenos_registers[address] = 0;
                        }
                        value = xenos_registers[address];
                    }
                    value &= mask;
                    const bool matched[] = {false, value < reference, value <= reference,
                        value == reference, value != reference, value >= reference, value > reference, true};
                    if (conditional) {
                        if (!matched[info & 7]) break;
                        const u32 dst = stream.word(5);
                        const u32 data = stream.word(6);
                        if (info & 0x100) {
                            u8* target = gpu_memory(dst & 0x1ffffffc, 4);
                            if (!target) stop("unmapped Xenos conditional write");
                            const u32 value = GPUSwap(data, static_cast<Endian>(dst & 3));
                            reinterpret_cast<be_u32*>(target)->Store(__builtin_bswap32(value), std::memory_order_release);
                        } else {
                            write_xenos_register(dst, data);
                        }
                    } else if (!matched[info & 7]) {
                        if (xenos_display_enabled && sceKernelGetProcessTime() < deadline) {
#ifdef OTOMEDIUS_GNM
                            ++retries;
#endif
                            if (present_interval && present_wakeup) {
                                // The interrupt updates guest memory before signaling. A missed or
                                // unrelated notification is harmless: always re-read the condition.
                                OrbisKernelUseconds timeout = 2000;
                                const auto rc = sceKernelWaitEventFlag(present_wakeup, 1,
                                    ORBIS_KERNEL_EVF_WAITMODE_OR | ORBIS_KERNEL_EVF_WAITMODE_CLEAR_PAT,
                                    nullptr, &timeout);
                                if (rc == 0 || u32(rc) == ORBIS_KERNEL_ERROR_ETIMEDOUT) continue;
                            }
                            sceKernelUsleep(50);
                            continue;
                        }
                        trace("OTOMEDIUS XENOS WAIT info=%08x address=%08x value=%08x reference=%08x mask=%08x\n",
                                    info, address, value, reference, mask);
                        stop("unsatisfied Xenos wait condition");
                    }
                    break;
                }
#ifdef OTOMEDIUS_GNM
                if (!conditional && gnm_scene::prof.enabled) {
                    gnm_scene::prof.record_wait(sceKernelGetProcessTime() - wt0, retries, address, info,
                                                reference, mask, present_interval);
                }
#endif
                break;
            }
            case PM4_INDIRECT_BUFFER:
            case PM4_INDIRECT_BUFFER_PFD: {
                if (payload != 2) stop("invalid Xenos indirect packet");
                const u32 address = stream.word(1) & 0x1fffffff;
                const u32 count = stream.word(2);
                if ((address & 3) || !count || count > 0xfffff)
                    stop("invalid Xenos indirect range");
                const u8* data = gpu_memory(address, count * 4);
                if (!data) stop("unmapped Xenos indirect stream");
                execute_xenos_stream({data, 0, UINT32_MAX, count}, depth + 1, budget);
                break;
            }
            default:
                trace("OTOMEDIUS XENOS unhandled opcode=%02x depth=%u header=%08x\n",
                            opcode, depth, header);
                stop("Xenos opcode execution boundary");
            }
        }
        stream.offset = (stream.offset + payload + 1) & stream.mask;
        stream.words -= payload + 1;
    }
}

void* run_xenos_ring(void*) {
    constexpr u32 reg = static_cast<u32>(rex::xenos::Register::CP_RB_WPTR);
    XenosLock guard;
    for (;;) {
#ifdef OTOMEDIUS_GNM
        const u64 it0 = gnm_scene::prof_is_enabled() ? sceKernelGetProcessTime() : 0;
#endif
        while (!xenos_ring.data || xenos_ring.read == xenos_registers[reg]) {
#ifdef OTOMEDIUS_GNM
            const BranchSample empty = it0 ? sample_branch() : BranchSample{};
            const u64 empty_start = empty.wall;
            measuring_empty_ring = empty_start != 0;
            ring_doorbell_us = 0;
#endif
            xenos_ring_waiting = true;
#ifdef OTOMEDIUS_GNM
            g_ring_empty.store(true, std::memory_order_relaxed);
#endif
            if (pthread_cond_wait(&xenos_ring_cond, &xenos_lock)) stop("xenos ring wait failed");
#ifdef OTOMEDIUS_GNM
            g_ring_empty.store(false, std::memory_order_relaxed);
#endif
            xenos_ring_waiting = false;
#ifdef OTOMEDIUS_GNM
            if (ring_doorbell_us) {
                const u64 duration = ring_doorbell_us - empty_start;
                const u64 inside = doorbell_branch - empty.active;
                if (inside <= duration) gnm_scene::prof.branch_overlap_us += inside;
                else ++gnm_scene::prof.branch_invalid;
                gnm_scene::prof.queue_empty_us += ring_doorbell_us - empty_start;
                gnm_scene::prof.queue_wake_us += sceKernelGetProcessTime() - ring_doorbell_us;
            }
            measuring_empty_ring = false;
#endif
        }
#ifdef OTOMEDIUS_GNM
        if (it0) gnm_scene::prof_add_idle_us(sceKernelGetProcessTime() - it0);
#endif
        xenos_executing = true;
        const u32 mask = xenos_ring.words - 1;
        while (xenos_ring.read != xenos_registers[reg]) {
            const u32 start = xenos_ring.read;
            const u32 end = xenos_registers[reg];
            const u32 pending = (end - start) & mask;
            const u8* ring_data = xenos_ring.data;
            guard.release();
            u32 budget = 0x400000;
#ifdef OTOMEDIUS_GNM
            const u64 rt0 = gnm_scene::prof.enabled ? sceKernelGetProcessTime() : 0;
#endif
            execute_xenos_stream({ring_data, start, mask, pending}, 0, budget);
#ifdef OTOMEDIUS_GNM
            if (gnm_scene::prof.enabled) gnm_scene::prof.ring_us += sceKernelGetProcessTime() - rt0;
#endif
            guard.acquire();
            xenos_ring.read = end;
            write_xenos_register(static_cast<u32>(rex::xenos::Register::CP_RB_RPTR), end);
            if (xenos_ring.writeback)
                reinterpret_cast<be_u32*>(xenos_ring.writeback)->Store(end, std::memory_order_release);
            if (++xenos_ring.submissions <= 8)
                trace("OTOMEDIUS XENOS SUBMISSION PASS start=%u end=%u words=%u me_words=%u me_flags=%08x masked_points=%u",
                      start, end, pending, xenos_micro_engine_size, xenos_micro_engine[0], xenos_masked_points);
        }
        guard.release();
        {
            KernelLock kguard;
            finish_xenos_submission();
            if (xenos_pending_interrupts) {
                const u32 pending = xenos_pending_interrupts;
                xenos_pending_interrupts = 0;
#ifdef OTOMEDIUS_GNM
                const u64 qt0 = gnm_scene::prof_is_enabled() ? sceKernelGetProcessTime() : 0;
#endif
                dispatch_xenos_interrupt(pending, 1, kguard);
#ifdef OTOMEDIUS_GNM
                if (qt0) gnm_scene::prof_add_irq_us(sceKernelGetProcessTime() - qt0);
#endif
            }
        }
        guard.acquire();
    }
}
} // namespace

#include "unbound.inc"

namespace rex::ppc {
namespace {
// Keep each host jmp_buf at a stable address for its guest thread's lifetime.
struct JumpTarget {
    u32 address;
    std::jmp_buf host;
    JumpTarget* next;
};
pthread_key_t jump_targets;
pthread_once_t jump_key_once = PTHREAD_ONCE_INIT;
void init_jump_key() {
    if (pthread_key_create(&jump_targets, [](void* data) {
            auto* target = static_cast<JumpTarget*>(data);
            while (target) {
                auto* next = target->next;
                std::free(target);
                target = next;
            }
        })) stop("jump buffer key allocation failed");
}
JumpTarget* find_jump(u32 address) {
    if (pthread_once(&jump_key_once, init_jump_key)) stop("jump buffer key initialization failed");
    auto* entry = static_cast<JumpTarget*>(pthread_getspecific(jump_targets));
    while (entry && entry->address != address) entry = entry->next;
    return entry;
}
}
std::jmp_buf& GetJumpBuffer(u32 address) {
    if (auto* existing = find_jump(address)) return existing->host;
    auto* entry = static_cast<JumpTarget*>(std::calloc(1, sizeof(JumpTarget)));
    if (!entry) stop("jump buffer allocation failed");
    entry->address = address;
    entry->next = static_cast<JumpTarget*>(pthread_getspecific(jump_targets));
    if (pthread_setspecific(jump_targets, entry)) stop("jump buffer registration failed");
    return entry->host;
}
[[noreturn]] void LongJump(u32 address, int value) {
    auto* entry = find_jump(address);
    if (!entry) stop("unknown guest jump buffer");
    std::longjmp(entry->host, value);
}
namespace detail {
MMIORecipient mmio_slots[2]{
    {nullptr, [](void*, u32 addr) { return MMIOLoad32(addr); },
              [](void*, u32 addr, u32 value) { MMIOStore32(addr, value); }},
    {nullptr, [](void*, u32 addr) { return MMIOLoad32(addr); },
              [](void*, u32 addr, u32 value) { MMIOStore32(addr, value); }},
};
}
static void unresolved_guest_call(PPCContext& ctx, u8* base) {
    trace("OTOMEDIUS PPC CALL lr=%08x ctr=%08x sp=%08x r3=%08x r4=%08x r11=%08x r12=%08x",
          u32(ctx.lr),ctx.ctr.u32,ctx.r1.u32,ctx.r3.u32,ctx.r4.u32,ctx.r11.u32,ctx.r12.u32);
    u32 frame = ctx.r1.u32;
    for (unsigned i = 0; i < 12; ++i) {
        if ((frame & 15) || !(in_worker(frame, 4) ||
            contains(frame, 4, stack_low, stack_high - stack_low))) break;
        const u32 parent = read_word(base + frame);
        if (parent <= frame || parent - frame < 8 || !(in_worker(parent - 8, 8) ||
            contains(parent - 8, 8, stack_low, stack_high - stack_low))) break;
        trace("OTOMEDIUS PPC FRAME sp=%08x saved=%08x/%08x", frame,
              read_word(base + parent - 8), read_word(base + parent - 4));
        frame = parent;
    }
    stop("indirect dispatch", 1, u32(ctx.lr));
}
PPCFunc* ResolveFunction(u32 address) {
    if (address >= xam_thunks && !(address & 3) &&
        address - xam_thunks < sizeof(xam_exports) / sizeof(*xam_exports) * 4)
        return xam_entry;
    const auto caller = reinterpret_cast<intptr_t>(__builtin_return_address(0));
    trace("OTOMEDIUS unresolved indirect address=%08x caller_delta=%lld", address,
          static_cast<long long>(caller - reinterpret_cast<intptr_t>(&ResolveFunction)));
    return unresolved_guest_call;
}
void Trap(PPCContext& ctx, u8*, u16) { stop("guest trap", 1, u32(ctx.lr)); }
u32 MMIOLoad32(u32 address) {
#ifdef OTOMEDIUS_GNM
    const u64 mt0 = gnm_scene::prof_is_enabled() ? sceKernelGetProcessTime() : 0;
#endif
    if (MMIOBlockOf(address) == MMIOBlock::kAPU) {
        AudioLock guard;
        if (const u32* value = xma_control_register(address)) {
#ifdef OTOMEDIUS_GNM
            if (mt0) { main_mmio_calls.fetch_add(1, std::memory_order_relaxed); main_mmio_us.fetch_add(sceKernelGetProcessTime() - mt0, std::memory_order_relaxed); }
#endif
            return *value;
        }
    }
    if (MMIOBlockOf(address) != MMIOBlock::kGPU || (address & 3)) {
        trace("OTOMEDIUS MMIO read address=%08x\n", address);
        stop("MMIO unsupported");
    }
    XenosLock guard;
    const u32 reg = (address - MMIOBlockBase(MMIOBlock::kGPU)) / 4;
    const auto fixed = xenos::ReadFixedRegister(reg, rex::VideoMode{});
    const u32 res = fixed ? *fixed : xenos_registers[reg];
#ifdef OTOMEDIUS_GNM
    if (mt0) { main_mmio_calls.fetch_add(1, std::memory_order_relaxed); main_mmio_us.fetch_add(sceKernelGetProcessTime() - mt0, std::memory_order_relaxed); }
#endif
    return res;
}
void MMIOStore32(u32 address, u32 value) {
#ifdef OTOMEDIUS_GNM
    const u64 mt0 = gnm_scene::prof_is_enabled() ? sceKernelGetProcessTime() : 0;
#endif
    if (MMIOBlockOf(address) == MMIOBlock::kAPU) {
        AudioLock guard;
        if (u32* reg = xma_control_register(address)) {
            *reg = value;
#ifdef OTOMEDIUS_GNM
            if (mt0) { main_mmio_calls.fetch_add(1, std::memory_order_relaxed); main_mmio_us.fetch_add(sceKernelGetProcessTime() - mt0, std::memory_order_relaxed); }
#endif
            return;
        }
    }
    if (MMIOBlockOf(address) != MMIOBlock::kGPU || (address & 3)) {
        trace("OTOMEDIUS MMIO write address=%08x value=%08x\n", address, value);
        stop("MMIO unsupported");
    }
    XenosLock guard;
    const u32 reg = (address - MMIOBlockBase(MMIOBlock::kGPU)) / 4;
    write_xenos_register(reg, value);
    if (reg == static_cast<u32>(xenos::Register::CP_RB_WPTR)) {
        if (!xenos_ring.data || value >= xenos_ring.words) stop("invalid Xenos write pointer");
#ifdef OTOMEDIUS_GNM
        if (measuring_empty_ring && !ring_doorbell_us && value != xenos_ring.read) {
            const auto sample = sample_branch();
            doorbell_branch = sample.active;
            ring_doorbell_us = sample.wall;
        }
#endif
        if (xenos_ring_waiting && pthread_cond_signal(&xenos_ring_cond)) stop("xenos ring wake failed");
    }
#ifdef OTOMEDIUS_GNM
    if (mt0) { main_mmio_calls.fetch_add(1, std::memory_order_relaxed); main_mmio_us.fetch_add(sceKernelGetProcessTime() - mt0, std::memory_order_relaxed); }
#endif
}
} // namespace rex::ppc

u64 rex::Clock::QueryGuestTickCount() {
    return sceKernelGetProcessTime() * 50; // Xenon timebase is 50 MHz.
}
extern "C" void __assert_fail(const char*, const char*, int, const char*) {
    stop("generated PPC assertion");
}

// The game's main D3D wait loop polls a scratch fence until its unsigned
// distance test succeeds. Its callback also handles timeout and cancellation.
extern "C" void __imp__sub_822CBBF0(PPCContext&, uint8_t*);
extern "C" void sub_822CBBF0(PPCContext& ctx, uint8_t* base) {
    const bool main_wait = ctx.lr == 0x822C79D8 && ctx.r13.u32 == pcr_address;
    __imp__sub_822CBBF0(ctx, base);
    if (!main_wait || !ctx.r3.u32 || !fence_wakeup) return;
    static u32 prior_device, prior_target;
    static unsigned polls;
    const u32 device = ctx.r31.u32;
    const u32 target = ctx.r30.u32;
    if (prior_device != device || prior_target != target) {
        prior_device = device;
        prior_target = target;
        polls = 0;
    }
    if (++polls < 8) return;
    polls = 0;
    const u32 address = read_word(checked(device + 11024, 4));
    if (address & 3) return;
    const auto* fence = reinterpret_cast<const be_u32*>(checked(address, 4));
    main_polling_fence.store(true, std::memory_order_seq_cst);
    const u32 next = read_word(checked(device + 11036, 4));
    const u32 completed_value = fence->Load(std::memory_order_acquire);
    if (next - target < next - completed_value) {
        const u64 begin =
#ifdef OTOMEDIUS_GNM
            gnm_scene::prof.enabled ? sceKernelGetProcessTime() : 0;
#else
            0;
#endif
        OrbisKernelUseconds timeout = 300;
        sceKernelWaitEventFlag(fence_wakeup, 1,
            ORBIS_KERNEL_EVF_WAITMODE_OR | ORBIS_KERNEL_EVF_WAITMODE_CLEAR_PAT, nullptr, &timeout);
        if (begin) main_fence_sleep_us.fetch_add(sceKernelGetProcessTime() - begin, std::memory_order_relaxed);
    }
    main_polling_fence.store(false, std::memory_order_seq_cst);
}

// Override weak sub_8217ACA0 (matrix -> XYZ Euler angles).
// The original PPC code computes rx = asinf(clamp(M[1][2] / cosf(ry), -1, 1)), which has a
// sqrt(2*eps) singularity when ry ≈ ±90° and rx ≈ ±90° (Stage 1 ocean camera): a single
// float32 ULP in M[0][2] (≈0.999982) shifts cos(ry) by ~1e-5 and creates +2.5°..+4.4°
// positive-only horizon roll spikes. Using atan2(M[1][2], M[2][2]) in double precision is
// algebraically identical (mod 2*pi) and completely eliminates the singularity.
extern "C" void sub_8217ACA0(PPCContext& ctx, uint8_t* base) {
    auto rd_f32 = [base](u32 addr) -> double {
        const u32 bits = __builtin_bswap32(*reinterpret_cast<const u32*>(base + addr));
        float v;
        std::memcpy(&v, &bits, 4);
        return double(v);
    };
    auto wr_f32 = [base](u32 addr, float v) {
        u32 bits;
        std::memcpy(&bits, &v, 4);
        *reinterpret_cast<u32*>(base + addr) = __builtin_bswap32(bits);
    };
    const u32 out = ctx.r3.u32;
    const u32 mat = ctx.r4.u32;
    double m00 = rd_f32(mat + 0),  m01 = rd_f32(mat + 4),  m02 = rd_f32(mat + 8);
    double m10 = rd_f32(mat + 16), m11 = rd_f32(mat + 20), m12 = rd_f32(mat + 24);
    double m20 = rd_f32(mat + 32), m21 = rd_f32(mat + 36), m22 = rd_f32(mat + 40);
    const double l0 = std::sqrt(m00 * m00 + m01 * m01 + m02 * m02);
    const double l1 = std::sqrt(m10 * m10 + m11 * m11 + m12 * m12);
    const double l2 = std::sqrt(m20 * m20 + m21 * m21 + m22 * m22);
    if (l0 > 0.0) { m00 /= l0; m01 /= l0; m02 /= l0; }
    if (l1 > 0.0) { m10 /= l1; m11 /= l1; m12 /= l1; }
    if (l2 > 0.0) { m20 /= l2; m21 /= l2; m22 /= l2; }
    const double s = std::clamp(m02, -1.0, 1.0);
    const double ry = -std::asin(s);
    const double cy = std::cos(ry);
    double rx = 0.0, rz = 0.0;
    if (std::fabs(cy) > 1e-7) {
        rz = std::atan2(m01, m00);
        rx = std::atan2(m12, m22);
    } else {
        rx = 0.0;
        rz = std::atan2(-m10, m11);
    }
    wr_f32(out + 0, float(rx));
    wr_f32(out + 4, float(ry));
    wr_f32(out + 8, float(rz));
}

#ifdef OTOMEDIUS_GNM
namespace {
struct PcHist {
    static constexpr u32 kCap = 4096;
    static constexpr u32 kMask = kCap - 1;
    u32 keys[kCap]{};
    u32 counts[kCap]{};
    u64 total = 0;
    void clear() {
        std::memset(keys, 0, sizeof(keys));
        std::memset(counts, 0, sizeof(counts));
        total = 0;
    }
    void add(u32 addr) {
        ++total;
        if (!addr) return;
        u32 slot = (addr * 2654435761u) & kMask;
        for (u32 probe = 0; probe < 64; ++probe) {
            const u32 k = keys[slot];
            if (k == addr) { ++counts[slot]; return; }
            if (k == 0) { keys[slot] = addr; counts[slot] = 1; return; }
            slot = (slot + 1) & kMask;
        }
    }
    void write_top(FILE* f, const char* title, u32 top_n) const {
        struct Entry { u32 addr, cnt; };
        Entry best[64];
        if (top_n > 64) top_n = 64;
        u32 n = 0;
        for (u32 i = 0; i < kCap; ++i) {
            if (!keys[i]) continue;
            const Entry e{keys[i], counts[i]};
            if (n < top_n || e.cnt > best[n - 1].cnt) {
                u32 pos = n < top_n ? n++ : top_n - 1;
                while (pos > 0 && e.cnt > best[pos - 1].cnt) {
                    best[pos] = best[pos - 1];
                    --pos;
                }
                best[pos] = e;
            }
        }
        std::fprintf(f, "[%s] total=%llu\n", title, static_cast<unsigned long long>(total));
        for (u32 i = 0; i < n; ++i) {
            const double pct = total ? (100.0 * best[i].cnt / double(total)) : 0.0;
            std::fprintf(f, "  0x%08x  %6u  (%5.2f%%)\n", best[i].addr, best[i].cnt, pct);
        }
    }
};

static PcHist g_hist_main_all;
static PcHist g_hist_main_empty;
static PcHist g_hist_main_empty_outside;
static PcHist g_hist_workers_active;
static PcHist g_hist_win_empty_outside;
static PcHist g_hist_win_empty;
static PcHist g_hist_win_workers;

void* run_jaguar_sampler(void*) {
    u64 phase_all[8]{};
    u64 phase_empty[8]{};
    u64 phase_empty_out[8]{};
    u64 win_phase_empty[8]{};
    u64 ticks = 0;
    for (;;) {
        if (!gnm_scene::prof_is_enabled()) {
            sceKernelUsleep(250000);
            continue;
        }
        sceKernelUsleep(1000);
        const PPCContext* mc = g_main_ctx.load(std::memory_order_acquire);
        if (!mc) continue;
        const u32 lr = static_cast<u32>(mc->lr);
        const u32 phase = g_main_host_phase.load(std::memory_order_relaxed) & 7u;
        const bool ring_empty = g_ring_empty.load(std::memory_order_relaxed);
        const bool in_obj = (branch_clock.load(std::memory_order_relaxed) & branch_active) != 0;

        ++phase_all[phase];
        g_hist_main_all.add(lr);
        if (ring_empty) {
            ++phase_empty[phase];
            ++win_phase_empty[phase];
            g_hist_main_empty.add(lr);
            g_hist_win_empty.add(lr);
            if (!in_obj) {
                ++phase_empty_out[phase];
                g_hist_main_empty_outside.add(lr);
                g_hist_win_empty_outside.add(lr);
            }
        }
        for (unsigned i = 0; i < kMaxSampledWorkers; ++i) {
            const PPCContext* wc = g_worker_ctx[i].load(std::memory_order_acquire);
            if (!wc || g_worker_waiting[i].load(std::memory_order_relaxed)) continue;
            const u32 wlr = static_cast<u32>(wc->lr);
            if (wlr >= 0x82000000u && wlr < 0x83000000u) {
                g_hist_workers_active.add(wlr);
                g_hist_win_workers.add(wlr);
            }
        }
        if (++ticks % 5000 == 0) {
            char tmp_path[256], dst_path[256];
            const char* root = resolve_storage_root();
            std::snprintf(tmp_path, sizeof(tmp_path), "%s/.jaguar-profile.tmp", root);
            std::snprintf(dst_path, sizeof(dst_path), "%s/.jaguar-profile.txt", root);
            if (FILE* f = std::fopen(tmp_path, "wb")) {
                std::fprintf(f, "# Jaguar 1kHz PPCContext sampler (ticks=%llu)\n",
                             static_cast<unsigned long long>(ticks));
                std::fprintf(f, "# phases: 0=PPC 1=SetEvent 2=WaitEvents 3=CS 4=MMIO 5=FenceSleep 6=Delay\n");
                auto dump_phases = [&](const char* label, const u64 p[8]) {
                    u64 sum = 0;
                    for (int i = 0; i < 7; ++i) sum += p[i];
                    std::fprintf(f, "PHASES %-18s total=%llu :", label, static_cast<unsigned long long>(sum));
                    for (int i = 0; i < 7; ++i)
                        std::fprintf(f, " p%d=%llu(%.1f%%)", i, static_cast<unsigned long long>(p[i]),
                                     sum ? 100.0 * p[i] / double(sum) : 0.0);
                    std::fprintf(f, "\n");
                };
                dump_phases("all", phase_all);
                dump_phases("ring_empty", phase_empty);
                dump_phases("empty_outside_obj", phase_empty_out);
                dump_phases("last5s_empty", win_phase_empty);
                std::fprintf(f, "\n");
                g_hist_win_empty_outside.write_top(f, "LAST5S_EMPTY_OUTSIDE_82286390", 30);
                g_hist_win_empty.write_top(f, "LAST5S_EMPTY_ALL", 30);
                g_hist_win_workers.write_top(f, "LAST5S_WORKERS_ACTIVE", 25);
                g_hist_main_empty_outside.write_top(f, "CUMUL_EMPTY_OUTSIDE_82286390", 40);
                g_hist_main_empty.write_top(f, "CUMUL_EMPTY_ALL", 40);
                g_hist_workers_active.write_top(f, "CUMUL_WORKERS_ACTIVE", 30);
                g_hist_main_all.write_top(f, "CUMUL_MAIN_ALL", 30);
                std::fclose(f);
                std::rename(tmp_path, dst_path);
            }
            g_hist_win_empty_outside.clear();
            g_hist_win_empty.clear();
            g_hist_win_workers.clear();
            std::memset(win_phase_empty, 0, sizeof(win_phase_empty));
        }
    }
    return nullptr;
}
} // namespace
#endif

int main() {
    trace("OTOMEDIUS Orbis entry diagnostic");
    for (auto& bucket : lock_waiters)
        if (pthread_mutex_init(&bucket.mutex, nullptr) || pthread_cond_init(&bucket.condition, nullptr))
            stop("guest lock condition initialization failed");
    for (auto& cond : event_cond_pool)
        if (pthread_cond_init(&cond, nullptr))
            stop("event condition initialization failed");
    for (unsigned i = 0; i < kEventEvfPool; ++i) {
        char name[24];
        std::snprintf(name, sizeof(name), "oto_evf_%u", i);
        if (sceKernelCreateEventFlag(&event_evf_pool[i], name, ORBIS_KERNEL_EVF_ATTR_SINGLE, 0, nullptr) != 0)
            event_evf_pool[i] = nullptr;
    }
    if (pthread_mutex_init(&kernel_lock, nullptr) || pthread_mutex_init(&xenos_lock, nullptr) ||
        pthread_cond_init(&kernel_changed, nullptr) || pthread_cond_init(&xenos_ring_cond, nullptr))
        stop("kernel synchronization initialization failed");
    void* address = nullptr;
    const int result = sceKernelReserveVirtualRange(&address, address_space_size, 0, page);
    if (result || !address) {
        trace("OTOMEDIUS RESERVE rc=%08x\n", unsigned(result));
        stop("guest address space unavailable");
    }
    guest_base = static_cast<u8*>(address);
    commit(REX_IMAGE_BASE, REX_IMAGE_SIZE + dispatch_size);
    commit(0x30000000, 0x24000);
    commit(0xffca8000, 0x8000);
    commit(stack_low, stack_high - stack_low);
    load(_binary_image_bin_start, _binary_image_bin_end, REX_IMAGE_BASE, REX_IMAGE_SIZE);
    load(_binary_header_bin_start, _binary_header_bin_end, image_header, 0x5000);
    load(_binary_pcr_bin_start, _binary_pcr_bin_end, pcr_address, 0x2d8);
    if (std::memcmp(guest_base + image_header, "XEX2", 4)) stop("invalid XEX header");
    const u32 tls_header = optional_word(guest_base + image_header, 0x00020104);
    if (!tls_header || tls_header > 0x5000 - 16 ||
        read_word(guest_base + image_header + tls_header) != tls_slots ||
        read_word(guest_base + image_header + tls_header + 8) ||
        read_word(guest_base + image_header + tls_header + 12))
        stop("unexpected XEX TLS layout");
    if (uintptr_t(_binary_loader_bin_end) - uintptr_t(_binary_loader_bin_start) != 96)
        stop("invalid loader snapshot size");
    const u32 loader = read_word(_binary_loader_bin_start);
    if (!contains(loader, 92, loader_slot + page, image_header - loader_slot - page) ||
        read_word(guest_base + REX_IMAGE_BASE + 0x628) != loader_slot ||
        read_word(_binary_loader_bin_start + 92) != image_header)
        stop("invalid loader snapshot address");
    load(_binary_loader_bin_start + 4, _binary_loader_bin_end, loader, 92);
    write_word(guest_base + loader_slot, loader);
    // Bind the captured VdHSIOCalibrationLock import to Orbis-owned guest storage.
    initialize_critical_section(guest_base + video_calibration_lock, 255);
    write_word(guest_base + video_calibration_import, video_calibration_lock);
    for (const auto* entry = kPPCFuncMappings; entry->host; ++entry) {
        const u64 offset = entry->address - REX_CODE_BASE;
        if (!(offset & 3) && offset < REX_CODE_SIZE + REX_THUNK_RESERVE_SIZE)
            REX_LOOKUP_FUNC(guest_base, entry->address) = entry->host;
    }
    PPCContext ctx{};
    ctx.fpscr.InitHost();
    ctx.r1.u64 = stack_entry;
    ctx.r13.u64 = pcr_address;
    ctx.lr = 0xbcbcbcbc;
    ctx.vscr.nj = 1;
    if (sceKernelCreateEventFlag(&fence_wakeup, "oto_fence", ORBIS_KERNEL_EVF_ATTR_SINGLE,
                                 0, nullptr) != 0) fence_wakeup = nullptr;
    if (sceKernelCreateEventFlag(&present_wakeup, "oto_present", ORBIS_KERNEL_EVF_ATTR_SINGLE,
                                 0, nullptr) != 0) present_wakeup = nullptr;
    trace("OTOMEDIUS PRESENT WAKE event=%u", unsigned(present_wakeup != nullptr));
    pthread_t display_thread;
    pthread_t command_thread;
    {
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 4u << 20); // 4 MiB stack for PS4 GLSL/ACO shader compiler
        const int rc = pthread_create(&command_thread, &attr, run_xenos_ring, nullptr);
        pthread_attr_destroy(&attr);
        if (rc || pthread_detach(command_thread)) stop("Xenos command thread creation failed");
    }
    {
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 1u << 20);
        const int rc = pthread_create(&display_thread, &attr, run_vblank, nullptr);
        pthread_attr_destroy(&attr);
        if (rc || pthread_detach(display_thread)) stop("Xenos VBlank worker failed");
    }
    trace("OTOMEDIUS entering Xbox 360 xstart");
#ifdef OTOMEDIUS_GNM
    g_main_ctx.store(&ctx, std::memory_order_release);
    {
        pthread_t sampler_thread;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 256u << 10);
        if (pthread_create(&sampler_thread, &attr, run_jaguar_sampler, nullptr) == 0)
            pthread_detach(sampler_thread);
        pthread_attr_destroy(&attr);
    }
#endif
    xstart(ctx, guest_base);
    stop("guest returned before checkpoint");
}
// Compare complete blocks only, preserving unsigned byte ordering at the first difference.
extern "C" int __wrap_memcmp(const void* left, const void* right, size_t size) {
    const auto* a = static_cast<const unsigned char*>(left);
    const auto* b = static_cast<const unsigned char*>(right);
    while (size >= 16) {
        const auto x = _mm_loadu_si128(reinterpret_cast<const __m128i_u*>(a));
        const auto y = _mm_loadu_si128(reinterpret_cast<const __m128i_u*>(b));
        const unsigned diff = unsigned(_mm_movemask_epi8(_mm_cmpeq_epi8(x, y))) ^ 0xffffu;
        if (diff) {
            const unsigned i = __builtin_ctz(diff);
            return int(a[i]) - int(b[i]);
        }
        a += 16;
        b += 16;
        size -= 16;
    }
    for (size_t i = 0; i < size; ++i)
        if (a[i] != b[i]) return int(a[i]) - int(b[i]);
    return 0;
}

#ifdef OTOMEDIUS_GNM
extern "C" void __imp__sub_82286390(PPCContext&, uint8_t*);
extern "C" void sub_82286390(PPCContext& ctx, uint8_t* base) {
    if (ctx.r13.u32 != pcr_address) {
        __imp__sub_82286390(ctx, base);
        return;
    }
    const bool prev_inside = inside_object_traversal;
    inside_object_traversal = true;
    const bool prof = !prev_inside && branch_profile_enabled.load(std::memory_order_relaxed);
    u64 offset = 0;
    if (prof) {
        const u64 before = branch_clock.load(std::memory_order_relaxed);
        if (!(before & branch_active)) {
            offset = (before - sceKernelGetProcessTime()) & branch_mask;
            branch_clock.store(offset | branch_active, std::memory_order_release);
        }
    }
    __imp__sub_82286390(ctx, base);
    inside_object_traversal = prev_inside;
    if (!prev_inside) {
        flush_deferred_effect_wakes();
        if (prof) branch_clock.store((offset + sceKernelGetProcessTime()) & branch_mask, std::memory_order_release);
    }
}
// Each timed call is followed by an interval of 1..64 calls (mean 32.5).
// Different intervals avoid always selecting the same particle in a repeating list.
template<unsigned Index, void (*Original)(PPCContext&, uint8_t*)>
static void profile_effect_call(PPCContext& ctx, uint8_t* base) {
    auto& probe = effect_probes[Index];
    if (ctx.r13.u32 != pcr_address || !inside_object_traversal || --probe.countdown) {
        Original(ctx, base);
        return;
    }
    probe.random = probe.random * 1664525u + 1013904223u;
    probe.countdown = 1 + (probe.random >> 26);
    const u64 begin = sceKernelGetProcessTime();
    Original(ctx, base);
    probe.measured.fetch_add((1ull << 32) + (sceKernelGetProcessTime() - begin),
                             std::memory_order_relaxed);
}

extern "C" void __imp__sub_822A0970(PPCContext&, uint8_t*);
extern "C" void sub_822A0970(PPCContext& ctx, uint8_t* base) {
    profile_effect_call<0, __imp__sub_822A0970>(ctx, base);
}

extern "C" void __imp__sub_822A03B8(PPCContext&, uint8_t*);
extern "C" void sub_822A03B8(PPCContext& ctx, uint8_t* base) {
    profile_effect_call<1, __imp__sub_822A03B8>(ctx, base);
}

extern "C" void __imp__sub_822A0778(PPCContext&, uint8_t*);
extern "C" void sub_822A0778(PPCContext& ctx, uint8_t* base) {
    profile_effect_call<2, __imp__sub_822A0778>(ctx, base);
}

extern "C" void __imp__sub_822AA948(PPCContext&, uint8_t*);
extern "C" void sub_822AA948(PPCContext& ctx, uint8_t* base) {
    profile_effect_call<3, __imp__sub_822AA948>(ctx, base);
}

extern "C" void __imp__sub_822B74B8(PPCContext&, uint8_t*);
extern "C" void sub_822B74B8(PPCContext& ctx, uint8_t* base) {
    if (ctx.r13.u32 == pcr_address) {
        const u32 match = (u32(ctx.lr) == pending_effect_wake.lr &&
                           ctx.r1.u32 == pending_effect_wake.sp &&
                           ctx.r3.u32 == pending_effect_wake.handle) ? ctx.r3.u32 : 0;
        pending_effect_wake = {};
        const u32 prev = redundant_effect_event;
        redundant_effect_event = match;
        profile_effect_call<4, __imp__sub_822B74B8>(ctx, base);
        redundant_effect_event = prev;
        return;
    }
    profile_effect_call<4, __imp__sub_822B74B8>(ctx, base);
}

// Lock-free atomic work-stealer for sub_82292670 + single-lock batch-wake for sub_822920C0.
static u32 g_92670_arr1 = 0;
static u32 g_92670_arr2 = 0;
static float g_92670_dt = 0.0f;
static std::atomic<i32> g_92670_cnt1{0};
static std::atomic<i32> g_92670_cnt2{0};

extern "C" void sub_8227D780(PPCContext&, uint8_t*);
extern "C" void sub_82292830(PPCContext&, uint8_t*);
extern "C" void __imp__sub_82292670(PPCContext&, uint8_t*);
extern "C" void sub_82292670(PPCContext& ctx, uint8_t* base) {
    const u64 saved_lr = ctx.lr;
    const u32 arr1 = g_92670_arr1;
    const u32 arr2 = g_92670_arr2;
    const f64 dt = f64(g_92670_dt);
    for (;;) {
        const i32 idx = g_92670_cnt1.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (idx < 0) break;
        ctx.r3.u64 = arr1 + u32(idx) * 1500u;
        ctx.f1.f64 = dt;
        sub_8227D780(ctx, base);
    }
    for (;;) {
        const i32 idx = g_92670_cnt2.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (idx < 0) break;
        ctx.r3.u64 = arr2 + u32(idx) * 596u;
        ctx.f1.f64 = dt;
        sub_82292830(ctx, base);
    }
    ctx.lr = saved_lr;
}

extern "C" void __imp__sub_822920C0(PPCContext&, uint8_t*);
extern "C" void sub_82291618(PPCContext&, uint8_t*);
extern "C" void sub_822920C0(PPCContext& ctx, uint8_t* base) {
    if (ctx.r13.u32 != pcr_address) {
        __imp__sub_822920C0(ctx, base);
        return;
    }
    const u32 r3 = ctx.r3.u32;
    const u32 r4 = ctx.r4.u32;
    if (read_word(base + r4) == 0) return;
    const u64 saved_lr = ctx.lr;
    const f64 f1 = ctx.f1.f64;
    if (read_word(base + r3 + 8u) != r4) {
        write_word(base + r3 + 8u, r4);
        u32 i = 0;
        while (i < read_word(base + r3)) {
            ctx.r3.u64 = read_word(base + r3 + 4u) + i * 1500u;
            ctx.r4.u64 = read_word(base + r3 + 8u);
            sub_82291618(ctx, base);
            ++i;
        }
    }
    const u32 cnt1 = read_word(base + r3 + 0u);
    const u32 arr1 = read_word(base + r3 + 4u);
    const u32 cnt2 = read_word(base + r3 + 32u);
    const u32 arr2 = read_word(base + r3 + 36u);
    u32 scale_bits = read_word(base + r3 + 16u);
    float scale_f;
    std::memcpy(&scale_f, &scale_bits, 4);
    const float dt = float(f64(scale_f) * f1);
    u32 dt_bits;
    std::memcpy(&dt_bits, &dt, 4);
    write_word(base + 0x82711D30u + 0u, arr1);
    write_word(base + 0x82711D30u + 4u, 0u);
    write_word(base + 0x82711D30u + 8u, arr2);
    write_word(base + 0x82711D30u + 12u, 0u);
    write_word(base + 0x82711D30u + 16u, dt_bits);
    g_92670_arr1 = arr1;
    g_92670_arr2 = arr2;
    g_92670_dt = dt;
    g_92670_cnt1.store(i32(cnt1), std::memory_order_release);
    g_92670_cnt2.store(i32(cnt2), std::memory_order_release);
    if (cnt1 + cnt2 <= 2u) {
        ctx.r3.u64 = 0;
        sub_82292670(ctx, base);
        ctx.lr = saved_lr;
        return;
    }
    // Wake all 3 workers under a single KernelLock, flushing EVFs outside the lock.
    {
        PendingEvfWakes wakes;
        {
            KernelLock guard;
            const u64 now = fast_tsc();
            for (u32 k = 0; k < 3; ++k) {
                const u32 h = read_word(base + 0x82711D18u + k * 4u);
                const int slot = find_event_slot(h);
                if (slot >= 0) {
                    u8* ev = guest_base + event_objects + unsigned(slot) * event_stride;
                    event_last_signal_tsc[slot].store(now, std::memory_order_relaxed);
                    if (!read_word(ev + 4)) {
                        write_word(ev + 4, 1);
                        if (event_waiters[slot].load(std::memory_order_relaxed)) notify_event_collect(ev, wakes);
                    }
                }
            }
        }
        wakes.flush();
    }
    ctx.r3.u64 = 0;
    sub_82292670(ctx, base);
    if (deferred_effect_mask) flush_deferred_effect_wakes();
    {
        KernelLock guard;
        u8* done_evs[3];
        for (u32 k = 0; k < 3; ++k) {
            const u32 h = read_word(base + 0x82711D24u + k * 4u);
            done_evs[k] = find_wait_object(h);
            if (!done_evs[k]) unbound("invalid 920C0 done handle", ctx);
        }
        wait_events(done_evs, 3, true, 0, ctx, guard);
    }
    ctx.lr = saved_lr;
}

// Native SSSE3 big-endian 4x4 float matrix multiply (out = A * B) for any alignment.
extern "C" void __imp__sub_822DDC58(PPCContext&, uint8_t*);
extern "C" void sub_822DDC58(PPCContext& ctx, uint8_t* base) {
#if defined(__SSSE3__)
    ctx.fpscr.SetFlushMode(ctx.vscr.nj);
    const __m128i bswap = _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12);
    const u8* a_ptr = base + ctx.r4.u32;
    const u8* b_ptr = base + ctx.r5.u32;
    u8* o_ptr = base + ctx.r3.u32;

    const __m128 b0 = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(b_ptr +  0)), bswap));
    const __m128 b1 = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(b_ptr + 16)), bswap));
    const __m128 b2 = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(b_ptr + 32)), bswap));
    const __m128 b3 = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(b_ptr + 48)), bswap));

    __m128 out[4];
    for (int i = 0; i < 4; ++i) {
        const __m128 a = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(a_ptr + i * 16)), bswap));
        __m128 r = _mm_mul_ps(_mm_shuffle_ps(a, a, _MM_SHUFFLE(0, 0, 0, 0)), b0);
        r = _mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(a, a, _MM_SHUFFLE(1, 1, 1, 1)), b1), r);
        r = _mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(a, a, _MM_SHUFFLE(2, 2, 2, 2)), b2), r);
        r = _mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(a, a, _MM_SHUFFLE(3, 3, 3, 3)), b3), r);
        out[i] = r;
    }
    for (int i = 0; i < 4; ++i) {
        _mm_storeu_si128(reinterpret_cast<__m128i*>(o_ptr + i * 16), _mm_shuffle_epi8(_mm_castps_si128(out[i]), bswap));
    }
#else
    __imp__sub_822DDC58(ctx, base);
#endif
}

// Native memcpy for sub_822B6800 (returns dst in r3).
extern "C" void sub_822B6800(PPCContext& ctx, uint8_t* base) {
    const u32 n = ctx.r5.u32;
    if (n) std::memmove(base + ctx.r3.u32, base + ctx.r4.u32, n);
}

// Native SSSE3 D3DXVec4Transform (out=r3, vec4=r4, mat4x4=r5, returns r3).
extern "C" void __imp__sub_822DDB78(PPCContext&, uint8_t*);
extern "C" void sub_822DDB78(PPCContext& ctx, uint8_t* base) {
#if defined(__SSSE3__)
    ctx.fpscr.SetFlushMode(ctx.vscr.nj);
    const __m128i bswap = _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12);
    const u8* v_ptr = base + ctx.r4.u32;
    const u8* m_ptr = base + ctx.r5.u32;
    u8* o_ptr = base + ctx.r3.u32;
    const __m128 v  = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(v_ptr)), bswap));
    const __m128 m0 = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(m_ptr +  0)), bswap));
    const __m128 m1 = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(m_ptr + 16)), bswap));
    const __m128 m2 = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(m_ptr + 32)), bswap));
    const __m128 m3 = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(m_ptr + 48)), bswap));
    __m128 r = _mm_mul_ps(_mm_shuffle_ps(v, v, _MM_SHUFFLE(0, 0, 0, 0)), m0);
    r = _mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(v, v, _MM_SHUFFLE(1, 1, 1, 1)), m1), r);
    r = _mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(v, v, _MM_SHUFFLE(2, 2, 2, 2)), m2), r);
    r = _mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 3, 3, 3)), m3), r);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(o_ptr), _mm_shuffle_epi8(_mm_castps_si128(r), bswap));
#else
    __imp__sub_822DDB78(ctx, base);
#endif
}

static inline void store_be_f32(u8* p, float v) {
    u32 bits;
    std::memcpy(&bits, &v, 4);
    bits = __builtin_bswap32(bits);
    std::memcpy(p, &bits, 4);
}

// Native D3DXMatrixScaling (out=r3, sx=f1, sy=f2, sz=f3, returns r3).
extern "C" void sub_822DE068(PPCContext& ctx, uint8_t* base) {
    u8* o = base + ctx.r3.u32;
    std::memset(o, 0, 64);
    store_be_f32(o +  0, float(ctx.f1.f64));
    store_be_f32(o + 20, float(ctx.f2.f64));
    store_be_f32(o + 40, float(ctx.f3.f64));
    store_be_f32(o + 60, 1.0f);
}

// Native D3DXMatrixRotationX (out=r3, angle=f1, returns r3).
extern "C" void sub_822DE248(PPCContext& ctx, uint8_t* base) {
    const float a = float(ctx.f1.f64);
    const float s = std::sin(a), c = std::cos(a);
    u8* o = base + ctx.r3.u32;
    std::memset(o, 0, 64);
    store_be_f32(o +  0, 1.0f);
    store_be_f32(o + 20, c);
    store_be_f32(o + 24, s);
    store_be_f32(o + 36, -s);
    store_be_f32(o + 40, c);
    store_be_f32(o + 60, 1.0f);
}

// Native D3DXMatrixRotationY (out=r3, angle=f1, returns r3).
extern "C" void sub_822DE470(PPCContext& ctx, uint8_t* base) {
    const float a = float(ctx.f1.f64);
    const float s = std::sin(a), c = std::cos(a);
    u8* o = base + ctx.r3.u32;
    std::memset(o, 0, 64);
    store_be_f32(o +  0, c);
    store_be_f32(o +  8, -s);
    store_be_f32(o + 20, 1.0f);
    store_be_f32(o + 32, s);
    store_be_f32(o + 40, c);
    store_be_f32(o + 60, 1.0f);
}

// Native D3DXMatrixRotationZ (out=r3, angle=f1, returns r3).
extern "C" void sub_822DE698(PPCContext& ctx, uint8_t* base) {
    const float a = float(ctx.f1.f64);
    const float s = std::sin(a), c = std::cos(a);
    u8* o = base + ctx.r3.u32;
    std::memset(o, 0, 64);
    store_be_f32(o +  0, c);
    store_be_f32(o +  4, s);
    store_be_f32(o + 16, -s);
    store_be_f32(o + 20, c);
    store_be_f32(o + 40, 1.0f);
    store_be_f32(o + 60, 1.0f);
}

// Native wrapper for sub_82292B78(out=r3, mat=r4, vec=r5) -> D3DXVec4Transform(out, vec, mat)
// without stack frame or MXCSR DisableFlushMode() pipeline stall.
extern "C" void __imp__sub_82292B78(PPCContext&, uint8_t*);
extern "C" void sub_82292B78(PPCContext& ctx, uint8_t* base) {
#if defined(__SSSE3__)
    const u8* m_ptr = base + ctx.r4.u32;
    const u8* v_ptr = base + ctx.r5.u32;
    u8* o_ptr = base + ctx.r3.u32;
    const __m128i bswap = _mm_setr_epi8(3,2,1,0, 7,6,5,4, 11,10,9,8, 15,14,13,12);
    const __m128 v  = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(v_ptr)), bswap));
    const __m128 m0 = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(m_ptr +  0)), bswap));
    const __m128 m1 = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(m_ptr + 16)), bswap));
    const __m128 m2 = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(m_ptr + 32)), bswap));
    const __m128 m3 = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(m_ptr + 48)), bswap));
    __m128 r = _mm_mul_ps(_mm_shuffle_ps(v, v, _MM_SHUFFLE(0, 0, 0, 0)), m0);
    r = _mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(v, v, _MM_SHUFFLE(1, 1, 1, 1)), m1), r);
    r = _mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(v, v, _MM_SHUFFLE(2, 2, 2, 2)), m2), r);
    r = _mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 3, 3, 3)), m3), r);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(o_ptr), _mm_shuffle_epi8(_mm_castps_si128(r), bswap));
#else
    __imp__sub_82292B78(ctx, base);
#endif
}

// Native D3D9 64-byte shader constant flusher (sub_822CD200): direct memcpy instead of
// double-byteswapping lvx128/stvx128 into the PM4 command buffer.
extern "C" void __imp__sub_822CD200(PPCContext&, uint8_t*);
extern "C" void sub_822CD200(PPCContext& ctx, uint8_t* base) {
    u64 mask = ctx.r4.u64;
    if (!mask) {
        __imp__sub_822CD200(ctx, base);
        return;
    }
    const u32 dev = ctx.r3.u32;
    u32 reg = ctx.r5.u32;
    u32 src = ctx.r6.u32 - 4u;
    u32 ring = read_word(base + dev + 48u);
    while (mask) {
        const u32 skip = static_cast<u32>(__builtin_clzll(mask));
        const u32 ring_end = read_word(base + dev + 52u);
        mask <<= skip;
        src += skip << 6;
        const u32 run = (~mask == 0ull) ? 64u : static_cast<u32>(__builtin_clzll(~mask));
        const u32 cur_reg = reg + (skip << 4);
        const u32 words = run << 4;
        if (ring + ((words + 3u) << 2) >= ring_end) {
            write_word(base + dev + 48u, ring);
            ctx.r3.u64 = dev;
            ctx.r4.u64 = mask;
            ctx.r5.u64 = cur_reg;
            ctx.r6.u64 = src + 4u;
            __imp__sub_822CD200(ctx, base);
            return;
        }
        const u32 rem = ring & 0xFu;
        if (rem == 4u) {
            ring += 4u; write_word(base + ring, 0x80000000u);
        } else if (rem == 0u) {
            ring += 4u; write_word(base + ring, 0x80000000u);
            ring += 4u; write_word(base + ring, 0x80000000u);
        } else if (rem == 12u) {
            ring += 4u; write_word(base + ring, 0x80000000u);
            ring += 4u; write_word(base + ring, 0x80000000u);
            ring += 4u; write_word(base + ring, 0x80000000u);
        }
        ring += 4u;
        write_word(base + ring, ((words - 1u) << 16) | cur_reg);
        const u32 bytes = run << 6;
        std::memcpy(base + ring + 4u, base + ((src + 4u) & ~0xFu), bytes);
        src += bytes;
        ring += bytes;
        reg = cur_reg + words;
        mask = (run >= 64u) ? 0ull : (mask << run);
    }
    write_word(base + dev + 48u, ring);
}

// Native D3D9 4-byte constant flusher (sub_822CCE68): direct memcpy into PM4 command buffer.
extern "C" void __imp__sub_822CCE68(PPCContext&, uint8_t*);
extern "C" void sub_822CCE68(PPCContext& ctx, uint8_t* base) {
    u64 mask = ctx.r4.u64;
    if (!mask) {
        __imp__sub_822CCE68(ctx, base);
        return;
    }
    const u32 dev = ctx.r3.u32;
    u32 reg = ctx.r5.u32;
    u32 src = ctx.r6.u32 - 4u;
    u32 ring = read_word(base + dev + 48u);
    while (mask) {
        const u32 skip = static_cast<u32>(__builtin_clzll(mask));
        const u32 ring_end = read_word(base + dev + 52u);
        mask <<= skip;
        src += skip << 2;
        const u32 run = (~mask == 0ull) ? 64u : static_cast<u32>(__builtin_clzll(~mask));
        const u32 cur_reg = reg + skip;
        const u32 bytes = run << 2;
        if (ring + bytes >= ring_end) {
            write_word(base + dev + 48u, ring);
            ctx.r3.u64 = dev;
            ctx.r4.u64 = mask;
            ctx.r5.u64 = cur_reg;
            ctx.r6.u64 = src + 4u;
            __imp__sub_822CCE68(ctx, base);
            return;
        }
        ring += 4u;
        write_word(base + ring, ((run - 1u) << 16) | cur_reg);
        std::memcpy(base + ring + 4u, base + src + 4u, bytes);
        src += bytes;
        ring += bytes;
        reg = cur_reg + run;
        mask = (run >= 64u) ? 0ull : (mask << run);
    }
    write_word(base + dev + 48u, ring);
}

// Native D3D9 24-byte texture fetch constant flusher (sub_822CD0A8): direct memcpy into PM4 ring.
extern "C" void __imp__sub_822CD0A8(PPCContext&, uint8_t*);
extern "C" void sub_822CD0A8(PPCContext& ctx, uint8_t* base) {
    u64 mask = ctx.r4.u64;
    if (!mask) {
        __imp__sub_822CD0A8(ctx, base);
        return;
    }
    const u32 dev = ctx.r3.u32;
    u32 ring = read_word(base + dev + 48u);
    const u32 ring_end = read_word(base + dev + 52u);
    if (ring + 2064u >= ring_end) {
        __imp__sub_822CD0A8(ctx, base);
        return;
    }
    u32 reg = 18432u;
    u32 src = dev + 1152u - 4u;
    while (mask) {
        const u32 skip = static_cast<u32>(__builtin_clzll(mask));
        mask <<= skip;
        const u32 run = (~mask == 0ull) ? 64u : static_cast<u32>(__builtin_clzll(~mask));
        const u32 cur_reg = reg + skip * 6u;
        src += skip * 24u;
        const u32 words = run * 6u;
        write_word(base + ring + 4u, 0x80000000u);
        ring += (ring & 7u);
        ring += 4u;
        write_word(base + ring, ((words - 1u) << 16) | cur_reg);
        const u32 bytes = run * 24u;
        std::memcpy(base + ring + 4u, base + src + 4u, bytes);
        src += bytes;
        ring += bytes;
        reg = cur_reg + words;
        mask = (run >= 64u) ? 0ull : (mask << run);
    }
    write_word(base + ring +  4u, 0x00025000u);
    write_word(base + ring +  8u, 0u);
    write_word(base + ring + 12u, 0x00025000u);
    write_word(base + ring + 16u, 0u);
    write_word(base + dev + 48u, ring + 16u);
}

// Optimize 5-worker fork-join collision barrier (sub_8228C278):
// - n == 0: skip all worker wakeups and waits.
// - n <= 4: run inline on main thread (0 syscalls, 0 thread wakeups).
// - n > 4: split across all 6 slices (main + 5 workers) and wake all 5 workers
//   under a single KernelLock (flushing EVFs outside the lock).
extern "C" void __imp__sub_8228C278(PPCContext&, uint8_t*);
extern "C" void sub_8228BDE0(PPCContext&, uint8_t*);
extern "C" void sub_8228C638(PPCContext&, uint8_t*);
extern "C" void sub_8228C278(PPCContext& ctx, uint8_t* base) {
    if (ctx.r13.u32 != pcr_address) {
        __imp__sub_8228C278(ctx, base);
        return;
    }
    const u64 saved_lr = ctx.lr;
    const u32 obj = ctx.r3.u32;
    sub_8228BDE0(ctx, base);
    const u32 list = read_word(base + obj + 16u);
    u32 n = 0;
    while (read_word(base + list + n * 12u) != 32u) ++n;
    std::memset(base + 0x82711CE8u, 0, 24);
    if (n == 0) {
        std::memset(base + 0x82711CB8u, 0, 48);
        ctx.lr = saved_lr;
        return;
    }
    if (n <= 4u) {
        write_word(base + 0x82711CB8u + 0u, 0u);
        write_word(base + 0x82711CB8u + 4u, n);
        for (u32 i = 1; i < 6; ++i) {
            write_word(base + 0x82711CB8u + i * 8u + 0u, n);
            write_word(base + 0x82711CB8u + i * 8u + 4u, n);
        }
        ctx.r3.u64 = obj;
        ctx.r4.u64 = 0;
        sub_8228C638(ctx, base);
        ctx.lr = saved_lr;
        return;
    }
    const u32 step = (n + 5u) / 6u;
    for (u32 i = 0; i < 6; ++i) {
        u32 s = i * step;
        if (s > n) s = n;
        u32 e = (i == 5u) ? n : (s + step);
        if (e > n) e = n;
        write_word(base + 0x82711CB8u + i * 8u + 0u, s);
        write_word(base + 0x82711CB8u + i * 8u + 4u, e);
    }
    // Wake all 5 workers under a single KernelLock, flushing EVFs outside the lock.
    {
        PendingEvfWakes wakes;
        {
            KernelLock guard;
            const u64 now = fast_tsc();
            for (u32 k = 0; k < 5; ++k) {
                const u32 h = read_word(base + 0x82711C90u + k * 4u);
                const int slot = find_event_slot(h);
                if (slot >= 0) {
                    u8* ev = guest_base + event_objects + unsigned(slot) * event_stride;
                    event_last_signal_tsc[slot].store(now, std::memory_order_relaxed);
                    if (!read_word(ev + 4)) {
                        write_word(ev + 4, 1);
                        if (event_waiters[slot].load(std::memory_order_relaxed)) notify_event_collect(ev, wakes);
                    }
                }
            }
        }
        wakes.flush();
    }
    // Main thread executes slice 0 in parallel with workers 0..4.
    ctx.r3.u64 = obj;
    ctx.r4.u64 = 0;
    sub_8228C638(ctx, base);
    // Wait for workers 0..4 to signal done_events[0..4].
    if (deferred_effect_mask) flush_deferred_effect_wakes();
    {
        KernelLock guard;
        u8* done_evs[5];
        for (u32 k = 0; k < 5; ++k) {
            const u32 h = read_word(base + 0x82711CA4u + k * 4u);
            done_evs[k] = find_wait_object(h);
            if (!done_evs[k]) unbound("invalid fork-join done handle", ctx);
        }
        wait_events(done_evs, 5, true, 0, ctx, guard);
    }
    ctx.lr = saved_lr;
}

#endif
