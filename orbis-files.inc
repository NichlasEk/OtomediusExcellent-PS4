namespace {
struct GuestFile {
    u32 handle;
    int fd;
    u64 length;
    u64 position;
    bool writable;
    bool movie;
    unsigned read_count;
};
GuestFile guest_files[64];
unsigned file_reads;

GuestFile* find_file(u32 handle) {
    if (!handle) return nullptr;
    for (auto& file : guest_files)
        if (file.handle == handle) return &file;
    return nullptr;
}

const char* resolve_data_root() {
    static const char* cached = nullptr;
    if (cached) return cached;
    static constexpr const char* kCandidates[]{
        "/otodata/",
        "/data/otomedius/",
        "/app0/otodata/",
    };
    for (const char* cand : kCandidates) {
        char probe[64];
        const size_t n = std::strlen(cand);
        if (n < 2 || n >= sizeof(probe)) continue;
        std::memcpy(probe, cand, n - 1);
        probe[n - 1] = 0;
        const int fd = sceKernelOpen(probe, O_RDONLY | O_DIRECTORY, 0);
        if (fd >= 0) {
            sceKernelClose(fd);
            cached = cand;
            trace("OTOMEDIUS DATA ROOT %s", cached);
            return cached;
        }
    }
    cached = "/otodata/";
    return cached;
}

int open_guest_readonly(const char* path) {
    int fd = sceKernelOpen(path, O_RDONLY, 0);
    if (fd >= 0 || static_cast<u32>(fd) != ORBIS_KERNEL_ERROR_ENOENT) return fd;
    const char* root = resolve_data_root();
    const size_t root_len = std::strlen(root);
    if (std::strncmp(path, root, root_len) != 0) return fd;

    char resolved[512];
    if (root_len == 0 || root_len >= sizeof(resolved)) return fd;
    // Strip trailing slash for directory traversal.
    std::memcpy(resolved, root, root_len - 1);
    size_t rlen = root_len - 1;
    resolved[rlen] = 0;

    const char* p = path + root_len;
    alignas(8) char dent_buf[4096];
    while (*p) {
        const char* slash = std::strchr(p, '/');
        const size_t clen = slash ? size_t(slash - p) : std::strlen(p);
        if (!clen) { p = slash ? slash + 1 : p; continue; }
        if (rlen + 1 + clen >= sizeof(resolved)) return fd;

        // First try the exact component name.
        resolved[rlen] = '/';
        std::memcpy(resolved + rlen + 1, p, clen);
        resolved[rlen + 1 + clen] = 0;
        if (slash) {
            const int dfd = sceKernelOpen(resolved, O_RDONLY | O_DIRECTORY, 0);
            if (dfd >= 0) {
                sceKernelClose(dfd);
                rlen += 1 + clen;
                p = slash + 1;
                continue;
            }
        } else {
            const int ffd = sceKernelOpen(resolved, O_RDONLY, 0);
            if (ffd >= 0) return ffd;
        }

        // Case-insensitive scan of the current directory via sceKernelGetdents.
        resolved[rlen] = 0;
        const int dir_fd = sceKernelOpen(resolved, O_RDONLY | O_DIRECTORY, 0);
        if (dir_fd < 0) return fd;
        bool matched = false;
        for (;;) {
            const int nread = sceKernelGetdents(dir_fd, dent_buf, sizeof(dent_buf));
            if (nread <= 0) break;
            for (int off = 0; off + 8 <= nread;) {
                const char* entry = dent_buf + off;
                u16 reclen = 0;
                std::memcpy(&reclen, entry + 4, 2);
                const unsigned namlen = static_cast<u8>(entry[7]);
                if (reclen < 8 + namlen || off + reclen > nread) break;
                off += reclen;
                if (namlen == clen && strncasecmp(entry + 8, p, clen) == 0) {
                    resolved[rlen] = '/';
                    std::memcpy(resolved + rlen + 1, entry + 8, clen);
                    rlen += 1 + clen;
                    resolved[rlen] = 0;
                    matched = true;
                    break;
                }
            }
            if (matched) break;
        }
        sceKernelClose(dir_fd);
        if (!matched) return fd;
        if (!slash) return sceKernelOpen(resolved, O_RDONLY, 0);
        p = slash + 1;
    }
    return fd;
}

bool guest_file_path(u32 attributes, char (&path)[512], bool& save) {
    const char* mount = resolve_data_root();
    constexpr char prefix[] = "GAME:\\";
    const u8* object = checked(attributes, 12);
    const u32 root = read_word(object);
    if (root && root != 0xfffffffd) return false;
    const u8* string = checked(read_word(object + 4), 8);
    const u16 length = read_short(string);
    if (!length || length > read_short(string + 2)) return false;
    const char* source = reinterpret_cast<const char*>(checked(read_word(string+4),length));
    const char* colon = static_cast<const char*>(std::memchr(source,':',length));
    if (!colon || colon+1 >= source+length || (colon[1] != '\\' && colon[1] != '/')) return false;
    const unsigned prefix_len = colon-source;
    const auto* mounted = find_save_mount(source,prefix_len);
    save = mounted != nullptr;
    if (!save && (prefix_len != 4 || strncasecmp(source,prefix,4))) return false;
    const char* directory = save ? mounted->path : mount;
    unsigned output = std::strlen(directory);
    if (output+length+1 >= sizeof(path)) return false;
    std::memcpy(path,directory,output);
    if (path[output-1] != '/') path[output++] = '/';
    unsigned component = output;
    for (unsigned i = prefix_len+2; i < length; ++i) {
        const unsigned char ch = source[i];
        if (ch < 32 || ch == ':' || (save && output == component && ch == '.')) return false;
        if (ch == '\\' || ch == '/') {
            if (output == component || (output == component + 1 && path[component] == '.') ||
                (output == component + 2 && path[component] == '.' && path[component + 1] == '.'))
                return false;
            path[output++] = '/';
            component = output;
        } else {
            path[output++] = static_cast<char>(ch);
        }
    }
    path[output] = 0;
    return output > component && std::strcmp(path + component, ".") && std::strcmp(path + component, "..");
}

void file_result(u32 address, u32 status, u32 value) {
    if (address) {
        u8* out = checked(address, 8);
        write_word(out, status);
        write_word(out + 4, value);
    }
}
} // namespace

