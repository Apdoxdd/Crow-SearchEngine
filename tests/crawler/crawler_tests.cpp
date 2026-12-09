// tests/crawler/crawler_tests.cpp
//
//   ./crawler_tests                  functional tests (what ctest runs)
//   ./crawler_tests --perf           performance matrix only
//   ./crawler_tests --all            both
//   --perf-pages=N   --latency-ms=N  tune the performance run
//
// Run from the project root (needs db/schema.sql, writes tests/crawler/temp/).

#ifdef _WIN32
  #define WIN32_LEAN_AND_MEAN
  #define NOMINMAX
  #include <winsock2.h>
  #include <ws2tcpip.h>
  using sock_t = SOCKET;
  static const sock_t BAD_SOCK = INVALID_SOCKET;
  inline void closeSock(sock_t s) { closesocket(s); }
  constexpr int SHUT_SEND = SD_SEND;
#else
  #include <arpa/inet.h>
  #include <netinet/in.h>
  #include <sys/resource.h>
  #include <sys/socket.h>
  #include <unistd.h>
  #include <csignal>
  using sock_t = int;
  static const sock_t BAD_SOCK = -1;
  inline void closeSock(sock_t s) { ::close(s); }
  constexpr int SHUT_SEND = SHUT_WR;
#endif

// Unity include: exposes the anonymous-namespace helpers of crawler_worker.cpp
// (sha256, compressHtml, normalize_link, extractLinks, MAX_DOWNLOAD_BYTES, ...).
#include "crawler_worker.cpp"

#include "crawler.hpp"
#include "database.hpp"
#include <SQLiteCpp/SQLiteCpp.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
using clock_type = std::chrono::steady_clock;

// ============================================================
// Mini test framework
// ============================================================

struct test_case
{
    std::string name;
    std::function<bool()> run;
};

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::cout << "    CHECK failed (line " << __LINE__ << "): "      \
                      << #cond << '\n';                                      \
            return false;                                                    \
        }                                                                    \
    } while (0)

static long long msSince(clock_type::time_point t0)
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        clock_type::now() - t0).count();
}

static bool waitUntil(const std::function<bool()>& pred,
                      std::chrono::milliseconds timeout,
                      std::chrono::milliseconds step = 10ms)
{
    const auto deadline = clock_type::now() + timeout;
    while (clock_type::now() < deadline)
    {
        if (pred()) return true;
        std::this_thread::sleep_for(step);
    }
    return pred();
}

static std::string toHex(const std::string& bytes)
{
    static const char* digits = "0123456789abcdef";
    std::string out;
    for (unsigned char c : bytes)
    {
        out.push_back(digits[c >> 4]);
        out.push_back(digits[c & 15]);
    }
    return out;
}

static std::string makePage(const std::string& title,
                            const std::vector<std::string>& links)
{
    std::string html = "<html><head><title>" + title +
                       "</title></head><body><h1>" + title + "</h1>\n";
    for (const auto& l : links)
        html += "<a href=\"" + l + "\">link</a>\n";
    html += "</body></html>";
    return html;
}

// Body of exactly n bytes (one link + padding).
static std::string bodyOfSize(std::size_t n)
{
    const std::string head = "<html><body><a href=\"/x\">x</a><p>";
    const std::string tail = "</p></body></html>";
    std::string body = head;
    body.append(n - head.size() - tail.size(), 'a');
    body += tail;
    return body;
}

static bool inflateTo(const std::string& packed, std::size_t original_size,
                      std::string& out)
{
    out.assign(original_size, '\0');
    uLongf len = static_cast<uLongf>(original_size);
    const int rc = uncompress(
        reinterpret_cast<Bytef*>(out.data()), &len,
        reinterpret_cast<const Bytef*>(packed.data()),
        static_cast<uLong>(packed.size()));
    if (rc != Z_OK) return false;
    out.resize(len);
    return true;
}

// ============================================================
// Tiny local HTTP server (thread per connection, loopback only)
// ============================================================

struct http_response
{
    int status = 200;
    std::string body;
    std::string headers;     // extra raw headers, each ending in \r\n
    int delay_ms = 0;        // wait before answering
    bool chunked = false;    // send without Content-Length
};

static http_response okPage(std::string body, int delay_ms = 0)
{
    http_response r;
    r.body = std::move(body);
    r.delay_ms = delay_ms;
    return r;
}

static http_response statusPage(int status, std::string body = "")
{
    http_response r;
    r.status = status;
    r.body = std::move(body);
    return r;
}

static http_response redirectTo(const std::string& location)
{
    http_response r;
    r.status = 302;
    r.headers = "Location: " + location + "\r\n";
    return r;
}

using http_handler = std::function<http_response(const std::string&)>;

static http_handler routes(std::map<std::string, http_response> table)
{
    auto shared = std::make_shared<const std::map<std::string, http_response>>(
        std::move(table));
    return [shared](const std::string& path)
    {
        auto it = shared->find(path);
        if (it == shared->end())
            return statusPage(404, "not found");
        return it->second;
    };
}

static const char* reasonPhrase(int status)
{
    switch (status)
    {
        case 200: return "OK";
        case 302: return "Found";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 500: return "Internal Server Error";
        case 503: return "Service Unavailable";
        default:  return "Status";
    }
}

