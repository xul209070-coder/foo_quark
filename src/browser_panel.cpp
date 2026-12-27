#include "browser_panel.h"
#include "cue_text.h"
#include "foobox_workspace.h"
#include "import_music.h"
#include "metadata.h"
#include "external_cover.h"
#include <foobar2000/SDK/ole_interaction.h>

#include <commctrl.h>
#include <windowsx.h>
#include <uxtheme.h>
#include <algorithm>
#include <cstdint>
#include <fstream>
#include <cmath>
#include <nlohmann/json.hpp>
#include <unordered_set>

namespace foo_quark {
namespace {

constexpr GUID browser_id = {0x69ed853b,0x765f,0x405e,{0xb7,0xf6,0xc0,0x90,0x18,0xa0,0x1c,0x27}};
constexpr GUID cloud_marker = {0x06efa89a,0x7ce1,0x4e23,{0x81,0xf1,0xfb,0x94,0xff,0x8b,0xdd,0x20}};
constexpr GUID legacy_marker = {0xe630bcbf,0xf19c,0x45d0,{0x89,0xc4,0xd5,0x54,0x2d,0x3a,0x31,0xd0}};
constexpr GUID accounts_command = {0xfa18d1b2,0x35de,0x4eef,{0xb2,0x06,0x87,0x05,0x86,0x30,0x08,0x16}};
constexpr wchar_t browser_class[] = L"FooQuarkBrowserPanel";
constexpr UINT_PTR list_subclass = 1;
constexpr UINT_PTR header_subclass = 2;
// The SDK's Windows target predates this per-monitor DPI message declaration.
constexpr UINT dpi_changed_after_parent = 0x02e3;
enum Control { up = 10, refresh_dir, account, breadcrumb, directory_list, status };
enum Action { add_current = 100, play_current, refresh_menu, select_all, deselect, open_folder, retry_import, target_first = 1000 };

std::wstring wide(std::string_view value) {
    if (value.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0);
    if (!size) return L"�";
    std::wstring result(size, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), result.data(), size);
    return result;
}

COLORREF blend(COLORREF from, COLORREF to, unsigned percent) {
    const auto mix = [percent](int a, int b) { return (a * (100 - percent) + b * percent) / 100; };
    return RGB(mix(GetRValue(from), GetRValue(to)), mix(GetGValue(from), GetGValue(to)),
        mix(GetBValue(from), GetBValue(to)));
}

double luminance(COLORREF color) {
    const auto linear = [](double value) { return value <= 0.04045 ? value / 12.92 :
        std::pow((value + 0.055) / 1.055, 2.4); };
    return 0.2126 * linear(GetRValue(color) / 255.0) + 0.7152 * linear(GetGValue(color) / 255.0) +
        0.0722 * linear(GetBValue(color) / 255.0);
}

COLORREF readable(COLORREF text, COLORREF background) {
    const auto a = luminance(text), b = luminance(background);
    if (((std::max)(a, b) + 0.05) / ((std::min)(a, b) + 0.05) >= 4.5) return text;
    return b > 0.179 ? RGB(0,0,0) : RGB(255,255,255);
}

int window_dpi(HWND window) {
    using DpiForWindow = UINT (WINAPI*)(HWND);
    static const auto get_dpi = reinterpret_cast<DpiForWindow>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
    const auto dpi = get_dpi ? get_dpi(window) : 0;
    return dpi ? static_cast<int>(dpi) : 96;
}

bool accepts(playlist_manager_v5& manager, t_size index) {
    if (index >= manager.get_playlist_count() || manager.playlist_have_property(index, legacy_marker)) return false;
    library::Id id = 0;
    if (manager.playlist_get_property_int(index, cloud_marker, id) && id <= 0) return false;
    return (manager.playlist_lock_get_filter_mask(index) & playlist_lock::filter_add) == 0;
}

bool usable(const quark::File& file) {
    return !file.folder && file.size && file.size <= INT64_MAX && file.modified <= INT64_MAX &&
        library::is_music_filename(file.name);
}

bool drag_ready(const library::Source& source) {
    return !cue::is_cue_filename(source.path.name) ||
        music_library().cue_text(source.path.account, source.path.fid).has_value();
}

metadb_handle_list cloud_handles(const std::vector<library::Source>& sources) {
    metadb_handle_list result;
    for (const auto& source : sources) {
        metadb_handle_ptr handle;
        const auto uri = media_uri(source);
        std::vector<std::uint32_t> subsongs{0};
        if (cue::is_cue_filename(source.path.name)) {
            subsongs.clear();
            const auto text = music_library().cue_text(source.path.account, source.path.fid);
            if (!text) throw std::runtime_error("请先准备 CUE 分轨。");
            for (std::size_t start = 0; start < text->size();) {
                const auto end = text->find('\n', start);
                const std::string_view line(text->data() + start, (end == text->npos ? text->size() : end) - start);
                if (line.starts_with("TRACK ")) {
                    std::uint32_t id = 0;
                    for (auto ch : line.substr(6)) {
                        if (ch < '0' || ch > '9') break;
                        id = id * 10 + static_cast<std::uint32_t>(ch - '0');
                    }
                    if (id) subsongs.push_back(id);
                }
                if (end == text->npos) break;
                start = end + 1;
            }
            if (subsongs.empty()) throw std::runtime_error("CUE 没有可播放的分轨。");
        }
        for (const auto id : subsongs) {
            metadb::get()->handle_create(handle, make_playable_location(uri.c_str(), id));
            result.add_item(handle);
        }
    }
    return result;
}

std::pair<t_size, t_size> add_to_playlist(const GUID& guid, const std::vector<library::TrackRef>& refs) {
    auto manager = playlist_manager_v5::get();
    foobox::flush_edits();
    const auto index = manager->find_playlist_by_guid(guid);
    if (!accepts(*manager, index)) throw std::runtime_error("目标歌单已移除或禁止添加曲目。");
    metadb_handle_list previous;
    manager->playlist_get_all_items(index, previous);
    const auto key = [](std::string_view account, std::string_view fid, std::uint32_t subsong) {
        return std::string(account) + "/" + std::string(fid) + "/" + std::to_string(subsong);
    };
    std::unordered_set<std::string> present;
    for (const auto& item : previous) {
        const auto ref = library::parse_track_uri(item->get_path());
        if (ref) present.insert(key(ref->account, ref->fid, item->get_subsong_index()));
    }
    metadb_handle_list handles;
    for (const auto& ref : refs) {
        if (!present.insert(key(ref.account, ref.fid, ref.subsong)).second) continue;
        const auto track = music_library().find_track(ref.account, ref.fid);
        if (!track) throw std::runtime_error("找不到已扫描的网盘音乐。");
        metadb_handle_ptr handle;
        metadb::get()->handle_create(handle, make_playable_location(media_uri(track->source).c_str(), ref.subsong));
        if (!handle->is_info_loaded()) {
            file_info_impl info;
            info.meta_set("title", track->source.path.name.c_str());
            metadb_io::get()->hint_async(handle, info, filestats_invalid, false);
        }
        handles.add_item(handle);
    }
    if (!handles.size()) return {index, pfc_infinite};
    library::Id cloud_id = 0;
    if (foobox::enabled() && manager->playlist_get_property_int(index, cloud_marker, cloud_id) && cloud_id > 0) {
        std::vector<library::TrackRef> additions;
        additions.reserve(handles.size());
        for (const auto& handle : handles) {
            const auto path = library::parse_track_uri(handle->get_path());
            if (!path) throw std::runtime_error("无法保存夸克曲目引用。");
            additions.push_back({path->account, path->fid, handle->get_subsong_index()});
        }
        music_library().add_entries(cloud_id, additions);
        foobox::refresh();
        return {manager->find_playlist_by_guid(guid), previous.size()};
    }
    manager->playlist_undo_backup(index);
    const auto inserted = manager->playlist_insert_items(index, previous.size(), handles, pfc::bit_array_false());
    if (inserted == pfc_infinite) throw std::runtime_error("目标歌单没有接收曲目。");
    foobox::flush_edits();
    return {index, inserted};
}

// JSplitter owns its drop target. Its layout maps the visible playlist
// rows to stable GUIDs, allowing a captured native drag to use the same rows.
std::optional<GUID> playlist_at_pointer(HWND host, POINT screen) {
    const auto file = data_directory() / L"foobox-drop-layout.json";
    std::error_code error;
    if (std::filesystem::file_size(file, error) > 1024 * 1024 || error) return {};
    std::ifstream input(file, std::ios::binary);
    auto layout = nlohmann::json::parse(input, nullptr, false);
    if (!layout.is_object() || !layout.contains("hwnd") || !layout.contains("targets")) return {};
    const auto panel = reinterpret_cast<HWND>(layout.at("hwnd").get<std::uintptr_t>());
    if (!IsChild(host, panel) || !IsWindowVisible(panel)) return {};
    const auto hit = WindowFromPoint(screen);
    if (hit != panel && !IsChild(panel, hit)) return {};
    if (!ScreenToClient(panel, &screen)) return {};
    for (const auto& target : layout.at("targets")) {
        const RECT row{target.at(1).get<LONG>(), target.at(2).get<LONG>(),
            target.at(3).get<LONG>(), target.at(4).get<LONG>()};
        if (!PtInRect(&row, screen)) continue;
        const auto value = target.at(0).get<std::string>();
        GUID guid{};
        if (value.size() == 38 && SUCCEEDED(CLSIDFromString(std::wstring(value.begin(), value.end()).c_str(), &guid)) &&
            guid != GUID_NULL) return guid;
    }
    return {};
}

class CopyDrag : public IDropSource {
public:
    STDMETHODIMP QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_IDropSource) return E_NOINTERFACE;
        *out = static_cast<IDropSource*>(this);
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
    STDMETHODIMP_(ULONG) Release() override {
        const auto left = --refs_;
        if (!left) delete this;
        return left;
    }
    STDMETHODIMP QueryContinueDrag(BOOL escape, DWORD keys) override {
        if (escape || (keys & MK_RBUTTON)) return DRAGDROP_S_CANCEL;
        if (keys & MK_LBUTTON) return S_OK;
        return DRAGDROP_S_DROP;
    }
    STDMETHODIMP GiveFeedback(DWORD) override { return DRAGDROP_S_USEDEFAULTCURSORS; }
private:
    ULONG refs_ = 1;
};

