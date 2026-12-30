#include "traybackend.h"

#include <QImage>
#include <QPixmap>
#include <cstring>
#include <string>

#include <windows.h>
#include <shellapi.h>

namespace AnyKeep {
namespace {

// Own a top-level, never-shown HWND. A message-only window would miss
// TaskbarCreated broadcasts when Explorer restarts.
class WindowsTray final : public TrayBackend {
public:
    explicit WindowsTray(DesktopTrayIcon *owner) : TrayBackend(owner)
    {
        // The window procedure lives in the integration module, not the
        // executable. Register a class owned by this tray's actual module.
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(&WindowsTray::windowProc), &instance_))
            return;
        windowClass_ = L"AnyKeepNativeTrayWindow-" + std::to_wstring(reinterpret_cast<quintptr>(this));
        WNDCLASSW wc {};
        wc.hInstance = instance_;
        wc.lpfnWndProc = &WindowsTray::windowProc;
        wc.lpszClassName = windowClass_.c_str();
        classAtom_ = RegisterClassW(&wc);
        if (!classAtom_)
            return;
        taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
        window_ = CreateWindowExW(WS_EX_TOOLWINDOW, windowClass_.c_str(), L"", WS_POPUP, 0, 0, 0, 0,
                                  nullptr, nullptr, instance_, this);
    }

    ~WindowsTray() override
    {
        if (registered_) {
            auto data = notification();
            Shell_NotifyIconW(NIM_DELETE, &data);
        }
        if (icon_)
            DestroyIcon(icon_);
        if (window_)
            DestroyWindow(window_);
        if (classAtom_)
            UnregisterClassW(windowClass_.c_str(), instance_);
    }

    void show() override
    {
        shown_ = true;
        registerIcon();
    }

    bool isAvailable() const override { return registered_; }

    void setIcon(const QIcon &icon) override
    {
        const int width = GetSystemMetrics(SM_CXSMICON);
        const int height = GetSystemMetrics(SM_CYSMICON);
        QImage image = icon.pixmap(QSize(width, height)).toImage().scaled(width, height, Qt::IgnoreAspectRatio,
                                                                          Qt::SmoothTransformation)
                           .convertToFormat(QImage::Format_ARGB32_Premultiplied);
        if (image.isNull())
            return;
        BITMAPINFO bitmap {};
        bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bitmap.bmiHeader.biWidth = width;
        bitmap.bmiHeader.biHeight = -height;
        bitmap.bmiHeader.biPlanes = 1;
        bitmap.bmiHeader.biBitCount = 32;
        bitmap.bmiHeader.biCompression = BI_RGB;
        void *pixels = nullptr;
        HBITMAP color = CreateDIBSection(nullptr, &bitmap, DIB_RGB_COLORS, &pixels, nullptr, 0);
        if (!color)
            return;
        memcpy(pixels, image.constBits(), size_t(image.sizeInBytes()));
        // A zeroed monochrome AND mask is used only by older icon consumers;
        // modern Explorer uses the alpha channel in the ARGB DIB.
        const QByteArray maskData((width + 15) / 16 * 2 * height, '\0');
        HBITMAP mask = CreateBitmap(width, height, 1, 1, maskData.constData());
        ICONINFO info {};
        info.fIcon = TRUE;
        info.hbmColor = color;
        info.hbmMask = mask;
        HICON next = mask ? CreateIconIndirect(&info) : nullptr;
        DeleteObject(color);
        if (mask)
            DeleteObject(mask);
        if (!next)
            return;
        if (icon_)
            DestroyIcon(icon_);
        icon_ = next;
        update();
    }

    void setToolTip(const QString &text) override
    {
        toolTip_ = text;
        update();
    }

    void showMessage(const QString &title, const QString &message, bool error, int timeout) override
    {
        if (!registered_)
            return;
        auto data = notification();
        data.uFlags = NIF_INFO;
        copy(data.szInfoTitle, title);
        copy(data.szInfo, message);
        data.dwInfoFlags = error ? NIIF_WARNING : NIIF_INFO;
        data.uTimeout = UINT(qMax(0, timeout));
        Shell_NotifyIconW(NIM_MODIFY, &data);
    }

private:
    static constexpr UINT callbackMessage = WM_APP + 1;

    template<size_t N>
    static void copy(wchar_t (&buffer)[N], const QString &text)
    {
        const auto value = text.left(qsizetype(N - 1));
        const auto length = value.toWCharArray(buffer);
        buffer[length] = L'\0';
    }

    NOTIFYICONDATAW notification() const
    {
        NOTIFYICONDATAW data {};
        data.cbSize = sizeof(data);
        data.hWnd = window_;
        data.uID = 1;
        return data;
    }

    void registerIcon()
    {
        if (!shown_ || !window_ || registered_)
            return;
        auto data = notification();
        data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        data.uCallbackMessage = callbackMessage;
        data.hIcon = icon_;
        copy(data.szTip, toolTip_);
        registered_ = Shell_NotifyIconW(NIM_ADD, &data);
    }

    void update()
    {
        if (!registered_)
            return;
        auto data = notification();
        data.uFlags = NIF_ICON | NIF_TIP;
        data.hIcon = icon_;
        copy(data.szTip, toolTip_);
        Shell_NotifyIconW(NIM_MODIFY, &data);
    }

    static LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wp, LPARAM lp)
    {
        if (message == WM_NCCREATE) {
            const auto *create = reinterpret_cast<CREATESTRUCTW *>(lp);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        }
        auto *self = reinterpret_cast<WindowsTray *>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (self) {
            if (self->taskbarCreated_ && message == self->taskbarCreated_) {
                self->registered_ = false;
                self->suppressRelease_ = false;
                self->registerIcon();
                return 0;
            }
            if (message == callbackMessage) {
                switch (lp) {
                case WM_LBUTTONUP:
                    if (self->suppressRelease_)
                        self->suppressRelease_ = false;
                    else
                        emit self->owner_->activated(DesktopTrayIcon::Trigger);
                    break;
                case WM_LBUTTONDBLCLK:
                    self->suppressRelease_ = true;
                    emit self->owner_->activated(DesktopTrayIcon::DoubleClick);
                    break;
                case WM_RBUTTONUP: emit self->owner_->activated(DesktopTrayIcon::Context); break;
                case WM_MBUTTONUP: emit self->owner_->activated(DesktopTrayIcon::MiddleClick); break;
                case NIN_BALLOONUSERCLICK: emit self->owner_->messageClicked(); break;
                default: break;
                }
                return 0;
            }
        }
        return DefWindowProcW(window, message, wp, lp);
    }

    HINSTANCE instance_ = nullptr;
    std::wstring windowClass_;
    ATOM classAtom_ = 0;
    HWND window_ = nullptr;
    HICON icon_ = nullptr;
    UINT taskbarCreated_ = 0;
    QString toolTip_;
    bool shown_ = false;
    bool registered_ = false;
    bool suppressRelease_ = false;
};

} // namespace

std::unique_ptr<TrayBackend> createTrayBackend(DesktopTrayIcon *owner)
{
    return std::make_unique<WindowsTray>(owner);
}

} // namespace AnyKeep