static bool sendAll(sock_t s, const char* data, std::size_t size)
{
    std::size_t sent = 0;
    while (sent < size)
    {
        const std::size_t part = std::min<std::size_t>(size - sent, 1u << 20);
        const int n = static_cast<int>(
            ::send(s, data + sent, static_cast<int>(part), 0));
        if (n <= 0) return false;
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

static bool sendAll(sock_t s, const std::string& text)
{
    return sendAll(s, text.data(), text.size());
}

class test_server
{
public:
    explicit test_server(http_handler handler) : handler_(std::move(handler))
    {
        listener_ = ::socket(AF_INET, SOCK_STREAM, 0);
        if (listener_ == BAD_SOCK)
            throw std::runtime_error("socket() failed");

        int yes = 1;
        setsockopt(listener_, SOL_SOCKET, SO_REUSEADDR,
                   reinterpret_cast<const char*>(&yes), sizeof(yes));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;

        if (::bind(listener_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
            ::listen(listener_, 1024) != 0)
            throw std::runtime_error("bind/listen failed");

        socklen_t len = sizeof(addr);
        getsockname(listener_, reinterpret_cast<sockaddr*>(&addr), &len);
        port_ = ntohs(addr.sin_port);

        accept_thread_ = std::thread([this] { acceptLoop(); });
    }

    test_server(const test_server&) = delete;
    test_server& operator=(const test_server&) = delete;

    ~test_server()
    {
        stopping_ = true;
        if (accept_thread_.joinable()) accept_thread_.join();
        while (active_.load() > 0) std::this_thread::sleep_for(5ms);
        closeSock(listener_);
    }

    std::string url(const std::string& path) const
    {
        return "http://127.0.0.1:" + std::to_string(port_) + path;
    }

    int hits(const std::string& path) const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = hits_.find(path);
        return it == hits_.end() ? 0 : it->second;
    }

    std::string lastRequest(const std::string& path) const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = last_.find(path);
        return it == last_.end() ? std::string() : it->second;
    }

    int totalHits() const { return total_.load(); }
    int peakConcurrent() const { return peak_.load(); }

private:
    void acceptLoop()
    {
        while (!stopping_.load())
        {
            fd_set set;
            FD_ZERO(&set);
            FD_SET(listener_, &set);
            timeval tv{0, 100000};

            const int ready = select(static_cast<int>(listener_) + 1,
                                     &set, nullptr, nullptr, &tv);
            if (ready <= 0) continue;

            sock_t client = ::accept(listener_, nullptr, nullptr);
            if (client == BAD_SOCK) continue;

            ++active_;
            std::thread([this, client]
            {
                serve(client);
                --active_;
            }).detach();
        }
    }

    void serve(sock_t client)
    {
        const int now = ++current_;
        int prev = peak_.load();
        while (now > prev && !peak_.compare_exchange_weak(prev, now)) {}

        handle(client);

        shutdown(client, SHUT_SEND);
        closeSock(client);
        --current_;
    }

    void handle(sock_t client)
    {
        std::string request;
        char buffer[4096];

        while (request.find("\r\n\r\n") == std::string::npos)
        {
            if (request.size() > 65536) return;
            const int n = static_cast<int>(recv(client, buffer, sizeof(buffer), 0));
            if (n <= 0) return;
            request.append(buffer, static_cast<std::size_t>(n));
        }

        std::string path = "/";
        const auto sp1 = request.find(' ');
        const auto sp2 = request.find(' ', sp1 + 1);
        if (sp1 != std::string::npos && sp2 != std::string::npos)
            path = request.substr(sp1 + 1, sp2 - sp1 - 1);

        {
            std::lock_guard<std::mutex> lock(mutex_);
            ++hits_[path];
            last_[path] = request;
        }
        ++total_;

        const http_response r = handler_(path);

        for (int waited = 0; waited < r.delay_ms && !stopping_.load(); waited += 10)
            std::this_thread::sleep_for(10ms);
        if (stopping_.load()) return;

        std::string head = "HTTP/1.1 " + std::to_string(r.status) + " " +
                           reasonPhrase(r.status) + "\r\n";
        head += "Content-Type: text/html\r\nConnection: close\r\n";
        head += r.headers;

        if (r.chunked)
            head += "Transfer-Encoding: chunked\r\n\r\n";
        else
            head += "Content-Length: " + std::to_string(r.body.size()) + "\r\n\r\n";

        if (!sendAll(client, head)) return;

        if (!r.chunked)
        {
            sendAll(client, r.body);
            return;
        }

        for (std::size_t pos = 0; pos < r.body.size(); pos += 16384)
        {
            const std::size_t len = std::min<std::size_t>(16384, r.body.size() - pos);
            std::ostringstream h;
            h << std::hex << len << "\r\n";
            if (!sendAll(client, h.str()) ||
                !sendAll(client, r.body.data() + pos, len) ||
                !sendAll(client, "\r\n"))
                return;
        }
        sendAll(client, "0\r\n\r\n");
    }

    http_handler handler_;
    sock_t listener_ = BAD_SOCK;
    int port_ = 0;

    std::atomic<bool> stopping_{false};
    std::atomic<int> active_{0};
    std::atomic<int> current_{0};
    std::atomic<int> peak_{0};
    std::atomic<int> total_{0};

    mutable std::mutex mutex_;
    std::map<std::string, int> hits_;
    std::map<std::string, std::string> last_;

    std::thread accept_thread_;
};

static int unusedPort()
{
    sock_t s = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    ::bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a));
    socklen_t len = sizeof(a);
    getsockname(s, reinterpret_cast<sockaddr*>(&a), &len);
    const int port = ntohs(a.sin_port);
    closeSock(s);
    return port;
}

// ============================================================
// Worker / crawler helpers
// ============================================================

static crawler_config workerConfig(std::size_t handles)
{
    crawler_config c;
    c.max_concurrent_downloads_per_worker = handles;
    return c;
}

struct worker_fixture
{
    crawler_config config;
    crawler_stats stats;
    crawler_worker worker;

    explicit worker_fixture(std::size_t handles)
        : config(workerConfig(handles)), worker(config, stats) {}
};

static std::vector<crawl_result> collectResults(
    crawler_worker& w, std::size_t expected, std::chrono::milliseconds timeout)
{
    std::vector<crawl_result> out;
    const auto deadline = clock_type::now() + timeout;
    while (out.size() < expected && clock_type::now() < deadline)
    {
        crawl_result r;
        if (w.tryPopResult(r))
            out.push_back(std::move(r));
        else
            std::this_thread::sleep_for(2ms);
    }
    return out;
}

static std::map<std::string, crawl_result> byUrl(std::vector<crawl_result> v)
{
    std::map<std::string, crawl_result> m;
    for (auto& r : v) m[r.page.url] = std::move(r);
    return m;
}

static std::set<std::string> toSet(const std::vector<std::string>& v)
{
    return {v.begin(), v.end()};
}

static const std::filesystem::path TEMP_DIR{"tests/crawler/temp"};
static const std::string SCHEMA_PATH = "db/schema.sql";

static std::string freshDb(const std::string& name)
{
    std::filesystem::create_directories(TEMP_DIR);
    const std::string path = (TEMP_DIR / name).string();
    std::error_code ec;
    std::filesystem::remove(path, ec);
    std::filesystem::remove(path + "-wal", ec);
    std::filesystem::remove(path + "-shm", ec);
    return path;
}

static crawler_config crawlConfig(std::size_t workers, std::size_t handles,
                                  std::size_t batch = 50)
{
    crawler_config c;
    c.worker_count = workers;
    c.max_concurrent_downloads_per_worker = handles;
    c.database_batch_size = batch;
    c.stats_every_pages = 0;                 // no periodic stats output
    c.stats_interval = std::chrono::seconds(0);
    c.seed_on_start = false;                 // never crawl the real default seeds
    return c;
}

struct crawl_run
{
    database db;
    crawler engine;
    std::thread thread;

    crawl_run(const std::string& dbPath, const crawler_config& cfg)
        : db(dbPath, SCHEMA_PATH), engine(db, cfg) {}

    ~crawl_run() { finish(); }

    void start() { thread = std::thread([this] { engine.crawl(); }); }

    void finish()
    {
        engine.stop();
        if (thread.joinable()) thread.join();
    }
};

static int scalarAt(const std::string& dbPath, const std::string& sql)
{
    SQLite::Database ro(dbPath, SQLite::OPEN_READONLY);
    SQLite::Statement q(ro, sql);
    q.executeStep();
    return q.getColumn(0).getInt();
}

struct row_info
{
    bool exists = false;
    int frequency = -1, crawled = -1, indexed = -1, failCount = -1;
    bool htmlNull = true;
    int hashLen = 0;
};

