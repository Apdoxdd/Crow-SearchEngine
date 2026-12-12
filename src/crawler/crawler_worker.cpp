#include "crawler_worker.hpp"

#include <curl/curl.h>

#include <chrono>
#include <libxml/HTMLparser.h>
#include <libxml/tree.h>
#include <libxml/xpath.h>

#include <zlib.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <map>
#include <mutex>

// ============================================================
// SHA-256
// Self-contained implementation.
// Returns the raw 32-byte digest as a std::string.
// ============================================================

namespace
{

// Limits applied to every download.
constexpr long DOWNLOAD_TIMEOUT_SECONDS = 70;
constexpr std::size_t MAX_DOWNLOAD_BYTES = 5 * 1024 * 1024; // 5 MB

constexpr std::array<std::uint32_t, 64> SHA256_K =
{
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5,
    0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
    0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
    0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
    0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
    0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

std::string sha256(const std::string& input)
{
    std::array<std::uint32_t, 8> hash =
    {
        0x6a09e667,
        0xbb67ae85,
        0x3c6ef372,
        0xa54ff53a,
        0x510e527f,
        0x9b05688c,
        0x1f83d9ab,
        0x5be0cd19
    };

    const std::uint64_t bit_length =
        static_cast<std::uint64_t>(input.size()) * 8;

    std::vector<std::uint8_t> message(
        input.begin(),
        input.end()
    );

    message.push_back(0x80);

    while ((message.size() % 64) != 56)
        message.push_back(0);

    for (int i = 7; i >= 0; --i)
    {
        message.push_back(
            static_cast<std::uint8_t>(bit_length >> (i * 8))
        );
    }

    for (std::size_t offset = 0; offset < message.size(); offset += 64)
    {
        std::array<std::uint32_t, 64> w{};

        for (int i = 0; i < 16; ++i)
        {
            const std::size_t pos = offset + i * 4;

            w[i] =
                (static_cast<std::uint32_t>(message[pos]) << 24) |
                (static_cast<std::uint32_t>(message[pos + 1]) << 16) |
                (static_cast<std::uint32_t>(message[pos + 2]) << 8) |
                static_cast<std::uint32_t>(message[pos + 3]);
        }

        for (int i = 16; i < 64; ++i)
        {
            const std::uint32_t s0 =
                std::rotr(w[i - 15], 7) ^
                std::rotr(w[i - 15], 18) ^
                (w[i - 15] >> 3);

            const std::uint32_t s1 =
                std::rotr(w[i - 2], 17) ^
                std::rotr(w[i - 2], 19) ^
                (w[i - 2] >> 10);

            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }

        std::uint32_t a = hash[0];
        std::uint32_t b = hash[1];
        std::uint32_t c = hash[2];
        std::uint32_t d = hash[3];
        std::uint32_t e = hash[4];
        std::uint32_t f = hash[5];
        std::uint32_t g = hash[6];
        std::uint32_t h = hash[7];

        for (int i = 0; i < 64; ++i)
        {
            const std::uint32_t S1 =
                std::rotr(e, 6) ^
                std::rotr(e, 11) ^
                std::rotr(e, 25);

            const std::uint32_t ch =
                (e & f) ^ (~e & g);

            const std::uint32_t temp1 =
                h + S1 + ch + SHA256_K[i] + w[i];

            const std::uint32_t S0 =
                std::rotr(a, 2) ^
                std::rotr(a, 13) ^
                std::rotr(a, 22);

            const std::uint32_t maj =
                (a & b) ^ (a & c) ^ (b & c);

            const std::uint32_t temp2 = S0 + maj;

            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }

        hash[0] += a;
        hash[1] += b;
        hash[2] += c;
        hash[3] += d;
        hash[4] += e;
        hash[5] += f;
        hash[6] += g;
        hash[7] += h;
    }

    std::string result;
    result.reserve(32);

    for (std::uint32_t value : hash)
    {
        result.push_back(static_cast<char>(value >> 24));
        result.push_back(static_cast<char>(value >> 16));
        result.push_back(static_cast<char>(value >> 8));
        result.push_back(static_cast<char>(value));
    }

    return result;
}


// ============================================================
// HTML compression
// ============================================================

bool compressHtml(const std::string& input, std::string& output)
{
    if (input.empty())
        return false;

    if (input.size() > std::numeric_limits<uLong>::max())
        return false;

    const uLong source_size = static_cast<uLong>(input.size());

    uLongf compressed_size = compressBound(source_size);

    output.resize(static_cast<std::size_t>(compressed_size));

    const int result = compress2(
        reinterpret_cast<Bytef*>(output.data()),
        &compressed_size,
        reinterpret_cast<const Bytef*>(input.data()),
        source_size,
        Z_DEFAULT_COMPRESSION
    );

    if (result != Z_OK)
    {
        output.clear();
        return false;
    }

    output.resize(static_cast<std::size_t>(compressed_size));

    return true;
}


// ============================================================
// URL normalization and filtering
// ============================================================

static bool is_login_path(const std::string& path)
{
    static const std::unordered_set<std::string> words =
    {
        "login", "log-in", "signin", "sign-in",
        "signup", "sign-up", "register",
        "logout", "log-out", "signout", "sign-out",
        "oauth", "auth", "sso", "account-login",
        "forgot-password"
    };

    std::size_t start = 0;

    while (start <= path.size())
    {
        std::size_t end = path.find('/', start);

        if (end == std::string::npos)
            end = path.size();

        std::string segment = path.substr(start, end - start);

        start = end + 1;

        std::transform(
            segment.begin(),
            segment.end(),
            segment.begin(),
            [](unsigned char c)
            {
                return static_cast<char>(std::tolower(c));
            }
        );

        if (words.count(segment))
            return true;
    }

    return false;
}


static bool has_blocked_extension(const std::string& path)
{
    const std::size_t slash = path.find_last_of('/');

    const std::string filename =
        path.substr(slash == std::string::npos ? 0 : slash + 1);

    const std::size_t dot = filename.find_last_of('.');

    if (dot == std::string::npos)
        return false;

    std::string extension = filename.substr(dot + 1);

    std::transform(
        extension.begin(),
        extension.end(),
        extension.begin(),
        [](unsigned char c)
        {
            return static_cast<char>(std::tolower(c));
        }
    );

    static const std::unordered_set<std::string> blocked =
    {
        "jpg", "jpeg", "png", "gif", "svg", "webp",
        "ico", "bmp", "avif",

        "pdf", "doc", "docx", "xls", "xlsx",
        "ppt", "pptx",

        "zip", "gz", "tar", "rar", "7z",
        "iso", "exe", "dmg", "apk",

        "mp3", "mp4", "avi", "mov", "webm",
        "mkv", "wav",

        "css", "js", "json", "woff", "woff2",
        "ttf", "eot", "kh", "sa", "wa"
    };

    return blocked.count(extension) > 0;
}


static bool normalize_link(
    const CURLU* base,
    const std::string& href,
    std::string& output)
{
    CURLU* url = curl_url_dup(base);

    if (!url)
        return false;

    char* scheme = nullptr;
    char* host = nullptr;
    char* result = nullptr;
    char* path = nullptr;

    bool success = false;

    do
    {
        if (curl_url_set(
                url,
                CURLUPART_URL,
                href.c_str(),
                CURLU_DISALLOW_USER | CURLU_URLENCODE
            ) != CURLUE_OK)
        {
            break;
        }

        if (curl_url_get(url, CURLUPART_PATH, &path, 0) != CURLUE_OK)
            break;

        std::string normalized_path = path;

        while (normalized_path.size() > 1 &&
               normalized_path.back() == '/')
        {
            normalized_path.pop_back();
        }

        if (has_blocked_extension(normalized_path) ||
            is_login_path(normalized_path))
        {
            break;
        }

        if (curl_url_set(
                url,
                CURLUPART_PATH,
                normalized_path.c_str(),
                0
            ) != CURLUE_OK)
        {
            break;
        }

        if (curl_url_get(url, CURLUPART_SCHEME, &scheme, 0) != CURLUE_OK)
            break;

        if (std::strcmp(scheme, "http") != 0 &&
            std::strcmp(scheme, "https") != 0)
        {
            break;
        }

        curl_url_set(url, CURLUPART_FRAGMENT, nullptr, 0);

        if (curl_url_get(url, CURLUPART_HOST, &host, 0) != CURLUE_OK)
            break;

        for (char* c = host; *c; ++c)
        {
            if (*c >= 'A' && *c <= 'Z')
                *c += 'a' - 'A';
        }

        std::size_t host_length = std::strlen(host);

        while (host_length > 1 && host[host_length - 1] == '.')
            host[--host_length] = '\0';

        if (curl_url_set(url, CURLUPART_HOST, host, 0) != CURLUE_OK)
            break;

        if (curl_url_get(
                url,
                CURLUPART_URL,
                &result,
                CURLU_NO_DEFAULT_PORT | CURLU_PUNYCODE
            ) != CURLUE_OK)
        {
            break;
        }

        output.assign(result);
        success = true;

    } while (false);

    curl_free(scheme);
    curl_free(host);
    curl_free(result);
    curl_free(path);

    curl_url_cleanup(url);

    return success;
}


// ============================================================
// HTML link extraction
// ============================================================

void extractLinks(
    const std::string& base_url,
    const std::string& html,
    std::unordered_set<std::string>& links)
{
    if (html.empty() ||
        html.size() > static_cast<std::size_t>(
            std::numeric_limits<int>::max()
        ))
    {
        return;
    }

    htmlDocPtr doc = htmlReadMemory(
        html.data(),
        static_cast<int>(html.size()),
        base_url.c_str(),
        nullptr,
        HTML_PARSE_NOERROR |
        HTML_PARSE_NOWARNING |
        HTML_PARSE_NONET
    );

    if (!doc)
        return;

    xmlXPathContextPtr context = xmlXPathNewContext(doc);

    if (!context)
    {
        xmlFreeDoc(doc);
        return;
    }

    xmlXPathObjectPtr result = xmlXPathEvalExpression(
        BAD_CAST "//a/@href",
        context
    );

    if (result && result->nodesetval)
    {
        CURLU* base = curl_url();

        if (base)
        {
            const bool base_ok =
                curl_url_set(
                    base,
                    CURLUPART_URL,
                    base_url.c_str(),
                    0
                ) == CURLUE_OK;

            if (base_ok)
            {
                xmlNodeSetPtr nodes = result->nodesetval;

                for (int i = 0; i < nodes->nodeNr; ++i)
                {
                    xmlChar* href =
                        xmlNodeGetContent(nodes->nodeTab[i]);

                    if (!href)
                        continue;

                    std::string normalized;

                    if (normalize_link(
                            base,
                            reinterpret_cast<const char*>(href),
                            normalized
                        ))
                    {
                        links.insert(std::move(normalized));
                    }

                    xmlFree(href);
                }
            }

            curl_url_cleanup(base);
        }
    }

    if (result)
        xmlXPathFreeObject(result);

    xmlXPathFreeContext(context);
    xmlFreeDoc(doc);
}


// ============================================================
// Download task and callback
// ============================================================

struct download_task
{
    CURL* easy_handle = nullptr;

    std::string url;
    std::string html;

    bool active = false;
};


std::size_t writeCallback(
    char* ptr,
    std::size_t size,
    std::size_t nmemb,
    void* userdata)
{
    auto* task = static_cast<download_task*>(userdata);

    if (size != 0 &&
        nmemb > std::numeric_limits<std::size_t>::max() / size)
    {
        return 0;
    }

    const std::size_t bytes = size * nmemb;
	// Abort the transfer once the body exceeds the size limit.
    if (task->html.size() + bytes > MAX_DOWNLOAD_BYTES)
        return 0;

    try
    {
        task->html.append(ptr, bytes);
    }
    catch (...)
    {
        return 0;
    }

    return bytes;
}

// ============================================================
// Failure classification
// ============================================================

// Decides how the database should treat a failed download.
// 'result' is curl's own error, 'http_status' is the server's answer (0 if none)
fail_kind classifyFailure(CURLcode result, long http_status)
{
    if (result == CURLE_OK)
    {
        // page does not exist, asking again gets the same answer
        if (http_status == 404 || http_status == 410)
            return fail_kind::permanent;

        // "too many requests" / "overloaded, come back later"
        if (http_status == 429 || http_status == 503)
            return fail_kind::rate_limited;

        // refused us: usually bot blocking
        if (http_status == 401 || http_status == 403)
            return fail_kind::blocked;

        // other 4xx/5xx, or a 2xx whose body could not be processed
        return fail_kind::normal;
    }

    switch (result)
    {
        // the redirect chain never ends, so it never will
        case CURLE_TOO_MANY_REDIRECTS:
        // the page is bigger than MAX_DOWNLOAD_BYTES
        case CURLE_FILESIZE_EXCEEDED:
        // writeCallback returns 0 only when the body passes the size limit
        case CURLE_WRITE_ERROR:
        // the url itself can't be fetched
        case CURLE_UNSUPPORTED_PROTOCOL:
        case CURLE_URL_MALFORMAT:
            return fail_kind::permanent;

        // timeouts, resets, DNS hiccups: may work later
        default:
            return fail_kind::normal;
    }
}

} // anonymous namespace


// ============================================================
// crawler_worker implementation
// ============================================================

struct crawler_worker::implementation
{
    explicit implementation(
        const crawler_config& config,
        crawler_stats& stats)
        : max_concurrent_downloads(
              config.max_concurrent_downloads_per_worker),
          stats(stats)
    {
    }

