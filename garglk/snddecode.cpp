// Copyright (C) 2026 by Chris Spiegel.
//
// This file is part of Gargoyle.
//
// Gargoyle is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2 of the License, or
// (at your option) any later version.
//
// Gargoyle is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with Gargoyle; if not, write to the Free Software
// Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <sys/types.h>
#include <type_traits>
#include <utility>
#include <vector>

#include <libopenmpt/libopenmpt.hpp>
#include <mpg123.h>
#include <sndfile.hh>

#include "simplemid.h"

#include "format.h"

#include "glk.h"
#include "garglk.h"
#include "gi_blorb.h"

#include "snddecode.h"

#define giblorb_ID_MOD  (giblorb_make_id('M', 'O', 'D', ' '))
#define giblorb_ID_OGG  (giblorb_make_id('O', 'G', 'G', 'V'))
#define giblorb_ID_FORM (giblorb_make_id('F', 'O', 'R', 'M'))
#define giblorb_ID_AIFF (giblorb_make_id('A', 'I', 'F', 'F'))
#define giblorb_ID_MP3  (giblorb_make_id('M', 'P', '3', ' '))
#define giblorb_ID_WAVE (giblorb_make_id('W', 'A', 'V', 'E'))
#define giblorb_ID_MIDI (giblorb_make_id('M', 'I', 'D', 'I'))

#ifdef _MSC_VER
using ssize_t = std::make_signed_t<size_t>;
#endif

#if MPG123_API_VERSION < 46
static bool mp3_initialized;
#endif

using namespace std::literals;

namespace garglk {

std::size_t Decoder::read(void *data, std::size_t max)
{
    std::size_t n = 0;

    if (m_plays > 0) {
        n = source_read(data, max);
        if (n == 0 && (m_plays == 0xffffffff || --m_plays > 0)) {
            source_rewind();
            n = source_read(data, max);
        }
    }

    return n;
}

}

namespace {

using garglk::Decoder;
using garglk::SoundError;

class VFS {
public:
    explicit VFS(std::vector<unsigned char> buf) : m_buf(std::move(buf)) {
    }

    std::size_t size() {
        return m_buf.size();
    }

    [[nodiscard]] off_t tell() const {
        return m_offset;
    }

    off_t seek(off_t offset, int whence) {
        off_t new_offset = m_offset;

        switch (whence) {
        case SEEK_SET:
            new_offset = offset;
            break;
        case SEEK_CUR:
            new_offset += offset;
            break;
        case SEEK_END:
            new_offset = m_buf.size() + offset;
            break;
        default:
            return -1;
        }

        if (new_offset < 0) {
            return -1;
        }

        return m_offset = new_offset;
    }

    void rewind() {
        m_offset = 0;
    }

    std::size_t read(void *ptr, off_t count) {
        if (m_offset >= static_cast<off_t>(m_buf.size())) {
            return 0;
        }

        if (m_offset + count > static_cast<off_t>(m_buf.size())) {
            count = m_buf.size() - m_offset;
        }

        std::memcpy(ptr, &m_buf[m_offset], count);
        m_offset += count;

        return count;
    }

private:
    const std::vector<unsigned char> m_buf;
    off_t m_offset = 0;
};

class OpenMPTSource : public Decoder {
public:
    OpenMPTSource(const std::vector<unsigned char> &buf, glui32 plays)
        try :
        Decoder(plays),
        m_mod(buf)
    {
        set_format(48000, 2);
    } catch (const openmpt::exception &) {
        throw SoundError("can't parse MOD file");
    }

protected:
    std::size_t source_read(void *data, std::size_t max) override {
        return 8 * m_mod.read_interleaved_stereo(samplerate(), max / 8, reinterpret_cast<float *>(data));
    }