static row_info rowOf(const std::string& dbPath, const std::string& url)
{
    SQLite::Database ro(dbPath, SQLite::OPEN_READONLY);
    SQLite::Statement q(ro,
        "SELECT frequency, isCrawled, isIndexed, failCount, html IS NULL, "
        "COALESCE(length(contentHash), 0) FROM frontier WHERE url = ?;");
    q.bind(1, url);
    row_info r;
    if (!q.executeStep()) return r;
    r.exists = true;
    r.frequency = q.getColumn(0).getInt();
    r.crawled = q.getColumn(1).getInt();
    r.indexed = q.getColumn(2).getInt();
    r.failCount = q.getColumn(3).getInt();
    r.htmlNull = q.getColumn(4).getInt() != 0;
    r.hashLen = q.getColumn(5).getInt();
    return r;
}

static bool edgeExists(const std::string& dbPath, const std::string& from,
                       const std::string& to)
{
    SQLite::Database ro(dbPath, SQLite::OPEN_READONLY);
    SQLite::Statement q(ro,
        "SELECT 1 FROM page_links "
        "WHERE source_id = (SELECT id FROM frontier WHERE url = ?1) "
        "AND target_id = (SELECT id FROM frontier WHERE url = ?2);");
    q.bind(1, from);
    q.bind(2, to);
    return q.executeStep();
}

// Done = something was discovered and nothing is left in the crawl queue.
static bool waitForCrawlDone(const std::string& dbPath,
                             std::chrono::milliseconds timeout)
{
    return waitUntil([&]
    {
        try
        {
            return scalarAt(dbPath, "SELECT COUNT(*) FROM frontier") > 0 &&
                   scalarAt(dbPath, "SELECT COUNT(*) FROM frontier WHERE isCrawled = 0") == 0;
        }
        catch (const std::exception&) { return false; }
    }, timeout, 20ms);
}

static std::unique_ptr<test_server> makeSite()
{
    std::map<std::string, http_response> t;
    t["/index"]  = okPage(makePage("Index", {"/a", "/b", "/broken"}));
    t["/a"]      = okPage(makePage("A", {"/b", "/c"}));
    t["/b"]      = okPage(makePage("B", {"/index"}));
    t["/c"]      = okPage(makePage("C", {}));
    t["/broken"] = statusPage(404, "nope");
    return std::make_unique<test_server>(routes(std::move(t)));
}

// ============================================================
// Performance helpers
// ============================================================

// Edit these to change the matrix. 300 handles x 4 threads needs a high
// "ulimit -n" (each connection costs 2 fds here: client + server).
static const std::vector<std::size_t> PERF_THREADS{1, 2, 4};
static const std::vector<std::size_t> PERF_HANDLES{10, 25, 50, 100};

static http_response perfPage(const std::string& path, int total, int latency_ms)
{
    int i = -1;
    if (std::sscanf(path.c_str(), "/page/%d", &i) != 1 || i < 0 || i >= total)
        return statusPage(404, "nope");

    const long long n = total;
    std::string body = "<html><head><title>Page " + std::to_string(i) +
                       "</title></head><body><h1>Page " + std::to_string(i) + "</h1>\n";
    const long long targets[4] = {(i + 1LL) % n, (i * 2LL) % n,
                                  (i * 3LL + 1) % n, (i * 5LL + 2) % n};
    for (long long t : targets)
        body += "<a href=\"/page/" + std::to_string(t) + "\">p</a>\n";
    body += "<p>";
    for (int k = 0; k < 100; ++k)
        body += "lorem ipsum dolor sit amet consectetur adipiscing elit ";
    body += "</p></body></html>";
    return okPage(std::move(body), latency_ms);
}

struct perf_result
{
    double seconds = 0;
    long long pages = 0;
    unsigned long long timeouts = 0, http = 0, other = 0;
    bool finished = false;
};

static void printPerfHeader(const std::string& title)
{
    std::cout << "\n=== " << title << " ===\n"
              << std::setw(8) << "threads" << std::setw(9) << "handles"
              << std::setw(8) << "pages" << std::setw(10) << "seconds"
              << std::setw(10) << "pages/s" << "   failures (timeout/http/other)\n";
}

static void printPerfRow(std::size_t threads, std::size_t handles,
                         const perf_result& r)
{
    std::cout << std::setw(8) << threads << std::setw(9) << handles
              << std::setw(8) << r.pages
              << std::setw(10) << std::fixed << std::setprecision(2) << r.seconds
              << std::setw(10) << std::setprecision(1)
              << (r.seconds > 0 ? r.pages / r.seconds : 0.0)
              << "   " << r.timeouts << '/' << r.http << '/' << r.other
              << (r.finished ? "" : "   (TIMED OUT)") << '\n';
}

// Workers only: download + hash + parse + compress, no database.
static perf_result runWorkerPerf(std::size_t threads, std::size_t handles,
                                 int total, int latency_ms)
{
    test_server server([=](const std::string& p) { return perfPage(p, total, latency_ms); });

    crawler_config cfg = workerConfig(handles);
    crawler_stats stats;
    std::vector<std::unique_ptr<crawler_worker>> workers;
    for (std::size_t t = 0; t < threads; ++t)
    {
        workers.push_back(std::make_unique<crawler_worker>(cfg, stats));
        workers.back()->start();
    }

    int submitted = 0;
    long long collected = 0;
    std::size_t next = 0;
    const auto t0 = clock_type::now();

    while (collected < total && msSince(t0) < 180000)
    {
        while (submitted < total)
        {
            bool placed = false;
            for (std::size_t k = 0; k < workers.size(); ++k)
            {
                auto& w = *workers[(next + k) % workers.size()];
                if (w.hasCapacity() &&
                    w.submit(server.url("/page/" + std::to_string(submitted))))
                {
                    next = (next + k + 1) % workers.size();
                    placed = true;
                    break;
                }
            }
            if (!placed) break;
            ++submitted;
        }

        bool any = false;
        for (auto& w : workers)
        {
            crawl_result r;
            while (w->tryPopResult(r)) { ++collected; any = true; }
        }
        if (!any) std::this_thread::sleep_for(1ms);
    }

    perf_result res;
    res.seconds = msSince(t0) / 1000.0;
    res.pages = static_cast<long long>(stats.successful_downloads.load());
    res.timeouts = stats.fail_timeout.load();
    res.http = stats.fail_http.load();
    res.other = stats.fail_other.load();
    res.finished = collected >= total;

    for (auto& w : workers) w->stop();
    return res;
}

// Whole pipeline: manager + workers + database.
static perf_result runFullPerf(std::size_t threads, std::size_t handles,
                               int total, int latency_ms, int seeds)
{
    test_server server([=](const std::string& p) { return perfPage(p, total, latency_ms); });

    const std::string dbPath = freshDb("perf.db");
    crawl_run run(dbPath, crawlConfig(threads, handles, 500));

    std::vector<std::string> seedUrls;
    for (int i = 0; i < seeds; ++i)
        seedUrls.push_back(server.url("/page/" + std::to_string(i)));
    run.db.addSeedUrls(seedUrls);

    const auto t0 = clock_type::now();
    run.start();
    const bool done = waitForCrawlDone(dbPath, 180000ms);
    const double seconds = msSince(t0) / 1000.0;
    run.finish();

    perf_result res;
    res.seconds = seconds;
    res.pages = scalarAt(dbPath,
        "SELECT COUNT(*) FROM frontier WHERE isCrawled = 1 AND html IS NOT NULL");
    const crawler_stats& s = run.engine.getStats();
    res.timeouts = s.fail_timeout.load();
    res.http = s.fail_http.load();
    res.other = s.fail_other.load();
    res.finished = done;
    return res;
}