    ~implementation()
    {
        stop();
        cleanupCurl();
    }

    const std::size_t max_concurrent_downloads;

    crawler_stats& stats;

    CURLM* multi_handle = nullptr;

    std::vector<download_task> tasks;

    std::deque<std::string> work_queue;
    std::deque<crawl_result> result_queue;

    mutable std::mutex mutex;
    std::condition_variable condition;

    std::thread worker_thread;

    std::size_t outstanding = 0;

    bool started = false;
    bool stopping = false;

    // --------------------------------------------------------
    // Initialization
    // --------------------------------------------------------

    bool initializeCurl()
    {
        multi_handle = curl_multi_init();

        if (!multi_handle)
            return false;

        if (curl_multi_setopt(
                multi_handle,
                CURLMOPT_MAX_TOTAL_CONNECTIONS,
                static_cast<long>(max_concurrent_downloads)
            ) != CURLM_OK)
        {
            cleanupCurl();
            return false;
        }

        tasks.resize(max_concurrent_downloads);

        for (auto& task : tasks)
        {
            task.easy_handle = curl_easy_init();

            if (!task.easy_handle)
            {
                cleanupCurl();
                return false;
            }

            curl_easy_setopt(
                task.easy_handle,
                CURLOPT_WRITEFUNCTION,
                writeCallback
            );

            curl_easy_setopt(
                task.easy_handle,
                CURLOPT_WRITEDATA,
                &task
            );

            curl_easy_setopt(
                task.easy_handle,
                CURLOPT_SSL_OPTIONS,
                CURLSSLOPT_NATIVE_CA
            );

            curl_easy_setopt(
                task.easy_handle,
                CURLOPT_FOLLOWLOCATION,
                1L
            );

            curl_easy_setopt(
                task.easy_handle,
                CURLOPT_MAXREDIRS,
                5L
            );

            curl_easy_setopt(
                task.easy_handle,
                CURLOPT_USERAGENT,
                "kappa/1.0"
            );

            curl_easy_setopt(
                task.easy_handle,
                CURLOPT_ACCEPT_ENCODING,
                ""
            );

            curl_easy_setopt(
                task.easy_handle,
                CURLOPT_NOSIGNAL,
                1L
            );
                curl_easy_setopt(
                task.easy_handle,
                CURLOPT_TIMEOUT,
                DOWNLOAD_TIMEOUT_SECONDS
            );

            curl_easy_setopt(
                task.easy_handle,
                CURLOPT_MAXFILESIZE_LARGE,
                static_cast<curl_off_t>(MAX_DOWNLOAD_BYTES)
            );
        }

        return true;
    }


