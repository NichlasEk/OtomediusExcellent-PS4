namespace {
const char* resolve_storage_root() {
    static const char* cached = nullptr;
    if (cached) return cached;
    int fd = sceKernelOpen("/otosave", O_RDONLY | O_DIRECTORY, 0);
    if (fd >= 0) {
        sceKernelClose(fd);
        cached = "/otosave";
        return cached;
    }
    fd = sceKernelOpen("/data/otomedius", O_RDONLY | O_DIRECTORY, 0);
    if (fd >= 0) {
        sceKernelClose(fd);
        sceKernelMkdir("/data/otomedius/save", 0777);
        fd = sceKernelOpen("/data/otomedius/save", O_RDONLY | O_DIRECTORY, 0);
        if (fd >= 0) {
            sceKernelClose(fd);
            cached = "/data/otomedius/save";
            return cached;
        }
    }
    cached = "/otosave";
    return cached;
}
constexpr unsigned content_record_size = 0x134;
struct ContentEnum {
    u32 handle, type, batch;
    int fd, offset, filled;
    alignas(8) char entries[4096];
};
ContentEnum content_enums[8];

ContentEnum* find_content_enum(u32 handle) {
    if (handle) for (auto& e : content_enums) if (e.handle == handle) return &e;
    return nullptr;
}
bool close_content_enum(u32 handle) {
    auto* e = find_content_enum(handle);
    if (!e) return false;
    sceKernelClose(e->fd);
    e->handle = 0;
    return true;
}

void content_result(PPCContext& ctx, KernelLock& guard, u32 ov_addr, u32 result, u32 count = 0, bool enum_result = false) {
    using namespace rex::kernel;
    ctx.r3.u64 = result;
    if (!ov_addr) return;
    u8* ov = checked(ov_addr,sizeof(XOVERLAPPED));
    if (XOverlappedGetCompletionRoutine(ov)) unbound("storage completion callback",ctx);
    XOverlappedSetLength(ov,count);
    XOverlappedSetExtendedError(ov,XHRESULTFromWin32(result));
    XOverlappedSetResult(ov,enum_result && result != X_ERROR_SUCCESS ? X_ERROR_FUNCTION_FAILED : result);
    if (const u32 handle = XOverlappedGetEvent(ov)) {
        auto* event = find_event(handle);
        if (!event) unbound("invalid storage event",ctx);
        write_word(event+4,1);
        guard.notify();
    }
    ctx.r3.u64 = X_ERROR_IO_PENDING;
}

bool local_storage() {
    const int fd = sceKernelOpen(resolve_storage_root(),O_RDONLY|O_DIRECTORY,0);
    if (fd < 0) return false;
    sceKernelClose(fd);
    return true;
}
bool save_component(const char* name, size_t size) {
    return size && size <= 42 && name[0] != '.' &&
           std::all_of(name,name+size,[](unsigned char c){ return c >= 32 && c != 127 && c != '/' && c != '\\' && c != ':'; });
}
}

REX_EXTERN(__imp__XamShowDeviceSelectorUI) {
    using namespace rex::kernel;
    KernelLock guard;
    const bool found = ctx.r3.u32 == 0 && ctx.r7.u32 && local_storage();
    if (ctx.r7.u32) write_word(checked(ctx.r7.u32,4), found ? 1 : 0);
    content_result(ctx,guard,ctx.r8.u32,found ? X_ERROR_SUCCESS : X_ERROR_DEVICE_NOT_CONNECTED);
    reached("XamShowDeviceSelectorUI",ctx);
}

REX_EXTERN(__imp__XamContentGetDeviceState) {
    using namespace rex::kernel;
    KernelLock guard;
    const u32 result = ctx.r3.u32 == 1 && local_storage() ? X_ERROR_SUCCESS : X_ERROR_DEVICE_NOT_CONNECTED;
    content_result(ctx,guard,ctx.r4.u32,result);
    reached("XamContentGetDeviceState",ctx);
}