static void runPerfMatrix(int total, int latency_ms)
{
    std::cout << "Performance: " << total << " pages, simulated server latency "
              << latency_ms << " ms, loopback server on the same machine.\n"
              << "threads = crawler workers, handles = concurrent downloads per worker.\n";

    printPerfHeader("Workers only (download + parse + hash + compress, no DB)");
    for (auto t : PERF_THREADS)
        for (auto h : PERF_HANDLES)
            printPerfRow(t, h, runWorkerPerf(t, h, total, latency_ms));

    printPerfHeader("Full crawler (manager + workers + database)");
    for (auto t : PERF_THREADS)
        for (auto h : PERF_HANDLES)
            printPerfRow(t, h, runFullPerf(t, h, total, latency_ms, 50));
}

// ============================================================
// Platform setup
// ============================================================

static void initPlatform()
{
#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    _putenv_s("NO_PROXY", "127.0.0.1,localhost");
    _putenv_s("no_proxy", "127.0.0.1,localhost");
#else
    signal(SIGPIPE, SIG_IGN);
    setenv("NO_PROXY", "127.0.0.1,localhost", 1);
    setenv("no_proxy", "127.0.0.1,localhost", 1);
        rlimit rl{};
    if (getrlimit(RLIMIT_NOFILE, &rl) == 0)
    {
#ifdef __APPLE__
        rl.rlim_cur = std::min<rlim_t>(rl.rlim_max, 10240);
#else
        rl.rlim_cur = std::min<rlim_t>(rl.rlim_max, 16384);
#endif
        setrlimit(RLIMIT_NOFILE, &rl);
    }

#endif
    curl_global_init(CURL_GLOBAL_DEFAULT);
}

// ============================================================
// main
// ============================================================

