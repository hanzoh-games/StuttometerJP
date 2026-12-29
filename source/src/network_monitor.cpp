// ゲームとサーバーの間の通信の遅れを、記録している間ずっと測る。説明は network_monitor.hpp を参照。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)

#include "stuttometer/network_monitor.hpp"
#include "stuttometer/internal/network_report.hpp"
#include "stuttometer/privilege_utils.hpp"

#include <winsock2.h> // iphlpapi.h が使う型だけのため(ws2_32 の関数は使わない)
#include <ws2ipdef.h>
#include <windows.h>
#include <iphlpapi.h>
#include <ipexport.h>
#include <icmpapi.h>
#include <tcpestats.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iostream>

namespace stuttometer {

namespace {

constexpr auto   READ_EVERY = std::chrono::milliseconds(10);
constexpr double LIST_EVERY_MS = 1000.0;
constexpr double ROUTER_EVERY_MS = 30000.0;
constexpr double ASK_EVERY_MS = 1000.0;       // ふだん、ルーターに信号を送る間隔
constexpr double ASK_CLOSELY_EVERY_MS = 100.0; // 返事が遅れている間の間隔
constexpr double GIVE_UP_MS = 60000.0;        // この間、測れる接続が無ければ、知らせる
constexpr double LATE_READ_MS = 100.0;
constexpr size_t MAX_CONNECTIONS = 32;
constexpr DWORD  ROUTER_TIMEOUT_MS = 500;

class WindowsNetworkSource final : public NetworkSource {
public:
    WindowsNetworkSource() : icmp_(IcmpCreateFile()) {}
    ~WindowsNetworkSource() override {
        if (icmp_ != INVALID_HANDLE_VALUE) IcmpCloseHandle(icmp_);
    }

    std::vector<TcpConnection> connections(uint32_t pid) override {
        std::vector<TcpConnection> out;
        if (const auto* table = read_table<MIB_TCPTABLE_OWNER_PID>(AF_INET)) {
            for (DWORD i = 0; i < table->dwNumEntries; ++i) {
                const MIB_TCPROW_OWNER_PID& row = table->table[i];
                if (row.dwOwningPid != pid || row.dwState != MIB_TCP_STATE_ESTAB) continue;
                if ((row.dwRemoteAddr & 0xFF) == 127 || row.dwRemoteAddr == row.dwLocalAddr) continue; // この PC の中だけ
                TcpConnection c;
                std::memcpy(c.local_address.data(), &row.dwLocalAddr, sizeof(row.dwLocalAddr));
                std::memcpy(c.remote_address.data(), &row.dwRemoteAddr, sizeof(row.dwRemoteAddr));
                c.local_port = row.dwLocalPort;
                c.remote_port = row.dwRemotePort;
                out.push_back(c);
            }
        }
        if (const auto* table = read_table<MIB_TCP6TABLE_OWNER_PID>(AF_INET6)) {
            for (DWORD i = 0; i < table->dwNumEntries; ++i) {
                const MIB_TCP6ROW_OWNER_PID& row = table->table[i];
                if (row.dwOwningPid != pid || row.dwState != MIB_TCP_STATE_ESTAB) continue;
                if (std::memcmp(row.ucRemoteAddr, row.ucLocalAddr, sizeof(row.ucLocalAddr)) == 0 || is_loopback(row.ucRemoteAddr)) continue;
                TcpConnection c;
                c.v6 = true;
                std::memcpy(c.local_address.data(), row.ucLocalAddr, sizeof(row.ucLocalAddr));
                std::memcpy(c.remote_address.data(), row.ucRemoteAddr, sizeof(row.ucRemoteAddr));
                c.local_scope = row.dwLocalScopeId;
                c.remote_scope = row.dwRemoteScopeId;
                c.local_port = row.dwLocalPort;
                c.remote_port = row.dwRemotePort;
                out.push_back(c);
            }
        }
        return out;
    }

    Enabled enable(const TcpConnection& connection) override {
        Enabled out;
        const auto turn_on = [&](TCP_ESTATS_TYPE type, auto settings) {
            settings.EnableCollection = TRUE;
            const ULONG error = set(connection, type, &settings, sizeof(settings));
            if (error != NO_ERROR && out.error == 0) out.error = error;
            return error == NO_ERROR;
        };
        out.data = turn_on(TcpConnectionEstatsData, TCP_ESTATS_DATA_RW_v0{});
        out.path = turn_on(TcpConnectionEstatsPath, TCP_ESTATS_PATH_RW_v0{});
        out.received = turn_on(TcpConnectionEstatsRec, TCP_ESTATS_REC_RW_v0{});
        return out;
    }

