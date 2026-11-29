// Copyright 2026 Chris Spiegel.
//
// SPDX-License-Identifier: MIT

// A SoundFont 2 synthesizer and Standard MIDI File player. The SoundFont
// side follows the SoundFont 2.04 specification; the MIDI side, the
// Standard MIDI File 1.0 specification and General MIDI, with the GS and
// XG resets and parameters a SoundFont synthesizer can honor.

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <thread>
#include <tuple>
#include <utility>

#include "simplemid.h"

namespace simplemid {

namespace {

constexpr double Pi = 3.14159265358979323846;
constexpr double Tau = 2.0 * Pi;
constexpr double Log2Of10 = 3.32192809488736234787;

// A float to an integer, saturating, NaN as 0: what Rust's `as` does,
// without C++'s undefined behavior for values out of range.
std::int64_t to_i64(double x)
{
    if (std::isnan(x)) {
        return 0;
    }
    if (x >= 9.2e18) {
        return std::numeric_limits<std::int64_t>::max();
    }
    if (x <= -9.2e18) {
        return std::numeric_limits<std::int64_t>::min();
    }
    return static_cast<std::int64_t>(x);
}

std::uint16_t le16(const std::uint8_t *p)
{
    return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
}

std::uint32_t le32(const std::uint8_t *p)
{
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) | (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

std::uint32_t be32(const std::uint8_t *p)
{
    return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) | (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}

std::uint16_t be16(const std::uint8_t *p)
{
    return static_cast<std::uint16_t>((p[0] << 8) | p[1]);
}

// A string up to its first zero byte, as Latin-1, here kept as
// raw bytes.
std::string latin1(const std::uint8_t *p, std::size_t n)
{
    std::string out;
    for (std::size_t i = 0; i < n && p[i] != 0; i++) {
        out.push_back(static_cast<char>(p[i]));
    }
    return out;
}

// Generator numbers.
namespace gen {
constexpr std::uint16_t StartAddrsOffset = 0;
constexpr std::uint16_t EndAddrsOffset = 1;
constexpr std::uint16_t StartloopAddrsOffset = 2;
constexpr std::uint16_t EndloopAddrsOffset = 3;
constexpr std::uint16_t StartAddrsCoarseOffset = 4;
constexpr std::uint16_t ModLfoToPitch = 5;
constexpr std::uint16_t VibLfoToPitch = 6;
constexpr std::uint16_t ModEnvToPitch = 7;
constexpr std::uint16_t InitialFilterFc = 8;
constexpr std::uint16_t InitialFilterQ = 9;
constexpr std::uint16_t ModLfoToFilterFc = 10;
constexpr std::uint16_t ModEnvToFilterFc = 11;
constexpr std::uint16_t EndAddrsCoarseOffset = 12;
constexpr std::uint16_t ModLfoToVolume = 13;
constexpr std::uint16_t ChorusEffectsSend = 15;
constexpr std::uint16_t ReverbEffectsSend = 16;
constexpr std::uint16_t Pan = 17;
constexpr std::uint16_t DelayModLfo = 21;
constexpr std::uint16_t FreqModLfo = 22;
constexpr std::uint16_t DelayVibLfo = 23;
constexpr std::uint16_t FreqVibLfo = 24;
constexpr std::uint16_t DelayModEnv = 25;
constexpr std::uint16_t AttackModEnv = 26;
constexpr std::uint16_t HoldModEnv = 27;
constexpr std::uint16_t DecayModEnv = 28;
constexpr std::uint16_t SustainModEnv = 29;
constexpr std::uint16_t ReleaseModEnv = 30;
constexpr std::uint16_t KeynumToModEnvHold = 31;
constexpr std::uint16_t KeynumToModEnvDecay = 32;
constexpr std::uint16_t DelayVolEnv = 33;
constexpr std::uint16_t AttackVolEnv = 34;
constexpr std::uint16_t HoldVolEnv = 35;
constexpr std::uint16_t DecayVolEnv = 36;
constexpr std::uint16_t SustainVolEnv = 37;
constexpr std::uint16_t ReleaseVolEnv = 38;
constexpr std::uint16_t KeynumToVolEnvHold = 39;
constexpr std::uint16_t KeynumToVolEnvDecay = 40;
constexpr std::uint16_t Instrument = 41;
constexpr std::uint16_t KeyRange = 43;
constexpr std::uint16_t VelRange = 44;
constexpr std::uint16_t StartloopAddrsCoarseOffset = 45;
constexpr std::uint16_t Keynum = 46;
constexpr std::uint16_t Velocity = 47;
constexpr std::uint16_t InitialAttenuation = 48;
constexpr std::uint16_t EndloopAddrsCoarseOffset = 50;
constexpr std::uint16_t CoarseTune = 51;
constexpr std::uint16_t FineTune = 52;
constexpr std::uint16_t SampleId = 53;
constexpr std::uint16_t SampleModes = 54;
constexpr std::uint16_t ScaleTuning = 56;
constexpr std::uint16_t ExclusiveClass = 57;
constexpr std::uint16_t OverridingRootKey = 58;

// How many generator numbers there are, 0–60.
constexpr std::size_t Count = 61;

// A generator's default, the value an instrument zone has without it.
constexpr std::int16_t default_value(std::uint16_t g)
{
    switch (g) {
    case InitialFilterFc:
        return 13500;
    case DelayModLfo:
    case DelayVibLfo:
    case DelayModEnv:
    case AttackModEnv:
    case HoldModEnv:
    case DecayModEnv:
    case ReleaseModEnv:
    case DelayVolEnv:
    case AttackVolEnv:
    case HoldVolEnv:
    case DecayVolEnv:
    case ReleaseVolEnv:
        return -12000;
    case KeyRange:
    case VelRange:
        return 0x7f00;
    case Keynum:
    case Velocity:
    case OverridingRootKey:
        return -1;
    case ScaleTuning:
        return 100;
    default:
        return 0;
    }
}

// Numbers that are no generator, ignored wherever they appear.
constexpr bool ignored(std::uint16_t g)
{
    return g == 14 || g == 18 || g == 19 || g == 20 || g == 42 || g == 49 || g == 55 || g == 59 || g == 60 || g > 60;
}

// The generators an instrument zone alone may hold.
constexpr bool instrument_only(std::uint16_t g)
{
    return g <= 4 || g == 12 || g == 45 || g == 46 || g == 47 || g == 50 || g == 53 || g == 54 || g == 57 || g == 58;
}

// Whether a modulator may have the generator as its destination.
constexpr bool destination(std::uint16_t g)
{
    return !ignored(g) && g != Instrument && g != SampleId && g != KeyRange && g != VelRange && g != Keynum && g != Velocity && g != SampleModes && g != ExclusiveClass && g != OverridingRootKey;
}
}

// ---------------------------------------------------------------------
// SoundFont records
// ---------------------------------------------------------------------

// A modulator as a zone keeps it.
struct Modulator {
    std::uint16_t source;
    // A generator number, or with link set, the index of another
    // modulator of the same zone.
    bool link;
    std::uint16_t destination;
    std::int16_t amount;
    std::uint16_t amount_source;
    std::uint16_t transform;
};

// The source word's link value.
constexpr std::uint16_t LinkSource = 127;

// A zone of a preset or instrument.
struct Zone {
    std::array<std::int16_t, gen::Count> amounts{};
    std::uint64_t has = 0;
    std::uint32_t mods_start = 0;
    std::uint32_t mods_end = 0;
    // The instrument (a preset zone's) or sample (an instrument zone's).
    std::optional<std::uint16_t> target;
    std::uint8_t key_lo = 0;
    std::uint8_t key_hi = 127;
    std::uint8_t vel_lo = 0;
    std::uint8_t vel_hi = 127;

    std::optional<std::int16_t> get(std::uint16_t g) const {
        if (g < gen::Count && (has & (std::uint64_t(1) << g)) != 0) {
            return amounts[g];
        }
        return std::nullopt;
    }

    bool holds(std::uint8_t key, std::uint8_t velocity) const {
        return key >= key_lo && key <= key_hi && velocity >= vel_lo && velocity <= vel_hi;
    }
};

struct Preset {
    std::uint16_t program;
    std::uint16_t bank;
    std::optional<std::uint32_t> global;
    std::uint32_t zones_start;
    std::uint32_t zones_end;
};

struct Instrument {
    std::optional<std::uint32_t> global;
    std::uint32_t zones_start;
    std::uint32_t zones_end;
};

// A sample header. Its addresses are points of the pool:
// as read, or for an SF3's compressed sample, where its stream decoded to.
struct Sample {
    std::uint64_t start;
    std::uint64_t end;
    std::uint64_t loop_start;
    std::uint64_t loop_end;
    std::uint32_t rate;
    std::uint8_t key;
    std::int8_t correction;
    bool playable;
    // A compressed sample's stream, by number.
    std::optional<std::uint32_t> stream;

    // The key it plays at its own rate.
    std::uint8_t root() const {
        return key < 128 ? key : 60;
    }
};

}

struct SoundFont::Data {
    std::string name;
    std::vector<Preset> presets;
    std::vector<Instrument> instruments;
    std::vector<Sample> samples;
    std::vector<Zone> preset_zones;
    std::vector<Zone> instrument_zones;
    std::vector<Modulator> modulators;
    // The preset played at each bank (0–128) and program, -1 for none.
    std::vector<std::int32_t> lookup;
    // The sample pool, and with sm24 its low bytes (else empty).
    std::vector<std::int16_t> points;
    std::vector<std::uint8_t> low;
    // Each sample's largest magnitude, in 16-bit units.
    std::vector<std::uint16_t> peaks;

    std::optional<std::uint32_t> preset(std::uint16_t bank, std::uint16_t program) const {
        if (bank > 128 || program > 127) {
            return std::nullopt;
        }
        auto p = lookup[bank * 128 + program];
        if (p < 0) {
            return std::nullopt;
        }
        return static_cast<std::uint32_t>(p);
    }

    const Zone *preset_global(const Preset &p) const {
        return p.global.has_value() ? &preset_zones[*p.global] : nullptr;
    }

    const Zone *instrument_global(const Instrument &i) const {
        return i.global.has_value() ? &instrument_zones[*i.global] : nullptr;
    }
};

namespace {

using FontData = SoundFont::Data;

// Where a SoundFont's bytes come from: a file, or memory.
class Source {
public:
    virtual ~Source() = default;
    virtual std::uint64_t size() const = 0;
    virtual void read(std::uint64_t at, void *out, std::size_t n) = 0;

    std::vector<std::uint8_t> bytes(std::uint64_t at, std::uint64_t n) {
        if (at > size() || n > size() - at) {
            throw Error("SoundFont cut short");
        }
        std::vector<std::uint8_t> out(static_cast<std::size_t>(n));
        if (n > 0) {
            read(at, out.data(), out.size());
        }
        return out;
    }
};

class FileSource : public Source {
public:
    explicit FileSource(const std::string &path) : m_file(path, std::ios::binary) {
        if (!m_file) {
            throw Error("unable to open " + path);
        }
        m_file.seekg(0, std::ios::end);
        auto end = m_file.tellg();
        if (end < 0) {
            throw Error("unable to read " + path);
        }
        m_size = static_cast<std::uint64_t>(end);
    }

    std::uint64_t size() const override {
        return m_size;
    }

    void read(std::uint64_t at, void *out, std::size_t n) override {
        m_file.clear();
        m_file.seekg(static_cast<std::streamoff>(at));
        m_file.read(static_cast<char *>(out), static_cast<std::streamsize>(n));
        if (static_cast<std::size_t>(m_file.gcount()) != n) {
            throw Error("SoundFont read error");
        }
    }

private:
    std::ifstream m_file;
    std::uint64_t m_size = 0;
};

class MemorySource : public Source {
public:
    MemorySource(const std::uint8_t *data, std::size_t size) : m_data(data), m_size(size) {
    }

    std::uint64_t size() const override {
        return m_size;
    }

    void read(std::uint64_t at, void *out, std::size_t n) override {
        std::memcpy(out, m_data + at, n);
    }

private:
    const std::uint8_t *m_data;
    std::size_t m_size;
};

// A chunk's place: its data's offset and size (cut at the file's end).
struct Chunk {
    std::array<std::uint8_t, 4> id;
    std::uint64_t at;
    std::uint64_t size;
    bool cut;

    bool is(const char *code) const {
        return std::memcmp(id.data(), code, 4) == 0;
    }
};

// The chunks from at to end, each cut at the file's end.
std::vector<Chunk> chunks(Source &src, std::uint64_t at, std::uint64_t end)
{
    std::vector<Chunk> out;
    auto len = src.size();
    while (at + 8 <= end) {
        auto head = src.bytes(at, 8);
        std::uint64_t size = le32(&head[4]);
        std::uint64_t data = at + 8;
        bool cut = data + size > len;
        out.push_back({{head[0], head[1], head[2], head[3]}, data, cut ? len - data : size, cut});
        // A pad byte after an odd size, where the byte there is zero.
        at = data + size;
        if ((size & 1) == 1 && at < end && at < len && src.bytes(at, 1)[0] == 0) {
            at++;
        }
        if (out.size() > 4096) {
            throw Error("SoundFont has more than 4,096 chunks in one list");
        }
    }
    return out;
}

// A source word in the palette; a link only where link allows it.
bool source_ok(std::uint16_t word, bool link)
{
    if ((word >> 10) >= 4) {
        return false;
    }
    unsigned index = word & 0x7f;
    if ((word & 0x80) != 0) {
        return !(index == 0 || index == 6 || (index >= 32 && index <= 63) || (index >= 98 && index <= 101) || (index >= 120 && index <= 127));
    }
    return index == 0 || index == 2 || index == 3 || index == 10 || index == 13 || index == 14 || index == 16 || (link && index == LinkSource);
}

bool is_link(std::uint16_t word)
{
    return (word & 0x80) == 0 && (word & 0x7f) == LinkSource;
}

// The most modulators a zone keeps.
constexpr std::size_t ModulatorsPerZone = 256;

// A zone's modulators as read, validated, identity resolved
// and links followed.
std::vector<Modulator> read_modulators(const std::uint8_t *raw, std::size_t count)
{
    std::size_t n = std::min(count, ModulatorsPerZone);
    std::vector<Modulator> list(n);
    std::vector<bool> ok(n);
    for (std::size_t k = 0; k < n; k++) {
        const std::uint8_t *r = raw + 10 * k;
        std::uint16_t dest = le16(r + 2);
        Modulator m;
        m.source = le16(r);
        m.link = (dest & 0x8000) != 0;
        m.destination = m.link ? (dest & 0x7fff) : dest;
        m.amount = static_cast<std::int16_t>(le16(r + 4));
        m.amount_source = le16(r + 6);
        m.transform = le16(r + 8);
        list[k] = m;
        ok[k] = source_ok(m.source, true) && source_ok(m.amount_source, false) && (m.transform == 0 || m.transform == 2) && (m.link || gen::destination(dest));
    }

    // A later identical modulator replaces an earlier one.
    std::set<std::tuple<std::uint16_t, bool, std::uint16_t, std::uint16_t, std::uint16_t>> seen;
    for (std::size_t k = n; k-- > 0;) {
        const auto &m = list[k];
        if (ok[k] && !seen.insert({m.source, m.link, m.destination, m.amount_source, m.transform}).second) {
            ok[k] = false;
        }
    }

    // Each modulator's link target, and how many valid ones feed it.
    auto target = [&](std::size_t k) -> std::optional<std::size_t> {
        if (list[k].link) {
            return list[k].destination;
        }
        return std::nullopt;
    };
    std::vector<std::size_t> feeders(n, 0);
    std::vector<std::vector<std::size_t>> fed_by(n);
    for (std::size_t k = 0; k < n; k++) {
        auto t = target(k);
        if (t.has_value() && *t < n && ok[k]) {
            feeders[*t]++;
            fed_by[*t].push_back(k);
        }
    }

    std::vector<std::size_t> work;
    for (std::size_t k = 0; k < n; k++) {
        auto t = target(k);
        bool bad_link = t.has_value() && (*t >= n || *t == k || !ok[*t] || !is_link(list[*t].source));
        bool unfed = is_link(list[k].source) && feeders[k] == 0;
        if (ok[k] && (bad_link || unfed)) {
            work.push_back(k);
        }
    }

    auto ignore = [&](std::size_t k) {
        if (!ok[k]) {
            return;
        }
        ok[k] = false;
        auto t = target(k);
        if (t.has_value() && *t < n) {
            if (feeders[*t] > 0) {
                feeders[*t]--;
            }
            if (feeders[*t] == 0 && ok[*t] && is_link(list[*t].source)) {
                work.push_back(*t);
            }
        }
        for (auto f : fed_by[k]) {
            if (ok[f]) {
                work.push_back(f);
            }
        }
    };

    auto drain = [&] {
        while (!work.empty()) {
            auto k = work.back();
            work.pop_back();
            ignore(k);
        }
    };
    drain();

    // A chain that comes back to itself: every modulator on it.
    std::vector<std::uint8_t> mark(n, 0);
    for (std::size_t k = 0; k < n; k++) {
        if (mark[k] != 0 || !ok[k]) {
            continue;
        }
        std::vector<std::size_t> path;
        std::size_t at = k;
        while (true) {
            if (mark[at] == 1) {
                auto from = std::find(path.begin(), path.end(), at);
                work.insert(work.end(), from, path.end());
                break;
            }
            if (mark[at] == 2) {
                break;
            }
            mark[at] = 1;
            path.push_back(at);
            auto t = target(at);
            if (t.has_value() && *t < n && ok[*t]) {
                at = *t;
            } else {
                break;
            }
        }
        for (auto p : path) {
            mark[p] = 2;
        }
    }
    drain();

    // The kept ones, their links renumbered within what is kept.
    std::vector<std::uint16_t> place(n, 0xffff);
    std::uint16_t kept = 0;
    for (std::size_t k = 0; k < n; k++) {
        if (ok[k]) {
            place[k] = kept++;
        }
    }
    std::vector<Modulator> out;
    for (std::size_t k = 0; k < n; k++) {
        if (ok[k]) {
            auto m = list[k];
            if (m.link) {
                m.destination = place[m.destination];
            }
            out.push_back(m);
        }
    }
    return out;
}

std::uint64_t saturating_add(std::uint64_t a, std::uint64_t b)
{
    return a > std::numeric_limits<std::uint64_t>::max() - b ? std::numeric_limits<std::uint64_t>::max() : a + b;
}

std::uint64_t saturating_mul(std::uint64_t a, std::uint64_t b)
{
    return b != 0 && a > std::numeric_limits<std::uint64_t>::max() / b ? std::numeric_limits<std::uint64_t>::max() : a * b;
}

// What reading a font may claim, in bytes: 32 for each
// byte of the file, and 256 MB over. The
// records a font's few bytes can describe (zones that share modulators,
// presets that name the same huge instrument) are counted as though they
// were each spelled out, so that a small hostile file can neither take a
// great deal of memory nor make each note on walk billions of zones.
class Budget {
public:
    explicit Budget(std::uint64_t file_bytes) : m_left(saturating_add(saturating_mul(file_bytes, 32), std::uint64_t(256) << 20)) {
    }

    void claim(std::uint64_t count, std::uint64_t each) {
        auto bytes = saturating_mul(count, each);
        if (bytes > m_left) {
            throw Error("SoundFont too large or too complex to play");
        }
        m_left -= bytes;
    }

private:
    std::uint64_t m_left;
};

// The ranges of a level's records: the objects' zones (from their headers)
// and the zones' generators and modulators (from their bags).
struct Level {
    bool preset;
    std::vector<std::size_t> heads;
    const std::vector<std::uint8_t> &bags;
    const std::vector<std::uint8_t> &mods;
    const std::vector<std::uint8_t> &gens;
    std::size_t targets;
    Budget &budget;
    std::map<std::pair<std::size_t, std::size_t>, std::pair<std::uint32_t, std::uint32_t>> read{};

