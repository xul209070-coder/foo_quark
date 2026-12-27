// foo_quark foobox integration. This file is included by the patched panels.
var FooQuarkWorkspace = (function () {
    var folder = fb.ProfilePath + "foo_quark\\";
    var statePath = folder + "foobox-workspace.json";
    var commandPath = folder + "foobox-command.json";
    var cloud = {};
    var hidden = {};
    var empty = "";
    var cache = "";
    var sequence = 0;
    var coverRevision = "";

    function normalize(value) {
        var text = String(value || "").replace(/[{}-]/g, "").toUpperCase();
        if (!/^[0-9A-F]{32}$/.test(text)) return "";
        return "{" + text.substr(0, 8) + "-" + text.substr(8, 4) + "-" + text.substr(12, 4) + "-" +
            text.substr(16, 4) + "-" + text.substr(20, 12) + "}";
    }

    var api = {
        enabled: false,
        mode: "local",
        selected: "",

        artworkChanged: function () {
            try {
                var filename = folder + "artwork-revision.txt";
                var revision = utils.FileExists(filename) ? utils.ReadTextFile(filename, 65001) : "";
                if (!revision || revision === coverRevision) return false;
                coverRevision = revision;
                return true;
            } catch (error) {
                return false;
            }
        },

        guid: function (index) {
            if (index < 0 || index >= plman.PlaylistCount) return "";
            return normalize(plman.GetGUID(index));
        },

        refresh: function () {
            var text = "";
            try {
                if (utils.FileExists(statePath)) text = utils.ReadTextFile(statePath, 65001);
                if (text === cache) return false;
                var next = text ? JSON.parse(text) : null;
                if (next && (next.version !== 1 || !Array.isArray(next.cloud))) return false;
                var nextCloud = {};
                var nextHidden = {};
                if (next) {
                    for (var i = 0; i < next.cloud.length; ++i) {
                        var id = normalize(typeof next.cloud[i] === "string" ? next.cloud[i] : next.cloud[i].guid);
                        if (id) nextCloud[id] = true;
                    }
                    if (Array.isArray(next.hidden)) next.hidden.forEach(function (value) {
                        var id = normalize(value);
                        if (id) nextHidden[id] = true;
                    });
                }
                cloud = nextCloud;
                hidden = nextHidden;
                empty = normalize(next ? next.empty : "");
                api.selected = normalize(next ? next.selected : "");
                api.enabled = !!next && next.enabled !== false;
                cache = text;
                return true;
            } catch (error) {
                return false;
            }
        },

        isCloud: function (index) {
            return !!cloud[api.guid(index)];
        },

        visible: function (index, mode) {
            var id = api.guid(index);
            if (!id || id === empty || hidden[id]) return false;
            return (mode || api.mode) === "cloud" ? !!cloud[id] : !cloud[id];
        },

        first: function (mode) {
            for (var i = 0; i < plman.PlaylistCount; ++i) if (api.visible(i, mode)) return i;
            return -1;
        },

        emptyIndex: function () {
            if (!empty) return -1;
            return plman.FindByGUID(empty);
        },

        requestMode: function () {
            var query = { mode: api.mode };
            window.NotifyOthers("foo_quark.workspace.request", query);
            api.mode = query.mode === "cloud" ? "cloud" : "local";
            return api.mode;
        },

        command: function (operation, fields) {
            var nonce = String(Date.now()) + "-" + String(window.ID) + "-" + String(++sequence);
            var request = { version: 1, nonce: nonce, op: operation };
            fields = fields || {};
            Object.keys(fields).forEach(function (key) { request[key] = fields[key]; });
            if (!utils.WriteTextFile(commandPath, JSON.stringify(request), false, 65001)) {
                return { nonce: nonce, error: "无法写入夸克工作区请求。" };
            }
            var ran = fb.RunMainMenuCommand("视图/音乐来源/应用 foobox 操作");
            if (!ran) ran = fb.RunMainMenuCommand("View/音乐来源/应用 foobox 操作");
            if (!ran) ran = fb.RunMainMenuCommand("应用 foobox 操作");
            if (!ran) return { nonce: nonce, error: "请安装支持 foobox 工作区的 foo_quark 组件。" };
            try {
                var response = JSON.parse(utils.ReadTextFile(statePath, 65001));
                if (response.nonce === nonce) {
                    api.refresh();
                    return response;
                }
            } catch (error) {
            }
            return { nonce: nonce, error: "未收到夸克工作区组件的响应。" };
        }
    };

    api.refresh();
    return api;
})();
