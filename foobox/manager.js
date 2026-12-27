// Included by the existing foobox playlist manager after its callback definitions.
(function (workspace) {
    var property = "foo_quark.workspace";
    var pendingSwitch = false;
    var switching = false;
    var pressed = false;
    var refreshTimer = 0;
    var lastDropLayout = "";
    var browserButtonWidth = function () { return Math.min(z(36), Math.max(0, Math.floor(ww / 3))); };
    var integrationReady = workspace.enabled;
    var original = {
        metrics: get_metrics,
        paint: on_paint,
        down: on_mouse_lbtn_down,
        up: on_mouse_lbtn_up,
        doubleClick: on_mouse_lbtn_dblclk,
        right: on_mouse_rbtn_up,
        keys: on_key_down,
        notify: on_notify_data,
        playlistSwitch: on_playlist_switch,
        playlistsChanged: on_playlists_changed,
        search: g_onSearch,
        unload: on_script_unload,
        menu: brw.context_menu,
        rename: brw.callRename
    };

    var sources = {
        local: { guid: "", filter: "", search: "", row: 0 },
        cloud: { guid: "", filter: "", search: "", row: 0 }
    };
    var hasSavedView = false;
    var savedMode = "local";
    try {
        var stored = JSON.parse(window.GetProperty(property, "{}"));
        ["local", "cloud"].forEach(function (mode) {
            var item = stored[mode];
            if (item && typeof item.guid === "string" && typeof item.filter === "string" && Number.isFinite(item.row)) {
                sources[mode] = { guid: item.guid, filter: item.filter,
                    search: typeof item.search === "string" ? item.search : "", row: item.row };
                hasSavedView = true;
            }
        });
        if (stored.mode === "cloud") savedMode = "cloud";
    } catch (error) {
    }

    function height() { return workspace.enabled ? Math.max(z(27), 25) : 0; }
    function inTabs(y) { return workspace.enabled && y >= ppt.headerBarHeight - height() && y < ppt.headerBarHeight; }

    function paintTabs(gr) {
        var top = ppt.headerBarHeight - height();
        var tabsWidth = ww - browserButtonWidth();
        var left = Math.floor(tabsWidth / 2);
        gr.FillSolidRect(0, top, ww, height(), g_color_normal_bg);
        gr.FillSolidRect(workspace.mode === "cloud" ? left : 0, top,
            workspace.mode === "cloud" ? tabsWidth - left : left, height(), g_color_selected_bg);
        gr.DrawLine(0, ppt.headerBarHeight - 1, ww, ppt.headerBarHeight - 1, 1, g_color_line_div);
        gr.GdiDrawText("本地音乐", g_font, g_color_normal_txt, 0, top, left, height(), cc_txt);
        gr.GdiDrawText("夸克网盘", g_font, g_color_normal_txt, left, top, tabsWidth - left, height(), cc_txt);
        if (tabsWidth < ww) {
            gr.DrawLine(tabsWidth, top + 3, tabsWidth, top + height() - 3, 1, g_color_line_div);
            gr.GdiDrawText("浏览", g_font, g_color_highlight, tabsWidth, top, ww - tabsWidth, height(), cc_txt);
        }
    }

    function capture() {
        var active = plman.ActivePlaylist;
        var source = sources[workspace.mode];
        if (workspace.visible(active)) source.guid = workspace.guid(active);
        source.filter = g_filterbox.inputbox.text || "";
        source.search = g_searchbox.inputbox.text || "";
        source.row = Math.max(0, scroll / Math.max(1, ppt.rowHeight));
    }

    function persist() {
        window.SetProperty(property, JSON.stringify({ mode: workspace.mode, local: sources.local, cloud: sources.cloud }));
    }

    function find(id) { return id ? plman.FindByGUID(id) : -1; }

    function restoreSearch(text) {
        var previous = g_searchbox.inputbox;
        previous.on_focus(false);
        g_searchbox.on_init();
        var box = g_searchbox.inputbox;
        box.setSize(previous.w, previous.h);
        box.text = box.prev_text = text;
        box.Cpos = text.length;
        oldsearch = oldpid = 0;
        if (ww && wh) g_searchbox.repaint();
    }

    function showMode(mode, restore) {
        if (!workspace.enabled) return;
        if (!restore && mode === workspace.mode) return;
        if (!restore) capture();
        workspace.mode = mode;
        var source = sources[mode];
        brw.inputboxID = -1;
        brw.actionRows = [];
        brw.activeRow = -1;
        filter_text = source.filter;
        g_filterbox.inputbox.text = source.filter;
        if (g_filterbox.inputbox.repaint) g_filterbox.inputbox.repaint();
        restoreSearch(source.search);
        var target = find(source.guid);
        if (!workspace.visible(target)) target = workspace.first();
        if (target < 0 && mode === "cloud") target = workspace.emptyIndex();
        switching = true;
        try {
            window.NotifyOthers("foo_quark.workspace.changed", mode);
            if (target >= 0 && plman.ActivePlaylist !== target) plman.ActivePlaylist = target;
            brw.populate(false, false);
            brw.activeRow = brw.getRowIdFromIdx(target);
            scroll = scroll_ = check_scroll(source.row * ppt.rowHeight);
            brw.getlimits();
            brw.scrollbar.updateScrollbar();
            brw.repaint();
        } finally {
            switching = false;
        }
        capture();
        persist();
        savedMode = workspace.mode;
        window.Repaint();
    }

    function updateMembership() {
        if (!workspace.refresh()) return;
        if (integrationReady !== workspace.enabled) {
            integrationReady = workspace.enabled;
            if (!workspace.enabled) workspace.mode = "local";
            get_metrics();
            if (ww && wh) on_size();
            if (workspace.enabled && (savedMode === "cloud" || hasSavedView)) {
                showMode(savedMode, true);
                return;
            }
        }
        brw.populate(true, false);
        if (workspace.enabled) {
            window.NotifyOthers("foo_quark.workspace.changed", workspace.mode);
            if (workspace.mode === "cloud" && !workspace.visible(plman.ActivePlaylist) &&
                plman.ActivePlaylist !== workspace.emptyIndex()) showMode("cloud", true);
        }
    }

    function popupError(message) {
        if (message) fb.ShowPopupMessage(message, "夸克网盘");
    }

    function run(operation, fields) {
        var result;
        try { result = workspace.command(operation, fields); }
        catch (error) { result = { error: "无法执行夸克工作区操作。" }; }
        if (result.error) {
            popupError(result.error);
            return false;
        }
        brw.populate(true, false);
        window.NotifyOthers("foo_quark.workspace.changed", workspace.mode);
        var active = find(result.selected);
        if (workspace.visible(active, "cloud")) {
            plman.ActivePlaylist = active;
        } else if (!workspace.visible(plman.ActivePlaylist, "cloud")) {
            var replacement = workspace.first("cloud");
            if (replacement < 0) replacement = workspace.emptyIndex();
            if (replacement >= 0) plman.ActivePlaylist = replacement;
        }
        brw.activeRow = brw.getRowIdFromIdx(plman.ActivePlaylist);
        capture();
        persist();
        return true;
    }

    function input(prompt, value) {
        try { return utils.InputBox(window.ID, prompt, "夸克网盘", value, true).trim(); }
        catch (error) { return ""; }
    }

    function newPlaylist() {
        var name = input("新建播放列表", "");
        if (name) run("create", { name: name });
    }

    function rename(index) {
        if (!workspace.isCloud(index)) return;
        var previous = plman.GetPlaylistName(index);
        var name = input("重命名播放列表", previous);
        if (name && name !== previous) run("rename", { guid: workspace.guid(index), name: name });
    }

    function remove(indices) {
        var ids = indices.filter(workspace.isCloud).map(workspace.guid);
        if (!ids.length) return;
        HtmlDialog("删除播放列表", "确定删除选中的 " + ids.length + " 个夸克播放列表？", "是", "否", function (status, confirmed) {
            if (confirmed && workspace.mode === "cloud") run("remove", { guids: ids });
        });
    }

    function selectedIndices() {
        var rows = brw.actionRows.length ? brw.actionRows : [brw.activeRow];
        return rows.filter(function (row) { return row >= 0 && row < brw.rows.length; })
            .map(function (row) { return brw.rows[row].idx; });
    }

    workspace.managerCreate = newPlaylist;
    workspace.managerReorder = function (rows, targetRow) {
        if (targetRow < 0 || targetRow >= brw.rows.length || !rows.length) return;
        var target = brw.rows[targetRow].idx;
        if (!workspace.isCloud(target)) return;
        var order = [];
        for (var index = 0; index < plman.PlaylistCount; ++index) {
            if (workspace.visible(index, "cloud")) order.push(workspace.guid(index));
        }
        var selected = rows.filter(function (row) { return brw.rows[row] && workspace.isCloud(brw.rows[row].idx); })
            .map(function (row) { return workspace.guid(brw.rows[row].idx); });
        var targetId = workspace.guid(target);
        if (!selected.length || selected.indexOf(targetId) >= 0) return;
        var down = targetRow > rows[0];
        var remaining = order.filter(function (id) { return selected.indexOf(id) < 0; });
        remaining.splice.apply(remaining, [remaining.indexOf(targetId) + (down ? 1 : 0), 0].concat(selected));
        run("reorder", { guids: remaining });
    };

    get_metrics = function () {
        original.metrics();
        ppt.headerBarHeight += height();
    };
    on_paint = function (gr) {
        original.paint(gr);
        if (workspace.enabled && ww) paintTabs(gr);
        if (workspace.enabled && ww && brw.h > 0) {
            var targets = [];
            var first = Math.max(0, Math.floor(scroll_ / ppt.rowHeight));
            for (var i = first; i < brw.rows.length; ++i) {
                var rowY = Math.round(brw.y + i * ppt.rowHeight - scroll_);
                if (rowY >= brw.y + brw.h) break;
                var index = brw.rows[i].idx;
                if (!brw.rows[i].isAutoPlaylist && !plman.IsPlaylistLocked(index)) {
                    targets.push([workspace.guid(index), 0, Math.ceil(Math.max(brw.y, rowY)),
                        Math.floor(ww), Math.floor(Math.min(brw.y + brw.h, rowY + ppt.rowHeight))]);
                }
            }
            var layout = JSON.stringify({ hwnd: window.ID, targets: targets });
            if (layout !== lastDropLayout &&
                utils.WriteTextFile(fb.ProfilePath + "foo_quark\\foobox-drop-layout.json", layout, false, 65001)) {
                lastDropLayout = layout;
            }
        }
    };
    on_mouse_lbtn_down = function (x, y) {
        if (inTabs(y)) { pressed = true; return; }
        original.down(x, y);
    };
    on_mouse_lbtn_up = function (x, y) {
        if (pressed) {
            pressed = false;
            if (inTabs(y)) {
                var tabsWidth = ww - browserButtonWidth();
                if (x >= tabsWidth) window.NotifyOthers("foo_quark.browser.toggle", true);
                else showMode(x >= tabsWidth / 2 ? "cloud" : "local", false);
            }
            return;
        }
        original.up(x, y);
    };
    on_mouse_lbtn_dblclk = function (x, y, mask) {
        if (!inTabs(y)) original.doubleClick(x, y, mask);
    };
    on_mouse_rbtn_up = function (x, y) {
        if (inTabs(y)) return true;
        return original.right(x, y);
    };
    on_key_down = function (key) {
        if (workspace.mode === "cloud" && key === VK_DELETE && GetKeyboardMask() === KMask.none &&
            !(ppt.showFilter && g_filterbox.inputbox.edit)) { remove(selectedIndices()); return; }
        original.keys(key);
    };
    g_onSearch = function () {
        if (workspace.mode !== "cloud") return original.search();
        if (!workspace.visible(plman.ActivePlaylist, "cloud")) return;
        var source = ppts.source;
        try {
            ppts.source = 1;
            return original.search();
        } finally {
            ppts.source = source;
        }
    };
    brw.callRename = function (row, index, auto) {
        if (workspace.mode === "cloud") rename(index);
        else original.rename.call(brw, row, index, auto);
    };
    brw.context_menu = function (x, y, row, settings) {
        if (workspace.mode !== "cloud") return original.menu.call(brw, x, y, row, settings);
        var index = row != null && brw.rows[row] ? brw.rows[row].idx : plman.ActivePlaylist;
        var hasList = workspace.isCloud(index);
        var menu = window.CreatePopupMenu();
        menu.AppendMenuItem(MF_STRING, 1, "新建播放列表");
        menu.AppendMenuItem(hasList ? MF_STRING : MF_GRAYED, 2, "重命名");
        menu.AppendMenuItem(hasList ? MF_STRING : MF_GRAYED, 3, "删除播放列表");
        menu.AppendMenuSeparator();
        menu.AppendMenuItem(MF_STRING, 4, "浏览夸克网盘…");
        menu.AppendMenuItem(MF_STRING, 5, "展开或收起网盘面板");
        menu.AppendMenuItem(hasList ? MF_STRING : MF_GRAYED, 6, "按专辑、碟号和曲号整理");
        var result = menu.TrackPopupMenu(x, y);
        if (result === 1) newPlaylist();
        if (result === 2) rename(index);
        if (result === 3 && hasList) remove([index]);
        if (result === 4) run("browse", { guid: hasList ? workspace.guid(index) : "" });
        if (result === 5) window.NotifyOthers("foo_quark.browser.toggle", true);
        if (result === 6 && hasList) run("sort_album", { guid: workspace.guid(index) });
    };
    var originalDrop = on_drag_drop;
    on_drag_drop = function (action, x, y, mask) {
        if (workspace.mode === "cloud") {
            action.Effect = 0;
            on_drag_leave();
            return;
        }
        originalDrop(action, x, y, mask);
    };
    on_notify_data = function (name, data) {
        if (name === "foo_quark.workspace.request" && data) { data.mode = workspace.mode; return; }
        if (name === "foo_quark.browser.manager" && data) { data.hwnd = window.ID; return; }
        original.notify(name, data);
    };
    on_playlist_switch = function () {
        if (switching) {
            g_active_playlist = plman.ActivePlaylist;
            return;
        }
        original.playlistSwitch();
        if (workspace.enabled && workspace.visible(plman.ActivePlaylist)) { capture(); persist(); }
    };
    on_playlists_changed = function () {
        original.playlistsChanged();
    };
    on_script_unload = function () {
        if (refreshTimer) window.ClearInterval(refreshTimer);
        if (workspace.enabled) { capture(); persist(); }
        original.unload();
    };

    get_metrics();
    refreshTimer = window.SetInterval(updateMembership, 750);
    if (workspace.enabled) {
        pendingSwitch = true;
        window.SetTimeout(function () {
            if (!pendingSwitch) return;
            pendingSwitch = false;
            if (savedMode === "cloud" || hasSavedView) showMode(savedMode, true);
            else if (!workspace.visible(plman.ActivePlaylist, "local")) showMode("local", true);
            else { brw.populate(true, false); window.NotifyOthers("foo_quark.workspace.changed", "local"); }
        }, 20);
    }
})(FooQuarkWorkspace);