    void source_rewind() override {
        m_mod.set_position_seconds(0);
    }

private:
    openmpt::module m_mod;
};

class SndfileSource : public Decoder {
public:
    SndfileSource(std::vector<unsigned char> buf, glui32 plays) :
        Decoder(plays),
        m_vfs(std::move(buf))
    {
        SF_VIRTUAL_IO io = get_io();
        m_soundfile = SndfileHandle(io, this);
        if (!m_soundfile) {
            throw SoundError("can't open with libsndfile");
        }

        set_format(m_soundfile.samplerate(), m_soundfile.channels());
    }

    std::size_t source_read(void *data, std::size_t max) override {
        // Read whole frames so the byte count is always frame-aligned: an SDL
        // audio stream rejects a partial sample frame, and reading per-sample
        // could return an odd number of samples for a multi-channel source.
        int frame_bytes = channels() * 4;
        return m_soundfile.readf(reinterpret_cast<float *>(data), max / frame_bytes) * frame_bytes;
    }

    void source_rewind() override {
        m_vfs.rewind();
        SF_VIRTUAL_IO io = get_io();
        m_soundfile = SndfileHandle(io, this);
    }

private:
    SndfileHandle m_soundfile;
    VFS m_vfs;

    static SF_VIRTUAL_IO get_io() {
        SF_VIRTUAL_IO io;

        io.get_filelen = vio_get_filelen;
        io.seek = vio_seek;
        io.read = vio_read;
        io.write = vio_write;
        io.tell = vio_tell;

        return io;
    }

    static VFS &vfs(void *source) {
        return reinterpret_cast<SndfileSource *>(source)->m_vfs;
    }

    static sf_count_t vio_get_filelen(void *source) {
        return vfs(source).size();
    }

    static sf_count_t vio_seek(sf_count_t offset, int whence, void *source) {
        return vfs(source).seek(offset, whence);
    }

    static sf_count_t vio_read(void *ptr, sf_count_t count, void *source) {
        return vfs(source).read(ptr, count);
    }

    static sf_count_t vio_write(const void *, sf_count_t, void *) {
        throw SoundError("writing not supported");
    }

