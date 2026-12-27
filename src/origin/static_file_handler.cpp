#include "origin/static_file_handler.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <boost/beast/http/empty_body.hpp>
#include <boost/beast/http/file_body.hpp>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include "common/http_date.hpp"
#include "network/conditional.hpp"
#include "network/endpoint_dispatcher.hpp"
#include "network/range.hpp"
#include "origin/mime_types.hpp"
#include "origin/url_path.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

namespace cdn::origin {
namespace {

namespace fs = std::filesystem;
namespace http = network::http;
using network::Reply;
using network::Request;

/// Where a path really leads once links and Windows short names are resolved.
std::optional<fs::path> finalPath(const fs::path& path) {
#ifdef _WIN32
    // libstdc++'s canonical() does not follow junctions or expand 8.3 names.
    const std::unique_ptr<void, decltype(&CloseHandle)> handle(
        CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr),
        [](HANDLE h) { return h == INVALID_HANDLE_VALUE ? TRUE : CloseHandle(h); });
    if (handle.get() == INVALID_HANDLE_VALUE) {
        return std::nullopt;
    }
    std::wstring buffer(32'768, L'\0');
    const DWORD length = GetFinalPathNameByHandleW(
        handle.get(), buffer.data(), static_cast<DWORD>(buffer.size()), FILE_NAME_NORMALIZED);
    if (length == 0 || length >= buffer.size()) {
        return std::nullopt;
    }
    buffer.resize(length);
    return fs::path(buffer);
#else
    std::error_code error;
    auto resolved = fs::canonical(path, error);
    return error ? std::nullopt : std::optional(std::move(resolved));
#endif
}

/// Opens a file for streaming without stopping anyone from replacing it.
void openForStreaming(const fs::path& path, http::file_body::value_type& body,
                      boost::system::error_code& error) {
#ifdef _WIN32
    // Beast's own open() denies writes and deletes for as long as the file is
    // open, so one slow download would block publishing a new version.
    const HANDLE handle = CreateFileW(
        path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        error.assign(static_cast<int>(GetLastError()), boost::system::system_category());
        return;
    }
    boost::beast::file_win32 file;
    file.native_handle(handle);  // Takes ownership.
    body.reset(std::move(file), error);
#else
    body.open(path.c_str(), boost::beast::file_mode::scan, error);
#endif
}

/// True if `path` is inside `root` with no hidden component on the way.
bool isServable(const fs::path& root, const fs::path& path) {
    const auto [rootEnd, rest] = std::mismatch(root.begin(), root.end(), path.begin(), path.end());
    return rootEnd == root.end() && rest != path.end() &&
           std::none_of(rest, path.end(),
                        [](const fs::path& part) { return part.native().front() == '.'; });
}

/// Sends part of an open file.
class FileSlice final : public network::BodySource {
public:
    FileSlice(http::file_body::value_type file, std::uint64_t first, std::uint64_t length)
        : file_(std::move(file)), remaining_(length), piece_(64 * 1024) {
        boost::system::error_code error;
        file_.file().seek(first, error);
        if (error) {
            throw boost::system::system_error(error, "cannot seek in content file");
        }
    }

    boost::asio::awaitable<std::span<const char>> read() override {
        const auto wanted =
            static_cast<std::size_t>(std::min<std::uint64_t>(remaining_, piece_.size()));
        if (wanted == 0) {
            co_return std::span<const char>{};
        }
        boost::system::error_code error;
        const std::size_t size = file_.file().read(piece_.data(), wanted, error);
        if (!error && size == 0) {
            error = http::error::partial_message;  // The file has become shorter.
        }
        if (error) {
            throw boost::system::system_error(error, "reading content file");
        }
        remaining_ -= size;
        co_return std::span<const char>(piece_.data(), size);
    }

private:
    http::file_body::value_type file_;
    std::uint64_t remaining_;
    std::vector<char> piece_;
};

class StaticFileHandler {
public:
    explicit StaticFileHandler(const common::OriginConfig& config)
        : cacheControl_(config.cacheControl) {
        std::error_code error;
        const auto root = finalPath(fs::path(std::u8string(config.root.begin(), config.root.end())));
        if (!root || !fs::is_directory(*root, error)) {
            throw common::ConfigError("origin.root is not a directory: " + config.root);
        }
        root_ = *root;
    }

