#pragma once

#include <string>

#include "assets.h"
#include "surface.h"
#include <memory>
#include "include/cef_request_context_handler.h"
#include "include/cef_resource_request_handler.h"

namespace osr {

// Request and response callbacks retain the backing section even after the
// page's browser and pixel mapping have been closed.
struct Archive {
    Mapping mapping;
    std::vector<asset_detail::Asset> assets;
    static std::shared_ptr<const Archive> Open(const std::wstring& name, std::size_t bytes);
};

class Resources final : public CefResourceRequestHandler, public CefRequestContextHandler {
public:
    static CefRefPtr<Resources> Open(std::shared_ptr<const Archive> archive,
                                     const std::string& entry, std::uint64_t view, bool online);
    const std::string& url() const { return entryUrl_; }
    bool mayPrompt(const std::string& origin) const {
        return online_ && (origin == origin_ || origin == origin_ + "/");
    }

    // Both the initialization callback and browser creation run on CEF's UI thread.
    void OnRequestContextInitialized(CefRefPtr<CefRequestContext>) override { ready_ = true; }
    bool ready() const { return ready_; }

    // Route once per request context, including requests without a frame.
    CefRefPtr<CefResourceRequestHandler> GetResourceRequestHandler(
        CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefRequest> request,
        bool navigation, bool download, const CefString&, bool& disable) override;

    ReturnValue OnBeforeResourceLoad(CefRefPtr<CefBrowser> browser,
                                     CefRefPtr<CefFrame> frame,
                                     CefRefPtr<CefRequest> request,
                                     CefRefPtr<CefCallback> callback) override;
    CefRefPtr<CefResourceHandler> GetResourceHandler(CefRefPtr<CefBrowser> browser,
                                                     CefRefPtr<CefFrame> frame,
                                                     CefRefPtr<CefRequest> request) override;
    void OnProtocolExecution(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>,
                             CefRefPtr<CefRequest>, bool& allowOsExecution) override {
        allowOsExecution = false;
    }

private:
    class Response;

    Resources(std::shared_ptr<const Archive> archive, std::string origin,
              const std::string& entry, bool online);

    const std::shared_ptr<const Archive> archive_;
    const std::string origin_;
    const std::string entryUrl_;
    const bool online_;
    const std::string policy_;
    bool ready_{};

    IMPLEMENT_REFCOUNTING(Resources);
};

} // namespace osr