REX_EXTERN(__imp__NtCreateFile) {
    using namespace rex::kernel;
    KernelLock guard;
    const u32 disposition = ctx.r10.u32;
    const u32 access = ctx.r4.u32;
    u8* handle = checked(ctx.r3.u32, 4);
    const u32 iosb = ctx.r6.u32;
    write_word(handle, kXInvalidHandleValue);
    char path[512];
    u32 status = X_STATUS_SUCCESS;
    const bool write_access = (access & 0x500d0116) != 0;
    bool save = false;
    if (!guest_file_path(ctx.r5.u32,path,save)) {
        status = X_STATUS_OBJECT_NAME_INVALID;
    } else if ((!save && (write_access || disposition != 1)) || disposition > 5) {
        status = X_STATUS_ACCESS_DENIED;
    } else {
        GuestFile* slot = nullptr;
        for (auto& file : guest_files) {
            if (!file.handle) {
                slot = &file;
                break;
            }
        }
        if (!slot) {
            status = X_STATUS_NO_MEMORY;
        } else {
            constexpr int modes[]{O_CREAT|O_TRUNC,0,O_CREAT|O_EXCL,O_CREAT,O_TRUNC,O_CREAT|O_TRUNC};
            const int flags = save ? (write_access ? O_RDWR : O_RDONLY) | O_NOFOLLOW | modes[disposition] : O_RDONLY;
            const int fd = save ? sceKernelOpen(path, flags, 0600) : open_guest_readonly(path);
            // Keep the file length in bytes. The SDK's libc stat layout and the
            // kernel ABI used by shadPS4 disagree on the offset of st_size.
            // Reads use pread, so seeking does not change the guest file position.
            const off_t end = fd >= 0 ? sceKernelLseek(fd, 0, SEEK_END) : -1;
            OrbisKernelStat stat_info{};
            if (fd < 0) {
                trace("OTOMEDIUS FILE open error=%08x path=%s\n", static_cast<u32>(fd), path);
                status = static_cast<u32>(fd) == ORBIS_KERNEL_ERROR_EEXIST ? X_STATUS_OBJECT_NAME_COLLISION :
                         static_cast<u32>(fd) == ORBIS_KERNEL_ERROR_ENOENT ? X_STATUS_OBJECT_NAME_NOT_FOUND :
                                                                          X_STATUS_ACCESS_DENIED;
            } else if (end < 0 || sceKernelFstat(fd, &stat_info) < 0 || !S_ISREG(stat_info.st_mode)) {
                sceKernelClose(fd);
                status = X_STATUS_OBJECT_NAME_INVALID;
            } else {
                const auto* extension = std::strrchr(path, '.');
                *slot = {next_handle, fd, static_cast<u64>(end), 0, save && write_access,
                         extension && !strcasecmp(extension,".wmv"), 0};
                next_handle += 4;
                write_word(handle, slot->handle);
            }
        }
    }
    file_result(iosb, status, status ? 0 : 1);
    ctx.r3.u64 = status;
    reached("NtCreateFile", ctx);
}

