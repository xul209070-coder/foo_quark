#include "cover_preview.h"

#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <memory>
#include <stdexcept>

namespace foo_quark {
namespace {

using Microsoft::WRL::ComPtr;

constexpr int preview_limit = 600;
constexpr UINT source_axis_limit = 8192;
constexpr std::uint64_t source_pixel_limit = 16ull * 1024 * 1024;
constexpr std::size_t encoded_limit = 8 * 1024 * 1024;
constexpr wchar_t preview_class[] = L"FooQuark.CoverPreview";

struct Preview {
    HWND parent;
    UINT width = 0;
    UINT height = 0;
    std::vector<std::uint8_t> pixels;
};

void require_wic(HRESULT result) {
    if (FAILED(result)) throw std::runtime_error("无法解码专辑封面。图片可能已损坏或格式不受支持。");
}

void decode(Preview& preview, const std::vector<std::uint8_t>& bytes, int limit) {
    if (bytes.empty() || bytes.size() > encoded_limit) throw std::runtime_error("没有可预览的专辑封面。");

    const auto initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (initialized != RPC_E_CHANGED_MODE) require_wic(initialized);
    struct Uninitialize {
        bool initialized;
        ~Uninitialize() { if (initialized) CoUninitialize(); }
    } uninitialize{SUCCEEDED(initialized)};

    ComPtr<IWICImagingFactory> factory;
    require_wic(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)));
    ComPtr<IWICStream> stream;
    require_wic(factory->CreateStream(&stream));
    require_wic(stream->InitializeFromMemory(const_cast<BYTE*>(bytes.data()), static_cast<DWORD>(bytes.size())));
    ComPtr<IWICBitmapDecoder> decoder;
    require_wic(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder));
    ComPtr<IWICBitmapFrameDecode> frame;
    require_wic(decoder->GetFrame(0, &frame));

    UINT width = 0;
    UINT height = 0;
    require_wic(frame->GetSize(&width, &height));
    if (!width || !height || width > source_axis_limit || height > source_axis_limit ||
        static_cast<std::uint64_t>(width) * height > source_pixel_limit) {
        throw std::runtime_error("专辑封面尺寸超出预览上限。");
    }

    const auto longest = (std::max)(width, height);
    const auto drawn = (std::min)(longest, static_cast<UINT>(limit));
    preview.width = (std::max)(1u, width * drawn / longest);
    preview.height = (std::max)(1u, height * drawn / longest);
    IWICBitmapSource* source = frame.Get();
    ComPtr<IWICBitmapScaler> scaler;
    if (drawn < longest) {
        require_wic(factory->CreateBitmapScaler(&scaler));
        require_wic(scaler->Initialize(source, preview.width, preview.height, WICBitmapInterpolationModeFant));
        source = scaler.Get();
    }

    ComPtr<IWICFormatConverter> converter;
    require_wic(factory->CreateFormatConverter(&converter));
    require_wic(converter->Initialize(source, GUID_WICPixelFormat32bppPBGRA,
        WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom));
    const UINT stride = preview.width * 4;
    preview.pixels.resize(stride * preview.height);
    require_wic(converter->CopyPixels(nullptr, stride, static_cast<UINT>(preview.pixels.size()), preview.pixels.data()));

    const auto background = GetSysColor(COLOR_WINDOW);
    for (std::size_t i = 0; i < preview.pixels.size(); i += 4) {
        const unsigned inverse_alpha = 255u - preview.pixels[i + 3];
        preview.pixels[i] += static_cast<BYTE>(GetBValue(background) * inverse_alpha / 255u);
        preview.pixels[i + 1] += static_cast<BYTE>(GetGValue(background) * inverse_alpha / 255u);
        preview.pixels[i + 2] += static_cast<BYTE>(GetRValue(background) * inverse_alpha / 255u);
        preview.pixels[i + 3] = 0;
    }
}

