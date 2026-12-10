#include "wsm/services.hpp"

#include <windows.h>

#include <atomic>
#include <cstring>
#include <thread>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "user32.lib")

namespace wsm::services {

namespace {
std::string wide_to_utf8(const wchar_t* s) {
    if (!s || !*s) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s, -1, out.data(), len, nullptr, nullptr);
    return out;
}

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

// set_host_text's request to the monitor thread; lParam owns a heap std::wstring.
constexpr UINT kSetHostText = WM_APP + 7;

// The DWORD stored under a clipboard format; nullopt when absent. The clipboard must be open.
std::optional<DWORD> clipboard_dword(UINT format) {
    if (!format || !IsClipboardFormatAvailable(format)) return std::nullopt;
    HANDLE h = GetClipboardData(format);
    if (!h || GlobalSize(h) < sizeof(DWORD)) return std::nullopt;
    const auto* p = static_cast<const DWORD*>(GlobalLock(h));
    if (!p) return std::nullopt;
    const DWORD value = *p;
    GlobalUnlock(h);
    return value;
}
} // namespace

bool clipboard_content_private(bool exclude_monitor_format_present, std::optional<DWORD> can_include_in_history,
                               std::optional<DWORD> can_upload_to_cloud) {
    return exclude_monitor_format_present || (can_include_in_history && *can_include_in_history == 0) ||
           (can_upload_to_cloud && *can_upload_to_cloud == 0);
}

// ============================================================================
// ClipboardBridge
// ============================================================================
// Windows' clipboard is open in one program at a time, and the program that just copied, Windows'
// clipboard history and clipboard managers all open it right after a change. One try lost the
// text in either direction ("can't copy-paste between Windows and WSM", issue #163): try for up
// to a second.
static bool open_clipboard_retry(HWND hwnd) {
    for (int i = 0; i < 40; ++i) {
        if (OpenClipboard(hwnd)) return true;
        Sleep(25);
    }
    return false;
}

struct ClipboardBridge::Impl {
    TextCallback on_change;
    std::atomic<bool> running{false};
    std::atomic<bool> enabled{true};
    // Clipboard sequence number right after our own write: that update is not sent back.
    std::atomic<DWORD> own_sequence{0};
    HWND hwnd = nullptr;
    std::thread thread;
    const UINT fmt_exclude = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
    const UINT fmt_history = RegisterClipboardFormatW(L"CanIncludeInClipboardHistory");
    const UINT fmt_cloud = RegisterClipboardFormatW(L"CanUploadToCloudClipboard");

    // On the monitor thread, which owns hwnd.
    void write(const std::wstring& w) {
        if (!open_clipboard_retry(hwnd)) return;
        EmptyClipboard();
        const size_t bytes = (w.size() + 1) * sizeof(wchar_t);
        HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
        void* dst = mem ? GlobalLock(mem) : nullptr;
        if (dst) {
            std::memcpy(dst, w.c_str(), bytes);
            GlobalUnlock(mem);
            if (!SetClipboardData(CF_UNICODETEXT, mem)) GlobalFree(mem);
        } else if (mem) {
            GlobalFree(mem);
        }
        CloseClipboard();
        own_sequence.store(GetClipboardSequenceNumber());
    }

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == kSetHostText) {
            auto* text = reinterpret_cast<std::wstring*>(lParam);
            if (self && self->enabled.load()) self->write(*text);
            delete text;
            return 0;
        }
        if (self && msg == WM_CLIPBOARDUPDATE) {
            if (GetClipboardSequenceNumber() == self->own_sequence.load()) return 0;   // our own write
            if (!self->enabled.load() || !self->on_change) return 0;
            if (!open_clipboard_retry(hwnd)) return 0;
            if (clipboard_content_private(IsClipboardFormatAvailable(self->fmt_exclude) != 0, clipboard_dword(self->fmt_history),
                                          clipboard_dword(self->fmt_cloud))) {
                CloseClipboard();   // a password manager's copy: stays on Windows
                return 0;
            }
            std::string text;
            bool have = false;
            if (HANDLE hData = GetClipboardData(CF_UNICODETEXT)) {
                if (auto* psz = static_cast<const wchar_t*>(GlobalLock(hData))) {
                    text = wide_to_utf8(psz);
                    have = true;
                    GlobalUnlock(hData);
                }
            }
            CloseClipboard();
            if (have) self->on_change(text);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
};

ClipboardBridge::ClipboardBridge() : impl_(std::make_unique<Impl>()) {}
ClipboardBridge::~ClipboardBridge() { stop(); }

bool ClipboardBridge::start(TextCallback on_host_clipboard_change) {
    if (impl_->running.load()) return true;
    impl_->on_change = std::move(on_host_clipboard_change);
    std::atomic<bool> ready{false};

    impl_->thread = std::thread([this, &ready]() {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = Impl::WndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"WsmClipboardMonitorClass";
        RegisterClassExW(&wc);

        impl_->hwnd = CreateWindowExW(
            0, L"WsmClipboardMonitorClass", L"WsmClip", 0,
            0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr
        );
        SetWindowLongPtrW(impl_->hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(impl_.get()));
        AddClipboardFormatListener(impl_->hwnd);
        impl_->running.store(true);
        ready.store(true);

        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        impl_->running.store(false);
        // Texts still queued after WM_QUIT: free them, never write them.
        while (PeekMessageW(&msg, impl_->hwnd, kSetHostText, kSetHostText, PM_REMOVE))
            delete reinterpret_cast<std::wstring*>(msg.lParam);
        if (impl_->hwnd) {
            RemoveClipboardFormatListener(impl_->hwnd);
            DestroyWindow(impl_->hwnd);
            impl_->hwnd = nullptr;
        }
    });

    while (!ready.load()) Sleep(1);
    return true;
}

void ClipboardBridge::stop() {
    if (!impl_->running.load()) return;
    if (impl_->hwnd) PostMessageW(impl_->hwnd, WM_QUIT, 0, 0);
    if (impl_->thread.joinable()) impl_->thread.join();
}

// The monitor thread writes it (it owns the clipboard window); the copy is freed there, or
// here when it cannot be posted.
bool ClipboardBridge::set_host_text(const std::string& utf8_text) {
    if (!impl_->enabled.load() || !impl_->running.load() || !impl_->hwnd) return false;
    auto* copy = new std::wstring(utf8_to_wide(utf8_text));
    if (!PostMessageW(impl_->hwnd, kSetHostText, 0, reinterpret_cast<LPARAM>(copy))) {
        delete copy;
        return false;
    }
    return true;
}

std::string ClipboardBridge::get_host_text() const {
    if (!open_clipboard_retry(nullptr)) return {};
    std::string res;
    HANDLE hData = GetClipboardData(CF_UNICODETEXT);
    if (hData) {
        auto* psz = static_cast<const wchar_t*>(GlobalLock(hData));
        if (psz) {
            res = wide_to_utf8(psz);
            GlobalUnlock(hData);
        }
    }
    CloseClipboard();
    return res;
}

void ClipboardBridge::set_enabled(bool on) { impl_->enabled.store(on); }
bool ClipboardBridge::enabled() const { return impl_->enabled.load(); }

} // namespace wsm::services