REX_EXTERN(__imp__XamContentCreateEnumerator) {
    using namespace rex::kernel;
    KernelLock guard;
    const unsigned batch = ctx.r7.u32;
    if (ctx.r4.u32 > 1 || !ctx.r9.u32 || !batch || batch > UINT32_MAX/content_record_size) {
        ctx.r3.u64 = X_ERROR_INVALID_PARAMETER;
        return;
    }
    u8* handle = checked(ctx.r9.u32,4);
    write_word(handle,0);
    if (ctx.r8.u32) write_word(checked(ctx.r8.u32,4),batch*content_record_size);
    const u32 type = ctx.r5.u32;
    ctx.r3.u64 = X_ERROR_NOT_ENOUGH_MEMORY;
    for (auto& e : content_enums) {
        if (e.handle) continue;
        const int fd = sceKernelOpen(resolve_storage_root(),O_RDONLY|O_DIRECTORY,0);
        if (fd < 0) { ctx.r3.u64 = X_ERROR_DEVICE_NOT_CONNECTED; break; }
        e = {next_handle,type,batch,fd,0,0,{}};
        write_word(handle,next_handle);
        next_handle += 4;
        ctx.r3.u64 = X_ERROR_SUCCESS;
        break;
    }
    reached("XamContentCreateEnumerator",ctx);
}

REX_EXTERN(__imp__XamEnumerate) {
    using namespace rex::kernel;
    KernelLock guard;
    auto* e = find_content_enum(ctx.r3.u32);
    u32 count = 0, result = X_ERROR_INVALID_HANDLE;
    if (e && ctx.r5.u32 && !ctx.r4.u32) {
        const u32 capacity = std::min(e->batch,ctx.r6.u32/content_record_size);
        result = capacity ? X_ERROR_NO_MORE_FILES : X_ERROR_INSUFFICIENT_BUFFER;
        while (count < capacity) {
            if (e->offset == e->filled) {
                e->filled = sceKernelGetdents(e->fd,e->entries,sizeof(e->entries));
                e->offset = 0;
                if (e->filled <= 0) { if (e->filled < 0) result = X_ERROR_FUNCTION_FAILED; e->filled = 0; break; }
            }
            const char* entry = e->entries + e->offset;
            u16 length;
            if (e->filled-e->offset < 8) unbound("short storage directory entry",ctx);
            std::memcpy(&length,entry+4,2);
            const unsigned n = static_cast<u8>(entry[7]);
            if (length < 8+n || length > e->filled-e->offset) unbound("invalid storage directory entry",ctx);
            e->offset += length;
            if (!save_component(entry+8,n)) continue;
            char path[128];
            std::snprintf(path,sizeof(path),"%s/%.*s/.content",resolve_storage_root(),int(n),entry+8);
            const int fd = sceKernelOpen(path,O_RDONLY,0);
            if (fd < 0) continue;
            u8 record[content_record_size];
            const auto bytes = sceKernelPread(fd,record,sizeof(record),0);
            sceKernelClose(fd);
            if (bytes != sizeof(record) || read_word(record+4) != e->type) continue;
            std::memcpy(checked(ctx.r5.u32+count*content_record_size,content_record_size),record,sizeof(record));
            ++count;
            result = X_ERROR_SUCCESS;
        }
    }
    if (ctx.r7.u32) write_word(checked(ctx.r7.u32,4),count);
    content_result(ctx,guard,ctx.r8.u32,result,count,true);
    reached("XamEnumerate",ctx);
}