struct Folder {
    std::string id, name;
};

class Browser;
std::unique_ptr<Browser> docked;

class Browser {
public:
    Browser(HWND parent, ui_element_instance_callback_ptr callback = {}) : callback_(std::move(callback)), parent_(parent) {
        WNDCLASSW definition{};
        definition.lpfnWndProc = proc;
        definition.hInstance = core_api::get_my_instance();
        definition.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        definition.lpszClassName = browser_class;
        if (!RegisterClassW(&definition) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            throw std::runtime_error("无法注册夸克网盘面板。");
        }
        const DWORD style = WS_CHILD | WS_CLIPCHILDREN | (is_docked() ? 0 : WS_VISIBLE);
        if (!CreateWindowExW(WS_EX_CONTROLPARENT, browser_class, L"夸克网盘浏览",
            style, 0, 0, 0, 0, parent, nullptr, definition.hInstance, this)) {
            throw std::runtime_error("无法打开夸克网盘面板。");
        }
    }
    ~Browser() { if (window_) DestroyWindow(window_); }
    HWND window() const { return window_; }
    HWND parent() const { return parent_; }
    void dock(int width, int viewport_width, HWND manager) {
        dock_requested_ = true;
        dock_width_ = width;
        dock_viewport_ = viewport_width;
        HWND edge = nullptr;
        if (IsChild(parent_, manager)) {
            edge = manager;
            while (GetParent(edge) != parent_) edge = GetParent(edge);
        }
        if (dock_edge_ != edge) {
            if (dock_edge_) RemoveWindowSubclass(dock_edge_, dock_proc, dock_subclass);
            dock_edge_ = edge;
            if (dock_edge_ && !SetWindowSubclass(dock_edge_, dock_proc, dock_subclass, reinterpret_cast<DWORD_PTR>(this))) {
                dock_edge_ = nullptr;
                throw std::runtime_error("无法订阅 JSplitter 分隔线尺寸变化。");
            }
        }
        if (!dock_parent_hooked_) {
            dock_parent_hooked_ = SetWindowSubclass(parent_, dock_proc, dock_subclass,
                reinterpret_cast<DWORD_PTR>(this)) != FALSE;
            if (!dock_parent_hooked_) throw std::runtime_error("无法订阅 JSplitter 客户区尺寸变化。");
        }
        position_dock();
    }

    void collapse_dock() {
        dock_requested_ = false;
        ShowWindow(window_, SW_HIDE);
    }
    void theme() {
        background_ = callback_.is_valid() ? callback_->query_std_color(ui_color_background) : GetSysColor(COLOR_WINDOW);
        foreground_ = callback_.is_valid() ? callback_->query_std_color(ui_color_text) : GetSysColor(COLOR_WINDOWTEXT);
        ListView_SetBkColor(list_, background_);
        ListView_SetTextBkColor(list_, background_);
        ListView_SetTextColor(list_, foreground_);
        const auto font = callback_.is_valid() ? callback_->query_font_ex(ui_font_default) : nullptr;
        for (auto item = GetWindow(window_, GW_CHILD); item; item = GetWindow(item, GW_HWNDNEXT)) {
            SendMessageW(item, WM_SETFONT, reinterpret_cast<WPARAM>(font ? font : GetStockObject(DEFAULT_GUI_FONT)), TRUE);
        }
        InvalidateRect(window_, nullptr, TRUE);
    }