int main(int argc, char** argv)
{
    bool runFunctional = true, runPerf = false;
    int perfPages = 3000, latencyMs = 20;

    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        if (a == "--perf")      { runPerf = true; runFunctional = false; }
        else if (a == "--all")  { runPerf = true; runFunctional = true; }
        else if (a.rfind("--perf-pages=", 0) == 0)
            perfPages = std::atoi(a.c_str() + 13);
        else if (a.rfind("--latency-ms=", 0) == 0)
            latencyMs = std::atoi(a.c_str() + 13);
    }

    initPlatform();
    std::filesystem::create_directories(TEMP_DIR);

    std::vector<test_case> tests;

    // ========================================================
    // SHA-256
    // ========================================================

    tests.push_back({"SHA-256: known vectors", []() -> bool
    {
        CHECK(toHex(sha256("")) ==
              "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
        CHECK(toHex(sha256("abc")) ==
              "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        // 56 bytes: forces the padding into a second block
        CHECK(toHex(sha256("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")) ==
              "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
        // one million 'a'
        CHECK(toHex(sha256(std::string(1000000, 'a'))) ==
              "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
        return true;
    }});

    tests.push_back({"SHA-256: always 32 raw bytes, unique per input", []() -> bool
    {
        std::set<std::string> seen;
        for (int n = 0; n <= 200; ++n)
        {
            const std::string d = sha256(std::string(static_cast<std::size_t>(n), 'a'));
            CHECK(d.size() == 32);
            seen.insert(toHex(d));
        }
        CHECK(seen.size() == 201);
        return true;
    }});

    tests.push_back({"SHA-256: embedded NUL bytes are hashed", []() -> bool
    {
        const std::string a("a\0b", 3), b("a\0c", 3);
        CHECK(sha256(a) != sha256(b));
        CHECK(sha256(a) != sha256("ab"));
        CHECK(sha256(a) == sha256(a));
        return true;
    }});

    // ========================================================
    // compressHtml
    // ========================================================

    tests.push_back({"compressHtml: empty input is rejected", []() -> bool
    {
        std::string out = "junk";
        CHECK(!compressHtml("", out));
        return true;
    }});

    tests.push_back({"compressHtml: round trip and smaller output", []() -> bool
    {
        std::string html;
        for (int i = 0; i < 500; ++i) html += "<p>repeat me please</p>\n";
        std::string packed, back;
        CHECK(compressHtml(html, packed));
        CHECK(packed.size() < html.size());
        CHECK(inflateTo(packed, html.size(), back));
        CHECK(back == html);
        return true;
    }});

    tests.push_back({"compressHtml: binary data with NULs survives", []() -> bool
    {
        std::string bin;
        for (int i = 0; i < 5000; ++i) bin.push_back(static_cast<char>(i * 31));
        std::string packed, back;
        CHECK(compressHtml(bin, packed));
        CHECK(inflateTo(packed, bin.size(), back));
        CHECK(back == bin);
        return true;
    }});

    // ========================================================
    // is_login_path / has_blocked_extension
    // ========================================================

    tests.push_back({"is_login_path: login and auth segments", []() -> bool
    {
        for (const char* p : {"/login", "/user/Login", "/a/sign-in/b", "/oauth",
                              "/logout", "/SIGNUP", "/x/forgot-password", "/sso/start"})
        {
            if (!is_login_path(p)) { std::cout << "    expected login: " << p << '\n'; return false; }
        }
        for (const char* p : {"", "/", "/blog", "/login-tips", "/blogin", "/a/b/c"})
        {
            if (is_login_path(p)) { std::cout << "    unexpected login: " << p << '\n'; return false; }
        }
        return true;
    }});

    tests.push_back({"has_blocked_extension: media, documents, assets", []() -> bool
    {
        for (const char* p : {"/a.jpg", "/A.PNG", "/x/y.pdf", "/f.js", "/s.css",
                              "/d.JSON", "/v.mp4", "/z.zip", "/font.woff2", "/.jpg"})
        {
            if (!has_blocked_extension(p)) { std::cout << "    expected blocked: " << p << '\n'; return false; }
        }
        for (const char* p : {"/index.html", "/page", "/a.b/c", "/file.php",
                              "/dir.jpg/page", "/", ""})
        {
            if (has_blocked_extension(p)) { std::cout << "    unexpected block: " << p << '\n'; return false; }
        }
        return true;
    }});

    // ========================================================
    // normalize_link
    // ========================================================

    tests.push_back({"normalize_link: accepted links are normalized", []() -> bool
    {
        struct c { const char *base, *href, *expected; };
        const std::vector<c> cases = {
            {"https://example.com/a/b", "../c",                    "https://example.com/c"},
            {"https://example.com/a/b", "c",                       "https://example.com/a/c"},
            {"https://example.com/a/b", "/x/y",                    "https://example.com/x/y"},
            {"https://example.com/a/b", "//other.com/p",           "https://other.com/p"},
            {"https://example.com/a/b", "#top",                    "https://example.com/a/b"},
            {"https://example.com/",    "https://example.com/p#frag", "https://example.com/p"},
            {"https://example.com/",    "https://EXAMPLE.com/p",   "https://example.com/p"},
            {"https://example.com/",    "HTTPS://example.com/p",   "https://example.com/p"},
            {"https://example.com/",    "https://example.com/a/",  "https://example.com/a"},
            {"https://example.com/",    "https://example.com",     "https://example.com/"},
            {"https://example.com/",    "https://example.com:443/p", "https://example.com/p"},
            {"http://example.com/",     "http://example.com:80/p", "http://example.com/p"},
            {"https://example.com/",    "http://example.com:8080/p", "http://example.com:8080/p"},
            {"https://example.com/",    "https://example.com/s?q=1&r=2", "https://example.com/s?q=1&r=2"},
            {"https://example.com/",    "https://example.com/a%20b", "https://example.com/a%20b"},
            {"https://example.com/",    "/a/./b/../c",             "https://example.com/a/c"},
            {"https://example.com/",    "/index.html",             "https://example.com/index.html"},
            {"https://example.com/",    "/login-help",             "https://example.com/login-help"},
            {"https://example.com/",    "/a.b/c",                  "https://example.com/a.b/c"},
        };

        bool allOk = true;
        for (const auto& t : cases)
        {
            CURLU* base = curl_url();
            curl_url_set(base, CURLUPART_URL, t.base, 0);
            std::string out;
            const bool ok = normalize_link(base, t.href, out);
            curl_url_cleanup(base);
            if (!ok || out != t.expected)
            {
                std::cout << "    base=" << t.base << " href=" << t.href
                          << "\n      expected " << t.expected
                          << "\n      got      " << (ok ? out : "<rejected>") << '\n';
                allOk = false;
            }
        }
        return allOk;
    }});

    tests.push_back({"normalize_link: rejected links", []() -> bool
    {
        const std::vector<std::string> rejected = {
            "mailto:me@example.com", "javascript:void(0)", "ftp://example.com/file",
            "tel:+123456", "data:text/html,hi", "https://user:pw@example.com/",
            "/logo.png", "/Photo.JPG", "/files/report.pdf", "/static/app.js",
            "/login", "/user/Sign-In/step2", "/oauth/authorize",
        };

        bool allOk = true;
        for (const auto& href : rejected)
        {
            CURLU* base = curl_url();
            curl_url_set(base, CURLUPART_URL, "https://example.com/", 0);
            std::string out;
            const bool ok = normalize_link(base, href, out);
            curl_url_cleanup(base);
            if (ok)
            {
                std::cout << "    should be rejected: " << href << " -> " << out << '\n';
                allOk = false;
            }
        }
        return allOk;
    }});

    // ========================================================
    // extractLinks
    // ========================================================

    tests.push_back({"extractLinks: resolves, filters and de-duplicates", []() -> bool
    {
        const std::string html =
            "<html><body>"
            "<a href=\"/one\">1</a><a href=\"two\">2</a>"
            "<a href=\"https://other.com/three\">3</a>"
            "<a href=\"/one\">dup</a><a href=\"/one#frag\">dup with fragment</a>"
            "<a href=\"mailto:x@y.z\">m</a><a href=\"/img.png\">i</a>"
            "<a href=\"/login\">l</a><A HREF=\"/UPPER\">u</A><a>no href</a>"
            "<link href=\"/css-link\"><area href=\"/area-link\">"
            "</body></html>";

        std::unordered_set<std::string> links;
        extractLinks("https://example.com/dir/page", html, links);

        const std::set<std::string> expected = {
            "https://example.com/one", "https://example.com/dir/two",
            "https://other.com/three", "https://example.com/UPPER"};
        CHECK(std::set<std::string>(links.begin(), links.end()) == expected);
        return true;
    }});

    tests.push_back({"extractLinks: malformed HTML still yields links", []() -> bool
    {
        std::unordered_set<std::string> links;
        extractLinks("https://example.com/",
                     "<a href=\"/x\">unclosed <b><a href=\"/y\">nested <div>", links);
        CHECK(links.count("https://example.com/x") == 1);
        CHECK(links.count("https://example.com/y") == 1);
        return true;
    }});

    tests.push_back({"extractLinks: empty, text-only, garbage and bad base", []() -> bool
    {
        std::unordered_set<std::string> links;
        extractLinks("https://example.com/", "", links);
        CHECK(links.empty());
        extractLinks("https://example.com/", "just some text, no tags", links);
        CHECK(links.empty());

        std::string garbage;
        for (int i = 0; i < 4096; ++i) garbage.push_back(static_cast<char>(i * 7 + 3));
        extractLinks("https://example.com/", garbage, links);   // must not crash

        links.clear();
        extractLinks("not a url", "<a href=\"/x\">x</a>", links);
        CHECK(links.empty());
        return true;
    }});

    tests.push_back({"extractLinks: 20000 links on one page", []() -> bool
    {
        std::string html = "<html><body>";
        for (int i = 0; i < 20000; ++i)
            html += "<a href=\"/p/" + std::to_string(i) + "\">x</a>";
        html += "</body></html>";

        std::unordered_set<std::string> links;
        extractLinks("https://example.com/", html, links);
        CHECK(links.size() == 20000);
        return true;
    }});

    // ========================================================
    // crawler_worker (against the local server)
    // ========================================================

    tests.push_back({"Worker: page is downloaded, hashed, compressed, links extracted", []() -> bool
    {
        const std::string html = makePage("Home",
            {"/a", "/b", "https://other.com/c", "/img.png", "mailto:x@y.z"});
        test_server server(routes({{"/home", okPage(html)}}));

        worker_fixture f(4);
        CHECK(f.worker.start());
        const std::string url = server.url("/home");
        CHECK(f.worker.submit(url));

        auto results = collectResults(f.worker, 1, 5s);
        CHECK(results.size() == 1);
        const crawl_result& r = results[0];

        CHECK(r.page.url == url);
        CHECK(r.links.url == url);
        CHECK(r.page.contentHash == sha256(html));     // hash of the UNcompressed html
        CHECK(!r.page.html.empty());

        std::string back;
        CHECK(inflateTo(r.page.html, html.size(), back));
        CHECK(back == html);

        const std::set<std::string> expected = {
            server.url("/a"), server.url("/b"), "https://other.com/c"};
        CHECK(toSet(r.links.links) == expected);

        CHECK(f.stats.successful_downloads.load() == 1);
        CHECK(f.stats.failed_downloads.load() == 0);
        CHECK(f.stats.http_2xx.load() == 1);
        CHECK(f.stats.links_extracted.load() == 3);
        CHECK(f.stats.requests_started.load() == 1);
        CHECK(f.stats.requests_completed.load() == 1);
        CHECK(f.stats.bytes_downloaded.load() > 0);
        f.worker.stop();
        return true;
    }});

    tests.push_back({"Worker: HTTP errors produce empty results and fail_http", []() -> bool
    {
        test_server server(routes({
            {"/e403", statusPage(403)}, {"/e404", statusPage(404)},
            {"/e500", statusPage(500)}}));

        worker_fixture f(4);
        CHECK(f.worker.start());
        std::vector<std::string> urls = {server.url("/e403"), server.url("/e404"), server.url("/e500")};
        for (auto& u : urls) CHECK(f.worker.submit(u));

        auto results = byUrl(collectResults(f.worker, 3, 5s));
        CHECK(results.size() == 3);
        for (auto& u : urls)
        {
            CHECK(results.count(u) == 1);
            const crawl_result& r = results[u];
            CHECK(r.page.url == u);
            CHECK(r.page.html.empty());
            CHECK(r.page.contentHash.empty());
            CHECK(r.links.links.empty());
        }
        CHECK(f.stats.failed_downloads.load() == 3);
        CHECK(f.stats.fail_http.load() == 3);
        CHECK(f.stats.http_4xx.load() == 2);
        CHECK(f.stats.http_5xx.load() == 1);
        CHECK(f.stats.successful_downloads.load() == 0);
        f.worker.stop();
        return true;
    }});

    tests.push_back({"Worker: connection refused counts as fail_other", []() -> bool
    {
        const std::string url = "http://127.0.0.1:" + std::to_string(unusedPort()) + "/x";
        worker_fixture f(2);
        CHECK(f.worker.start());
        CHECK(f.worker.submit(url));

        auto results = collectResults(f.worker, 1, 10s);
        CHECK(results.size() == 1);
        CHECK(results[0].page.url == url);
        CHECK(results[0].page.html.empty());
        CHECK(f.stats.fail_other.load() == 1);
        CHECK(f.stats.fail_http.load() == 0);
        CHECK(f.stats.fail_timeout.load() == 0);
        f.worker.stop();
        return true;
    }});

    tests.push_back({"Worker: redirect is followed, stored under the requested URL", []() -> bool
    {
        const std::string html = makePage("Final", {"/z"});
        test_server server(routes({{"/old", redirectTo("/new")}, {"/new", okPage(html)}}));

        worker_fixture f(2);
        CHECK(f.worker.start());
        const std::string url = server.url("/old");
        CHECK(f.worker.submit(url));

        auto results = collectResults(f.worker, 1, 5s);
        CHECK(results.size() == 1);
        CHECK(results[0].page.url == url);
        CHECK(results[0].page.contentHash == sha256(html));
        CHECK(server.hits("/old") == 1);
        CHECK(server.hits("/new") == 1);
        CHECK(f.stats.http_2xx.load() == 1);
        f.worker.stop();
        return true;
    }});

    tests.push_back({"Worker: redirect loop stops after 5 redirects", []() -> bool
    {
        test_server server(routes({{"/loop", redirectTo("/loop")}}));
        worker_fixture f(2);
        CHECK(f.worker.start());
        CHECK(f.worker.submit(server.url("/loop")));

        auto results = collectResults(f.worker, 1, 10s);
        CHECK(results.size() == 1);
        CHECK(results[0].page.html.empty());
        CHECK(server.hits("/loop") == 6);          // first request + 5 redirects
        CHECK(f.stats.fail_other.load() == 1);
        f.worker.stop();
        return true;
    }});

    tests.push_back({"Worker: slow server hits the download timeout (takes ~10 s)", []() -> bool
    {
        test_server server(routes({{"/slow",
            okPage(makePage("Slow", {}), static_cast<int>((DOWNLOAD_TIMEOUT_SECONDS + 2) * 1000))}}));

        worker_fixture f(2);
        CHECK(f.worker.start());
        CHECK(f.worker.submit(server.url("/slow")));

        const auto t0 = clock_type::now();
        auto results = collectResults(f.worker, 1,
                                      std::chrono::seconds(DOWNLOAD_TIMEOUT_SECONDS + 10));
        const long long elapsed = msSince(t0);
        std::cout << "    timed out after " << elapsed << " ms\n";

        CHECK(results.size() == 1);
        CHECK(results[0].page.html.empty());
        CHECK(f.stats.fail_timeout.load() == 1);
        CHECK(elapsed >= DOWNLOAD_TIMEOUT_SECONDS * 1000 - 500);
        CHECK(elapsed <= DOWNLOAD_TIMEOUT_SECONDS * 1000 + 3000);
        f.worker.stop();
        return true;
    }});

    tests.push_back({"Worker: size limit (exact limit ok, one byte over fails)", []() -> bool
    {
        const std::string exact = bodyOfSize(MAX_DOWNLOAD_BYTES);
        http_response over = okPage(bodyOfSize(MAX_DOWNLOAD_BYTES + 1));
        http_response overChunked = okPage(bodyOfSize(MAX_DOWNLOAD_BYTES + 1));
        overChunked.chunked = true;                 // no Content-Length announced

        test_server server(routes({
            {"/exact", okPage(exact)}, {"/over", over}, {"/chunked", overChunked}}));

        worker_fixture f(4);
        CHECK(f.worker.start());
        const std::string uExact = server.url("/exact"), uOver = server.url("/over"),
                          uChunked = server.url("/chunked");
        CHECK(f.worker.submit(uExact));
        CHECK(f.worker.submit(uOver));
        CHECK(f.worker.submit(uChunked));

        auto results = byUrl(collectResults(f.worker, 3, 30s));
        CHECK(results.size() == 3);

        CHECK(!results[uExact].page.html.empty());
        CHECK(results[uExact].page.contentHash == sha256(exact));

        CHECK(results[uOver].page.html.empty());       // rejected by Content-Length
        CHECK(results[uChunked].page.html.empty());    // aborted by the write callback

        CHECK(f.stats.successful_downloads.load() == 1);
        CHECK(f.stats.fail_other.load() == 2);
        f.worker.stop();
        return true;
    }});

    tests.push_back({"Worker: empty 200 body counts as a failure", []() -> bool
    {
        test_server server(routes({{"/empty", okPage("")}}));
        worker_fixture f(2);
        CHECK(f.worker.start());
        const std::string url = server.url("/empty");
        CHECK(f.worker.submit(url));

        auto results = collectResults(f.worker, 1, 5s);
        CHECK(results.size() == 1);
        CHECK(results[0].page.url == url);
        CHECK(results[0].page.html.empty());
        CHECK(f.stats.successful_downloads.load() == 0);
        CHECK(f.stats.failed_downloads.load() == 1);
        f.worker.stop();
        return true;
    }});

    tests.push_back({"Worker: sends the kappa/1.0 user agent", []() -> bool
    {
        test_server server(routes({{"/ua", okPage(makePage("UA", {}))}}));
        worker_fixture f(2);
        CHECK(f.worker.start());
        CHECK(f.worker.submit(server.url("/ua")));
        CHECK(collectResults(f.worker, 1, 5s).size() == 1);

        const std::string req = server.lastRequest("/ua");
        CHECK(req.rfind("GET /ua HTTP/1.1", 0) == 0);
        CHECK(req.find("User-Agent: kappa/1.0") != std::string::npos);
        f.worker.stop();
        return true;
    }});

    tests.push_back({"Worker: lifecycle (submit before start, double start, empty URL, after stop)", []() -> bool
    {
        test_server server(routes({{"/p", okPage(makePage("P", {}))}}));
        worker_fixture f(2);

        CHECK(!f.worker.submit(server.url("/p")));     // not started
        CHECK(!f.worker.hasCapacity());
        CHECK(f.worker.isIdle());

        CHECK(f.worker.start());
        CHECK(!f.worker.start());                      // second start refused
        CHECK(f.worker.hasCapacity());
        CHECK(!f.worker.submit(""));

        f.worker.stop();
        CHECK(!f.worker.submit(server.url("/p")));
        CHECK(!f.worker.hasCapacity());
        f.worker.stop();                               // stopping twice is harmless
        return true;
    }});

    tests.push_back({"Worker: capacity limit and release", []() -> bool
    {
        test_server server(routes({
            {"/s1", okPage(makePage("1", {}), 400)}, {"/s2", okPage(makePage("2", {}), 400)},
            {"/s3", okPage(makePage("3", {}), 400)}}));

        worker_fixture f(2);                           // two slots
        CHECK(f.worker.start());
        CHECK(f.worker.submit(server.url("/s1")));
        CHECK(f.worker.submit(server.url("/s2")));
        CHECK(!f.worker.hasCapacity());
        CHECK(!f.worker.submit(server.url("/s3")));    // full
        CHECK(!f.worker.isIdle());

        CHECK(collectResults(f.worker, 2, 5s).size() == 2);
        CHECK(f.worker.hasCapacity());                 // freed by popping results
        CHECK(f.worker.submit(server.url("/s3")));
        CHECK(collectResults(f.worker, 1, 5s).size() == 1);
        CHECK(f.worker.isIdle());
        f.worker.stop();
        return true;
    }});

    tests.push_back({"Worker: stop() finishes everything already accepted", []() -> bool
    {
        std::map<std::string, http_response> t;
        for (int i = 0; i < 5; ++i)
            t["/s" + std::to_string(i)] = okPage(makePage("S" + std::to_string(i), {}), 300);
        test_server server(routes(std::move(t)));

        worker_fixture f(10);
        CHECK(f.worker.start());
        for (int i = 0; i < 5; ++i)
            CHECK(f.worker.submit(server.url("/s" + std::to_string(i))));

        f.worker.stop();                               // blocks until the 5 downloads are done

        auto results = collectResults(f.worker, 5, 1s);
        CHECK(results.size() == 5);
        for (const auto& r : results) CHECK(!r.page.html.empty());
        CHECK(f.worker.isIdle());
        return true;
    }});

    tests.push_back({"Worker: 300 downloads through 25 slots, stats add up", []() -> bool
    {
        test_server server([](const std::string& p)
        {
            if (p.rfind("/p/", 0) == 0)
                return okPage(makePage(p, {"/x", "/y"}), 50);
            return statusPage(404);
        });

        worker_fixture f(25);
        CHECK(f.worker.start());

        std::size_t submitted = 0, collected = 0;
        std::set<std::string> seen;
        const auto deadline = clock_type::now() + 30s;
        while (collected < 300 && clock_type::now() < deadline)
        {
            while (submitted < 300 &&
                   f.worker.submit(server.url("/p/" + std::to_string(submitted))))
                ++submitted;

            crawl_result r;
            while (f.worker.tryPopResult(r)) { seen.insert(r.page.url); ++collected; }
            std::this_thread::sleep_for(1ms);
        }

        CHECK(collected == 300);
        CHECK(seen.size() == 300);
        CHECK(f.stats.successful_downloads.load() == 300);
        CHECK(f.stats.requests_started.load() == 300);
        CHECK(f.stats.requests_completed.load() == 300);
        CHECK(f.stats.links_extracted.load() == 600);
        CHECK(server.totalHits() == 300);
        CHECK(server.peakConcurrent() >= 5);           // downloads really overlapped
        std::cout << "    peak concurrent connections: " << server.peakConcurrent() << '\n';
        f.worker.stop();
        return true;
    }});

    // ========================================================
    // crawler manager (workers + real database)
    // ========================================================

    tests.push_back({"Crawler: crawls a small site end to end", []() -> bool
    {
        auto site = makeSite();
        const std::string dbPath = freshDb("site.db");

        crawl_run run(dbPath, crawlConfig(1, 8, 4));
        const std::string idx = site->url("/index"), a = site->url("/a"),
                          b = site->url("/b"), c = site->url("/c"),
                          broken = site->url("/broken");
        CHECK(run.db.addSeedUrls({idx}));
        run.start();
        CHECK(waitForCrawlDone(dbPath, 30s));
        run.finish();

        for (const auto& u : {idx, a, b, c})
        {
            const row_info r = rowOf(dbPath, u);
            CHECK(r.exists && r.crawled == 1 && r.indexed == 0);
            CHECK(!r.htmlNull && r.hashLen == 32 && r.failCount == 0);
            CHECK(site->hits(u.substr(u.find("/", 8))) == 1);
        }

        const row_info br = rowOf(dbPath, broken);       // 404 -> retried then given up
        CHECK(br.exists && br.crawled == 1 && br.indexed == 1);
        CHECK(br.failCount == MAX_CRAWL_FAILURES && br.htmlNull);
        CHECK(site->hits("/broken") == MAX_CRAWL_FAILURES);

        CHECK(edgeExists(dbPath, idx, a) && edgeExists(dbPath, idx, b));
        CHECK(edgeExists(dbPath, idx, broken));
        CHECK(edgeExists(dbPath, a, b) && edgeExists(dbPath, a, c));
        CHECK(edgeExists(dbPath, b, idx));
        CHECK(!edgeExists(dbPath, a, idx));
        CHECK(scalarAt(dbPath, "SELECT COUNT(*) FROM page_links") == 6);
        CHECK(scalarAt(dbPath, "SELECT COUNT(*) FROM frontier") == 5);

        CHECK(rowOf(dbPath, idx).frequency == 2);        // seed 1 + referrer /b
        CHECK(rowOf(dbPath, a).frequency == 1);
        CHECK(rowOf(dbPath, b).frequency == 2);          // referrers /index and /a
        CHECK(rowOf(dbPath, c).frequency == 1);
        CHECK(rowOf(dbPath, broken).frequency == 1);

        const crawler_stats& s = run.engine.getStats();
        CHECK(s.successful_downloads.load() == 4);
        CHECK(s.pages_saved.load() == 4);
        CHECK(s.failed_downloads.load() == 5);
        CHECK(s.fail_http.load() == 5);
        CHECK(s.http_2xx.load() == 4);
        CHECK(s.http_4xx.load() == 5);
        return true;
    }});

    tests.push_back({"Crawler: a second run does not refetch crawled pages", []() -> bool
    {
        auto site = makeSite();
        const std::string dbPath = freshDb("rerun.db");

        {
            crawl_run run(dbPath, crawlConfig(1, 8, 4));
            run.db.addSeedUrls({site->url("/index")});
            run.start();
            CHECK(waitForCrawlDone(dbPath, 30s));
            run.finish();
        }
        const int hitsAfterFirst = site->totalHits();
        CHECK(hitsAfterFirst == 4 + MAX_CRAWL_FAILURES);

        {
            crawl_run run(dbPath, crawlConfig(1, 8, 4));
            run.db.addSeedUrls({site->url("/index")});   // already there, ignored
            run.start();
            std::this_thread::sleep_for(700ms);
            run.finish();
        }
        CHECK(site->totalHits() == hitsAfterFirst);
        return true;
    }});

    tests.push_back({"Crawler: duplicate content is stored once", []() -> bool
    {
        const std::string same = makePage("Same", {});
        test_server server(routes({
            {"/d1", okPage(same)}, {"/d2", okPage(same)},
            {"/d3", okPage(makePage("Different", {}))}}));
        const std::string dbPath = freshDb("dup.db");

        crawl_run run(dbPath, crawlConfig(1, 4, 10));
        const std::string d1 = server.url("/d1"), d2 = server.url("/d2"), d3 = server.url("/d3");
        CHECK(run.db.addSeedUrls({d1, d2, d3}));
        run.start();
        CHECK(waitForCrawlDone(dbPath, 30s));
        run.finish();

        const row_info r1 = rowOf(dbPath, d1), r2 = rowOf(dbPath, d2), r3 = rowOf(dbPath, d3);
        CHECK(r1.crawled == 1 && r2.crawled == 1 && r3.crawled == 1);
        CHECK((!r1.htmlNull) != (!r2.htmlNull));          // exactly one kept the content
        CHECK(!r3.htmlNull);
        const row_info& loser = r1.htmlNull ? r1 : r2;
        CHECK(loser.indexed == 1);                         // never queued for indexing
        return true;
    }});

    tests.push_back({"Crawler: seed_on_start inserts config.seed_urls and crawls them", []() -> bool
    {
        test_server server(routes({{"/solo", okPage(makePage("Solo", {}))}}));
        const std::string dbPath = freshDb("seeded.db");

        crawler_config cfg = crawlConfig(1, 4, 10);
        cfg.seed_on_start = true;
        cfg.seed_urls = {server.url("/solo")};

        crawl_run run(dbPath, cfg);
        run.start();
        CHECK(waitForCrawlDone(dbPath, 30s));
        run.finish();

        const row_info r = rowOf(dbPath, server.url("/solo"));
        CHECK(r.exists && r.crawled == 1 && !r.htmlNull);
        CHECK(scalarAt(dbPath, "SELECT COUNT(*) FROM frontier") == 1);
        return true;
    }});

    tests.push_back({"Crawler: seed_on_start = false seeds nothing", []() -> bool
    {
        test_server server(routes({{"/solo", okPage(makePage("Solo", {}))}}));
        const std::string dbPath = freshDb("noseed.db");

        crawler_config cfg = crawlConfig(1, 4, 10);
        cfg.seed_on_start = false;
        cfg.seed_urls = {server.url("/solo")};

        crawl_run run(dbPath, cfg);
        run.start();
        std::this_thread::sleep_for(700ms);
        run.finish();

        CHECK(scalarAt(dbPath, "SELECT COUNT(*) FROM frontier") == 0);
        CHECK(server.totalHits() == 0);
        return true;
    }});

    tests.push_back({"Crawler: stop() is graceful and saves everything it fetched", []() -> bool
    {
        std::map<std::string, http_response> t;
        std::vector<std::string> seeds;
        test_server* serverPtr = nullptr;
        for (int i = 0; i < 20; ++i)
            t["/s/" + std::to_string(i)] = okPage(makePage("S" + std::to_string(i), {}), 200);
        test_server server(routes(std::move(t)));
        serverPtr = &server;
        for (int i = 0; i < 20; ++i) seeds.push_back(serverPtr->url("/s/" + std::to_string(i)));

        const std::string dbPath = freshDb("stop.db");
        crawl_run run(dbPath, crawlConfig(1, 5, 100));
        CHECK(run.db.addSeedUrls(seeds));
        run.start();
        std::this_thread::sleep_for(350ms);

        const auto t0 = clock_type::now();
        run.finish();
        const long long joinMs = msSince(t0);
        std::cout << "    stop took " << joinMs << " ms\n";
        CHECK(joinMs < 5000);

        // every request the server saw must have been committed
        const int crawled = scalarAt(dbPath, "SELECT COUNT(*) FROM frontier WHERE isCrawled = 1");
        CHECK(crawled > 0 && crawled <= 20);
        CHECK(crawled == server.totalHits());
        CHECK(scalarAt(dbPath,
            "SELECT COUNT(*) FROM frontier WHERE isCrawled = 1 AND html IS NULL") == 0);
        return true;
    }});

    tests.push_back({"Crawler: several workers never fetch the same URL twice", []() -> bool
    {
        test_server server([](const std::string& p)
        {
            if (p.rfind("/m/", 0) == 0) return okPage(makePage(p, {}), 20);
            return statusPage(404);
        });
        const std::string dbPath = freshDb("multi.db");

        std::vector<std::string> seeds;
        for (int i = 0; i < 60; ++i) seeds.push_back(server.url("/m/" + std::to_string(i)));

        crawl_run run(dbPath, crawlConfig(3, 4, 10));
        CHECK(run.db.addSeedUrls(seeds));
        run.start();
        CHECK(waitForCrawlDone(dbPath, 30s));
        run.finish();

        CHECK(run.engine.getStats().successful_downloads.load() == 60);
        CHECK(scalarAt(dbPath,
            "SELECT COUNT(*) FROM frontier WHERE isCrawled = 1 AND html IS NOT NULL") == 60);
        for (int i = 0; i < 60; ++i)
            CHECK(server.hits("/m/" + std::to_string(i)) == 1);
        return true;
    }});

    tests.push_back({"Crawler: invalid configuration returns immediately", []() -> bool
    {
        for (int bad = 0; bad < 3; ++bad)
        {
            crawler_config cfg = crawlConfig(1, 4, 10);
            if (bad == 0) cfg.worker_count = 0;
            if (bad == 1) cfg.max_concurrent_downloads_per_worker = 0;
            if (bad == 2) cfg.database_batch_size = 0;

            database db(freshDb("badcfg.db"), SCHEMA_PATH);
            crawler engine(db, cfg);
            const auto t0 = clock_type::now();
            engine.crawl();
            CHECK(msSince(t0) < 2000);
        }
        return true;
    }});

    tests.push_back({"Crawler: crawl() can only be called once", []() -> bool
    {
        crawl_run run(freshDb("once.db"), crawlConfig(1, 4, 10));
        run.start();
        std::this_thread::sleep_for(200ms);

        const auto t0 = clock_type::now();
        run.engine.crawl();                      // second call must return at once
        CHECK(msSince(t0) < 1000);
        run.finish();
        return true;
    }});

    // ========================================================
    // run
    // ========================================================

    int passed = 0, failed = 0;

    if (runFunctional)
    {
        for (const auto& test : tests)
        {
            std::cout << "[ RUN      ] " << test.name << '\n';
            try
            {
                if (test.run()) { std::cout << "[       OK ] " << test.name << '\n'; ++passed; }
                else            { std::cout << "[  FAILED  ] " << test.name << '\n'; ++failed; }
            }
            catch (const std::exception& e)
            {
                std::cout << "[  ERROR   ] " << test.name << ": " << e.what() << '\n';
                ++failed;
            }
        }

        std::cout << "\n========== TEST SUMMARY ==========\n"
                  << "Passed: " << passed << "\nFailed: " << failed
                  << "\nTotal:  " << passed + failed << '\n';
    }

    if (runPerf)
        runPerfMatrix(perfPages, latencyMs);

    curl_global_cleanup();
    return failed == 0 ? 0 : 1;
}
