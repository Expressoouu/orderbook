#pragma once

// One engine, many windows. The host process (engine + simulator) serves a snapshot of its state
// over a Unix socket about 10 times a second; `--attach` viewers only draw it and send key
// presses back. Both ends must be the same build on the same machine: the wire format is a raw
// memory dump of plain structs, not a portable protocol.

#include "Simulator.h"

#include <sys/socket.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <poll.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace tui
{

// Everything the renderer needs, copied out under the lock so drawing never blocks the simulator.
struct Snapshot
{
    Stats stats;
    OrderbookLevelInfos book{ { }, { } };
    std::size_t resting{ 0 };
    int rate{ 0 };
    bool stress{ false };
    bool paused{ false };
    double peakRssMb{ 0 };  // The host's memory, not the viewer's.
    bool connected{ true }; // Viewer only: false once the host has gone away. Not sent.
};

// Writer and Reader share one interface, so Transfer() below describes the layout once and the
// same code both writes and reads it.
class Writer
{
public:
    template<class T> void Pod(T& v)
    {
        static_assert(std::is_trivially_copyable_v<T>);
        out.append(reinterpret_cast<const char*>(&v), sizeof v);
    }

    // bool goes over the wire as one byte; reading one back never produces an invalid bool.
    void Flag(bool& v) { std::uint8_t b = v ? 1 : 0; Pod(b); }

    template<class C> void Seq(C& c)
    {
        auto n = static_cast<std::uint32_t>(c.size());
        Pod(n);
        for (auto& x : c) Pod(x);
    }

    std::string out;
};

class Reader
{
public:
    explicit Reader(std::string_view data) : data_{ data } { }

    template<class T> void Pod(T& v)
    {
        static_assert(std::is_trivially_copyable_v<T>);
        if (data_.size() < sizeof v) { ok_ = false; return; }
        std::memcpy(&v, data_.data(), sizeof v);
        data_.remove_prefix(sizeof v);
    }

    void Flag(bool& v) { std::uint8_t b = 0; Pod(b); v = b != 0; }

    template<class C> void Seq(C& c)
    {
        std::uint32_t n = 0;
        Pod(n);
        // Reject a count that can't fit in what is left, so bad input can't make us allocate wildly.
        if (!ok_ || static_cast<std::size_t>(n) * sizeof(typename C::value_type) > data_.size()) { ok_ = false; return; }
        c.clear();
        for (std::uint32_t i = 0; i < n; ++i)
        {
            typename C::value_type x{ };
            Pod(x);
            c.push_back(x);
        }
    }

    bool ok() const { return ok_; }

private:
    std::string_view data_;
    bool ok_{ true };
};

template<class Io> void Transfer(Io& io, Snapshot& s)
{
    Stats& st = s.stats;
    io.Pod(st.latency);
    io.Pod(st.count);
    io.Pod(st.traded);
    io.Pod(st.rejected);
    io.Pod(st.trades);
    io.Pod(st.volume);
    io.Pod(st.buyVolume);
    io.Pod(st.sellVolume);
    io.Pod(st.notional);
    io.Flag(st.hasTrade);
    io.Pod(st.last);
    io.Pod(st.high);
    io.Pod(st.low);
    io.Pod(st.lastQuantity);
    io.Seq(st.tape);
    io.Seq(st.events);

    auto start = st.start.time_since_epoch().count(); // steady_clock is shared by processes on one machine.
    io.Pod(start);
    st.start = std::chrono::steady_clock::time_point{ std::chrono::steady_clock::duration{ start } };

    LevelInfos bids = s.book.GetBids(), asks = s.book.GetAsks();
    io.Seq(bids);
    io.Seq(asks);
    s.book = OrderbookLevelInfos{ bids, asks };

    io.Pod(s.resting);
    io.Pod(s.rate);
    io.Flag(s.stress);
    io.Flag(s.paused);
    io.Pod(s.peakRssMb);
}

inline std::string Encode(Snapshot s) { Writer w; Transfer(w, s); return w.out; }

// A decoded snapshot comes from another process, so check it before anything indexes with it.
// Enums read from the wire can hold any value; the renderer assumes only valid ones.
inline bool Valid(const Snapshot& s)
{
    const auto goodSide = [](Side x) { return x == Side::Buy || x == Side::Sell; };

    if (s.stats.tape.size() > Stats::kKeep || s.stats.events.size() > Stats::kKeep) return false;
    for (const Print& p : s.stats.tape)
        if (!goodSide(p.aggressor)) return false;
    for (const FlowEvent& e : s.stats.events)
    {
        const int op = static_cast<int>(e.op), outcome = static_cast<int>(e.outcome);
        if (op < 0 || op >= kOps || outcome < 0 || outcome > static_cast<int>(Outcome::Modified) || !goodSide(e.side))
            return false;
    }
    return true;
}

inline bool Decode(std::string_view data, Snapshot& s)
{
    Reader r{ data };
    Transfer(r, s);
    return r.ok() && Valid(s);
}

// ---- Sockets ---------------------------------------------------------------------------------

inline bool SendAll(int fd, const void* data, std::size_t size)
{
#ifdef MSG_NOSIGNAL
    constexpr int flags = MSG_NOSIGNAL; // Don't die with SIGPIPE if the peer is gone.
#else
    constexpr int flags = 0;            // macOS: handled with SO_NOSIGPIPE on the socket instead.
#endif
    const char* p = static_cast<const char*>(data);
    while (size > 0)
    {
        const ssize_t n = ::send(fd, p, size, flags);
        if (n <= 0) return false;
        p += n;
        size -= static_cast<std::size_t>(n);
    }
    return true;
}

inline bool RecvAll(int fd, void* data, std::size_t size)
{
    char* p = static_cast<char*>(data);
    while (size > 0)
    {
        const ssize_t n = ::recv(fd, p, size, 0);
        if (n <= 0) return false;
        p += n;
        size -= static_cast<std::size_t>(n);
    }
    return true;
}

inline void NoSigpipe(int fd)
{
#ifdef SO_NOSIGPIPE
    const int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#else
    (void)fd;
#endif
}

inline bool MakeAddress(const std::string& path, sockaddr_un& addr)
{
    addr = sockaddr_un{ };
    addr.sun_family = AF_UNIX;
    if (path.size() >= sizeof addr.sun_path) return false;
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    return true;
}

// True if the process on the other end of the socket runs as the same user as us. Stops a viewer
// from trusting a socket that another local user planted, and a host from serving one.
inline bool PeerIsMe(int fd)
{
#ifdef SO_PEERCRED
    ucred cred{ };
    socklen_t len = sizeof cred;
    return getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) == 0 && cred.uid == ::geteuid();
#else
    uid_t uid = 0;
    gid_t gid = 0;
    return ::getpeereid(fd, &uid, &gid) == 0 && uid == ::geteuid();
#endif
}

