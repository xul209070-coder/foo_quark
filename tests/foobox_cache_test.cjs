const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");

const rgb = (r, g, b) => (0xff000000 | (r << 16) | (g << 8) | b);
const mix = (from, to, amount, shift) =>
    Math.round(((from >>> shift) & 255) * (1 - amount) + ((to >>> shift) & 255) * amount);
const rectangles = [];
const context = vm.createContext({
    fb: { ProfilePath: "fixture" },
    window: { SetInterval() { return 1; } },
    RGB: rgb,
    blendColors: (a, b, t) => rgb(mix(a, b, t, 16), mix(a, b, t, 8), mix(a, b, t, 0)),
    z: x => x,
    UISlider: function () { Object.assign(this, { X: 0, Y: 0, Width: 100, Height: 20, MaxValue: 9, Value: 3 }); },
    DrawThemedBox(gr, x, y, width, height, image) { rectangles.push({ x, y, width, image }); }
});
const script = fs.readFileSync(path.join(__dirname, "../foobox/cache-progress.js"), "utf8");
vm.runInContext(script, context);

for (const [bg, accent] of [
    [rgb(246, 246, 246), rgb(215, 215, 215)], [rgb(29, 37, 45), rgb(64, 77, 89)],
    [rgb(234, 213, 230), rgb(161, 52, 126)], [rgb(119, 119, 119), rgb(118, 118, 118)]
]) {
    const color = context.FooQuarkCacheColour(bg, accent);
    const a = context.FooQuarkLuminance(bg);
    const b = context.FooQuarkLuminance(color);
    assert.ok((Math.max(a, b) + 0.05) / (Math.min(a, b) + 0.05) >= 3);
}

Object.assign(context, {
    c_background: rgb(49, 57, 65), c_seekoverlay: rgb(63, 67, 82),
    FooQuarkCacheProgress: { size: 1000, ranges: [[0, 100], [500, 600]], bytes: 200, shared: true }
});
const slider = context.FooQuarkCacheSlider("empty", "played", {Width: 8, Height: 20});
slider.Paint({
    FillSolidRect(x, y, width, height) { rectangles.push({ x, y, width, height }); },
    DrawImage() {}
});
assert.equal(rectangles.find(row => row.image === "played").width, 33);
assert.deepEqual(rectangles.filter(row => row.height).map(row => [row.x, row.y, row.width]),
    [[0, 16, 100], [0, 16, 10], [50, 16, 10]]);
console.log("foobox cache strip contrast and disjoint file-byte intervals passed");