    void cleanupCurl()
    {
        if (multi_handle)
        {
            for (auto& task : tasks)
            {
                if (task.easy_handle)
                {
                    if (task.active)
                    {
                        curl_multi_remove_handle(
                            multi_handle,
                            task.easy_handle
                        );
                    }

                    task.active = false;
                }
            }
        }

        for (auto& task : tasks)
        {
            if (task.easy_handle)
            {
                curl_easy_cleanup(task.easy_handle);
                task.easy_handle = nullptr;
            }
        }

        tasks.clear();

        if (multi_handle)
        {
            curl_multi_cleanup(multi_handle);
            multi_handle = nullptr;
        }
    }


    // --------------------------------------------------------
    // Result handling
    // --------------------------------------------------------

    void pushResult(crawl_result&& result)
    {
        {
            std::lock_guard lock(mutex);

            result_queue.push_back(std::move(result));
        }

        condition.notify_all();
    }


    void pushFailedResult(const std::string& url)
    {
        crawl_result result;

        result.page.url = url;

        stats.failed_downloads.fetch_add(
            1,
            std::memory_order_relaxed
        );

        pushResult(std::move(result));
    }


    // --------------------------------------------------------
    // Page processing
    // --------------------------------------------------------

    bool processPage(
        const std::string& url,
        const std::string& html,
        crawl_result& result)
    {
        if (html.empty())
            return false;

        // Keep the original HTML for hashing and parsing.
        // Hash it BEFORE compression.
        result.page.url = url;
        result.page.contentHash = sha256(html);

	        std::unordered_set<std::string> extracted_links;

        const auto parse_start = std::chrono::steady_clock::now();

        extractLinks(
            url,
            html,
            extracted_links
        );

        const auto parse_ns =
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - parse_start
            ).count();

