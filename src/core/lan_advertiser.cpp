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

void LanAdvertiser::start_mdns(uint16_t video_stream_port, const std::string& device_name) {
#if defined(__APPLE__)
    DNSServiceRef ref = nullptr;
    const std::string name = device_name.empty() ? "OBS Studio — LanVid" : device_name;
    const std::string txt_role = "role=video";
    std::vector<uint8_t> txt;
    txt.push_back(uint8_t(txt_role.size()));
    txt.insert(txt.end(), txt_role.begin(), txt_role.end());
    const DNSServiceErrorType err = DNSServiceRegister(
        &ref, 0, 0, name.c_str(), "_lanvid._udp", nullptr, nullptr,
        htons(video_stream_port), uint16_t(txt.size()), txt.data(), nullptr, nullptr);
    if (err == kDNSServiceErr_NoError) {
        mdns_handle_ = ref;
    }
#else
    (void)video_stream_port;
    (void)device_name;
#endif
}

void LanAdvertiser::stop_mdns() {
#if defined(__APPLE__)
    if (mdns_handle_) {
        DNSServiceRefDeallocate(static_cast<DNSServiceRef>(mdns_handle_));
        mdns_handle_ = nullptr;
    }
#endif
}

bool LanAdvertiser::start(uint16_t video_stream_port, const std::string& device_name,
                          uint16_t video_discovery_port, uint16_t legacy_discovery_port,
                          const std::string& bind_ip, bool enable_mdns, const std::string& simd_info) {
    stop();
    ensure_wsa();

    if (enable_mdns && video_stream_port != 0) {
        start_mdns(video_stream_port, device_name);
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
