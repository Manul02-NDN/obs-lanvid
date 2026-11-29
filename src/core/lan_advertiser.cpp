#include "core/lan_advertiser.hpp"

#include <cstring>
#include <vector>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#if defined(__APPLE__)
#include <dns_sd.h>
#endif

namespace obs_lanvid {

namespace {

#if defined(_WIN32)
using RawSock = SOCKET;
constexpr RawSock kInvalidSock = INVALID_SOCKET;
void ensure_wsa() {
    static struct Once {
        Once() {
            WSADATA wd{};
            WSAStartup(MAKEWORD(2, 2), &wd);
        }
    } once;
    (void)once;
}
void close_sock(RawSock s) {
    if (s != INVALID_SOCKET) closesocket(s);
}
const char* platform_os() { return "Windows"; }
#else
using RawSock = int;
constexpr RawSock kInvalidSock = -1;
void ensure_wsa() {}
void close_sock(RawSock s) {
    if (s >= 0) ::close(s);
}
#if defined(__APPLE__)
const char* platform_os() { return "macOS"; }
#else
const char* platform_os() { return "Linux"; }
#endif
#endif

constexpr const char* kProbePrefix = "LVDS_PRB|";
constexpr const char* kRespPrefix  = "LVDS_RSP|";

std::string sanitize(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        out.push_back((c == '|' || c == '\r' || c == '\n') ? '_' : c);
    }
    return out;
}

RawSock bind_udp(uint16_t port, const std::string& bind_ip) {
    if (port == 0) return kInvalidSock;
    RawSock s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == kInvalidSock) return kInvalidSock;

    int reuse = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
#if !defined(_WIN32) && defined(SO_REUSEPORT)
    setsockopt(s, SOL_SOCKET, SO_REUSEPORT, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
#endif

    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = INADDR_ANY;
    if (!bind_ip.empty() && bind_ip != "0.0.0.0" && bind_ip != "auto") {
        in_addr mif{};
        if (inet_pton(AF_INET, bind_ip.c_str(), &mif) == 1) {
            (void)setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, reinterpret_cast<const char*>(&mif), sizeof(mif));
        }
    }
    sa.sin_port = htons(port);
    if (::bind(s, reinterpret_cast<const sockaddr*>(&sa), sizeof(sa)) != 0) {
        close_sock(s);
        return kInvalidSock;
    }
    return s;
}

}  // namespace

LanAdvertiser::~LanAdvertiser() {
    stop();
}

void LanAdvertiser::start_mdns(uint16_t video_stream_port, uint16_t tally_port, const std::string& device_name) {
#if defined(__APPLE__)
    stop_mdns();
    DNSServiceRef ref = nullptr;
    std::string name = device_name.empty() ? "OBS Studio - LanVid" : device_name;
    // Replace UTF-8 em-dash (U+2014) with ASCII hyphen for maximum Android NSD / router compatibility
    for (size_t pos = 0; (pos = name.find("\xE2\x80\x94", pos)) != std::string::npos;) {
        name.replace(pos, 3, "-");
    }

    TXTRecordRef txt_rec;
    TXTRecordCreate(&txt_rec, 0, nullptr);
    auto add_txt = [&](const char* k, const std::string& v) {
        if (!v.empty() && v.size() <= 255) {
            TXTRecordSetValue(&txt_rec, k, uint8_t(v.size()), v.data());
        }
    };
    add_txt("role", "video");
    add_txt("vport", std::to_string(video_stream_port));
    if (tally_port != 0) add_txt("tport", std::to_string(tally_port));
    add_txt("proto", "lvsp1");
    add_txt("ver", OBS_LANVID_VERSION);
    add_txt("app", "obs-lanvid");

    const DNSServiceErrorType err = DNSServiceRegister(
        &ref, 0, 0, name.c_str(), "_lanvid._udp", nullptr, nullptr,
        htons(video_stream_port), TXTRecordGetLength(&txt_rec), TXTRecordGetBytesPtr(&txt_rec),
        nullptr, nullptr);
    TXTRecordDeallocate(&txt_rec);
    if (err != kDNSServiceErr_NoError || !ref) return;

    mdns_handle_ = ref;
    mdns_stop_.store(false, std::memory_order_release);
    const int fd = DNSServiceRefSockFD(ref);
    if (fd >= 0) {
        mdns_thread_ = std::thread([this, ref, fd]() {
            while (!mdns_stop_.load(std::memory_order_acquire)) {
                pollfd pfd{fd, POLLIN, 0};
                const int r = ::poll(&pfd, 1, 100);
                if (r > 0 && (pfd.revents & POLLIN)) {
                    if (DNSServiceProcessResult(ref) != kDNSServiceErr_NoError) break;
                }
            }
        });
    }
#else
    (void)video_stream_port;
    (void)tally_port;
    (void)device_name;
#endif
}

