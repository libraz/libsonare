#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>

namespace sonare {

using AudioTags = std::map<std::string, std::string>;

struct AudioTagNormalization {
  std::string_view canonical;
  std::array<std::string_view, 6> source_keys;
  std::string_view wav_info_id;
  /// Key handed to FFmpeg's muxers so the container writes its native frame or field.
  std::string_view ffmpeg_key;
};

inline constexpr std::array<AudioTagNormalization, 10> kAudioTagNormalizations = {{
    {"title", {"title", "TIT2", "TITLE", "INAM", "©nam", ""}, "INAM", "title"},
    {"artist", {"artist", "TPE1", "ARTIST", "IART", "©ART", ""}, "IART", "artist"},
    {"album", {"album", "TALB", "ALBUM", "IPRD", "©alb", ""}, "IPRD", "album"},
    {"albumartist",
     {"albumartist", "TPE2", "ALBUMARTIST", "aART", "album_artist", ""},
     "",
     "album_artist"},
    {"date", {"date", "TDRC", "TYER", "DATE", "ICRD", "©day"}, "ICRD", "date"},
    {"genre", {"genre", "TCON", "GENRE", "IGNR", "©gen", ""}, "IGNR", "genre"},
    {"track", {"track", "TRCK", "TRACKNUMBER", "ITRK", "trkn", ""}, "ITRK", "track"},
    {"disc", {"disc", "TPOS", "DISCNUMBER", "disk", "", ""}, "", "disc"},
    {"comment", {"comment", "COMM", "COMMENT", "ICMT", "©cmt", "TXXX:comment"}, "ICMT", "comment"},
    {"composer", {"composer", "TCOM", "COMPOSER", "©wrt", "", ""}, "", "composer"},
}};

AudioTags read_audio_tags(const uint8_t* data, size_t size);
std::string_view wav_info_id_for_tag(std::string_view tag) noexcept;
/// Returns the FFmpeg tag name for a canonical key, or @p tag itself when it is not canonical.
std::string_view ffmpeg_tag_key_for(std::string_view tag) noexcept;
std::string_view sniff_optional_audio_format(const uint8_t* data, size_t size) noexcept;

}  // namespace sonare