REX_EXTERN(__imp__NtQueryInformationFile) {
    using namespace rex::kernel;
    KernelLock guard;
    const GuestFile* file = find_file(ctx.r3.u32);
    const u32 type = ctx.r7.u32;
    u32 status = X_STATUS_SUCCESS;
    u32 length = 0;
    if (!file) {
        status = X_STATUS_INVALID_HANDLE;
    } else if (type == XFilePositionInformation && ctx.r6.u32 >= 8) {
        auto* position = checked(ctx.r5.u32,8);
        write_word(position, u32(file->position >> 32));
        write_word(position+4, u32(file->position));
        length = 8;
    } else if (type == XFileNetworkOpenInformation && ctx.r6.u32 >= sizeof(X_FILE_NETWORK_OPEN_INFORMATION)) {
        X_FILE_NETWORK_OPEN_INFORMATION info{};
        info.allocation_size = file->length;
        info.end_of_file = file->length;
        info.attributes = 0x20;
        length = sizeof(info);
        std::memcpy(checked(ctx.r5.u32, length), &info, length);
    } else if (type == XFileXctdCompressionInformation && ctx.r6.u32 >= sizeof(X_FILE_XCTD_COMPRESSION_INFORMATION)) {
        write_word(checked(ctx.r5.u32, 4), 0);
        status = X_STATUS_INVALID_PARAMETER;
    } else {
        trace("OTOMEDIUS FILE query class=%u length=%u\n", type, ctx.r6.u32);
        unbound("unsupported file information query", ctx);
    }
    file_result(ctx.r4.u32, status, length);
    ctx.r3.u64 = status;
    reached("NtQueryInformationFile", ctx);
}

REX_EXTERN(__imp__NtSetInformationFile) {
    using namespace rex::kernel;
    KernelLock guard;
    auto* file = find_file(ctx.r3.u32);
    const u32 type = ctx.r7.u32;
    u32 status = X_STATUS_SUCCESS;
    if (!file) {
        status = X_STATUS_INVALID_HANDLE;
    } else if (type != XFilePositionInformation && type != XFileEndOfFileInformation &&
               type != XFileAllocationInformation) {
        trace("OTOMEDIUS FILE unsupported set class=%u length=%u",type,ctx.r6.u32);
        status = X_STATUS_INVALID_INFO_CLASS;
    } else if (ctx.r6.u32 < 8) {
        status = X_STATUS_INFO_LENGTH_MISMATCH;
    } else {
        const auto* value = checked(ctx.r5.u32,8);
        const u64 size = (u64(read_word(value)) << 32) | read_word(value+4);
        if (size > INT64_MAX) status = X_STATUS_INVALID_PARAMETER;
        else if (type == XFilePositionInformation) file->position = size;
        else if (!file->writable) status = X_STATUS_ACCESS_DENIED;
        else if (type == XFileEndOfFileInformation || size < file->length) {
            if (sceKernelFtruncate(file->fd, size)) status = X_STATUS_UNSUCCESSFUL;
            else file->length = size;
        } else if (size > file->length) status = X_STATUS_NOT_IMPLEMENTED;
    }
    file_result(ctx.r4.u32,status,status == X_STATUS_SUCCESS ? 8 : 0);
    ctx.r3.u64 = status;
    reached("NtSetInformationFile",ctx);
}

REX_EXTERN(__imp__NtReadFile) {
    using namespace rex::kernel;
    KernelLock guard;
    GuestFile* file = find_file(ctx.r3.u32);
    u8* event = ctx.r4.u32 ? find_event(ctx.r4.u32) : nullptr;
    if (ctx.r5.u32 & ~1u) unbound("unsupported file completion APC", ctx);
    if (!file || (ctx.r4.u32 && !event)) {
        ctx.r3.u64 = X_STATUS_INVALID_HANDLE;
        return;
    }
    u64 offset = file->position;
    if (ctx.r10.u32) {
        const u8* source = checked(ctx.r10.u32, 8);
        const u64 value = (static_cast<u64>(read_word(source)) << 32) | read_word(source + 4);
        // Xbox uses negative values for requests relative to the current file pointer.
        if (value != UINT64_MAX && value != UINT64_MAX - 1) offset = value;
    }
    const u32 length = ctx.r9.u32;
    u32 status = X_STATUS_SUCCESS;
    u32 bytes = 0;
    if (length && offset >= file->length) {
        status = X_STATUS_END_OF_FILE;
    } else if (length) {
        u8* target = checked(ctx.r8.u32, length);
        const int fd = file->fd;
        guard.release();
        const auto result = static_cast<ssize_t>(sceKernelPread(fd, target, length, offset));
        guard.acquire();
        if (result < 0) {
            status = X_STATUS_UNSUCCESSFUL;
        } else {
            bytes = static_cast<u32>(result);
            file->position = offset + bytes;
            if (bytes && ++file_reads <= 6) {
                trace("OTOMEDIUS FILE READ PASS handle=%08x bytes=%u offset=%llu",
                              file->handle, bytes, static_cast<unsigned long long>(offset));
            }
        }
    }
    if (file->movie && ++file->read_count <= 6)
        trace("OTOMEDIUS MOVIE READ handle=%08x offset=%llu length=%u bytes=%u status=%08x",
              file->handle, static_cast<unsigned long long>(offset), length, bytes, status);
    file_result(ctx.r7.u32, status, bytes);
    if (event) {
        write_word(event + 4, 1);
        guard.notify();
    }
    ctx.r3.u64 = status;
    reached("NtReadFile", ctx);
}

