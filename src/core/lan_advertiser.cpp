#include "core/lan_advertiser.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <windns.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#if defined(__APPLE__)
#include <dns_sd.h>
#elif defined(__linux__)
#include <ifaddrs.h>
#include <net/if.h>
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

std::string normalize_mdns_name(const std::string& device_name) {
    std::string name = device_name.empty() ? "OBS Studio - LanVid" : device_name;
    // Replace UTF-8 em-dash (U+2014) with ASCII hyphen for maximum Android NSD / router compatibility.
    for (size_t pos = 0; (pos = name.find("\xE2\x80\x94", pos)) != std::string::npos;) {
        name.replace(pos, 3, "-");
    }
    for (char& c : name) {
        if (c == '.' || c == '\r' || c == '\n') c = '-';
    }
    if (name.size() > 60) name.resize(60);
    return name;
}

RawSock bind_udp(uint16_t port, const std::string& bind_ip) {
    if (port == 0) return kInvalidSock;
    RawSock s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == kInvalidSock) return kInvalidSock;

#if defined(_WIN32)
    // Prevent ICMP Port Unreachable from triggering spurious WSAECONNRESET on subsequent recvfrom().
    {
        BOOL new_behavior = FALSE;
        DWORD bytes_returned = 0;
        constexpr DWORD kSioUdpConnreset = 0x9800000Cu;
        WSAIoctl(s, kSioUdpConnreset, &new_behavior, sizeof(new_behavior), nullptr, 0,
                 &bytes_returned, nullptr, nullptr);
    }
#endif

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

