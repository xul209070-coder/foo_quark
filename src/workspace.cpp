#include "playback.h"
#include "audio_cache.h"
#include "music_download.h"
#include "metadata.h"
#include "cue_text.h"
#include "cover_preview.h"
#include "foobox_workspace.h"

#include <commctrl.h>
#include <commdlg.h>

#include <algorithm>
#include <functional>
#include <optional>
#include <unordered_set>
#include <utility>

namespace foo_quark {
namespace {

std::wstring wide(std::string_view value) {
    if (value.empty()) return {};
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), nullptr, 0);
    if (!length) throw std::runtime_error("无法显示无效的 UTF-8 文本。");
    std::wstring text(length, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), text.data(), length);
    return text;
}

std::string utf8(const std::wstring& value) {
    if (value.empty()) return {};
    const int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (!length) throw std::runtime_error("输入包含无效字符。");
    std::string text(length, '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()),
        text.data(), length, nullptr, nullptr);
    return text;
}

std::wstring window_text(HWND window) {
    std::wstring value(static_cast<std::size_t>(GetWindowTextLengthW(window)) + 1, L'\0');
    const int length = GetWindowTextW(window, value.data(), static_cast<int>(value.size()));
    value.resize(length);
    return value;
}

HWND control(HWND owner, LPCWSTR name, LPCWSTR text, DWORD style, int id, DWORD extended = 0) {
    const auto window = CreateWindowExW(extended, name, text, WS_CHILD | WS_VISIBLE | style,
        0, 0, 0, 0, owner, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), core_api::get_my_instance(), nullptr);
    if (!window) throw std::runtime_error("无法建立夸克工作区控件。");
    SendMessageW(window, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
    return window;
}

struct Prompt {
    const wchar_t* title;
    std::wstring text;
    bool password;
};

INT_PTR CALLBACK prompt_proc(HWND dialog, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_INITDIALOG) {
        auto* state = reinterpret_cast<Prompt*>(lp);
        SetWindowLongPtrW(dialog, DWLP_USER, reinterpret_cast<LONG_PTR>(state));
        SetWindowTextW(dialog, state->title);
        const auto edit = GetDlgItem(dialog, 400);
        if (state->password) SendMessageW(edit, EM_SETPASSWORDCHAR, L'●', 0);
        SendMessageW(edit, EM_SETLIMITTEXT, state->password ? 32768 : 256, 0);
        SetWindowTextW(edit, state->text.c_str());
        SendMessageW(edit, EM_SETSEL, 0, -1);
        SetFocus(edit);
        return FALSE;
    }
    if (message == WM_COMMAND && (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)) {
        auto* state = reinterpret_cast<Prompt*>(GetWindowLongPtrW(dialog, DWLP_USER));
        const auto edit = GetDlgItem(dialog, 400);
        if (LOWORD(wp) == IDOK) state->text = window_text(edit);
        SetWindowTextW(edit, L"");
        EndDialog(dialog, LOWORD(wp));
        return TRUE;
    }
    return FALSE;
}

std::optional<std::wstring> prompt(HWND owner, const wchar_t* title, bool password = false, std::wstring value = {}) {
    Prompt state{title, std::move(value), password};
    std::vector<WORD> layout;
    const auto word = [&](WORD value) { layout.push_back(value); };
    const auto dword = [&](DWORD value) { word(LOWORD(value)); word(HIWORD(value)); };
    const auto string = [&](LPCWSTR value) { do { word(*value); } while (*value++); };
    dword(WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_SETFONT | DS_CENTER);
    dword(0);
    word(3); word(0); word(0); word(290); word(48);
    word(0); word(0); word(0);
    word(9); string(L"Segoe UI");
    const auto item = [&](DWORD style, WORD x, WORD y, WORD width, WORD height, WORD id, WORD type, LPCWSTR text) {
        if (layout.size() % 2) word(0);
        dword(WS_CHILD | WS_VISIBLE | WS_TABSTOP | style);
        dword(0);
        word(x); word(y); word(width); word(height); word(id);
        word(0xffff); word(type); string(text); word(0);
    };
    item(WS_BORDER | ES_AUTOHSCROLL | (password ? ES_PASSWORD : 0), 8, 7, 274, 14, 400, 0x81, L"");
    item(BS_DEFPUSHBUTTON, 176, 27, 51, 14, IDOK, 0x80, L"确定");
    item(BS_PUSHBUTTON, 231, 27, 51, 14, IDCANCEL, 0x80, L"取消");
    const auto result = DialogBoxIndirectParamW(core_api::get_my_instance(),
        reinterpret_cast<const DLGTEMPLATE*>(layout.data()), owner, prompt_proc, reinterpret_cast<LPARAM>(&state));
    if (result == IDOK) return std::move(state.text);
    return std::nullopt;
}

bool contains(std::wstring_view text, std::wstring_view term) {
    if (term.empty()) return true;
    return FindNLSStringEx(LOCALE_NAME_USER_DEFAULT, FIND_FROMSTART | NORM_IGNORECASE,
        text.data(), static_cast<int>(text.size()), term.data(), static_cast<int>(term.size()),
        nullptr, nullptr, nullptr, 0) >= 0;
}