    void theme(COLORREF background, COLORREF text, COLORREF accent, COLORREF selected,
        std::string_view face, int points) {
        font_face_ = face;
        font_points_ = points;
        apply_dock_font();
        const bool update_system_theme = !dock_brush_ ||
            (luminance(background_) < 0.179) != (luminance(background) < 0.179);
        background_ = background;
        foreground_ = readable(text, background);
        accent_ = accent;
        selected_ = blend(background_, selected, 72);
        if (selected_ == background_) selected_ = blend(background_, foreground_, 28);
        if (dock_brush_) DeleteObject(dock_brush_);
        dock_brush_ = CreateSolidBrush(background_);
        ListView_SetBkColor(list_, background_);
        ListView_SetTextBkColor(list_, background_);
        ListView_SetTextColor(list_, foreground_);
        if (update_system_theme) {
            const auto* system = luminance(background_) < 0.179 ? L"DarkMode_Explorer" : L"Explorer";
            SetWindowTheme(list_, system, nullptr);
        }
        layout();
        RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    }

private:
    static constexpr UINT dock_sync_message = WM_APP + 2;
    static constexpr UINT_PTR dock_subclass = 3;

    static LRESULT CALLBACK dock_proc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp,
        UINT_PTR id, DWORD_PTR data) noexcept {
        auto& browser = *reinterpret_cast<Browser*>(data);
        if (message == WM_NCDESTROY) {
            RemoveWindowSubclass(hwnd, dock_proc, id);
            if (browser.dock_edge_ == hwnd) browser.dock_edge_ = nullptr;
            if (browser.parent_ == hwnd) browser.dock_parent_hooked_ = false;
        } else if ((message == WM_WINDOWPOSCHANGED || message == WM_SIZE) &&
                   browser.dock_requested_ && browser.window_ && !browser.dock_posted_) {
            browser.dock_posted_ = PostMessageW(browser.window_, dock_sync_message, 0, 0) != FALSE;
        }
        return DefSubclassProc(hwnd, message, wp, lp);
    }

    void release_dock_hooks() {
        if (dock_edge_) RemoveWindowSubclass(std::exchange(dock_edge_, nullptr), dock_proc, dock_subclass);
        if (dock_parent_hooked_) RemoveWindowSubclass(parent_, dock_proc, dock_subclass);
        dock_parent_hooked_ = false;
    }

    void position_dock() {
        if (!dock_requested_ || !window_) return;
        RECT client{};
        if (!GetClientRect(parent_, &client) || client.right <= 0 || client.bottom <= 0) return;
        const int projected = dock_viewport_ > 0 ? MulDiv(dock_width_, client.right, dock_viewport_) : dock_width_;
        int pane_width = std::clamp(projected, 1, static_cast<int>(client.right));
        RECT edge{}, current{};
        if (dock_edge_ && IsWindowVisible(dock_edge_) && GetWindowRect(dock_edge_, &edge)) {
            POINT left{edge.left, edge.top};
            if (ScreenToClient(parent_, &left) && left.x > 2 && left.x <= client.right) {
                const int gutter = dock_viewport_ > 0 ? (std::max)(1, MulDiv(2, client.right, dock_viewport_)) : 2;
                pane_width = (std::max)(1, static_cast<int>(left.x) - gutter);
            }
        }
        if (IsWindowVisible(window_) && GetWindowRect(window_, &current)) {
            POINT origin{current.left, current.top};
            if (ScreenToClient(parent_, &origin) && origin.x == 0 && origin.y == 0 &&
                current.right - current.left == pane_width && current.bottom - current.top == client.bottom) return;
        }
        if (!SetWindowPos(window_, HWND_TOP, 0, 0, pane_width, client.bottom, SWP_NOACTIVATE | SWP_SHOWWINDOW)) {
            collapse_dock();
            throw std::runtime_error("无法调整夸克网盘面板大小。");
        }
    }

    void apply_dock_font() {
        if (!font_points_) return;
        const auto font_height = -MulDiv(font_points_, window_dpi(window_), 72);
        if (!dock_font_ || applied_font_face_ != font_face_ || font_height_ != font_height) {
            const auto name = wide(font_face_);
            const HFONT replacement = CreateFontW(font_height, 0, 0, 0, FW_NORMAL,
                FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                CLEARTYPE_QUALITY, DEFAULT_PITCH, name.c_str());
            if (replacement) {
                for (auto item = GetWindow(window_, GW_CHILD); item; item = GetWindow(item, GW_HWNDNEXT))
                    SendMessageW(item, WM_SETFONT, reinterpret_cast<WPARAM>(replacement), FALSE);
                SendMessageW(ListView_GetHeader(list_), WM_SETFONT, reinterpret_cast<WPARAM>(replacement), FALSE);
                if (dock_font_) DeleteObject(dock_font_);
                dock_font_ = replacement;
                applied_font_face_ = font_face_;
                font_height_ = font_height;
            }
        }
    }

    struct AsyncResult {
        std::vector<quark::File> files;
        std::wstring status;
    };

    static LRESULT CALLBACK proc(HWND window, UINT msg, WPARAM wp, LPARAM lp) noexcept {
        if (msg == WM_NCCREATE) {
            auto* self = static_cast<Browser*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            self->window_ = window;
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        auto* self = reinterpret_cast<Browser*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (!self) return DefWindowProcW(window, msg, wp, lp);
        try { return self->message(window, msg, wp, lp); }
        catch (const std::exception& error) {
            self->show_status(wide(error.what()));
            return msg == WM_CREATE ? -1 : 0;
        } catch (...) {
            return msg == WM_CREATE ? -1 : 0;
        }
    }

    static LRESULT CALLBACK list_proc(HWND window, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR data) noexcept {
        auto* self = reinterpret_cast<Browser*>(data);
        try {
            if (msg == WM_MOUSEMOVE && !self->dragging_ && self->dock_brush_) {
                LVHITTESTINFO hit{{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}};
                self->update_hot(ListView_HitTest(window, &hit));
                TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, window, 0};
                TrackMouseEvent(&tracking);
            }
            if (msg == WM_MOUSELEAVE) self->update_hot(-1);
            if (msg == WM_KEYDOWN && wp == 'A' && (GetKeyState(VK_CONTROL) & 0x8000)) {
                ListView_SetItemState(window, -1, LVIS_SELECTED, LVIS_SELECTED);
                return 0;
            }
            if (msg == WM_KEYDOWN && wp == VK_RETURN) { self->activate_row(); return 0; }
            if (msg == WM_KEYDOWN && wp == VK_BACK) { self->back(); return 0; }
            if (msg == WM_KEYDOWN && wp == VK_F5) { self->load(self->folders_); return 0; }
            if (msg == WM_MOUSEMOVE && (wp & MK_LBUTTON) && self->drag_point_) {
                const POINT current{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                if (self->dragging_) {
                    self->drag_feedback();
                    return 0;
                }
                if (std::abs(current.x - self->drag_point_->x) >= GetSystemMetrics(SM_CXDRAG) ||
                    std::abs(current.y - self->drag_point_->y) >= GetSystemMetrics(SM_CYDRAG)) {
                    if (self->busy_) return 0;
                    self->dragging_ = true;
                    self->drag_feedback();
                    return 0;
                }
            }
            if (msg == WM_LBUTTONUP && self->drag_point_) {
                self->drag_point_.reset();
                const bool dropping = std::exchange(self->dragging_, false);
                POINT pointer{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                const bool valid_pointer = ClientToScreen(window, &pointer);
                if (GetCapture() == window) ReleaseCapture();
                if (dropping && valid_pointer) self->finish_drag(pointer);
                return 0;
            }
            if (msg == WM_CAPTURECHANGED || msg == WM_CANCELMODE || (msg == WM_KEYDOWN && wp == VK_ESCAPE)) {
                self->drag_point_.reset();
                self->dragging_ = false;
                if (GetCapture() == window) ReleaseCapture();
            }
            if (msg == WM_LBUTTONDOWN) {
                LVHITTESTINFO hit{{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}};
                const auto row = ListView_HitTest(window, &hit);
                if (row >= 0 && static_cast<std::size_t>(row) < self->files_.size() &&
                    (self->files_[row].folder || usable(self->files_[row]))) {
                    const auto origin = hit.pt;
                    if (self->is_docked() && !self->busy_ && !(wp & (MK_SHIFT | MK_CONTROL))) {
                        SetFocus(window);
                        if (!ListView_GetItemState(window, row, LVIS_SELECTED)) {
                            ListView_SetItemState(window, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
                            ListView_SetItemState(window, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
                            SendMessageW(window, LVM_SETSELECTIONMARK, 0, row);
                        }
                        SetCapture(window);
                        self->drag_point_ = origin;
                        return 0;
                    }
                }
            }
            if (msg == WM_NCDESTROY) RemoveWindowSubclass(window, list_proc, list_subclass);
        } catch (const std::exception& error) { self->show_status(wide(error.what())); }
        return DefSubclassProc(window, msg, wp, lp);
    }

    static LRESULT CALLBACK header_proc(HWND window, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR data) noexcept {
        const auto* self = reinterpret_cast<Browser*>(data);
        if (msg == WM_PAINT && self->dock_brush_) {
            PAINTSTRUCT paint{};
            const auto dc = BeginPaint(window, &paint);
            self->draw_header(window, dc);
            EndPaint(window, &paint);
            return 0;
        }
        if (msg == WM_PRINTCLIENT && self->dock_brush_) {
            self->draw_header(window, reinterpret_cast<HDC>(wp));
            return 0;
        }
        if (msg == WM_ERASEBKGND && self->dock_brush_) return 1;
        if (msg == WM_NCDESTROY) RemoveWindowSubclass(window, header_proc, header_subclass);
        return DefSubclassProc(window, msg, wp, lp);
    }

    HWND child(DWORD ex, LPCWSTR type, LPCWSTR text, DWORD style, int id) {
        const auto handle = CreateWindowExW(ex, type, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0,
            window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), core_api::get_my_instance(), nullptr);
        if (!handle) throw std::runtime_error("无法创建网盘浏览控件。");
        return handle;
    }

    void create() {
        INITCOMMONCONTROLSEX init{sizeof(init), ICC_LISTVIEW_CLASSES};
        InitCommonControlsEx(&init);
        const DWORD button = WS_TABSTOP | (is_docked() ? BS_OWNERDRAW : BS_PUSHBUTTON);
        child(0, L"BUTTON", L"上一级", button, up);
        child(0, L"BUTTON", L"刷新", button, refresh_dir);
        child(0, L"BUTTON", L"账户", button, account);
        child(0, L"STATIC", L"夸克网盘", SS_LEFTNOWORDWRAP, breadcrumb);
        list_ = child(is_docked() ? 0 : WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
            LVS_REPORT | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER | WS_TABSTOP, directory_list);
        child(0, L"STATIC", L"正在打开夸克网盘…", SS_LEFTNOWORDWRAP | SS_ENDELLIPSIS, status);
        ListView_SetExtendedListViewStyle(list_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
        wchar_t name[] = L"文件名", format[] = L"格式", size[] = L"大小";
        LVCOLUMNW column{};
        column.mask = LVCF_TEXT | LVCF_WIDTH;
        for (int i = 0; i < 3; ++i) {
            column.pszText = i == 0 ? name : i == 1 ? format : size;
            column.cx = i == 0 ? 160 : i == 1 ? 46 : 67;
            ListView_InsertColumn(list_, i, &column);
        }
        SetWindowSubclass(list_, list_proc, list_subclass, reinterpret_cast<DWORD_PTR>(this));
        SetWindowSubclass(ListView_GetHeader(list_), header_proc, header_subclass, reinterpret_cast<DWORD_PTR>(this));
        theme();
        PostMessageW(window_, WM_APP + 1, 0, 0);
    }

    void show_status(const std::wstring& value) {
        if (window_) SetDlgItemTextW(window_, status, value.c_str());
    }

    void update_hot(int row) {
        if (row == hot_row_) return;
        const auto previous = std::exchange(hot_row_, row);
        if (previous >= 0) ListView_RedrawItems(list_, previous, previous);
        if (row >= 0) ListView_RedrawItems(list_, row, row);
    }

    void fill(HDC dc, const RECT& rect, COLORREF color) const {
        SetDCBrushColor(dc, color);
        FillRect(dc, &rect, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }

    LRESULT draw_list(NMLVCUSTOMDRAW& drawing) {
        if (!dock_brush_) return CDRF_DODEFAULT;
        auto& item = drawing.nmcd;
        if (item.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
        if (item.dwDrawStage != CDDS_ITEMPREPAINT) return CDRF_DODEFAULT;
        const auto row = static_cast<int>(item.dwItemSpec);
        const bool selected = (ListView_GetItemState(list_, row, LVIS_SELECTED) & LVIS_SELECTED) != 0;
        const bool hot = row == hot_row_;
        auto background = selected ? selected_ : hot ? blend(background_, accent_, 24) : background_;
        RECT area = item.rc;
        GetClientRect(list_, &area);
        area.top = item.rc.top;
        area.bottom = item.rc.bottom;
        fill(item.hdc, area, background);
        SetBkMode(item.hdc, TRANSPARENT);
        SetTextColor(item.hdc, readable(foreground_, background));
        int left = -GetScrollPos(list_, SB_HORZ);
        for (int col = 0; col < 3; ++col) {
            const auto width = ListView_GetColumnWidth(list_, col);
            RECT cell{left + 5, area.top, left + width - 4, area.bottom};
            wchar_t label[2048]{};
            ListView_GetItemText(list_, row, col, label, static_cast<int>(std::size(label)));
            DrawTextW(item.hdc, label, -1, &cell, DT_NOPREFIX | DT_SINGLELINE | DT_END_ELLIPSIS | DT_VCENTER);
            left += width;
        }
        if (selected && (item.uItemState & CDIS_FOCUS)) DrawFocusRect(item.hdc, &area);
        return CDRF_SKIPDEFAULT;
    }

    void draw_header(HWND header, HDC dc) const noexcept {
        const auto shade = blend(background_, foreground_, 10);
        RECT area{};
        GetClientRect(header, &area);
        fill(dc, area, shade);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, readable(foreground_, shade));
        const auto previous = dock_font_ ? SelectObject(dc, dock_font_) : nullptr;
        for (int col = 0; col < Header_GetItemCount(header); ++col) {
            RECT box{};
            Header_GetItemRect(header, col, &box);
            wchar_t label[60]{};
            HDITEMW item{};
            item.mask = HDI_TEXT;
            item.pszText = label;
            item.cchTextMax = static_cast<int>(std::size(label));
            Header_GetItem(header, col, &item);
            box.left += 5;
            DrawTextW(dc, label, -1, &box, DT_NOPREFIX | DT_SINGLELINE | DT_END_ELLIPSIS | DT_VCENTER);
        }
        if (previous) SelectObject(dc, previous);
    }

    void draw_button(const DRAWITEMSTRUCT& item) const {
        const auto pressed = item.itemState & ODS_SELECTED;
        const auto focused = item.itemState & ODS_FOCUS;
        const auto base = blend(background_, pressed ? accent_ : foreground_, pressed ? 30 : 10);
        fill(item.hDC, item.rcItem, base);
        SetBkMode(item.hDC, TRANSPARENT);
        const auto text = readable(foreground_, base);
        SetTextColor(item.hDC, (item.itemState & ODS_DISABLED) ? blend(text, base, 50) : text);
        wchar_t label[60]{};
        GetWindowTextW(item.hwndItem, label, static_cast<int>(std::size(label)));
        auto box = item.rcItem;
        DrawTextW(item.hDC, label, -1, &box, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
        if (focused) DrawFocusRect(item.hDC, &box);
    }

    void resize_columns() {
        RECT area{};
        if (!GetClientRect(list_, &area)) return;
        const auto dpi = window_dpi(window_);
        const int width = area.right;
        int format = MulDiv(48, dpi, 96);
        int size = MulDiv(61, dpi, 96);
        if (const auto dc = GetDC(list_)) {
            const auto font = reinterpret_cast<HFONT>(SendMessageW(list_, WM_GETFONT, 0, 0));
            const auto previous = font ? SelectObject(dc, font) : nullptr;
            SIZE text{};
            if (GetTextExtentPoint32W(dc, L"文件夹", 3, &text))
                format = (std::max)(format, static_cast<int>(text.cx) + MulDiv(12, dpi, 96));
            if (GetTextExtentPoint32W(dc, L"999.9 MB", 8, &text))
                size = (std::max)(size, static_cast<int>(text.cx) + MulDiv(12, dpi, 96));
            if (previous) SelectObject(dc, previous);
            ReleaseDC(list_, dc);
        }
        const int details_budget = width - width / 3;
        if (format + size > details_budget) {
            format = MulDiv(format, details_budget, format + size);
            size = details_budget - format;
        }
        const int columns[] = {width - format - size, format, size};
        // Shrink first to avoid briefly introducing a horizontal scrollbar.
        for (int i = 0; i < 3; ++i)
            if (columns[i] < ListView_GetColumnWidth(list_, i)) ListView_SetColumnWidth(list_, i, columns[i]);
        for (int i = 0; i < 3; ++i)
            if (columns[i] > ListView_GetColumnWidth(list_, i)) ListView_SetColumnWidth(list_, i, columns[i]);
    }

    void layout() {
        RECT area{};
        if (!list_ || !GetClientRect(window_, &area)) return;
        const int width = area.right, height = area.bottom;
        if (width == 0 || height == 0) return;
        const int top = ListView_GetTopIndex(list_);
        if (top != last_top_) preferred_top_ = top;
        apply_dock_font();
        const int dpi = window_dpi(window_);
        const auto z = [&](int px) { return MulDiv(px, dpi, 96); };
        const auto move = [&](int id, int x, int y, int w, int h) {
            SetWindowPos(GetDlgItem(window_, id), nullptr, x, y, (std::max)(0, w), (std::max)(0, h),
                SWP_NOZORDER | SWP_NOACTIVATE);
        };
        const int gutter = (std::min)(z(5), width / 8);
        const int status_y = (std::max)(0, height - z(22));
        const int top_y = (std::min)(z(5), status_y);
        const int button_h = (std::min)(z(25), status_y - top_y);
        const int buttons = (std::max)(0, width - gutter * 4);
        const int up_width = (std::min)(z(61), buttons / 3);
        const int button_width = (std::min)(z(54), (buttons - up_width) / 2);
        move(up, gutter, top_y, up_width, button_h);
        move(refresh_dir, gutter * 2 + up_width, top_y, button_width, button_h);
        move(account, gutter * 3 + up_width + button_width, top_y, button_width, button_h);
        const int breadcrumb_y = (std::min)(z(36), status_y);
        move(breadcrumb, gutter, breadcrumb_y, width - 2 * gutter, (std::min)(z(20), status_y - breadcrumb_y));
        const int list_y = (std::min)(z(57), status_y);
        move(directory_list, gutter, list_y, width - 2 * gutter, status_y - list_y);
        move(status, gutter, status_y, width - 2 * gutter, (std::min)(z(20), height - status_y));
        resize_columns();
        const int current = ListView_GetTopIndex(list_);
        RECT row{};
        if (current != preferred_top_ && ListView_GetItemRect(list_, current, &row, LVIR_BOUNDS))
            ListView_Scroll(list_, 0, (preferred_top_ - current) * (row.bottom - row.top));
        last_top_ = ListView_GetTopIndex(list_);
    }

    void load(std::vector<Folder> folders) {
        if (busy_) return;
        busy_ = true;
        show_status(L"正在读取目录…");
        auto result = std::make_shared<AsyncResult>();
        const auto cookie = lifetime_;
        const auto folder_id = folders.back().id;
        auto task = threaded_process_callback_lambda::create({},
            [result, folder_id](threaded_process_status&, abort_callback& abort) {
                try {
                    result->files = drive_client().list(folder_id, [&] { return abort.is_aborting(); });
                    artwork::observe_folders(folder_id, result->files);
                    std::erase_if(result->files, [](const auto& file) { return !file.folder && !usable(file); });
                } catch (const std::exception& error) {
                    result->status = wide(error.what());
                }
            },
            [this, cookie, result, folders = std::move(folders)](auto, bool aborted) mutable {
                if (!*cookie) return;
                busy_ = false;
                if (aborted) { show_status(L"已取消。"); return; }
                if (!result->status.empty()) { show_status(result->status); return; }
                folders_ = std::move(folders);
                files_ = std::move(result->files);
                populate();
            });
        try {
            threaded_process::g_run_modeless(task, threaded_process::flag_show_abort | threaded_process::flag_show_delayed,
                window_, "正在读取夸克网盘");
        } catch (...) {
            busy_ = false;
            throw;
        }
    }

    void populate() {
        hot_row_ = -1;
        preferred_top_ = last_top_ = 0;
        SendMessageW(list_, WM_SETREDRAW, FALSE, 0);
        ListView_DeleteAllItems(list_);
        for (std::size_t row = 0; row < files_.size(); ++row) {
            const auto& file = files_[row];
            auto name = (file.folder ? L"▸  " : L"") + wide(file.name);
            std::wstring format = L"文件夹", size;
            if (!file.folder) {
                format = wide(file.name.substr(file.name.rfind('.') + 1));
                CharUpperBuffW(format.data(), static_cast<DWORD>(format.size()));
                wchar_t value[32]{};
                if (file.size >= 1024ull * 1024 * 1024)
                    swprintf_s(value, L"%.1f GB", static_cast<double>(file.size) / (1024ull * 1024 * 1024));
                else if (file.size >= 1024 * 1024) swprintf_s(value, L"%.1f MB", static_cast<double>(file.size) / (1024 * 1024));
                else swprintf_s(value, L"%.1f KB", static_cast<double>(file.size) / 1024);
                size = value;
            }
            LVITEMW item{};
            item.mask = LVIF_TEXT;
            item.iItem = static_cast<int>(row);
            item.pszText = name.data();
            ListView_InsertItem(list_, &item);
            ListView_SetItemText(list_, item.iItem, 1, format.data());
            ListView_SetItemText(list_, item.iItem, 2, size.data());
        }
        SendMessageW(list_, WM_SETREDRAW, TRUE, 0);
        resize_columns();
        InvalidateRect(list_, nullptr, TRUE);
        std::wstring title;
        for (const auto& folder : folders_) {
            if (!title.empty()) title += L" / ";
            title += wide(folder.name);
        }
        SetDlgItemTextW(window_, breadcrumb, title.c_str());
        EnableWindow(GetDlgItem(window_, up), folders_.size() > 1);
        show_status(files_.empty() ? L"此目录没有可显示的音乐或文件夹。" :
            std::to_wstring(files_.size()) + L" 项 · 文件和文件夹可拖到歌单");
    }

    void back() {
        if (folders_.size() < 2) return;
        auto parent = folders_;
        parent.pop_back();
        load(std::move(parent));
    }

    void activate_row() {
        const int row = ListView_GetNextItem(list_, -1, LVNI_FOCUSED);
        if (row < 0 || static_cast<std::size_t>(row) >= files_.size()) return;
        const auto& file = files_[row];
        if (!file.folder) { add_active(true); return; }
        auto folders = folders_;
        folders.push_back({file.id, file.name});
        load(std::move(folders));
    }

    std::vector<library::Source> selected() const {
        std::vector<library::Source> output;
        const auto account_id = drive_client().account_id();
        std::unordered_set<std::string> ids;
        for (int row = -1; (row = ListView_GetNextItem(list_, row, LVNI_SELECTED)) >= 0;) {
            const auto& file = files_[row];
            if (usable(file) && ids.insert(file.id).second) {
                output.push_back({{account_id, file.id, file.name}, folders_.back().id,
                    static_cast<std::int64_t>(file.size), static_cast<std::int64_t>(file.modified)});
            }
        }
        return output;
    }

    std::vector<quark::File> selected_items() const {
        std::vector<quark::File> output;
        for (int row = -1; (row = ListView_GetNextItem(list_, row, LVNI_SELECTED)) >= 0;) {
            const auto& file = files_[row];
            if (file.folder || usable(file)) output.push_back(file);
        }
        return output;
    }

    void submit(const GUID& guid, bool play) {
        submit_items(guid, play, selected_items());
    }

    void submit_items(const GUID& guid, bool play, std::vector<quark::File> selection) {
        if (busy_) return;
        if (selection.empty()) { show_status(L"请选择音乐文件或文件夹。"); return; }
        auto result = std::make_shared<MusicImport>();
        auto error = std::make_shared<std::wstring>();
        std::unordered_set<std::string> existing;
        auto manager = playlist_manager_v5::get();
        const auto destination = manager->find_playlist_by_guid(guid);
        if (!accepts(*manager, destination)) { show_status(L"目标歌单不可用。"); return; }
        retry_items_ = selection;
        retry_target_ = guid;
        retry_directory_ = folders_.back().id;
        metadb_handle_list previous;
        manager->playlist_get_all_items(destination, previous);
        for (const auto& item : previous) {
            const auto path = library::parse_track_uri(item->get_path());
            if (path && path->account == drive_client().account_id()) existing.insert(path->fid);
        }
        const auto cookie = lifetime_;
        auto task = threaded_process_callback_lambda::create({},
            [result, error, directory = folders_.back().id, listing = files_, files = std::move(selection),
                existing = std::move(existing)]
            (threaded_process_status& progress, abort_callback& abort) {
                try {
                    *result = scan_import(drive_client().account_id(), directory, listing, files, progress, abort, existing);
                } catch (const exception_aborted&) { throw; }
                catch (const std::exception& e) { *error = wide(e.what()); }
            }, [this, cookie, result, error, guid, play](auto, bool aborted) {
                if (!*cookie) return;
                busy_ = false;
                if (aborted) { show_status(L"已取消导入。"); return; }
                if (!error->empty()) { show_status(*error); return; }
                try {
                    finish_add(guid, play, *result);
                }
                catch (const std::exception& e) { show_status(wide(e.what())); }
            });
        busy_ = true;
        show_status(L"正在扫描音乐…");
        try {
            threaded_process::g_run_modeless(task, threaded_process::flag_show_abort |
                threaded_process::flag_show_progress | threaded_process::flag_show_item |
                threaded_process::flag_show_delayed, window_, "正在导入夸克音乐");
        } catch (...) { busy_ = false; throw; }
    }

    void finish_add(const GUID& guid, bool play, const MusicImport& result) {
        const auto issue = result.skipped ? L" · 读取异常 " + std::to_wstring(result.skipped) +
            L" 项，" + wide(result.first_issue) : std::wstring{};
        auto host = playlist_manager_v5::get();
        const auto before_index = host->find_playlist_by_guid(guid);
        if (!accepts(*host, before_index)) throw std::runtime_error("目标歌单不可用。");
        const auto before = host->playlist_get_item_count(before_index);
        const auto [index, inserted] = add_to_playlist(guid, result.items);
        auto manager = playlist_manager_v5::get();
        const auto added = manager->playlist_get_item_count(index) - before;
        const auto duplicate_tracks = result.items.size() - added;
        nlohmann::json details = nlohmann::json::array();
        for (const auto& item : result.issues) {
            const auto dot = item.source.path.name.rfind('.');
            details.push_back({{"name", item.source.path.name}, {"fid", item.source.path.fid},
                {"parent", item.source.parent}, {"bytes", item.source.size},
                {"format", dot == std::string::npos ? "" : item.source.path.name.substr(dot)},
                {"reason", item.reason}, {"detail", item.detail}});
        }
        const auto report = data_directory() / L"last-import-report.json";
        const auto temporary = data_directory() / L"last-import-report.tmp";
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        out.exceptions(std::ios::failbit | std::ios::badbit);
        out << nlohmann::json{{"files", result.files}, {"audio", result.audio}, {"added_tracks", added},
            {"cue_files", result.cues}, {"cue_tracks", result.cue_tracks}, {"duplicate_files", result.duplicates},
            {"duplicate_track_refs", duplicate_tracks},
            {"unsupported", result.unsupported}, {"read_errors", result.skipped}, {"issues", std::move(details)}}.dump(2);
        out.close();
        if (!MoveFileExW(temporary.c_str(), report.c_str(), MOVEFILE_REPLACE_EXISTING))
            throw std::runtime_error("曲目已处理，但无法写入导入报告。");
        if (!play) {
            const auto message = "扫描文件 " + std::to_string(result.files) + "，音频 " + std::to_string(result.audio) +
                "，实际新增 " + std::to_string(added) + "，CUE 分轨 " + std::to_string(result.cue_tracks) +
                "，重复 " + std::to_string(result.duplicates) + "，非音频或无效 " + std::to_string(result.unsupported) +
                "，读取异常 " + std::to_string(result.skipped) + "。明细见配置目录 foo_quark/last-import-report.json。";
            popup_message::g_show(message.c_str(), "夸克网盘导入报告");
        }
        if (result.items.empty()) { show_status(L"没有可添加的曲目。" + issue); return; }
        if (inserted == pfc_infinite) show_status(L"所选文件已在目标歌单中。" + issue);
        else show_status(L"已添加到目标歌单。" + issue);
        if (!play) return;
        if (inserted != pfc_infinite) { manager->playlist_execute_default_action(index, inserted); return; }
        metadb_handle_list entries;
        manager->playlist_get_all_items(index, entries);
        const auto& ref = result.items.front();
        for (t_size i = 0; i < entries.size(); ++i) {
            const auto path = library::parse_track_uri(entries[i]->get_path());
            if (path && path->account == ref.account && path->fid == ref.fid &&
                entries[i]->get_subsong_index() == ref.subsong) {
                manager->playlist_execute_default_action(index, i);
                break;
            }
        }
    }

    void add_active(bool play) {
        auto manager = playlist_manager_v5::get();
        const auto index = manager->get_active_playlist();
        if (!accepts(*manager, index)) { show_status(L"请先选择可编辑的歌单。"); return; }
        submit(manager->playlist_get_guid(index), play);
    }

    void begin_drag() {
        auto sources = selected();
        if (sources.empty()) return;
        const auto cookie = lifetime_;
        if (!std::all_of(sources.begin(), sources.end(), drag_ready)) {
            prepare_cues_for_drag(std::move(sources));
            return;
        }
        music_library().upsert_sources(sources);
        const auto handles = cloud_handles(sources);
        auto data = ole_interaction::get()->create_dataobject(handles);
        if (data.is_empty()) throw std::runtime_error("无法创建夸克拖放数据。");
        CopyDrag* source = new CopyDrag();
        DWORD effect = 0;
        const auto result = DoDragDrop(data.get_ptr(), source, DROPEFFECT_COPY, &effect);
        source->Release();
        if (FAILED(result)) throw std::runtime_error("夸克拖放失败。");
        if (*cookie && effect == DROPEFFECT_COPY) show_status(L"已添加到目标歌单。");
    }

    bool is_docked() const { return callback_.is_empty(); }

    void drag_feedback() {
        POINT cursor{};
        if (!GetCursorPos(&cursor)) return;
        const auto target = playlist_at_pointer(core_api::get_main_window(), cursor);
        auto manager = playlist_manager_v5::get();
        const auto index = target ? manager->find_playlist_by_guid(*target) : pfc_infinite;
        const bool valid = accepts(*manager, index);
        SetCursor(LoadCursorW(nullptr, valid ? IDC_HAND : IDC_NO));
        if (valid) {
            pfc::string8 name;
            manager->playlist_get_name(index, name);
            show_status(L"添加到「" + wide(name.c_str()) + L"」");
        } else show_status(L"拖到目标歌单名称。");
    }

    void finish_drag(POINT pointer) {
        const auto target = playlist_at_pointer(core_api::get_main_window(), pointer);
        if (target && !busy_) submit(*target, false);
        else show_status(L"已取消拖放。");
    }

    void prepare_cues_for_drag(std::vector<library::Source> sources) {
        show_status(L"正在准备 CUE 分轨，完成后可拖放。");
        const auto cookie = lifetime_;
        auto error = std::make_shared<std::wstring>();
        auto task = threaded_process_callback_lambda::create({},
            [sources = std::move(sources), error](threaded_process_status&, abort_callback& abort) {
                try {
                    for (const auto& source : sources) {
                        abort.check();
                        if (cue::is_cue_filename(source.path.name) && !drag_ready(source)) {
                            if (auto sheet = metadata::prepare_cue(source, abort)) music_library().store_cue(*sheet);
                        }
                    }
                } catch (const std::exception& e) { *error = wide(e.what()); }
            }, [this, cookie, error](auto, bool aborted) {
                if (!*cookie) return;
                busy_ = false;
                show_status(aborted ? L"已取消。" : !error->empty() ? *error : L"CUE 分轨已准备好，请再次拖动。");
            });
        busy_ = true;
        try {
            threaded_process::g_run_modeless(task, threaded_process::flag_show_abort | threaded_process::flag_show_delayed,
                window_, "正在准备 CUE");
        } catch (...) { busy_ = false; throw; }
    }

    void context_menu(POINT cursor) {
        const auto sources = selected_items();
        const UINT usable_selection = sources.empty() ? MF_GRAYED : MF_STRING;
        HMENU menu = CreatePopupMenu(), destinations = CreatePopupMenu();
        if (!menu || !destinations) {
            if (menu) DestroyMenu(menu);
            if (destinations) DestroyMenu(destinations);
            return;
        }
        std::vector<GUID> targets;
        auto manager = playlist_manager_v5::get();
        for (t_size i = 0; i < manager->get_playlist_count(); ++i) {
            if (!accepts(*manager, i)) continue;
            pfc::string8 name;
            manager->playlist_get_name(i, name);
            auto text = wide(name.c_str());
            for (std::size_t pos = 0; (pos = text.find(L'&', pos)) != text.npos; pos += 2) text.insert(pos, L"&");
            AppendMenuW(destinations, usable_selection, target_first + targets.size(), text.c_str());
            targets.push_back(manager->playlist_get_guid(i));
        }
        if (cursor.x == -1) {
            RECT rect{};
            GetWindowRect(list_, &rect);
            cursor = {rect.left + 12, rect.top + 28};
        }
        AppendMenuW(menu, MF_STRING, open_folder, L"打开文件夹");
        AppendMenuW(menu, usable_selection, add_current, L"添加到当前播放列表");
        AppendMenuW(menu, MF_POPUP | (targets.empty() || sources.empty() ? MF_GRAYED : 0),
            reinterpret_cast<UINT_PTR>(destinations), L"添加到指定播放列表");
        AppendMenuW(menu, usable_selection, play_current, L"播放");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, refresh_menu, L"刷新");
        AppendMenuW(menu, !retry_items_.empty() && retry_directory_ == folders_.back().id ? MF_STRING : MF_GRAYED,
            retry_import, L"重试上次导入 / 仅补缺项");
        AppendMenuW(menu, MF_STRING, select_all, L"全选");
        AppendMenuW(menu, MF_STRING, deselect, L"取消选择");
        const auto action = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, cursor.x, cursor.y, 0, window_, nullptr);
        DestroyMenu(menu);
        if (!*lifetime_) return;
        switch (action) {
        case open_folder: activate_row(); break;
        case add_current: add_active(false); break;
        case play_current: add_active(true); break;
        case refresh_menu: load(folders_); break;
        case retry_import: submit_items(retry_target_, false, retry_items_); break;
        case select_all: ListView_SetItemState(list_, -1, LVIS_SELECTED, LVIS_SELECTED); break;
        case deselect: ListView_SetItemState(list_, -1, 0, LVIS_SELECTED); break;
        default:
            if (action >= target_first && action - target_first < targets.size()) submit(targets[action - target_first], false);
        }
    }

    LRESULT message(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
        switch (msg) {
        case WM_CREATE: create(); return 0;
        case WM_SIZE:
        case dpi_changed_after_parent:
            layout();
            return 0;
        case WM_APP + 1: load(folders_); return 0;
        case dock_sync_message:
            dock_posted_ = false;
            position_dock();
            return 0;
        case WM_COMMAND:
            if (LOWORD(wp) == up) back();
            if (LOWORD(wp) == refresh_dir) load(folders_);
            if (LOWORD(wp) == account) mainmenu_commands::g_execute(accounts_command);
            return 0;
        case WM_NOTIFY: {
            const auto* notification = reinterpret_cast<NMHDR*>(lp);
            if (notification->hwndFrom == list_) {
                if (notification->code == NM_CUSTOMDRAW) return draw_list(*reinterpret_cast<NMLVCUSTOMDRAW*>(lp));
                if (notification->code == LVN_ITEMCHANGED && !busy_ && ListView_GetSelectedCount(list_) == 1) {
                    const auto row = ListView_GetNextItem(list_, -1, LVNI_SELECTED);
                    if (row >= 0 && static_cast<std::size_t>(row) < files_.size() &&
                        library::is_iso_filename(files_[row].name)) {
                        show_status(L"ISO 镜像 · 播放取决于已装解码组件");
                    }
                }
                if (notification->code == NM_DBLCLK) activate_row();
                if (notification->code == LVN_BEGINDRAG && !busy_ && !is_docked()) {
                    drag_point_.reset();
                    begin_drag();
                }
            }
            return 0;
        }
        case WM_DRAWITEM:
            draw_button(*reinterpret_cast<DRAWITEMSTRUCT*>(lp));
            return TRUE;
        case WM_CTLCOLORSTATIC:
            if (dock_brush_) {
                SetTextColor(reinterpret_cast<HDC>(wp), foreground_);
                SetBkColor(reinterpret_cast<HDC>(wp), background_);
                return reinterpret_cast<LRESULT>(dock_brush_);
            }
            break;
        case WM_CONTEXTMENU:
            if (reinterpret_cast<HWND>(wp) == list_) context_menu({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
            return 0;
        case WM_ERASEBKGND: {
            RECT area{};
            GetClientRect(window, &area);
            const auto brush = CreateSolidBrush(background_);
            FillRect(reinterpret_cast<HDC>(wp), &area, brush);
            DeleteObject(brush);
            return 1;
        }
        case WM_NCDESTROY:
            *lifetime_ = false;
            release_dock_hooks();
            window_ = nullptr;
            if (dock_brush_) DeleteObject(std::exchange(dock_brush_, nullptr));
            if (dock_font_) DeleteObject(std::exchange(dock_font_, nullptr));
            break;
        }
        return DefWindowProcW(window, msg, wp, lp);
    }

    ui_element_instance_callback_ptr callback_;
    HWND parent_ = nullptr, window_ = nullptr, list_ = nullptr;
    HWND dock_edge_ = nullptr;
    int dock_width_ = 0, dock_viewport_ = 0;
    bool dock_requested_ = false, dock_parent_hooked_ = false, dock_posted_ = false;
    COLORREF background_ = RGB(255,255,255), foreground_ = 0;
    COLORREF accent_ = RGB(0,90,153), selected_ = RGB(215,230,252);
    HBRUSH dock_brush_ = nullptr;
    HFONT dock_font_ = nullptr;
    std::string font_face_;
    std::string applied_font_face_;
    int font_points_ = 0;
    int font_height_ = 0;
    int preferred_top_ = 0, last_top_ = 0;
    int hot_row_ = -1;
    bool busy_ = false;
    bool dragging_ = false;
    std::optional<POINT> drag_point_;
    std::shared_ptr<bool> lifetime_ = std::make_shared<bool>(true);
    std::vector<Folder> folders_{{"0", "夸克网盘"}};
    std::vector<quark::File> files_;
    std::vector<quark::File> retry_items_;
    GUID retry_target_{};
    std::string retry_directory_;
};

class BrowserElementInstance : public ui_element_instance {
public:
    BrowserElementInstance(HWND parent, ui_element_config::ptr config, ui_element_instance_callback_ptr cb)
        : config_(std::move(config)), browser_(parent, std::move(cb)) {}
    HWND get_wnd() override { return browser_.window(); }
    GUID get_guid() override { return browser_id; }
    GUID get_subclass() override { return ui_element_subclass_utility; }
    void set_configuration(ui_element_config::ptr config) override { config_ = std::move(config); }
    ui_element_config::ptr get_configuration() override { return config_; }
    void notify(const GUID& what, t_size, const void*, t_size) override {
        if (what == ui_element_notify_colors_changed || what == ui_element_notify_font_changed) browser_.theme();
    }
private:
    ui_element_config::ptr config_;
    Browser browser_;
};

class BrowserElement : public ui_element {
public:
    GUID get_guid() override { return browser_id; }
    GUID get_subclass() override { return ui_element_subclass_utility; }
    void get_name(pfc::string_base& out) override { out = "夸克网盘浏览"; }
    ui_element_config::ptr get_default_configuration() override { return ui_element_config::g_create_empty(browser_id); }
    ui_element_children_enumerator_ptr enumerate_children(ui_element_config::ptr) override { return nullptr; }
    ui_element_instance_ptr instantiate(HWND parent, ui_element_config::ptr config, ui_element_instance_callback_ptr cb) override {
        return fb2k::service_new<BrowserElementInstance>(parent, std::move(config), std::move(cb));
    }
};

static service_factory_single_t<BrowserElement> browser_element;

} // namespace

void dock_browser(HWND parent, int width, int viewport_width, HWND manager) {
    if (!IsWindow(parent) || !IsChild(core_api::get_main_window(), parent) ||
        GetWindowThreadProcessId(parent, nullptr) != GetCurrentThreadId() ||
        width <= 0) {
        throw std::runtime_error("夸克网盘面板的位置无效。");
    }
    RECT client{};
    if (!GetClientRect(parent, &client) || client.right <= 0 || client.bottom <= 0) {
        undock_browser(parent);
        return;
    }
    if (!docked || !docked->window() || docked->parent() != parent) docked = std::make_unique<Browser>(parent);
    docked->dock(width, viewport_width, manager);
}

void undock_browser(HWND parent) {
    // Keep folder and selection when the user collapses the browser.
    if (docked && docked->parent() == parent && docked->window()) docked->collapse_dock();
}

void theme_browser(HWND parent, COLORREF background, COLORREF text, COLORREF accent,
    COLORREF selected, std::string_view font, int points) {
    if (!docked || !docked->window() || docked->parent() != parent || points < 5 || points > 40 ||
        font.empty() || font.size() > 100) return;
    docked->theme(background, text, accent, selected, font, points);
}

#ifdef FOO_QUARK_INTEGRATION_FIXTURE
void fixture_append_import(const GUID& guid, const std::vector<library::TrackRef>& refs) {
    add_to_playlist(guid, refs);
}
#endif

} // namespace foo_quark