#if defined(_WIN32) && defined(DNS_QUERY_REQUEST_VERSION1)
std::wstring utf8_to_wide_adv(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (n <= 1) return {};
    std::wstring w(size_t(n - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

struct WinMdnsCbCtx {
    HANDLE done_event = nullptr;
    decltype(&::DnsServiceFreeInstance) free_fn = nullptr;
};

VOID WINAPI win_mdns_complete_cb(DWORD /*status*/, PVOID query_ctx, PDNS_SERVICE_INSTANCE instance) {
    auto* ctx = static_cast<WinMdnsCbCtx*>(query_ctx);
    if (instance && ctx && ctx->free_fn) {
        ctx->free_fn(instance);
    }
    if (ctx && ctx->done_event) {
        SetEvent(ctx->done_event);
    }
}
#endif

#if defined(__linux__)
std::string resolve_linux_mdns_ipv4(const std::string& preferred_ip) {
    auto is_usable_ip = [](const std::string& ip) -> bool {
        if (ip.empty() || ip == "0.0.0.0" || ip == "auto") return false;
        if (ip.rfind("127.", 0) == 0 || ip.rfind("169.254.", 0) == 0) return false;
        in_addr a{};
        return inet_pton(AF_INET, ip.c_str(), &a) == 1;
    };
    if (is_usable_ip(preferred_ip)) return preferred_ip;

    ifaddrs* list = nullptr;
    if (getifaddrs(&list) != 0 || !list) return {};
    std::string chosen;
    for (ifaddrs* ifa = list; ifa; ifa = ifa->ifa_next) {
        if (!ifa->ifa_name || !ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
        if ((ifa->ifa_flags & (IFF_UP | IFF_RUNNING)) != (IFF_UP | IFF_RUNNING)) continue;
        if (ifa->ifa_flags & IFF_LOOPBACK) continue;
        const std::string name(ifa->ifa_name);
        static const char* const kSkip[] = {
            "lo", "docker", "veth", "br-", "virbr", "tun", "tap", "wg", "tailscale",
            "zt", "podman", "lxc", "cni", "flannel", "cali", "vboxnet", "vmnet", "waydroid"
        };
        bool virt = false;
        for (const char* p : kSkip) {
            if (name.rfind(p, 0) == 0) {
                virt = true;
                break;
            }
        }
        if (virt) continue;
        auto* sin = reinterpret_cast<sockaddr_in*>(ifa->ifa_addr);
        char buf[INET_ADDRSTRLEN]{};
        inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf));
        if (is_usable_ip(buf)) {
            chosen = buf;
            break;
        }
    }
    freeifaddrs(list);
    return chosen;
}

void push_u16_be(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(uint8_t((v >> 8) & 0xFF));
    out.push_back(uint8_t(v & 0xFF));
}

void push_u32_be(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(uint8_t((v >> 24) & 0xFF));
    out.push_back(uint8_t((v >> 16) & 0xFF));
    out.push_back(uint8_t((v >> 8) & 0xFF));
    out.push_back(uint8_t(v & 0xFF));
}

void push_dns_labels(std::vector<uint8_t>& out, const std::vector<std::string>& labels) {
    for (const auto& l : labels) {
        const size_t n = std::min<size_t>(l.size(), 63u);
        out.push_back(uint8_t(n));
        out.insert(out.end(), l.begin(), l.begin() + ptrdiff_t(n));
    }
    out.push_back(0u);
}

std::vector<uint8_t> build_mdns_packet(const std::string& instance_name, const std::string& host_label,
                                       uint32_t ipv4_be, uint16_t vport, uint16_t tport, uint32_t ttl) {
    std::vector<uint8_t> pkt;
    pkt.reserve(512);
    // DNS Header: ID=0, Flags=0x8400 (Response, Authoritative), ANCOUNT=4
    push_u16_be(pkt, 0x0000);
    push_u16_be(pkt, 0x8400);
    push_u16_be(pkt, 0);
    push_u16_be(pkt, 4);
    push_u16_be(pkt, 0);
    push_u16_be(pkt, 0);

    const std::vector<std::string> svc_name{"_lanvid", "_udp", "local"};
    const std::vector<std::string> inst_fqdn{instance_name, "_lanvid", "_udp", "local"};
    const std::vector<std::string> host_fqdn{host_label, "local"};

    auto append_rr = [&](const std::vector<std::string>& owner, uint16_t type, uint16_t cls,
                         const std::vector<uint8_t>& rdata) {
        push_dns_labels(pkt, owner);
        push_u16_be(pkt, type);
        push_u16_be(pkt, cls);
        push_u32_be(pkt, ttl);
        push_u16_be(pkt, uint16_t(rdata.size()));
        pkt.insert(pkt.end(), rdata.begin(), rdata.end());
    };

    // 1. PTR _lanvid._udp.local. -> <instance>._lanvid._udp.local.
    {
        std::vector<uint8_t> rdata;
        push_dns_labels(rdata, inst_fqdn);
        append_rr(svc_name, 12 /*PTR*/, 0x0001, rdata);
    }
    // 2. SRV <instance>._lanvid._udp.local. -> <host>.local.:<vport>
    {
        std::vector<uint8_t> rdata;
        push_u16_be(rdata, 0);
        push_u16_be(rdata, 0);
        push_u16_be(rdata, vport);
        push_dns_labels(rdata, host_fqdn);
        append_rr(inst_fqdn, 33 /*SRV*/, 0x8001, rdata);
    }
    // 3. TXT <instance>._lanvid._udp.local.
    {
        std::vector<std::string> kv = {
            "role=video",
            "vport=" + std::to_string(vport),
            "proto=lvsp1",
            std::string("ver=") + OBS_LANVID_VERSION,
            "app=obs-lanvid",
        };
        if (tport != 0) kv.push_back("tport=" + std::to_string(tport));
        std::vector<uint8_t> rdata;
        for (const auto& entry : kv) {
            if (entry.size() <= 255) {
                rdata.push_back(uint8_t(entry.size()));
                rdata.insert(rdata.end(), entry.begin(), entry.end());
            }
        }
        append_rr(inst_fqdn, 16 /*TXT*/, 0x8001, rdata);
    }
    // 4. A <host>.local. -> ipv4_be
    {
        const auto* b = reinterpret_cast<const uint8_t*>(&ipv4_be);
        std::vector<uint8_t> rdata{b[0], b[1], b[2], b[3]};
        append_rr(host_fqdn, 1 /*A*/, 0x8001, rdata);
    }
    return pkt;
}

bool mdns_query_matches_lanvid(const uint8_t* data, size_t len) {
    if (len < 12) return false;
    if ((data[2] & 0x80u) != 0) return false;  // ignore responses (QR=1)
    static constexpr const char kNeedle[] = "_lanvid";
    constexpr size_t kNLen = sizeof(kNeedle) - 1;
    if (len < 12 + kNLen) return false;
    for (size_t i = 12; i + kNLen <= len; ++i) {
        bool ok = true;
        for (size_t j = 0; j < kNLen; ++j) {
            if (std::tolower(static_cast<unsigned char>(data[i + j])) != kNeedle[j]) {
                ok = false;
                break;
            }
        }
        if (ok) return true;
    }
    return false;
}
#endif

}  // namespace

LanAdvertiser::~LanAdvertiser() {
    stop();
}

void LanAdvertiser::start_mdns(uint16_t video_stream_port, uint16_t tally_port,
                               const std::string& device_name, const std::string& advertise_ip) {
    stop_mdns();
    const std::string name = normalize_mdns_name(device_name);

#if defined(__APPLE__)
    (void)advertise_ip;
    mdns_stop_.store(false, std::memory_order_release);
    // Self-healing mDNS thread: automatically re-registers _lanvid._udp if mDNSResponder drops
    // the connection during a Wi-Fi switch or macOS sleep/wake cycle.
    mdns_thread_ = std::thread([this, video_stream_port, tally_port, name]() {
        while (!mdns_stop_.load(std::memory_order_acquire)) {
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

            DNSServiceRef ref = nullptr;
            const DNSServiceErrorType err = DNSServiceRegister(
                &ref, 0, 0, name.c_str(), "_lanvid._udp", nullptr, nullptr,
                htons(video_stream_port), TXTRecordGetLength(&txt_rec), TXTRecordGetBytesPtr(&txt_rec),
                nullptr, nullptr);
            TXTRecordDeallocate(&txt_rec);

            if (err == kDNSServiceErr_NoError && ref) {
                mdns_handle_ = ref;
                const int fd = DNSServiceRefSockFD(ref);
                while (!mdns_stop_.load(std::memory_order_acquire) && fd >= 0) {
                    pollfd pfd{fd, POLLIN, 0};
                    const int r = ::poll(&pfd, 1, 100);
                    if (r > 0) {
                        if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) break;
                        if ((pfd.revents & POLLIN) &&
                            DNSServiceProcessResult(ref) != kDNSServiceErr_NoError) {
                            break;
                        }
                    }
                }
                mdns_handle_ = nullptr;
                DNSServiceRefDeallocate(ref);
            }

            // Back off 2 s before retrying registration (wake every 100 ms on stop)
            for (int i = 0; i < 20 && !mdns_stop_.load(std::memory_order_acquire); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }
    });
#elif defined(_WIN32) && defined(DNS_QUERY_REQUEST_VERSION1)
    (void)advertise_ip;
    mdns_stop_.store(false, std::memory_order_release);
    // Windows 10/11 native mDNS via dnscache (dnsapi.dll DnsServiceRegister/DeRegister).
    mdns_thread_ = std::thread([this, video_stream_port, tally_port, name]() {
        HMODULE dnsapi = LoadLibraryW(L"dnsapi.dll");
        if (!dnsapi) return;
        auto reg_fn = reinterpret_cast<decltype(&::DnsServiceRegister)>(
            GetProcAddress(dnsapi, "DnsServiceRegister"));
        auto dereg_fn = reinterpret_cast<decltype(&::DnsServiceDeRegister)>(
            GetProcAddress(dnsapi, "DnsServiceDeRegister"));
        auto free_fn = reinterpret_cast<decltype(&::DnsServiceFreeInstance)>(
            GetProcAddress(dnsapi, "DnsServiceFreeInstance"));
        if (!reg_fn || !dereg_fn) {
            FreeLibrary(dnsapi);
            return;
        }

        wchar_t host_buf[128]{};
        DWORD host_len = 128;
        std::wstring host_w = (GetComputerNameExW(ComputerNameDnsHostname, host_buf, &host_len) && host_len > 0)
                                  ? std::wstring(host_buf)
                                  : std::wstring(L"OBS-Studio");
        host_w += L".local";

        std::wstring inst_w = utf8_to_wide_adv(name) + L"._lanvid._udp.local";
        std::vector<std::wstring> key_strs = {L"role", L"vport", L"proto", L"ver", L"app"};
        std::vector<std::wstring> val_strs = {
            L"video",
            std::to_wstring(video_stream_port),
            L"lvsp1",
            utf8_to_wide_adv(OBS_LANVID_VERSION),
            L"obs-lanvid",
        };
        if (tally_port != 0) {
            key_strs.push_back(L"tport");
            val_strs.push_back(std::to_wstring(tally_port));
        }

        std::vector<PWSTR> key_ptrs;
        std::vector<PWSTR> val_ptrs;
        key_ptrs.reserve(key_strs.size());
        val_ptrs.reserve(val_strs.size());
        for (size_t i = 0; i < key_strs.size(); ++i) {
            key_ptrs.push_back(key_strs[i].data());
            val_ptrs.push_back(val_strs[i].data());
        }

        DNS_SERVICE_INSTANCE inst{};
        inst.pszInstanceName = inst_w.data();
        inst.pszHostName = host_w.data();
        inst.wPort = video_stream_port;
        inst.dwPropertyCount = DWORD(key_ptrs.size());
        inst.keys = key_ptrs.data();
        inst.values = val_ptrs.data();

        HANDLE reg_evt = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        WinMdnsCbCtx reg_ctx{reg_evt, free_fn};
        DNS_SERVICE_REGISTER_REQUEST req{};
        req.Version = DNS_QUERY_REQUEST_VERSION1;
        req.InterfaceIndex = 0;
        req.pServiceInstance = &inst;
        req.pRegisterCompletionCallback = &win_mdns_complete_cb;
        req.pQueryContext = &reg_ctx;
        req.hCredentials = nullptr;
        req.unicastEnabled = FALSE;

        DNS_SERVICE_CANCEL cancel{};
        const DWORD rc = reg_fn(&req, &cancel);
        if (rc == DNS_REQUEST_PENDING || rc == ERROR_SUCCESS) {
            bool reg_done = (rc == ERROR_SUCCESS);
            while (!mdns_stop_.load(std::memory_order_acquire)) {
                if (!reg_done && reg_evt && WaitForSingleObject(reg_evt, 100) == WAIT_OBJECT_0) {
                    reg_done = true;
                } else {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
            }
            // Ensure async register callback completes before deregistering / releasing stack ctx.
            if (!reg_done && reg_evt) {
                WaitForSingleObject(reg_evt, 1000);
            }
            HANDLE dereg_evt = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            WinMdnsCbCtx dereg_ctx{dereg_evt, free_fn};
            DNS_SERVICE_REGISTER_REQUEST dreq = req;
            dreq.pQueryContext = &dereg_ctx;
            const DWORD drc = dereg_fn(&dreq, nullptr);
            if (drc == DNS_REQUEST_PENDING && dereg_evt) {
                WaitForSingleObject(dereg_evt, 500);
            }
            if (dereg_evt) CloseHandle(dereg_evt);
        }
        if (reg_evt) CloseHandle(reg_evt);
        FreeLibrary(dnsapi);
    });
#elif defined(__linux__)
    const std::string lan_ip = resolve_linux_mdns_ipv4(advertise_ip);
    if (lan_ip.empty()) return;
    in_addr ip_addr{};
    if (inet_pton(AF_INET, lan_ip.c_str(), &ip_addr) != 1) return;

    char hbuf[128]{};
    std::string host_label = (::gethostname(hbuf, sizeof(hbuf) - 1) == 0 && hbuf[0]) ? std::string(hbuf) : "obs-lanvid";
    const size_t dot = host_label.find('.');
    if (dot != std::string::npos) host_label.resize(dot);
    if (host_label.empty()) host_label = "obs-lanvid";

    mdns_stop_.store(false, std::memory_order_release);
    // Self-contained RFC 6762 mDNS responder on 224.0.0.251:5353 (coexists cleanly with Avahi via SO_REUSEPORT).
    mdns_thread_ = std::thread([this, name, host_label, ip_addr, video_stream_port, tally_port]() {
        const int fd = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (fd < 0) return;
        int reuse = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
#if defined(SO_REUSEPORT)
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &reuse, sizeof(reuse));
#endif
        sockaddr_in bind_sa{};
        bind_sa.sin_family = AF_INET;
        bind_sa.sin_addr.s_addr = INADDR_ANY;
        bind_sa.sin_port = htons(5353);
        if (::bind(fd, reinterpret_cast<const sockaddr*>(&bind_sa), sizeof(bind_sa)) != 0) {
            ::close(fd);
            return;
        }

        ip_mreq mreq{};
        inet_pton(AF_INET, "224.0.0.251", &mreq.imr_multiaddr);
        mreq.imr_interface = ip_addr;
        if (::setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) != 0) {
            mreq.imr_interface.s_addr = INADDR_ANY;
            (void)::setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq));
        }
        (void)::setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &ip_addr, sizeof(ip_addr));
        unsigned char ttl = 255;
        unsigned char loop = 1;
        (void)::setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
        (void)::setsockopt(fd, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof(loop));

        sockaddr_in mcast_dst{};
        mcast_dst.sin_family = AF_INET;
        mcast_dst.sin_port = htons(5353);
        inet_pton(AF_INET, "224.0.0.251", &mcast_dst.sin_addr);

        const auto announce_pkt = build_mdns_packet(name, host_label, ip_addr.s_addr,
                                                    video_stream_port, tally_port, 120u);
        const auto goodbye_pkt = build_mdns_packet(name, host_label, ip_addr.s_addr,
                                                   video_stream_port, tally_port, 0u);
        auto send_pkt = [&](const std::vector<uint8_t>& pkt) {
            ::sendto(fd, pkt.data(), pkt.size(), 0,
                     reinterpret_cast<const sockaddr*>(&mcast_dst), sizeof(mcast_dst));
        };

        send_pkt(announce_pkt);
        auto last_tx = std::chrono::steady_clock::now();
        auto last_periodic = last_tx;
        bool second_burst_sent = false;
        uint8_t rx_buf[1500];

        while (!mdns_stop_.load(std::memory_order_acquire)) {
            pollfd pfd{fd, POLLIN, 0};
            const int r = ::poll(&pfd, 1, 100);
            const auto now = std::chrono::steady_clock::now();
            if (r > 0 && (pfd.revents & POLLIN)) {
                const ssize_t n = ::recvfrom(fd, rx_buf, sizeof(rx_buf), 0, nullptr, nullptr);
                if (n > 12 && mdns_query_matches_lanvid(rx_buf, size_t(n)) &&
                    (now - last_tx) >= std::chrono::milliseconds(250)) {
                    send_pkt(announce_pkt);
                    last_tx = now;
                }
            }
            if (!second_burst_sent && (now - last_periodic) >= std::chrono::seconds(1)) {
                send_pkt(announce_pkt);
                second_burst_sent = true;
                last_tx = now;
            } else if ((now - last_periodic) >= std::chrono::seconds(30)) {
                send_pkt(announce_pkt);
                last_periodic = now;
                last_tx = now;
            }
        }
        send_pkt(goodbye_pkt);
        ::close(fd);
    });
