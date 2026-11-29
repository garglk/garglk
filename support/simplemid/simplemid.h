// Copyright 2026 Chris Spiegel.
//
// SPDX-License-Identifier: MIT

// simplemid: a small SoundFont 2 synthesizer and Standard MIDI File
// player.
//
// Typical use:
//
//     auto font = simplemid::SoundFont::load("/path/to/font.sf2");
//     simplemid::Player player({font}, midi_bytes);
//     std::vector<float> buf(2 * 1024);
//     while (auto n = player.render(buf.data(), 1024)) {
//         // n frames of interleaved stereo float PCM in buf
//     }

#ifndef SIMPLEMID_H
#define SIMPLEMID_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace simplemid {

class Error : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Decodes one Ogg Vorbis stream, for SF3 (compressed SoundFont) files.
// It's given one whole stream, in memory, from its first page through its
// last, and returns its samples as mono 16-bit PCM, or std::nullopt if it
// can't decode them (exceptions are treated the same way). A stream that
// fails silences only the sample it holds, not the font. A font's streams
// are decoded on several threads at once, so the decoder must be safe to
// call concurrently (each call with its own stream).
using VorbisDecoder = std::function<std::optional<std::vector<std::int16_t>>(const std::uint8_t *data, std::size_t size)>;

// A SoundFont 2 file, fully loaded (records and samples). Immutable once
// loaded, so one font can be shared by any number of players, on any
// number of threads.
class SoundFont {
public:
    struct Data;

    // Throws Error if the file can't be read or isn't a usable SoundFont.
    // An SF3 is read only with a decoder for its Ogg Vorbis samples, and
    // refused without one. Its samples play at the level they decode to.
    static std::shared_ptr<const SoundFont> load(const std::string &path, const VorbisDecoder &decoder = nullptr);
    static std::shared_ptr<const SoundFont> from_memory(const std::vector<std::uint8_t> &bytes, const VorbisDecoder &decoder = nullptr);
    // The same, from size bytes at data (a memory-mapped file, say), which
    // need last only for the call: nothing is kept.
    static std::shared_ptr<const SoundFont> from_memory(const std::uint8_t *data, std::size_t size, const VorbisDecoder &decoder = nullptr);

    ~SoundFont();
    SoundFont(const SoundFont &) = delete;
    SoundFont &operator=(const SoundFont &) = delete;

    // The bank's name (its INAM), possibly empty.
    const std::string &name() const;

    const Data &data() const {
        return *m_data;
    }

    explicit SoundFont(std::unique_ptr<Data> data);

private:
    std::unique_ptr<Data> m_data;
};

struct Settings {
    std::uint32_t sample_rate = 48000;

    // A factor on the output. At 1, a typical General MIDI song through a
    // typical font peaks around -4 dBFS (about 2.7 dB quieter than
    // FluidSynth at synth.gain 0.6); some fonts are hotter than that, so
    // output can exceed 1.0 and the caller should be prepared to clamp.
    // It must be finite and not negative.
    float gain = 1.0f;

    bool reverb = true;
    bool chorus = true;

    // How many times to play the song; 0 means forever. Repeats are
    // seamless: whatever is sounding at the end of one pass carries on
    // (released) into the start of the next.
    std::uint32_t plays = 1;

    // After the last play, let what's still sounding (releases, reverb)
    // ring out, for at most a few seconds, instead of stopping dead.
    bool ring_out = true;
};

class Player {
public:
    // fonts are searched in order: the first font that has a preset wins.
    // Throws Error if the MIDI data isn't a usable Standard MIDI File (or
    // RIFF RMID), if no fonts are given, or if the sample rate (8000 to
    // 384000) or gain is out of range.
    Player(std::vector<std::shared_ptr<const SoundFont>> fonts, const std::vector<std::uint8_t> &midi, const Settings &settings = Settings());
    ~Player();
    // A moved-from Player may only be destroyed or assigned to.
    Player(Player &&) noexcept;
    Player &operator=(Player &&) noexcept;
    Player(const Player &) = delete;
    Player &operator=(const Player &) = delete;

    // Render up to frames frames of interleaved stereo float PCM into out
    // (which must hold 2 * frames floats). Returns the number of frames
    // written; fewer than asked only at the very end, then 0 thereafter.
    // Can throw std::bad_alloc, and nothing else.
    std::size_t render(float *out, std::size_t frames);

    // Start again from the top, all plays available again. Sounding
    // voices are released, not cut, and the effects' tails carry on.
    void rewind();

    bool finished() const;

    // The song's length, one play, in seconds (not counting ring-out).
    double duration() const;

    std::uint32_t sample_rate() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

// The places FluidSynth looks for its default SoundFont on this platform,
// in the order tried.
std::vector<std::string> default_soundfont_paths();

// The first of default_soundfont_paths() that exists, if any.
std::optional<std::string> default_soundfont();

}

#endif