    static sf_count_t vio_tell(void *source) {
        return vfs(source).tell();
    }
};

class Mpg123Source : public Decoder {
public:
    Mpg123Source(std::vector<unsigned char> buf, glui32 plays) :
        Decoder(plays),
#if MPG123_API_VERSION < 46
        m_handle(nullptr, mpg123_delete),
#else
        m_handle(mpg123_new(nullptr, nullptr), mpg123_delete),
#endif
        m_vfs(std::move(buf))
    {
#if MPG123_API_VERSION < 46
        if (!mp3_initialized) {
            throw SoundError("mpg123 not initialized");
        }

        m_handle.reset(mpg123_new(nullptr, nullptr));
#endif
        if (!m_handle) {
            throw SoundError("can't create mp3 handle");
        }

        mpg123_replace_reader_handle(m_handle.get(), vio_read, vio_lseek, nullptr);
        if (mpg123_open_handle(m_handle.get(), this) != MPG123_OK) {
            throw SoundError("can't open mp3");
        }

        mpg123_format_none(m_handle.get());

#if MPG123_API_VERSION < 46
        if (mpg123_format(m_handle.get(), 44100, MPG123_STEREO | MPG123_MONO, MPG123_ENC_FLOAT_32) != MPG123_OK) {
#else
        if (mpg123_format2(m_handle.get(), 0, MPG123_STEREO | MPG123_MONO, MPG123_ENC_FLOAT_32) != MPG123_OK) {
#endif
            throw SoundError("can't set mp3 format");
        }

        int encoding;
        if (mpg123_getformat(m_handle.get(), &m_rate, &m_channels, &encoding) != MPG123_OK) {
            throw SoundError("can't get mp3 format information");
        }

        if (encoding != MPG123_ENC_FLOAT_32) {
            throw SoundError("can't request floating point samples for mp3");
        }

        set_format(m_rate, m_channels);
    }

    std::size_t source_read(void *data, std::size_t max) override {
        int err;
        std::size_t done;

        if (m_eof) {
            return 0;
        }

#if MPG123_API_VERSION < 46
        err = mpg123_read(m_handle.get(), static_cast<unsigned char *>(data), max, &done);
#else
        err = mpg123_read(m_handle.get(), data, max, &done);
#endif

        if (err != MPG123_OK && err != MPG123_DONE) {
            return 0;
        }

        if (err == MPG123_DONE) {
            m_eof = true;
        }

        return done;
    }

    void source_rewind() override {
        m_vfs.rewind();
        m_eof = mpg123_open_handle(m_handle.get(), this) != MPG123_OK;
    }

private:
    std::unique_ptr<mpg123_handle, decltype(&mpg123_delete)> m_handle;

    VFS m_vfs;
    long m_rate;
    int m_channels;
    bool m_eof = false;

    static VFS &vfs(void *source) {
        return reinterpret_cast<Mpg123Source *>(source)->m_vfs;
    }

    static ssize_t vio_read(void *source, void *ptr, std::size_t count) {
        return vfs(source).read(ptr, count);
    }

    static off_t vio_lseek(void *source, off_t offset, int whence) {
        return vfs(source).seek(offset, whence);
    }
};

// One Ogg Vorbis stream of an SF3 SoundFont, decoded through libsndfile
// to mono 16-bit samples. simplemid decodes a font's streams on several
// threads at once, which is safe: each call has its own handle and data.
std::optional<std::vector<std::int16_t>> decode_vorbis(const std::uint8_t *data, std::size_t size)
{
    struct Memory {
        const std::uint8_t *data;
        sf_count_t size;
        sf_count_t at;
    };

    SF_VIRTUAL_IO io;
    io.get_filelen = [](void *user) -> sf_count_t {
        return static_cast<Memory *>(user)->size;
    };
    io.seek = [](sf_count_t offset, int whence, void *user) -> sf_count_t {
        auto *memory = static_cast<Memory *>(user);
        sf_count_t base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? memory->at : memory->size;
        if (base + offset < 0 || base + offset > memory->size) {
            return -1;
        }
        return memory->at = base + offset;
    };
    io.read = [](void *out, sf_count_t count, void *user) -> sf_count_t {
        auto *memory = static_cast<Memory *>(user);
        sf_count_t n = std::max<sf_count_t>(0, std::min(count, memory->size - memory->at));
        std::memcpy(out, memory->data + memory->at, static_cast<std::size_t>(n));
        memory->at += n;
        return n;
    };
    io.write = [](const void *, sf_count_t, void *) -> sf_count_t {
        return 0;
    };
    io.tell = [](void *user) -> sf_count_t {
        return static_cast<Memory *>(user)->at;
    };

    Memory memory{data, static_cast<sf_count_t>(size), 0};
    SndfileHandle file(io, &memory);
    if (!file || file.channels() != 1) {
        return std::nullopt;
    }

    std::vector<std::int16_t> samples;
    std::int16_t buf[4096];
    sf_count_t n;
    while ((n = file.read(buf, 4096)) > 0) {
        samples.insert(samples.end(), buf, buf + n);
    }

    if (samples.empty()) {
        return std::nullopt;
    }

    return samples;
}

// The SoundFont Gargoyle ships with, installed in its data directory.
constexpr const char *BUNDLED_SOUNDFONT = "GeneralUser-GS.sf3";

// The SoundFonts MIDI plays through: those configured, the first listed
// first, or if none of them loads, the system's default SoundFont (where
// FluidSynth would look for one), or failing that, the one Gargoyle ships
// with. They're loaded the first time MIDI plays and kept, since a
// SoundFont never changes once loaded and can take a while to load.
std::vector<std::shared_ptr<const simplemid::SoundFont>> midi_soundfonts()
{
    static std::mutex mutex;
    static std::optional<std::vector<std::shared_ptr<const simplemid::SoundFont>>> fonts;

    std::lock_guard<std::mutex> lock(mutex);

    if (!fonts.has_value()) {
        fonts.emplace();

        // The configuration stores SoundFonts last listed first.
        for (auto it = gli_conf_soundfonts.rbegin(); it != gli_conf_soundfonts.rend(); ++it) {
            try {
                fonts->push_back(simplemid::SoundFont::load(*it, decode_vorbis));
            } catch (const simplemid::Error &) {
            }
        }

        if (fonts->empty()) {
            auto paths = simplemid::default_soundfont_paths();
            paths.push_back(Format("{}/{}", garglk::windatadir(), BUNDLED_SOUNDFONT));
            paths.push_back(BUNDLED_SOUNDFONT);

            for (const auto &path : paths) {
                try {
                    fonts->push_back(simplemid::SoundFont::load(path, decode_vorbis));
                    break;
                } catch (const simplemid::Error &) {
                }
            }
        }
    }

    if (fonts->empty()) {
        throw SoundError("no SoundFont available for MIDI");
    }

    return *fonts;
}

class MidiSource : public Decoder {
public:
    // simplemid repeats the song itself (seamlessly, the end of one pass
    // ringing into the start of the next) and lets the last pass ring out,
    // so the decoder plays once.
    MidiSource(const std::vector<unsigned char> &buf, glui32 plays) :
        Decoder(plays == 0 ? 0 : 1)
    {
        simplemid::Settings settings;
        settings.sample_rate = 48000;
        settings.reverb = gli_conf_midi_reverb;
        settings.chorus = gli_conf_midi_chorus;
        settings.plays = plays == 0xffffffff ? 0 : std::max<glui32>(plays, 1);

        try {
            m_player = std::make_unique<simplemid::Player>(midi_soundfonts(), buf, settings);
        } catch (const simplemid::Error &e) {
            throw SoundError(Format("unable to play MIDI: {}", e.what()));
        }

        set_format(static_cast<int>(settings.sample_rate), 2);
    }

protected:
    std::size_t source_read(void *data, std::size_t max) override {
        // 2 channels * 4-byte float = 8 bytes/frame. max may not be frame
        // aligned (SDL's get-callback requests arbitrary sizes), so report only
        // the whole frames actually written, not max.
        return m_player->render(static_cast<float *>(data), max / 8) * 8;
    }

