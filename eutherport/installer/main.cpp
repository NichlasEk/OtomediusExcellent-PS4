#include "OrbisRecompProvisioner/Provisioner.h"
#include "cracktro_ui.h"
#include "fs_utils.h"
#include "http_server.h"
#include "lan_socket.h"
#include "pad_input.h"
#include "provisioner_state.h"
#include "sha256.h"
#include "tracker_audio.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#ifdef __ORBIS__
#include <orbis/libkernel.h>
#include <orbis/Net.h>
#include <orbis/NetCtl.h>
#include <orbis/Sysmodule.h>
#include <orbis/SystemService.h>
#define SLEEP_US(us) sceKernelUsleep(us)
#else
#define SLEEP_US(us) usleep(us)
#endif

using namespace orbis_provisioner;

bool assembleGamePackage(const std::string& recipePath, const std::string& executable,
                         const std::string& destination, std::string* out_sha256);

namespace {

struct ServerContext {
    std::string assets_dir;
    std::string data_dir;
    std::string pkg_dir;
    uint16_t port = 8080;
    uint64_t expected_eboot_size = 0;
    std::string expected_eboot_sha256;
    SharedProvisionerState* state = nullptr;
    std::atomic<bool> running{true};
    std::atomic<bool> ui_ok{false};
    std::atomic<uint64_t> uploaded_files{0};
    int listen_fd = -1;
};

static std::atomic<bool> g_stop{false};
static void onSignal(int) { g_stop.store(true); }

static std::string urlDecode(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '%' && i + 2 < in.size() &&
            std::isxdigit(static_cast<unsigned char>(in[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(in[i + 2]))) {
            auto hex = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                return c - 'A' + 10;
            };
            out.push_back(static_cast<char>((hex(in[i + 1]) << 4) | hex(in[i + 2])));
            i += 2;
        } else if (in[i] == '+') {
            out.push_back(' ');
        } else {
            out.push_back(in[i]);
        }
    }
    return out;
}

static std::string queryParam(const std::string& query, const std::string& key) {
    size_t pos = 0;
    while (pos < query.size()) {
        size_t amp = query.find('&', pos);
        if (amp == std::string::npos) amp = query.size();
        size_t eq = query.find('=', pos);
        if (eq != std::string::npos && eq < amp) {
            if (query.compare(pos, eq - pos, key) == 0) {
                return urlDecode(query.substr(eq + 1, amp - eq - 1));
            }
        }
        pos = amp + 1;
    }
    return {};
}

static bool sendAll(int fd, const void* data, size_t len) {
    const auto* p = static_cast<const uint8_t*>(data);
    while (len > 0) {
        ssize_t n = lan::send(fd, p, len, 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return false;
        }
        p += n;
        len -= static_cast<size_t>(n);
    }
    return true;
}

static void sendText(int fd, int code, const char* status, const char* ctype, const std::string& body) {
    char hdr[512];
    int n = std::snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %zu\r\n"
        "Connection: close\r\n"
        "Access-Control-Allow-Origin: *\r\n\r\n",
        code, status, ctype, body.size());
    sendAll(fd, hdr, static_cast<size_t>(n));
    if (!body.empty()) sendAll(fd, body.data(), body.size());
}

static const char* contentTypeFor(const std::string& name) {
    auto ends = [&](const char* s) {
        size_t l = std::strlen(s);
        return name.size() >= l && name.compare(name.size() - l, l, s) == 0;
    };
    if (ends(".html")) return "text/html; charset=utf-8";
    if (ends(".js")) return "application/javascript; charset=utf-8";
    if (ends(".wasm")) return "application/wasm";
    if (ends(".png")) return "image/png";
    if (ends(".jpg") || ends(".jpeg")) return "image/jpeg";
    if (ends(".ogg")) return "audio/ogg";
    if (ends(".tsv") || ends(".toml") || ends(".txt")) return "text/plain; charset=utf-8";
    if (ends(".json")) return "application/json; charset=utf-8";
    return "application/octet-stream";
}

