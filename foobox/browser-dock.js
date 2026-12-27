// Only the horizontal splitter that owns the manager can dock the browser.
(function () {
    var canDock = false;
    try { canDock = Boolean(window.GetPanel("jsspm")); }
    catch (error) { /* Other horizontal splitters do not have this child. */ }
    var panelId = window.ID;
    var open = canDock && window.GetProperty ? window.GetProperty("foo_quark.browser.open", false) : false;
    var applied = false;
    var resizeTimer = null;
    var divider = 0;
    var dockWidth = 0;
    var ratio = null;
    var applying = false;
    var unloaded = false;
    var originalPaint = on_paint;
    var originalNotify = on_notify_data;
    var originalColours = on_colours_changed;
    var originalFont = on_font_changed;
    var originalUnload = typeof on_script_unload === "function" ? on_script_unload : null;
    var album = null;
    var paletteKey = "";

    function syncPalette() {
        if (!open || !applied) return;
        var font = window.GetFontDUI(FontTypeDUI.playlists);
        var accent = album && album.length >= 3 ? RGB(album[0], album[1], album[2]) :
            window.GetColourDUI(ColorTypeDUI.highlight);
        var selection = album && album.length >= 9 ? RGB(album[6], album[7], album[8]) :
            window.GetColourDUI(ColorTypeDUI.selection);
        var palette = {
            hwnd: panelId,
            bg: g_color_background >>> 0,
            text: window.GetColourDUI(ColorTypeDUI.text) >>> 0,
            accent: accent >>> 0,
            selected: selection >>> 0,
            font: font.Name,
            points: Math.max(5, Math.min(40, Math.round(font.Size)))
        };
        var key = JSON.stringify(palette);
        if (paletteKey !== key) {
            var result = FooQuarkWorkspace.command("theme_browser", palette);
            if (!result.error) paletteKey = key;
        }
    }

    function hideDock() {
        if (applied) FooQuarkWorkspace.command("hide_browser", {hwnd: panelId});
        applied = false;
        paletteKey = "";
    }

    function place(width) {
        var gutter = Math.min(2, ww);
        var leftX = width ? width + gutter : 0;
        var available = Math.max(0, ww - leftX - gutter);
        var minLeft = Math.min(z(canDock ? 120 : 80), Math.floor(available / 2));
        var minRight = Math.min(z(canDock ? 180 : 80), available - minLeft);
        var left = Math.max(minLeft, Math.min(Math.round(available * (ratio === null ? 0.3 : ratio)), available - minRight));
        if (PLeft.X !== leftX || PLeft.Y !== 0 || PLeft.Width !== left || PLeft.Height !== wh)
            PLeft.Move(leftX, 0, left, wh);
        if (PRight.X !== leftX + left + gutter || PRight.Y !== 0 || PRight.Width !== available - left || PRight.Height !== wh)
            PRight.Move(leftX + left + gutter, 0, available - left, wh);
        divider = leftX + left;
        dockWidth = width;
    }

    function layout() {
        if (unloaded || applying) return;
        applying = true;
        try {
            ww = Math.max(0, window.Width);
            wh = Math.max(0, window.Height);
            if (!ww || !wh) {
                hideDock();
                return;
            }
            if (ratio === null && ww > 2) {
                var stored = window.GetProperty ? window.GetProperty("foo_quark.splitter.ratio", 0) : 0;
                ratio = stored > 0 && stored < 1 ? stored : leftratio > 0 && leftratio < 1 ? leftratio :
                    Math.max(0.08, Math.min(0.92, PLeft.Width / (ww - 2)));
            }
            var width = open ? Math.min(Math.max(z(225), Math.round(ww * 0.26)), ww - z(360), z(380)) : 0;
            if (width < z(150) || wh < z(105)) width = 0;
            place(width);
            if (!width) {
                hideDock();
                return;
            }
            var manager = {};
            window.NotifyOthers("foo_quark.browser.manager", manager);
            var result = FooQuarkWorkspace.command("dock_browser", {
                hwnd: panelId, width: width, height: wh, viewport_width: ww, manager_hwnd: manager.hwnd || 0
            });
            if (result.error) {
                FooQuarkWorkspace.command("hide_browser", {hwnd: panelId});
                applied = false;
                paletteKey = "";
                place(0);
                return;
            }
            applied = true;
            syncPalette();
        } finally {
            applying = false;
        }
    }

    function scheduleLayout() {
        if (resizeTimer !== null) return;
        // Let the host finish resizing its JSplitter children before moving the native sibling.
        resizeTimer = window.SetTimeout(function () {
            resizeTimer = null;
            if (unloaded) return;
            layout();
            window.Repaint();
        }, 0);
    }

    on_notify_data = function (name, value) {
        if (name !== "foo_quark.browser.toggle") {
            originalNotify(name, value);
            if (name === "color_scheme_updated") {
                album = null;
                if (value && value.length >= 3) {
                    album = [];
                    for (var i = 0; i < Math.min(value.length, 9); ++i) album.push(Number(value[i]) || 0);
                }
                syncPalette();
            }
            return;
        }
        if (!canDock) return;
        FooQuarkWorkspace.refresh();
        if (!FooQuarkWorkspace.enabled) return;
        open = !open;
        if (window.SetProperty) window.SetProperty("foo_quark.browser.open", open);
        scheduleLayout();
        window.Repaint();
    };
    on_colours_changed = function () {
        originalColours();
        syncPalette();
    };
    on_font_changed = function () {
        originalFont();
        if (open) scheduleLayout();
    };
    on_size = function () {
        scheduleLayout();
    };
    on_script_unload = function () {
        unloaded = true;
        if (resizeTimer !== null) window.ClearTimeout(resizeTimer);
        hideDock();
        if (originalUnload) originalUnload();
    };
    on_paint = function (gr) {
        if (!applied) return originalPaint(gr);
        gr.FillSolidRect(0, 0, window.Width, window.Height, g_color_background);
        gr.DrawLine(dockWidth + 1, 0, dockWidth + 1, wh, 1, c_line);
        gr.DrawLine(divider + 1, 0, divider + 1, wh, 1, c_line);
    };
    on_mouse_move = function (x, y) {
        var start = dockWidth ? dockWidth + 2 : 0;
        var available = ww - start - 2;
        if (sp_drag && available > 0) {
            ratio = Math.max(0, Math.min(1, (x - start) / available));
            leftratio = ratio;
            scheduleLayout();
        }
        if (sp_drag || Math.abs(x - divider) < 3) window.SetCursor(32644);
    };
    on_mouse_lbtn_down = function (x, y) {
        sp_drag = y >= 0 && y < wh && Math.abs(x - divider) < 3;
    };
    on_mouse_lbtn_up = function () {
        if (sp_drag && ratio > 0 && ratio < 1 && window.SetProperty)
            window.SetProperty("foo_quark.splitter.ratio", ratio);
        sp_drag = false;
    };
    scheduleLayout();
})();