    void source_rewind() override {
        m_player->rewind();
    }

private:
    std::unique_ptr<simplemid::Player> m_player;
};

}

namespace garglk {

void init_decoders()
{
#if MPG123_API_VERSION < 46
    mp3_initialized = mpg123_init() == MPG123_OK;
#endif
}

int detect_format(const std::vector<unsigned char> &buf)
{
    struct Magic {
        virtual ~Magic() = default;
        [[nodiscard]] virtual bool matches(const std::vector<unsigned char> &data) const = 0;
    };

    struct MagicString : public Magic {
        MagicString(long long offset, std::string string) :
            m_offset(offset),
            m_string(std::move(string))
        {
        }

        [[nodiscard]] bool matches(const std::vector<unsigned char> &data) const override {
            if (m_offset + m_string.size() > data.size()) {
                return false;
            }

            return std::memcmp(&data[m_offset], m_string.data(), m_string.size()) == 0;
        }

    private:
        const long long m_offset;
        const std::string m_string;
    };

    struct MagicMod : public Magic {
        [[nodiscard]] bool matches(const std::vector<unsigned char> &data) const override {
            std::size_t size = std::min(openmpt::probe_file_header_get_recommended_size(), static_cast<std::size_t>(data.size()));

#ifdef GARGLK_CONFIG_OLD_LIBOPENMPT
            std::uint64_t flags = openmpt::probe_file_header_flags_default;
#else
            std::uint64_t flags = openmpt::probe_file_header_flags_default2;
#endif

            return openmpt::probe_file_header(flags, data.data(), size) == openmpt::probe_file_header_result_success;
        }
    };

    std::vector<std::pair<std::shared_ptr<Magic>, int>> magics = {
        {std::make_shared<MagicString>(0, "FORM"), giblorb_ID_FORM},
        {std::make_shared<MagicString>(0, "RIFF"), giblorb_ID_WAVE},
        {std::make_shared<MagicString>(0, "OggS"), giblorb_ID_OGG},
        {std::make_shared<MagicString>(0, "MThd"), giblorb_ID_MIDI},

        {std::make_shared<MagicMod>(), giblorb_ID_MOD},

        // ID3-tagged MP3s have a magic string, but untagged MP3
        // files don't, as they are just collections of frames, each
        // with a sync header. All MP3 sync headers start with an
        // 11-bit frame sync which is set to all ones. The next 4
        // bits can be anything except all zeros, and the bit
        // following that can be 0 or 1, giving 6 possible values
        // for the first 2 bytes of the frame. This may well have
        // false positives, but mpg123 will then hopefully fail to
        // load the file.
        {std::make_shared<MagicString>(0, "ID3"), giblorb_ID_MP3},
        {std::make_shared<MagicString>(0, "\xff\xe2"), giblorb_ID_MP3},
        {std::make_shared<MagicString>(0, "\xff\xe3"), giblorb_ID_MP3},
        {std::make_shared<MagicString>(0, "\xff\xf2"), giblorb_ID_MP3},
        {std::make_shared<MagicString>(0, "\xff\xf3"), giblorb_ID_MP3},
        {std::make_shared<MagicString>(0, "\xff\xfa"), giblorb_ID_MP3},
        {std::make_shared<MagicString>(0, "\xff\xfb"), giblorb_ID_MP3},
    };

    for (const auto &[magic, type] : magics) {
        if (magic->matches(buf)) {
            return type;
        }
    }

    return 0;
}

Expected<std::pair<int, std::vector<unsigned char>>> load_bleep_resource(glui32 snd)
{
    if (snd != 1 && snd != 2) {
        return "invalid bleep selected"s;
    }

    auto data = gli_bleeps.at(snd);
    return {{detect_format(data), std::move(data)}};
}

Expected<std::pair<int, std::vector<unsigned char>>> load_sound_resource(glui32 snd)
{
    std::vector<unsigned char> data;

    if (giblorb_get_resource_map() != nullptr) {
        glui32 type;

        if (!giblorb_copy_resource(giblorb_ID_Snd, snd, type, data)) {
            return "can't get blorb resource"s;
        }

        return {{static_cast<int>(type), std::move(data)}};
    } else {
        const auto &resource_map = gli_get_resource_map(giblorb_ID_Snd);
        if (!resource_map.empty()) {
            try {
                data = resource_map.at(snd);
            } catch (const std::out_of_range &) {
                return "invalid resource"s;
            }
        } else {
            auto filename = Format("{}/SND{}", gli_workdir, snd);

            if (!garglk::read_file(filename, data)) {
                return "can't open SND file"s;
            }
        }

        return {{detect_format(data), std::move(data)}};
    }
}

std::shared_ptr<Decoder> create_decoder(int type, std::vector<unsigned char> data, glui32 plays)
{
    try {
        switch (type) {
        case giblorb_ID_MOD:
            return std::make_shared<OpenMPTSource>(data, plays);
        case giblorb_ID_AIFF:
        case giblorb_ID_FORM:
        case giblorb_ID_OGG:
        case giblorb_ID_WAVE:
            return std::make_shared<SndfileSource>(std::move(data), plays);
        case giblorb_ID_MP3:
            return std::make_shared<Mpg123Source>(std::move(data), plays);
        case giblorb_ID_MIDI:
            return std::make_shared<MidiSource>(data, plays);
        default:
            throw SoundError("unsupported sound type");
        }
    } catch (const std::bad_alloc &) {
        throw SoundError("unable to allocate");
    }
}

}
