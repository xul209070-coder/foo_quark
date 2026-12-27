#include "cue_text.h"

#include <iostream>
#include <stdexcept>

namespace {

using namespace foo_quark;

void require(bool value, const char* description) {
    if (!value) throw std::runtime_error(description);
}

const library::Source cue_file{{"default", "cue_id", "唱片.CUE"}, "parent", 100, 900};
const library::Source flac{{"default", "flac_id", "唱片.FLAC"}, "parent", 100000, 901};
const library::Source mp3{{"default", "mp3_id", "second.mp3"}, "parent", 100000, 902};
const auto excerpt = "\nTRACK 01 AUDIO\nINDEX 01 00:00:00\n";

template<typename... Args>
void rejected(Args&&... args) {
    try {
        cue::sanitize(std::forward<Args>(args)...);
    } catch (const std::invalid_argument&) {
        return;
    }
    throw std::runtime_error("rejected CUE was accepted");
}

std::string utf16(std::wstring_view text, bool little) {
    std::string result = little ? "\xff\xfe" : "\xfe\xff";
    for (const auto c : text) {
        const auto low = static_cast<char>(c & 0xff), high = static_cast<char>(c >> 8);
        result.push_back(little ? low : high);
        result.push_back(little ? high : low);
    }
    return result;
}

void run() {
    const std::vector siblings{flac, mp3};
    const auto text = "PERFORMER \"合唱\"\r\n  file \"唱片.flac\" wave" + std::string(excerpt) +
        "FILE second.mp3 MP3\nTRACK 02 AUDIO\nINDEX 00 00:00:00\nINDEX 01 00:00:37\n";
    const auto normalized = cue::sanitize(text, cue_file, siblings);
    require(normalized.files.size() == 2 && normalized.files[0].alias == "track-1.flac" &&
        normalized.files[0].source.path.fid == "flac_id" && normalized.files[1].alias == "track-2.mp3", "wrong file bindings");
    require(normalized.text.find("唱片") == std::string::npos &&
        normalized.text.starts_with("\xef\xbb\xbfPERFORMER \"合唱\"\r\nFILE \"track-1.flac\" WAVE\r\nTRACK 01 AUDIO\r\n"), "wrong canonical text");
    require(cue::is_media_alias("track-99.flac") && !cue::is_media_alias("track-02.flac") &&
        !cue::is_media_alias("track-1.FLAC") && !cue::is_media_alias("track-1.cue"), "wrong alias validation");

    const std::string utf8 = "FILE \"唱片.FLAC\" WAVE" + std::string(excerpt);
    const std::wstring wide = L"FILE \"唱片.FLAC\" WAVE\nTRACK 01 AUDIO\nINDEX 01 00:00:00\n";
    const std::string gb = "FILE \"\xb3\xaa\xc6\xac.FLAC\" WAVE" + std::string(excerpt);
    const std::string expected = cue::sanitize(utf8, cue_file, siblings).text;
    for (const auto& encoded : {"\xef\xbb\xbf" + utf8, utf16(wide, true), utf16(wide, false), gb}) {
        require(cue::sanitize(encoded, cue_file, siblings).text == expected, "encoding changed canonical CUE");
    }

    for (const auto* path : {"../唱片.flac", "..\\唱片.flac", "C:\\唱片.flac", "https://example.test/a.flac", "唱片.cue"}) {
        rejected("FILE \"" + std::string(path) + "\" WAVE" + std::string(excerpt), cue_file, siblings);
    }
    rejected("CDTEXTFILE \"notes.bin\"\n" + utf8, cue_file, siblings);
    rejected(std::string("\0", 1) + utf8, cue_file, siblings);
    rejected("FILE \"唱片.FLAC\" BINARY" + std::string(excerpt), cue_file, siblings);
    rejected("FILE \"唱片.FLAC\" MP3" + std::string(excerpt), cue_file, siblings);
    rejected("FILE \"唱片.FLAC\" WAVE\nTRACK 01 AUDIO\nINDEX 00 00:00:00\n", cue_file, siblings);
    rejected("FILE \"唱片.FLAC\" WAVE\nTRACK 100 AUDIO\nINDEX 01 00:00:00\n", cue_file, siblings);
    rejected("FILE \"唱片.FLAC\" WAVE\nTRACK 01 AUDIO\nINDEX 01 00:00:75\n", cue_file, siblings);
    rejected(std::string(cue::max_bytes + 1, 'x'), cue_file, siblings);
    auto wrong_parent = flac;
    wrong_parent.parent = "other_parent";
    rejected(utf8, cue_file, std::vector{wrong_parent});
    auto duplicate = flac;
    duplicate.path.fid = "other_fid";
    rejected(utf8, cue_file, std::vector{flac, duplicate});

    auto japanese = flac;
    japanese.path.name = "レッド.flac";
    require(cue::sanitize("FILE \"レッド.flac\" WAVE" + std::string(excerpt), cue_file,
        {japanese}).files.front().source.path.fid == flac.path.fid, "canonically equivalent name did not match");
    const auto renamed_audio = "FILE \"CDImage.flac\" WAVE" + std::string(excerpt);
    rejected(renamed_audio, cue_file, siblings);
    require(cue::sanitize(renamed_audio, cue_file, siblings, true).files.front().source.path.fid == flac.path.fid,
        "explicit repair did not match the unique same-basename file");
    rejected(renamed_audio, cue_file, std::vector{flac, duplicate}, true);
    rejected(renamed_audio + "FILE second.mp3 MP3\nTRACK 02 AUDIO\nINDEX 01 00:00:00\n", cue_file, siblings, true);
    rejected("FILE \"../CDImage.flac\" WAVE" + std::string(excerpt), cue_file, siblings, true);
}

} // namespace

int main() {
    try {
        run();
        std::cout << "External CUE parser contract passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