        stats.parse_nanoseconds.fetch_add(
            static_cast<std::uint64_t>(parse_ns),
            std::memory_order_relaxed
        );

        stats.parse_calls.fetch_add(1, std::memory_order_relaxed);

        result.links.url = url;

        result.links.links.reserve(extracted_links.size());

        for (auto& link : extracted_links)
        {
            result.links.links.push_back(std::move(link));
        }

        stats.links_extracted.fetch_add(
            result.links.links.size(),
            std::memory_order_relaxed
        );

        // Store compressed HTML in the database result.
        if (!compressHtml(html, result.page.html))
            return false;

        return true;
    }


    // --------------------------------------------------------
    // Download completion
    // --------------------------------------------------------
    
        static std::string hostOf(const std::string& u)
    {
        const size_t s = u.find("://");
        const size_t b = (s == std::string::npos) ? 0 : s + 3;
        const size_t e = u.find('/', b);
        return u.substr(b, e == std::string::npos ? std::string::npos : e - b);
    }

    void completeTask(download_task& task, CURLcode result)
    {
        long http_status = 0;

        curl_off_t downloaded_bytes = 0;

        curl_easy_getinfo(
            task.easy_handle,
            CURLINFO_RESPONSE_CODE,
            &http_status
        );

        curl_easy_getinfo(
            task.easy_handle,
            CURLINFO_SIZE_DOWNLOAD_T,
            &downloaded_bytes
        );

        if (downloaded_bytes > 0)
        {
            stats.bytes_downloaded.fetch_add(
                static_cast<std::uint64_t>(downloaded_bytes),
                std::memory_order_relaxed
            );
        }

        stats.requests_completed.fetch_add(
            1,
            std::memory_order_relaxed
        );

        // Record HTTP response categories.
        if (http_status >= 200 && http_status < 300)
        {
            stats.http_2xx.fetch_add(1, std::memory_order_relaxed);
        }
        else if (http_status >= 300 && http_status < 400)
        {
            stats.http_3xx.fetch_add(1, std::memory_order_relaxed);
        }
        else if (http_status >= 400 && http_status < 500)
        {
            stats.http_4xx.fetch_add(1, std::memory_order_relaxed);
        }
        else if (http_status >= 500 && http_status < 600)
        {
            stats.http_5xx.fetch_add(1, std::memory_order_relaxed);
        }

        crawl_result crawl_result;

	        const bool http_ok =
            result == CURLE_OK &&
            http_status >= 200 &&
            http_status < 300;

        bool successful = http_ok;

        if (successful)
        {
            successful = processPage(
                task.url,
                task.html,
                crawl_result
            );
        }

        if (successful)
        {
            stats.successful_downloads.fetch_add(
                1,
                std::memory_order_relaxed
            );

            pushResult(std::move(crawl_result));
        }
        else
        {
            stats.failed_downloads.fetch_add(
                1,
                std::memory_order_relaxed
            );
                        if (result == CURLE_OPERATION_TIMEDOUT)
                stats.fail_timeout.fetch_add(1, std::memory_order_relaxed);
            else if (result == CURLE_OK && !http_ok)
                stats.fail_http.fetch_add(1, std::memory_order_relaxed);
            else
                stats.fail_other.fetch_add(1, std::memory_order_relaxed);

                {
                std::lock_guard<std::mutex> lock(stats.detail_mutex);
                if (result != CURLE_OK)
                    ++stats.fail_codes[static_cast<int>(result)];
                else if (!http_ok)
                {
                    ++stats.http_status[http_status];
                    ++stats.http_host[hostOf(task.url)];
                }
            }

            crawl_result.page.url = task.url;
       	     // tells the database why, so it can pick the wait (or retire the url)
            crawl_result.page.kind = classifyFailure(result, http_status);

            // Empty HTML tells the database this URL failed.
            pushResult(std::move(crawl_result));
        }

        task.html.clear();
        task.url.clear();
        task.active = false;
    }