    std::pair<std::uint32_t, std::uint32_t> modulators_of(std::size_t start, std::size_t end, FontData &font) {
        auto key = std::make_pair(start, end);
        auto found = read.find(key);
        if (found != read.end()) {
            return found->second;
        }
        auto list = read_modulators(mods.data() + 10 * start, end - start);
        budget.claim(list.size(), sizeof(Modulator));
        auto first = static_cast<std::uint32_t>(font.modulators.size());
        font.modulators.insert(font.modulators.end(), list.begin(), list.end());
        auto r = std::make_pair(first, static_cast<std::uint32_t>(font.modulators.size()));
        read.emplace(key, r);
        return r;
    }

    // Object k's zone indices, clamped to the zones there are.
    std::optional<std::pair<std::size_t, std::size_t>> zones(std::size_t k) const {
        std::size_t real = bags.size() / 4 - 1;
        std::size_t a = std::min(heads[k], real);
        std::size_t b = std::min(heads[k + 1], real);
        if (a <= b) {
            return std::make_pair(a, b);
        }
        return std::nullopt;
    }

    enum class Read {
        Global,
        Ordinary,
        Ignored,
    };

    // Zone z of an object: global, ordinary or ignored, with its ranges
    // defaulting to the object's global zone's.
    Read zone(std::size_t z, bool first_of_many, const Zone *global, FontData &font, Zone &out) {
        std::size_t gcount = gens.size() / 4 - 1;
        std::size_t mcount = mods.size() / 10 - 1;
        std::size_t g0 = std::min<std::size_t>(le16(&bags[4 * z]), gcount);
        std::size_t m0 = std::min<std::size_t>(le16(&bags[4 * z + 2]), mcount);
        std::size_t g1 = std::min<std::size_t>(le16(&bags[4 * z + 4]), gcount);
        std::size_t m1 = std::min<std::size_t>(le16(&bags[4 * z + 6]), mcount);
        if (g0 > g1 || m0 > m1) {
            return Read::Ignored;
        }

        auto terminal = preset ? gen::Instrument : gen::SampleId;
        auto misplaced_op = preset ? gen::SampleId : gen::Instrument;
        Zone zone;
        bool first_key_range = false;
        bool past_target = false;
        bool bad_target = false;
        for (std::size_t g = g0; g < g1; g++) {
            std::size_t k = g - g0;
            std::uint16_t op = le16(&gens[4 * g]);
            auto amount = static_cast<std::int16_t>(le16(&gens[4 * g + 2]));
            if (past_target) {
                continue;
            }
            if (op == terminal) {
                auto t = static_cast<std::uint16_t>(amount);
                if (t >= targets) {
                    bad_target = true;
                } else {
                    zone.target = t;
                }
                past_target = true;
                continue;
            }
            bool misplaced = op == misplaced_op || gen::ignored(op) || (preset && gen::instrument_only(op));
            bool out_of_order = (op == gen::KeyRange && k != 0) || (op == gen::VelRange && !(k == 0 || (k == 1 && first_key_range)));
            if (k == 0 && op == gen::KeyRange) {
                first_key_range = true;
            }
            if (misplaced || out_of_order) {
                continue;
            }
            zone.amounts[op] = amount;
            zone.has |= std::uint64_t(1) << op;
        }
        if (bad_target) {
            return Read::Ignored;
        }

        auto range = [&](std::uint16_t g, std::uint8_t &lo, std::uint8_t &hi, std::optional<std::pair<std::uint8_t, std::uint8_t>> fallback) {
            auto a = zone.get(g);
            if (a.has_value()) {
                auto v = static_cast<std::uint16_t>(*a);
                lo = static_cast<std::uint8_t>(v & 0xff);
                hi = static_cast<std::uint8_t>(v >> 8);
            } else if (fallback.has_value()) {
                lo = fallback->first;
                hi = fallback->second;
            } else {
                lo = 0;
                hi = 127;
            }
        };

        if (zone.target.has_value()) {
            std::optional<std::pair<std::uint8_t, std::uint8_t>> gk, gv;
            if (global != nullptr) {
                gk = std::make_pair(global->key_lo, global->key_hi);
                gv = std::make_pair(global->vel_lo, global->vel_hi);
            }
            range(gen::KeyRange, zone.key_lo, zone.key_hi, gk);
            range(gen::VelRange, zone.vel_lo, zone.vel_hi, gv);
            std::tie(zone.mods_start, zone.mods_end) = modulators_of(m0, m1, font);
            out = zone;
            return Read::Ordinary;
        } else if (first_of_many && (zone.has != 0 || m0 != m1)) {
            range(gen::KeyRange, zone.key_lo, zone.key_hi, std::nullopt);
            range(gen::VelRange, zone.vel_lo, zone.vel_hi, std::nullopt);
            std::tie(zone.mods_start, zone.mods_end) = modulators_of(m0, m1, font);
            out = zone;
            return Read::Global;
        } else {
            return Read::Ignored;
        }
    }

    // Object k's global zone and ordinary zones, appended to the font's.
    std::tuple<std::optional<std::uint32_t>, std::uint32_t, std::uint32_t> object(std::size_t k, FontData &font) {
        auto &zones_out = preset ? font.preset_zones : font.instrument_zones;
        auto range = zones(k);
        if (!range.has_value()) {
            auto at = static_cast<std::uint32_t>(zones_out.size());
            return {std::nullopt, at, at};
        }
        bool many = range->second - range->first > 1;
        std::optional<Zone> global;
        std::optional<std::uint32_t> global_at;
        std::size_t start = zones_out.size();
        for (std::size_t z = range->first; z < range->second; z++) {
            Zone zone;
            switch (this->zone(z, z == range->first && many, global.has_value() ? &*global : nullptr, font, zone)) {
            case Read::Global:
                budget.claim(1, sizeof(Zone));
                zones_out.push_back(zone);
                global_at = static_cast<std::uint32_t>(zones_out.size() - 1);
                start = zones_out.size();
                global = zone;
                break;
            case Read::Ordinary:
                budget.claim(1, sizeof(Zone));
                zones_out.push_back(zone);
                break;
            case Read::Ignored:
                break;
            }
        }
        return {global_at, static_cast<std::uint32_t>(start), static_cast<std::uint32_t>(zones_out.size())};
    }
};

// The nine hydra sub-chunks, read into the font.
void hydra_into(FontData &font, const std::array<std::vector<std::uint8_t>, 9> &data, std::uint64_t pool_points, const std::vector<std::optional<std::uint32_t>> *streams, Budget &budget)
{
    const auto &[phdr, pbag, pmod, pgen, inst, ibag, imod, igen, shdr] = data;

    // The sample headers but the terminal.
    std::size_t samples = shdr.size() / 46 - 1;
    budget.claim(samples, sizeof(Sample) + sizeof(std::uint16_t));
    font.samples.reserve(samples);
    for (std::size_t k = 0; k < samples; k++) {
        const std::uint8_t *r = &shdr[46 * k];
        std::uint16_t kind = le16(r + 44);
        std::uint32_t start = le32(r + 20);
        std::uint32_t end = le32(r + 24);
        bool rom = (kind & 0x8000) != 0;
        bool compressed = (kind & 0x10) != 0;
        bool fits = start < end && end <= pool_points;
        Sample s;
        // A compressed sample plays only from a stream of
        // an SF3; it is placed, and its addresses set, once decoded.
        if (compressed && streams != nullptr) {
            s.stream = (*streams)[k];
        }
        s.start = start;
        s.end = end;
        s.loop_start = le32(r + 28);
        s.loop_end = le32(r + 32);
        s.rate = le32(r + 36);
        s.key = r[40];
        s.correction = static_cast<std::int8_t>(r[41]);
        s.playable = compressed ? s.stream.has_value() : !rom && fits;
        font.samples.push_back(s);
    }

    // Instruments, each naming samples.
    std::size_t instruments = inst.size() / 22 - 1;
    {
        Level level{false, {}, ibag, imod, igen, samples, budget};
        for (std::size_t k = 0; k <= instruments; k++) {
            level.heads.push_back(le16(&inst[22 * k + 20]));
        }
        budget.claim(instruments, sizeof(Instrument));
        font.instruments.reserve(instruments);
        for (std::size_t k = 0; k < instruments; k++) {
            auto [global, start, end] = level.object(k, font);
            font.instruments.push_back({global, start, end});
        }
    }

    // Presets, each naming instruments.
    std::size_t presets = phdr.size() / 38 - 1;
    {
        Level level{true, {}, pbag, pmod, pgen, instruments, budget};
        for (std::size_t k = 0; k <= presets; k++) {
            level.heads.push_back(le16(&phdr[38 * k + 24]));
        }
        budget.claim(presets, sizeof(Preset));
        font.presets.reserve(presets);
        for (std::size_t k = 0; k < presets; k++) {
            const std::uint8_t *r = &phdr[38 * k];
            auto [global, start, end] = level.object(k, font);
            font.presets.push_back({le16(r + 20), le16(r + 22), global, start, end});
        }
    }

    // The work of matching a note's zones, every preset zone with
    // every zone of its instrument, claimed as though it were flattened.
    std::uint64_t pairs = 0;
    for (const auto &p : font.presets) {
        for (auto z = p.zones_start; z < p.zones_end; z++) {
            const auto &target = font.preset_zones[z].target;
            if (target.has_value()) {
                const auto &i = font.instruments[*target];
                pairs += i.zones_end - i.zones_start;
            }
        }
    }
    budget.claim(pairs, 16);

    // The first preset with zones at each bank and program.
    font.lookup.assign(129 * 128, -1);
    for (std::size_t k = 0; k < font.presets.size(); k++) {
        const auto &p = font.presets[k];
        if (p.bank <= 128 && p.program <= 127 && p.zones_end > p.zones_start) {
            auto &slot = font.lookup[p.bank * 128 + p.program];
            if (slot < 0) {
                slot = static_cast<std::int32_t>(k);
            }
        }
    }
}

// Each sample's peak: the points' largest magnitudes found once for each
// 4,096 points and each 4,096 × 4,096, so that no sample's search, however
// long or however many samples overlap, reads very many of them.
std::vector<std::uint16_t> peaks_of(const FontData &font)
{
    constexpr std::size_t Small = 4096;
    constexpr std::size_t Large = Small * Small;
    const auto &points = font.points;
    auto mag = [](std::int16_t p) {
        return static_cast<std::uint16_t>(p < 0 ? -static_cast<int>(p) : p);
    };
    std::vector<std::uint16_t> small((points.size() + Small - 1) / Small, 0);
    for (std::size_t i = 0; i < points.size(); i++) {
        small[i / Small] = std::max(small[i / Small], mag(points[i]));
    }
    std::vector<std::uint16_t> large((small.size() + Small - 1) / Small, 0);
    for (std::size_t i = 0; i < small.size(); i++) {
        large[i / Small] = std::max(large[i / Small], small[i]);
    }
    std::uint16_t extra = font.low.empty() ? 0 : 1;
    std::vector<std::uint16_t> out(font.samples.size(), 0);
    for (std::size_t k = 0; k < font.samples.size(); k++) {
        const auto &s = font.samples[k];
        if (!s.playable) {
            continue;
        }
        std::size_t end = std::min<std::size_t>(s.end, points.size());
        std::size_t i = std::min<std::size_t>(s.start, end);
        std::uint16_t peak = 0;
        while (i < end) {
            if (i % Large == 0 && i + Large <= end) {
                peak = std::max(peak, large[i / Large]);
                i += Large;
            } else if (i % Small == 0 && i + Small <= end) {
                peak = std::max(peak, small[i / Small]);
                i += Small;
            } else {
                peak = std::max(peak, mag(points[i]));
                i++;
            }
        }
        out[k] = static_cast<std::uint16_t>(std::min(0xffff, peak + extra));
    }
    return out;
}

// The streams of an SF3: each compressed sample's
// stream, numbered in the order the headers first name them, or none where
// it does not play; and the streams, as byte ranges of smpl. Two headers
// naming the same bytes share a stream; one overlapping another's bytes
// without naming the same stream does not play, so that no byte is decoded
// twice.
std::pair<std::vector<std::pair<std::uint64_t, std::uint64_t>>, std::vector<std::optional<std::uint32_t>>> find_streams(const std::vector<std::uint8_t> &shdr, std::uint64_t smpl_bytes)
{
    std::size_t samples = shdr.size() / 46 - 1;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> streams;
    std::vector<std::optional<std::uint32_t>> of(samples);
    // The streams taken, by first byte: their end and number. They never
    // overlap, so the one starting last before a range's end is the only
    // one that can overlap it.
    std::map<std::uint64_t, std::pair<std::uint64_t, std::uint32_t>> taken;
    for (std::size_t k = 0; k < samples; k++) {
        const std::uint8_t *r = &shdr[46 * k];
        std::uint16_t kind = le16(r + 44);
        std::uint64_t start = le32(r + 20);
        std::uint64_t end = le32(r + 24);
        // Not compressed, or in ROM, which holds points.
        if ((kind & 0x10) == 0 || (kind & 0x8000) != 0 || start >= end || end > smpl_bytes) {
            continue;
        }
        auto same = taken.find(start);
        if (same != taken.end() && same->second.first == end) {
            of[k] = same->second.second;
            continue;
        }
        auto before = taken.lower_bound(end);
        if (before != taken.begin()) {
            --before;
            if (before->first < end && before->second.first > start) {
                continue;
            }
        }
        auto n = static_cast<std::uint32_t>(streams.size());
        streams.push_back({start, end});
        taken[start] = {end, n};
        of[k] = n;
    }
    return {streams, of};
}

// The most frames a stream may decode to.
constexpr std::uint64_t MostFrames = std::uint64_t(1) << 25;

// What a stream's pages say before it is decoded:
// the length of its data, to the end of its first page with the last-page
// flag, and its final granule position, the frames it decodes to. None for
// what is not one mono Ogg Vorbis stream, or is damaged.
std::optional<std::pair<std::size_t, std::uint64_t>> scan_stream(const std::uint8_t *data, std::size_t size)
{
    constexpr std::size_t Head = 27;
    std::size_t at = 0;
    bool first = true;
    while (true) {
        const std::uint8_t *page = data + at;
        std::size_t left = size - at;
        if (left < Head || std::memcmp(page, "OggS", 4) != 0) {
            return std::nullopt;
        }
        std::size_t segments = page[26];
        if (left < Head + segments) {
            return std::nullopt;
        }
        std::size_t body = 0;
        for (std::size_t i = 0; i < segments; i++) {
            body += page[Head + i];
        }
        std::size_t length = Head + segments + body;
        if (left < length) {
            return std::nullopt;
        }
        if (first) {
            // The first packet a Vorbis
            // identification header, of one channel.
            const std::uint8_t *packet = page + Head + segments;
            if (body < 12 || std::memcmp(packet, "\x01vorbis", 7) != 0 || packet[11] != 1) {
                return std::nullopt;
            }
            first = false;
        }
        at += length;
        if ((page[5] & 4) != 0) {
            std::uint64_t granule = 0;
            for (int i = 7; i >= 0; i--) {
                granule = (granule << 8) | page[6 + i];
            }
            // A negative granule position (as a signed 64-bit value) is
            // above the bound too.
            if (granule > MostFrames) {
                return std::nullopt;
            }
            return std::make_pair(at, granule);
        }
    }
}

// The zero points after each sample in the pool.
constexpr std::uint64_t Gap = 46;

// An SF3's pool: the uncompressed points, then each
// stream decoded, with 46 zero points after it; and each compressed
// sample's addresses set to where its stream lies, or the sample made
// unplayable where its stream did not decode. The whole pool is claimed
// before anything is decoded, from each stream's last page.
void read_sf3_pool(FontData &font, Source &src, std::uint64_t smpl_at, std::uint64_t smpl_bytes, std::uint64_t uncompressed, const std::vector<std::pair<std::uint64_t, std::uint64_t>> &streams, const VorbisDecoder &decoder)
{
    Budget budget(src.size());
    budget.claim(smpl_bytes, 1);
    auto smpl = src.bytes(smpl_at, smpl_bytes);

    struct Stream {
        bool scanned = false;
        std::size_t length = 0;
        std::uint64_t frames = 0;
        std::uint64_t place = 0;
        // How many points it decoded to, once decoded; none if it did not.
        std::optional<std::uint64_t> decoded;
    };
    std::vector<Stream> parts(streams.size());
    std::uint64_t total = uncompressed;
    for (std::size_t k = 0; k < streams.size(); k++) {
        auto [start, end] = streams[k];
        auto scanned = scan_stream(&smpl[start], static_cast<std::size_t>(end - start));
        if (scanned.has_value()) {
            parts[k].scanned = true;
            parts[k].length = scanned->first;
            parts[k].frames = scanned->second;
            parts[k].place = total;
            total += scanned->second + Gap;
        }
    }
    // No more points than the 32-bit addresses can name;
    // and fewer than 2^31, so that a voice's position, a point with 32 bits
    // of fraction, never passes 2^63.
    if (total >= 0x80000000u) {
        throw Error("SF3 decodes to more points than a SoundFont can address");
    }
    budget.claim(total, sizeof(std::int16_t));
    font.points.assign(static_cast<std::size_t>(total), 0);
    for (std::uint64_t i = 0; i < uncompressed; i++) {
        font.points[i] = static_cast<std::int16_t>(le16(&smpl[2 * i]));
    }

    // The streams decoded, each into its own part of the pool, on several
    // threads at once. A stream that decodes to more points than its last
    // page says is cut there.
    std::atomic<std::size_t> next{0};
    auto work = [&] {
        while (true) {
            std::size_t k = next++;
            if (k >= parts.size()) {
                return;
            }
            auto &part = parts[k];
            if (!part.scanned) {
                continue;
            }
            try {
                auto decoded = decoder(&smpl[streams[k].first], part.length);
                if (decoded.has_value() && !decoded->empty()) {
                    auto n = std::min<std::uint64_t>(decoded->size(), part.frames);
                    std::copy(decoded->begin(), decoded->begin() + static_cast<std::ptrdiff_t>(n), font.points.begin() + static_cast<std::ptrdiff_t>(part.place));
                    part.decoded = n;
                }
            } catch (...) {
                // A decoder's failure is its sample's, not the font's.
            }
        }
    };
    unsigned hardware = std::thread::hardware_concurrency();
    std::size_t threads = std::min<std::size_t>(std::clamp(hardware > 1 ? hardware - 1 : 1, 1u, 16u), parts.size());
    // Room for every thread first, so that starting one can fail only to
    // start it, never with threads already running and the list unwinding.
    std::vector<std::thread> pool;
    pool.reserve(threads);
    try {
        for (std::size_t t = 1; t < threads; t++) {
            pool.emplace_back(work);
        }
    } catch (const std::exception &) {
        // No more threads: this one does the rest.
    }
    work();
    for (auto &t : pool) {
        t.join();
    }

    // Each compressed sample at its stream's points, its
    // loop relative to them.
    for (auto &s : font.samples) {
        if (!s.stream.has_value()) {
            continue;
        }
        const auto &part = parts[*s.stream];
        if (!s.playable || !part.decoded.has_value()) {
            s.playable = false;
            continue;
        }
        s.loop_start = part.place + s.loop_start;
        s.loop_end = part.place + s.loop_end;
        s.start = part.place;
        s.end = part.place + *part.decoded;
    }
}

std::unique_ptr<FontData> read_font(Source &src, const VorbisDecoder &decoder)
{
    auto len = src.size();
    if (len < 12) {
        throw Error("not a SoundFont");
    }
    auto head = src.bytes(0, 12);
    if (std::memcmp(head.data(), "RIFF", 4) != 0 || std::memcmp(&head[8], "sfbk", 4) != 0) {
        throw Error("not a SoundFont: no RIFF sfbk header");
    }

    // The three lists, found by their codes, the first of each.
    std::array<std::optional<Chunk>, 3> lists;
    for (const auto &c : chunks(src, 12, len)) {
        if (!c.is("LIST") || c.size < 4) {
            continue;
        }
        auto kind = src.bytes(c.at, 4);
        int slot;
        if (std::memcmp(kind.data(), "INFO", 4) == 0) {
            slot = 0;
        } else if (std::memcmp(kind.data(), "sdta", 4) == 0) {
            slot = 1;
        } else if (std::memcmp(kind.data(), "pdta", 4) == 0) {
            slot = 2;
        } else {
            continue;
        }
        if (!lists[slot].has_value()) {
            lists[slot] = Chunk{{kind[0], kind[1], kind[2], kind[3]}, c.at + 4, c.size - 4, c.cut};
        }
    }

    // A list cut by the file's end is refused, but the samples.
    if ((lists[0].has_value() && lists[0]->cut) || (lists[2].has_value() && lists[2]->cut)) {
        throw Error("SoundFont cut short");
    }

    auto font = std::make_unique<FontData>();
    std::uint16_t major = 2;
    std::uint16_t minor = 0;
    if (lists[0].has_value()) {
        for (const auto &c : chunks(src, lists[0]->at, lists[0]->at + lists[0]->size)) {
            auto bytes = src.bytes(c.at, std::min<std::uint64_t>(c.size, 65536));
            if (c.is("ifil") && bytes.size() == 4) {
                major = le16(&bytes[0]);
                minor = le16(&bytes[2]);
            } else if (c.is("INAM")) {
                font->name = latin1(bytes.data(), bytes.size());
            }
        }
    }
    bool sf3 = major == 3;
    if (major == 1) {
        throw Error("SoundFont 1 (.sbk) is not supported");
    } else if (sf3 && !decoder) {
        throw Error("SF3 (compressed SoundFont) needs a Vorbis decoder");
    } else if (major != 2 && major != 3) {
        throw Error("unsupported SoundFont version " + std::to_string(major));
    }

    // Where smpl and sm24 lie.
    std::optional<std::pair<std::uint64_t, std::uint64_t>> smpl, sm24;
    bool pool_cut = false;
    if (lists[1].has_value()) {
        std::optional<Chunk> sm24_chunk;
        for (const auto &c : chunks(src, lists[1]->at, lists[1]->at + lists[1]->size)) {
            if (c.is("smpl") && !smpl.has_value()) {
                pool_cut = c.cut;
                // An SF3's streams are bytes, to the last.
                smpl = std::make_pair(c.at, sf3 ? c.size : c.size & ~std::uint64_t(1));
            } else if (c.is("sm24") && !sm24_chunk.has_value()) {
                sm24_chunk = c;
            }
        }
        // The low bytes only for 2.04 or later, and of the right size.
        if (smpl.has_value() && sm24_chunk.has_value()) {
            auto half = smpl->second / 2;
            bool fits = sm24_chunk->size == half || ((half & 1) == 1 && sm24_chunk->size == half + 1);
            if (!sf3 && minor >= 4 && fits && !pool_cut && !sm24_chunk->cut) {
                sm24 = std::make_pair(sm24_chunk->at, half);
            }
        }
    }
    std::uint64_t pool_points = smpl.has_value() ? smpl->second / 2 : 0;

    if (!lists[2].has_value()) {
        throw Error("SoundFont has no pdta list");
    }
    static const char *const codes[9] = {"phdr", "pbag", "pmod", "pgen", "inst", "ibag", "imod", "igen", "shdr"};
    static const std::uint64_t sizes[9] = {38, 4, 10, 4, 22, 4, 10, 4, 46};
    std::array<std::optional<Chunk>, 9> hydra;
    for (const auto &c : chunks(src, lists[2]->at, lists[2]->at + lists[2]->size)) {
        for (int k = 0; k < 9; k++) {
            if (c.is(codes[k]) && !hydra[k].has_value()) {
                hydra[k] = c;
            }
        }
    }
    std::array<std::vector<std::uint8_t>, 9> data;
    for (int k = 0; k < 9; k++) {
        if (!hydra[k].has_value()) {
            throw Error(std::string("SoundFont has no ") + codes[k]);
        }
        const auto &c = *hydra[k];
        if (c.cut || c.size % sizes[k] != 0) {
            throw Error(std::string("SoundFont's ") + codes[k] + " is not a whole number of records");
        }
        std::uint64_t least = (k == 0 || k == 4) ? 2 : 1;
        if (c.size / sizes[k] < least) {
            throw Error(std::string("SoundFont's ") + codes[k] + " has too few records");
        }
        data[k] = src.bytes(c.at, c.size);
    }

    Budget budget(len);
    if (sf3) {
        // The points the headers may name: those before
        // the first stream.
        auto [streams, of] = find_streams(data[8], smpl.has_value() ? smpl->second : 0);
        std::uint64_t uncompressed = pool_points;
        for (const auto &st : streams) {
            uncompressed = std::min(uncompressed, st.first / 2);
        }
        hydra_into(*font, data, uncompressed, &of, budget);
        if (smpl.has_value()) {
            read_sf3_pool(*font, src, smpl->first, smpl->second, uncompressed, streams, decoder);
        }
        font->peaks = peaks_of(*font);
        return font;
    }
    hydra_into(*font, data, pool_points, nullptr, budget);

    // The sample pool.
    if (smpl.has_value()) {
        auto points = static_cast<std::size_t>(pool_points);
        font->points.resize(points);
        std::vector<std::uint8_t> buffer(1 << 20);
        std::size_t filled = 0;
        while (filled < points) {
            std::size_t n = std::min(points - filled, buffer.size() / 2);
            src.read(smpl->first + 2 * filled, buffer.data(), 2 * n);
            for (std::size_t i = 0; i < n; i++) {
                font->points[filled + i] = static_cast<std::int16_t>(le16(&buffer[2 * i]));
            }
            filled += n;
        }
        if (sm24.has_value()) {
            font->low.resize(points);
            src.read(sm24->first, font->low.data(), points);
        }
    }
    font->peaks = peaks_of(*font);

    return font;
}

// ---------------------------------------------------------------------
// Modulators
// ---------------------------------------------------------------------

// Where a voice's modulator adds its output.
struct Dest {
    enum class Kind {
        Generator,
        Pitch,
        Link,
    };
    Kind kind;
    std::uint16_t index;

