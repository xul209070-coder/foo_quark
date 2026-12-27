#include "catalog_repair.h"

#include <iostream>
#include <stdexcept>

using namespace foo_quark;

int main() {
    try {
        library::ScannedTrack track{0, 271.25, {
            {"title", {"???? Karaoke"}}, {"artist", {"??? & ???"}}, {"album", {"Fixture Concert CD1 [???]"}},
            {"date", {"2010"}}, {"tracknumber", {"01/12"}}, {"genre", {"POP"}},
        }, {{"samplerate", {"44100"}}}};
        const auto original = track;
        const auto apply = [&] {
            return metadata::repair_catalog_tags(track, "(01) [測試樂隊 & 合成歌手] 晚风练习 カラオケ 한국어 🎵.wav",
                "2010 合成歌手《Fixture Concert 3CD》[测试版] [WAV]");
        };
        if (!apply() || apply() || track.tags[0].values[0] != "晚风练习 カラオケ 한국어 🎵" ||
            track.tags[1].values[0] != "測試樂隊 & 合成歌手" || track.tags[2].values[0] != "Fixture Concert 3CD [测试版]" ||
            track.duration != original.duration || track.info != original.info ||
            track.tags[3] != original.tags[3] || track.tags[4] != original.tags[4] || track.tags[5] != original.tags[5]) {
            throw std::runtime_error("Catalog repair changed verified metadata or failed Unicode recovery.");
        }
        track.tags[0].values = {"¿Qué tal?"};
        track.tags[1].values = {"Björk & 宇多田ヒカル"};
        if (apply() || track.tags[0].values[0] != "¿Qué tal?" || track.tags[1].values[0] != "Björk & 宇多田ヒカル")
            throw std::runtime_error("Catalog repair changed legitimate Unicode or punctuation.");
        auto unresolved = original;
        if (metadata::repair_catalog_tags(unresolved, "No artist or number.wav", "Album") || unresolved != original)
            throw std::runtime_error("Catalog repair guessed from an unrecognized filename.");
        std::cout << "Catalog Unicode repair, identity and idempotence passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