static bool sendFile(int fd, const std::string& path, const char* ctype, bool gzipped) {
    uint64_t sz = 0;
    if (!GetFileSize(path, sz)) return false;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    char hdr[512];
    int n = std::snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: %s\r\n"
        "%s"
        "Content-Length: %llu\r\n"
        "Cache-Control: public, max-age=3600\r\n"
        "Connection: close\r\n\r\n",
        ctype,
        gzipped ? "Content-Encoding: gzip\r\n" : "",
        static_cast<unsigned long long>(sz));
    bool ok = sendAll(fd, hdr, static_cast<size_t>(n));
    std::vector<uint8_t> buf(65536);
    while (ok) {
        size_t r = std::fread(buf.data(), 1, buf.size(), f);
        if (r == 0) break;
        ok = sendAll(fd, buf.data(), r);
    }
    std::fclose(f);
    return ok;
}

static bool streamBodyToFile(int fd, const std::string& initial, uint64_t content_len,
                             const std::string& dst_path) {
    if (!EnsureParentDirectory(dst_path)) return false;
    const std::string part = dst_path + ".part";
    FILE* f = std::fopen(part.c_str(), "wb");
    if (!f) return false;
    uint64_t written = 0;
    if (!initial.empty()) {
        size_t take = static_cast<size_t>(std::min<uint64_t>(initial.size(), content_len));
        if (std::fwrite(initial.data(), 1, take, f) != take) {
            std::fclose(f);
            std::remove(part.c_str());
            return false;
        }
        written += take;
    }
    std::vector<uint8_t> buf(262144);
    while (written < content_len) {
        size_t want = static_cast<size_t>(std::min<uint64_t>(buf.size(), content_len - written));
        ssize_t r = lan::recv(fd, buf.data(), want, 0);
        if (r <= 0) {
            if (r < 0 && errno == EINTR) continue;
            std::fclose(f);
            std::remove(part.c_str());
            return false;
        }
        if (std::fwrite(buf.data(), 1, static_cast<size_t>(r), f) != static_cast<size_t>(r)) {
            std::fclose(f);
            std::remove(part.c_str());
            return false;
        }
        written += static_cast<uint64_t>(r);
    }
    bool closed = (std::fclose(f) == 0);
    if (closed && written == content_len && std::rename(part.c_str(), dst_path.c_str()) == 0) {
        return true;
    }
    std::remove(part.c_str());
    return false;
}

static bool isSafeSingleName(const std::string& s) {
    if (s.empty() || s.size() > 96) return false;
    for (char c : s) {
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_')) {
            return false;
        }
    }
    return s != "." && s != ".." && s.find("..") == std::string::npos;
}