    uint32_t read(const TcpConnection& connection, const Enabled& enabled, bool everything, NetworkAnalyzer::Reading& out) override {
        out = {};
        ULONG failed = NO_ERROR;
        const auto get = [&](TCP_ESTATS_TYPE type, auto& values) {
            const ULONG error = get_values(connection, type, &values, sizeof(values));
            if (error != NO_ERROR) failed = error;
            return error == NO_ERROR;
        };
        TCP_ESTATS_DATA_ROD_v0 data{};
        if (enabled.data && get(TcpConnectionEstatsData, data)) {
            NetworkAnalyzer::Reading::Data& d = out.data.emplace();
            d.first_unanswered = data.SndUna;
            // SndNxt は送り直しの時に戻るので、先の方を使う
            d.next = static_cast<int32_t>(data.SndMax - data.SndNxt) > 0 ? data.SndMax : data.SndNxt;
            d.received = data.RcvNxt;
            d.bytes_out = data.DataBytesOut;
            d.bytes_in = data.DataBytesIn;
        }
        if (!everything && enabled.data) return failed;
        TCP_ESTATS_PATH_ROD_v0 path{};
        if (enabled.path && get(TcpConnectionEstatsPath, path)) {
            NetworkAnalyzer::Reading::Path& p = out.path.emplace();
            p.resent_packets = path.PktsRetrans;
            p.timeouts = path.Timeouts;
            p.samples = path.CountRtt;
            p.last_rtt_ms = path.SampleRtt;
            p.smoothed_rtt_ms = path.SmoothedRtt;
        }
        TCP_ESTATS_REC_ROD_v0 received{};
        if (enabled.received && get(TcpConnectionEstatsRec, received)) out.waiting_bytes = received.CurReasmQueue;
        return failed;
    }

    uint32_t router_for(const TcpConnection& connection) override {
        SOCKADDR_INET destination{};
        destination.si_family = AF_INET;
        if (connection.v6) {
            // 192.0.2.1 は説明用のアドレスで、使われていない。道を調べるだけなので、何も送られない
            const uint8_t example[4] = { 192, 0, 2, 1 };
            std::memcpy(&destination.Ipv4.sin_addr, example, sizeof(example));
        } else {
            std::memcpy(&destination.Ipv4.sin_addr, connection.remote_address.data(), 4);
        }
        MIB_IPFORWARD_ROW2 route{};
        SOCKADDR_INET source{};
        if (GetBestRoute2(nullptr, 0, nullptr, &destination, 0, &route, &source) != NO_ERROR) return 0;
        if (route.NextHop.si_family != AF_INET) return 0;
        uint32_t address = 0;
        std::memcpy(&address, &route.NextHop.Ipv4.sin_addr, sizeof(address));
        const auto* part = reinterpret_cast<const uint8_t*>(&address);
        const bool home = part[0] == 10 || (part[0] == 172 && (part[1] & 0xF0) == 16) || (part[0] == 192 && part[1] == 168);
        if (!home) return 0;
        // VPN などを通る時は、相手が家のルーターではない
        MIB_IF_ROW2 adapter{};
        adapter.InterfaceLuid = route.InterfaceLuid;
        if (GetIfEntry2(&adapter) != NO_ERROR || !adapter.InterfaceAndOperStatusFlags.HardwareInterface) return 0;
        return address;
    }

    std::optional<double> ask_router(uint32_t router) override {
        if (icmp_ == INVALID_HANDLE_VALUE) return std::nullopt;
        char request[8] = {};
        IP_OPTION_INFORMATION options{};
        options.Ttl = 1; // 家のルーターより先には届かない
        std::array<std::byte, sizeof(ICMP_ECHO_REPLY) + sizeof(request) + 64> reply{};
        LARGE_INTEGER before{}, after{}, frequency{};
        QueryPerformanceFrequency(&frequency);
        QueryPerformanceCounter(&before);
        const DWORD count = IcmpSendEcho(icmp_, router, request, static_cast<WORD>(sizeof(request)), &options,
                                         reply.data(), static_cast<DWORD>(reply.size()), ROUTER_TIMEOUT_MS);
        QueryPerformanceCounter(&after);
        if (count == 0) return std::nullopt;
        const auto* answer = reinterpret_cast<const ICMP_ECHO_REPLY*>(reply.data());
        if (answer->Status != IP_SUCCESS) return std::nullopt;
        // Windows が測った時間は1ミリ秒ごとなので、短い時は自分で測った時間を使う
        const double measured = static_cast<double>(after.QuadPart - before.QuadPart) * 1000.0 / static_cast<double>(frequency.QuadPart);
        return (std::min)(measured, static_cast<double>(answer->RoundTripTime) + 1.0);
    }

private:
    template <typename Table>
    const Table* read_table(ULONG family) {
        DWORD size = static_cast<DWORD>(buffer_.size() * sizeof(uint64_t));
        for (int i = 0; i < 4; ++i) {
            const DWORD error = GetExtendedTcpTable(buffer_.data(), &size, FALSE, family, TCP_TABLE_OWNER_PID_CONNECTIONS, 0);
            if (error == NO_ERROR) return reinterpret_cast<const Table*>(buffer_.data());
            if (error != ERROR_INSUFFICIENT_BUFFER) return nullptr;
            size += 4096; // 読むまでに増える事がある
            buffer_.resize((size + sizeof(uint64_t) - 1) / sizeof(uint64_t));
        }
        return nullptr;
    }

