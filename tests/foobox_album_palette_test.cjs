const assert = require("node:assert/strict");
const fs = require("node:fs");
const vm = require("node:vm");
const patchInfo = require("../foobox/patch-info.cjs");

const source = patchInfo(fs.readFileSync(process.argv[2], "utf8"));
const start = source.indexOf("on_colorscheme_update = function(c_blend)");
const finish = source.indexOf("reset_background = function()", start);
assert.ok(start >= 0 && finish > start);
const rgb = (r, g, b) => [r, g, b].reduce((color, channel) => color * 256 + channel, 0);
const channels = color => [(color >> 16) & 255, (color >> 8) & 255, color & 255];
const blend = (a, b, t) => rgb(...channels(a).map((channel, index) =>
    Math.round(channel + t * (channels(b)[index] - channel))));
const heard = [];
const base = rgb(255, 255, 255);
const context = vm.createContext({
    RGB: rgb, toRGB: channels, blendColors: blend,
    c_highlight: 0, c_default_hl: 0, c_background: base, c_background_default: base,
    g_color_selected_bg_default: rgb(180, 180, 180), fontcolor2_default: 0, fontcolor: 0,
    cbkg_bycover: true, cbkg_chroma: 5, get_imgs() {}, set_esl_color() {}, is_mood: false,
    window: { Repaint() {}, NotifyOthers(event, value) {
        if (event === "color_scheme_updated") heard.push(value && Array.from(value));
    } }
});
vm.runInContext(source.slice(start, finish), context);
context.on_colorscheme_update([80, 120, 160, 10, 50, 80]);
context.on_colorscheme_update([80, 120, 160, 160, 80, 50]);
context.on_colorscheme_update([80, 120, 160, 160, 80, 50]);
context.on_colorscheme_update(null);
assert.equal(heard.length, 3);
assert.deepEqual(heard[0].slice(0, 3), heard[1].slice(0, 3));
assert.notDeepEqual(heard[0].slice(3, 6), heard[1].slice(3, 6));
assert.equal(heard[2], null);
console.log("foobox publishes a new cover background even when its accent is unchanged");