REX_EXTERN(__imp__XamContentGetDeviceData) {
    using namespace rex::kernel;
    if (ctx.r3.u32 != 1 || !ctx.r4.u32) { ctx.r3.u64 = X_ERROR_DEVICE_NOT_CONNECTED; return; }
    char cap_path[128];
    std::snprintf(cap_path, sizeof(cap_path), "%s/.capacity", resolve_storage_root());
    unsigned long long total = 16ull << 30, available = 1ull << 30;
    const int fd = sceKernelOpen(cap_path,O_RDONLY,0);
    if (fd >= 0) {
        char text[80]{};
        const auto n = sceKernelPread(fd,text,sizeof(text)-1,0);
        sceKernelClose(fd);
        if (n >= sizeof(text) || std::sscanf(text,"%llu %llu",&total,&available) != 2) {
            ctx.r3.u64 = X_ERROR_FUNCTION_FAILED;
            return;
        }
    } else if (!local_storage()) {
        ctx.r3.u64 = X_ERROR_DEVICE_NOT_CONNECTED;
        return;
    }
    u8* out = checked(ctx.r4.u32,0x50);
    std::memset(out,0,0x50);
    write_word(out,1);
    write_word(out+4,1);
    write_word(out+8,total >> 32); write_word(out+12,u32(total));
    write_word(out+16,available >> 32); write_word(out+20,u32(available));
    constexpr char name[] = "Local saves";
    for (unsigned i=0;i<sizeof(name)-1;++i) write_short(out+24+i*2,name[i]);
    ctx.r3.u64 = X_ERROR_SUCCESS;
    reached("XamContentGetDeviceData",ctx);
}

namespace {
struct SaveMount { char root[43], path[128]; };
SaveMount save_mounts[8];

bool get_save_root(u32 address, char (&name)[43]) {
    if (!address) return false;
    for (unsigned i=0;i<sizeof(name);++i) {
        name[i] = char(*checked(address+i,1));
        if (!name[i]) return save_component(name,i);
    }
    return false;
}
SaveMount* find_save_mount(const char* name, size_t len) {
    for (auto& m : save_mounts)
        if (len && len == std::strlen(m.root) && !strncasecmp(m.root,name,len)) return &m;
    return nullptr;
}
bool container_path(const u8* record, char (&path)[128]) {
    const char* name = reinterpret_cast<const char*>(record+264);
    const size_t n = strnlen(name,42);
    if (read_word(record+4) != 1 || !save_component(name,n)) return false;
    std::snprintf(path,sizeof(path),"%s/%.*s",resolve_storage_root(),int(n),name);
    return true;
}
bool store_content_file(const char* root,const char* name,const u8* bytes,u32 size) {
    char dest[160], temp[168];
    std::snprintf(dest,sizeof(dest),"%s/%s",root,name);
    std::snprintf(temp,sizeof(temp),"%s.tmp",dest);
    const int fd = sceKernelOpen(temp,O_CREAT|O_TRUNC|O_WRONLY|O_NOFOLLOW,0600);
    if (fd < 0) return false;
    u32 copied = 0;
    while (copied < size) {
        const auto n = static_cast<ssize_t>(sceKernelWrite(fd,bytes+copied,size-copied));
        if (n <= 0) break;
        copied += n;
    }
    const bool written = copied == size && sceKernelFsync(fd) == 0;
    const bool closed = sceKernelClose(fd) == 0;
    if (written && closed && !sceKernelRename(temp,dest)) return true;
    sceKernelUnlink(temp);
    return false;
}
}

