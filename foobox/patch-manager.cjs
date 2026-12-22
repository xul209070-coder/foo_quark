const fs = require('node:fs');
const path = require('node:path');

const includeWorkspace = "include(fb.ProfilePath + 'foobox\\\\script\\\\foo_quark\\\\workspace.js');";
const includeManager = "include(fb.ProfilePath + 'foobox\\\\script\\\\foo_quark\\\\manager.js');";

function patchManager(input, privateSearch = false) {
    const eol = input.includes('\r\n') ? '\r\n' : '\n';
    let script = input.replace(/\r\n/g, '\n');
    function replace(before, after) {
        const first = script.indexOf(before);
        if (first < 0 || script.indexOf(before, first + before.length) >= 0) {
            throw new Error('当前 foobox 播放列表管理脚本的结构不受支持。 ' + before.split('\n')[0]);
        }
        script = script.slice(0, first) + after + script.slice(first + before.length);
    }

    const search = "include(fb.ProfilePath + 'foobox\\\\script\\\\js_panels\\\\search.js');";
    const searchPath = privateSearch
        ? "include(fb.ProfilePath + 'foobox\\\\script\\\\foo_quark\\\\manager-search.js');" : search;
    replace(search, includeWorkspace + '\n' + searchPath);
    replace('name = plman.GetPlaylistName(i);\n\t\t\tif (str_filter.length > 0)',
        'if (FooQuarkWorkspace.enabled && !FooQuarkWorkspace.visible(i)) continue;\n' +
        '\t\t\tname = plman.GetPlaylistName(i);\n\t\t\tif (str_filter.length > 0)');
    replace('if(g_filterbox.inputbox.text.length == 0) return idx;',
        'if(!FooQuarkWorkspace.enabled && g_filterbox.inputbox.text.length == 0) return idx;');
    replace('if (offset_active_pl < scroll ||', 'if (rowId < 0 || offset_active_pl < scroll ||');
    replace('if (!this.isVisiblePlaylist(plman.ActivePlaylist)) {',
        'if (rowId >= 0 && !this.isVisiblePlaylist(plman.ActivePlaylist)) {');
    replace('gr.GdiDrawText(boxText, g_font_track, g_color_normal_txt, this.w - tw, 0, tw, ppt.headerBarHeight + ppt.SearchBarHeight - 1, rc_txt);',
        'var countRight = this.x + this.w + cScrollBar.width - this.paddingRight;\n' +
        '\t\t\t\tgr.GdiDrawText(boxText, g_font_track, g_color_normal_txt, countRight - tw, ppt.SearchBarHeight, tw, ppt.rowHeight, rc_txt);');

    const plus = 'if (this.new_bt.checkstate("up", x, y) == ButtonStates.hover) {';
    replace(plus, plus + '\n\t\t\t\t\tif (FooQuarkWorkspace.mode === "cloud") {\n' +
        '\t\t\t\t\t\tFooQuarkWorkspace.managerCreate();\n\t\t\t\t\t} else {');
    replace('this.callRename(id, pl_idx);\n\t\t\t\t};',
        'this.callRename(id, pl_idx);\n\t\t\t\t\t}\n\t\t\t\t};');

    const reorder = 'if (cPlaylistManager.drag_target_id > (ppt.lockReservedPlaylist ? 0 : -1)) {';
    replace(reorder, 'if (FooQuarkWorkspace.mode === "cloud") {\n' +
        '\t\t\t\t\t\tFooQuarkWorkspace.managerReorder(this.actionRows, cPlaylistManager.drag_target_id);\n' +
        '\t\t\t\t\t} else ' + reorder);
    replace('if (rowId > (ppt.lockReservedPlaylist ? 0 : -1)) {',
        'if (rowId >= 0 && brw.rows[rowId] && !brw.rows[rowId].islocked) {');
    replace('ppt.headerBarHeight = ppt.SearchBarHeight + (ppt.showFilter ? ppt.rowHeight : 0);\n\t\t\tbrw.setSize',
        'get_metrics();\n\t\t\tbrw.setSize');

    replace('i == g_dragndrop_targetPlaylistId && !this.rows[i].isAutoPlaylist',
        'this.rows[i].idx == g_dragndrop_targetPlaylistId && !this.rows[i].isAutoPlaylist');
    replace('g_dragndrop_targetPlaylistId = this.activeRow;', 'g_dragndrop_targetPlaylistId = this.rows[this.activeRow].idx;');

    // The original context menu uses its visible row as a host playlist
    // index here. Filtered workspaces make those two numbers distinct.
    replace('if (plman.IsAutoPlaylist(id)) {', 'if (this.rows[id].isAutoPlaylist) {');
    replace('if (!plman.IsAutoPlaylist(id)) {', 'if (!this.rows[id].isAutoPlaylist) {');
    for (const command of ['清空列表', '移除重复项', '移除无效项']) {
        const line = script.split('\n').find((value) => value.includes(`"${command}"`) && value.includes('PlaylistItemCount(id)'));
        if (!line) throw new Error('当前 foobox 播放列表管理脚本的菜单结构不受支持。');
        replace(line, line.replace('PlaylistItemCount(id)', 'PlaylistItemCount(this.rows[id].idx)'));
    }
    return (script.trimEnd() + '\n\n' + includeManager + '\n').replace(/\n/g, eol);
}

