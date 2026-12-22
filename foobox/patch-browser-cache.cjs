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

if (require.main === module) {
    const [splitter, bottom, outputSplitter, outputBottom] = process.argv.slice(2);
    fs.writeFileSync(outputSplitter, patchSplitter(fs.readFileSync(splitter, 'utf8')), {encoding: 'utf8', flag: 'wx'});
    fs.writeFileSync(outputBottom, patchBottomBar(fs.readFileSync(bottom, 'utf8')), {encoding: 'utf8', flag: 'wx'});
}

module.exports = {patchSplitter, patchBottomBar};