    bool operator==(const Dest &other) const {
        return kind == other.kind && index == other.index;
    }
};

// The slot of the destination sums that the pitch wheel's default row adds
// to: one past the generators.
constexpr std::size_t PitchSlot = gen::Count;
constexpr std::size_t Sums = gen::Count + 1;

struct Mod {
    std::uint16_t source;
    std::uint16_t amount_source;
    double amount;
    std::uint16_t transform;
    Dest dest;
    // Which default row it is (1–10), while it stands as the default.
    std::uint8_t default_row;
    // Whether it may be matched by identity: not a link's end or source.
    bool plain;

    static Mod of(const Modulator &m) {
        Dest dest = m.link ? Dest{Dest::Kind::Link, m.destination} : Dest{Dest::Kind::Generator, m.destination};
        bool plain = !m.link && (m.source & 0xff) != 0x7f;
        return Mod{m.source, m.amount_source, static_cast<double>(m.amount), m.transform, dest, 0, plain};
    }

    bool same_as(const Mod &other) const {
        return plain && other.plain && source == other.source && dest == other.dest && amount_source == other.amount_source && transform == other.transform;
    }

    std::optional<std::size_t> slot() const {
        if (dest.kind == Dest::Kind::Generator && dest.index < gen::Count) {
            return dest.index;
        } else if (dest.kind == Dest::Kind::Pitch) {
            return PitchSlot;
        }
        return std::nullopt;
    }
};

// The ten default modulators.
std::array<Mod, 10> default_mods()
{
    auto row = [](std::uint8_t n, std::uint16_t source, Dest dest, double amount, std::uint16_t amount_source) {
        return Mod{source, amount_source, amount, 0, dest, n, true};
    };
    auto g = [](std::uint16_t index) {
        return Dest{Dest::Kind::Generator, index};
    };
    return {
        row(1, 0x0502, g(gen::InitialAttenuation), 960.0, 0),
        row(2, 0x0102, g(gen::InitialFilterFc), -2400.0, 0),
        row(3, 0x000d, g(gen::VibLfoToPitch), 50.0, 0),
        row(4, 0x0081, g(gen::VibLfoToPitch), 50.0, 0),
        row(5, 0x0587, g(gen::InitialAttenuation), 960.0, 0),
        // 500, not the specification's 1,000.
        row(6, 0x028a, g(gen::Pan), 500.0, 0),
        row(7, 0x058b, g(gen::InitialAttenuation), 960.0, 0),
        row(8, 0x00db, g(gen::ReverbEffectsSend), 200.0, 0),
        row(9, 0x00dd, g(gen::ChorusEffectsSend), 200.0, 0),
        row(10, 0x020e, Dest{Dest::Kind::Pitch, 0}, 12700.0, 0x0010),
    };
}

// The links of the modulators just placed (placed[k] the voice's place of
// the zone's kth) turned from the zone's places into the voice's.
void relink(std::vector<Mod> &out, const std::vector<std::size_t> &placed)
{
    for (auto at : placed) {
        if (out[at].dest.kind == Dest::Kind::Link) {
            auto t = out[at].dest.index;
            if (t < placed.size()) {
                out[at].dest.index = static_cast<std::uint16_t>(placed[t]);
            } else {
                out[at].dest = Dest{Dest::Kind::Generator, 0xffff};
            }
        }
    }
}

// A plain modulator's identity as one number: its
// source, amount source, destination and transform. (A font's transforms
// are 0 or 2, read_modulators having refused the rest.)
std::uint64_t identity(const Mod &m)
{
    return std::uint64_t(m.source) | std::uint64_t(m.amount_source) << 16 | std::uint64_t(m.dest.index) << 32 | std::uint64_t(m.dest.kind) << 48 | std::uint64_t(m.transform) << 50;
}

// A list of a voice's modulators, its plain ones indexed by identity, so
// that finding the one a modulator replaces or joins takes the same time
// however long the list (a font may give a zone hundreds). Only plain
// modulators are ever matched (Mod::same_as), and a plain one's identity
// never changes once placed: relink changes only links' destinations.
//
// The index is an open-addressed table, sized once for the most the list
// can hold, so that indexing costs no allocation for each modulator.
class ModList {
public:
    std::vector<Mod> mods;

    explicit ModList(std::size_t most) {
        std::size_t capacity = 16;
        while (capacity < 2 * most) {
            capacity *= 2;
        }
        m_slots.assign(capacity, Slot{Empty, 0});
        mods.reserve(most);
    }

    std::optional<std::size_t> find(const Mod &m) const {
        if (!m.plain) {
            return std::nullopt;
        }
        auto key = identity(m);
        for (std::size_t i = hash(key);; i = (i + 1) & (m_slots.size() - 1)) {
            if (m_slots[i].key == key) {
                return m_slots[i].at;
            } else if (m_slots[i].key == Empty) {
                return std::nullopt;
            }
        }
    }

    std::size_t push(const Mod &m) {
        mods.push_back(m);
        if (m.plain) {
            index(identity(m), mods.size() - 1);
        }
        return mods.size() - 1;
    }

    void replace(std::size_t at, const Mod &m) {
        if (mods[at].plain && (!m.plain || identity(m) != identity(mods[at]))) {
            unindex(identity(mods[at]));
            if (m.plain) {
                index(identity(m), at);
            }
        } else if (!mods[at].plain && m.plain) {
            index(identity(m), at);
        }
        mods[at] = m;
    }

private:
    // Identities are under 2^52, so these are never one.
    static constexpr std::uint64_t Empty = ~std::uint64_t(0);
    static constexpr std::uint64_t Removed = ~std::uint64_t(0) - 1;

    struct Slot {
        std::uint64_t key;
        std::size_t at;
    };
    std::vector<Slot> m_slots;

    std::size_t hash(std::uint64_t key) const {
        key *= 0x9e3779b97f4a7c15u;
        return static_cast<std::size_t>(key >> 32) & (m_slots.size() - 1);
    }

    void index(std::uint64_t key, std::size_t at) {
        std::size_t i = hash(key);
        while (m_slots[i].key != Empty && m_slots[i].key != Removed) {
            i = (i + 1) & (m_slots.size() - 1);
        }
        m_slots[i] = Slot{key, at};
    }

    void unindex(std::uint64_t key) {
        for (std::size_t i = hash(key); m_slots[i].key != Empty; i = (i + 1) & (m_slots.size() - 1)) {
            if (m_slots[i].key == key) {
                m_slots[i].key = Removed;
                return;
            }
        }
    }
};

// The voice's modulators for a zone pair: the defaults, replaced by
// the instrument's global zone's and then its zone's, then the preset
// level's added or joined.
std::vector<Mod> assemble(const FontData &font, const Zone *preset_global, const Zone &preset_zone, const Zone *instrument_global, const Zone &instrument_zone)
{
    auto count = [&](const Zone *zone) -> std::size_t {
        return zone == nullptr ? 0 : zone->mods_end - zone->mods_start;
    };
    std::size_t preset_most = count(preset_global) + count(&preset_zone);
    ModList out(10 + count(instrument_global) + count(&instrument_zone) + preset_most);
    for (const auto &m : default_mods()) {
        out.push(m);
    }
    // Default row 2 is at index 1 until something replaces it.
    constexpr std::size_t Row2 = 1;
    bool row2 = true;
    std::vector<std::size_t> placed;

    for (const Zone *zone : {instrument_global, &instrument_zone}) {
        if (zone == nullptr) {
            continue;
        }
        placed.clear();
        for (auto i = zone->mods_start; i < zone->mods_end; i++) {
            auto m = Mod::of(font.modulators[i]);
            std::size_t at;
            if (auto found = out.find(m)) {
                at = *found;
                out.replace(at, m);
            } else if (m.plain && m.source == 0x0102 && m.dest == Dest{Dest::Kind::Generator, gen::InitialFilterFc} && row2) {
                // Velocity to cutoff, written to switch the default
                // off, replaces it whatever its amount source and transform.
                at = Row2;
                out.replace(at, m);
            } else {
                at = out.push(m);
            }
            if (at == Row2) {
                row2 = false;
            }
            placed.push_back(at);
        }
        relink(out.mods, placed);
    }

    ModList level(preset_most);
    for (const Zone *zone : {preset_global, &preset_zone}) {
        if (zone == nullptr) {
            continue;
        }
        placed.clear();
        for (auto i = zone->mods_start; i < zone->mods_end; i++) {
            auto m = Mod::of(font.modulators[i]);
            if (auto found = level.find(m)) {
                level.replace(*found, m);
                placed.push_back(*found);
            } else {
                placed.push_back(level.push(m));
            }
        }
        relink(level.mods, placed);
    }

    std::vector<std::size_t> level_placed;
    for (const auto &m : level.mods) {
        if (auto found = out.find(m)) {
            out.mods[*found].amount += m.amount;
            level_placed.push_back(*found);
        } else {
            level_placed.push_back(out.push(m));
        }
    }
    relink(out.mods, level_placed);
    return std::move(out.mods);
}

// The values a source reads, for one voice at one moment.
struct Inputs {
    std::uint8_t velocity;
    std::uint8_t key;
    std::uint8_t poly;
    std::uint8_t pressure;
    std::uint16_t wheel;
    double range;
    const std::array<std::uint8_t, 128> *cc;
};

// The concave curve.
double concave(double u)
{
    if (u <= 0.0) {
        return 0.0;
    } else if (u >= 1.0) {
        return 1.0;
    }
    return std::min(1.0, -(5.0 / 12.0) * std::log10(1.0 - u));
}

double convex(double u)
{
    return 1.0 - concave(1.0 - u);
}

// The shape of a unipolar value, and its polarity.
double shape(unsigned kind, bool bipolar, double u)
{
    auto s = [kind](double x) {
        switch (kind) {
        case 1:
            return concave(x);
        case 2:
            return convex(x);
        case 3:
            return x >= 0.5 ? 1.0 : 0.0;
        default:
            return x;
        }
    };
    if (!bipolar) {
        return s(u);
    } else if (kind == 0 || kind == 3) {
        return 2.0 * s(u) - 1.0;
    } else if (u >= 0.5) {
        return s(2.0 * u - 1.0);
    } else {
        return -s(1.0 - 2.0 * u);
    }
}

// A raw value x of range n, by type, direction and polarity.
double map_source(unsigned kind, bool negative, bool bipolar, double x, double n)
{
    double u;
    if (kind == 0 || kind == 3) {
        u = negative ? (n - 1.0 - x) / n : x / n;
    } else {
        u = negative ? (n - 1.0 - x) / (n - 1.0) : x / (n - 1.0);
    }
    return shape(kind, bipolar, u);
}

// The mapped values of a 128-step source, every type, direction and
// polarity: [type × 4 + D × 2 + P][x].
const std::array<std::array<double, 128>, 16> &source_table()
{
    static const auto table = [] {
        std::array<std::array<double, 128>, 16> t{};
        for (unsigned k = 0; k < 16; k++) {
            for (unsigned x = 0; x < 128; x++) {
                t[k][x] = map_source(k >> 2, ((k >> 1) & 1) != 0, (k & 1) != 0, x, 128.0);
            }
        }
        return t;
    }();
    return table;
}

// A source word's value for these inputs; none for a link.
std::optional<double> source_value(std::uint16_t word, const Inputs &in)
{
    unsigned index = word & 0x7f;
    unsigned kind = word >> 10;
    bool negative = (word & 0x100) != 0;
    bool bipolar = (word & 0x200) != 0;
    std::size_t row = ((kind & 3) << 2) | (negative ? 2 : 0) | (bipolar ? 1 : 0);
    auto small = [&](std::uint8_t x) {
        return source_table()[row][x & 0x7f];
    };
    if ((word & 0x80) != 0) {
        return small((*in.cc)[index]);
    }
    switch (index) {
    case 0:
        return 1.0;
    case 2:
        return small(in.velocity);
    case 3:
        return small(in.key);
    case 10:
        return small(in.poly);
    case 13:
        return small(in.pressure);
    case 14:
        return map_source(kind, negative, bipolar, in.wheel, 16384.0);
    case 16: {
        // The sensitivity, R ÷ 127 as a unipolar value.
        double u = std::min(in.range, 127.0) / 127.0;
        return shape(kind, bipolar, negative ? 1.0 - u : u);
    }
    default:
        return std::nullopt;
    }
}

// The values a source word can take from now on, as least and greatest.
std::optional<std::pair<double, double>> source_range(std::uint16_t word, const Inputs &in)
{
    bool fixed = (word & 0x80) == 0 && ((word & 0x7f) == 0 || (word & 0x7f) == 2 || (word & 0x7f) == 3);
    auto v = source_value(word, in);
    if (!v.has_value()) {
        return std::nullopt;
    }
    if (fixed) {
        return std::make_pair(*v, *v);
    }
    return (word & 0x200) != 0 ? std::make_pair(-1.0, 1.0) : std::make_pair(0.0, 1.0);
}

// The least and greatest output m can give from now on.
std::optional<std::pair<double, double>> output_range(const Mod &m, const Inputs &in)
{
    auto p = source_range(m.source, in);
    if (!p.has_value()) {
        return std::nullopt;
    }
    auto s = source_range(m.amount_source, in).value_or(std::make_pair(1.0, 1.0));
    double ends[4] = {p->first * s.first, p->first * s.second, p->second * s.first, p->second * s.second};
    double low = std::numeric_limits<double>::infinity();
    double high = -std::numeric_limits<double>::infinity();
    for (auto e : ends) {
        low = std::min(low, e * m.amount);
        high = std::max(high, e * m.amount);
    }
    if (m.transform == 2) {
        double a = std::abs(low);
        double b = std::abs(high);
        if (low <= 0.0 && high >= 0.0) {
            return std::make_pair(0.0, std::max(a, b));
        }
        return std::make_pair(std::min(a, b), std::max(a, b));
    }
    return std::make_pair(low, high);
}

// Whether a source word is the link (general palette 127), whose value is
// its feeders' sum.
bool link_source(std::uint16_t word)
{
    return (word & 0x80) == 0 && (word & 0x7f) == LinkSource;
}

// The order a voice's modulators are evaluated in: with no links,
// empty, and they go in their own order; with links, each link after the
// modulators that feed it, those on a circle never (they would never be
// ready). Each link's feeders are listed too, so that evaluating them is
// linear in their number.
struct ModPlan {
    std::vector<std::uint16_t> order;
    std::vector<std::uint32_t> feeder_start;
    std::vector<std::uint16_t> feeders;
};

ModPlan plan_mods(const std::vector<Mod> &mods)
{
    ModPlan plan;
    std::size_t n = mods.size();
    if (std::none_of(mods.begin(), mods.end(), [](const Mod &m) { return m.dest.kind == Dest::Kind::Link; })) {
        return plan;
    }
    std::vector<std::vector<std::uint16_t>> fed_by(n);
    for (std::size_t j = 0; j < n; j++) {
        if (mods[j].dest.kind == Dest::Kind::Link && mods[j].dest.index < n) {
            fed_by[mods[j].dest.index].push_back(static_cast<std::uint16_t>(j));
        }
    }
    // Kahn's order: those waiting for nothing first, each one evaluated
    // releasing the modulator it feeds. A modulator's round is the pass that
    // would reach it walking the list again and again, evaluating what is
    // ready: the round after its latest feeder's where that feeder comes
    // after it in the list, else the same.
    std::vector<std::size_t> waiting(n, 0);
    std::vector<std::uint32_t> round(n, 0);
    auto &order = plan.order;
    for (std::size_t k = 0; k < n; k++) {
        waiting[k] = link_source(mods[k].source) ? fed_by[k].size() : 0;
        if (waiting[k] == 0) {
            order.push_back(static_cast<std::uint16_t>(k));
        }
    }
    for (std::size_t q = 0; q < order.size(); q++) {
        auto j = order[q];
        const auto &m = mods[j];
        if (m.dest.kind == Dest::Kind::Link && m.dest.index < n && link_source(mods[m.dest.index].source)) {
            auto t = m.dest.index;
            round[t] = std::max(round[t], round[j] + (j > t ? 1 : 0));
            if (--waiting[t] == 0) {
                order.push_back(t);
            }
        }
    }
    // By round, and within a round in list order, so that the sums add up
    // in exactly the order those passes would add them.
    std::sort(order.begin(), order.end(), [&](std::uint16_t a, std::uint16_t b) { return std::make_pair(round[a], a) < std::make_pair(round[b], b); });
    for (std::size_t k = 0; k < n; k++) {
        plan.feeder_start.push_back(static_cast<std::uint32_t>(plan.feeders.size()));
        plan.feeders.insert(plan.feeders.end(), fed_by[k].begin(), fed_by[k].end());
    }
    plan.feeder_start.push_back(static_cast<std::uint32_t>(plan.feeders.size()));
    return plan;
}

// Every modulator's output added to its destination's sum, links
// evaluated from their sources inwards. An output that is no finite number
// (a chain of links can multiply its way there) counts as 0.
void evaluate_mods(const std::vector<Mod> &mods, const ModPlan &plan, const Inputs &in, std::array<double, Sums> &sums, std::vector<double> &outputs)
{
    outputs.assign(mods.size(), 0.0);
    auto one = [&](std::size_t k) {
        const auto &m = mods[k];
        double primary;
        auto v = source_value(m.source, in);
        if (v.has_value()) {
            primary = *v;
        } else {
            primary = 0.0;
            if (!plan.feeder_start.empty()) {
                for (auto f = plan.feeder_start[k]; f < plan.feeder_start[k + 1]; f++) {
                    primary += outputs[plan.feeders[f]];
                }
            }
        }
        double secondary = source_value(m.amount_source, in).value_or(1.0);
        double out = m.amount * primary * secondary;
        if (m.transform == 2) {
            out = std::abs(out);
        }
        if (!std::isfinite(out)) {
            out = 0.0;
        }
        outputs[k] = out;
        auto slot = m.slot();
        if (slot.has_value()) {
            sums[*slot] += out;
        }
    };
    if (plan.feeder_start.empty()) {
        for (std::size_t k = 0; k < mods.size(); k++) {
            one(k);
        }
    } else {
        for (auto k : plan.order) {
            one(k);
        }
    }
}

// ---------------------------------------------------------------------
// Band-limited interpolation: a Kaiser-windowed sinc, widened when a
// sample is read faster than the output rate.
// ---------------------------------------------------------------------

// How many source frames the sinc reads, eight either side.
constexpr std::size_t Taps = 16;
constexpr std::size_t Center = Taps / 2 - 1;
constexpr std::size_t Phases = 512;
constexpr std::size_t Density = 512;
constexpr double SincBeta = 7.0;
constexpr double SincCutoff = 0.9;
constexpr double MaxDecimation = 8.0;
constexpr std::size_t WideSteps = 32;

double bessel_i0(double x)
{
    double sum = 1.0;
    double term = 1.0;
    double half = x / 2.0;
    for (int k = 1; k < 64; k++) {
        term *= half / k;
        double t = term * term;
        sum += t;
        if (t < sum * 1e-17) {
            break;
        }
    }
    return sum;
}

double kaiser(double x, double beta)
{
    if (std::abs(x) >= 1.0) {
        return std::abs(x) == 1.0 ? 1.0 / bessel_i0(beta) : 0.0;
    }
    return bessel_i0(beta * std::sqrt(1.0 - x * x)) / bessel_i0(beta);
}

double sinc(double x)
{
    return x == 0.0 ? 1.0 : std::sin(Pi * x) / (Pi * x);
}

double kernel(double x)
{
    double half = Taps / 2;
    return SincCutoff * sinc(SincCutoff * x) * kaiser(x / half, SincBeta);
}

struct SincTable {
    // Row p for p below Phases and, after it, row p + 1 less row p.
    std::vector<std::array<float, 2 * Taps>> pairs;
    // The kernel from 0 to Taps / 2 frames, Density points a frame.
    std::vector<float> one_sided;