void LanAdvertiser::stop_mdns() {
#if defined(__APPLE__)
    mdns_stop_.store(true, std::memory_order_release);
    if (mdns_thread_.joinable()) mdns_thread_.join();
    if (mdns_handle_) {
        DNSServiceRefDeallocate(static_cast<DNSServiceRef>(mdns_handle_));
        mdns_handle_ = nullptr;
    }
#endif
}

bool LanAdvertiser::start(uint16_t video_stream_port, const std::string& device_name,
                          uint16_t video_discovery_port, uint16_t legacy_discovery_port,
                          const std::string& bind_ip, bool enable_mdns, const std::string& simd_info,
                          uint16_t tally_port) {
    stop();
    ensure_wsa();

    if (enable_mdns && video_stream_port != 0) {
        start_mdns(video_stream_port, tally_port, device_name);
    }

    std::vector<RawSock> sockets;
    if (video_discovery_port != 0) {
        RawSock s = bind_udp(video_discovery_port, bind_ip);
        if (s != kInvalidSock) sockets.push_back(s);
    }
    if (legacy_discovery_port != 0 && legacy_discovery_port != video_discovery_port) {
        RawSock s = bind_udp(legacy_discovery_port, bind_ip);
        if (s != kInvalidSock) sockets.push_back(s);
    }
    if (sockets.empty()) return mdns_handle_ != nullptr;

    const std::string clean_name = sanitize(device_name.empty() ? "OBS Studio — LanVid" : device_name);
    const std::string clean_simd = sanitize(simd_info.empty() ? "SIMD" : simd_info);
    const std::string resp_base = std::string(kRespPrefix) + std::to_string(video_stream_port) +
                                  "|" + platform_os() + "|" + clean_simd + "|" + clean_name + "|ROLE=video";

    stop_.store(false, std::memory_order_release);
    running_.store(true, std::memory_order_release);

    thread_ = std::thread([this, sockets = std::move(sockets), resp_base]() {
        char buf[512];
        while (!stop_.load(std::memory_order_acquire)) {
#if defined(_WIN32)
            fd_set rfds;
            FD_ZERO(&rfds);
            for (RawSock s : sockets) FD_SET(s, &rfds);
            timeval tv{0, 80000};
            if (::select(0, &rfds, nullptr, nullptr, &tv) <= 0) continue;
            for (RawSock s : sockets) {
                if (!FD_ISSET(s, &rfds)) continue;
                sockaddr_in peer{};
                int plen = sizeof(peer);
                const int n = ::recvfrom(s, buf, int(sizeof(buf) - 1), 0,
                                         reinterpret_cast<sockaddr*>(&peer), &plen);
                if (n <= 0) continue;
                buf[n] = '\0';
                if (std::strncmp(buf, kProbePrefix, std::strlen(kProbePrefix)) != 0) continue;
                const std::string reply = resp_base + "|" + sanitize(buf + std::strlen(kProbePrefix));
                ::sendto(s, reply.data(), int(reply.size()), 0,
                         reinterpret_cast<const sockaddr*>(&peer), sizeof(peer));
            }
#else
            std::vector<pollfd> pfds;
            pfds.reserve(sockets.size());
            for (RawSock s : sockets) pfds.push_back({s, POLLIN, 0});
            if (::poll(pfds.data(), nfds_t(pfds.size()), 80) <= 0) continue;
            for (size_t i = 0; i < pfds.size(); ++i) {
                if (!(pfds[i].revents & POLLIN)) continue;
                sockaddr_in peer{};
                socklen_t plen = sizeof(peer);
                const int n = int(::recvfrom(sockets[i], buf, sizeof(buf) - 1, 0,
                                             reinterpret_cast<sockaddr*>(&peer), &plen));
                if (n <= 0) continue;
                buf[n] = '\0';
                if (std::strncmp(buf, kProbePrefix, std::strlen(kProbePrefix)) != 0) continue;
                const std::string reply = resp_base + "|" + sanitize(buf + std::strlen(kProbePrefix));
                ::sendto(sockets[i], reply.data(), reply.size(), 0,
                         reinterpret_cast<const sockaddr*>(&peer), sizeof(peer));
            }
#endif
        }
        for (RawSock s : sockets) close_sock(s);
        running_.store(false, std::memory_order_release);
    });
    return true;
}

void LanAdvertiser::stop() {
    stop_.store(true, std::memory_order_release);
    if (thread_.joinable()) thread_.join();
    stop_mdns();
    running_.store(false, std::memory_order_release);
}

}  // namespace obs_lanvid