enum Command {
    local_music = 100, options, list_select, list_menu, search_tracks, tracks, play, track_menu,
    folder_up, folder_refresh, search_folder, browser, page_prev, page_next, import_selected, status_text, browser_title,
    create_list = 200, rename_list, remove_list, list_up, list_down, backup, restore,
    track_up, track_down, remove_track, category, favorite, move_track, show_all, show_favorites, show_history, add_indexed,
    scan_tags, show_cover,
    cookie_edit, cookie_check, cookie_clear, set_cache, remove_projection, set_network_mode
    , recover_cue
};

constexpr auto window_class = L"FooQuark.Workspace";
constexpr std::size_t folder_page_size = 100;
constexpr std::size_t max_import_directories = 2000;
constexpr std::size_t max_import_tracks = 50000;

std::wstring describe(const library::Track& track) {
    const auto& metadata = track.metadata;
    std::wstring title = wide(metadata.title.empty() ? track.source.path.name : metadata.title);
    if (!metadata.artist.empty()) title += L"  ·  " + wide(metadata.artist);
    if (!metadata.album.empty()) title += L"  ·  " + wide(metadata.album);
    if (!metadata.category.empty()) title += L"  [" + wide(metadata.category) + L"]";
    if (track.favorite) title = L"★  " + title;
    return title;
}

struct Folder {
    std::string id, name;
};

struct Selection {
    std::size_t position;
    library::PlaylistEntry entry;
};

void scan_entry(library::Id list, library::Id id, const library::Source& source, abort_callback& abort) {
    const auto subsongs = metadata::scan_registered(source, abort);
    const auto& path = source.path;
    std::vector<library::TrackRef> refs;
    refs.reserve(subsongs.size());
    auto& library = music_library();
    for (const auto& song : subsongs) {
        refs.emplace_back(library::TrackRef{path.account, path.fid, song.index});
    }
    if (list && id) {
        fb2k::inMainThreadSynchronous([&] {
            foobox::flush_edits();
            library.replace_imported_subsongs(list, id, refs);
            foobox::refresh();
        }, abort);
    }
}