    [[nodiscard]] Reply handle(const Request& request) const {
        if (request.method() != http::verb::get && request.method() != http::verb::head) {
            const nlohmann::json body{{"error", "method not allowed"}};
            auto response = network::makeResponse(request, http::status::method_not_allowed,
                                                  "application/json", body.dump());
            response.set(http::field::allow, "GET, HEAD");
            return response;
        }

        const std::string_view target = request.target();
        const auto urlPath = network::pathOf(target);
        const auto parsed = toRelativePath(urlPath);
        if (const auto* error = std::get_if<PathError>(&parsed)) {
            return *error == PathError::Malformed
                       ? network::makeErrorReply(request, http::status::bad_request, "invalid path")
                       : notFound(request);
        }

        fs::path path = root_ / std::get<fs::path>(parsed);
        std::error_code error;
        if (fs::is_directory(path, error)) {
            if (!urlPath.ends_with('/')) {
                // Without the slash, relative links in the page would break.
                return redirect(request, std::string(urlPath) + "/" +
                                             std::string(target.substr(urlPath.size())));
            }
            path /= "index.html";
        } else if (urlPath.ends_with('/')) {
            return notFound(request);
        }

        const auto resolved = finalPath(path);
        if (!resolved || !isServable(root_, *resolved) || !fs::is_regular_file(*resolved, error)) {
            return notFound(request);
        }
        return serveFile(request, *resolved);
    }

private:
    [[nodiscard]] static Reply notFound(const Request& request) {
        return network::makeErrorReply(request, http::status::not_found, "not found");
    }

    [[nodiscard]] static Reply redirect(const Request& request, const std::string& location) {
        http::response<http::empty_body> response{http::status::moved_permanently,
                                                  request.version()};
        response.set(http::field::server, "cdn");
        response.set(http::field::location, location);
        response.keep_alive(request.keep_alive());
        response.prepare_payload();
        return response;
    }

    [[nodiscard]] Reply serveFile(const Request& request, const fs::path& path) const {
        http::file_body::value_type file{};
        boost::system::error_code openError;
        openForStreaming(path, file, openError);
        if (openError == boost::system::errc::no_such_file_or_directory) {
            return notFound(request);
        }
        if (openError == boost::system::errc::permission_denied) {
            return network::makeErrorReply(request, http::status::forbidden, "forbidden");
        }
        if (openError) {
            throw boost::system::system_error(openError, "cannot open content file");
        }

        const auto size = file.size();
        const auto modified = std::chrono::file_clock::to_sys(fs::last_write_time(path));
        const auto modifiedSeconds = std::chrono::floor<std::chrono::seconds>(modified);
        const auto etag = fmt::format("\"{:x}-{:x}\"", modified.time_since_epoch().count(), size);

        const auto fillHeaders = [&](auto& response) {
            response.set(http::field::server, "cdn");
            response.set(http::field::etag, etag);
            response.set(http::field::last_modified, common::formatHttpDate(modifiedSeconds));
            if (!cacheControl_.empty()) {
                response.set(http::field::cache_control, cacheControl_);
            }
            response.keep_alive(request.keep_alive());
        };

        http::response<http::empty_body> notModified{http::status::not_modified,
                                                     request.version()};
        fillHeaders(notModified);
        if (network::isNotModified(request, notModified)) {
            return notModified;
        }

        const auto describeContent = [&](auto& response) {
            fillHeaders(response);
            response.set(http::field::content_type, mimeTypeFor(path.extension().string()));
            response.set("X-Content-Type-Options", "nosniff");
            response.set(http::field::accept_ranges, "bytes");
            response.content_length(size);
        };
        if (request.method() == http::verb::head) {
            http::response<http::empty_body> response{http::status::ok, request.version()};
            describeContent(response);
            return response;
        }
        using RangeKind = network::RangeDecision::Kind;
        const auto range = network::evaluateRange(request, notModified, size);
        if (range.kind == RangeKind::Unsatisfiable) {
            return network::makeUnsatisfiableReply(request, size);
        }
        if (range.kind == RangeKind::Part) {
            network::StreamedResponse response;
            response.head.version(request.version());
            response.head.result(http::status::partial_content);
            describeContent(response.head);
            response.head.set(http::field::content_range, network::contentRange(range, size));
            response.head.content_length(range.length());
            response.body =
                std::make_unique<FileSlice>(std::move(file), range.first, range.length());
            return response;
        }
        http::response<http::file_body> response{std::piecewise_construct,
                                                 std::make_tuple(std::move(file)),
                                                 std::make_tuple(http::status::ok,
                                                                 request.version())};
        describeContent(response);
        return response;
    }

    fs::path root_;
    std::string cacheControl_;
};

}  // namespace

network::Handler makeStaticFileHandler(const common::OriginConfig& config) {
    return [handler = StaticFileHandler(config)](const Request& request,
                                                 const network::RequestContext&)
               -> boost::asio::awaitable<Reply> { co_return handler.handle(request); };
}

}  // namespace cdn::origin