LRESULT CALLBACK preview_proc(HWND window, UINT message, WPARAM wp, LPARAM lp) noexcept {
    if (message == WM_NCCREATE) {
        const auto* creation = reinterpret_cast<CREATESTRUCTW*>(lp);
        auto& state = *static_cast<std::unique_ptr<Preview>*>(creation->lpCreateParams);
        SetLastError(ERROR_SUCCESS);
        if (!SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state.get())) && GetLastError()) {
            return FALSE;
        }
        state.release();
    }

    auto* preview = reinterpret_cast<Preview*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (preview && message == WM_PAINT) {
        PAINTSTRUCT painting{};
        const auto dc = BeginPaint(window, &painting);
        RECT client{};
        GetClientRect(window, &client);
        const int x = (client.right - static_cast<int>(preview->width)) / 2;
        const int y = (client.bottom - static_cast<int>(preview->height)) / 2;
        BITMAPINFO image{};
        image.bmiHeader.biSize = sizeof(image.bmiHeader);
        image.bmiHeader.biWidth = static_cast<LONG>(preview->width);
        image.bmiHeader.biHeight = -static_cast<LONG>(preview->height);
        image.bmiHeader.biPlanes = 1;
        image.bmiHeader.biBitCount = 32;
        SetDIBitsToDevice(dc, x, y, preview->width, preview->height, 0, 0, 0, preview->height,
            preview->pixels.data(), &image, DIB_RGB_COLORS);
        EndPaint(window, &painting);
        return 0;
    }
    if (message == WM_KEYDOWN && wp == VK_ESCAPE) {
        DestroyWindow(window);
        return 0;
    }
    if (preview && message == WM_NCDESTROY) {
        if (GetPropW(preview->parent, preview_class) == window) RemovePropW(preview->parent, preview_class);
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        delete preview;
    }
    return DefWindowProcW(window, message, wp, lp);
}

}  // namespace

void show_cover_preview(HWND parent, const std::vector<std::uint8_t>& bytes) {
    MONITORINFO monitor{sizeof(MONITORINFO)};
    if (!IsWindow(parent) || !GetMonitorInfoW(MonitorFromWindow(parent, MONITOR_DEFAULTTONEAREST), &monitor)) {
        throw std::runtime_error("无法定位专辑封面窗口。");
    }
    const auto bounds = monitor.rcWork;
    const int work_width = bounds.right - bounds.left;
    const int work_height = bounds.bottom - bounds.top;
    const int limit = (std::clamp)((std::min)(work_width, work_height) - 80, 1, preview_limit);
    auto preview = std::make_unique<Preview>();
    preview->parent = parent;
    decode(*preview, bytes, limit);

    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(preview_class), &module)) {
        throw std::runtime_error("无法打开专辑封面窗口。");
    }
    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.lpfnWndProc = preview_proc;
    window_class.hInstance = module;
    window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window_class.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    window_class.lpszClassName = preview_class;
    if (!RegisterClassExW(&window_class) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        throw std::runtime_error("无法注册专辑封面窗口。");
    }

    constexpr DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    constexpr DWORD extended = WS_EX_TOOLWINDOW;
    RECT size{0, 0, (std::max)(160L, static_cast<LONG>(preview->width)), static_cast<LONG>(preview->height)};
    AdjustWindowRectEx(&size, style, FALSE, extended);
    const int width = size.right - size.left;
    const int height = size.bottom - size.top;
    const auto previous = static_cast<HWND>(GetPropW(parent, preview_class));
    const auto window = CreateWindowExW(extended, preview_class, L"专辑封面", style,
        bounds.left + (work_width - width) / 2, bounds.top + (work_height - height) / 2,
        width, height, parent, nullptr, module, &preview);
    if (!window) throw std::runtime_error("无法打开专辑封面窗口。");
    if (!SetPropW(parent, preview_class, window)) {
        DestroyWindow(window);
        throw std::runtime_error("无法关联专辑封面窗口。");
    }
    if (previous) DestroyWindow(previous);
    ShowWindow(window, SW_SHOWNORMAL);
}

}  // namespace foo_quark