    std::pair<const float *, float> pair(std::uint32_t fraction) const {
        std::uint64_t scaled = std::uint64_t(fraction) * Phases;
        auto p = static_cast<std::size_t>(scaled >> 32);
        float t = static_cast<float>(scaled & 0xffffffff) / 4294967296.0f;
        return {pairs[p].data(), t};
    }

    float at(float x) const {
        x = std::abs(x) * Density;
        auto i = static_cast<std::size_t>(x);
        if (i + 1 >= one_sided.size()) {
            return 0.0f;
        }
        float t = x - static_cast<float>(i);
        return one_sided[i] + (one_sided[i + 1] - one_sided[i]) * t;
    }
};

const SincTable &sinc_table()
{
    static const SincTable table = [] {
        SincTable t;
        std::vector<std::array<float, Taps>> rows;
        for (std::size_t p = 0; p <= Phases; p++) {
            double phase = static_cast<double>(p) / Phases;
            std::array<double, Taps> row{};
            double sum = 0.0;
            for (std::size_t j = 0; j < Taps; j++) {
                row[j] = kernel(static_cast<double>(j) - Center - phase);
                sum += row[j];
            }
            std::array<float, Taps> r{};
            for (std::size_t j = 0; j < Taps; j++) {
                r[j] = static_cast<float>(row[j] / sum);
            }
            rows.push_back(r);
        }
        for (std::size_t i = 0; i <= Taps / 2 * Density + 1; i++) {
            t.one_sided.push_back(static_cast<float>(kernel(static_cast<double>(i) / Density)));
        }
        for (std::size_t p = 0; p < Phases; p++) {
            std::array<float, 2 * Taps> pair{};
            for (std::size_t j = 0; j < Taps; j++) {
                pair[j] = rows[p][j];
                pair[Taps + j] = rows[p + 1][j] - rows[p][j];
            }
            t.pairs.push_back(pair);
        }
        return t;
    }();
    return table;
}

// A widened kernel, for an increment above 1.
struct Wide {
    std::size_t taps;
    std::int64_t half;
    std::size_t phases;
    std::vector<float> pairs;

    std::pair<const float *, float> pair(std::uint32_t fraction) const {
        std::uint64_t scaled = std::uint64_t(fraction) * phases;
        auto p = static_cast<std::size_t>(scaled >> 32);
        float t = static_cast<float>(scaled & 0xffffffff) / 4294967296.0f;
        return {&pairs[p * 2 * taps], t};
    }
};

const std::vector<Wide> &wide_kernels()
{
    static const std::vector<Wide> table = [] {
        const auto &sinc = sinc_table();
        auto octaves = static_cast<std::size_t>(std::round(std::log2(MaxDecimation)));
        std::vector<Wide> out;
        for (std::size_t k = 1; k <= octaves * WideSteps; k++) {
            double r = std::exp2(static_cast<double>(k) / WideSteps);
            auto half = static_cast<std::int64_t>(std::ceil(Taps / 2.0 * r));
            std::size_t taps = (2 * static_cast<std::size_t>(half) + 7) / 8 * 8;
            std::size_t phases = (Phases / 2) >> static_cast<unsigned>(std::floor(std::log2(r)));
            auto make_row = [&](std::size_t p) {
                double phase = static_cast<double>(p) / static_cast<double>(phases);
                std::vector<double> values(taps);
                double sum = 0.0;
                for (std::size_t j = 0; j < taps; j++) {
                    values[j] = sinc.at(static_cast<float>((static_cast<double>(j) + 1.0 - static_cast<double>(half) - phase) / r));
                    sum += values[j];
                }
                std::vector<float> row(taps);
                for (std::size_t j = 0; j < taps; j++) {
                    row[j] = static_cast<float>(values[j] / sum);
                }
                return row;
            };
            Wide w{taps, half, phases, {}};
            w.pairs.reserve(phases * 2 * taps);
            auto next = make_row(0);
            for (std::size_t p = 0; p < phases; p++) {
                auto cur = std::move(next);
                next = make_row(p + 1);
                w.pairs.insert(w.pairs.end(), cur.begin(), cur.end());
                for (std::size_t j = 0; j < taps; j++) {
                    w.pairs.push_back(next[j] - cur[j]);
                }
            }
            out.push_back(std::move(w));
        }
        return out;
    }();
    return table;
}

std::size_t wide_index(double increment)
{
    auto last = static_cast<std::size_t>(std::round(std::log2(MaxDecimation))) * WideSteps;
    double k = std::ceil(std::log2(increment) * WideSteps - 1e-9);
    return std::min(static_cast<std::size_t>(std::max(k, 1.0)), last) - 1;
}

// The points s weighted by a row and its difference to the next at t:
// eight sums side by side, added in pairs. n is a multiple of 8.
inline float dot(const float *pair, float t, const float *s, std::size_t n)
{
    const float *d = pair + n;
    float acc[8] = {};
    for (std::size_t i = 0; i < n; i += 8) {
        for (std::size_t k = 0; k < 8; k++) {
            acc[k] += (pair[i + k] + d[i + k] * t) * s[i + k];
        }
    }
    return ((acc[0] + acc[4]) + (acc[2] + acc[6])) + ((acc[1] + acc[5]) + (acc[3] + acc[7]));
}

// ---------------------------------------------------------------------
// Channels
// ---------------------------------------------------------------------

// The system mode, by the resets the song sends.
enum class Mode {
    None,
    Gm,
    Gm2,
    Gs,
    Xg,
};

// What a message asks of the voices.
struct Action {
    enum class Kind {
        NoteOn,
        NoteOff,
        SustainUp,
        SostenutoDown,
        SostenutoUp,
        AllSoundOff,
        AllNotesOff,
        Reset,
    };
    Kind kind;
    std::uint8_t channel;
    std::uint8_t key;
    std::uint8_t velocity;
};

// Where a channel's preset is: its font, and its index among that font's
// presets.
struct PresetAt {
    std::uint16_t layer;
    std::uint32_t index;
};

using Fonts = std::vector<std::shared_ptr<const SoundFont>>;

// The first of wanted, a list of (bank, program) in order of
// preference, that any font gives, searched first to last.
std::optional<PresetAt> find_preset(const Fonts &fonts, std::initializer_list<std::pair<std::uint16_t, std::uint16_t>> wanted)
{
    for (const auto &[bank, program] : wanted) {
        for (std::size_t k = 0; k < fonts.size(); k++) {
            auto index = fonts[k]->data().preset(bank, program);
            if (index.has_value()) {
                return PresetAt{static_cast<std::uint16_t>(k), *index};
            }
        }
    }
    return std::nullopt;
}

enum class Param {
    None,
    Rpn,
    Nrpn,
};

struct PartNrpn {
    std::uint8_t lsb;
    std::uint16_t generator;
    double unit;
};

// The GS and XG part NRPNs.
constexpr std::array<PartNrpn, 8> PartNrpns = {{
    {8, gen::FreqVibLfo, 18.75},
    {9, gen::VibLfoToPitch, 1.5625},
    {10, gen::DelayVibLfo, 37.5},
    {32, gen::InitialFilterFc, 50.0},
    {33, gen::InitialFilterQ, 3.0},
    {99, gen::AttackVolEnv, 75.0},
    {100, gen::DecayVolEnv, 75.0},
    {102, gen::ReleaseVolEnv, 75.0},
}};

// The generators SoundFont's NRPN may select, and their ranges.
std::optional<std::pair<int, int>> selectable(std::uint16_t g)
{
    using namespace gen;
    switch (g) {
    case ModLfoToPitch:
    case VibLfoToPitch:
    case ModEnvToPitch:
    case ModLfoToFilterFc:
    case ModEnvToFilterFc:
        return std::make_pair(-12000, 12000);
    case InitialFilterFc:
        return std::make_pair(1500, 13500);
    case InitialFilterQ:
        return std::make_pair(0, 960);
    case ModLfoToVolume:
        return std::make_pair(-960, 960);
    case ChorusEffectsSend:
    case ReverbEffectsSend:
    case SustainModEnv:
        return std::make_pair(0, 1000);
    case Pan:
        return std::make_pair(-500, 500);
    case DelayModLfo:
    case DelayVibLfo:
    case DelayModEnv:
    case DelayVolEnv:
    case HoldModEnv:
    case HoldVolEnv:
        return std::make_pair(-12000, 5000);
    case FreqModLfo:
    case FreqVibLfo:
        return std::make_pair(-16000, 4500);
    case AttackModEnv:
    case DecayModEnv:
    case ReleaseModEnv:
    case AttackVolEnv:
    case DecayVolEnv:
    case ReleaseVolEnv:
        return std::make_pair(-12000, 8000);
    case KeynumToModEnvHold:
    case KeynumToModEnvDecay:
    case KeynumToVolEnvHold:
    case KeynumToVolEnvDecay:
        return std::make_pair(-1200, 1200);
    case SustainVolEnv:
    case InitialAttenuation:
        return std::make_pair(0, 1440);
    case CoarseTune:
        return std::make_pair(-120, 120);
    case FineTune:
        return std::make_pair(-99, 99);
    default:
        return std::nullopt;
    }
}

// One MIDI channel.
struct Channel {
    std::uint8_t program = 0;
    std::uint8_t bank_msb = 0;
    std::uint8_t bank_lsb = 0;
    bool drum = false;
    std::optional<PresetAt> preset;
    std::array<std::uint8_t, 128> cc{};
    std::uint16_t wheel = 8192;
    std::uint8_t pressure = 0;
    std::array<std::uint8_t, 128> poly{};
    Param param = Param::None;
    std::array<std::uint8_t, 2> rpn{127, 127};
    std::array<std::uint8_t, 2> nrpn{127, 127};
    std::uint8_t data_lsb = 0;
    std::uint32_t sf_number = 0;
    std::optional<std::uint16_t> sf_selected;
    std::array<double, gen::Count> sf_offsets{};
    std::array<int, PartNrpns.size()> part_steps{};
    // Every NRPN's offset to each generator, summed.
    std::array<double, gen::Count> offsets{};
    // RPN 0: semitones and cents.
    std::uint8_t range_semitones = 2;
    std::uint8_t range_cents = 0;
    std::uint16_t fine = 8192;
    std::uint8_t coarse = 64;
    // Counts every change a modulator could read.
    std::uint64_t version = 0;

    // A channel at the start or after a system reset.
    static Channel start(unsigned number, Mode mode) {
        Channel ch;
        ch.cc[7] = 100;
        ch.cc[10] = 64;
        ch.cc[11] = 127;
        ch.cc[91] = 40;
        for (int c = 71; c <= 79; c++) {
            ch.cc[c] = 64;
        }
        if (number == 9 && mode == Mode::Xg) {
            ch.bank_msb = 127;
        } else if (number == 9 && mode == Mode::Gm2) {
            ch.bank_msb = 120;
        }
        ch.drum = number == 9;
        return ch;
    }

    double bend_range() const {
        return range_semitones + range_cents / 100.0;
    }

    // The channel's tuning in cents.
    double tuning() const {
        return (static_cast<double>(fine) - 8192.0) / 8192.0 * 100.0 + (static_cast<double>(coarse) - 64.0) * 100.0;
    }

    bool sustain() const {
        return cc[64] >= 64;
    }

    bool soft() const {
        return cc[67] >= 64;
    }

    bool filter_offset() const {
        return offsets[gen::InitialFilterFc] != 0.0 || offsets[gen::InitialFilterQ] != 0.0;
    }

    void offsets_again() {
        offsets = sf_offsets;
        for (std::size_t k = 0; k < PartNrpns.size(); k++) {
            offsets[PartNrpns[k].generator] += part_steps[k] * PartNrpns[k].unit;
        }
    }
};

// The channels, the system mode and the master volume and tuning.
class Channels {
public:
    std::array<Channel, 16> channels;
    Mode mode = Mode::None;
    // The master gain, (v ÷ full)², and the master tuning in cents.
    double master = 1.0;

    explicit Channels(const Fonts &fonts) {
        for (unsigned n = 0; n < 16; n++) {
            channels[n] = Channel::start(n, Mode::None);
            choose(fonts, n);
        }
    }

    double master_tuning() const {
        return m_fine + m_coarse;
    }

    // The song's start: every channel as at first, every voice released.
    void restart(const Fonts &fonts, std::vector<Action> &actions) {
        reset(fonts, Mode::None, actions);
    }

    // One whole MIDI message.
    void message(const Fonts &fonts, const std::uint8_t *m, std::size_t len, std::vector<Action> &actions) {
        if (len == 0) {
            return;
        }
        std::uint8_t status = m[0];
        if (status == 0xf0) {
            sysex(fonts, m, len, actions);
            return;
        }
        unsigned n = status & 15;
        std::uint8_t a = len > 1 ? (m[1] & 0x7f) : 0;
        std::uint8_t b = len > 2 ? (m[2] & 0x7f) : 0;
        auto channel = static_cast<std::uint8_t>(n);
        auto &ch = channels[n];
        switch (status >> 4) {
        case 0x8:
            actions.push_back({Action::Kind::NoteOff, channel, a, 0});
            break;
        case 0x9:
            if (b == 0) {
                actions.push_back({Action::Kind::NoteOff, channel, a, 0});
            } else {
                actions.push_back({Action::Kind::NoteOn, channel, a, b});
            }
            break;
        case 0xa:
            ch.poly[a] = b;
            ch.version++;
            break;
        case 0xb:
            controller(n, a, b, actions);
            break;
        case 0xc:
            ch.program = a;
            // XG and GM2 decide a channel's drums at a program
            // change, by its bank MSB.
            if (mode == Mode::Xg) {
                ch.drum = ch.bank_msb == 127;
            } else if (mode == Mode::Gm2) {
                ch.drum = ch.bank_msb == 120;
            }
            choose(fonts, n);
            break;
        case 0xd:
            ch.pressure = a;
            ch.version++;
            break;
        case 0xe:
            ch.wheel = static_cast<std::uint16_t>(a | (b << 7));
            ch.version++;
            break;
        default:
            break;
        }
    }

private:
    double m_fine = 0.0;
    double m_coarse = 0.0;

    // A system reset into mode.
    void reset(const Fonts &fonts, Mode new_mode, std::vector<Action> &actions) {
        mode = new_mode;
        master = 1.0;
        m_fine = 0.0;
        m_coarse = 0.0;
        for (unsigned n = 0; n < 16; n++) {
            auto version = channels[n].version + 1;
            channels[n] = Channel::start(n, mode);
            channels[n].version = version;
            choose(fonts, n);
        }
        actions.push_back({Action::Kind::Reset, 0, 0, 0});
    }

    // The preset channel n plays.
    void choose(const Fonts &fonts, unsigned n) {
        auto &ch = channels[n];
        std::uint16_t p = ch.program;
        if (ch.drum) {
            ch.preset = find_preset(fonts, {{128, p}, {128, 0}});
            return;
        }
        std::uint8_t bank;
        switch (mode) {
        case Mode::None:
        case Mode::Gs:
            bank = ch.bank_msb;
            break;
        case Mode::Gm:
            bank = 0;
            break;
        case Mode::Xg:
            bank = ch.bank_msb == 0 ? ch.bank_lsb : ch.bank_msb;
            break;
        case Mode::Gm2:
            bank = ch.bank_msb == 121 ? ch.bank_lsb : ch.bank_msb;
            break;
        default:
            bank = 0;
            break;
        }
        ch.preset = find_preset(fonts, {{static_cast<std::uint16_t>(bank & 0x7f), p}, {0, p}});
    }