    // --------------------------------------------------------
    // Start a download
    // --------------------------------------------------------

    bool startDownload(download_task& task, std::string url)
    {
        task.url = std::move(url);
        task.html.clear();

        CURLcode rc = curl_easy_setopt(
            task.easy_handle,
            CURLOPT_URL,
            task.url.c_str()
        );

        if (rc != CURLE_OK)
        {
            const std::string failed_url = task.url;

            task.url.clear();

            pushFailedResult(failed_url);

            return false;
        }

        const CURLMcode mc = curl_multi_add_handle(
            multi_handle,
            task.easy_handle
        );

        if (mc != CURLM_OK)
        {
            const std::string failed_url = task.url;

            task.url.clear();

            pushFailedResult(failed_url);

            return false;
        }

        task.active = true;

        stats.requests_started.fetch_add(
            1,
            std::memory_order_relaxed
        );

        return true;
    }


    // --------------------------------------------------------
    // Find an inactive task slot
    // --------------------------------------------------------

    download_task* findAvailableTask()
    {
        for (auto& task : tasks)
        {
            if (!task.active)
                return &task;
        }

        return nullptr;
    }


    // --------------------------------------------------------
    // Process completed curl transfers
    // --------------------------------------------------------

    void collectCompleted()
    {
        int messages_left = 0;

        CURLMsg* message = nullptr;

        while ((message = curl_multi_info_read(
                    multi_handle,
                    &messages_left)))
        {
            if (message->msg != CURLMSG_DONE)
                continue;

            CURL* finished_handle = message->easy_handle;

            auto it = std::find_if(
                tasks.begin(),
                tasks.end(),
                [finished_handle](const download_task& task)
                {
                    return task.easy_handle == finished_handle;
                }
            );

            if (it == tasks.end())
                continue;

            curl_multi_remove_handle(
                multi_handle,
                finished_handle
            );

            completeTask(*it, message->data.result);
        }
    }


