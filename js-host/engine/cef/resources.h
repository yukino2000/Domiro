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
                                     const std::string& entry, std::uint64_t view);
    const std::string& url() const { return entryUrl_; }

    // Both the initialization callback and browser creation run on CEF's UI thread.
    void OnRequestContextInitialized(CefRefPtr<CefRequestContext>) override { ready_ = true; }
    bool ready() const { return ready_; }

    CefRefPtr<CefResourceRequestHandler> GetResourceRequestHandler(
        CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefRequest>,
        bool, bool, const CefString&, bool& disable) override {
        disable = true;
        return this;
    }

    // The browser must set disable_default_handling for every request it routes
    // here, not just requests whose URL is in the snapshot.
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
              const std::string& entry);

    const std::shared_ptr<const Archive> archive_;
    const std::string origin_;
    const std::string entryUrl_;
    const std::string policy_;
    bool ready_{};

    IMPLEMENT_REFCOUNTING(Resources);
};

} // namespace osr