    // A controller.
    void controller(unsigned n, std::uint8_t c, std::uint8_t v, std::vector<Action> &actions) {
        auto channel = static_cast<std::uint8_t>(n);
        auto &ch = channels[n];
        ch.version++;
        std::uint8_t was = ch.cc[c];
        switch (c) {
        case 0:
            ch.bank_msb = v;
            break;
        case 32:
            ch.bank_lsb = v;
            break;
        case 6:
            data_entry(ch, v);
            break;
        case 38:
            ch.data_lsb = v;
            if (ch.param == Param::Rpn) {
                if (ch.rpn[0] == 0 && ch.rpn[1] == 0) {
                    ch.range_cents = v;
                } else if (ch.rpn[0] == 0 && ch.rpn[1] == 1) {
                    ch.fine = static_cast<std::uint16_t>((ch.fine & ~0x7f) | v);
                }
            }
            break;
        case 64:
            if (was >= 64 && v < 64) {
                actions.push_back({Action::Kind::SustainUp, channel, 0, 0});
            }
            break;
        case 66:
            if (was < 64 && v >= 64) {
                actions.push_back({Action::Kind::SostenutoDown, channel, 0, 0});
            } else if (was >= 64 && v < 64) {
                actions.push_back({Action::Kind::SostenutoUp, channel, 0, 0});
            }
            break;
        case 98:
            ch.param = Param::Nrpn;
            ch.nrpn[1] = v;
            if (ch.nrpn[0] == 120) {
                // 100, 101 and 102 add to the number; a value under
                // 100 completes it.
                if (v == 100) {
                    ch.sf_number += 100;
                } else if (v == 101) {
                    ch.sf_number += 1000;
                } else if (v == 102) {
                    ch.sf_number += 10000;
                } else {
                    auto number = ch.sf_number + v;
                    if (number <= 0xffff) {
                        ch.sf_selected = static_cast<std::uint16_t>(number);
                    } else {
                        ch.sf_selected.reset();
                    }
                    ch.sf_number = 0;
                }
                ch.sf_number = std::min<std::uint32_t>(ch.sf_number, 1000000);
            }
            break;
        case 99:
            ch.param = Param::Nrpn;
            if (ch.nrpn[0] != v) {
                ch.sf_number = 0;
                ch.sf_selected.reset();
            }
            ch.nrpn[0] = v;
            break;
        case 100:
            ch.param = Param::Rpn;
            ch.rpn[1] = v;
            break;
        case 101:
            ch.param = Param::Rpn;
            ch.rpn[0] = v;
            break;
        case 120:
            actions.push_back({Action::Kind::AllSoundOff, channel, 0, 0});
            break;
        case 121: {
            // [RP-015]
            bool sustain = ch.cc[64] >= 64;
            bool sostenuto = ch.cc[66] >= 64;
            ch.cc[1] = 0;
            ch.cc[11] = 127;
            for (int p = 64; p <= 67; p++) {
                ch.cc[p] = 0;
            }
            ch.wheel = 8192;
            ch.pressure = 0;
            ch.poly.fill(0);
            ch.param = Param::None;
            ch.rpn = {127, 127};
            ch.nrpn = {127, 127};
            if (sustain) {
                actions.push_back({Action::Kind::SustainUp, channel, 0, 0});
            }
            if (sostenuto) {
                actions.push_back({Action::Kind::SostenutoUp, channel, 0, 0});
            }
            return;
        }
        case 123:
        case 124:
        case 125:
        case 126:
        case 127:
            actions.push_back({Action::Kind::AllNotesOff, channel, 0, 0});
            break;
        default:
            break;
        }
        ch.cc[c] = v;
    }

    // Data entry's MSB.
    static void data_entry(Channel &ch, std::uint8_t v) {
        if (ch.param == Param::Rpn) {
            if (ch.rpn[0] == 0 && ch.rpn[1] == 0) {
                ch.range_semitones = v;
            } else if (ch.rpn[0] == 0 && ch.rpn[1] == 1) {
                ch.fine = static_cast<std::uint16_t>((v << 7) | (ch.fine & 0x7f));
            } else if (ch.rpn[0] == 0 && ch.rpn[1] == 2) {
                ch.coarse = v;
            }
        } else if (ch.param == Param::Nrpn && ch.nrpn[0] == 120) {
            if (!ch.sf_selected.has_value()) {
                return;
            }
            auto g = *ch.sf_selected;
            auto range = selectable(g);
            if (!range.has_value()) {
                return;
            }
            int d = (v << 7) | ch.data_lsb;
            int width = range->second - range->first;
            int j = 0;
            while ((width >> j) > 8192) {
                j++;
            }
            ch.sf_offsets[g] = static_cast<double>((d - 8192) * (1 << j));
            ch.offsets_again();
        } else if (ch.param == Param::Nrpn && ch.nrpn[0] == 1) {
            for (std::size_t k = 0; k < PartNrpns.size(); k++) {
                if (PartNrpns[k].lsb == ch.nrpn[1]) {
                    ch.part_steps[k] = static_cast<int>(v) - 64;
                    ch.offsets_again();
                    break;
                }
            }
        }
    }

    // The System Exclusive the synthesizer acts on.
    void sysex(const Fonts &fonts, const std::uint8_t *m, std::size_t len, std::vector<Action> &actions) {
        auto is = [&](std::initializer_list<int> pattern) {
            // -1 matches any byte.
            if (pattern.size() != len) {
                return false;
            }
            std::size_t i = 0;
            for (auto p : pattern) {
                if (p >= 0 && m[i] != p) {
                    return false;
                }
                i++;
            }
            return true;
        };

        if (is({0xf0, 0x7e, -1, 0x09, 0x01, 0xf7})) {
            reset(fonts, Mode::Gm, actions);
        } else if (is({0xf0, 0x7e, -1, 0x09, 0x03, 0xf7})) {
            reset(fonts, Mode::Gm2, actions);
        } else if (is({0xf0, 0x7e, -1, 0x09, 0x02, 0xf7})) {
            reset(fonts, Mode::None, actions);
        } else if (is({0xf0, 0x41, -1, 0x42, 0x12, 0x40, 0x00, 0x7f, 0x00, -1, 0xf7})) {
            reset(fonts, Mode::Gs, actions);
        } else if (is({0xf0, 0x43, -1, 0x4c, 0x00, 0x00, 0x7e, 0x00, 0xf7}) && (m[2] & 0xf0) == 0x10) {
            reset(fonts, Mode::Xg, actions);
        } else if (is({0xf0, 0x7f, -1, 0x04, 0x01, -1, -1, 0xf7})) {
            double v = ((m[6] & 0x7f) << 7 | (m[5] & 0x7f)) / 16383.0;
            master = v * v;
        } else if (is({0xf0, 0x41, -1, 0x42, 0x12, 0x40, 0x00, 0x04, -1, -1, 0xf7})) {
            double v = (m[8] & 0x7f) / 127.0;
            master = v * v;
        } else if (is({0xf0, 0x43, -1, 0x4c, 0x00, 0x00, 0x04, -1, 0xf7}) && (m[2] & 0xf0) == 0x10) {
            double v = (m[7] & 0x7f) / 127.0;
            master = v * v;
        } else if (is({0xf0, 0x7f, -1, 0x04, 0x03, -1, -1, 0xf7})) {
            double v = (m[6] & 0x7f) << 7 | (m[5] & 0x7f);
            m_fine = (v - 8192.0) / 8192.0 * 100.0;
            for (auto &ch : channels) {
                ch.version++;
            }
        } else if (is({0xf0, 0x7f, -1, 0x04, 0x04, -1, -1, 0xf7})) {
            m_coarse = ((m[6] & 0x7f) - 64.0) * 100.0;
            for (auto &ch : channels) {
                ch.version++;
            }
        } else if (is({0xf0, 0x41, -1, 0x42, 0x12, 0x40, -1, 0x15, -1, -1, 0xf7}) && (m[6] & 0xf0) == 0x10 && (mode == Mode::None || mode == Mode::Gs)) {
            // GS's rule, in no mode or GS's.
            unsigned part = m[6] & 15;
            unsigned n = part == 0 ? 9 : (part <= 9 ? part - 1 : part);
            channels[n].drum = m[8] != 0;
            choose(fonts, n);
        }
    }
};

// ---------------------------------------------------------------------
// Voices
// ---------------------------------------------------------------------

// The frames between a voice's boundaries.
constexpr std::size_t Block = 16;

// One in fixed point: the position's fraction has 32 bits.
constexpr std::uint64_t One = std::uint64_t(1) << 32;

enum class Stage {
    Delay,
    Attack,
    Hold,
    Decay,
    Sustain,
    Release,
    Finished,
};

// The attenuation at which a voice ends.
constexpr double EndCb = 960.0;

// The level under which a voice in its release ends: -100 dB.
constexpr double Floor = 1e-5;

// An envelope, its stage lengths in frames, and the voice's ages
// at which its stage began and at which it stands.
struct Envelope {
    Stage stage = Stage::Delay;
    double start = 0.0;
    double now = 0.0;
    double delay = 0.0;
    double attack = 0.0;
    double hold = 0.0;
    double decay = 1.0;
    // The volume envelope's sustain attenuation in cB, or the modulation
    // envelope's sustain level, 0–1.
    double sustain = 0.0;
    double release = 1.0;
    double from = 0.0;
    bool volume = true;

    double decay_end() const {
        return volume ? std::min(sustain, EndCb) * decay / 1000.0 : (1.0 - sustain) * decay;
    }

    double release_end() const {
        return volume ? std::max(EndCb - from, 0.0) * release / 1000.0 : from * release;
    }

    double t() const {
        return now - start;
    }

    void advance(double age) {
        now = age;
        while (true) {
            double length;
            switch (stage) {
            case Stage::Delay:
                length = delay;
                break;
            case Stage::Attack:
                length = attack;
                break;
            case Stage::Hold:
                length = hold;
                break;
            case Stage::Decay:
                length = decay_end();
                break;
            case Stage::Release:
                length = release_end();
                break;
            default:
                return;
            }
            if (t() < length) {
                return;
            }
            start += length;
            switch (stage) {
            case Stage::Delay:
                stage = Stage::Attack;
                break;
            case Stage::Attack:
                stage = Stage::Hold;
                break;
            case Stage::Hold:
                stage = Stage::Decay;
                break;
            case Stage::Decay:
                stage = (volume && sustain >= EndCb) ? Stage::Finished : Stage::Sustain;
                break;
            default:
                stage = Stage::Finished;
                break;
            }
        }
    }

    // The volume envelope: its attack gain e and attenuation E in cB.
    std::pair<double, double> volume_value() const {
        switch (stage) {
        case Stage::Delay:
            return {0.0, 0.0};
        case Stage::Attack:
            return {std::min(t() / attack, 1.0), 0.0};
        case Stage::Hold:
            return {1.0, 0.0};
        case Stage::Decay:
            return {1.0, 1000.0 * t() / decay};
        case Stage::Sustain:
            return {1.0, sustain};
        case Stage::Release:
            return {1.0, from + 1000.0 * t() / release};
        default:
            return {0.0, EndCb};
        }
    }

    // The modulation envelope's value, 0–1.
    double level() const {
        switch (stage) {
        case Stage::Attack:
            if (t() <= 0.0) {
                return 0.0;
            }
            return std::clamp(1.0 + 5.0 / 12.0 * std::log10(t() / attack), 0.0, 1.0);
        case Stage::Hold:
            return 1.0;
        case Stage::Decay:
            return std::max(1.0 - t() / decay, sustain);
        case Stage::Sustain:
            return sustain;
        case Stage::Release:
            return std::max(from - t() / release, 0.0);
        default:
            return 0.0;
        }
    }

    // The release begins.
    void begin_release(double new_release) {
        release = new_release;
        if (volume) {
            switch (stage) {
            case Stage::Delay:
                stage = Stage::Finished;
                break;
            case Stage::Attack: {
                double e = volume_value().first;
                if (e <= 0.0) {
                    stage = Stage::Finished;
                } else {
                    from = -200.0 * std::log10(e);
                    stage = Stage::Release;
                }
                break;
            }
            case Stage::Hold:
            case Stage::Decay:
            case Stage::Sustain:
                from = volume_value().second;
                stage = Stage::Release;
                break;
            default:
                return;
            }
            if (stage == Stage::Release && from >= EndCb) {
                stage = Stage::Finished;
            }
        } else {
            if (stage == Stage::Release || stage == Stage::Finished) {
                return;
            }
            from = level();
            stage = Stage::Release;
        }
        start = now;
    }
};

// A triangle LFO.
struct Lfo {
    double delay = 0.0;
    double phase = 0.0;
    double per_frame = 0.0;
    double last = 0.0;
    double cents = std::numeric_limits<double>::quiet_NaN();

    double value(double age) const {
        if (age < delay) {
            return 0.0;
        }
        double p = phase;
        if (p < 0.25) {
            return 4.0 * p;
        } else if (p < 0.75) {
            return 2.0 - 4.0 * p;
        } else {
            return 4.0 * p - 4.0;
        }
    }

    void set_cents(double new_cents, double rate) {
        if (new_cents != cents) {
            cents = new_cents;
            per_frame = 8.175798915643707 * std::exp2(std::clamp(cents, -16000.0, 4500.0) / 1200.0) / rate;
        }
    }

    void catch_up(double age) {
        double from = std::max(last, delay);
        if (age > from) {
            double p = phase + (age - from) * per_frame;
            phase = p - std::trunc(p);
        }
        last = age;
    }
};

// The voice's sample, its addresses in points of the pool.
struct Wave {
    std::uint64_t start = 0;
    std::uint64_t end = 0;
    std::uint64_t loop_start = 0;
    std::uint64_t loop_end = 0;
    // sampleModes: 0 no loop, 1 continuous, 3 until released.
    std::uint8_t mode = 0;
    double rate = 44100.0;
    double root = 60.0;
    double correction = 0.0;
};

// What bounds a voice's level from its note on.
struct Bound {
    double reach;
    double attenuation;
    double lfo_low;
    double lfo_high;
    double q;
};

// The filter's greatest gain at a resonance of q_db.
double resonance_peak(double q_db)
{
    double q = std::pow(10.0, q_db / 20.0);
    double peak = q > 0.70710678118654752440 ? q / std::sqrt(1.0 - 1.0 / (4.0 * q * q)) : 1.0;
    return peak * std::pow(10.0, -q_db / 40.0);
}

// A quick release.
struct Quick {
    std::array<float, 4> from;
    std::uint32_t done;
    std::uint32_t blocks;
};

double timecents(double tc)
{
    return std::exp2(tc / 1200.0);
}

// What a voice was asked to start with.
struct Start {
    const FontData *font;
    std::uint16_t layer;
    std::uint32_t preset;
    const Zone *preset_global;
    const Zone *preset_zone;
    const Zone *instrument_global;
    const Zone *instrument_zone;
    std::uint32_t sample;
    std::uint8_t channel;
    std::uint8_t key;
    std::uint8_t velocity;
    std::uint64_t note;
    double rate;
    // The synthesizer's gain on every voice's output.
    double output;
};

struct Voice {
    std::uint8_t channel = 0;
    std::uint8_t key = 0;
    std::uint8_t velocity = 0;
    std::uint8_t effective_key = 0;
    std::uint8_t effective_velocity = 0;
    std::uint64_t note = 0;
    std::uint16_t layer = 0;
    std::uint32_t preset = 0;
    std::uint8_t exclusive = 0;
    bool key_down = true;
    bool sustained = false;
    bool sostenuto = false;
    bool released = false;
    bool release_due = false;
    std::optional<Quick> quick;
    bool finishing = false;
    bool ended = false;
    std::array<double, gen::Count> gens{};
    std::vector<Mod> mods;
    std::array<double, Sums> sums{};
    ModPlan plan;
    std::vector<double> outputs;
    std::optional<std::uint64_t> version;
    bool soft = false;
    bool filtered = false;
    std::optional<Bound> bound;
    Wave wave;
    bool looping = false;
    bool wrapped = false;
    std::uint64_t pos = 0;
    std::uint64_t step = 0;
    std::size_t wide = 0;
    double stepped = std::numeric_limits<double>::quiet_NaN();
    std::uint64_t age = 0;
    std::size_t block = 0;
    Envelope vol;
    Envelope modenv;
    Lfo mod_lfo;
    Lfo vib_lfo;
    std::array<double, 5> coeffs{1.0, 0.0, 0.0, 0.0, 0.0};
    std::array<double, 2> z{};
    std::pair<double, double> designed{std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN()};
    double q_gain = 1.0;
    double q_db = std::numeric_limits<double>::quiet_NaN();
    double q = 1.0;
    std::array<float, 4> prev{};
    std::array<float, 4> target{};
    float gain = 0.0f;
    float level = 0.0f;
    bool due = true;
    double pan = 0.0;
    double sides = std::numeric_limits<double>::quiet_NaN();
    double sides_sin = std::numeric_limits<double>::quiet_NaN();

    Inputs inputs(const Channel &ch) const {
        return Inputs{effective_velocity, effective_key, ch.poly[key & 0x7f], ch.pressure, ch.wheel, ch.bend_range(), &ch.cc};
    }

    void evaluate(const Channel &ch) {
        if (version == ch.version) {
            return;
        }
        version = ch.version;
        sums.fill(0.0);
        evaluate_mods(mods, plan, inputs(ch), sums, outputs);
    }

    double live(const Channel &ch, std::uint16_t k) const {
        return gens[k] + sums[k] + ch.offsets[k];
    }

