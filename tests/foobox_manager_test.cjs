const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const patchManager = require('../foobox/patch-manager.cjs');
const patchInfo = require('../foobox/patch-info.cjs');

const root = path.resolve(__dirname, '..');
const runtime = (name) => fs.readFileSync(path.join(root, 'foobox', name), 'utf8');
const guid = (char) => `{${char.repeat(8)}-${char.repeat(4)}-${char.repeat(4)}-${char.repeat(4)}-${char.repeat(12)}}`;

function fixture(savedView) {
    const names = ['Local 1', 'Cloud 1', 'Cloud 2', 'Local 2', 'Cloud 3', 'Empty', 'Playback'];
    const ids = Array.from({ length: names.length }, (_, i) => guid(String(i + 1)));
    const file = { version: 1, cloud: [ids[1], ids[2], ids[4]], hidden: [ids[6]], empty: ids[5] };
    const properties = new Map();
    if (savedView) properties.set('foo_quark.workspace', JSON.stringify(savedView));
    const command = [];
    const notifications = [];
    const popups = [];
    let request;
    let active = 3;
    let input = 'Created';
    let menuChoice = 0;
    const callbacks = [];
    const search = { repaint() {}, on_init() { this.inputbox = { text: '', w: 100, h: 20,
        on_focus() {}, setSize(width, height) { this.w = width; this.h = height; } }; } };
    search.on_init();

    const context = vm.createContext({
        plman: {
            get PlaylistCount() { return names.length; },
            get ActivePlaylist() { return active; },
            set ActivePlaylist(value) { active = value; context.on_playlist_switch(); },
            GetGUID(index) { return ids[index].toLowerCase(); },
            FindByGUID(value) { return ids.indexOf(value.toUpperCase()); },
            GetPlaylistName(index) { return names[index]; }
        },
        fb: {
            ProfilePath: 'X:\\example\\',
            RunMainMenuCommand(name) {
                assert.equal(name, '视图/音乐来源/应用 foobox 操作');
                command.push(request);
                file.nonce = request.nonce;
                file.selected = ids[1];
                return true;
            },
            ShowPopupMessage(value) { popups.push(value); }
        },
        utils: {
            FileExists() { return true; },
            ReadTextFile() { return JSON.stringify(file); },
            WriteTextFile(name, value) { request = JSON.parse(value); return true; },
            InputBox() { return input; }
        },
        window: {
            ID: 7,
            Repaint() {},
            NotifyOthers(...args) { notifications.push(args); },
            GetProperty(name, fallback) { return properties.get(name) ?? fallback; },
            SetProperty(name, value) { properties.set(name, value); },
            SetTimeout(callback) { callbacks.push(callback); return callbacks.length; },
            SetInterval(callback) { callbacks.push(callback); return callbacks.length; },
            ClearInterval() {},
            CreatePopupMenu() {
                return { AppendMenuItem() {}, AppendMenuSeparator() {}, TrackPopupMenu() { return menuChoice; }, Dispose() {} };
            }
        },
        ppt: { headerBarHeight: 40, rowHeight: 20, showFilter: true },
        brw: {
            actionRows: [], activeRow: -1, inputboxID: -1, rows: [],
            scrollbar: { updateScrollbar() {} },
            populate() {
                this.rows = ids.flatMap((unused, i) => context.FooQuarkWorkspace.visible(i) ? [{ idx: i }] : []);
            },
            getRowIdFromIdx(value) { return this.rows.findIndex((row) => row.idx === value); },
            repaint() {}, getlimits() {}, context_menu() {}, callRename() {}
        },
        get_metrics() { context.ppt.headerBarHeight = 40; },
        check_scroll(value) { return value; },
        g_filterbox: { inputbox: { text: '', edit: false } },
        g_searchbox: search,
        g_onSearch() { return context.ppts.source; },
        ppts: { source: 2 },
        filter_text: '', scroll: 0, scroll_: 0, ww: 220, wh: 320,
        z(value) { return value; },
        HtmlDialog(title, text, yes, no, callback) { callback(true, true); },
        GetKeyboardMask() { return 0; },
        KMask: { none: 0 }, VK_DELETE: 46, MF_STRING: 0, MF_GRAYED: 1,
        on_size() {}, on_paint() {}, on_mouse_lbtn_down() {}, on_mouse_lbtn_up() {}, on_mouse_lbtn_dblclk() {},
        on_mouse_rbtn_up() {}, on_key_down() {}, on_notify_data() {}, on_playlist_switch() {}, on_playlists_changed() {},
        on_script_unload() {}, on_drag_drop() {}, on_drag_leave() {}
    });
    vm.runInContext(runtime('workspace.js'), context);
    vm.runInContext(runtime('manager.js'), context);
    context.brw.populate();
    if (savedView) callbacks[1]();

    return {
        ids, command, file, notifications, popups, properties, context,
        choose(value) { menuChoice = value; },
        input(value) { input = value; },
        click(mode) {
            const y = context.ppt.headerBarHeight - 3;
            const x = mode === 'cloud' ? 150 : 30;
            context.on_mouse_lbtn_down(x, y);
            context.on_mouse_lbtn_up(x, y);
        }
    };
}