static void handleClient(int fd, ServerContext& ctx) {
#ifndef __ORBIS__
    struct timeval tv{30, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif

    std::string req;
    req.reserve(4096);
    char tmp[4096];
    size_t hdr_end = std::string::npos;
    while (hdr_end == std::string::npos && req.size() < 65536) {
        ssize_t n = lan::recv(fd, tmp, sizeof(tmp), 0);
        if (n <= 0) break;
        req.append(tmp, static_cast<size_t>(n));
        hdr_end = req.find("\r\n\r\n");
    }
    if (hdr_end == std::string::npos) return;

    std::string header = req.substr(0, hdr_end);
    std::string initial_body = req.substr(hdr_end + 4);

    size_t sp1 = header.find(' ');
    size_t sp2 = (sp1 != std::string::npos) ? header.find(' ', sp1 + 1) : std::string::npos;
    if (sp1 == std::string::npos || sp2 == std::string::npos) {
        sendText(fd, 400, "Bad Request", "text/plain", "Bad Request");
        return;
    }
    std::string method = header.substr(0, sp1);
    std::string target = header.substr(sp1 + 1, sp2 - sp1 - 1);
    std::string path = target;
    std::string query;
    size_t qpos = target.find('?');
    if (qpos != std::string::npos) {
        path = target.substr(0, qpos);
        query = target.substr(qpos + 1);
    }

    uint64_t content_len = 0;
    {
        std::string lower = header;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        size_t cl = lower.find("\r\ncontent-length:");
        if (cl != std::string::npos) {
            content_len = std::strtoull(lower.c_str() + cl + 17, nullptr, 10);
        }
    }

    if (method == "GET" && (path == "/" || path == "/index.html")) {
        if (!sendFile(fd, ctx.assets_dir + "/site.html", "text/html; charset=utf-8", false)) {
            sendText(fd, 404, "Not Found", "text/plain", "Missing site.html");
        }
        return;
    }

    if (method == "GET" && path.rfind("/build/", 0) == 0) {
        std::string name = path.substr(7);
        if (!isSafeSingleName(name)) {
            sendText(fd, 403, "Forbidden", "text/plain", "Invalid asset name");
            return;
        }
        std::string gz_path = ctx.assets_dir + "/" + name + ".gz";
        std::string raw_path = ctx.assets_dir + "/" + name;
        uint64_t sz = 0;
        if (GetFileSize(gz_path, sz)) {
            sendFile(fd, gz_path, contentTypeFor(name), true);
            return;
        }
        if (GetFileSize(raw_path, sz)) {
            sendFile(fd, raw_path, contentTypeFor(name), false);
            return;
        }
        sendText(fd, 404, "Not Found", "text/plain", "Asset not found: " + name);
        return;
    }

    if (method == "GET" && path == "/has") {
        std::string rel = SanitizeRelativePath(queryParam(query, "path"));
        uint64_t want_size = std::strtoull(queryParam(query, "size").c_str(), nullptr, 10);
        uint64_t actual = 0;
        bool ok = !rel.empty() && GetFileSize(ctx.data_dir + "/" + rel, actual) && actual == want_size;
        sendText(fd, 200, "OK", "text/plain", ok ? "1" : "0");
        return;
    }

    if (method == "GET" && path == "/status") {
        std::lock_guard<std::mutex> lk(ctx.state->mu);
        char json[512];
        std::snprintf(json, sizeof(json),
            "{\"status\":\"%s\",\"progress\":%.3f,\"uploaded\":%llu,\"complete\":%s,\"ui_ok\":%s}",
            ctx.state->status_message.c_str(),
            ctx.state->progress,
            static_cast<unsigned long long>(ctx.uploaded_files.load()),
            ctx.state->provisioning_done ? "true" : "false",
            ctx.ui_ok.load() ? "true" : "false");
        sendText(fd, 200, "OK", "application/json", json);
        return;
    }

    if (method == "POST" && path == "/upload/file") {
        std::string rel = SanitizeRelativePath(queryParam(query, "path"));
        if (rel.empty()) {
            sendText(fd, 400, "Bad Request", "text/plain", "Invalid path");
            return;
        }
        std::string dst = ctx.data_dir + "/" + rel;
        if (!streamBodyToFile(fd, initial_body, content_len, dst)) {
            sendText(fd, 500, "Internal Server Error", "text/plain", "Failed to write " + rel);
            return;
        }
        uint64_t cnt = ++ctx.uploaded_files;
        {
            std::lock_guard<std::mutex> lk(ctx.state->mu);
            ctx.state->status_message = "Receiving game data (" + std::to_string(cnt) + " files)...";
            ctx.state->current_file = rel;
            ctx.state->progress = std::min(0.92, 0.15 + double(cnt) / 6500.0);
        }
        sendText(fd, 200, "OK", "text/plain", "OK");
        return;
    }

    if (method == "POST" && path == "/upload/eboot.bin") {
        if (content_len != ctx.expected_eboot_size) {
            sendText(fd, 400, "Bad Request", "text/plain", "Unexpected eboot.bin size");
            return;
        }
        {
            std::lock_guard<std::mutex> lk(ctx.state->mu);
            ctx.state->status_message = "Receiving & verifying eboot.bin...";
            ctx.state->progress = 0.94;
        }
        const std::string tmp_eboot = ctx.data_dir + "/.eboot.bin.tmp";
        if (!streamBodyToFile(fd, initial_body, content_len, tmp_eboot)) {
            sendText(fd, 500, "Internal Server Error", "text/plain", "Failed to receive eboot.bin");
            return;
        }
        std::string got_sha;
        if (!Sha256::HashFileHex(tmp_eboot, got_sha) || got_sha != ctx.expected_eboot_sha256) {
            std::remove(tmp_eboot.c_str());
            sendText(fd, 400, "Bad Request", "text/plain", "eboot.bin SHA-256 mismatch: " + got_sha);
            return;
        }
        {
            std::lock_guard<std::mutex> lk(ctx.state->mu);
            ctx.state->status_message = "Assembling EutherPort-Otomedius.pkg (AES-XTS)...";
            ctx.state->progress = 0.97;
        }
        const std::string out_pkg = ctx.pkg_dir + "/EutherPort-Otomedius.pkg";
        std::string pkg_sha;
        bool ok = assembleGamePackage(ctx.assets_dir + "/game.recipe", tmp_eboot, out_pkg, &pkg_sha);
        std::remove(tmp_eboot.c_str());
        if (!ok) {
            {
                std::lock_guard<std::mutex> lk(ctx.state->mu);
                ctx.state->status_message = "Failed to assemble EutherPort-Otomedius.pkg";
            }
            sendText(fd, 500, "Internal Server Error", "text/plain", "Failed to assemble game PKG");
            return;
        }
        {
            std::lock_guard<std::mutex> lk(ctx.state->mu);
            ctx.state->status_message = "DONE! Install /data/pkg/EutherPort-Otomedius.pkg";
            ctx.state->current_file = out_pkg;
            ctx.state->progress = 1.0;
            ctx.state->provisioning_done = true;
        }
        sendText(fd, 200, "OK", "text/plain", "OK " + out_pkg + " sha256=" + pkg_sha);
        return;
    }

    sendText(fd, 404, "Not Found", "text/plain", "Not Found");
}

static void* httpThreadMain(void* arg) {
    auto* ctx = static_cast<ServerContext*>(arg);
    while (ctx->running.load() && !g_stop.load()) {
        struct sockaddr_in cli{};
        socklen_t clen = sizeof(cli);
        int cfd = lan::accept(ctx->listen_fd, reinterpret_cast<struct sockaddr*>(&cli), &clen);
        if (cfd < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            break;
        }
        handleClient(cfd, *ctx);
        lan::close(cfd);
    }
    return nullptr;
}

static bool loadExecutableExpectation(const std::string& path, uint64_t& out_size, std::string& out_sha) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    char name[128]{}, sha[128]{};
    unsigned long long sz = 0;
    int n = std::fscanf(f, "%127s %llu %127s", name, &sz, sha);
    std::fclose(f);
    if (n != 3 || sz == 0 || std::strlen(sha) != 64) return false;
    out_size = sz;
    out_sha = sha;
    return true;
}

}  // namespace