    static bool is_loopback(const UCHAR (&address)[16]) {
        static constexpr UCHAR own[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 };
        static constexpr UCHAR mapped[13] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 127 }; // ::ffff:127.x.x.x
        return std::memcmp(address, own, sizeof(own)) == 0 || std::memcmp(address, mapped, sizeof(mapped)) == 0;
    }

    static MIB_TCPROW row4(const TcpConnection& c) {
        MIB_TCPROW row{};
        row.dwState = MIB_TCP_STATE_ESTAB;
        std::memcpy(&row.dwLocalAddr, c.local_address.data(), sizeof(row.dwLocalAddr));
        std::memcpy(&row.dwRemoteAddr, c.remote_address.data(), sizeof(row.dwRemoteAddr));
        row.dwLocalPort = c.local_port;
        row.dwRemotePort = c.remote_port;
        return row;
    }

    static MIB_TCP6ROW row6(const TcpConnection& c) {
        MIB_TCP6ROW row{};
        row.State = MIB_TCP_STATE_ESTAB;
        std::memcpy(&row.LocalAddr, c.local_address.data(), sizeof(row.LocalAddr));
        std::memcpy(&row.RemoteAddr, c.remote_address.data(), sizeof(row.RemoteAddr));
        row.dwLocalScopeId = c.local_scope;
        row.dwRemoteScopeId = c.remote_scope;
        row.dwLocalPort = c.local_port;
        row.dwRemotePort = c.remote_port;
        return row;
    }

    static ULONG set(const TcpConnection& c, TCP_ESTATS_TYPE type, void* settings, size_t size) {
        auto* bytes = static_cast<PUCHAR>(settings);
        if (c.v6) {
            MIB_TCP6ROW row = row6(c);
            return SetPerTcp6ConnectionEStats(&row, type, bytes, 0, static_cast<ULONG>(size), 0);
        }
        MIB_TCPROW row = row4(c);
        return SetPerTcpConnectionEStats(&row, type, bytes, 0, static_cast<ULONG>(size), 0);
    }

    static ULONG get_values(const TcpConnection& c, TCP_ESTATS_TYPE type, void* values, size_t size) {
        auto* bytes = static_cast<PUCHAR>(values);
        if (c.v6) {
            MIB_TCP6ROW row = row6(c);
            return GetPerTcp6ConnectionEStats(&row, type, nullptr, 0, 0, nullptr, 0, 0, bytes, 0, static_cast<ULONG>(size));
        }
        MIB_TCPROW row = row4(c);
        return GetPerTcpConnectionEStats(&row, type, nullptr, 0, 0, nullptr, 0, 0, bytes, 0, static_cast<ULONG>(size));
    }

    HANDLE icmp_;
    std::vector<uint64_t> buffer_ = std::vector<uint64_t>(4096);
};

} // namespace

std::unique_ptr<NetworkSource> make_windows_network_source() { return std::make_unique<WindowsNetworkSource>(); }

NetworkMonitor::NetworkMonitor(double threshold_ms, std::unique_ptr<NetworkSource> source)
    : source_(std::move(source))
    , qpc_frequency_(get_qpc_frequency())
    , qpc_start_(get_current_qpc())
    , analyzer_(threshold_ms) {
    reader_ = std::thread(&NetworkMonitor::read_loop, this);
    asker_ = std::thread(&NetworkMonitor::ask_loop, this);
}

NetworkMonitor::~NetworkMonitor() { stop(); }