class Workspace {
public:
    void show(library::Id playlist = 0, bool browser_only = false) {
        if (window_) {
            if (playlist) refresh_playlists(playlist);
            SetForegroundWindow(window_);
            return;
        }
        browser_only_ = browser_only;
        WNDCLASSEXW klass{};
        klass.cbSize = sizeof(klass);
        klass.hInstance = core_api::get_my_instance();
        klass.lpfnWndProc = procedure;
        klass.lpszClassName = window_class;
        klass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        klass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        if (!RegisterClassExW(&klass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            throw std::runtime_error("无法注册夸克工作区窗口。");
        }
        const auto owner = core_api::get_main_window();
        const auto window = CreateWindowExW(WS_EX_CONTROLPARENT, window_class,
            browser_only_ ? L"浏览和导入夸克网盘音乐" : L"夸克网盘 · 音乐工作区",
            WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, browser_only_ ? 780 : 1020, 620,
            owner, nullptr, klass.hInstance, this);
        if (!window) throw std::runtime_error("无法打开夸克音乐工作区。");
        refresh_playlists(playlist);
        refresh_browser();
        show_status(drive_client().has_cookie() ? L"点击「刷新」浏览网盘。" : L"在「账户与设置」中登录夸克网盘。");
        ShowWindow(window, SW_SHOWNORMAL);
    }

    void switch_local() {
        auto state = music_library().state();
        state.cloud_workspace = false;
        music_library().save_state(state);
        if (window_) DestroyWindow(window_);
        SetForegroundWindow(core_api::get_main_window());
    }

    void switch_cloud() {
        auto state = music_library().state();
        state.cloud_workspace = true;
        music_library().save_state(state);
        show();
    }

    void close() {
        if (window_) DestroyWindow(window_);
    }

private:
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wp, LPARAM lp) noexcept {
        if (message == WM_NCCREATE) {
            auto* info = reinterpret_cast<CREATESTRUCTW*>(lp);
            auto* self = static_cast<Workspace*>(info->lpCreateParams);
            self->window_ = window;
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        auto* self = reinterpret_cast<Workspace*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (!self) return DefWindowProcW(window, message, wp, lp);
        try {
            return self->message(message, wp, lp);
        } catch (const std::exception& error) {
            self->show_error(error.what());
            return message == WM_CREATE ? -1 : 0;
        }
    }

    LRESULT message(UINT message, WPARAM wp, LPARAM lp) {
        if (message == drag_message_ && drag_message_) return on_drag(*reinterpret_cast<DRAGLISTINFO*>(lp));
        switch (message) {
        case WM_CREATE: create_controls(); return 0;
        case WM_GETMINMAXINFO: {
            auto* info = reinterpret_cast<MINMAXINFO*>(lp);
            info->ptMinTrackSize = {760, 440};
            return 0;
        }
        case WM_SIZE: place(LOWORD(lp), HIWORD(lp)); return 0;
        case WM_COMMAND: execute(LOWORD(wp), HIWORD(wp)); return 0;
        case WM_NCDESTROY: {
            const auto window = std::exchange(window_, nullptr);
            ++serial_;
            busy_ = false;
            return DefWindowProcW(window, message, wp, lp);
        }
        default: return DefWindowProcW(window_, message, wp, lp);
        }
    }

    HWND get(int id) const { return GetDlgItem(window_, id); }

    void create_controls() {
        InitCommonControls();
        const auto button = [&](int id, LPCWSTR title) { control(window_, L"BUTTON", title, WS_TABSTOP, id); };
        button(local_music, browser_only_ ? L"关闭" : L"返回本地音乐");
        button(options, L"账户与设置");
        button(list_menu, L"管理列表 ▾");
        button(play, L"播放");
        button(track_menu, L"曲目操作 ▾");
        button(folder_up, L"上一级");
        button(folder_refresh, L"刷新");
        button(page_prev, L"上一页");
        button(page_next, L"下一页");
        button(import_selected, L"添加选中项");
        control(window_, L"STATIC", L"网盘目录", SS_LEFT, browser_title);
        control(window_, L"STATIC", L"", SS_LEFT, status_text);
        control(window_, L"COMBOBOX", L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, list_select);
        const auto edit_style = ES_AUTOHSCROLL | WS_TABSTOP;
        SendMessageW(control(window_, L"EDIT", L"", edit_style, search_tracks, WS_EX_CLIENTEDGE),
            EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"搜索歌曲、艺术家、专辑或分类"));
        SendMessageW(control(window_, L"EDIT", L"", edit_style, search_folder, WS_EX_CLIENTEDGE),
            EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"在当前网盘目录搜索"));
        const auto list_style = WS_TABSTOP | LBS_NOTIFY | WS_VSCROLL | LBS_NOINTEGRALHEIGHT;
        control(window_, L"LISTBOX", L"", list_style, tracks, WS_EX_CLIENTEDGE);
        control(window_, L"LISTBOX", L"", list_style | LBS_EXTENDEDSEL, browser, WS_EX_CLIENTEDGE);
        drag_message_ = RegisterWindowMessageW(DRAGLISTMSGSTRING);
        MakeDragList(get(tracks));
        if (browser_only_) {
            for (const int id : {play, track_menu, tracks, search_tracks}) ShowWindow(get(id), SW_HIDE);
            SetWindowTextW(get(list_menu), L"备份与恢复 ▾");
        }
    }

    void place(int width, int height) {
        if (width < 320 || height < 160) return;
        const auto move = [&](int id, int x, int y, int w, int h) { MoveWindow(get(id), x, y, w, h, TRUE); };
        const int split = width * 56 / 100;
        move(local_music, 12, 10, 114, 28);
        move(options, width - 118, 10, 106, 28);
        if (browser_only_) {
            move(list_select, 12, 49, width - 154, 280);
            move(list_menu, width - 130, 48, 118, 27);
            move(browser_title, 12, 87, width - 185, 23);
            move(folder_up, width - 166, 82, 72, 27);
            move(folder_refresh, width - 87, 82, 75, 27);
            move(search_folder, 12, 118, width - 24, 26);
            move(browser, 12, 153, width - 24, height - 227);
            move(page_prev, 12, height - 67, 66, 28);
            move(page_next, 84, height - 67, 66, 28);
            move(import_selected, width - 128, height - 67, 116, 28);
            move(status_text, 12, height - 29, width - 24, 20);
            return;
        }
        move(list_select, 12, 49, split - 128, 280);
        move(list_menu, split - 107, 48, 100, 27);
        move(browser_title, split + 14, 55, width - split - 192, 23);
        move(folder_up, width - 166, 48, 72, 27);
        move(folder_refresh, width - 87, 48, 75, 27);
        move(search_tracks, 12, 83, split - 19, 26);
        move(search_folder, split + 12, 83, width - split - 24, 26);
        move(tracks, 12, 118, split - 19, height - 193);
        move(browser, split + 12, 118, width - split - 24, height - 193);
        move(play, 12, height - 67, 75, 28);
        move(track_menu, 96, height - 67, 102, 28);
        move(page_prev, split + 12, height - 67, 66, 28);
        move(page_next, split + 83, height - 67, 66, 28);
        move(import_selected, width - 114, height - 67, 102, 28);
        move(status_text, 12, height - 29, width - 24, 20);
    }

    void show_status(const wchar_t* text) {
        if (window_) SetWindowTextW(get(status_text), text);
    }

    void show_error(const char* error) noexcept {
        try { show_status(wide(error).c_str()); } catch (...) {}
    }

    void popup(int button, std::initializer_list<std::pair<int, const wchar_t*>> commands) {
        const auto menu = CreatePopupMenu();
        if (!menu) return;
        for (const auto& [id, name] : commands) AppendMenuW(menu, MF_STRING, id, name);
        RECT anchor{};
        GetWindowRect(get(button), &anchor);
        const auto selected = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY,
            anchor.left, anchor.bottom, 0, window_, nullptr);
        DestroyMenu(menu);
        if (selected) execute(selected, 0);
    }

    using Job = std::function<std::function<void()>(abort_callback&)>;
    void run(Job job, const char* title) {
        if (busy_) {
            show_status(L"请等待当前操作完成，或在进度窗口取消。");
            return;
        }
        struct Result {
            std::function<void()> commit;
            std::string error;
        };
        const auto result = std::make_shared<Result>();
        const auto serial = serial_;
        auto worker = threaded_process_callback_lambda::create({},
            [job = std::move(job), result](threaded_process_status&, abort_callback& abort) {
                try { result->commit = job(abort); }
                catch (const std::exception& error) { result->error = error.what(); }
            },
            [this, result, serial](auto, bool aborted) {
                if (!window_ || serial != serial_) return;
                busy_ = false;
                if (aborted) { show_status(L"已取消。"); return; }
                if (!result->error.empty()) { show_error(result->error.c_str()); return; }
                try {
                    if (result->commit) result->commit();
                } catch (const std::exception& error) {
                    show_error(error.what());
                }
            });
        busy_ = true;
        try {
            using TP = threaded_process;
            TP::g_run_modeless(worker, TP::flag_show_abort | TP::flag_show_delayed, window_, title);
        } catch (...) {
            busy_ = false;
            throw;
        }
    }

    void refresh_playlists(library::Id chosen = 0) {
        const auto state = music_library().state();
        if (!chosen) chosen = state.playlist_id;
        playlists_ = music_library().playlists();
        const auto combo = get(list_select);
        SendMessageW(combo, CB_RESETCONTENT, 0, 0);
        int row = 0;
        for (std::size_t i = 0; i < playlists_.size(); ++i) {
            const auto text = wide(playlists_[i].name);
            SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
            if (chosen == playlists_[i].id) row = static_cast<int>(i);
        }
        if (playlists_.empty()) {
            SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"创建云端播放列表"));
            active_list_ = 0;
        } else {
            active_list_ = playlists_[row].id;
        }
        SendMessageW(combo, CB_SETCURSEL, row, 0);
        refresh_tracks(chosen == active_list_ ? state.entry_id : 0);
    }

    void refresh_tracks(library::Id chosen = 0) {
        if (browser_only_) return;
        const auto list = get(tracks);
        SendMessageW(list, LB_RESETCONTENT, 0, 0);
        entries_.clear();
        if (view_ == show_all) {
            if (active_list_) entries_ = music_library().playlist_entries(active_list_);
        } else if (view_ == show_favorites) {
            for (auto& item : music_library().search({}, true)) entries_.push_back({0, std::move(item), 0});
        } else {
            for (auto& item : music_library().history(500)) entries_.push_back({0, std::move(item.track), item.subsong});
        }
        const auto term = window_text(get(search_tracks));
        visible_tracks_.clear();
        for (std::size_t i = 0; i < entries_.size(); ++i) {
            const auto text = describe(entries_[i].track);
            if (!contains(text, term) && !contains(wide(entries_[i].track.source.path.name), term)) continue;
            const auto row = SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
            if (row < 0) break;
            visible_tracks_.push_back(i);
            if (chosen && entries_[i].id == chosen) SendMessageW(list, LB_SETCURSEL, row, 0);
        }
    }

    std::optional<Selection> selected_track() const {
        const auto row = SendMessageW(get(tracks), LB_GETCURSEL, 0, 0);
        if (row < 0 || static_cast<std::size_t>(row) >= visible_tracks_.size()) return {};
        const auto index = visible_tracks_[row];
        return Selection{index, entries_[index]};
    }

    void save_selection() {
        if (view_ != show_all || browser_only_) return;
        auto state = music_library().state();
        state.playlist_id = active_list_;
        const auto selection = selected_track();
        state.entry_id = selection ? selection->entry.id : 0;
        music_library().save_state(state);
    }

    void move_selection(std::size_t from, std::size_t to) {
        if (view_ != show_all || from >= entries_.size() || to >= entries_.size()) return;
        const auto entry = entries_[from].id;
        music_library().move_entry(active_list_, entry, to);
        refresh_tracks(entry);
        save_selection();
    }

    LRESULT on_drag(const DRAGLISTINFO& info) {
        if (view_ != show_all) return FALSE;
        const auto list = get(tracks);
        const int row = LBItemFromPt(list, info.ptCursor, info.uNotification == DL_DRAGGING);
        if (info.uNotification == DL_BEGINDRAG) {
            dragged_ = row;
            return dragged_ >= 0;
        }
        if (info.uNotification == DL_DRAGGING) {
            DrawInsert(window_, list, row);
            return row >= 0 ? DL_MOVECURSOR : DL_STOPCURSOR;
        }
        DrawInsert(window_, list, -1);
        if (info.uNotification == DL_DROPPED && row >= 0 && dragged_ >= 0 &&
            static_cast<std::size_t>((std::max)(row, dragged_)) < visible_tracks_.size()) {
            move_selection(visible_tracks_[dragged_], visible_tracks_[row]);
        }
        dragged_ = -1;
        return 0;
    }

    void refresh_browser() {
        const auto list = get(browser);
        SendMessageW(list, LB_RESETCONTENT, 0, 0);
        visible_files_.clear();
        const auto term = window_text(get(search_folder));
        std::vector<std::size_t> matches;
        for (std::size_t i = 0; i < files_.size(); ++i) {
            if ((files_[i].folder || library::is_music_filename(files_[i].name)) && contains(wide(files_[i].name), term)) {
                matches.push_back(i);
            }
        }
        const auto pages = (std::max)(std::size_t{1}, (matches.size() + folder_page_size - 1) / folder_page_size);
        page_ = (std::min)(page_, pages - 1);
        const auto begin = page_ * folder_page_size;
        const auto end = (std::min)(begin + folder_page_size, matches.size());
        for (auto i = begin; i < end; ++i) {
            const auto index = matches[i];
            const auto& file = files_[index];
            const auto text = (file.folder ? L"▸  " : L"    ") + wide(file.name);
            SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
            visible_files_.push_back(index);
        }
        const auto title = wide(folders_.back().name) + L"  ·  " + std::to_wstring(page_ + 1) + L"/" + std::to_wstring(pages);
        SetWindowTextW(get(browser_title), title.c_str());
        EnableWindow(get(page_prev), page_ > 0);
        EnableWindow(get(page_next), page_ + 1 < pages);
        EnableWindow(get(folder_up), folders_.size() > 1);
    }

    void load(std::vector<Folder> folders) {
        run([this, folders = std::move(folders)](abort_callback& abort) mutable {
            auto files = drive_client().list(folders.back().id, [&] { return abort.is_aborting(); });
            return [this, files = std::move(files), folders = std::move(folders)]() mutable {
                files_ = std::move(files);
                folders_ = std::move(folders);
                page_ = 0;
                SetWindowTextW(get(search_folder), L"");
                refresh_browser();
                show_status(L"已更新浏览目录。");
            };
        }, "正在读取夸克目录");
    }

    void import() {
        if (!active_list_) { show_status(L"请先创建云端播放列表。"); return; }
        std::vector<quark::File> files;
        for (std::size_t i = 0; i < visible_files_.size(); ++i) {
            if (SendMessageW(get(browser), LB_GETSEL, i, 0) > 0) files.push_back(files_[visible_files_[i]]);
        }
        if (files.empty()) return;
        const auto list = active_list_;
        const auto parent = folders_.back().id;
        run([this, files = std::move(files), list, parent](abort_callback& abort) mutable {
            const auto cancel = [&] { return abort.is_aborting(); };
            const auto account = drive_client().account_id();
            std::unordered_set<std::string> visited;
            std::vector<library::Source> sources;
            const auto gather = [&](const auto& self, const quark::File& file, const std::string& directory, unsigned depth) -> void {
                abort.check();
                if (file.folder) {
                    if (!visited.insert(file.id).second) return;
                    if (depth > 200 || visited.size() > max_import_directories) throw std::runtime_error("所选目录超过单次导入上限。");
                    for (const auto& child : drive_client().list(file.id, cancel)) self(self, child, file.id, depth + 1);
                } else if (file.size && file.size <= INT64_MAX && file.modified <= INT64_MAX && library::is_music_filename(file.name)) {
                    if (sources.size() >= max_import_tracks) throw std::runtime_error("所选音乐超过单次导入上限。");
                    sources.push_back({{account, file.id, file.name}, directory,
                        static_cast<std::int64_t>(file.size), static_cast<std::int64_t>(file.modified)});
                }
            };
            for (const auto& file : files) gather(gather, file, parent, 0);
            unsigned cue_rejected = 0;
            std::string cue_error;
            std::vector<library::Source> ready;
            ready.reserve(sources.size());
            for (auto& source : sources) {
                abort.check();
                if (cue::is_cue_filename(source.path.name)) {
                    try {
                        music_library().store_cue(*metadata::prepare_cue(source, abort));
                    } catch (const exception_aborted&) {
                        throw;
                    } catch (const std::exception& error) {
                        ++cue_rejected;
                        cue_error = error.what();
                        continue;
                    }
                }
                ready.push_back(std::move(source));
            }
            sources = std::move(ready);
            abort.check();
            std::vector<library::Id> ids;
            fb2k::inMainThreadSynchronous([&] {
                foobox::flush_edits();
                ids = music_library().add_tracks(list, sources);
                foobox::refresh();
            }, abort);
            unsigned tags_pending = 0;
            for (std::size_t i = 0; i < sources.size(); ++i) {
                if (abort.is_aborting()) { tags_pending += static_cast<unsigned>(sources.size() - i); break; }
                try {
                    scan_entry(list, ids[i], sources[i], abort);
                } catch (const exception_io_net_credentials&) {
                    tags_pending += static_cast<unsigned>(sources.size() - i);
                    break;
                } catch (const exception_io_net&) {
                    tags_pending += static_cast<unsigned>(sources.size() - i);
                    break;
                } catch (const std::exception&) {
                    ++tags_pending;
                }
            }
            return [this, list, tags_pending, cue_rejected, cue_error = std::move(cue_error), ids = std::move(ids)]() {
                if (list == active_list_) refresh_tracks(ids.empty() ? 0 : ids.front());
                auto message = L"已导入 " + std::to_wstring(ids.size()) + L" 个音乐文件。";
                if (tags_pending) message += L" 待读取标签：" + std::to_wstring(tags_pending) + L"。";
                if (cue_rejected) message += L" CUE 导入失败 " + std::to_wstring(cue_rejected) + L" 个。 " + wide(cue_error);
                show_status(message.c_str());
                save_selection();
            };
        }, "正在导入夸克音乐");
    }

    void change_cookie() {
        if (busy_) return;
        auto value = prompt(window_, L"输入夸克 Cookie", true);
        if (!value) return;
        auto cookie = utf8(*value);
        SecureZeroMemory(value->data(), value->size() * sizeof(wchar_t));
        run([this, cookie = std::move(cookie)](abort_callback& abort) mutable {
            drive_client().set_cookie(std::move(cookie), [&] { return abort.is_aborting(); });
            audio_cache().clear();
            return [this] { load({{"0", "网盘根目录"}}); };
        }, "正在验证夸克登录");
    }

    void save_backup(bool exporting) {
        wchar_t filename[32768]{};
        OPENFILENAMEW config{};
        config.lStructSize = sizeof(config);
        config.hwndOwner = window_;
        config.lpstrFilter = L"夸克工作区备份 (*.sqlite3)\0*.sqlite3\0";
        config.lpstrDefExt = L"sqlite3";
        config.lpstrFile = filename;
        config.nMaxFile = static_cast<DWORD>(std::size(filename));
        config.Flags = OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST | (exporting ? 0 : OFN_FILEMUSTEXIST);
        if (!(exporting ? GetSaveFileNameW(&config) : GetOpenFileNameW(&config))) return;
        if (!exporting && MessageBoxW(window_, L"用该备份替换当前夸克工作区？",
            L"恢复备份", MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) != IDYES) return;
        run([this, path = std::filesystem::path(filename), exporting](abort_callback& abort) {
            abort.check();
            fb2k::inMainThreadSynchronous([&] {
                foobox::flush_edits();
                if (exporting) music_library().backup(path);
                else {
                    music_library().restore(path);
                    foobox::refresh();
                }
            }, abort);
            return [this, exporting] {
                if (!exporting) refresh_playlists();
                show_status(exporting ? L"备份已保存。" : L"备份已恢复。");
            };
        }, exporting ? "正在备份工作区" : "正在恢复工作区");
    }

    void select_list() {
        const auto row = SendMessageW(get(list_select), CB_GETCURSEL, 0, 0);
        if (row < 0 || static_cast<std::size_t>(row) >= playlists_.size()) return;
        active_list_ = playlists_[row].id;
        view_ = show_all;
        refresh_tracks();
        save_selection();
    }

    void rename_or_create(bool create) {
        const auto it = std::find_if(playlists_.begin(), playlists_.end(), [&](const auto& item) { return item.id == active_list_; });
        if (!create && it == playlists_.end()) return;
        const auto value = prompt(window_, create ? L"新建云端播放列表" : L"重命名播放列表", false, create ? L"" : wide(it->name));
        if (!value) return;
        if (create) active_list_ = music_library().create_playlist(utf8(*value));
        else music_library().rename_playlist(active_list_, utf8(*value));
        view_ = show_all;
        refresh_playlists(active_list_);
        save_selection();
    }

    void shift_list(bool up) {
        const auto row = SendMessageW(get(list_select), CB_GETCURSEL, 0, 0);
        const auto destination = row + (up ? -1 : 1);
        if (!active_list_ || destination < 0 || static_cast<std::size_t>(destination) >= playlists_.size()) return;
        music_library().move_playlist(active_list_, destination);
        refresh_playlists(active_list_);
    }

    void file_open() {
        const auto caret = SendMessageW(get(browser), LB_GETCARETINDEX, 0, 0);
        if (caret < 0 || static_cast<std::size_t>(caret) >= visible_files_.size()) return;
        const auto& file = files_[visible_files_[caret]];
        if (file.folder) {
            auto next = folders_;
            next.push_back({file.id, file.name});
            load(std::move(next));
        } else {
            import();
        }
    }

    void track_action(int id) {
        const auto selected = selected_track();
        if (!selected) return;
        const auto& entry = selected->entry;
        const auto& path = entry.track.source.path;
        switch (id) {
        case play: save_selection(); play_entries(entries_, selected->position); break;
        case track_up:
            if (selected->position > 0) move_selection(selected->position, selected->position - 1);
            break;
        case track_down: move_selection(selected->position, selected->position + 1); break;
        case remove_track:
            if (view_ == show_all) { music_library().remove_entries(active_list_, {entry.id}); refresh_tracks(); save_selection(); }
            break;
        case favorite:
            music_library().set_favorite(path.account, path.fid, !entry.track.favorite);
            refresh_tracks(entry.id);
            break;
        case category: {
            const auto value = prompt(window_, L"设置曲目分类", false, wide(entry.track.metadata.category));
            if (value) { music_library().set_category(path.account, path.fid, utf8(*value)); refresh_tracks(entry.id); }
            break;
        }
        case move_track: {
            if (view_ != show_all) return;
            const auto value = prompt(window_, L"输入目标云端播放列表的名称");
            if (!value) return;
            const auto name = utf8(*value);
            const auto other = std::find_if(playlists_.begin(), playlists_.end(),
                [&](const auto& item) { return item.name == name && item.id != active_list_; });
            if (other == playlists_.end()) { show_status(L"未找到该名称的其他云端列表。"); return; }
            music_library().move_entries(active_list_, other->id, {entry.id});
            refresh_tracks();
            save_selection();
            break;
        }
        case add_indexed:
            if (active_list_) {
                music_library().add_entries(active_list_, {{path.account, path.fid, entry.subsong}});
                view_ = show_all;
                refresh_tracks();
            }
            break;
        case scan_tags: {
            const auto list = view_ == show_all ? active_list_ : 0;
            run([this, list, entry](abort_callback& abort) {
                scan_entry(list, entry.id, entry.track.source, abort);
                return [this, entry] { refresh_tracks(entry.id); show_status(L"已读取标签和分轨。"); };
            }, "正在读取音乐标签");
            break;
        }
        case show_cover:
            run([this, source = entry.track.source](abort_callback& abort) {
                auto bytes = metadata::front_cover(source, abort);
                return [this, bytes = std::move(bytes)] {
                    if (bytes.empty()) show_status(L"未找到可显示的嵌入式封面。");
                    else show_cover_preview(window_, bytes);
                };
            }, "正在读取专辑封面");
            break;
        }
    }

    void execute(int id, int notification) {
        switch (id) {
        case local_music: if (browser_only_) close(); else switch_local(); break;
        case options: popup(options, {{cookie_edit, L"输入或更新 Cookie…"}, {cookie_check, L"检测登录状态"},
            {cookie_clear, L"清除 Cookie"}, {set_cache, L"设置音频内存缓存…"}, {set_network_mode, L"设置网络性能档位…"},
            {remove_projection, L"移除宿主夸克播放列表"}, {recover_cue, L"补齐已解析 CUE 分轨"}}); break;
        case list_menu:
            if (browser_only_) popup(list_menu, {{backup, L"导出工作区备份…"}, {restore, L"从备份恢复…"}});
            else popup(list_menu, {{create_list, L"新建列表…"}, {rename_list, L"重命名…"}, {remove_list, L"删除列表…"},
                {list_up, L"列表上移"}, {list_down, L"列表下移"}, {backup, L"导出工作区备份…"}, {restore, L"从备份恢复…"}});
            break;
        case track_menu: popup(track_menu, {{track_up, L"上移"}, {track_down, L"下移"}, {move_track, L"移动到列表…"},
            {remove_track, L"从列表移除"}, {category, L"设置分类…"}, {favorite, L"切换收藏"},
            {scan_tags, L"读取标签和分轨"}, {show_cover, L"查看专辑封面"},
            {show_all, L"查看当前列表"}, {show_favorites, L"查看收藏"}, {show_history, L"查看播放历史"},
            {add_indexed, L"复制选中曲目到当前列表"}}); break;
        case cookie_edit: change_cookie(); break;
        case cookie_check:
            run([this](abort_callback& abort) -> std::function<void()> {
                drive_client().check([&] { return abort.is_aborting(); });
                return [this] { show_status(L"夸克登录有效。"); };
            }, "正在检测夸克登录");
            break;
        case cookie_clear:
            if (busy_) return;
            drive_client().clear_cookie();
            audio_cache().clear();
            folders_ = {{"0", "网盘根目录"}};
            files_.clear();
            refresh_browser();
            show_status(L"已清除 Cookie。");
            break;
        case set_network_mode: {
            const auto value = prompt(window_, L"网络档位：0 original / 1 music-balanced / 2 music-high", false,
                std::to_wstring(static_cast<unsigned>(music_download().mode())));
            if (!value) break;
            if (value->size() != 1 || value->front() < L'0' || value->front() > L'2') {
                show_status(L"请输入 0、1 或 2。");
                break;
            }
            configure_music_download(static_cast<NetworkMode>(value->front() - L'0'));
            show_status(L"网络档位已保存。");
            break;
        }
        case recover_cue: {
            if (!active_list_) { show_status(L"请先选择云端播放列表。"); break; }
            run([this](abort_callback& abort) {
                const auto recovery = music_library().cue_recovery_candidates(active_list_);
                if (recovery.tracks.empty()) {
                    return std::function<void()>([this, recovery] {
                        show_status(recovery.stale_sheets ? L"没有可补入的 CUE 分轨，仍有 CUE 快照过期。" :
                            L"当前云端歌单已经包含已解析的 CUE 分轨。");
                    });
                }
                const auto refs = recovery.tracks;
                return std::function<void()>([this, refs = std::move(refs), recovery] {
                    const auto ids = music_library().add_entries(active_list_, refs);
                    foobox::refresh();
                    show_status((L"已补入 " + std::to_wstring(ids.size()) + L" 条 CUE 分轨。" +
                        (recovery.stale_sheets ? L" 仍有 CUE 需要重试解析。" : L"")).c_str());
                });
            }, "正在补齐已解析 CUE 分轨");
            break;
        }
        case set_cache: {
            auto state = music_library().state();
            const auto value = prompt(window_, L"内存缓存上限 MiB（0 表示禁用）", false, std::to_wstring(state.cache_mib));
            if (!value) break;
            std::size_t length = 0;
            const auto mib = std::stoul(*value, &length);
            if (length != value->size() || mib > 4096) { show_status(L"请输入 0 到 4096 的整数。"); break; }
            state.cache_mib = static_cast<std::uint32_t>(mib);
            music_library().save_state(state);
            audio_cache().set_limit_mib(state.cache_mib);
            show_status(L"已保存内存缓存设置。");
            break;
        }
        case remove_projection: remove_playback_playlist(); show_status(L"已清理组件的宿主播放列表。"); break;
        case list_select: if (notification == CBN_SELCHANGE) select_list(); break;
        case create_list: rename_or_create(true); break;
        case rename_list: rename_or_create(false); break;
        case remove_list:
            if (active_list_ && MessageBoxW(window_, L"删除此云端播放列表？", L"删除播放列表",
                MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) == IDYES) {
                music_library().remove_playlist(active_list_);
                view_ = show_all;
                refresh_playlists();
                save_selection();
            }
            break;
        case list_up: shift_list(true); break;
        case list_down: shift_list(false); break;
        case backup: save_backup(true); break;
        case restore: save_backup(false); break;
        case folder_up:
            if (folders_.size() > 1) { auto parent = folders_; parent.pop_back(); load(std::move(parent)); }
            break;
        case folder_refresh: load(folders_); break;
        case page_prev: if (page_) --page_; refresh_browser(); break;
        case page_next: ++page_; refresh_browser(); break;
        case search_folder: if (notification == EN_CHANGE) { page_ = 0; refresh_browser(); } break;
        case search_tracks: if (notification == EN_CHANGE) { const auto selected = selected_track(); refresh_tracks(selected ? selected->entry.id : 0); } break;
        case browser: if (notification == LBN_DBLCLK) file_open(); break;
        case import_selected: import(); break;
        case tracks:
            if (notification == LBN_DBLCLK) track_action(play);
            if (notification == LBN_SELCHANGE) save_selection();
            break;
        case show_all: case show_favorites: case show_history:
            view_ = id;
            refresh_tracks();
            show_status(id == show_all ? L"正在查看云端播放列表。" : id == show_favorites ? L"正在查看收藏。" : L"正在查看播放历史。");
            break;
        default: track_action(id); break;
        }
    }

    HWND window_ = nullptr;
    UINT drag_message_ = 0;
    unsigned serial_ = 0;
    bool busy_ = false;
    bool browser_only_ = false;
    int dragged_ = -1;
    int view_ = show_all;
    library::Id active_list_ = 0;
    std::size_t page_ = 0;
    std::vector<Folder> folders_{{"0", "网盘根目录"}};
    std::vector<quark::File> files_;
    std::vector<library::Playlist> playlists_;
    std::vector<library::PlaylistEntry> entries_;
    std::vector<std::size_t> visible_files_, visible_tracks_;
};