const f = fixture();
const c = f.context;
const visible = () => Array.from(c.brw.rows, (row) => row.idx);
assert.deepEqual(visible(), [0, 3]);
assert.equal(c.plman.ActivePlaylist, 3);
c.g_filterbox.inputbox.text = c.filter_text = 'local filter';
c.g_searchbox.inputbox.text = 'local search';
c.scroll = 40;
f.click('cloud');
assert.deepEqual(visible(), [1, 2, 4]);
assert.equal(c.plman.ActivePlaylist, 1);
assert.equal(c.g_onSearch(), 1);
assert.equal(c.ppts.source, 2);
assert.equal(c.g_searchbox.inputbox.text, '');
c.plman.ActivePlaylist = 2;
c.g_filterbox.inputbox.text = c.filter_text = 'cloud filter';
c.g_searchbox.inputbox.text = 'cloud search';
c.scroll = 60;
f.click('local');
assert.equal(c.plman.ActivePlaylist, 3);
assert.equal(c.filter_text, 'local filter');
assert.equal(c.g_searchbox.inputbox.text, 'local search');
assert.equal(c.scroll, 40);
f.click('cloud');
assert.equal(c.plman.ActivePlaylist, 2);
assert.equal(c.filter_text, 'cloud filter');
assert.equal(c.g_searchbox.inputbox.text, 'cloud search');
assert.equal(c.g_searchbox.inputbox.prev_text, 'cloud search');
assert.equal(c.scroll, 60);
const viewState = JSON.parse(f.properties.get('foo_quark.workspace'));
assert.equal(viewState.cloud.guid, f.ids[2]);
const restartCloud = fixture(viewState).context;
assert.equal(restartCloud.g_searchbox.inputbox.text, 'cloud search');
const restartLocal = fixture({ ...viewState, mode: 'local' }).context;
assert.equal(restartLocal.g_searchbox.inputbox.text, 'local search');
const previousVersion = fixture({ mode: 'local', local: { guid: f.ids[3], filter: 'saved', row: 0 } }).context;
assert.equal(previousVersion.g_searchbox.inputbox.text, '');
assert.equal(previousVersion.filter_text, 'saved');

c.FooQuarkWorkspace.managerReorder([0], 1);
assert.equal(f.command[0].op, 'reorder');
assert.deepEqual(f.command[0].guids, [f.ids[2], f.ids[1], f.ids[4]]);
f.choose(1);
c.brw.context_menu(10, 80, 0, false);
assert.equal(f.command[1].op, 'create');
assert.equal(f.command[1].name, 'Created');
f.input('Renamed');
c.brw.callRename(1, 2);
assert.equal(f.command[2].op, 'rename');
assert.equal(f.command[2].guid, f.ids[2]);
c.brw.actionRows = [1];
c.on_key_down(46);
assert.equal(f.command[3].op, 'remove');
assert.deepEqual(f.command[3].guids, [f.ids[2]]);
assert.equal(f.popups.length, 0);
assert(f.notifications.some((message) => message[0] === 'foo_quark.workspace.changed' && message[1] === 'cloud'));

if (process.argv[2]) {
    const panels = process.argv[2];
    const manager = fs.readFileSync(path.join(panels, 'jsspm.js'), 'utf8');
    const search = fs.readFileSync(path.join(panels, 'search.js'), 'utf8');
    const patchedManager = patchManager(manager, true);
    new vm.Script(patchedManager);
    const patchedSearch = patchManager.patchSearch(search);
    new vm.Script(patchedSearch);
    const initSource = patchedSearch.slice(patchedSearch.indexOf('this.on_init = function()'), patchedSearch.indexOf('this.reset_colors = function()'));
    let launches = 0;
    const searchContext = vm.createContext({
        ppts: { source: 1, autosearch: true }, g_color_normal_txt: 0, g_color_selected_bg: 0,
        oInputbox: function (...args) { this.search = args[8]; },
        g_onSearch() { ++launches; }
    });
    vm.runInContext(initSource + '\nthis.on_init(); var old = this.inputbox; this.on_init();', searchContext);
    searchContext.old.search();
    assert.equal(launches, 0);
    searchContext.inputbox.search();
    assert.equal(launches, 1);
    assert.throws(() => patchManager(patchedManager));

    const info = fs.readFileSync(path.join(panels, 'infoArt.js'), 'utf8');
    const patchedInfo = patchInfo(info);
    new vm.Script(patchedInfo);
    assert.throws(() => patchInfo(patchedInfo));
    const buttonSource = patchedInfo.slice(patchedInfo.indexOf('function ButtonUI_R()'), patchedInfo.indexOf('function on_key_down(vkey)'));
    const ratingCalls = [];
    const infoContext = vm.createContext({
        currentMetadb: { RawPath: 'quark://default/fixture/audio.cue', SubSong: 5 },
        rating: 0, rating_to_tag: true, tracktype: 0, infobar_y: 1, infobar_h: 10, imgw: 15, imgh: 15, ww: 100,
        FbMetadbHandleList: function () { this.UpdateFileInfoFromJSON = (tag) => ratingCalls.push(JSON.parse(tag)); },
        fb: { RunContextCommandWithMetadb: (name) => ratingCalls.push(name), ShowPopupMessage: assert.fail },
        window: { RepaintRect() {} },
        FooQuarkWorkspace: { command: (op, args) => { ratingCalls.push([op, args.path, args.subsong, args.stars]); return {}; } }
    });
    vm.runInContext(buttonSource + '\nvar button = new ButtonUI_R();\nbutton.setx(1);', infoContext);
    infoContext.button.MouseUp(3, 3, 4);
    assert.equal(infoContext.rating, 4);
    infoContext.button.MouseUp(3, 3, 4);
    assert.equal(infoContext.rating, 0);
    assert.deepEqual(ratingCalls.splice(0), [
        ['rating', 'quark://default/fixture/audio.cue', 5, 4], ['rating', 'quark://default/fixture/audio.cue', 5, 0]
    ]);
    infoContext.currentMetadb.RawPath = 'file://local.flac';
    infoContext.button.MouseUp(3, 3, 3);
    assert.deepEqual(ratingCalls, [{ RATING: 3 }, '播放统计信息/等级/3']);
}

console.log('foobox source switch, GUID membership, cloud actions, view state and ratings passed');
