// Loaded only in the splitter that directly owns the playlist manager.
(function () {
    var panel;
    try { panel = window.GetPanel("jsspm"); } catch (error) { return; }
    if (!panel || !FooQuarkWorkspace) return;
    var open = false;
    var applied = false;
    var resizeTimer = null;
    var savedRatio = 0;
    var originalSize = on_size;
    var originalPaint = on_paint;
    var originalMove = on_mouse_move;
    var originalDown = on_mouse_lbtn_down;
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
            hwnd: window.ID,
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
        if (applied) FooQuarkWorkspace.command("hide_browser", {hwnd: window.ID});
        applied = false;
        paletteKey = "";
    }

    function layout() {
        if (!open) return;
        ww = window.Width;
        wh = window.Height;
        var width = Math.min(Math.max(z(225), Math.round(ww * 0.26)), ww - z(360), z(380));
        if (width < z(150) || wh < z(105)) {
            hideDock();
            leftratio = savedRatio;
            originalSize();
            return;
        }
        var left = Math.round((ww - width - 4) * (savedRatio || 0.3));
        left = Math.max(z(120), Math.min(left, ww - width - z(180)));
        PLeft.Move(width + 2, 0, left, wh);
        PRight.Move(width + left + 4, 0, ww - width - left - 4, wh);
        // Reassert the HWND rectangle even when the rounded width did not change.
        var manager = {};
        window.NotifyOthers("foo_quark.browser.manager", manager);
        var result = FooQuarkWorkspace.command("dock_browser", {
            hwnd: window.ID, width: width, height: wh, viewport_width: ww, manager_hwnd: manager.hwnd || 0
        });
        if (result.error) {
            hideDock();
            leftratio = savedRatio;
            originalSize();
            return;
        }
        applied = true;
        syncPalette();
    }

    function scheduleLayout() {
        if (resizeTimer !== null) return;
        // Let the host finish resizing its JSplitter children before moving the native sibling.
        resizeTimer = window.SetTimeout(function () {
            resizeTimer = null;
            if (!open) return;
            layout();
            window.Repaint();
        }, 0);
    }

    on_notify_data = function (name, value) {
        if (name !== "foo_quark.browser.toggle") {
            originalNotify(name, value);
            if (name === "color_scheme_updated") {
                album = value;
                syncPalette();
            }
            return;
        }
        FooQuarkWorkspace.refresh();
        if (!FooQuarkWorkspace.enabled) return;
        open = !open;
        if (open) {
            savedRatio = leftratio;
            scheduleLayout();
        }
        else {
            hideDock();
            leftratio = savedRatio;
            originalSize();
        }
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
        if (!open) return originalSize();
        scheduleLayout();
    };
    on_script_unload = function () {
        if (resizeTimer !== null) window.ClearTimeout(resizeTimer);
        if (originalUnload) originalUnload();
    };
    on_paint = function (gr) {
        if (!open || !applied) return originalPaint(gr);
        gr.FillSolidRect(0, 0, window.Width, window.Height, g_color_background);
        gr.DrawLine(PLeft.X - 1, 0, PLeft.X - 1, wh, 1, c_line);
        gr.DrawLine(PLeft.X + PLeft.Width + 1, 0, PLeft.X + PLeft.Width + 1, wh, 1, c_line);
    };
    on_mouse_move = function (x, y) {
        if (!open || !applied) return originalMove(x, y);
        var width = PLeft.X - 2;
        var available = ww - width - 4;
        if (sp_drag && available > 0 && x > width + z(120) && x < ww - z(180)) {
            savedRatio = (x - width - 2) / available;
            scheduleLayout();
        }
        window.SetCursor(32644);
    };
    on_mouse_lbtn_down = function (x, y) {
        if (!open || !applied) return originalDown(x, y);
        sp_drag = Math.abs(x - PLeft.X - PLeft.Width) < 3;
    };
})();
