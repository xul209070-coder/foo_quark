const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const { patchPlaylist, patchRows } = require('../foobox/patch-playlist.cjs');

const noop = () => {};
const cloudHandle = { RawPath: 'quark://default/a/audio.flac', SubSong: 7 };
cloudHandle.Compare = handle => handle === cloudHandle;
const calls = [];
const menu = [];
const list = { playlist: 2, offset: 12, totalRows: 55, totalRowVisible: 12, setItems: noop, showFocusedItem: noop };
const names = ['Local', 'Empty', 'Cloud A', 'Cloud B'];
const playlists = [[{ RawPath: 'file://local.flac' }], [], [cloudHandle], []];
const ids = ['L', 'E', 'A', 'B'];
let choice = 0;
let selected = cloudHandle;
const plman = {
    ActivePlaylist: 0,
    PlaylistCount: names.length,
    GetPlaylistName: index => names[index],
    PlaylistItemCount: index => playlists[index].length,
    IsPlaylistLocked: () => false,
    FindByGUID: id => ids.indexOf(id),
    ClearPlaylistSelection: noop,
    SetPlaylistSelectionSingle: noop,
    SetPlaylistFocusItem: (index, row) => calls.push(['focus', index, row]),
    GetPlaylistSelectedItems: () => ({ 0: selected, Count: 1 }),
    UndoBackup: noop,
    InsertPlaylistItems: (index, at, inputs) => playlists[index].splice(at, 0, inputs[0]),
    RemovePlaylistSelection: index => playlists[index].splice(0, 1)
};
const workspace = {
    enabled: true,
    mode: 'local',
    refresh: noop,
    requestMode: noop,
    guid: index => ids[index],
    isCloud: index => index === 2 || index === 3,
    visible(index, mode = this.mode) { return mode === 'cloud' ? this.isCloud(index) : index === 0; },
    command(operation, fields) { calls.push([operation, fields]); return {}; }
};
const context = vm.createContext({
    clipboard: { selection: 'local clipboard' },
    FooQuarkWorkspace: workspace,
    plman,
    p: { list, scrollbar: { setCursor: noop } },
    cList: { search_string: '', inc_search_noresult: false },
    ww: 300, wh: 300, MF_STRING: 0, MF_GRAYED: 1,
    full_repaint: noop,
    fb: { TitleFormat: () => ({
        EvalWithMetadb: () => '4',
        EvalWithMetadbs: () => ['Cloud album|Band', 'Music|Another artist']
    }) },
    window: {
        GetProperty: () => '{}', SetProperty: noop, SetInterval: () => 1, SetTimeout: () => 1,
        ClearTimeout: noop, ClearInterval: noop, Repaint: noop,
        CreatePopupMenu: () => ({
            AppendMenuItem: (flags, id, label) => menu.push({ flags, id, label }),
            AppendMenuSeparator: noop,
            AppendTo: noop,
            TrackPopupMenu: () => choice
        })
    }
});
for (const name of ['on_paint', 'on_size', 'on_playlists_changed', 'update_playlist', 'on_item_focus_change',
    'on_notify_data', 'on_script_unload', 'on_mouse_lbtn_down', 'on_mouse_lbtn_up', 'on_mouse_lbtn_dblclk',
    'on_mouse_rbtn_down', 'on_mouse_rbtn_up', 'on_mouse_mbtn_up', 'on_mouse_move', 'on_mouse_wheel',
    'on_key_down', 'on_key_up', 'on_char', 'on_drag_over']) {
    context[name] = noop;
}
context.on_playlist_switch = () => { list.offset = 0; };
vm.runInContext(fs.readFileSync(path.join(__dirname, '../foobox/playlist.js'), 'utf8'), context);

const api = context.FooQuarkPlaylist;
assert.equal(api.nextNonempty(0), 0);
context.on_notify_data('foo_quark.workspace.changed', 'cloud');
plman.ActivePlaylist = 2;
context.on_playlist_switch();
assert.equal(context.clipboard.selection, null);
assert.equal(api.blockDrop({ IsInternal: true }), false);
assert.equal(api.blockDrop({ IsInternal: false }), true);
assert.equal(api.rating(cloudHandle), '4');
api.rate({ metadb: cloudHandle, rating: '4', l_rating: 4 });
assert.equal(calls[0][0], 'rating');
assert.equal(calls[0][1].path, cloudHandle.RawPath);
assert.equal(calls[0][1].subsong, 7);
assert.equal(calls[0][1].stars, 0);
api.search(list, 'artist');
assert.deepEqual(calls[1], ['focus', 2, 1]);

for (const [option, operation] of [[4, 'cover_scan'], [5, 'cover_refresh']]) {
    choice = option;
    api.menu(list, 1, 1, 0);
    assert.equal(calls.at(-1)[0], operation);
    assert.equal(calls.at(-1)[1].guid, 'A');
}

choice = 101;
api.menu(list, 1, 1, 0);
assert.deepEqual(playlists.slice(2), [[], [cloudHandle]]);
assert.ok(menu.some(item => item.id === 101 && item.label === 'Cloud B'));
assert.ok(menu.every(item => item.label !== 'Local' && item.label !== 'Empty'));
selected = playlists[0][0];
api.menu(list, 1, 1, 0);
assert.deepEqual(playlists.slice(2), [[], [cloudHandle]]);
plman.ActivePlaylist = 1;
context.on_playlist_switch();
assert.equal(api.blockDrop({ IsInternal: true }), true);

context.on_notify_data('foo_quark.workspace.changed', 'local');
plman.ActivePlaylist = 0;
context.on_playlist_switch();
assert.equal(context.clipboard.selection, 'local clipboard');
assert.equal(list.offset, 12);

if (process.argv[2]) {
    for (const [file, patch] of [['jsplaylist.js', patchPlaylist], ['jsplaylist/WSHplaylist.js', patchRows]]) {
        const original = fs.readFileSync(path.join(process.argv[2], file), 'utf8');
        const generated = patch(original);
        new vm.Script(generated, { filename: file });
        assert.throws(() => patch(generated), /结构不受支持/);
    }
}
console.log('Foobox center panel tests passed');
