const fs = require('node:fs');

const include = name => "include(fb.ProfilePath + 'foobox\\\\script\\\\foo_quark\\\\" + name + "');";

function replace(input, before, after) {
    const first = input.indexOf(before);
    if (first < 0 || input.indexOf(before, first + before.length) >= 0) {
        throw new Error('当前 foobox 脚本结构不受支持。 ' + before);
    }
    return input.slice(0, first) + after + input.slice(first + before.length);
}

function patchSplitter(input) {
    return input.trimEnd() + '\r\n\r\n' + include('workspace.js') + '\r\n' + include('browser-dock.js') + '\r\n';
}

function patchBottomBar(input) {
    const anchor = 'var time_length = 0;';
    input = replace(input, anchor, include('cache-progress.js') + '\r\n\r\n' + anchor);
    input = replace(input, 'seekbar = new UISlider(seek_frame, seek_time, seeker);',
        'seekbar = FooQuarkCacheSlider(seek_frame, seek_time, seeker);');
    return replace(input, 'TimeTip.Text = TimeFmt(seekbar.Value);', 'TimeTip.Text = FooQuarkCacheTip(seekbar.Value);');
}

function patchVerticalSplitter(input) {
    const eol = input.includes('\r\n') ? '\r\n' : '\n';
    let script = input.replace(/\r\n/g, '\n');
    const start = script.indexOf('function on_size() {');
    const stop = script.indexOf('function on_paint(gr)', start);
    if (start < 0 || stop < 0) throw new Error('无法识别纵向分栏布局。');
    const geometry = [
        'function placeVertical(top) {',
        '    var gap = Math.min(2, wh);',
        '    var available = wh - gap;',
        '    var minimum = Math.min(32, Math.floor(available / 2));',
        '    top = Math.max(minimum, Math.min(available - minimum, top));',
        '    if (PUpper.Width !== ww || PUpper.Height !== top || PUpper.X !== 0 || PUpper.Y !== 0)',
        '        PUpper.Move(0, 0, ww, top);',
        '    if (PLower.Width !== ww || PLower.Height !== available - top || PLower.X !== 0 || PLower.Y !== top + gap)',
        '        PLower.Move(0, top + gap, ww, available - top);',
        '}',
        '',
        'function on_size() {',
        '    ww = Math.max(0, window.Width);',
        '    wh = Math.max(0, window.Height);',
        '    if (!ww || wh <= 2) return;',
        '    var available = Math.max(0, wh - 2);',
        '    if (upperratio === 0) {',
        '        var saved = window.GetProperty("foo_quark.splitter.ratio", 0);',
        '        upperratio = saved > 0 && saved < 1 ? saved : PUpper.Height > 0 ? Math.min(1, PUpper.Height / available) : 0.5;',
        '    }',
        '    placeVertical(Math.round(available * upperratio));',
        '}',
        '',
        ''
    ].join('\n');
    script = script.slice(0, start) + geometry + script.slice(stop);
    script = replace(script, 'PUpper.Move(0, 0, ww, y);\n\t\t\tPLower.Move(0, y + 2, ww, wh - y - 2);',
        'placeVertical(y);\n\t\t\tif (wh > 2) upperratio = PUpper.Height / (wh - 2);');
    script = replace(script, '\n\t\t\tupperratio = PUpper.Height/(wh-2);', '');
    script = replace(script, 'function on_mouse_lbtn_up(x, y) {\n\tsp_drag = false;',
        'function on_mouse_lbtn_up(x, y) {\n\tif (sp_drag && upperratio > 0 && upperratio < 1)' +
        '\n\t\twindow.SetProperty("foo_quark.splitter.ratio", upperratio);\n\tsp_drag = false;');
    return script.replace(/\n/g, eol);
}

function patchLyricsSplitter(input) {
    const eol = input.includes('\r\n') ? '\r\n' : '\n';
    let script = input.replace(/\r\n/g, '\n');
    script = replace(script, 'var INFO, ESL, active_p;', 'var activePanel = "";');
    const start = script.indexOf('function get_panel() {');
    const stop = script.indexOf('//////////////', start);
    if (start < 0 || stop < 0) throw new Error('无法识别歌词和属性分栏。');
    script = script.slice(0, start) + [
        'function get_panel() {',
        '    var info, lyrics;',
        '    try {',
        '        info = window.GetPanel("TrackProp");',
        '        lyrics = window.GetPanel("ESLyric");',
        '    } catch (error) {',
        '        activePanel = "";',
        '        return;',
        '    }',
        '    if (!info || !lyrics) { activePanel = ""; return; }',
        '    if (!activePanel) activePanel = (autosw ? fb.IsPlaying : !lyrics.Hidden) ? "ESLyric" : "TrackProp";',
        '    info.ShowCaption = lyrics.ShowCaption = false;',
        '    var current = activePanel === "ESLyric" ? lyrics : info;',
        '    var other = current === lyrics ? info : lyrics;',
        '    if (current.Hidden) current.Show(true);',
        '    if (!other.Hidden) other.Show(false);',
        '    if (current.Width !== ww || current.Height !== wh || current.X !== 0 || current.Y !== 0)',
        '        current.Move(0, 0, ww, wh);',
        '}',
        '',
        'function swith_panel(pno) {',
        '    activePanel = pno === 2 ? "ESLyric" : "TrackProp";',
        '    get_panel();',
        '}',
        '',
        ''
    ].join('\n') + script.slice(stop);
    script = replace(script, '//////////////\nget_panel();', '//////////////');
    script = replace(script, 'if(ww) set_panel();', 'get_panel();');
    script = replace(script, 'if(INFO.Hidden) swith_panel(1);', 'if(activePanel === "ESLyric") swith_panel(1);');
    script += '\nfunction on_script_unload() {\n    if (timer_swp) window.ClearTimeout(timer_swp);\n}\n';
    return script.replace(/\n/g, eol);
}

if (require.main === module) {
    const [splitter, bottom, outputSplitter, outputBottom] = process.argv.slice(2);
    if (splitter === '--vertical') {
        fs.writeFileSync(outputSplitter, patchVerticalSplitter(fs.readFileSync(bottom, 'utf8')), {encoding: 'utf8', flag: 'wx'});
        process.exit(0);
    }
    if (splitter === '--lyrics') {
        fs.writeFileSync(outputSplitter, patchLyricsSplitter(fs.readFileSync(bottom, 'utf8')), {encoding: 'utf8', flag: 'wx'});
        process.exit(0);
    }
    fs.writeFileSync(outputSplitter, patchSplitter(fs.readFileSync(splitter, 'utf8')), {encoding: 'utf8', flag: 'wx'});
    fs.writeFileSync(outputBottom, patchBottomBar(fs.readFileSync(bottom, 'utf8')), {encoding: 'utf8', flag: 'wx'});
}

module.exports = {patchSplitter, patchBottomBar, patchVerticalSplitter, patchLyricsSplitter};