    // --------------------------------------------------------
    // Main worker loop
    // --------------------------------------------------------

    void run()
    {
        int running = 0;

        while (true)
        {
            // Dispatch waiting URLs into available download slots.
            while (download_task* task = findAvailableTask())
            {
                std::string url;

                {
                    std::lock_guard lock(mutex);

                    if (work_queue.empty())
                        break;

                    url = std::move(work_queue.front());
                    work_queue.pop_front();
                }

                startDownload(*task, std::move(url));
            }

            // Start or advance active transfers.
            
	curl_multi_perform(
    		multi_handle,
    		&running
	);
            

            // Collect completed transfers.
            collectCompleted();

            // Check whether the worker should exit.
            {
                std::unique_lock lock(mutex);

                if (stopping &&
                    work_queue.empty() &&
                    running == 0)
                {
                    break;
                }

                // No active transfers and no queued URLs.
                // Wait for the manager to submit more work.
                if (running == 0 && work_queue.empty())
                {
                    condition.wait(
                        lock,
                        [this]
                        {
                            return stopping || !work_queue.empty();
                        }
                    );

                    continue;
                }
            }

            // Wait for network activity without busy-waiting.
            if (running > 0)
            {
                curl_multi_poll(
                    multi_handle,
                    nullptr,
                    0,
                    100,
                    nullptr
                );
            }
        }
    }