    // A voice for one zone pair of a note; none where its addresses
    // leave nothing to play.
    static std::optional<Voice> start(const Start &s, const Channel &ch, std::vector<Mod> mods) {
        const auto &font = *s.font;
        if (s.sample >= font.samples.size()) {
            return std::nullopt;
        }
        const auto &sample = font.samples[s.sample];
        if (!sample.playable) {
            return std::nullopt;
        }

        Voice v;
        // The instrument level replaces, the preset level adds.
        for (std::uint16_t k = 0; k < gen::Count; k++) {
            std::int16_t inst = gen::default_value(k);
            if (auto a = s.instrument_zone->get(k)) {
                inst = *a;
            } else if (s.instrument_global != nullptr) {
                if (auto b = s.instrument_global->get(k)) {
                    inst = *b;
                }
            }
            std::int16_t pre = 0;
            if (!(gen::instrument_only(k) || k == gen::KeyRange || k == gen::VelRange || k == gen::Instrument || gen::ignored(k))) {
                if (auto a = s.preset_zone->get(k)) {
                    pre = *a;
                } else if (s.preset_global != nullptr) {
                    if (auto b = s.preset_global->get(k)) {
                        pre = *b;
                    }
                }
            }
            v.gens[k] = static_cast<double>(inst) + static_cast<double>(pre);
        }

        // The effective key and velocity.
        auto ek = to_i64(v.gens[gen::Keynum]);
        auto ev = to_i64(v.gens[gen::Velocity]);
        v.channel = s.channel;
        v.key = s.key;
        v.velocity = s.velocity;
        v.effective_key = (ek >= 0 && ek <= 127) ? static_cast<std::uint8_t>(ek) : s.key;
        v.effective_velocity = (ev >= 0 && ev <= 127) ? static_cast<std::uint8_t>(ev) : s.velocity;
        v.note = s.note;
        v.layer = s.layer;
        v.preset = s.preset;
        v.mods = std::move(mods);
        v.plan = plan_mods(v.mods);
        v.soft = ch.soft();
        v.vol.volume = true;
        v.modenv.volume = false;
        v.modenv.sustain = 1.0;
        v.evaluate(ch);

        // What is fixed at note on, with the modulators' outputs now.
        auto value = [&](std::uint16_t k) {
            return v.gens[k] + v.sums[k] + ch.offsets[k];
        };
        auto fixed = [&](std::uint16_t k) {
            return v.gens[k] + v.sums[k];
        };

        // The addresses, each with its offsets, held to [low, high].
        // Done in doubles, which hold every address and offset a font can
        // give exactly, and clamped before they become integers, so that
        // no offset however large can overflow.
        auto address = [&](std::uint64_t at, std::uint16_t fine, std::uint16_t coarse, std::int64_t low, std::int64_t high) {
            double a = static_cast<double>(at) + std::round(fixed(fine)) + 32768.0 * std::round(fixed(coarse));
            if (std::isnan(a)) {
                a = static_cast<double>(at);
            }
            return to_i64(std::clamp(a, static_cast<double>(low), static_cast<double>(high)));
        };
        auto pool = static_cast<std::int64_t>(font.points.size());
        std::int64_t start = address(sample.start, gen::StartAddrsOffset, gen::StartAddrsCoarseOffset, 0, pool);
        std::int64_t end = address(sample.end, gen::EndAddrsOffset, gen::EndAddrsCoarseOffset, 0, pool);
        if (end <= start) {
            return std::nullopt;
        }
        std::int64_t loop_start = address(sample.loop_start, gen::StartloopAddrsOffset, gen::StartloopAddrsCoarseOffset, start, end);
        std::int64_t loop_end = address(sample.loop_end, gen::EndloopAddrsOffset, gen::EndloopAddrsCoarseOffset, start, end);
        auto mode = static_cast<std::uint8_t>(to_i64(fixed(gen::SampleModes)) & 3);
        if (mode == 2 || loop_end - loop_start < 2) {
            mode = 0;
        }

        // The rate, a missing one taken as 44,100.
        double rate = sample.rate == 0 ? 44100.0 : std::clamp(static_cast<double>(sample.rate), 400.0, 192000.0);
        auto rk = to_i64(fixed(gen::OverridingRootKey));
        double root = (rk >= 0 && rk <= 127) ? static_cast<double>(rk) : static_cast<double>(sample.root());
        v.wave = Wave{static_cast<std::uint64_t>(start), static_cast<std::uint64_t>(end), static_cast<std::uint64_t>(loop_start), static_cast<std::uint64_t>(loop_end), mode, rate, root, static_cast<double>(sample.correction)};
        v.exclusive = static_cast<std::uint8_t>(std::clamp<std::int64_t>(to_i64(fixed(gen::ExclusiveClass)), 0, 127));

        // Times in frames, the key scaling before the clamps.
        auto frames = [&](double seconds) {
            return seconds * s.rate;
        };
        auto delay = [&](std::uint16_t k) {
            double tc = value(k);
            return tc <= -12000.0 ? 0.0 : frames(timecents(std::min(tc, 5000.0)));
        };
        auto span = [&](double tc) {
            return frames(timecents(std::clamp(tc, -12000.0, 8000.0)));
        };
        auto scaled = [&](std::uint16_t time, std::uint16_t scaling) {
            return value(time) + std::clamp(value(scaling), -1200.0, 1200.0) * (60.0 - v.effective_key);
        };
        auto hold = [&](std::uint16_t time, std::uint16_t scaling) {
            double tc = scaled(time, scaling);
            return tc <= -12000.0 ? 0.0 : frames(timecents(std::min(tc, 5000.0)));
        };

        v.vol = Envelope{};
        v.vol.delay = delay(gen::DelayVolEnv);
        v.vol.attack = span(value(gen::AttackVolEnv));
        v.vol.hold = hold(gen::HoldVolEnv, gen::KeynumToVolEnvHold);
        v.vol.decay = span(scaled(gen::DecayVolEnv, gen::KeynumToVolEnvDecay));
        v.vol.sustain = std::clamp(value(gen::SustainVolEnv), 0.0, 1440.0);
        v.vol.volume = true;

        v.modenv = Envelope{};
        v.modenv.delay = delay(gen::DelayModEnv);
        v.modenv.attack = span(value(gen::AttackModEnv));
        v.modenv.hold = hold(gen::HoldModEnv, gen::KeynumToModEnvHold);
        v.modenv.decay = span(scaled(gen::DecayModEnv, gen::KeynumToModEnvDecay));
        v.modenv.sustain = 1.0 - std::clamp(value(gen::SustainModEnv), 0.0, 1000.0) / 1000.0;
        v.modenv.volume = false;

        v.mod_lfo = Lfo{};
        v.mod_lfo.delay = delay(gen::DelayModLfo);
        v.vib_lfo = Lfo{};
        v.vib_lfo.delay = delay(gen::DelayVibLfo);

        // Unfiltered for its whole life, or filtered.
        bool filter_mods = std::any_of(v.mods.begin(), v.mods.end(), [](const Mod &m) {
            return m.dest.kind == Dest::Kind::Generator && (m.dest.index == gen::InitialFilterFc || m.dest.index == gen::InitialFilterQ) && m.amount != 0.0;
        });
        v.filtered = value(gen::InitialFilterFc) < 13500.0 || value(gen::InitialFilterQ) != 0.0 || v.gens[gen::ModLfoToFilterFc] != 0.0 || v.gens[gen::ModEnvToFilterFc] != 0.0 || filter_mods || ch.filter_offset() || v.soft;
        v.looping = mode != 0;
        v.pos = v.wave.start << 32;

        // The sample's peak where the voice plays within its
        // addresses, full scale where it does not.
        bool within = static_cast<std::uint64_t>(start) >= sample.start && static_cast<std::uint64_t>(end) <= sample.end;
        double peak = within && s.sample < font.peaks.size() ? font.peaks[s.sample] / 32768.0 : 1.0;
        v.bound = v.bound_of(ch, peak * s.output);
        return v;
    }

    // What bounds the voice's level; none where a link feeds the
    // attenuation, modLfoToVolume or initialFilterQ.
    std::optional<Bound> bound_of(const Channel &ch, double reach) const {
        auto in = inputs(ch);
        Bound b{reach, 0.0, 0.0, 0.0, 0.0};
        for (const auto &m : mods) {
            if (m.dest.kind != Dest::Kind::Generator) {
                continue;
            }
            auto k = m.dest.index;
            if (k != gen::InitialAttenuation && k != gen::ModLfoToVolume && k != gen::InitialFilterQ) {
                continue;
            }
            auto r = output_range(m, in);
            if (!r.has_value()) {
                return std::nullopt;
            }
            if (k == gen::InitialAttenuation) {
                b.attenuation += r->first;
            } else if (k == gen::ModLfoToVolume) {
                b.lfo_low += r->first;
                b.lfo_high += r->second;
            } else {
                b.q += r->second;
            }
        }
        return b;
    }

    // Whether the voice, in its release at an envelope attenuation
    // of env cB, is below the floor.
    bool below_floor(const Channel &ch, double env) const {
        if (!bound.has_value()) {
            return false;
        }
        const auto &f = *bound;
        auto generator = [&](std::uint16_t k) {
            return gens[k] + ch.offsets[k];
        };
        double attenuation = std::clamp(0.4 * generator(gen::InitialAttenuation) + f.attenuation, 0.0, 1440.0);
        double lfo = generator(gen::ModLfoToVolume);
        lfo = std::min(std::max(std::abs(lfo + f.lfo_low), std::abs(lfo + f.lfo_high)), 960.0);
        double resonance = filtered ? resonance_peak(std::clamp(generator(gen::InitialFilterQ) + f.q, 0.0, 960.0) / 10.0) : 1.0;
        double total = attenuation + env - lfo;
        return f.reach * resonance * std::exp2(total * (-Log2Of10 / 200.0)) < Floor;
    }

    // Release the voice at its next boundary.
    void release() {
        if (!released) {
            released = true;
            release_due = true;
        }
        key_down = false;
        sustained = false;
    }

    // End the voice with a quick release, from its next boundary.
    void quick_release(double rate) {
        if (!quick.has_value()) {
            auto blocks = static_cast<std::uint32_t>(std::max<std::int64_t>(to_i64(std::round(0.010 * rate / Block)), 1));
            quick = Quick{target, 0, blocks};
        }
    }

    // The voice's controls at a boundary.
    void boundary(const Channel &ch, double master_tuning, double rate) {
        due = false;
        prev = target;
        if (quick.has_value()) {
            auto &qr = *quick;
            qr.done++;
            float left = std::max(0.0f, 1.0f - static_cast<float>(qr.done) / static_cast<float>(qr.blocks));
            for (std::size_t k = 0; k < 4; k++) {
                target[k] = qr.from[k] * left;
            }
            gain *= left;
            level = 0.0f;
            if (qr.done >= qr.blocks) {
                finishing = true;
            }
            return;
        }
        evaluate(ch);
        if (release_due) {
            release_due = false;
            // The release times fixed now.
            auto release_time = [&](std::uint16_t k) {
                return timecents(std::clamp(live(ch, k), -12000.0, 8000.0)) * rate;
            };
            double vr = release_time(gen::ReleaseVolEnv);
            double mr = release_time(gen::ReleaseModEnv);
            vol.begin_release(vr);
            modenv.begin_release(mr);
            // Mode 3 plays on to the end.
            if (wave.mode == 3) {
                looping = false;
            }
        }
        if (vol.stage == Stage::Finished || (vol.stage == Stage::Release && below_floor(ch, vol.volume_value().second))) {
            target.fill(0.0f);
            gain = 0.0f;
            level = 0.0f;
            finishing = true;
            return;
        }

        double a = static_cast<double>(age);
        // The LFOs' frequencies, live.
        mod_lfo.catch_up(a);
        vib_lfo.catch_up(a);
        mod_lfo.set_cents(live(ch, gen::FreqModLfo), rate);
        vib_lfo.set_cents(live(ch, gen::FreqVibLfo), rate);
        double mod_lfo_v = mod_lfo.value(a);
        double vib_lfo_v = vib_lfo.value(a);
        double modenv_v = modenv.level();
        auto depth = [&](std::uint16_t k, double limit) {
            return std::clamp(live(ch, k), -limit, limit);
        };
        double mod_lfo_pitch = depth(gen::ModLfoToPitch, 12000.0);
        double vib_lfo_pitch = depth(gen::VibLfoToPitch, 12000.0);
        double modenv_pitch = depth(gen::ModEnvToPitch, 12000.0);
        double modenv_fc = depth(gen::ModEnvToFilterFc, 12000.0);
        double mod_lfo_fc = depth(gen::ModLfoToFilterFc, 12000.0);
        double mod_lfo_volume = depth(gen::ModLfoToVolume, 960.0);

        // The pitch, in cents from the sample's own.
        double scale = std::clamp(live(ch, gen::ScaleTuning), 0.0, 1200.0);
        double cents = scale * (static_cast<double>(effective_key) - wave.root) + 100.0 * live(ch, gen::CoarseTune) + live(ch, gen::FineTune) + wave.correction + ch.tuning() + master_tuning + sums[PitchSlot] + mod_lfo_v * mod_lfo_pitch + vib_lfo_v * vib_lfo_pitch + modenv_v * modenv_pitch;

        // The increment, at most 64.
        if (cents != stepped) {
            stepped = cents;
            double increment = std::min(std::exp2(cents / 1200.0) * wave.rate / rate, 64.0);
            step = static_cast<std::uint64_t>(std::max<std::int64_t>(0, to_i64(std::round(increment * static_cast<double>(One)))));
            if (step > One) {
                wide = wide_index(static_cast<double>(step) / static_cast<double>(One));
            }
        }

        // The filter.
        if (filtered) {
            double soft_fc = soft ? -1000.0 : 0.0;
            double fc = std::clamp(live(ch, gen::InitialFilterFc) + modenv_v * modenv_fc + mod_lfo_v * mod_lfo_fc + soft_fc, 1500.0, 13500.0);
            double qdb = std::clamp(live(ch, gen::InitialFilterQ), 0.0, 960.0) / 10.0;
            if (designed != std::make_pair(fc, qdb)) {
                design(fc, qdb, rate);
            }
        }

        // The attenuation and gain.
        double soft_cb = soft ? 40.0 : 0.0;
        double generator = gens[gen::InitialAttenuation] + ch.offsets[gen::InitialAttenuation];
        double attenuation = std::clamp(0.4 * generator + sums[gen::InitialAttenuation] + soft_cb, 0.0, 1440.0);
        auto [e, env] = vol.volume_value();
        double total = attenuation + env - mod_lfo_v * mod_lfo_volume;
        double lvl = total >= 1440.0 ? 0.0 : std::exp2(total * (-Log2Of10 / 200.0));
        double g = e * lvl;
        level = static_cast<float>(lvl);

        // Pan and sends.
        double p = std::clamp(live(ch, gen::Pan), -500.0, 500.0) / 1000.0;
        if (2.0 * p != pan || std::isnan(sides)) {
            pan = 2.0 * p;
            double theta = (p + 0.5) * (Pi / 2.0);
            sides = std::cos(theta);
            sides_sin = std::sin(theta);
        }
        auto send = [&](std::uint16_t k) {
            return std::clamp(live(ch, k), 0.0, 1000.0) / 1000.0;
        };
        double chorus = send(gen::ChorusEffectsSend);
        double reverb = send(gen::ReverbEffectsSend);
        target = {static_cast<float>(g * sides), static_cast<float>(g * sides_sin), static_cast<float>(g * chorus), static_cast<float>(g * reverb)};
        gain = static_cast<float>(g);
    }

    // The low-pass's coefficients.
    void design(double fc, double qdb, double rate) {
        designed = {fc, qdb};
        double f = std::min(440.0 * std::exp2((fc - 6900.0) / 1200.0), 0.45 * rate);
        if (qdb != q_db) {
            q_db = qdb;
            q = std::pow(10.0, qdb / 20.0);
            q_gain = std::pow(10.0, -qdb / 40.0);
        }
        double w = Tau * f / rate;
        double s = std::sin(w);
        double c = std::cos(w);
        double alpha = s / (2.0 * q);
        double a0 = 1.0 + alpha;
        double b0 = (1.0 - c) / 2.0 / a0;
        coeffs = {b0, (1.0 - c) / a0, b0, -2.0 * c / a0, (1.0 - alpha) / a0};
    }

    // The point at index i as the taps read it, in 16-bit units.
    float tap(const FontData &font, std::int64_t i) const {
        if (looping) {
            auto ls = static_cast<std::int64_t>(wave.loop_start);
            auto le = static_cast<std::int64_t>(wave.loop_end);
            auto length = le - ls;
            if (i >= le) {
                i = ls + (i - ls) % length;
            } else if (wrapped && i < ls) {
                i = le - 1 - (ls - 1 - i) % length;
            }
        }
        if (i < static_cast<std::int64_t>(wave.start) || i >= static_cast<std::int64_t>(wave.end)) {
            return 0.0f;
        }
        auto u = static_cast<std::size_t>(i);
        float p = u < font.points.size() ? font.points[u] : 0.0f;
        if (!font.low.empty()) {
            p += (u < font.low.size() ? font.low[u] : 0) / 256.0f;
        }
        return p;
    }

    // The indices the taps read straight from the pool, half open.
    std::pair<std::int64_t, std::int64_t> plain() const {
        if (looping) {
            auto lo = wrapped ? wave.loop_start : wave.start;
            return {static_cast<std::int64_t>(lo), static_cast<std::int64_t>(wave.loop_end)};
        }
        return {static_cast<std::int64_t>(wave.start), static_cast<std::int64_t>(wave.end)};
    }

    // Render up to the end of the block under way, at most frames, adding
    // into the four buses. Returns the frames rendered.
    std::size_t render(const Channel &ch, double master_tuning, double rate, const FontData &font, std::vector<float> &window, float *const buses[4], std::size_t frames) {
        if (due) {
            boundary(ch, master_tuning, rate);
        }
        std::size_t n = std::min(frames, Block - block);
        constexpr float Scale = 1.0f / 32768.0f;
        const auto &table = sinc_table();

        // The filter, its state carried in locals.
        auto [b0, b1, b2, a1, a2] = coeffs;
        auto qg = static_cast<float>(q_gain);
        double z0 = z[0];
        double z1 = z[1];

        // The kernel: its taps, and how far before the frame at or
        // before the position the first reads.
        const Wide *w = step > One ? &wide_kernels()[wide] : nullptr;
        std::size_t behind = w == nullptr ? 7 : static_cast<std::size_t>(w->half - 1);
        std::size_t taps = w == nullptr ? 16 : w->taps;

        std::array<float, Block> xs{};
        bool past_end = false;
        std::uint64_t p = pos;
        std::size_t done = 0;
        while (done < n) {
            std::size_t run = n - done;
            if (looping && step > 0) {
                // A loop's end is passed by the step after the run's last
                // frame.
                std::uint64_t to_end = ((wave.loop_end << 32) - p + step - 1) / step;
                run = static_cast<std::size_t>(std::min<std::uint64_t>(run, to_end));
            }
            std::int64_t lo = static_cast<std::int64_t>(p >> 32) - static_cast<std::int64_t>(behind);
            std::size_t span = static_cast<std::size_t>((step * (run - 1) + (p & 0xffffffff)) >> 32) + taps;
            if (window.size() < span) {
                window.resize(span, 0.0f);
            }
            auto [plain_low, plain_high] = plain();
            if (font.low.empty() && lo >= plain_low && lo + static_cast<std::int64_t>(span) <= plain_high) {
                const std::int16_t *src = &font.points[static_cast<std::size_t>(lo)];
                for (std::size_t k = 0; k < span; k++) {
                    window[k] = src[k];
                }
            } else {
                for (std::size_t k = 0; k < span; k++) {
                    window[k] = tap(font, lo + static_cast<std::int64_t>(k));
                }
            }
            std::uint64_t base = p & ~std::uint64_t(0xffffffff);
            for (std::size_t i = done; i < done + run; i++) {
                auto first = static_cast<std::size_t>((p - base) >> 32);
                float v;
                if (w == nullptr) {
                    auto [pair, t] = table.pair(static_cast<std::uint32_t>(p));
                    v = dot(pair, t, &window[first], 16);
                } else {
                    auto [pair, t] = w->pair(static_cast<std::uint32_t>(p));
                    v = dot(pair, t, &window[first], taps);
                }
                v *= Scale;
                if (filtered) {
                    double xd = v;
                    double y = b0 * xd + z0;
                    z0 = b1 * xd - a1 * y + z1;
                    z1 = b2 * xd - a2 * y;
                    v = static_cast<float>(y) * qg;
                }
                xs[i] = v;
                p += step;
            }
            done += run;
            // On through the loop, or to the end.
            if (looping) {
                std::uint64_t le = wave.loop_end << 32;
                if (p >= le) {
                    std::uint64_t length = (wave.loop_end - wave.loop_start) << 32;
                    p = (wave.loop_start << 32) + (p - le) % length;
                    wrapped = true;
                }
            } else if ((p >> 32) >= wave.end) {
                past_end = true;
            }
        }
        pos = p;
        z = {z0, z1};

        for (std::size_t k = 0; k < 4; k++) {
            float from = prev[k];
            float d = (target[k] - prev[k]) / static_cast<float>(Block);
            // A send at 0 throughout adds nothing.
            if (from == 0.0f && d == 0.0f) {
                continue;
            }
            float *bus = buses[k];
            for (std::size_t i = 0; i < n; i++) {
                bus[i] += (from + d * static_cast<float>(block + i + 1)) * xs[i];
            }
        }
        pass(n);
        // An unlooped sample's end ends the voice with its block.
        if (past_end && !looping) {
            finishing = true;
        }
        if (block == 0 && finishing) {
            ended = true;
        }
        return n;
    }

    void pass(std::size_t frames) {
        age += frames;
        double a = static_cast<double>(age);
        vol.advance(a);
        modenv.advance(a);
        std::size_t b = block + frames;
        due = due || b >= Block;
        block = b % Block;
    }
};

// ---------------------------------------------------------------------
// Reverb and chorus
// ---------------------------------------------------------------------

constexpr std::array<std::size_t, 3> Allpasses = {211, 149, 97};
constexpr std::array<std::size_t, 8> Lines = {1433, 1601, 1867, 2053, 2251, 2477, 2719, 2953};
constexpr float AllpassGain = 0.6f;
constexpr float ReverbReturn = 0.7f;
constexpr float ChorusReturn = 1.5f;

// Values this small are set to zero, so that a dying tail never reaches
// the processor's slow subnormal numbers.
constexpr float Tiny = 1e-20f;

// A delay line: a ring whose oldest point is read and replaced.
struct Ring {
    std::vector<float> data;
    std::size_t at = 0;

