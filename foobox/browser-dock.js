// Loaded only in the splitter that directly owns the playlist manager.
(function () {
    var panel;
    try { panel = window.GetPanel("jsspm"); } catch (error) { return; }
    if (!panel || !FooQuarkWorkspace) return;
    var open = false;
    var applied = "";
    var savedRatio = 0;
    var originalSize = on_size;
    var originalPaint = on_paint;
    var originalMove = on_mouse_move;
    var originalDown = on_mouse_lbtn_down;
    var originalNotify = on_notify_data;
    var originalColours = on_colours_changed;
    var originalFont = on_font_changed;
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

    function layout() {
        if (!open || !ww || !wh) return;
        var width = Math.min(Math.max(z(225), Math.round(ww * 0.26)), ww - z(360), z(380));
        if (width < z(150)) {
            if (applied) FooQuarkWorkspace.command("hide_browser", {hwnd: window.ID});
            applied = "";
            leftratio = savedRatio;
            originalSize();
            return;
        }
        var left = Math.round((ww - width - 4) * (savedRatio || 0.3));
        left = Math.max(z(120), Math.min(left, ww - width - z(180)));
        var key = width + "/" + wh;
        if (key !== applied) {
            var result = FooQuarkWorkspace.command("dock_browser", {hwnd: window.ID, width: width, height: wh});
            if (result.error) {
                fb.ShowPopupMessage(result.error, "夸克网盘");
                open = false;
                return;
            }
            applied = key;
            paletteKey = "";
        }
        syncPalette();
        PLeft.Move(width + 2, 0, left, wh);
        PRight.Move(width + left + 4, 0, ww - width - left - 4, wh);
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
        if (open) savedRatio = leftratio;
        else {
            FooQuarkWorkspace.command("hide_browser", {hwnd: window.ID});
            applied = "";
            leftratio = savedRatio;
        }
        on_size();
        window.Repaint();
    };
    on_colours_changed = function () {
        originalColours();
        syncPalette();
    };
    on_font_changed = function () {
        originalFont();
        syncPalette();
    };
    on_size = function () {
        if (!open) return originalSize();
        ww = window.Width;
        wh = window.Height;
        layout();
    };
    on_paint = function (gr) {
        if (!open || !applied) return originalPaint(gr);
        gr.FillSolidRect(0, 0, ww, wh, g_color_background);
        gr.DrawLine(PLeft.X - 1, 0, PLeft.X - 1, wh, 1, c_line);
        gr.DrawLine(PLeft.X + PLeft.Width + 1, 0, PLeft.X + PLeft.Width + 1, wh, 1, c_line);
    };
    on_mouse_move = function (x, y) {
        if (!open || !applied) return originalMove(x, y);
        var width = PLeft.X - 2;
        if (sp_drag && x > width + z(120) && x < ww - z(180)) {
            savedRatio = (x - width - 2) / (ww - width - 4);
            layout();
        }
        window.SetCursor(32644);
    };
    on_mouse_lbtn_down = function (x, y) {
        if (!open || !applied) return originalDown(x, y);
        sp_drag = Math.abs(x - PLeft.X - PLeft.Width) < 3;
    };
})();
