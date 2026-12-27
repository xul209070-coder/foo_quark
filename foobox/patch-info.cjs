const fs = require('node:fs');
const path = require('node:path');

function patchInfo(input) {
    const eol = input.includes('\r\n') ? '\r\n' : '\n';
    let script = input.replace(/\r\n/g, '\n');
    function replace(before, after) {
        const index = script.indexOf(before);
        if (index < 0 || script.indexOf(before, index + before.length) !== -1) {
            throw new Error('当前 foobox 封面和信息脚本的结构不受支持。');
        }
        script = script.slice(0, index) + after + script.slice(index + before.length);
    }

    const genre = "include(fb.ProfilePath + 'foobox\\\\script\\\\js_common\\\\Genre.js');";
    const workspace = "include(fb.ProfilePath + 'foobox\\\\script\\\\foo_quark\\\\workspace.js');";
    replace(genre, genre + '\n' + workspace);
    replace('utils.GetAlbumArtAsync(window_id, pathitem.metadb, pathitem.artId, false, pathitem.embed, true);',
        'utils.GetAlbumArtAsync(window_id, pathitem.metadb, pathitem.artId, false, ' +
        'pathitem.metadb.RawPath.indexOf("quark://") === 0 ? false : pathitem.embed, true);');
    replace('if (image_path == metadb.Path) pi.embed = true;',
        'if (metadb.RawPath.indexOf("quark://") === 0) pi.embed = false;\n' +
        '\t\t\telse if (image_path == metadb.Path) pi.embed = true;');
    replace('function on_metadb_changed(handles, fromhook) {',
        'function on_metadb_changed(handles, fromhook) {\n' +
        '\tif (fromhook && currentMetadb && currentMetadb.RawPath.indexOf("quark://") === 0 && FooQuarkWorkspace.artworkChanged()) {\n' +
        '\t\tif (color_bycover) get_imgCol = true;\n' +
        '\t\tMainController.Refresh(true, currentMetadb);\n' +
        '\t}');
    replace('function Refresh_GetImageFinished(img) {\n\t\tcurrentImage = img;',
        'function Refresh_GetImageFinished(img) {\n\t\tcurrentImage = img;\n' +
        '\t\tif (currentMetadb && currentMetadb.RawPath.indexOf("quark://") === 0 && get_imgCol) getColorSchemeFromImage();');
    replace('rating: fb.TitleFormat("%rating%"),',
        'rating: fb.TitleFormat("%rating%"),\n\tquarkRating: fb.TitleFormat("%foo_quark_rating%"),');
    replace('rating = g_tfo.rating.EvalWithMetadb(currentMetadb);',
        'rating = (currentMetadb.RawPath.indexOf("quark://") === 0 ? g_tfo.quarkRating : g_tfo.rating)\n\t\t.EvalWithMetadb(currentMetadb);');

    // Two covers can generate the same accent while their background colors differ.
    // Preserve foobox's color formulas and include the background in its change test.
    replace('var c_hl_tmp = c_highlight;', 'var c_hl_tmp = c_highlight;\n\t\tvar c_bg_tmp = c_background;');
    replace('if(c_highlight != c_hl_tmp){', [
        'var c_bg_next = cbkg_bycover && c_blend',
        '\t? blendColors(c_background_default, RGB(c_blend[3], c_blend[4], c_blend[5]), 0.06 * cbkg_chroma)',
        '\t: c_background_default;',
        'if(c_highlight != c_hl_tmp || c_bg_next != c_bg_tmp){'
    ].join('\n\t\t'));
    replace('c_background = blendColors(c_background_default, RGB(c_blend[3], c_blend[4], c_blend[5]), 0.06 * cbkg_chroma);',
        'c_background = c_bg_next;');

    const click = 'var derating_flag = (i == rating ? true : false);';
    replace(click, [
        'if (currentMetadb.RawPath.indexOf("quark://") === 0) {',
        '\tvar stars = i == rating ? 0 : i;',
        '\tvar result;',
        '\ttry {',
        '\t\tresult = FooQuarkWorkspace.command("rating", {',
        '\t\t\tpath: currentMetadb.RawPath, subsong: currentMetadb.SubSong, stars: stars',
        '\t\t});',
        '\t} catch (error) {',
        '\t\tresult = { error: "无法更新夸克评分。" };',
        '\t}',
        '\tif (result.error) fb.ShowPopupMessage(result.error, "夸克网盘");',
        '\telse {',
        '\t\trating = stars;',
        '\t\twindow.RepaintRect(0, infobar_y, ww, infobar_h);',
        '\t}',
        '\treturn;',
        '}',
        click
    ].join('\n\t\t\t\t'));
    return script.replace(/\n/g, eol);
}

if (require.main === module) {
    const [input, output] = process.argv.slice(2);
    if (!input || !output || path.resolve(input).toLowerCase() === path.resolve(output).toLowerCase()) {
        process.stderr.write('用法 node foobox/patch-info.cjs <原始 infoArt.js> <新文件路径>\n');
        process.exitCode = 1;
    } else {
        try {
            const patched = patchInfo(fs.readFileSync(input, 'utf8'));
            fs.writeFileSync(output, patched, { encoding: 'utf8', flag: 'wx' });
            process.stdout.write(path.resolve(output) + '\n');
        } catch (error) {
            process.stderr.write(error.message + '\n');
            process.exitCode = 1;
        }
    }
}

module.exports = patchInfo;