REX_EXTERN(__imp__XamContentCreateEx) {
    using namespace rex::kernel;
    KernelLock guard;
    const u32 ov = read_word(checked(ctx.r1.u32+84,4));
    const u8* record = checked(ctx.r5.u32,content_record_size);
    const u32 mode = ctx.r6.u32 & 15;
    char root[43], path[128];
    u32 result = X_ERROR_INVALID_PARAMETER, disposition = 0;
    if (get_save_root(ctx.r4.u32,root) && container_path(record,path)) {
        auto* m = find_save_mount(root,std::strlen(root));
        if (!m) for (auto& slot : save_mounts) if (!slot.root[0]) { m = &slot; break; }
        const int fd = sceKernelOpen(path,O_RDONLY|O_DIRECTORY|O_NOFOLLOW,0);
        const bool existing = fd >= 0;
        if (existing) sceKernelClose(fd);
        if (!m) result = X_ERROR_NOT_ENOUGH_MEMORY;
        else if (mode == 1 && existing) result = X_ERROR_ALREADY_EXISTS;
        else if ((mode == 3 || mode == 5) && !existing) result = X_ERROR_PATH_NOT_FOUND;
        else if (mode >= 1 && mode <= 5) {
            if (existing && (mode == 2 || mode == 5)) {
                if (!store_content_file(path,".content",record,content_record_size)) {
                    result = X_ERROR_ACCESS_DENIED;
                } else {
                    std::strcpy(m->root,root);
                    std::strcpy(m->path,path);
                    result = X_ERROR_SUCCESS;
                    disposition = 2;
                }
            } else if (!existing && sceKernelMkdir(path,0700)) {
                result = X_ERROR_ACCESS_DENIED;
            } else if (!existing && !store_content_file(path,".content",record,content_record_size)) {
                sceKernelRmdir(path);
                result = X_ERROR_ACCESS_DENIED;
            } else {
                std::strcpy(m->root,root);
                std::strcpy(m->path,path);
                result = X_ERROR_SUCCESS;
                disposition = existing ? 2 : 1;
            }
        }
    }
    if (ctx.r7.u32) write_word(checked(ctx.r7.u32,4),disposition);
    if (ctx.r8.u32) write_word(checked(ctx.r8.u32,4),0);
    content_result(ctx,guard,ov,result);
    reached("XamContentCreateEx",ctx);
}

REX_EXTERN(__imp__XamContentClose) {
    using namespace rex::kernel;
    KernelLock guard;
    char root[43];
    auto* m = get_save_root(ctx.r3.u32,root) ? find_save_mount(root,std::strlen(root)) : nullptr;
    if (m) *m = {};
    content_result(ctx,guard,ctx.r4.u32,m ? X_ERROR_SUCCESS : X_ERROR_PATH_NOT_FOUND);
    reached("XamContentClose",ctx);
}

REX_EXTERN(__imp__XamContentSetThumbnail) {
    using namespace rex::kernel;
    KernelLock guard;
    char path[128];
    const bool ok = container_path(checked(ctx.r4.u32,content_record_size),path) && ctx.r6.u32 &&
                    store_content_file(path,".thumbnail",checked(ctx.r5.u32,ctx.r6.u32),ctx.r6.u32);
    content_result(ctx,guard,ctx.r7.u32,ok ? X_ERROR_SUCCESS : X_ERROR_ACCESS_DENIED);
    reached("XamContentSetThumbnail",ctx);
}

REX_EXTERN(__imp__XMsgStartIORequest) {
    using namespace rex::kernel;
    KernelLock guard;
    const u32 message = ctx.r4.u32, overlap = ctx.r5.u32, length = ctx.r7.u32;
    u32 result = X_E_INVALIDARG;
    if (ctx.r3.u32 == 0xfb && ctx.r6.u32) {
        if ((message == 0xb0006 && length == 24) || (message == 0xb0007 && length == 28)) {
            const u8* args = checked(ctx.r6.u32,length);
            result = read_word(args) == 0 ? X_E_SUCCESS : X_ERROR_NO_SUCH_USER;
        } else if (message == 0xb0008 && length == 8) {
            const u8* args = checked(ctx.r6.u32,8);
            const u32 count = read_word(args), entries = read_word(args+4);
            if (!count) result = X_E_SUCCESS;
            else if (count <= 1000 && entries && u64(entries)+8*count <= (1ull<<32)) {
                const auto* list = checked(entries,count*8);
                result = X_E_SUCCESS;
                for (u32 i=0;i<count && result==X_E_SUCCESS;++i) {
                    if (read_word(list+8*i)) { result = X_ERROR_NO_SUCH_USER; break; }
                    char name[32];
                    std::snprintf(name,sizeof(name),".achievement-%08x",read_word(list+8*i+4));
                    if (!store_content_file(resolve_storage_root(),name,list+8*i,8)) result = X_E_FAIL;
                }
            }
        }
    }
    content_result(ctx,guard,overlap,result);
    reached("XMsgStartIORequest",ctx);
}
