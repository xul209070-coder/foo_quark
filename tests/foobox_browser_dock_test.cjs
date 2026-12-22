const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');

const script = fs.readFileSync(path.join(__dirname, '../foobox/browser-dock.js'), 'utf8');

for (const scale of [1, 1.25, 1.5, 2]) {
    const calls = [];
    const timers = new Map();
    let serial = 0;
    let failOnce = false;
    const z = value => Math.round(value * scale);
    const panel = () => ({
        Move(x, y, width, height) { Object.assign(this, { X: x, Y: y, Width: width, Height: height }); }
    });
    const left = panel(), right = panel();
    const window = {
        Width: z(1200), Height: z(680), ID: 42,
        GetPanel: () => left, GetFontDUI: () => ({ Name: 'Segoe UI', Size: 12 }),
        GetColourDUI: () => 0xffeeeeee,
        NotifyOthers(name, data) {
            assert.equal(name, 'foo_quark.browser.manager');
            data.hwnd = 43;
        },
        SetTimeout(callback) { timers.set(++serial, callback); return serial; },
        ClearTimeout(id) { timers.delete(id); },
        Repaint() {}
    };
    const ctx = vm.createContext({
        window, PLeft: left, PRight: right, z, leftratio: 0.3,
        g_color_background: 0xffeeeeee,
        FontTypeDUI: { playlists: 3 }, ColorTypeDUI: {},
        RGB: (r, g, b) => (r << 16) | (g << 8) | b,
        FooQuarkWorkspace: {
            enabled: true, refresh() {},
            command(name, fields) {
                calls.push([name, fields]);
                if (name === 'dock_browser' && failOnce) {
                    failOnce = false;
                    return { error: 'Resize interrupted' };
                }
                return {};
            }
        },
        on_size() { left.Move(0, 0, z(200), window.Height); },
        on_paint() {}, on_mouse_move() {}, on_mouse_lbtn_down() {},
        on_notify_data() {}, on_colours_changed() {}, on_font_changed() {}
    });
    vm.runInContext(script, ctx);
    const run = () => {
        assert.equal(timers.size, 1);
        const [id, callback] = timers.entries().next().value;
        timers.delete(id);
        callback();
    };
    const dockCalls = () => calls.filter(([name]) => name === 'dock_browser');
    const verify = () => {
        const [, fields] = dockCalls().at(-1);
        assert.equal(fields.height, window.Height);
        assert.equal(fields.viewport_width, window.Width);
        assert.equal(fields.manager_hwnd, 43);
        assert.equal(fields.width + 2, left.X);
        assert.equal(left.X + left.Width + 2, right.X);
        assert.equal(right.X + right.Width, window.Width);
    };

    ctx.on_notify_data('foo_quark.browser.toggle', true);
    run();
    verify();
    for (const width of [1450, 1650, 1920]) {
        window.Width = z(width);
        ctx.on_size();
    }
    assert.equal(dockCalls().length, 1);
    run();
    verify();
    ctx.on_size(); // The host may move HWNDs even when JS reports the same rounded size.
    run();
    assert.equal(dockCalls().length, 3);
    window.Height = z(35);
    ctx.on_size();
    run();
    assert.equal(calls.at(-1)[0], 'hide_browser');
    assert.equal(left.X, 0);

    window.Width = z(1200);
    window.Height = z(680);
    ctx.on_size();
    run();
    verify();
    failOnce = true;
    ctx.on_size();
    run();
    assert.equal(calls.at(-1)[0], 'hide_browser');
    ctx.on_size();
    run();
    verify();

    ctx.on_notify_data('color_scheme_updated', [22, 40, 60]);
    assert.equal(calls.at(-1)[0], 'theme_browser');
    assert.equal(calls.at(-1)[1].accent, 0x16283c);
    ctx.on_size();
    ctx.on_script_unload();
    assert.equal(timers.size, 0);
}

console.log('foobox dock resize, temporary collapse, recovery and palette passed at 100/125/150/200% logical scale');
