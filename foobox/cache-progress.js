function FooQuarkLuminance(color) {
    function linear(channel) {
        channel = channel / 255;
        return channel <= 0.04045 ? channel / 12.92 : Math.pow((channel + 0.055) / 1.055, 2.4);
    }
    return 0.2126 * linear((color >>> 16) & 255) +
        0.7152 * linear((color >>> 8) & 255) + 0.0722 * linear(color & 255);
}

function FooQuarkCacheColour(base, accent) {
    var luminance = FooQuarkLuminance(base);
    var ink = luminance > 0.179 ? RGB(0, 0, 0) : RGB(255, 255, 255);
    for (var amount = 0.2; amount < 1; amount += 0.1) {
        var color = blendColors(accent, ink, amount);
        var candidate = FooQuarkLuminance(color);
        var contrast = (Math.max(candidate, luminance) + 0.05) / (Math.min(candidate, luminance) + 0.05);
        if (contrast >= 3) return color;
    }
    return ink;
}

function FooQuarkCacheSlider(frame, played, knob) {
    var slider = new UISlider(frame, played, knob);
    var paint = slider.Paint;
    slider.Paint = function (gr) {
        var sample = FooQuarkCacheProgress;
        if (!sample || !(this.MaxValue > 0) || !this.Width) return paint.call(this, gr);
        DrawThemedBox(gr, this.X, this.Y, this.Width, this.Height, frame);
        var position = Math.floor(Math.max(0, Math.min(1, this.Value / this.MaxValue)) * this.Width);
        if (position > 0) DrawThemedBox(gr, this.X, this.Y, position, this.Height, played);
        // The small lower strip is a file-byte axis, separate from the seek time axis.
        var color = FooQuarkCacheColour(c_background, c_seekoverlay);
        var height = Math.max(2, z(3));
        var top = this.Y + this.Height - height - Math.max(1, z(1));
        gr.FillSolidRect(this.X, top, this.Width, height, blendColors(c_background, color, 0.16));
        for (var i = 0; i < sample.ranges.length; ++i) {
            var range = sample.ranges[i];
            var left = Math.floor(range[0] * this.Width / sample.size);
            var right = Math.ceil(range[1] * this.Width / sample.size);
            if (right > left) gr.FillSolidRect(this.X + left, top, right - left, height, color);
        }
        gr.DrawImage(knob, this.X + position - Math.floor(knob.Width / 2), this.Y, knob.Width, knob.Height,
            0, 0, knob.Width, knob.Height);
    };
    return slider;
}

var FooQuarkCacheProgress = null;
(function () {
    var last = "";
    var previous = "";
    var path = fb.ProfilePath + "foo_quark\\foobox-cache-progress.json";
    var unload = typeof on_script_unload === "function" ? on_script_unload : null;
    function update() {
        var item = fb.IsPlaying || fb.IsPaused ? fb.GetNowPlaying() : null;
        var identity = item ? item.RawPath + "#" + item.SubSong : "";
        var text = "";
        if (item && /^quark:\/\//i.test(item.RawPath)) {
            try { if (utils.FileExists(path)) text = utils.ReadTextFile(path, 65001); } catch (error) {}
        }
        if (text === last && identity === previous) return;
        last = text;
        previous = identity;
        FooQuarkCacheProgress = null;
        try {
            var data = JSON.parse(text);
            if (data.version === 1 && item && data.path === item.RawPath && data.subsong === item.SubSong &&
                data.size > 0 && Array.isArray(data.ranges)) {
                data.ranges = data.ranges.filter(function (range) {
                    return Array.isArray(range) && range[0] >= 0 && range[1] > range[0] && range[1] <= data.size;
                });
                FooQuarkCacheProgress = data;
            }
        } catch (error) {}
        if (seekbar) seekbar.Repaint();
    }
    var timer = window.SetInterval(update, 550);
    on_script_unload = function () {
        window.ClearInterval(timer);
        if (unload) unload();
    };
})();

function FooQuarkCacheTip(time) {
    if (!FooQuarkCacheProgress) return TimeFmt(time);
    var data = FooQuarkCacheProgress;
    var current = data.bytes >= data.size ? "整文件已缓存" : (100 * data.bytes / data.size).toFixed(0) + "%";
    var next = data.next && data.next.size > 0
        ? "  ·  下一首 " + (data.next.bytes >= data.next.size ? "已缓存" :
            (100 * data.next.bytes / data.next.size).toFixed(0) + "%") : "";
    return TimeFmt(time) + (data.shared ? "  ·  分轨共享源文件缓存 " : "  ·  文件字节缓存 ") + current + next;
}
