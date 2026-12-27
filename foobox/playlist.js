// Add workspace behavior to the current foobox JSPlaylist panel.
var FooQuarkPlaylist = (function (workspace) {
    var property = "foo_quark.playlist.views";
    var views = {};
    try { views = JSON.parse(window.GetProperty(property, "{}")) || {}; } catch (error) {}
    var key = "";
    var lastWritten = "";
    var clipboards = { local: null, cloud: null };
    var clipboardMode = "local";
    var original = {
        paint: on_paint, size: on_size, switchPlaylist: on_playlist_switch,
        playlistsChanged: on_playlists_changed, update: update_playlist,
        focus: on_item_focus_change, notify: on_notify_data, unload: on_script_unload
    };

    function cloudMode() { return workspace.enabled && workspace.mode === "cloud"; }
    function cloudTrack(item) { return !!item && /^quark:\/\//i.test(String(item.RawPath)); }
    function visible(index) { return !workspace.enabled || workspace.visible(index); }
    function blockDrop(action) { return !visible(plman.ActivePlaylist) || (cloudMode() && !action.IsInternal); }

    function includesOnlyCloudTracks(items) {
        for (var i = 0; i < items.Count; ++i) {
            if (!cloudTrack(items[i])) return false;
        }
        return items.Count > 0;
    }

    function viewKey() {
        var index = plman.ActivePlaylist;
        return workspace.enabled && workspace.visible(index) ? workspace.mode + "/" + workspace.guid(index) : "";
    }

    function capture() {
        if (!key || !p.list || !ww || !wh) return;
        views[key] = {
            offset: Math.max(0, p.list.offset || 0),
            query: cList.search_string.slice(0, 21)
        };
    }

    function store() {
        var keys = Object.keys(views);
        while (keys.length > 256) delete views[keys.shift()];
        var text = JSON.stringify(views);
        if (text !== lastWritten) {
            window.SetProperty(property, text);
            lastWritten = text;
        }
    }

    function stopSearchTimers() {
        if (cList.incsearch_timer) window.ClearTimeout(cList.incsearch_timer);
        if (cList.clear_incsearch_timer) window.ClearTimeout(cList.clear_incsearch_timer);
        cList.incsearch_timer = cList.clear_incsearch_timer = false;
    }

    function restore() {
        if (!key || !views[key] || !ww || !wh) return;
        var view = views[key];
        p.list.offset = Math.max(0, Math.min(Number(view.offset) || 0, p.list.totalRows - p.list.totalRowVisible));
        p.list.setItems(false);
        p.scrollbar.setCursor(p.list.totalRowVisible, p.list.totalRows, p.list.offset);
        cList.search_string = typeof view.query === "string" ? view.query.slice(0, 21) : "";
        if (cList.search_string) {
            p.list.tt_w = (cList.search_string.length * z(13)) + g_z10 * 2;
            p.list.tt_x = (p.list.w - p.list.tt_w) / 2;
            p.list.tt_y = (p.list.h - z(30)) / 2;
            p.list.tt_h = z(30);
            clearSearchSoon();
        }
    }

    function transition(force) {
        var next = viewKey();
        if (next === key && !force) return;
        if (workspace.mode !== clipboardMode) {
            clipboards[clipboardMode] = clipboard.selection;
            clipboardMode = workspace.mode;
            clipboard.selection = clipboards[clipboardMode];
        }
        if (next !== key) {
            capture();
            store();
            stopSearchTimers();
            cList.search_string = "";
            cList.inc_search_noresult = false;
            key = next;
        }
        if (visible(plman.ActivePlaylist)) {
            original.switchPlaylist();
            restore();
        }
        window.Repaint();
    }

    function clearSearchSoon() {
        stopSearchTimers();
        cList.clear_incsearch_timer = window.SetTimeout(function () {
            cList.search_string = "";
            cList.inc_search_noresult = false;
            cList.clear_incsearch_timer = false;
            full_repaint();
        }, 1000);
    }

    function search(list, text) {
        if (!visible(list.playlist)) return;
        var query = text.toLowerCase();
        var format = fb.TitleFormat("$if2(%title%,%filename%)|[%artist%]|[%album artist%]|[%album%]");
        var matches = format.EvalWithMetadbs(list.handleList);
        var index = matches.findIndex(function (value) {
            return value.toLowerCase().split("|").some(function (field) { return field.includes(query); });
        });
        if (index >= 0) {
            list.focusedTrackId = index;
            plman.ClearPlaylistSelection(list.playlist);
            plman.SetPlaylistSelectionSingle(list.playlist, index, true);
            plman.SetPlaylistFocusItem(list.playlist, index);
            list.showFocusedItem();
        }
        cList.inc_search_noresult = index < 0;
        clearSearchSoon();
        full_repaint();
    }

    function rating(item) { return fb.TitleFormat("$if2(%foo_quark_rating%,0)").EvalWithMetadb(item); }

    function rate(row) {
        var stars = Math.max(0, Math.min(5, row.l_rating));
        if (stars === Number(row.rating)) stars = 0;
        try {
            var result = workspace.command("rating", { path: row.metadb.RawPath, subsong: row.metadb.SubSong, stars: stars });
            if (result.error) return fb.ShowPopupMessage(result.error, "夸克网盘");
            row.rating = stars;
            full_repaint();
        } catch (error) {
            fb.ShowPopupMessage("无法保存夸克曲目的评分。", "夸克网盘");
        }
    }

    function menu(list, x, y, trackIndex) {
        var index = list.playlist;
        if (!workspace.visible(index, "cloud")) return true;
        var source = workspace.guid(index);
        var selection = plman.GetPlaylistSelectedItems(index);
        var canTransfer = includesOnlyCloudTracks(selection);
        var canEdit = !plman.IsPlaylistLocked(index) && selection.Count > 0;
        var popup = window.CreatePopupMenu();
        var copies = window.CreatePopupMenu();
        var moves = window.CreatePopupMenu();
        var targets = [];
        popup.AppendMenuItem(MF_STRING, 1, "播放");
        popup.AppendMenuItem(MF_STRING, 2, "加入播放队列");
        popup.AppendMenuItem(canEdit ? MF_STRING : MF_GRAYED, 3, "从播放列表移除");
        popup.AppendMenuSeparator();
        popup.AppendMenuItem(MF_STRING, 4, "补扫缺失封面");
        popup.AppendMenuItem(canTransfer ? MF_STRING : MF_GRAYED, 5, "刷新专辑封面");
        popup.AppendMenuItem(MF_STRING, 6, "修复中文标签");
        for (var i = 0; i < plman.PlaylistCount; ++i) {
            if (i === index || !workspace.visible(i, "cloud") || plman.IsPlaylistLocked(i)) continue;
            var name = plman.GetPlaylistName(i).replace(/&/g, "&&");
            copies.AppendMenuItem(canTransfer ? MF_STRING : MF_GRAYED, 100 + targets.length * 2, name);
            moves.AppendMenuItem(canTransfer && canEdit ? MF_STRING : MF_GRAYED, 101 + targets.length * 2, name);
            targets.push(workspace.guid(i));
        }
        if (targets.length) {
            copies.AppendTo(popup, MF_STRING, "添加到…");
            moves.AppendTo(popup, MF_STRING, "移动到…");
        }
        var command = popup.TrackPopupMenu(x, y);
        index = plman.FindByGUID(source);
        if (!cloudMode() || index !== plman.ActivePlaylist || !workspace.visible(index, "cloud")) return true;
        if (command === 1 && trackIndex >= 0) plman.ExecutePlaylistDefaultAction(index, trackIndex);
        if (command === 2) {
            for (var j = 0; j < plman.PlaylistItemCount(index); ++j) {
                if (plman.IsPlaylistItemSelected(index, j)) plman.AddPlaylistItemToPlaybackQueue(index, j);
            }
        }
        if (command === 3 && canEdit && !plman.IsPlaylistLocked(index)) plman.RemovePlaylistSelection(index, false);
        if (command === 4 || command === 6 || (command === 5 && canTransfer)) {
            var response = workspace.command(command === 4 ? "cover_scan" :
                command === 5 ? "cover_refresh" : "repair_catalog", { guid: source });
            if (response.error) fb.ShowPopupMessage(response.error, "夸克专辑封面");
        }
        if (command >= 100 && canTransfer) {
            var targetGuid = targets[Math.floor((command - 100) / 2)];
            if (!targetGuid) return true;
            var target = plman.FindByGUID(targetGuid);
            var moving = command % 2 === 1;
            if (!workspace.visible(target, "cloud") || plman.IsPlaylistLocked(target) ||
                    (moving && (!canEdit || plman.IsPlaylistLocked(index)))) return true;
            if (moving) {
                var stillSelected = plman.GetPlaylistSelectedItems(index);
                if (stillSelected.Count !== selection.Count) return true;
                for (var j = 0; j < selection.Count; ++j) {
                    if (!selection[j].Compare(stillSelected[j])) return true;
                }
            }
            plman.UndoBackup(target);
            var count = plman.PlaylistItemCount(target);
            plman.InsertPlaylistItems(target, count, selection, false);
            // A failed insert leaves the source selection in place.
            if (moving && plman.PlaylistItemCount(target) === count + selection.Count) {
                plman.UndoBackup(index);
                plman.RemovePlaylistSelection(index, false);
            }
        }
        return true;
    }

    function nextNonempty(index) {
        var count = plman.PlaylistCount;
        var mode = index >= 0 && workspace.isCloud(index) ? "cloud" : index >= 0 ? "local" : workspace.mode;
        for (var j = 1; j <= count; ++j) {
            var candidate = (index + j) % count;
            if (workspace.visible(candidate, mode) && plman.PlaylistItemCount(candidate)) return candidate;
        }
        return -1;
    }

    on_paint = function (gr) {
        if (visible(plman.ActivePlaylist)) return original.paint(gr);
        if (ww && wh) gr.FillSolidRect(0, 0, ww, wh, g_color_normal_bg);
    };
    on_size = function () {
        var initial = g_init_window;
        original.size();
        if (initial) restore();
    };
    on_playlist_switch = function () {
        workspace.refresh();
        if (!workspace.enabled) return original.switchPlaylist();
        transition(true);
    };
    on_playlists_changed = function () {
        workspace.refresh();
        if (visible(plman.ActivePlaylist)) original.playlistsChanged();
        else window.Repaint();
    };
    update_playlist = function () {
        if (visible(plman.ActivePlaylist)) return original.update.apply(null, arguments);
    };
    on_item_focus_change = function (index) {
        if (visible(index) && visible(plman.ActivePlaylist)) return original.focus.apply(null, arguments);
    };
    on_notify_data = function (name, data) {
        if (name === "foo_quark.workspace.changed") {
            workspace.refresh();
            workspace.mode = workspace.enabled && data === "cloud" ? "cloud" : "local";
            transition(false);
        } else {
            original.notify(name, data);
        }
    };
    // The empty placeholder and temporarily hidden playlist supply no input targets.
    function guard(callback) {
        return function () {
            if (visible(plman.ActivePlaylist)) return callback.apply(null, arguments);
            return true;
        };
    }
    on_mouse_lbtn_down = guard(on_mouse_lbtn_down);
    on_mouse_lbtn_up = guard(on_mouse_lbtn_up);
    on_mouse_lbtn_dblclk = guard(on_mouse_lbtn_dblclk);
    on_mouse_rbtn_down = guard(on_mouse_rbtn_down);
    on_mouse_rbtn_up = guard(on_mouse_rbtn_up);
    on_mouse_mbtn_up = guard(on_mouse_mbtn_up);
    on_mouse_move = guard(on_mouse_move);
    on_mouse_wheel = guard(on_mouse_wheel);
    on_key_down = guard(on_key_down);
    on_key_up = guard(on_key_up);
    on_char = guard(on_char);
    var originalDragOver = on_drag_over;
    on_drag_over = function (action) {
        if (blockDrop(action)) action.Effect = 0;
        else return originalDragOver.apply(null, arguments);
    };

    var persistence = window.SetInterval(function () {
        if (workspace.enabled && key) { capture(); store(); }
    }, 1250);
    on_script_unload = function () {
        capture();
        if (workspace.enabled) store();
        window.ClearInterval(persistence);
        stopSearchTimers();
        original.unload();
    };
    workspace.requestMode();
    clipboardMode = workspace.mode;
    key = viewKey();
    return { cloudMode: cloudMode, cloudTrack: cloudTrack, rating: rating, rate: rate,
        search: search, menu: menu, nextNonempty: nextNonempty, blockDrop: blockDrop };
})(FooQuarkWorkspace);