    explicit Ring(std::size_t length = 1) : data(std::max<std::size_t>(length, 1), 0.0f) {
    }

    float front() const {
        return data[at];
    }

    float swap(float x) {
        float old = data[at];
        data[at] = x;
        if (++at == data.size()) {
            at = 0;
        }
        return old;
    }
};

std::size_t scaled_length(std::size_t length, double rate)
{
    return std::max<std::size_t>(static_cast<std::size_t>(std::round(static_cast<double>(length) * rate / 44100.0)), 1);
}

// An eight-line feedback delay network fed in mono and tapped in
// stereo.
class Reverb {
public:
    explicit Reverb(double rate) {
        // The built-in room.
        constexpr double TLow = 1.8;
        constexpr double THigh = 0.6;
        constexpr double Predelay = 0.010;
        m_predelay = Ring(static_cast<std::size_t>(std::round(Predelay * rate)));
        for (std::size_t k = 0; k < 3; k++) {
            m_allpasses[k] = Ring(scaled_length(Allpasses[k], rate));
        }
        for (std::size_t k = 0; k < 8; k++) {
            auto l = scaled_length(Lines[k], rate);
            m_lines[k] = Ring(l);
            // A gain per pass that decays 60 dB in T, the low
            // frequencies' at DC and the high frequencies' at Nyquist.
            double gl = std::pow(10.0, -3.0 * static_cast<double>(l) / (TLow * rate));
            double gh = std::pow(10.0, -3.0 * static_cast<double>(l) / (THigh * rate));
            double ak = (gl - gh) / (gl + gh);
            m_a[k] = static_cast<float>(ak);
            m_b[k] = static_cast<float>(gl * (1.0 - ak));
        }
    }

    // One frame: the mono input in, the stereo return out.
    std::pair<float, float> frame(float x) {
        float v = m_predelay.swap(x);
        for (auto &ap : m_allpasses) {
            float old = ap.front();
            float w = v + AllpassGain * old;
            v = old - AllpassGain * w;
            ap.swap(w);
        }
        std::array<float, 8> f;
        for (std::size_t k = 0; k < 8; k++) {
            float yk = m_b[k] * m_lines[k].front() + m_a[k] * m_y[k];
            if (std::abs(yk) < Tiny) {
                yk = 0.0f;
            }
            f[k] = yk;
        }
        m_y = f;
        // The Hadamard matrix of Sylvester's construction, by the fast
        // transform.
        for (std::size_t h = 1; h < 8; h *= 2) {
            for (std::size_t i = 0; i < 8; i += 2 * h) {
                for (std::size_t j = i; j < i + h; j++) {
                    float p = f[j];
                    float q = f[j + h];
                    f[j] = p + q;
                    f[j + h] = p - q;
                }
            }
        }
        constexpr float Norm = 0.35355339059327376220f;
        for (std::size_t k = 0; k < 8; k++) {
            m_lines[k].swap(f[k] * Norm + v);
        }
        // The taps are rows 1 and 2.
        return {ReverbReturn * f[1] * Norm, ReverbReturn * f[2] * Norm};
    }

private:
    Ring m_predelay;
    std::array<Ring, 3> m_allpasses;
    std::array<Ring, 8> m_lines;
    std::array<float, 8> m_a{};
    std::array<float, 8> m_b{};
    std::array<float, 8> m_y{};
};

// Two modulated delay taps in quadrature.
class Chorus {
public:
    explicit Chorus(double rate) : m_rate(rate) {
        constexpr double Depth = 0.0018;
        constexpr double SweepRate = 0.5;
        m_depth = Depth;
        m_delay = std::max(0.012, Depth + 4.0 / rate);
        m_sweep = SweepRate;
        auto length = static_cast<std::size_t>(std::ceil((m_delay + m_depth) * rate)) + 4;
        std::size_t pow2 = 1;
        while (pow2 < length) {
            pow2 *= 2;
        }
        m_line.assign(pow2, 0.0f);
    }

    std::pair<float, float> frame(float x) {
        std::size_t mask = m_line.size() - 1;
        m_line[m_at] = x;
        double seconds = static_cast<double>(m_t) / m_rate;
        double phase = Tau * m_sweep * seconds;
        double left = (m_delay + m_depth * std::sin(phase)) * m_rate;
        double right = (m_delay + m_depth * std::cos(phase)) * m_rate;
        std::pair<float, float> out = {ChorusReturn * read(left), ChorusReturn * read(right)};
        m_at = (m_at + 1) & mask;
        m_t++;
        return out;
    }

private:
    std::vector<float> m_line;
    std::size_t m_at = 0;
    std::uint64_t m_t = 0;
    double m_rate;
    double m_delay;
    double m_depth;
    double m_sweep;

    // The line read delay frames before the newest point, by a
    // Catmull–Rom spline.
    float read(double delay) const {
        std::size_t mask = m_line.size() - 1;
        double whole = std::floor(delay);
        auto t = static_cast<float>(1.0 - (delay - whole));
        auto back = static_cast<std::size_t>(whole) + 1;
        auto at = [&](std::size_t k) {
            return m_line[(m_at + m_line.size() - k) & mask];
        };
        float p0 = at(back + 1);
        float p1 = at(back);
        float p2 = at(back - 1);
        float p3 = at(back >= 2 ? back - 2 : 0);
        float a = -0.5f * p0 + 1.5f * p1 - 1.5f * p2 + 0.5f * p3;
        float b = p0 - 2.5f * p1 + 2.0f * p2 - 0.5f * p3;
        float c = -0.5f * p0 + 0.5f * p2;
        return ((a * t + b) * t + c) * t + p1;
    }
};

// ---------------------------------------------------------------------
// The synthesizer
// ---------------------------------------------------------------------

// The voices that count at once.
constexpr std::size_t Voices = 256;
// The most voices kept, those in a quick release included.
constexpr std::size_t Kept = 2 * Voices;
// The output gain.
constexpr float OutputGain = 0.5f;

class Synth {
public:
    Synth(Fonts fonts, double rate, bool reverb, bool chorus) :
        m_fonts(std::move(fonts)),
        m_rate(rate),
        m_channels(m_fonts),
        m_reverb(rate),
        m_chorus(rate),
        m_reverb_on(reverb),
        m_chorus_on(chorus)
    {
    }

    // One whole message.
    void message(const std::uint8_t *m, std::size_t len) {
        m_actions.clear();
        m_channels.message(m_fonts, m, len, m_actions);
        for (const auto &a : m_actions) {
            act(a);
        }
    }

    // The song's start again: every channel as at first, every voice
    // released.
    void restart() {
        m_actions.clear();
        m_channels.restart(m_fonts, m_actions);
        for (const auto &a : m_actions) {
            act(a);
        }
    }

    // frames frames of interleaved stereo into out, at gain.
    void render(float *out, std::size_t frames, float gain) {
        if (frames == 0) {
            return;
        }
        for (auto &b : m_buses) {
            b.assign(frames, 0.0f);
        }
        double tuning = m_channels.master_tuning();
        auto master = static_cast<float>(m_channels.master) * OutputGain * gain;
        for (auto &voice : m_voices) {
            const auto &ch = m_channels.channels[voice.channel & 15];
            const auto &font = m_fonts[voice.layer]->data();
            std::size_t done = 0;
            while (done < frames && !voice.ended) {
                float *buses[4] = {&m_buses[0][done], &m_buses[1][done], &m_buses[2][done], &m_buses[3][done]};
                done += voice.render(ch, tuning, m_rate, font, m_window, buses, frames - done);
            }
        }
        const auto &l = m_buses[0];
        const auto &r = m_buses[1];
        const auto &c = m_buses[2];
        const auto &v = m_buses[3];
        for (std::size_t k = 0; k < frames; k++) {
            float cl = 0.0f;
            float cr = 0.0f;
            float rl = 0.0f;
            float rr = 0.0f;
            // The effects keep what they are fed: never anything that is
            // no finite number.
            if (m_chorus_on) {
                std::tie(cl, cr) = m_chorus.frame(std::isfinite(c[k]) ? c[k] : 0.0f);
            }
            if (m_reverb_on) {
                std::tie(rl, rr) = m_reverb.frame(std::isfinite(v[k]) ? v[k] : 0.0f);
            }
            out[2 * k] = master * (l[k] + cl + rl);
            out[2 * k + 1] = master * (r[k] + cr + rr);
        }
        sweep();
    }

private:
    Fonts m_fonts;
    double m_rate;
    Channels m_channels;
    std::vector<Voice> m_voices;
    std::uint64_t m_notes = 0;
    Reverb m_reverb;
    Chorus m_chorus;
    bool m_reverb_on;
    bool m_chorus_on;
    std::vector<Action> m_actions;
    std::array<std::vector<float>, 4> m_buses;
    std::vector<float> m_window;

    std::size_t counted() const {
        return static_cast<std::size_t>(std::count_if(m_voices.begin(), m_voices.end(), [](const Voice &v) { return !v.quick.has_value() && !v.ended; }));
    }

    // A note off for a voice its key holds.
    static void note_off(Voice &v, bool sustain) {
        v.key_down = false;
        if (v.sostenuto) {
            return;
        }
        if (sustain) {
            v.sustained = true;
        } else {
            v.release();
        }
    }

    void act(const Action &a) {
        auto channel = a.channel;
        switch (a.kind) {
        case Action::Kind::NoteOn:
            note_on(channel, a.key, a.velocity);
            break;
        case Action::Kind::NoteOff: {
            bool sustain = m_channels.channels[channel].sustain();
            for (auto &v : m_voices) {
                if (v.channel == channel && v.key == a.key && v.key_down) {
                    note_off(v, sustain);
                }
            }
            break;
        }
        case Action::Kind::SustainUp:
            for (auto &v : m_voices) {
                if (v.channel == channel && v.sustained && !v.key_down) {
                    v.sustained = false;
                    if (!v.sostenuto) {
                        v.release();
                    }
                }
            }
            break;
        case Action::Kind::SostenutoDown:
            for (auto &v : m_voices) {
                if (v.channel == channel && v.key_down) {
                    v.sostenuto = true;
                }
            }
            break;
        case Action::Kind::SostenutoUp: {
            bool sustain = m_channels.channels[channel].sustain();
            for (auto &v : m_voices) {
                if (v.channel == channel && v.sostenuto) {
                    v.sostenuto = false;
                    if (!v.key_down && !v.released) {
                        if (sustain) {
                            v.sustained = true;
                        } else {
                            v.release();
                        }
                    }
                }
            }
            break;
        }
        case Action::Kind::AllSoundOff:
            for (auto &v : m_voices) {
                if (v.channel == channel) {
                    v.quick_release(m_rate);
                }
            }
            break;
        case Action::Kind::AllNotesOff: {
            bool sustain = m_channels.channels[channel].sustain();
            for (auto &v : m_voices) {
                if (v.channel == channel && v.key_down) {
                    note_off(v, sustain);
                }
            }
            break;
        }
        case Action::Kind::Reset:
            for (auto &v : m_voices) {
                v.sostenuto = false;
                v.release();
            }
            break;
        }
    }

    // A note on: the key's held voices released, then a voice for each
    // zone pair of the channel's preset that holds the key and velocity.
    void note_on(std::uint8_t channel, std::uint8_t key, std::uint8_t velocity) {
        const auto &ch = m_channels.channels[channel];
        bool sustain = ch.sustain();
        for (auto &v : m_voices) {
            if (v.channel == channel && v.key == key && v.key_down) {
                note_off(v, sustain);
            }
        }
        if (!ch.preset.has_value()) {
            return;
        }
        auto at = *ch.preset;
        auto note = ++m_notes;
        const auto &font = m_fonts[at.layer]->data();
        const auto &preset = font.presets[at.index];
        const Zone *preset_global = font.preset_global(preset);
        std::size_t made = 0;
        for (auto pz = preset.zones_start; pz < preset.zones_end; pz++) {
            const auto &pzone = font.preset_zones[pz];
            if (!pzone.holds(key, velocity) || !pzone.target.has_value()) {
                continue;
            }
            const auto &instrument = font.instruments[*pzone.target];
            const Zone *instrument_global = font.instrument_global(instrument);
            for (auto iz = instrument.zones_start; iz < instrument.zones_end; iz++) {
                if (made >= Voices) {
                    return;
                }
                const auto &izone = font.instrument_zones[iz];
                if (!izone.holds(key, velocity) || !izone.target.has_value()) {
                    continue;
                }
                Start s{&font, at.layer, at.index, preset_global, &pzone, instrument_global, &izone, *izone.target, channel, key, velocity, note, m_rate, OutputGain};
                auto mods = assemble(font, preset_global, pzone, instrument_global, izone);
                auto voice = Voice::start(s, ch, std::move(mods));
                if (!voice.has_value()) {
                    continue;
                }
                // Its first boundary, at the frame it starts.
                voice->boundary(ch, m_channels.master_tuning(), m_rate);
                made++;
                begin(std::move(*voice));
            }
        }
    }

    // A new voice: its exclusive class's others ended, a voice
    // stolen if 256 count, and it starts.
    void begin(Voice voice) {
        if (voice.exclusive != 0) {
            for (auto &v : m_voices) {
                if (v.channel == voice.channel && v.layer == voice.layer && v.preset == voice.preset && v.exclusive == voice.exclusive && v.note != voice.note) {
                    v.quick_release(m_rate);
                }
            }
        }
        if (counted() >= Voices) {
            // Released, then held by a pedal alone, then held by a key;
            // the quietest, then the oldest; never this note's.
            auto group = [](const Voice &v) {
                return v.released ? 0 : (!v.key_down ? 1 : 2);
            };
            Voice *victim = nullptr;
            for (auto &v : m_voices) {
                if (v.quick.has_value() || v.ended || v.note == voice.note) {
                    continue;
                }
                if (victim == nullptr || std::make_tuple(group(v), v.level, v.note) < std::make_tuple(group(*victim), victim->level, victim->note)) {
                    victim = &v;
                }
            }
            if (victim != nullptr) {
                victim->quick_release(m_rate);
            }
        }
        if (m_voices.size() >= Kept) {
            // Room among the quick releases: the oldest goes at once.
            auto found = std::find_if(m_voices.begin(), m_voices.end(), [](const Voice &v) { return v.quick.has_value(); });
            if (found == m_voices.end()) {
                return;
            }
            m_voices.erase(found);
        }
        m_voices.push_back(std::move(voice));
    }

    // The voices gone; those left in the order their notes came.
    void sweep() {
        m_voices.erase(std::remove_if(m_voices.begin(), m_voices.end(), [](const Voice &v) { return v.ended; }), m_voices.end());
    }
};

// ---------------------------------------------------------------------
// Standard MIDI Files
// ---------------------------------------------------------------------

// Times are kept exactly, never accumulated in floating point: a moment
// is units over the song's denominator, in seconds. Under a
// quarter-note division a tick is the tempo's microseconds over
// division × 1,000,000; under SMPTE, den over num.
struct Song {
    // Every event's message, back to back.
    std::vector<std::uint8_t> bytes;
    struct Event {
        std::uint64_t units;
        std::uint32_t offset;
        std::uint32_t length;
    };
    std::vector<Event> events;
    std::uint64_t end_units = 0;
    std::uint64_t denominator = 1;

    double seconds() const {
        return static_cast<double>(end_units) / static_cast<double>(denominator);
    }