Workspace workspace;

constexpr GUID group_id = {0x402c1ac1, 0xabfc, 0x4fda, {0x85, 0xff, 0xeb, 0x40, 0x35, 0x4b, 0xba, 0x82}};
constexpr GUID cloud_id = {0xfa18d1b2, 0x35de, 0x4eef, {0xb2, 0x06, 0x87, 0x05, 0x86, 0x30, 0x08, 0x16}};
constexpr GUID local_id = {0x095759ad, 0xd092, 0x41de, {0x88, 0x30, 0x00, 0xc6, 0x11, 0x45, 0x89, 0x67}};
constexpr GUID bridge_id = {0xa8da5e6f, 0x9b6b, 0x4863, {0x86, 0xae, 0xc1, 0x73, 0x0d, 0x51, 0x15, 0x8b}};
constexpr GUID detach_id = {0xc7191f1b, 0xb01a, 0x4ab6, {0x8d, 0xb4, 0x1b, 0xe9, 0x95, 0x19, 0x35, 0xf2}};
static mainmenu_group_popup_factory workspace_group(group_id, mainmenu_groups::view,
    mainmenu_commands::sort_priority_dontcare, "音乐来源");

class WorkspaceCommands : public mainmenu_commands {
public:
    t_uint32 get_command_count() override { return 4; }
    GUID get_command(t_uint32 index) override {
        constexpr GUID ids[] = {local_id, cloud_id, bridge_id, detach_id};
        return ids[index];
    }
    void get_name(t_uint32 index, pfc::string_base& out) override {
        constexpr const char* labels[] = {"本地音乐", "浏览夸克网盘", "应用 foobox 操作", "清理 foobox 夸克列表"};
        out = labels[index];
    }
    bool get_description(t_uint32 index, pfc::string_base& out) override {
        constexpr const char* descriptions[] = {"返回本地播放列表。", "浏览目录、导入音乐和管理账号。",
            "接收 foobox 播放列表界面的操作。", "回滚前移除组件生成的宿主列表并保留 SQLite 数据。"};
        out = descriptions[index];
        return true;
    }
    GUID get_parent() override { return group_id; }
    void execute(t_uint32 index, service_ptr_t<service_base>) override {
        try {
            if (index == 3) foobox::detach();
            else if (index == 2) foobox::apply_command([](library::Id id) { workspace.show(id, true); });
            else if (index && foobox::enabled()) workspace.show(0, true);
            else if (index) workspace.switch_cloud();
            else workspace.switch_local();
        } catch (const std::exception& error) {
            popup_message::g_show(error.what(), "夸克网盘");
        }
    }
};

class WorkspaceLifecycle : public initquit {
public:
    void on_init() override {
        if (foobox::enabled()) return;
        const auto path = data_directory() / L"library.sqlite3";
        std::error_code error;
        if (!std::filesystem::is_regular_file(path, error)) return;
        fb2k::inMainThread([] {
            try {
                if (music_library().state().cloud_workspace) workspace.show();
            } catch (const std::exception&) {
                console::print("foo_quark: 无法恢复夸克工作区。");
            }
        });
    }

    void on_quit() override { workspace.close(); }
};

static mainmenu_commands_factory_t<WorkspaceCommands> workspace_commands;
static initquit_factory_t<WorkspaceLifecycle> workspace_lifecycle;

}  // namespace
}  // namespace foo_quark