#else
    (void)video_stream_port;
    (void)tally_port;
    (void)name;
    (void)advertise_ip;
#endif
}

void LanAdvertiser::stop_mdns() {
    mdns_stop_.store(true, std::memory_order_release);
    if (mdns_thread_.joinable()) mdns_thread_.join();
    mdns_handle_ = nullptr;
}

bool LanAdvertiser::start(uint16_t video_stream_port, const std::string& device_name,
                          uint16_t video_discovery_port, uint16_t legacy_discovery_port,
                          const std::string& bind_ip, bool enable_mdns, const std::string& simd_info,
                          uint16_t tally_port, const std::string& advertise_ip) {
    stop();
    ensure_wsa();

    if (enable_mdns && video_stream_port != 0) {
        const std::string mdns_ip =
            (!bind_ip.empty() && bind_ip != "0.0.0.0" && bind_ip != "auto") ? bind_ip : advertise_ip;
        start_mdns(video_stream_port, tally_port, device_name, mdns_ip);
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
    if (sockets.empty()) return mdns_thread_.joinable();

    const std::string clean_name = sanitize(device_name.empty() ? "OBS Studio — LanVid" : device_name);
    const std::string clean_simd = sanitize(simd_info.empty() ? "SIMD" : simd_info);
    std::string resp_base = std::string(kRespPrefix) + std::to_string(video_stream_port) +
                            "|" + platform_os() + "|" + clean_simd + "|" + clean_name + "|ROLE=video";
    if (tally_port != 0) resp_base += "|TPORT=" + std::to_string(tally_port);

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
