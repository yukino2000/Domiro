#include "resources.h"
#include "include/cef_parser.h"

#include <utility>

namespace osr {
namespace {

using asset_detail::Asset;
using asset_detail::canonicalPath;

const Asset* Find(const std::vector<Asset>& assets, std::string_view path) {
    const auto found = std::lower_bound(assets.begin(), assets.end(), path,
        [](const Asset& asset, std::string_view key) { return asset.path < key; });
    return found != assets.end() && found->path == path ? &*found : nullptr;
}

bool AsciiEqual(std::string_view value, std::string_view lower) {
    if (value.size() != lower.size()) return false;
    for (std::size_t i = 0; i < value.size(); ++i) {
        const auto ch = value[i];
        if ((ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : ch) != lower[i]) return false;
    }
    return true;
}

const char* Mime(std::string_view path) {
    // Fixed mapping; CEF's platform MIME lookup can perform blocking I/O.
    static constexpr struct { std::string_view ext; const char* mime; } types[] = {
        {"html", "text/html"}, {"htm", "text/html"}, {"xhtml", "application/xhtml+xml"},
        {"css", "text/css"}, {"js", "text/javascript"}, {"mjs", "text/javascript"},
        {"json", "application/json"}, {"map", "application/json"}, {"webmanifest", "application/manifest+json"},
        {"wasm", "application/wasm"}, {"xml", "application/xml"}, {"pdf", "application/pdf"},
        {"txt", "text/plain"}, {"csv", "text/csv"}, {"vtt", "text/vtt"},
        {"png", "image/png"}, {"apng", "image/apng"}, {"gif", "image/gif"},
        {"jpg", "image/jpeg"}, {"jpeg", "image/jpeg"}, {"svg", "image/svg+xml"},
        {"webp", "image/webp"}, {"avif", "image/avif"}, {"ico", "image/x-icon"}, {"bmp", "image/bmp"},
        {"woff", "font/woff"}, {"woff2", "font/woff2"}, {"ttf", "font/ttf"}, {"otf", "font/otf"},
        {"mp3", "audio/mpeg"}, {"wav", "audio/wav"}, {"flac", "audio/flac"}, {"ogg", "audio/ogg"},
        {"mp4", "video/mp4"}, {"webm", "video/webm"}, {"ogv", "video/ogg"},
    };
    const auto basename = path.substr(path.find_last_of('/') + 1);
    const auto dot = basename.find_last_of('.');
    if (dot != std::string_view::npos) {
        const auto ext = basename.substr(dot + 1);
        for (const auto& type : types)
            if (AsciiEqual(ext, type.ext)) return type.mime;
    }
    return "application/octet-stream";
}

} // namespace

class Resources::Response final : public CefResourceHandler {
public:
    Response(Resources* owner, int status, bool head, const Asset* asset)
        : status_(status), head_(head), data_(asset ? asset->data : nullptr),
          size_(asset ? asset->size : 0), mime_(asset ? Mime(asset->path) : "text/plain"),
          owner_(owner) {}

    bool Open(CefRefPtr<CefRequest>, bool& handle, CefRefPtr<CefCallback>) override {
        handle = true;
        return true;
    }

    void GetResponseHeaders(CefRefPtr<CefResponse> response, int64_t& length, CefString&) override {
        response->SetStatus(status_);
        response->SetMimeType(mime_);
        response->SetHeaderByName("Cache-Control", "no-store", true);
        response->SetHeaderByName("X-Content-Type-Options", "nosniff", true);
        response->SetHeaderByName("X-DNS-Prefetch-Control", "off", true);
        response->SetHeaderByName("Content-Security-Policy", owner_->policy_, true);
        if (status_ == 405) response->SetHeaderByName("Allow", "GET, HEAD", true);
        if (head_) {
            // Preserve the GET Content-Length in the HTTP headers without
            // asking CEF to expect those bytes from this HEAD stream.
            length = -1;
            response->SetHeaderByName("Content-Length", std::to_string(size_), true);
        } else {
            length = static_cast<int64_t>(size_);
        }
    }

    bool Read(void* out, int requested, int& read, CefRefPtr<CefResourceReadCallback>) override {
        read = 0;
        if (head_ || requested <= 0 || offset_ == size_) return false;
        const auto bytes = (std::min)(size_ - offset_, static_cast<std::size_t>(requested));
        std::memcpy(out, data_ + offset_, bytes);
        offset_ += bytes;
        read = static_cast<int>(bytes);
        return true;
    }