// Default socket: inside a directory only this user can enter (see PrepareSocketDir), not loose
// in the shared /tmp where someone else could create the path first.
inline std::string DefaultSocketPath()
{
    const char* runtime = std::getenv("XDG_RUNTIME_DIR");
    const std::string dir = runtime && *runtime ? runtime : "/tmp/orderbook-tui-" + std::to_string(::geteuid());
    return dir + "/orderbook-tui.sock";
}

// Creates the socket's directory (mode 0700) if needed, and refuses it unless it is a real
// directory (not a symlink) owned by this user that nobody else can enter.
inline bool PrepareSocketDir(const std::string& socketPath, std::string& error)
{
    const std::string dir = socketPath.substr(0, socketPath.find_last_of('/'));
    if (::mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST) { error = dir + ": " + std::strerror(errno); return false; }

    struct stat info{ };
    if (::lstat(dir.c_str(), &info) != 0 || !S_ISDIR(info.st_mode) || info.st_uid != ::geteuid() || (info.st_mode & 077))
    {
        error = dir + " must be a directory you own with mode 0700";
        return false;
    }
    return true;
}

// Returns a connected socket, or -1 if nothing is listening there or it isn't ours.
inline int ConnectTo(const std::string& path)
{
    sockaddr_un addr;
    if (!MakeAddress(path, addr)) return -1;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    NoSigpipe(fd);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0 || !PeerIsMe(fd)) { ::close(fd); return -1; }
    return fd;
}

