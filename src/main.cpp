#include "google/cloud/common_options.h"
#include "google/cloud/credentials.h"
#include "google/cloud/grpc_options.h"
#include "google/cloud/oauth2/access_token_generator.h"
#include "google/cloud/options.h"
#include "google/cloud/storage/client.h"
#include "google/cloud/storage/download_options.h"
#include "google/cloud/storage/grpc_plugin.h"
#include "google/cloud/storage/options.h"
#include "google/cloud/storage/upload_options.h"
#include "google/storage/v2/storage.grpc.pb.h"
#include "google/storage/v2/storage.pb.h"
#include <curl/curl.h>
#include <grpcpp/grpcpp.h>
#include <openssl/provider.h>
#include <openssl/ssl.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <future>
#include <fstream>
#include <iomanip>
#include <limits>
#include <iostream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace gcs = ::google::cloud::storage;
namespace gc = ::google::cloud;
namespace storage_v2 = ::google::storage::v2;

struct Config
{
    std::string bucket;
    std::string object = "gcs-upload-bench/object";
    std::string method = "write";
    std::string api = "grpc";
    std::string endpoint = "public";
    std::uint64_t size = 64ULL * 1024 * 1024;
    std::uint64_t chunk_size = 16ULL * 1024 * 1024;
    std::uint64_t low_level_message_size = 2ULL * 1024 * 1024;
    int concurrency = 4;
    int iterations = 1;
    int channels = 1;
    bool overwrite = false;
    bool cleanup = true;
    bool json = false;
    bool quick_exit = false;
    bool iteration_suffix = true;
};

struct RunResult
{
    int iteration = 0;
    std::string method;
    std::string api;
    std::string endpoint;
    std::uint64_t bytes = 0;
    std::uint64_t chunk_size = 0;
    int concurrency = 0;
    double seconds = 0.0;
    double mib_per_second = 0.0;
    std::size_t parts = 0;
    std::size_t compose_calls = 0;
    std::string object;
};

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::uint64_t parse_size(std::string value)
{
    value.erase(std::remove_if(value.begin(), value.end(), [](unsigned char c) { return std::isspace(c); }), value.end());
    if (value.empty())
        throw std::invalid_argument("empty size");

    std::size_t pos = 0;
    while (pos < value.size() && (std::isdigit(static_cast<unsigned char>(value[pos])) || value[pos] == '.'))
        ++pos;

    double number = std::stod(value.substr(0, pos));
    std::string unit = lower(value.substr(pos));
    std::uint64_t multiplier = 1;
    if (unit.empty() || unit == "b")
        multiplier = 1;
    else if (unit == "k" || unit == "kb" || unit == "kib")
        multiplier = 1024ULL;
    else if (unit == "m" || unit == "mb" || unit == "mib")
        multiplier = 1024ULL * 1024;
    else if (unit == "g" || unit == "gb" || unit == "gib")
        multiplier = 1024ULL * 1024 * 1024;
    else
        throw std::invalid_argument("unknown size unit: " + unit);

    return static_cast<std::uint64_t>(number * static_cast<double>(multiplier));
}

