const fs = require('node:fs');
const path = require('node:path');

function transform(input, edit) {
    const eol = input.includes('\r\n') ? '\r\n' : '\n';
    let script = input.replace(/\r\n/g, '\n');
    edit((before, after) => {
        const index = script.indexOf(before);
        if (index < 0 || script.indexOf(before, index + before.length) >= 0) {
            throw new Error('当前 foobox 曲目面板脚本的结构不受支持。 ' + before.split('\n')[0]);
        }
        script = script.slice(0, index) + after + script.slice(index + before.length);
    });
    return script.replace(/\n/g, eol);
}

function include(file) {
    return "include(fb.ProfilePath + 'foobox\\\\script\\\\foo_quark\\\\" + file + "');";
}

function patchPlaylist(input) {
    return transform(input, (replace) => {
        replace("include(fb.ProfilePath + 'foobox\\\\script\\\\js_panels\\\\jsplaylist\\\\WSHplaylist.js');",
            include('workspace.js') + '\n' + include('WSHplaylist.js'));
        replace('plman.FlushPlaybackQueue();\n\tClearQueuePlaylist();',
            'if (!FooQuarkWorkspace.enabled) {\n\t\tplman.FlushPlaybackQueue();\n\t\tClearQueuePlaylist();\n\t}');
        replace('plman.ActivePlaylist = get_next_nonempty(idx);\n\t\t\tplman.ExecutePlaylistDefaultAction(plman.ActivePlaylist, 0);',
            'var next = get_next_nonempty(idx);\n' +
            '\t\t\tif (next >= 0 && (!FooQuarkWorkspace.enabled || FooQuarkWorkspace.visible(next))) {\n' +
            '\t\t\t\tplman.ActivePlaylist = next;\n' +
            '\t\t\t\tplman.ExecutePlaylistDefaultAction(next, 0);\n' +
            '\t\t\t}');
        replace('function get_next_nonempty(idx){', 'function get_next_nonempty(idx){\n' +
            '\tif (FooQuarkWorkspace.enabled) return FooQuarkPlaylist.nextNonempty(idx);');
        replace('if (plman.GetPlaylistName(i) == "播放队列") return i;',
            'if ((!FooQuarkWorkspace.enabled || FooQuarkWorkspace.visible(i, "local")) && ' +
            'plman.GetPlaylistName(i) == "播放队列") return i;');
        replace('function on_drag_drop(action, x, y, mask) {\n\tif (y < p.list.y) {',
            'function on_drag_drop(action, x, y, mask) {\n' +
            '\tif (FooQuarkPlaylist.blockDrop(action) || y < p.list.y) {');
        replace('g_timer = false;\n\tClearQueuePlaylist();',
            'g_timer = false;\n\tif (!FooQuarkWorkspace.enabled) ClearQueuePlaylist();');
        replace('function on_metadb_changed(handles, fromhook) {\n\tp.list.setItems(false);',
            'function on_metadb_changed(handles, fromhook) {\n\tp.list.setItems(false);\n' +
            '\tif (fromhook && FooQuarkWorkspace.visible(plman.ActivePlaylist, "cloud") && FooQuarkWorkspace.artworkChanged()) {\n' +
            '\t\tfor (var group of p.list.groups) {\n' +
            '\t\t\tgroup.load_requested = 0;\n' +
            '\t\t\tg_image_cache._cachelist[group.cachekey] = null;\n' +
            '\t\t}\n\t\tfull_repaint();\n\t\treturn;\n\t}');
        replace('function on_script_unload() {\n\tg_timer',
            include('playlist.js') + '\n\nfunction on_script_unload() {\n\tg_timer');
    });
}

function patchRows(input) {
    return transform(input, (replace) => {
        replace('this.rating = fb.TitleFormat(p.headerBar.columns[j].tf).EvalWithMetadb(this.metadb);',
            'this.rating = FooQuarkPlaylist.cloudTrack(this.metadb) ? FooQuarkPlaylist.rating(this.metadb) :\n' +
            '\t\t\t\t\t\t\tfb.TitleFormat(p.headerBar.columns[j].tf).EvalWithMetadb(this.metadb);');
        replace('if (this.rating_hover && this.metadb) {\n\t\t\t\t\t\t// Rating',
            'if (this.rating_hover && FooQuarkPlaylist.cloudTrack(this.metadb)) {\n' +
            '\t\t\t\t\t\tFooQuarkPlaylist.rate(this);\n' +
            '\t\t\t\t\t}\n' +
            '\t\t\t\t\telse if (this.rating_hover && this.metadb) {\n\t\t\t\t\t\t// Rating');
        replace('if (this.tracktype < 2) {\n\t\t\t\t\t\t\t// tag to file',
            'if (this.tracktype < 2 && !FooQuarkPlaylist.cloudTrack(this.metadb)) {\n\t\t\t\t\t\t\t// tag to file');
        replace('this.showNowPlaying = function() {\n\t\tif (fb.IsPlaying && plman.PlayingPlaylist > -1) {',
            'this.showNowPlaying = function() {\n' +
            '\t\tif (FooQuarkWorkspace.enabled && !FooQuarkWorkspace.visible(plman.PlayingPlaylist)) return;\n' +
            '\t\tif (fb.IsPlaying && plman.PlayingPlaylist > -1) {');
        replace('if (cList.search_string.length <= 0) return true;',
            'if (cList.search_string.length <= 0) return true;\n' +
            '\t\tif (FooQuarkPlaylist.cloudMode()) return FooQuarkPlaylist.search(this, cList.search_string);');
        replace('this.contextMenu = function(x, y, id, row_id) {\n\t\tvar _menu',
            'this.contextMenu = function(x, y, id, row_id) {\n' +
            '\t\tif (FooQuarkPlaylist.cloudMode()) return FooQuarkPlaylist.menu(this, x, y, id);\n' +
            '\t\tvar _menu');
        replace('if (i != this.playlist && !plman.IsAutoPlaylist(i)) {',
            'if (i != this.playlist && !plman.IsAutoPlaylist(i) && ' +
            '(!FooQuarkWorkspace.enabled || FooQuarkWorkspace.visible(i, "local"))) {');
    });
}

if (require.main === module) {
    const [playlist, rows, outPlaylist, outRows] = process.argv.slice(2);
    try {
        if (!playlist || !rows || !outPlaylist || !outRows ||
            new Set([playlist, rows, outPlaylist, outRows].map(value => path.resolve(value).toLowerCase())).size !== 4) {
            throw new Error('用法 node foobox/patch-playlist.cjs <原始 jsplaylist.js> <原始 WSHplaylist.js> <输出 jsplaylist.js> <输出 WSHplaylist.js>');
        }
        const scripts = [patchPlaylist(fs.readFileSync(playlist, 'utf8')), patchRows(fs.readFileSync(rows, 'utf8'))];
        fs.writeFileSync(outPlaylist, scripts[0], { encoding: 'utf8', flag: 'wx' });
        try {
            fs.writeFileSync(outRows, scripts[1], { encoding: 'utf8', flag: 'wx' });
        } catch (error) {
            fs.unlinkSync(outPlaylist);
            throw error;
        }
    } catch (error) {
        process.stderr.write(error.message + '\n');
        process.exitCode = 1;
    }
}

module.exports = { patchPlaylist, patchRows };