REX_EXTERN(__imp__NtWriteFile) {
    using namespace rex::kernel;
    KernelLock guard;
    auto* file = find_file(ctx.r3.u32);
    auto* event = ctx.r4.u32 ? find_event(ctx.r4.u32) : nullptr;
    u32 status = X_STATUS_INVALID_HANDLE, bytes = 0;
    if (ctx.r5.u32 & ~1u) unbound("unsupported save completion callback",ctx);
    if (file && (!ctx.r4.u32 || event)) {
        status = X_STATUS_ACCESS_DENIED;
        if (file->writable) {
            u64 offset = file->position;
            if (ctx.r10.u32) {
                const auto* p = checked(ctx.r10.u32,8);
                const u64 requested = (u64(read_word(p)) << 32) | read_word(p+4);
                if (requested == UINT64_MAX) offset = file->length;
                else if (requested != UINT64_MAX-1) offset = requested;
            }
            const u32 length = ctx.r9.u32;
            ssize_t n = 0;
            if (length) {
                const u8* src = checked(ctx.r8.u32, length);
                const int fd = file->fd;
                guard.release();
                n = static_cast<ssize_t>(sceKernelPwrite(fd, src, length, offset));
                guard.acquire();
            }
            status = n < 0 ? X_STATUS_UNSUCCESSFUL : X_STATUS_SUCCESS;
            if (n >= 0) {
                bytes = u32(n);
                file->position = offset+bytes;
                file->length = std::max(file->length,file->position);
            }
        }
    }
    file_result(ctx.r7.u32,status,bytes);
    if (event) { write_word(event+4,1); guard.notify(); }
    ctx.r3.u64 = status;
    reached("NtWriteFile",ctx);
}

REX_EXTERN(__imp__NtFlushBuffersFile) {
    using namespace rex::kernel;
    KernelLock guard;
    auto* file = find_file(ctx.r3.u32);
    const u32 result = !file ? X_STATUS_INVALID_HANDLE : sceKernelFsync(file->fd) ? X_STATUS_UNSUCCESSFUL : X_STATUS_SUCCESS;
    file_result(ctx.r4.u32,result,0);
    ctx.r3.u64 = result;
    reached("NtFlushBuffersFile",ctx);
}

REX_EXTERN(__imp__NtClearEvent) {
    KernelLock guard;
    u8* event = find_event(ctx.r3.u32);
    ctx.r3.u64 = rex::kernel::X_STATUS_INVALID_HANDLE;
    if (event) {
        write_word(event + 4, 0);
        ctx.r3.u64 = 0;
    }
    reached("NtClearEvent", ctx);
}

REX_EXTERN(__imp__NtClose) {
    KernelLock guard;
    const u32 handle = ctx.r3.u32;
    if (auto* file = find_file(handle)) {
        if (sceKernelClose(file->fd) < 0) unbound("Orbis file close failed", ctx);
        *file = {};
        ctx.r3.u64 = 0;
        reached("NtClose", ctx);
        return;
    }
    for (unsigned i = 0; i < event_count; ++i) {
        if (event_handle_table[i] != handle || !handle) continue;
        event_handle_table[i] = 0;
        if (auto* listener = find_listener(handle)) *listener = {};
        ctx.r3.u64 = 0;
        reached("NtClose", ctx);
        return;
    }
    if (close_content_enum(handle)) { ctx.r3.u64 = 0; return; }
    if (auto* worker = find_worker(handle)) {
        worker->handle_closed = true;
        ctx.r3.u64 = 0;
        reached("NtClose",ctx);
        return;
    }
    unbound("unsupported close handle", ctx);
}