std::int64_t checked_int64(std::uint64_t value, char const * what)
{
    if (value > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
        throw std::invalid_argument(std::string(what) + " exceeds int64_t");
    return static_cast<std::int64_t>(value);
}

std::uint64_t checked_read_end(std::uint64_t offset, std::uint64_t size)
{
    if (size > std::numeric_limits<std::uint64_t>::max() - offset)
        throw std::invalid_argument("read range overflows uint64_t");
    return offset + size;
}

std::string bucket_resource(std::string const & bucket)
{
    if (bucket.rfind("projects/", 0) == 0)
        return bucket;
    return "projects/_/buckets/" + bucket;
}

std::string normalize_endpoint(std::string value, bool for_raw_grpc)
{
    auto v = lower(value);
    if (v == "public" || v == "non-direct" || v == "nondirect" || v == "storage.googleapis.com")
        return for_raw_grpc ? "storage.googleapis.com:443" : "storage.googleapis.com";
    if (v == "direct" || v == "directpath" || v == "direct-connect" || v == "directconnect" || v == "c2p" || v == "google-c2p" || v == "connect-g2p")
        return "google-c2p:///storage.googleapis.com";
    return value;
}

std::string method_alias(std::string method)
{
    auto m = lower(method);
    if (m == "multipart" || m == "multipart-style" || m == "xml-multipart" || m == "multipart-upload")
        return "multipart";
    if (m == "parallel-composite" || m == "compose-multipart")
        return "compose-insert";
    if (m == "insertobject" || m == "insert-object" || m == "insert")
        return "insert";
    if (m == "writeobject" || m == "write-object" || m == "write")
        return "write";
    if (m == "insertobject-compose" || m == "insert-compose" || m == "compose-insert")
        return "compose-insert";
    if (m == "writeobject-compose" || m == "write-compose" || m == "compose-write")
        return "compose-write";
    if (m == "low" || m == "low-grpc" || m == "low-write" || m == "grpc-write")
        return "low-write";
    if (m == "low-bidi" || m == "bidi" || m == "bidi-write")
        return "low-bidi";
    if (m == "readobject" || m == "read-object" || m == "download" || m == "read")
        return "read";
    if (m == "parallel-read" || m == "parallel-download" || m == "range-read")
        return "parallel-read";
    if (m == "xml-read" || m == "http-read" || m == "xml-download" || m == "http-download" || m == "get")
        return "xml-read";
    if (m == "xml-parallel-read" || m == "parallel-xml-read" || m == "http-parallel-read" || m == "parallel-http-read")
        return "xml-parallel-read";
    if (m == "low-read" || m == "grpc-read" || m == "low-grpc-read")
        return "low-read";
    return m;
}

bool is_read_method(std::string const & method)
{
    return method == "read" || method == "parallel-read" || method == "xml-read" || method == "xml-parallel-read" || method == "low-read";
}

std::size_t range_part_count(std::uint64_t size, std::uint64_t chunk_size)
{
    return static_cast<std::size_t>((size + chunk_size - 1) / chunk_size);
}

std::string make_pattern(std::uint64_t size, std::uint64_t offset)
{
    std::string out;
    out.resize(static_cast<std::size_t>(size));
    for (std::uint64_t i = 0; i != size; ++i)
        out[static_cast<std::size_t>(i)] = static_cast<char>('A' + ((offset + i) % 26));
    return out;
}

void usage(char const * argv0)
{
    std::cerr
        << "Usage: " << argv0 << " --bucket BUCKET [options]\n\n"
        << "Methods:\n"
        << "  insert             high-level Client::InsertObject, one final object\n"
        << "  write              high-level Client::WriteObject, one final object\n"
        << "  compose-insert     temp InsertObject parts, then ComposeObject\n"
        << "  compose-write      temp WriteObject parts, then ComposeObject\n"
        << "  multipart          GCS XML API multipart upload\n"
        << "  low-write          raw google.storage.v2.Storage.WriteObject gRPC\n"
        << "  low-bidi           raw google.storage.v2.Storage.BidiWriteObject gRPC\n"
        << "  read               high-level Client::ReadObject range\n"
        << "  parallel-read      concurrent high-level Client::ReadObject ranges\n"
        << "  xml-read           GCS XML API GET range\n"
        << "  xml-parallel-read  concurrent GCS XML API GET ranges\n"
        << "  low-read           raw google.storage.v2.Storage.ReadObject gRPC\n\n"
        << "Options:\n"
        << "  --api grpc|http              high-level transport, default grpc\n"
        << "  --endpoint public|direct|URI default public; XML accepts directpath-pa.googleapis.com:443\n"
        << "  --object NAME                default gcs-upload-bench/object; read methods use exact name\n"
        << "  --size SIZE                  upload size or requested read bytes, default 64MiB\n"
        << "  --chunk SIZE                 upload chunk, read buffer, or parallel read range, default 16MiB\n"
        << "  --low-message-size SIZE      default 2MiB\n"
        << "  --concurrency N             default 4\n"
        << "  --channels N                high-level gRPC channel count, default 1\n"
        << "  --iterations N              default 1\n"
        << "  --overwrite                 omit IfGenerationMatch(0)\n"
        << "  --no-iteration-suffix       write upload results to --object exactly\n"
        << "  --no-cleanup                keep temporary compose parts\n"
        << "  --json                      emit JSON lines\n"
        << "  --quick-exit                flush output and exit without global destructors\n";
}


Config parse_args(int argc, char ** argv)
{
    Config cfg;
    for (int i = 1; i < argc; ++i)
    {
        std::string a = argv[i];
        auto need = [&](std::string const & name) -> std::string {
            if (i + 1 >= argc)
                throw std::invalid_argument("missing value for " + name);
            return argv[++i];
        };
        if (a == "--bucket")
            cfg.bucket = need(a);
        else if (a == "--object")
            cfg.object = need(a);
        else if (a == "--method")
            cfg.method = method_alias(need(a));
        else if (a == "--api")
            cfg.api = lower(need(a));
        else if (a == "--endpoint")
            cfg.endpoint = need(a);
        else if (a == "--size")
            cfg.size = parse_size(need(a));
        else if (a == "--chunk")
            cfg.chunk_size = parse_size(need(a));
        else if (a == "--low-message-size")
            cfg.low_level_message_size = parse_size(need(a));
        else if (a == "--concurrency")
            cfg.concurrency = std::stoi(need(a));
        else if (a == "--channels")
            cfg.channels = std::stoi(need(a));
        else if (a == "--iterations")
            cfg.iterations = std::stoi(need(a));
        else if (a == "--overwrite")
            cfg.overwrite = true;
        else if (a == "--no-iteration-suffix")
            cfg.iteration_suffix = false;
        else if (a == "--no-cleanup")
            cfg.cleanup = false;
        else if (a == "--json")
            cfg.json = true;
        else if (a == "--quick-exit")
            cfg.quick_exit = true;
        else if (a == "--help" || a == "-h")
        {
            usage(argv[0]);
            std::exit(0);
        }
        else
            throw std::invalid_argument("unknown argument: " + a);
    }

    if (cfg.bucket.empty())
        throw std::invalid_argument("--bucket is required");
    if (cfg.size == 0)
        throw std::invalid_argument("--size must be positive");
    if (cfg.chunk_size == 0)
        throw std::invalid_argument("--chunk must be positive");
    if (cfg.low_level_message_size == 0)
        throw std::invalid_argument("--low-message-size must be positive");
    if ((cfg.method == "low-write" || cfg.method == "low-bidi") && cfg.low_level_message_size > static_cast<std::uint64_t>(storage_v2::ServiceConstants::MAX_WRITE_CHUNK_BYTES))
        throw std::invalid_argument("--low-message-size must be <= 2MiB for low-level writes");
    if (cfg.concurrency <= 0)
        throw std::invalid_argument("--concurrency must be positive");
    if (cfg.iterations <= 0)
        throw std::invalid_argument("--iterations must be positive");
    if (cfg.channels <= 0)
        throw std::invalid_argument("--channels must be positive");
    if (cfg.api != "grpc" && cfg.api != "http")
        throw std::invalid_argument("--api must be grpc or http");
    return cfg;
}

gcs::Client make_high_client(Config const & cfg)
{
    gc::Options options;
    if (cfg.api == "grpc")
    {
        options.set<gc::EndpointOption>(normalize_endpoint(cfg.endpoint, false));
        options.set<gc::GrpcNumChannelsOption>(cfg.channels);
        options.set<gcs::UploadBufferSizeOption>(static_cast<std::size_t>(std::min<std::uint64_t>(cfg.chunk_size, 64ULL * 1024 * 1024)));
        return gcs::MakeGrpcClient(std::move(options));
    }

    auto endpoint = lower(cfg.endpoint);
    if (endpoint != "public" && endpoint != "non-direct" && endpoint != "nondirect" && endpoint != "storage.googleapis.com")
        throw std::invalid_argument("direct endpoints require --api grpc");
    return gcs::Client(std::move(options));
}

std::unique_ptr<storage_v2::Storage::Stub> make_low_stub(Config const & cfg)
{
    auto endpoint = normalize_endpoint(cfg.endpoint, true);
    grpc::ChannelArguments args;
    auto channel = grpc::CreateCustomChannel(endpoint, grpc::GoogleDefaultCredentials(), args);
    return storage_v2::Storage::NewStub(channel);
}

void check_status(gc::Status const & status, std::string const & what)
{
    if (!status.ok())
        throw std::runtime_error(what + " failed: " + status.message());
}

template <typename T>
T unwrap(gc::StatusOr<T> value, std::string const & what)
{
    if (!value)
        throw std::runtime_error(what + " failed: " + value.status().message());
    return std::move(*value);
}

struct CurlGlobal
{
    CurlGlobal()
    {
        OPENSSL_init_ssl(OPENSSL_INIT_LOAD_CONFIG, nullptr);
        default_provider = OSSL_PROVIDER_load(nullptr, "default");
        curl_global_init(CURL_GLOBAL_DEFAULT);
    }
    ~CurlGlobal()
    {
        curl_global_cleanup();
        if (default_provider != nullptr)
            OSSL_PROVIDER_unload(default_provider);
    }
    OSSL_PROVIDER * default_provider = nullptr;
};

void ensure_curl_global()
{
    static CurlGlobal global;
    (void)global;
}

struct CurlHandle
{
    CURL * handle;
    CurlHandle() : handle(curl_easy_init())
    {
        if (handle == nullptr)
            throw std::runtime_error("curl_easy_init failed");
    }
    ~CurlHandle() { curl_easy_cleanup(handle); }
};

struct CurlHeaders
{
    curl_slist * list = nullptr;
    ~CurlHeaders() { curl_slist_free_all(list); }
    void append(std::string const & value)
    {
        auto * next = curl_slist_append(list, value.c_str());
        if (next == nullptr)
            throw std::runtime_error("curl_slist_append failed");
        list = next;
    }
};

struct HttpResponse
{
    long status = 0;
    std::string body;
    std::string etag;
};

struct XmlMultipartPart
{
    int number = 0;
    std::string etag;
};

std::string trim(std::string value)
{
    auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
        return {};
    auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

std::size_t curl_body_callback(char * ptr, std::size_t size, std::size_t nmemb, void * userdata)
{
    auto total = size * nmemb;
    auto * out = static_cast<std::string *>(userdata);
    out->append(ptr, total);
    return total;
}

struct CurlDownloadSink
{
    std::uint64_t bytes = 0;
};

std::size_t curl_discard_callback(char *, std::size_t size, std::size_t nmemb, void * userdata)
{
    auto total = size * nmemb;
    static_cast<CurlDownloadSink *>(userdata)->bytes += total;
    return total;
}

std::size_t curl_header_callback(char * ptr, std::size_t size, std::size_t nmemb, void * userdata)
{
    auto total = size * nmemb;
    std::string line(ptr, total);
    auto colon = line.find(':');
    if (colon == std::string::npos)
        return total;
    auto name = lower(line.substr(0, colon));
    if (name == "etag")
        static_cast<HttpResponse *>(userdata)->etag = trim(line.substr(colon + 1));
    return total;
}

std::string url_encode_component(std::string const & value)
{
    ensure_curl_global();
    auto * escaped = curl_easy_escape(nullptr, value.data(), static_cast<int>(value.size()));
    if (escaped == nullptr)
        throw std::runtime_error("curl_easy_escape failed");
    std::string out(escaped);
    curl_free(escaped);
    return out;
}

std::string url_encode_object_path(std::string const & value)
{
    std::string out;
    std::size_t start = 0;
    while (start <= value.size())
    {
        auto slash = value.find('/', start);
        auto end = slash == std::string::npos ? value.size() : slash;
        out += url_encode_component(value.substr(start, end - start));
        if (slash == std::string::npos)
            break;
        out += '/';
        start = slash + 1;
    }
    return out;
}

bool is_xml_directpath_pa_endpoint(std::string const & endpoint)
{
    auto v = lower(endpoint);
    if (v.rfind("https://", 0) == 0)
        v = v.substr(8);
    if (v.rfind("http://", 0) == 0)
        v = v.substr(7);
    return v == "directpath-pa" || v == "directpath-pa.googleapis.com" || v == "directpath-pa.googleapis.com:443";
}

std::string xml_endpoint(Config const & cfg)
{
    auto endpoint = lower(cfg.endpoint);
    if (endpoint == "public" || endpoint == "non-direct" || endpoint == "nondirect" || endpoint == "storage.googleapis.com" || is_xml_directpath_pa_endpoint(cfg.endpoint))
        return "https://storage.googleapis.com";
    if (endpoint == "direct" || endpoint == "directpath" || endpoint == "direct-connect" || endpoint == "directconnect" || endpoint == "c2p" || endpoint == "google-c2p")
        throw std::invalid_argument("XML multipart upload does not support google-c2p DirectPath aliases");
    if (endpoint.rfind("http://", 0) == 0 || endpoint.rfind("https://", 0) == 0)
        return cfg.endpoint;
    return "https://" + cfg.endpoint;
}

std::string xml_result_endpoint(Config const & cfg)
{
    if (is_xml_directpath_pa_endpoint(cfg.endpoint))
        return "https://storage.googleapis.com via directpath-pa.googleapis.com:443";
    return xml_endpoint(cfg);
}

std::string xml_connect_to(Config const & cfg)
{
    if (is_xml_directpath_pa_endpoint(cfg.endpoint))
        return "storage.googleapis.com:443:directpath-pa.googleapis.com:443";
    return {};
}

std::string xml_object_url(Config const & cfg, std::string const & object, std::string const & query)
{
    return xml_endpoint(cfg) + "/" + url_encode_component(cfg.bucket) + "/" + url_encode_object_path(object) + query;
}

std::string get_access_token()
{
    auto env = std::getenv("GCS_UPLOAD_BENCH_ACCESS_TOKEN");
    if (env != nullptr && *env != '\0')
        return env;
    auto credentials = gc::MakeGoogleDefaultCredentials();
    auto generator = gc::oauth2::MakeAccessTokenGenerator(*credentials);
    auto token = generator->GetToken();
    if (!token)
        throw std::runtime_error("access token failed: " + token.status().message());
    return token->token;
}

std::string curl_ca_info_path()
{
    for (auto const * name : {"CURL_CA_BUNDLE", "SSL_CERT_FILE"})
    {
        auto value = std::getenv(name);
        if (value != nullptr && *value != '\0')
            return value;
    }
    for (auto const * path : {"/etc/ssl/certs/ca-certificates.crt", "/etc/ssl/cert.pem", "/opt/homebrew/etc/ca-certificates/cert.pem"})
    {
        if (std::ifstream(path).good())
            return path;
    }
    return {};
}

HttpResponse xml_request(std::string const & method, std::string const & url, std::string const & token, std::string const & body, std::vector<std::string> const & extra_headers, std::string const & connect_to)
{
    ensure_curl_global();
    CurlHandle curl;
    char error_buffer[CURL_ERROR_SIZE] = {};
    HttpResponse response;
    CurlHeaders headers;
    CurlHeaders connect_to_list;
    headers.append("Authorization: Bearer " + token);
    headers.append("Accept: application/xml");
    for (auto const & h : extra_headers)
        headers.append(h);
    if (!connect_to.empty())
    {
        connect_to_list.append(connect_to);
        curl_easy_setopt(curl.handle, CURLOPT_CONNECT_TO, connect_to_list.list);
    }

    curl_easy_setopt(curl.handle, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl.handle, CURLOPT_HTTPHEADER, headers.list);
    curl_easy_setopt(curl.handle, CURLOPT_WRITEFUNCTION, curl_body_callback);
    curl_easy_setopt(curl.handle, CURLOPT_WRITEDATA, &response.body);
    curl_easy_setopt(curl.handle, CURLOPT_HEADERFUNCTION, curl_header_callback);
    curl_easy_setopt(curl.handle, CURLOPT_HEADERDATA, &response);
    curl_easy_setopt(curl.handle, CURLOPT_ERRORBUFFER, error_buffer);
    curl_easy_setopt(curl.handle, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.handle, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(curl.handle, CURLOPT_USERAGENT, "gcs-upload-bench/1.0");
    if (std::getenv("GCS_UPLOAD_BENCH_CURL_VERBOSE") != nullptr)
        curl_easy_setopt(curl.handle, CURLOPT_VERBOSE, 1L);
    auto ca_info = curl_ca_info_path();
    if (!ca_info.empty())
        curl_easy_setopt(curl.handle, CURLOPT_CAINFO, ca_info.c_str());

    if (method == "POST")
    {
        curl_easy_setopt(curl.handle, CURLOPT_POST, 1L);
        curl_easy_setopt(curl.handle, CURLOPT_POSTFIELDS, body.data());
        curl_easy_setopt(curl.handle, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(body.size()));
    }
    else if (method == "PUT")
    {
        curl_easy_setopt(curl.handle, CURLOPT_CUSTOMREQUEST, "PUT");
        curl_easy_setopt(curl.handle, CURLOPT_POSTFIELDS, body.data());
        curl_easy_setopt(curl.handle, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(body.size()));
    }
    else if (method == "DELETE")
    {
        curl_easy_setopt(curl.handle, CURLOPT_CUSTOMREQUEST, "DELETE");
    }
    else
    {
        curl_easy_setopt(curl.handle, CURLOPT_CUSTOMREQUEST, method.c_str());
    }

    auto rc = curl_easy_perform(curl.handle);
    if (rc != CURLE_OK)
        throw std::runtime_error("curl " + method + " failed: " + std::string(error_buffer[0] == '\0' ? curl_easy_strerror(rc) : error_buffer));
    curl_easy_getinfo(curl.handle, CURLINFO_RESPONSE_CODE, &response.status);
    if (response.status < 200 || response.status >= 300)
        throw std::runtime_error("XML API " + method + " failed with HTTP " + std::to_string(response.status) + ": " + response.body);
    return response;
}

std::string extract_xml_tag(std::string const & body, std::string const & tag)
{
    auto open = "<" + tag + ">";
    auto close = "</" + tag + ">";
    auto start = body.find(open);
    if (start == std::string::npos)
        throw std::runtime_error("missing XML tag " + tag + ": " + body);
    start += open.size();
    auto end = body.find(close, start);
    if (end == std::string::npos)
        throw std::runtime_error("unterminated XML tag " + tag + ": " + body);
    return body.substr(start, end - start);
}

std::string initiate_xml_multipart(Config const & cfg, std::string const & token, std::string const & object)
{
    auto response = xml_request("POST", xml_object_url(cfg, object, "?uploads"), token, {}, {"Content-Type:"}, xml_connect_to(cfg));
    return extract_xml_tag(response.body, "UploadId");
}

XmlMultipartPart upload_xml_part(Config const & cfg, std::string const & token, std::string const & object, std::string const & upload_id, std::size_t part)
{
    auto offset = static_cast<std::uint64_t>(part) * cfg.chunk_size;
    auto n = std::min<std::uint64_t>(cfg.chunk_size, cfg.size - offset);
    auto data = make_pattern(n, offset);
    auto query = "?partNumber=" + std::to_string(part + 1) + "&uploadId=" + url_encode_component(upload_id);
    auto response = xml_request("PUT", xml_object_url(cfg, object, query), token, data, {"Content-Type: application/octet-stream"}, xml_connect_to(cfg));
    if (response.etag.empty())
        throw std::runtime_error("XML multipart part upload did not return ETag");
    return {static_cast<int>(part + 1), response.etag};
}

void abort_xml_multipart(Config const & cfg, std::string const & token, std::string const & object, std::string const & upload_id)
{
    try
    {
        auto query = "?uploadId=" + url_encode_component(upload_id);
        (void)xml_request("DELETE", xml_object_url(cfg, object, query), token, {}, {}, xml_connect_to(cfg));
    }
    catch (...)
    {
    }
}

std::string complete_xml_body(std::vector<XmlMultipartPart> const & parts)
{
    std::ostringstream os;
    os << "<CompleteMultipartUpload>";
    for (auto const & part : parts)
        os << "<Part><PartNumber>" << part.number << "</PartNumber><ETag>" << part.etag << "</ETag></Part>";
    os << "</CompleteMultipartUpload>";
    return os.str();
}

std::size_t upload_xml_multipart(Config const & cfg, std::string const & object)
{
    if (lower(cfg.api) != "http")
        throw std::invalid_argument("XML multipart upload requires --api http");
    if (cfg.size > cfg.chunk_size && cfg.chunk_size < 5ULL * 1024 * 1024)
        throw std::invalid_argument("XML multipart upload requires --chunk >= 5MiB except for single-part uploads");

    auto parts = static_cast<std::size_t>((cfg.size + cfg.chunk_size - 1) / cfg.chunk_size);
    if (parts > 10000)
        throw std::invalid_argument("XML multipart upload supports at most 10000 parts");

    auto token = get_access_token();
    auto upload_id = initiate_xml_multipart(cfg, token, object);
    std::vector<XmlMultipartPart> completed(parts);
    std::atomic<std::size_t> next{0};
    std::mutex error_mutex;
    std::exception_ptr error;

    auto worker = [&] {
        while (true)
        {
            auto part = next.fetch_add(1);
            if (part >= parts)
                break;
            try
            {
                completed[part] = upload_xml_part(cfg, token, object, upload_id, part);
            }
            catch (...)
            {
                std::lock_guard<std::mutex> lock(error_mutex);
                if (!error)
                    error = std::current_exception();
                break;
            }
        }
    };

    std::vector<std::thread> threads;
    auto thread_count = std::min<std::size_t>(static_cast<std::size_t>(cfg.concurrency), parts);
    for (std::size_t i = 0; i < thread_count; ++i)
        threads.emplace_back(worker);
    for (auto & t : threads)
        t.join();
    if (error)
    {
        abort_xml_multipart(cfg, token, object, upload_id);
        std::rethrow_exception(error);
    }

    auto query = "?uploadId=" + url_encode_component(upload_id);
    auto body = complete_xml_body(completed);
    (void)xml_request("POST", xml_object_url(cfg, object, query), token, body, {"Content-Type: application/xml"}, xml_connect_to(cfg));
    return parts;
}

void high_insert(gcs::Client & client, Config const & cfg, std::string const & object, std::uint64_t size, std::uint64_t offset)
{
    auto data = make_pattern(size, offset);
    if (cfg.overwrite)
        unwrap(client.InsertObject(cfg.bucket, object, data), "InsertObject");
    else
        unwrap(client.InsertObject(cfg.bucket, object, data, gcs::IfGenerationMatch(0)), "InsertObject");
}

void high_write(gcs::Client & client, Config const & cfg, std::string const & object, std::uint64_t size, std::uint64_t offset)
{
    gcs::ObjectWriteStream stream = cfg.overwrite
        ? client.WriteObject(cfg.bucket, object, gcs::UploadContentLength(size))
        : client.WriteObject(cfg.bucket, object, gcs::UploadContentLength(size), gcs::IfGenerationMatch(0));

    std::uint64_t written = 0;
    auto buffer_size = cfg.chunk_size;
    while (written < size)
    {
        auto n = std::min<std::uint64_t>(buffer_size, size - written);
        auto data = make_pattern(n, offset + written);
        stream.write(data.data(), static_cast<std::streamsize>(data.size()));
        if (!stream.good())
            throw std::runtime_error("WriteObject stream write failed");
        written += n;
    }
    stream.Close();
    auto metadata = stream.metadata();
    if (!metadata)
        throw std::runtime_error("WriteObject close failed: " + metadata.status().message());
}

void low_write_object(storage_v2::Storage::Stub & stub, Config const & cfg, std::string const & object)
{
    grpc::ClientContext context;
    auto bucket = bucket_resource(cfg.bucket);
    context.AddMetadata("x-goog-request-params", "bucket=" + bucket);

    storage_v2::WriteObjectResponse response;
    auto writer = stub.WriteObject(&context, &response);
    std::uint64_t offset = 0;
    bool first = true;
    while (offset < cfg.size)
    {
        auto n = std::min<std::uint64_t>(cfg.low_level_message_size, cfg.size - offset);
        auto data = make_pattern(n, offset);
        storage_v2::WriteObjectRequest request;
        if (first)
        {
            auto * spec = request.mutable_write_object_spec();
            auto * resource = spec->mutable_resource();
            resource->set_bucket(bucket);
            resource->set_name(object);
            spec->set_object_size(static_cast<std::int64_t>(cfg.size));
            if (!cfg.overwrite)
                spec->set_if_generation_match(0);
            first = false;
        }
        request.set_write_offset(static_cast<std::int64_t>(offset));
        request.mutable_checksummed_data()->set_content(std::move(data));
        offset += n;
        if (offset == cfg.size)
            request.set_finish_write(true);
        if (!writer->Write(request))
            throw std::runtime_error("low-level WriteObject stream closed while writing");
    }
    writer->WritesDone();
    auto status = writer->Finish();
    if (!status.ok())
        throw std::runtime_error("low-level WriteObject failed: " + status.error_message());
    if (!response.has_resource())
        throw std::runtime_error("low-level WriteObject did not return finalized resource");
}

void low_bidi_write_object(storage_v2::Storage::Stub & stub, Config const & cfg, std::string const & object)
{
    grpc::ClientContext context;
    auto bucket = bucket_resource(cfg.bucket);
    context.AddMetadata("x-goog-request-params", "bucket=" + bucket);

    auto stream = stub.BidiWriteObject(&context);
    std::uint64_t offset = 0;
    bool first = true;
    while (offset < cfg.size)
    {
        auto n = std::min<std::uint64_t>(cfg.low_level_message_size, cfg.size - offset);
        auto data = make_pattern(n, offset);
        storage_v2::BidiWriteObjectRequest request;
        if (first)
        {
            auto * spec = request.mutable_write_object_spec();
            auto * resource = spec->mutable_resource();
            resource->set_bucket(bucket);
            resource->set_name(object);
            spec->set_object_size(static_cast<std::int64_t>(cfg.size));
            if (!cfg.overwrite)
                spec->set_if_generation_match(0);
            first = false;
        }
        request.set_write_offset(static_cast<std::int64_t>(offset));
        request.mutable_checksummed_data()->set_content(std::move(data));
        offset += n;
        if (offset == cfg.size)
            request.set_finish_write(true);
        if (!stream->Write(request))
            throw std::runtime_error("low-level BidiWriteObject stream closed while writing");
    }
    stream->WritesDone();

    storage_v2::BidiWriteObjectResponse response;
    bool finalized = false;
    while (stream->Read(&response))
    {
        if (response.has_resource())
            finalized = true;
    }
    auto status = stream->Finish();
    if (!status.ok())
        throw std::runtime_error("low-level BidiWriteObject failed: " + status.error_message());
    if (!finalized)
        throw std::runtime_error("low-level BidiWriteObject did not return finalized resource");
}

std::uint64_t high_read_range(gcs::Client & client, Config const & cfg, std::string const & object, std::uint64_t offset, std::uint64_t size)
{
    if (size == 0)
        return 0;
    auto end = checked_read_end(offset, size);
    auto stream = client.ReadObject(cfg.bucket, object, gcs::ReadRange(checked_int64(offset, "read offset"), checked_int64(end, "read end")));
    auto buffer_size = std::min<std::uint64_t>(cfg.chunk_size, 64ULL * 1024 * 1024);
    std::vector<char> buffer(static_cast<std::size_t>(buffer_size));
    std::uint64_t bytes = 0;
    while (true)
    {
        stream.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        auto n = stream.gcount();
        if (n > 0)
            bytes += static_cast<std::uint64_t>(n);
        if (stream.eof())
            break;
        if (!stream.good())
            break;
    }
    auto status = stream.status();
    if (!status.ok())
        throw std::runtime_error("ReadObject failed: " + status.message());
    return bytes;
}

std::uint64_t high_read_object(gcs::Client & client, Config const & cfg, std::string const & object)
{
    return high_read_range(client, cfg, object, 0, cfg.size);
}

std::pair<std::uint64_t, std::size_t> high_parallel_read_object(gcs::Client & client, Config const & cfg, std::string const & object)
{
    auto parts = range_part_count(cfg.size, cfg.chunk_size);
    std::vector<std::uint64_t> completed(parts);
    std::atomic<std::size_t> next{0};
    std::mutex error_mutex;
    std::exception_ptr error;

    auto worker = [&] {
        while (true)
        {
            auto part = next.fetch_add(1);
            if (part >= parts)
                break;
            try
            {
                auto offset = static_cast<std::uint64_t>(part) * cfg.chunk_size;
                auto n = std::min<std::uint64_t>(cfg.chunk_size, cfg.size - offset);
                completed[part] = high_read_range(client, cfg, object, offset, n);
            }
            catch (...)
            {
                std::lock_guard<std::mutex> lock(error_mutex);
                if (!error)
                    error = std::current_exception();
                break;
            }
        }
    };

    std::vector<std::thread> threads;
    auto thread_count = std::min<std::size_t>(static_cast<std::size_t>(cfg.concurrency), parts);
    for (std::size_t i = 0; i < thread_count; ++i)
        threads.emplace_back(worker);
    for (auto & t : threads)
        t.join();
    if (error)
        std::rethrow_exception(error);

    std::uint64_t bytes = 0;
    for (auto n : completed)
        bytes += n;
    return {bytes, parts};
}

std::uint64_t xml_read_range(Config const & cfg, std::string const & token, std::string const & object, std::uint64_t offset, std::uint64_t size)
{
    if (size == 0)
        return 0;
    ensure_curl_global();
    CurlHandle curl;
    char error_buffer[CURL_ERROR_SIZE] = {};
    CurlDownloadSink sink;
    CurlHeaders headers;
    CurlHeaders connect_to_list;
    headers.append("Authorization: Bearer " + token);
    headers.append("Accept: application/octet-stream");
    auto connect_to = xml_connect_to(cfg);
    if (!connect_to.empty())
    {
        connect_to_list.append(connect_to);
        curl_easy_setopt(curl.handle, CURLOPT_CONNECT_TO, connect_to_list.list);
    }

    auto end = checked_read_end(offset, size);
    auto range = std::to_string(offset) + "-" + std::to_string(end - 1);
    auto url = xml_object_url(cfg, object, "");
    curl_easy_setopt(curl.handle, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl.handle, CURLOPT_HTTPHEADER, headers.list);
    curl_easy_setopt(curl.handle, CURLOPT_RANGE, range.c_str());
    curl_easy_setopt(curl.handle, CURLOPT_WRITEFUNCTION, curl_discard_callback);
    curl_easy_setopt(curl.handle, CURLOPT_WRITEDATA, &sink);
    curl_easy_setopt(curl.handle, CURLOPT_ERRORBUFFER, error_buffer);
    curl_easy_setopt(curl.handle, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.handle, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(curl.handle, CURLOPT_USERAGENT, "gcs-upload-bench/1.0");
    if (std::getenv("GCS_UPLOAD_BENCH_CURL_VERBOSE") != nullptr)
        curl_easy_setopt(curl.handle, CURLOPT_VERBOSE, 1L);
    auto ca_info = curl_ca_info_path();
    if (!ca_info.empty())
        curl_easy_setopt(curl.handle, CURLOPT_CAINFO, ca_info.c_str());

    auto rc = curl_easy_perform(curl.handle);
    if (rc != CURLE_OK)
        throw std::runtime_error("curl GET failed: " + std::string(error_buffer[0] == '\0' ? curl_easy_strerror(rc) : error_buffer));
    long status = 0;
    curl_easy_getinfo(curl.handle, CURLINFO_RESPONSE_CODE, &status);
    if (status != 200 && status != 206)
        throw std::runtime_error("XML API GET failed with HTTP " + std::to_string(status));
    return sink.bytes;
}

std::uint64_t xml_read_object(Config const & cfg, std::string const & object)
{
    if (lower(cfg.api) != "http")
        throw std::invalid_argument("XML read requires --api http");
    auto token = get_access_token();
    return xml_read_range(cfg, token, object, 0, cfg.size);
}

std::pair<std::uint64_t, std::size_t> xml_parallel_read_object(Config const & cfg, std::string const & object)
{
    if (lower(cfg.api) != "http")
        throw std::invalid_argument("XML parallel read requires --api http");
    auto token = get_access_token();
    auto parts = range_part_count(cfg.size, cfg.chunk_size);
    std::vector<std::uint64_t> completed(parts);
    std::atomic<std::size_t> next{0};
    std::mutex error_mutex;
    std::exception_ptr error;

    auto worker = [&] {
        while (true)
        {
            auto part = next.fetch_add(1);
            if (part >= parts)
                break;
            try
            {
                auto offset = static_cast<std::uint64_t>(part) * cfg.chunk_size;
                auto n = std::min<std::uint64_t>(cfg.chunk_size, cfg.size - offset);
                completed[part] = xml_read_range(cfg, token, object, offset, n);
            }
            catch (...)
            {
                std::lock_guard<std::mutex> lock(error_mutex);
                if (!error)
                    error = std::current_exception();
                break;
            }
        }
    };

    std::vector<std::thread> threads;
    auto thread_count = std::min<std::size_t>(static_cast<std::size_t>(cfg.concurrency), parts);
    for (std::size_t i = 0; i < thread_count; ++i)
        threads.emplace_back(worker);
    for (auto & t : threads)
        t.join();
    if (error)
        std::rethrow_exception(error);

    std::uint64_t bytes = 0;
    for (auto n : completed)
        bytes += n;
    return {bytes, parts};
}

std::uint64_t low_read_object(storage_v2::Storage::Stub & stub, Config const & cfg, std::string const & object)
{
    grpc::ClientContext context;
    auto bucket = bucket_resource(cfg.bucket);
    context.AddMetadata("x-goog-request-params", "bucket=" + bucket);

    storage_v2::ReadObjectRequest request;
    request.set_bucket(bucket);
    request.set_object(object);
    request.set_read_limit(checked_int64(cfg.size, "read limit"));

    auto reader = stub.ReadObject(&context, request);
    std::uint64_t bytes = 0;
    storage_v2::ReadObjectResponse response;
    while (reader->Read(&response))
    {
        if (response.has_checksummed_data())
            bytes += response.checksummed_data().content().size();
    }
    auto status = reader->Finish();
    if (!status.ok())
        throw std::runtime_error("low-level ReadObject failed: " + status.error_message());
    return bytes;
}

std::string temp_name(std::string const & object, int iteration, std::size_t part)
{
    return object + ".tmp/iter-" + std::to_string(iteration) + "/part-" + std::to_string(part);
}

void compose_once(gcs::Client & client, Config const & cfg, std::vector<std::string> const & sources, std::string const & destination)
{
    std::vector<gcs::ComposeSourceObject> compose_sources;
    compose_sources.reserve(sources.size());
    for (auto const & source : sources)
        compose_sources.push_back(gcs::ComposeSourceObject{source, {}, {}});

    if (cfg.overwrite)
        unwrap(client.ComposeObject(cfg.bucket, compose_sources, destination), "ComposeObject");
    else
        unwrap(client.ComposeObject(cfg.bucket, compose_sources, destination, gcs::IfGenerationMatch(0)), "ComposeObject");
}

std::size_t compose_tree(gcs::Client & client, Config const & cfg, std::vector<std::string> sources, std::string const & final_object, int iteration)
{
    std::size_t compose_calls = 0;
    std::vector<std::string> cleanup = sources;
    int level = 0;
    while (sources.size() > 32)
    {
        std::vector<std::string> next;
        for (std::size_t i = 0; i < sources.size(); i += 32)
        {
            auto end = std::min<std::size_t>(i + 32, sources.size());
            std::vector<std::string> group(sources.begin() + static_cast<std::ptrdiff_t>(i), sources.begin() + static_cast<std::ptrdiff_t>(end));
            auto intermediate = final_object + ".tmp/iter-" + std::to_string(iteration) + "/compose-l" + std::to_string(level) + "-" + std::to_string(i / 32);
            compose_once(client, cfg, group, intermediate);
            ++compose_calls;
            next.push_back(intermediate);
            cleanup.push_back(intermediate);
        }
        sources = std::move(next);
        ++level;
    }
    compose_once(client, cfg, sources, final_object);
    ++compose_calls;

    if (cfg.cleanup)
    {
        for (auto const & object : cleanup)
            check_status(client.DeleteObject(cfg.bucket, object), "DeleteObject(" + object + ")");
    }
    return compose_calls;
}

std::pair<std::size_t, std::size_t> upload_parts_and_compose(gcs::Client & client, Config const & cfg, std::string const & object, int iteration, bool use_write)
{
    std::size_t parts = static_cast<std::size_t>((cfg.size + cfg.chunk_size - 1) / cfg.chunk_size);
    std::vector<std::string> part_names(parts);
    std::atomic<std::size_t> next{0};
    std::mutex error_mutex;
    std::exception_ptr error;

    auto worker = [&] {
        while (true)
        {
            auto part = next.fetch_add(1);
            if (part >= parts)
                break;
            try
            {
                auto offset = static_cast<std::uint64_t>(part) * cfg.chunk_size;
                auto n = std::min<std::uint64_t>(cfg.chunk_size, cfg.size - offset);
                auto name = temp_name(object, iteration, part);
                part_names[part] = name;
                if (use_write)
                    high_write(client, cfg, name, n, offset);
                else
                    high_insert(client, cfg, name, n, offset);
            }
            catch (...)
            {
                std::lock_guard<std::mutex> lock(error_mutex);
                if (!error)
                    error = std::current_exception();
                break;
            }
        }
    };

    std::vector<std::thread> threads;
    auto thread_count = std::min<std::size_t>(static_cast<std::size_t>(cfg.concurrency), parts);
    for (std::size_t i = 0; i < thread_count; ++i)
        threads.emplace_back(worker);
    for (auto & t : threads)
        t.join();
    if (error)
        std::rethrow_exception(error);

    auto compose_calls = compose_tree(client, cfg, part_names, object, iteration);
    return {parts, compose_calls};
}

RunResult run_once(Config const & cfg, int iteration)
{
    RunResult result;
    result.iteration = iteration;
    result.method = cfg.method;
    result.api = cfg.api;
    result.endpoint = normalize_endpoint(cfg.endpoint, cfg.method.rfind("low-", 0) == 0);
    result.bytes = cfg.size;
    result.chunk_size = cfg.chunk_size;
    result.concurrency = cfg.concurrency;
    result.object = is_read_method(cfg.method) ? cfg.object : (cfg.iteration_suffix ? cfg.object + ".iter-" + std::to_string(iteration) : cfg.object);

    auto start = std::chrono::steady_clock::now();
    if (cfg.method == "low-read")
    {
        auto stub = make_low_stub(cfg);
        result.bytes = low_read_object(*stub, cfg, result.object);
        result.parts = 1;
    }
    else if (cfg.method == "read")
    {
        auto client = make_high_client(cfg);
        result.bytes = high_read_object(client, cfg, result.object);
        result.parts = 1;
    }
    else if (cfg.method == "parallel-read")
    {
        auto client = make_high_client(cfg);
        auto [bytes, parts] = high_parallel_read_object(client, cfg, result.object);
        result.bytes = bytes;
        result.parts = parts;
    }
    else if (cfg.method == "xml-read")
    {
        result.endpoint = xml_result_endpoint(cfg);
        result.bytes = xml_read_object(cfg, result.object);
        result.parts = 1;
    }
    else if (cfg.method == "xml-parallel-read")
    {
        result.endpoint = xml_result_endpoint(cfg);
        auto [bytes, parts] = xml_parallel_read_object(cfg, result.object);
        result.bytes = bytes;
        result.parts = parts;
    }
    else if (cfg.method == "low-write" || cfg.method == "low-bidi")
    {
        auto stub = make_low_stub(cfg);
        if (cfg.method == "low-write")
            low_write_object(*stub, cfg, result.object);
        else
            low_bidi_write_object(*stub, cfg, result.object);
        result.parts = 1;
    }
    else if (cfg.method == "multipart")
    {
        result.endpoint = xml_result_endpoint(cfg);
        result.parts = upload_xml_multipart(cfg, result.object);
    }
    else
    {
        auto client = make_high_client(cfg);
        if (cfg.method == "insert")
        {
            high_insert(client, cfg, result.object, cfg.size, 0);
            result.parts = 1;
        }
        else if (cfg.method == "write")
        {
            high_write(client, cfg, result.object, cfg.size, 0);
            result.parts = 1;
        }
        else if (cfg.method == "compose-insert")
        {
            auto [parts, compose_calls] = upload_parts_and_compose(client, cfg, result.object, iteration, false);
            result.parts = parts;
            result.compose_calls = compose_calls;
        }
        else if (cfg.method == "compose-write")
        {
            auto [parts, compose_calls] = upload_parts_and_compose(client, cfg, result.object, iteration, true);
            result.parts = parts;
            result.compose_calls = compose_calls;
        }
        else
            throw std::invalid_argument("unknown method: " + cfg.method);
    }

    auto stop = std::chrono::steady_clock::now();
    result.seconds = std::chrono::duration<double>(stop - start).count();
    result.mib_per_second = (static_cast<double>(result.bytes) / (1024.0 * 1024.0)) / result.seconds;
    return result;
}

void print_result(RunResult const & r, bool json)
{
    if (json)
    {
        std::cout << "{"
                  << "\"iteration\":" << r.iteration << ","
                  << "\"method\":\"" << r.method << "\","
                  << "\"api\":\"" << r.api << "\","
                  << "\"endpoint\":\"" << r.endpoint << "\","
                  << "\"bytes\":" << r.bytes << ","
                  << "\"chunk_size\":" << r.chunk_size << ","
                  << "\"concurrency\":" << r.concurrency << ","
                  << "\"parts\":" << r.parts << ","
                  << "\"compose_calls\":" << r.compose_calls << ","
                  << "\"seconds\":" << std::fixed << std::setprecision(6) << r.seconds << ","
                  << "\"mib_per_second\":" << std::fixed << std::setprecision(2) << r.mib_per_second << ","
                  << "\"object\":\"" << r.object << "\""
                  << "}" << std::endl;
        return;
    }

    std::cout << "iteration=" << r.iteration
              << " method=" << r.method
              << " api=" << r.api
              << " endpoint=" << r.endpoint
              << " bytes=" << r.bytes
              << " chunk=" << r.chunk_size
              << " concurrency=" << r.concurrency
              << " parts=" << r.parts
              << " compose_calls=" << r.compose_calls
              << " seconds=" << std::fixed << std::setprecision(6) << r.seconds
              << " MiB/s=" << std::fixed << std::setprecision(2) << r.mib_per_second
              << " object=" << r.object << std::endl;
}

int main(int argc, char ** argv)
{
    try
    {
        auto cfg = parse_args(argc, argv);
        for (int i = 1; i <= cfg.iterations; ++i)
            print_result(run_once(cfg, i), cfg.json);
        std::cout.flush();
        std::cerr.flush();
        if (cfg.quick_exit)
            std::_Exit(0);
        return 0;
    }
    catch (std::exception const & ex)
    {
        std::cerr << "error: " << ex.what() << "\n";
        usage(argv[0]);
        return 1;
    }
}