int main() {
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
#ifndef __ORBIS__
    std::signal(SIGPIPE, SIG_IGN);
#endif

#ifdef __ORBIS__
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_NET);
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_NETCTL);
    sceNetInit();
    sceNetCtlInit();
    const std::string default_assets = "/app0/assets";
    const std::string default_data = "/data/otomedius";
    const std::string default_pkg = "/data/pkg";
#else
    const std::string default_assets = "./assets";
    const std::string default_data = "/tmp/otomedius-eutherport-data";
    const std::string default_pkg = "/tmp/otomedius-eutherport-pkg";
#endif

    auto envOr = [](const char* k, const std::string& def) {
        const char* v = std::getenv(k);
        return (v && *v) ? std::string(v) : def;
    };

    ServerContext srv;
    srv.assets_dir = envOr("OTOMEDIUS_ASSETS", default_assets);
    srv.data_dir = envOr("OTOMEDIUS_DATA", default_data);
    srv.pkg_dir = envOr("OTOMEDIUS_PKG_DIR", default_pkg);
    srv.port = static_cast<uint16_t>(std::strtoul(envOr("OTOMEDIUS_PORT", "8080").c_str(), nullptr, 10));

    EnsureDirectoryExists(srv.data_dir);
    EnsureDirectoryExists(srv.pkg_dir);

    if (!loadExecutableExpectation(srv.assets_dir + "/executable.tsv",
                                   srv.expected_eboot_size, srv.expected_eboot_sha256)) {
        std::fprintf(stderr, "Failed to read %s/executable.tsv\n", srv.assets_dir.c_str());
        return 1;
    }

    int lfd = lan::socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) {
        std::perror("socket");
        return 1;
    }
    int one = 1;
    lan::setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(srv.port);
    if (lan::bind(lfd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0 ||
        lan::listen(lfd, 16) < 0) {
        std::perror("bind/listen");
        lan::close(lfd);
        return 1;
    }
    srv.listen_fd = lfd;

    const std::string ip = DetectLocalIpv4Address();
    const std::string url = "http://" + ip + ":" + std::to_string(srv.port);
    std::printf("[Otomedius-EutherPort] Listening on %s (assets=%s, data=%s, pkg=%s)\n",
                url.c_str(), srv.assets_dir.c_str(), srv.data_dir.c_str(), srv.pkg_dir.c_str());
    std::fflush(stdout);

    GameManifest manifest;
    manifest.presenter = "Apothic TECH presents";
    manifest.title = "OTOMEDIUS-EUTHERPORT";
    manifest.title_id = "EPRT00061";
    manifest.data_root = srv.data_dir;
    manifest.single_file_upload = true;
    manifest.ready_title = "Otomedius Excellent";
    manifest.ready_package = "EutherPort-Otomedius.pkg";
    manifest.display_hint = "Open " + url + " on your computer   *   TRIANGLE = mute   *   ";

    SharedProvisionerState state;
    state.local_ip = ip;
    state.url = url;
    state.phase = ProvisionerPhase::kWaitingForUpload;
    state.status_message = "Open " + url + " in PC browser (TRIANGLE = mute)";
    srv.state = &state;

#ifdef __ORBIS__
    OrbisPthread http_tid{};
    OrbisPthreadAttr http_attr{};
    scePthreadAttrInit(&http_attr);
    scePthreadAttrSetstacksize(&http_attr, 1024 * 1024);
    scePthreadCreate(&http_tid, &http_attr, httpThreadMain, &srv, "otomedius-http");
    scePthreadAttrDestroy(&http_attr);
#else
    pthread_t http_tid{};
    pthread_create(&http_tid, nullptr, httpThreadMain, &srv);
#endif

    const bool headless = std::getenv("OTOMEDIUS_HEADLESS") != nullptr;
    if (headless) {
        while (!g_stop.load()) {
            SLEEP_US(50000);
        }
    } else {
        CracktroUi ui;
        const bool ui_ok = ui.Init(url);
        srv.ui_ok.store(ui_ok);
        if (ui_ok) {
            ui.LoadArtwork(srv.assets_dir + "/installer-art.bgra");
            ui.RenderFrame(manifest, state);
        }
#ifdef __ORBIS__
        sceSystemServiceHideSplashScreen();
#endif

        TrackerAudio audio;
        audio.Start(nullptr, 0, srv.assets_dir + "/starlight-valkyrie.mod");
        bool muted = false;

        PadInput pad;
        pad.Init();
        pad.SetLightBar(0, 220, 255);

        while (!g_stop.load()) {
            PadActions act = pad.Poll();
            if (act.toggle_mute) {
                muted = !muted;
                audio.SetMuted(muted);
                state.audio_muted.store(muted);
            }
            {
                std::lock_guard<std::mutex> lk(state.mu);
                if (state.provisioning_done) {
                    state.phase = ProvisionerPhase::kComplete;
                    pad.SetLightBar(40, 255, 130);
                }
            }
            if (ui_ok) {
                ui.RenderFrame(manifest, state);
            }
            SLEEP_US(16000);
        }

        ui.Shutdown();
        pad.Shutdown();
        audio.Stop();
    }

    srv.running.store(false);
    lan::shutdown(lfd, SHUT_RDWR);
    lan::close(lfd);
#ifdef __ORBIS__
    scePthreadJoin(http_tid, nullptr);
#else
    pthread_join(http_tid, nullptr);
#endif
    return 0;
}