double NetworkMonitor::now_ms() const {
    return static_cast<double>(get_current_qpc() - qpc_start_) * 1000.0 / static_cast<double>(qpc_frequency_);
}

void NetworkMonitor::set_target(uint32_t pid) {
    std::lock_guard<std::mutex> lock(mutex_);
    target_ = pid;
}

void NetworkMonitor::set_counting(bool counting) {
    std::lock_guard<std::mutex> lock(mutex_);
    analyzer_.set_counting(counting);
}

std::vector<NetworkMonitor::Event> NetworkMonitor::take_events() {
    std::vector<Event> out;
    std::lock_guard<std::mutex> lock(mutex_);
    out.swap(events_);
    return out;
}

// 決まった遅延・中断に、時刻と対象を付ける(mutex_ を取ってから呼ぶ)
void NetworkMonitor::collect_found(uint32_t pid) {
    const double now = now_ms();
    const auto clock = std::chrono::system_clock::now();
    for (NetworkAnalyzer::Found& found : analyzer_.take_found()) {
        Event e;
        e.target_pid = pid;
        e.start_qpc = qpc_start_ + static_cast<uint64_t>((std::max)(0.0, found.start_ms) * static_cast<double>(qpc_frequency_) / 1000.0);
        e.start_utc = utc_time_text(clock - std::chrono::milliseconds(std::llround(now - found.start_ms)));
        e.event = std::move(found.event);
        events_.push_back(std::move(e));
    }
}

NetworkSummary NetworkMonitor::summary() const {
    std::lock_guard<std::mutex> lock(mutex_);
    NetworkSummary out = analyzer_.totals();
    out.connections_found = checks_.connections_found;
    out.connections_measured = checks_.connections_measured;
    out.reads = checks_.reads;
    out.late_reads = checks_.late_reads;
    out.by_round_trip_samples = checks_.by_round_trip_samples;
    out.enable_error = checks_.enable_error;
    out.read_error = checks_.read_error;
    out.status = out.responses > 0 || checks_.connections_measured > 0 ? NetworkStatus::Measured
               : checks_.enable_error != 0 || checks_.read_error != 0  ? NetworkStatus::Failed
               : had_target_                                           ? NetworkStatus::NoConnection
                                                                       : NetworkStatus::GameNotFound;
    const double now = now_ms();
    const auto clock = std::chrono::system_clock::now();
    for (const NetworkAnalyzer::Period& p : analyzer_.periods()) {
        out.periods.push_back({ utc_time_text(clock - std::chrono::milliseconds(std::llround(now - p.start_ms))),
                                p.usual_ms, p.max_ms, p.stopped_max_ms, p.resent_packets });
    }
    return out;
}

void NetworkMonitor::clear_totals() {
    std::lock_guard<std::mutex> lock(mutex_);
    analyzer_.clear_totals(now_ms());
}

void NetworkMonitor::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    changed_.notify_all();
    if (reader_.joinable()) reader_.join();
    if (asker_.joinable()) asker_.join();
}

void NetworkMonitor::refresh_connections(std::vector<Open>& open, uint32_t pid) {
    const std::vector<TcpConnection> now_open = source_->connections(pid);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const double now = now_ms();
        std::erase_if(open, [&](const Open& o) {
            const bool gone = std::find(now_open.begin(), now_open.end(), o.connection) == now_open.end();
            if (gone) analyzer_.closed(o.id, now);
            return gone;
        });
    }
    for (const TcpConnection& c : now_open) {
        if (open.size() >= MAX_CONNECTIONS) break;
        if (std::any_of(open.begin(), open.end(), [&](const Open& o) { return o.connection == c; })) continue;
        Open o;
        o.connection = c;
        o.enabled = source_->enable(c);
        std::lock_guard<std::mutex> lock(mutex_);
        o.id = next_id_++;
        ++checks_.connections_found;
        // つながった直後に閉じた物は、失敗に数えない
        if (!o.enabled.any() && o.enabled.error != ERROR_NOT_FOUND) checks_.enable_error = o.enabled.error;
        open.push_back(o);
    }
}

void NetworkMonitor::find_router(const std::vector<Open>& open) {
    TcpConnection connection;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const double now = now_ms();
        const auto target = std::find_if(open.begin(), open.end(), [this](const Open& o) { return analyzer_.is_target(o.id); });
        if (target == open.end()) {
            router_ = 0; // 測る接続が無い間は、信号を送らない
            router_checked_ms_ = -ROUTER_EVERY_MS;
            return;
        }
        if (now - router_checked_ms_ < ROUTER_EVERY_MS) return;
        router_checked_ms_ = now;
        connection = target->connection;
    }
    const uint32_t router = source_->router_for(connection);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        router_ = router;
    }
    changed_.notify_all();
}