    void Cancel() override {} // No asynchronous work.

private:
    const int status_;
    const bool head_;
    const unsigned char* const data_;
    const std::size_t size_;
    const char* const mime_;
    const CefRefPtr<Resources> owner_;
    std::size_t offset_ = 0;

    IMPLEMENT_REFCOUNTING(Response);
};

std::shared_ptr<const Archive> Archive::Open(const std::wstring& name, std::size_t bytes) {
    auto archive = std::make_shared<Archive>();
    if (bytes < asset_detail::headerBytes || !archive->mapping.open(name, bytes, false) ||
        !asset_detail::unpack(archive->mapping.data<const unsigned char>(), bytes, archive->assets))
        return nullptr;
    return archive;
}

CefRefPtr<Resources> Resources::Open(std::shared_ptr<const Archive> archive,
                                    const std::string& entry, std::uint64_t view, bool online) {
    if (!archive || !canonicalPath(entry) || !Find(archive->assets, entry)) return nullptr;
    return new Resources(std::move(archive), "https://view-" + std::to_string(view) + ".domiro.invalid", entry, online);
}

Resources::Resources(std::shared_ptr<const Archive> archive, std::string origin, const std::string& entry, bool online)
    : archive_(std::move(archive)), origin_(std::move(origin)), entryUrl_(origin_ + '/' + entry), online_(online),
      policy_("default-src 'self' data: blob:; script-src 'self' 'unsafe-inline' 'unsafe-eval' blob:; "
              "base-uri 'self'; form-action 'self'; object-src 'none'; worker-src 'none'; frame-src 'none'; "
              "style-src 'self' 'unsafe-inline' data: blob: " +
              (online ? std::string("https: http:; img-src 'self' data: blob: https: http:; "
                                   "font-src 'self' data: blob: https: http:; media-src 'self' data: blob: https: http:; "
                                   "connect-src https: http: wss: ws: data: blob:")
                      : "; connect-src " + origin_ + " data: blob:")) {}

CefRefPtr<CefResourceRequestHandler> Resources::GetResourceRequestHandler(
    CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefRequest> request,
    bool navigation, bool download, const CefString&, bool& disable) {
    // A packaged document owns the bridge. Only hand external subresources
    // to Chromium, never navigations or any view's virtual package namespace.
    disable = true;
    if (!online_ || navigation || download) return this;
    const auto url = request->GetURL();
    CefURLParts parts;
    if (!CefParseURL(url, parts)) return this;
    const auto scheme = CefString(&parts.scheme).ToString();
    if (scheme != "https" && scheme != "http" && scheme != "wss" && scheme != "ws") return this;
    auto host = CefString(&parts.host).ToString();
    while (!host.empty() && host.back() == '.') host.pop_back();
    if (host.empty() || host == "domiro.invalid" || host.ends_with(".domiro.invalid")) return this;
    disable = false;
    return nullptr;
}

Resources::ReturnValue Resources::OnBeforeResourceLoad(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>,
                                                        CefRefPtr<CefRequest> request, CefRefPtr<CefCallback>) {
    // Serve complete, unmodified assets; don't let CEF's default range handling
    // attempt to seek into the in-memory stream or rewrite its response length.
    if (!request->GetHeaderByName("Range").empty()) {
        CefRequest::HeaderMap headers;
        request->GetHeaderMap(headers);
        for (auto it = headers.begin(); it != headers.end();) {
            if (AsciiEqual(it->first.ToString(), "range")) it = headers.erase(it);
            else ++it;
        }
        request->SetHeaderMap(headers);
    }
    return RV_CONTINUE;
}

CefRefPtr<CefResourceHandler> Resources::GetResourceHandler(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>,
                                                           CefRefPtr<CefRequest> request) {
    // CEF supplies a canonical Chromium URL. Requiring the slash boundary
    // excludes ports, userinfo and lookalike hosts. No decoding or case folding.
    // The caller disabled default handling, so an unmatched origin cannot fall back.
    const auto url = request->GetURL().ToString();
    if (!url.starts_with(origin_) || url.size() <= origin_.size() || url[origin_.size()] != '/')
        return nullptr;
    auto path = std::string_view(url).substr(origin_.size() + 1);
    path = path.substr(0, path.find_first_of("?#"));
    const auto* asset = canonicalPath(path) ? Find(archive_->assets, path) : nullptr;
    const auto method = request->GetMethod().ToString();
    const bool head = method == "HEAD";
    if (!asset) return new Response(this, 404, head, nullptr);
    if (!head && method != "GET") return new Response(this, 405, false, nullptr);
    return new Response(this, 200, head, asset);
}

} // namespace osr