    // The frame of a moment at rate: rounded up for a message, so that it
    // never sounds before its moment, and down for the song's end, where
    // the frames of its ticks, each rounded down, run out.
    std::uint64_t frame(std::uint64_t units, std::uint64_t rate, bool up = true) const {
        // units × rate may not fit in 64 bits; the remainder's product
        // does, since the denominator is under 2^37 and rate under 2^19.
        std::uint64_t q = units / denominator;
        std::uint64_t r = units % denominator;
        if (q > std::numeric_limits<std::uint64_t>::max() / rate / 2) {
            return std::numeric_limits<std::uint64_t>::max() / 2;
        }
        return q * rate + (r * rate + (up ? denominator - 1 : 0)) / denominator;
    }
};

// A variable-length quantity; none if it has five bytes or more, or runs
// past end.
std::optional<std::uint32_t> vlq(const std::uint8_t *&p, const std::uint8_t *end)
{
    std::uint32_t value = 0;
    for (int i = 0; i < 4; i++) {
        if (p >= end) {
            return std::nullopt;
        }
        std::uint8_t b = *p++;
        value = (value << 7) | (b & 0x7f);
        if ((b & 0x80) == 0) {
            return value;
        }
    }
    return std::nullopt;
}

struct RawEvent {
    std::uint64_t tick;
    // A tempo in microseconds a quarter note, or 0 for a message.
    std::uint32_t tempo;
    std::uint32_t offset;
    std::uint32_t length;
    std::uint32_t track;
};

// A message's note: whether it is a note on, and its channel × 128 + key.
std::optional<std::pair<bool, std::size_t>> note_of(const std::uint8_t *m, std::uint32_t length)
{
    if (length != 3) {
        return std::nullopt;
    }
    unsigned kind = m[0] >> 4;
    std::size_t key = (m[0] & 15) * 128 + m[1];
    if (kind == 0x9) {
        return std::make_pair(m[2] != 0, key);
    } else if (kind == 0x8) {
        return std::make_pair(false, key);
    }
    return std::nullopt;
}

// One tick's events, raw[begin, end), are in track
// order, but a note off ending a note its track struck before this tick
// goes before the first note on of the same channel and key that another
// track strikes in it, which would otherwise be cut as it starts.
void hand_over(std::vector<RawEvent> &raw, std::size_t begin, std::size_t end, const std::vector<std::uint8_t> &bytes)
{
    std::vector<std::size_t> msgs;
    for (std::size_t i = begin; i < end; i++) {
        if (raw[i].tempo == 0) {
            msgs.push_back(i);
        }
    }
    if (msgs.size() < 2 || std::all_of(msgs.begin(), msgs.end(), [&](std::size_t i) { return raw[i].track == raw[msgs[0]].track; })) {
        return;
    }
    std::vector<std::size_t> first(16 * 128, SIZE_MAX);
    std::set<std::pair<std::uint32_t, std::size_t>> struck;
    std::vector<std::pair<std::size_t, std::size_t>> before;
    for (std::size_t k = 0; k < msgs.size(); k++) {
        const auto &e = raw[msgs[k]];
        auto note = note_of(&bytes[e.offset], e.length);
        if (!note.has_value()) {
            continue;
        }
        auto [on, key] = *note;
        if (on) {
            if (first[key] == SIZE_MAX) {
                first[key] = k;
            }
            struck.insert({e.track, key});
        } else if (first[key] != SIZE_MAX && raw[msgs[first[key]]].track != e.track && struck.count({e.track, key}) == 0) {
            before.push_back({first[key], k});
        }
    }
    if (before.empty()) {
        return;
    }
    std::sort(before.begin(), before.end());
    std::set<std::size_t> moved;
    for (const auto &b : before) {
        moved.insert(b.second);
    }
    std::vector<RawEvent> order;
    auto b = before.begin();
    for (std::size_t k = 0; k < msgs.size(); k++) {
        while (b != before.end() && b->first == k) {
            order.push_back(raw[msgs[b->second]]);
            ++b;
        }
        if (moved.count(k) == 0) {
            order.push_back(raw[msgs[k]]);
        }
    }
    for (std::size_t k = 0; k < msgs.size(); k++) {
        raw[msgs[k]] = order[k];
    }
}

// EMIDI's track designation. In a file with a
// controller 110 anywhere, a track with a 110 plays only if one includes
// General MIDI (0) or every device (127), and a 111 of 0 excludes it; a
// 111 of 127 is ignored.
void designate(std::vector<RawEvent> &raw, const std::vector<std::uint8_t> &bytes)
{
    struct Designation {
        bool has_include = false;
        bool included = false;
        bool excluded = false;
    };
    std::map<std::uint32_t, Designation> tracks;
    bool emidi = false;
    for (const auto &e : raw) {
        if (e.tempo != 0 || e.length != 3) {
            continue;
        }
        const std::uint8_t *m = &bytes[e.offset];
        if ((m[0] >> 4) != 0xb) {
            continue;
        }
        if (m[1] == 110) {
            emidi = true;
            auto &d = tracks[e.track];
            d.has_include = true;
            d.included = d.included || m[2] == 0 || m[2] == 127;
        } else if (m[1] == 111 && m[2] == 0) {
            tracks[e.track].excluded = true;
        }
    }
    if (!emidi) {
        return;
    }
    raw.erase(std::remove_if(raw.begin(), raw.end(), [&](const RawEvent &e) {
        auto found = tracks.find(e.track);
        if (found == tracks.end() || e.tempo != 0) {
            return false;
        }
        const auto &d = found->second;
        return (d.has_include && !d.included) || d.excluded;
    }), raw.end());
}

// One track's events, appended to events at ticks from base; returns the
// track's end tick.
std::uint64_t read_track(const std::uint8_t *p, const std::uint8_t *end, std::uint64_t base, std::uint32_t track, std::vector<RawEvent> &events, std::vector<std::uint8_t> &bytes)
{
    std::uint64_t tick = base;
    std::uint8_t running = 0;
    std::vector<std::uint8_t> pending_sysex;
    bool in_sysex = false;

    auto add = [&](const std::uint8_t *m, std::size_t n) {
        events.push_back({tick, 0, static_cast<std::uint32_t>(bytes.size()), static_cast<std::uint32_t>(n), track});
        bytes.insert(bytes.end(), m, m + n);
    };

    while (p < end) {
        auto delta = vlq(p, end);
        if (!delta.has_value()) {
            break;
        }
        tick += *delta;
        if (p >= end) {
            break;
        }
        std::uint8_t status = *p;
        if (status == 0xff) {
            p++;
            if (p >= end) {
                break;
            }
            std::uint8_t type = *p++;
            auto len = vlq(p, end);
            if (!len.has_value() || *len > static_cast<std::size_t>(end - p)) {
                break;
            }
            const std::uint8_t *data = p;
            p += *len;
            if (type == 0x2f) {
                return tick;
            } else if (type == 0x51 && *len >= 3) {
                std::uint32_t tempo = (data[0] << 16) | (data[1] << 8) | data[2];
                // Tempo 0 is ignored.
                if (tempo != 0) {
                    events.push_back({tick, tempo, 0, 0, track});
                }
            }
        } else if (status == 0xf0 || status == 0xf7) {
            p++;
            auto len = vlq(p, end);
            if (!len.has_value() || *len > static_cast<std::size_t>(end - p)) {
                break;
            }
            const std::uint8_t *data = p;
            p += *len;
            // F0 begins a message, which may continue in F7 packets;
            // an F7 otherwise is an escape, ignored.
            if (status == 0xf0) {
                pending_sysex.assign(1, 0xf0);
                in_sysex = true;
            } else if (!in_sysex) {
                continue;
            }
            pending_sysex.insert(pending_sysex.end(), data, data + *len);
            if (!pending_sysex.empty() && pending_sysex.back() == 0xf7) {
                add(pending_sysex.data(), pending_sysex.size());
                in_sysex = false;
            }
        } else if (status >= 0xf1) {
            // Other system bytes are skipped, one byte.
            p++;
        } else {
            if (status >= 0x80) {
                running = status;
                p++;
            } else if (running == 0) {
                // A data byte with no status yet is skipped.
                p++;
                continue;
            }
            std::size_t count = (running >> 4) == 0xc || (running >> 4) == 0xd ? 1 : 2;
            if (static_cast<std::size_t>(end - p) < count) {
                break;
            }
            // A data byte with bit 7 set is taken as data, its low
            // seven bits.
            std::uint8_t m[3] = {running, static_cast<std::uint8_t>(p[0] & 0x7f), count == 2 ? static_cast<std::uint8_t>(p[1] & 0x7f) : std::uint8_t(0)};
            p += count;
            add(m, 1 + count);
        }
    }
    // A track without end of track ends at its last event.
    return tick;
}

Song read_song(const std::vector<std::uint8_t> &file)
{
    const std::uint8_t *data = file.data();
    std::size_t size = file.size();
    std::size_t start = 0;

    // The SMF at offset 0, inside a RIFF RMID, or within the first
    // 4,096 bytes.
    if (size >= 12 && std::memcmp(data, "RIFF", 4) == 0 && std::memcmp(data + 8, "RMID", 4) == 0) {
        std::uint64_t at = 12;
        bool found = false;
        while (at + 8 <= size) {
            std::uint64_t len = le32(data + at + 4);
            if (std::memcmp(data + at, "data", 4) == 0) {
                start = static_cast<std::size_t>(at + 8);
                size = static_cast<std::size_t>(std::min<std::uint64_t>(size, at + 8 + len));
                found = true;
                break;
            }
            at += 8 + len + (len & 1);
        }
        if (!found) {
            throw Error("RMID file without a data chunk");
        }
    } else if (!(size >= 4 && std::memcmp(data, "MThd", 4) == 0)) {
        bool found = false;
        for (std::size_t at = 0; at + 4 <= std::min<std::size_t>(size, 4096); at++) {
            if (std::memcmp(data + at, "MThd", 4) == 0) {
                start = at;
                found = true;
                break;
            }
        }
        if (!found) {
            throw Error("not a MIDI file");
        }
    }

    data += start;
    size -= start;
    if (size < 14 || std::memcmp(data, "MThd", 4) != 0) {
        throw Error("not a MIDI file");
    }
    std::uint32_t header_len = be32(data + 4);
    std::uint16_t format = be16(data + 8);
    std::uint16_t division = be16(data + 12);
    if (header_len < 6 || format > 2 || division == 0) {
        throw Error("invalid MIDI header");
    }

    // A tick's length, by pulses a quarter note or SMPTE.
    std::optional<std::uint64_t> smpte_tick;
    Song song;
    if ((division & 0x8000) != 0) {
        int fps = -static_cast<std::int8_t>(division >> 8);
        int per_frame = division & 0xff;
        if (fps <= 0 || per_frame == 0) {
            throw Error("invalid MIDI SMPTE division");
        }
        // 29 is 30,000 ÷ 1,001 frames a second.
        if (fps == 29) {
            song.denominator = 30000 * static_cast<std::uint64_t>(per_frame);
            smpte_tick = 1001;
        } else {
            song.denominator = static_cast<std::uint64_t>(fps) * static_cast<std::uint64_t>(per_frame);
            smpte_tick = 1;
        }
    } else {
        song.denominator = static_cast<std::uint64_t>(division) * 1000000;
    }

    std::vector<RawEvent> raw;
    std::uint64_t end_tick = 0;
    std::uint64_t base = 0;
    // Format 2: the tick each track starts at.
    std::vector<std::uint64_t> starts;
    // GM System Off, a reset to the state a song starts in.
    static constexpr std::uint8_t Reset[] = {0xf0, 0x7e, 0x7f, 0x09, 0x02, 0xf7};
    std::uint32_t tracks = 0;
    std::uint64_t at = 8 + static_cast<std::uint64_t>(header_len);
    while (at + 8 <= size) {
        std::uint64_t len = be32(data + at + 4);
        std::uint64_t body = at + 8;
        std::uint64_t body_end = std::min<std::uint64_t>(body + len, size);
        if (std::memcmp(data + at, "MTrk", 4) == 0) {
            // Format 2: each track is its own song, so
            // they play one after another, each from a system reset.
            if (format == 2) {
                starts.push_back(base);
                if (tracks > 0) {
                    raw.push_back({base, 0, static_cast<std::uint32_t>(song.bytes.size()), sizeof Reset, tracks});
                    song.bytes.insert(song.bytes.end(), std::begin(Reset), std::end(Reset));
                }
            }
            auto track_end = read_track(data + body, data + body_end, base, tracks++, raw, song.bytes);
            end_tick = std::max(end_tick, track_end);
            if (format == 2) {
                base = track_end;
            }
        }
        at = body + len;
    }

    if (song.bytes.empty()) {
        throw Error("empty MIDI file");
    }
    if (song.bytes.size() > 0xffffffffu) {
        throw Error("MIDI file too large");
    }

    designate(raw, song.bytes);
    std::stable_sort(raw.begin(), raw.end(), [](const RawEvent &a, const RawEvent &b) { return a.tick < b.tick; });
    for (std::size_t i = 0; i < raw.size();) {
        std::size_t j = i;
        while (j < raw.size() && raw[j].tick == raw[i].tick) {
            j++;
        }
        hand_over(raw, i, j, song.bytes);
        i = j;
    }

    std::uint64_t units = 0;
    std::uint64_t last = 0;
    const std::uint64_t default_per_tick = smpte_tick.value_or(500000);
    std::uint64_t per_tick = default_per_tick;
    auto advance = [&](std::uint64_t tick) {
        units = saturating_add(units, saturating_mul(tick - last, per_tick));
        last = tick;
    };
    // Format 2's tracks, in order, each starting at the default tempo. Each
    // track's events sort after the earlier tracks', so their track numbers
    // only rise.
    std::size_t next_start = 1;
    auto start_tracks_to = [&](std::size_t track) {
        for (; next_start < starts.size() && next_start <= track; next_start++) {
            advance(starts[next_start]);
            per_tick = default_per_tick;
        }
    };
    for (const auto &e : raw) {
        start_tracks_to(e.track);
        advance(e.tick);
        if (e.tempo != 0) {
            if (!smpte_tick.has_value()) {
                per_tick = e.tempo;
            }
        } else {
            song.events.push_back({units, e.offset, e.length});
        }
    }
    start_tracks_to(starts.size());
    song.end_units = saturating_add(units, saturating_mul(end_tick - std::min(end_tick, last), per_tick));
    return song;
}

// The ring-out: at most three seconds, the last half second fading; over
// once 50 ms of output has been under -60 dBFS.
constexpr double RingOutSeconds = 3.0;
constexpr double RingOutFade = 0.5;
constexpr float Silent = 0.001f;
constexpr double SilentSeconds = 0.05;

constexpr std::size_t MinEventsPerCall = 1024;

// The shortest pass of a song played more than once.
constexpr double MinPassSeconds = 0.05;
constexpr std::size_t EventsPerFrame = 1;

}

// ---------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------

SoundFont::SoundFont(std::unique_ptr<Data> data) : m_data(std::move(data))
{
}

SoundFont::~SoundFont() = default;

std::shared_ptr<const SoundFont> SoundFont::load(const std::string &path, const VorbisDecoder &decoder)
{
    try {
        FileSource src(path);
        return std::make_shared<const SoundFont>(read_font(src, decoder));
    } catch (const std::bad_alloc &) {
        throw Error("out of memory reading " + path);
    } catch (const std::length_error &) {
        throw Error("out of memory reading " + path);
    }
}

std::shared_ptr<const SoundFont> SoundFont::from_memory(const std::vector<std::uint8_t> &bytes, const VorbisDecoder &decoder)
{
    return from_memory(bytes.data(), bytes.size(), decoder);
}

std::shared_ptr<const SoundFont> SoundFont::from_memory(const std::uint8_t *data, std::size_t size, const VorbisDecoder &decoder)
{
    try {
        MemorySource src(data, size);
        return std::make_shared<const SoundFont>(read_font(src, decoder));
    } catch (const std::bad_alloc &) {
        throw Error("out of memory reading SoundFont");
    } catch (const std::length_error &) {
        throw Error("out of memory reading SoundFont");
    }
}

const std::string &SoundFont::name() const
{
    return m_data->name;
}

struct Player::Impl {
    enum class State {
        Playing,
        RingingOut,
        Finished,
    };

    Song song;
    Settings settings;
    Synth synth;
    std::vector<std::uint64_t> event_frames;
    std::uint64_t end_frame;
    std::size_t next = 0;
    std::uint64_t pos = 0;
    std::uint32_t plays_done = 0;
    State state = State::Playing;
    std::uint64_t rung = 0;
    // The frame of the song the ring-out began at.
    std::uint64_t ring_from = 0;
    std::uint64_t quiet = 0;
    std::uint64_t ring_frames;
    std::uint64_t fade_from;
    std::uint64_t silent_frames;

    Impl(Fonts fonts, Song song_, const Settings &settings_) :
        song(std::move(song_)),
        settings(settings_),
        synth(std::move(fonts), settings.sample_rate, settings.reverb, settings.chorus)
    {
        double rate = settings.sample_rate;
        for (const auto &e : song.events) {
            event_frames.push_back(song.frame(e.units, settings.sample_rate));
        }
        // The end may come a frame before the events of the song's last
        // moment, which round up: they are sent as the ring-out begins, or
        // before the next pass.
        end_frame = std::max<std::uint64_t>(1, song.frame(song.end_units, settings.sample_rate, false));
        // A pass that another follows lasts a moment at least, so that a
        // song of no length played over and over doesn't start again (its
        // channels reset, its notes struck) every frame.
        if (settings.plays != 1) {
            end_frame = std::max(end_frame, static_cast<std::uint64_t>(std::llround(MinPassSeconds * rate)));
        }
        ring_frames = static_cast<std::uint64_t>(std::llround(RingOutSeconds * rate));
        fade_from = static_cast<std::uint64_t>(std::llround((RingOutSeconds - RingOutFade) * rate));
        silent_frames = std::max<std::uint64_t>(1, static_cast<std::uint64_t>(std::llround(SilentSeconds * rate)));
    }

    // How many of the frames keep the output going: all of them, unless
    // the quiet count reaches enough, then those up to it.
    std::size_t count_quiet(const float *out, std::size_t frames, std::uint64_t enough) {
        for (std::size_t i = 0; i < frames; i++) {
            if (std::abs(out[2 * i]) < Silent && std::abs(out[2 * i + 1]) < Silent) {
                quiet++;
            } else {
                quiet = 0;
            }
            if (quiet >= enough) {
                return i + 1;
            }
        }
        return frames;
    }

    std::size_t render(float *out, std::size_t frames) {
        std::size_t done = 0;
        // The most events one call acts on, far more than any song sends in
        // the time, so that a flood of them (a hostile file) is spread over
        // calls, a little late, rather than stalling one.
        std::size_t allowed = std::max<std::size_t>(MinEventsPerCall, frames * EventsPerFrame);
        while (done < frames && state != State::Finished) {
            if (state == State::Playing) {
                while (allowed > 0 && next < event_frames.size() && event_frames[next] <= pos) {
                    const auto &e = song.events[next];
                    synth.message(&song.bytes[e.offset], e.length);
                    next++;
                    allowed--;
                }
                bool last = settings.plays != 0 && plays_done + 1 >= settings.plays;
                // A pass another follows ends once its last events are sent;
                // the last pass ends at the song's end, the ring-out sending
                // any events still to come.
                if (pos >= end_frame && (last || next == event_frames.size())) {
                    plays_done++;
                    if (!last) {
                        synth.restart();
                        next = 0;
                        pos = 0;
                    } else if (settings.ring_out && quiet < silent_frames) {
                        state = State::RingingOut;
                        rung = 0;
                        ring_from = pos;
                    } else {
                        state = State::Finished;
                    }
                    continue;
                }
                std::uint64_t until = next < event_frames.size() ? std::max(event_frames[next], pos + 1) : end_frame;
                // The last pass stops at the song's end, whatever is still to
                // be sent.
                if (last && pos < end_frame) {
                    until = std::min(until, end_frame);
                }
                if (allowed == 0) {
                    // The events left wait for the next call; the sound goes
                    // on to the pass's end, and past it only while they wait.
                    until = pos < end_frame ? end_frame : std::numeric_limits<std::uint64_t>::max();
                }
                auto n = static_cast<std::size_t>(std::min<std::uint64_t>(frames - done, until - pos));
                synth.render(out + 2 * done, n, settings.gain);
                count_quiet(out + 2 * done, n, std::numeric_limits<std::uint64_t>::max());
                pos += n;
                done += n;
            } else {
                std::uint64_t now = ring_from + rung;
                while (allowed > 0 && next < event_frames.size() && event_frames[next] <= now) {
                    const auto &e = song.events[next];
                    synth.message(&song.bytes[e.offset], e.length);
                    next++;
                    allowed--;
                }
                auto n = static_cast<std::size_t>(std::min<std::uint64_t>(frames - done, ring_frames - rung));
                if (n == 0) {
                    state = State::Finished;
                    break;
                }
                if (allowed > 0 && next < event_frames.size()) {
                    n = static_cast<std::size_t>(std::min<std::uint64_t>(n, event_frames[next] - now));
                }
                float *o = out + 2 * done;
                synth.render(o, n, settings.gain);
                // The last half second fades in a straight line to silence.
                if (rung + n > fade_from && ring_frames > fade_from) {
                    auto length = static_cast<float>(ring_frames - fade_from);
                    for (std::size_t i = 0; i < n; i++) {
                        float g = std::min(1.0f, static_cast<float>(ring_frames - (rung + i)) / length);
                        o[2 * i] *= g;
                        o[2 * i + 1] *= g;
                    }
                }
                auto kept = count_quiet(o, n, silent_frames);
                rung += kept;
                done += kept;
                if (quiet >= silent_frames || rung >= ring_frames) {
                    state = State::Finished;
                }
            }
        }
        return done;
    }

    void rewind() {
        synth.restart();
        next = 0;
        pos = 0;
        plays_done = 0;
        rung = 0;
        state = State::Playing;
    }
};

Player::Player(std::vector<std::shared_ptr<const SoundFont>> fonts, const std::vector<std::uint8_t> &midi, const Settings &settings)
{
    fonts.erase(std::remove(fonts.begin(), fonts.end(), nullptr), fonts.end());
    if (fonts.empty()) {
        throw Error("no SoundFonts given");
    }
    if (fonts.size() > 0xffff) {
        throw Error("too many SoundFonts");
    }
    if (settings.sample_rate < 8000 || settings.sample_rate > 384000) {
        throw Error("unsupported sample rate");
    }
    if (!std::isfinite(settings.gain) || settings.gain < 0) {
        throw Error("invalid gain");
    }
    try {
        m_impl = std::make_unique<Impl>(std::move(fonts), read_song(midi), settings);
    } catch (const std::bad_alloc &) {
        throw Error("out of memory reading MIDI file");
    } catch (const std::length_error &) {
        throw Error("out of memory reading MIDI file");
    }
}

Player::~Player() = default;
Player::Player(Player &&) noexcept = default;
Player &Player::operator=(Player &&) noexcept = default;

std::size_t Player::render(float *out, std::size_t frames)
{
    return m_impl->render(out, frames);
}

void Player::rewind()
{
    m_impl->rewind();
}

bool Player::finished() const
{
    return m_impl->state == Impl::State::Finished;
}

double Player::duration() const
{
    return m_impl->song.seconds();
}

std::uint32_t Player::sample_rate() const
{
    return m_impl->settings.sample_rate;
}

std::vector<std::string> default_soundfont_paths()
{
    // FluidSynth's DEFAULT_SOUNDFONT (cmake_admin/DefaultDirs.cmake) is
    // C:\ProgramData\soundfonts\default.sf2 on Windows and
    // ${prefix}/share/soundfonts/default.sf2 elsewhere, macOS included.
    // The prefix depends on who built it, so try the usual ones; Debian
    // and its derivatives build with /usr/share/sounds/sf2/default-GM.sf2.
#ifdef _WIN32
    std::vector<std::string> paths;
    const char *program_data = std::getenv("ProgramData");
    if (program_data != nullptr && program_data[0] != 0) {
        paths.push_back(std::string(program_data) + "\\soundfonts\\default.sf2");
    }
    std::string fixed = "C:\\ProgramData\\soundfonts\\default.sf2";
    if (paths.empty() || paths[0] != fixed) {
        paths.push_back(fixed);
    }
    return paths;
#elif defined(__APPLE__)
    return {
        "/opt/homebrew/share/soundfonts/default.sf2",
        "/usr/local/share/soundfonts/default.sf2",
        "/opt/local/share/soundfonts/default.sf2",
    };
#else
    return {
        "/usr/share/soundfonts/default.sf2",
        "/usr/local/share/soundfonts/default.sf2",
        "/usr/share/sounds/sf2/default-GM.sf2",
    };
#endif
}

std::optional<std::string> default_soundfont()
{
    for (const auto &path : default_soundfont_paths()) {
        std::ifstream f(path, std::ios::binary);
        if (f) {
            return path;
        }
    }
    return std::nullopt;
}

}