// 測れたか・測れないかを、対象のゲームごとに1回だけ知らせる
void NetworkMonitor::tell_status(uint32_t pid) {
    std::string message;
    bool warning = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (told_ || pid == 0) return;
        if (analyzer_.has_target()) {
            message = "Measuring the communication delay with the game server.";
        } else if (now_ms() - target_since_ms_ < GIVE_UP_MS) {
            return;
        } else if (const uint32_t error = checks_.enable_error != 0 ? checks_.enable_error : checks_.read_error; error != 0) {
            message = "Warning: Cannot measure the communication delay with the game server (error " + std::to_string(error) + ").";
            warning = true;
        } else {
            message = "Notice: No game server connection that can be measured was found. Communication delays are not recorded.";
        }
        told_ = true;
    }
    (warning ? std::cerr : std::cout) << "[STUTTOMETER] " + message + "\n";
}

void NetworkMonitor::read_loop() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    std::vector<Open> open;
    std::vector<uint32_t> measured; // 測る対象になった接続(数えるため)
    uint32_t pid = 0;
    double next_list_ms = 0.0;
    double last_ms = now_ms();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        analyzer_.clear_totals(last_ms);
    }
    while (true) {
        bool closely = false;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            if (stopping_) break;
            if (target_ != pid) {
                analyzer_.finish(now_ms());
                collect_found(pid);
                open.clear();
                measured.clear();
                pid = target_;
                next_list_ms = 0.0;
                router_ = 0;
                router_checked_ms_ = -ROUTER_EVERY_MS;
                if (pid != 0) {
                    had_target_ = true;
                    target_since_ms_ = now_ms();
                    told_ = false;
                    checks_ = NetworkSummary{};
                }
            }
            closely = analyzer_.watch_closely();
            if (pid == 0) {
                changed_.wait_for(lock, std::chrono::milliseconds(100));
                last_ms = now_ms();
                continue;
            }
        }

        // 遅れそうな時は、毎回、接続が残っているかを先に見る(ゲームがふつうに閉じた物を、遅延と間違えないように)
        if (closely || now_ms() >= next_list_ms) {
            refresh_connections(open, pid);
            find_router(open);
            tell_status(pid);
            next_list_ms = now_ms() + LIST_EVERY_MS;
        }

        for (const Open& o : open) {
            if (!o.enabled.any()) continue;
            bool target = false;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                target = analyzer_.is_target(o.id);
            }
            NetworkAnalyzer::Reading reading;
            const uint32_t error = source_->read(o.connection, o.enabled, target, reading);
            std::lock_guard<std::mutex> lock(mutex_);
            ++checks_.reads;
            if (error == ERROR_NOT_FOUND) {
                next_list_ms = 0.0; // 閉じている
                continue;
            }
            if (error != NO_ERROR) checks_.read_error = error;
            if (!reading.data && !reading.path) continue;
            analyzer_.read(o.id, now_ms(), reading);
            if (target && std::find(measured.begin(), measured.end(), o.id) == measured.end()) {
                measured.push_back(o.id);
                ++checks_.connections_measured;
                checks_.by_round_trip_samples = !reading.data;
            }
        }

        bool ask_now = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const double now = now_ms();
            if (now - last_ms > LATE_READ_MS) ++checks_.late_reads;
            last_ms = now;
            analyzer_.tick(now);
            collect_found(pid);
            ask_now = !closely && analyzer_.watch_closely();
        }
        if (ask_now) changed_.notify_all();
        std::this_thread::sleep_for(READ_EVERY);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    analyzer_.finish(now_ms());
    collect_found(pid);
}

void NetworkMonitor::ask_loop() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (!stopping_) {
        const uint32_t router = router_;
        if (router == 0) {
            changed_.wait_for(lock, std::chrono::milliseconds(500));
            continue;
        }
        const double sent_ms = now_ms();
        lock.unlock();
        const std::optional<double> response = source_->ask_router(router);
        lock.lock();
        if (router == router_) analyzer_.router_reply(sent_ms, response);
        while (!stopping_) {
            const double left = sent_ms + (analyzer_.watch_closely() ? ASK_CLOSELY_EVERY_MS : ASK_EVERY_MS) - now_ms();
            if (left <= 0.0) break;
            changed_.wait_for(lock, std::chrono::milliseconds(static_cast<int64_t>(std::ceil(left))));
        }
    }
}

} // namespace stuttometer