// Each message is a 4-byte length followed by an encoded Snapshot.
inline bool ReadMessage(int fd, std::string& body)
{
    std::uint32_t size = 0;
    if (!RecvAll(fd, &size, sizeof size) || size > (16u << 20)) return false;
    body.resize(size);
    return RecvAll(fd, body.data(), size);
}

// Runs on the host: accepts viewers, broadcasts snapshots, and forwards their key presses.
class Server
{
public:
    Server(std::string path, std::function<Snapshot()> take, std::function<void(char)> onKey)
        : path_{ std::move(path) }, take_{ std::move(take) }, onKey_{ std::move(onKey) } { }

    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    ~Server()
    {
        if (listenFd_ >= 0) { ::close(listenFd_); ::unlink(path_.c_str()); }
    }

    // False (with a reason) if the socket can't be created or another host already owns it.
    bool Start(std::string& error)
    {
        sockaddr_un addr;
        if (!MakeAddress(path_, addr)) { error = "socket path too long"; return false; }

        if (const int existing = ConnectTo(path_); existing >= 0)
        {
            ::close(existing);
            error = "another host is already serving on " + path_ + " (use --socket for a second one)";
            return false;
        }
        ::unlink(path_.c_str()); // Stale file from a host that crashed.

        listenFd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (listenFd_ < 0) { error = std::strerror(errno); return false; }

        const mode_t oldMask = ::umask(077); // Owner-only: other users on this machine can't attach.
        const int rc = ::bind(listenFd_, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
        ::umask(oldMask);
        if (rc != 0 || ::listen(listenFd_, 8) != 0)
        {
            error = std::strerror(errno);
            ::close(listenFd_);
            listenFd_ = -1;
            return false;
        }
        return true;
    }

    void Run(const std::atomic<bool>& stop)
    {
        using Clock = std::chrono::steady_clock;
        std::vector<int> clients;
        auto lastSent = Clock::now();

        while (!stop.load(std::memory_order_relaxed))
        {
            std::vector<pollfd> fds{ { listenFd_, POLLIN, 0 } };
            for (int c : clients) fds.push_back({ c, POLLIN, 0 });
            ::poll(fds.data(), fds.size(), 50);

            const std::size_t known = clients.size(); // Viewers that were in this poll.
            if (fds[0].revents & POLLIN)
                if (const int c = ::accept(listenFd_, nullptr, nullptr); c >= 0)
                {
                    if (!PeerIsMe(c)) { ::close(c); continue; }
                    NoSigpipe(c);
                    timeval timeout{ 0, 200'000 }; // A stuck viewer must not stall everyone else.
                    setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
                    clients.push_back(c);
                }

            for (std::size_t i = 0; i < known; ++i)
            {
                if (!(fds[i + 1].revents & (POLLIN | POLLHUP | POLLERR))) continue;
                char keys[32];
                const ssize_t n = ::recv(clients[i], keys, sizeof keys, 0);
                if (n <= 0) { ::close(clients[i]); clients[i] = -1; continue; }
                for (ssize_t k = 0; k < n; ++k) onKey_(keys[k]);
            }

            if (!clients.empty() && Clock::now() - lastSent >= std::chrono::milliseconds(100))
            {
                lastSent = Clock::now();
                const std::string body = Encode(take_());
                const auto size = static_cast<std::uint32_t>(body.size());
                for (int& c : clients)
                    if (c >= 0 && !(SendAll(c, &size, sizeof size) && SendAll(c, body.data(), body.size())))
                    {
                        ::close(c);
                        c = -1;
                    }
            }

            std::erase(clients, -1);
        }

        for (int c : clients) ::close(c);
    }

private:
    std::string path_;
    std::function<Snapshot()> take_;
    std::function<void(char)> onKey_;
    int listenFd_{ -1 };
};

} // namespace tui