    // --------------------------------------------------------
    // Public implementation methods
    // --------------------------------------------------------

    bool start()
    {
        std::lock_guard lock(mutex);

        if (started)
            return false;

        if (max_concurrent_downloads == 0 ||
            max_concurrent_downloads >
                static_cast<std::size_t>(
                    std::numeric_limits<long>::max()
                ))
        {
            return false;
        }

        if (!initializeCurl())
            return false;

        stopping = false;
        started = true;

        try
        {
            worker_thread = std::thread(
                [this]
                {
                    run();
                }
            );
        }
        catch (...)
        {
            started = false;
            cleanupCurl();
            return false;
        }

        return true;
    }


    bool submit(std::string url)
    {
        if (url.empty())
            return false;

        {
            std::lock_guard lock(mutex);

            if (!started || stopping)
                return false;

            if (outstanding >= max_concurrent_downloads)
                return false;

            work_queue.push_back(std::move(url));
            ++outstanding;
        }

        condition.notify_one();

        return true;
    }


    bool tryPopResult(crawl_result& result)
    {
        std::lock_guard lock(mutex);

        if (result_queue.empty())
            return false;

        result = std::move(result_queue.front());
        result_queue.pop_front();

        --outstanding;

        return true;
    }


    bool hasCapacity() const noexcept
    {
        std::lock_guard lock(mutex);

        return started &&
               !stopping &&
               outstanding < max_concurrent_downloads;
    }


    bool isIdle() const noexcept
    {
        std::lock_guard lock(mutex);

        return outstanding == 0;
    }


    void stop()
    {
        {
            std::lock_guard lock(mutex);

            if (!started)
                return;

            stopping = true;
        }

        condition.notify_all();

        if (worker_thread.joinable())
            worker_thread.join();

        {
            std::lock_guard lock(mutex);

            started = false;
        }
    }
};


// ============================================================
// crawler_worker public interface
// ============================================================

crawler_worker::crawler_worker(
    const crawler_config& config,
    crawler_stats& stats)
    : impl_(std::make_unique<implementation>(config, stats))
{
}


crawler_worker::~crawler_worker() = default;


bool crawler_worker::start()
{
    return impl_->start();
}


bool crawler_worker::submit(std::string url)
{
    return impl_->submit(std::move(url));
}


bool crawler_worker::tryPopResult(crawl_result& result)
{
    return impl_->tryPopResult(result);
}


bool crawler_worker::hasCapacity() const noexcept
{
    return impl_->hasCapacity();
}


bool crawler_worker::isIdle() const noexcept
{
    return impl_->isIdle();
}


void crawler_worker::stop()
{
    impl_->stop();
}