function patchSearch(input) {
    const targets = [
        'if (plman.GetPlaylistName(i).substr(0, 4) == "搜索 |")',
        'if (plman.GetPlaylistName(i) == "搜索结果")',
        'if (plman.GetPlaylistName(i).substr(0, listname.length) == listname)'
    ];
    let script = input;
    for (const target of targets) {
        const index = script.indexOf(target);
        if (index < 0 || script.indexOf(target, index + target.length) >= 0) {
            throw new Error('当前 foobox 搜索脚本的结构不受支持。');
        }
        script = script.slice(0, index) + target.replace('if (',
            'if ((!FooQuarkWorkspace.enabled || FooQuarkWorkspace.visible(i, "local")) && ') +
            script.slice(index + target.length);
    }
    const construction = 'this.inputbox = new oInputbox(0, 0, "", (ppts.source == 1) ? "搜索当前列表" : "搜索媒体库", g_color_normal_txt, 0, 0, g_color_selected_bg, g_onSearch, "g_searchbox");';
    const index = script.indexOf(construction);
    if (index < 0 || script.indexOf(construction, index + construction.length) >= 0) {
        throw new Error('当前 foobox 搜索框的结构不受支持。');
    }
    const eol = input.includes('\r\n') ? '\r\n' : '\n';
    const updated = construction.replace('this.inputbox =', 'var owner = this;' + eol + '\t\tvar box =')
        .replace('g_onSearch, "g_searchbox"', 'function () {' + eol + '\t\t\tif (owner.inputbox === box) return g_onSearch();' +
            eol + '\t\t}, "g_searchbox"') + eol + '\t\tthis.inputbox = box;';
    script = script.slice(0, index) + updated + script.slice(index + construction.length);
    return script;
}

if (require.main === module) {
    const [input, output, searchInput, searchOutput] = process.argv.slice(2);
    if (!input || !output || path.resolve(input).toLowerCase() === path.resolve(output).toLowerCase()) {
        process.stderr.write('用法 node foobox/patch-manager.cjs <原始 jsspm.js> <新文件路径> [原始 search.js manager-search.js]\n');
        process.exitCode = 1;
    } else {
        try {
            if (!!searchInput !== !!searchOutput) throw new Error('请同时指定搜索脚本的原文件和输出路径。');
            const patched = patchManager(fs.readFileSync(input, 'utf8'), !!searchInput);
            if (searchInput) fs.writeFileSync(searchOutput, patchSearch(fs.readFileSync(searchInput, 'utf8')), { encoding: 'utf8', flag: 'wx' });
            fs.writeFileSync(output, patched, { encoding: 'utf8', flag: 'wx' });
            process.stdout.write(path.resolve(output) + '\n');
        } catch (error) {
            process.stderr.write(error.message + '\n');
            process.exitCode = 1;
        }
    }
}

module.exports = patchManager;
module.exports.patchSearch = patchSearch;
