// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "layout.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace deckglide::osk {

struct Pt {
    double x = 0.0;
    double y = 0.0;
};

inline uint16_t ascii_letter_to_keycode(char c) {
    static constexpr uint16_t kMap[26] = {
        KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I, KEY_J,
        KEY_K, KEY_L, KEY_M, KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R, KEY_S, KEY_T,
        KEY_U, KEY_V, KEY_W, KEY_X, KEY_Y, KEY_Z
    };
    if (c >= 'a' && c <= 'z') return kMap[c - 'a'];
    if (c >= 'A' && c <= 'Z') return kMap[c - 'A'];
    return 0;
}

// Packed, zero-RssAnon mmap-able dictionary format ("DGWD" v1).
// Entries are sorted lexicographically with 26-bucket prefix offsets for O(log N) lookup
// and prefix completion, while preserving 16-bit frequency ranks and 26-bit letter masks.
struct alignas(8) DictHeader {
    static constexpr uint32_t kMagic   = 0x44574744u; // "DGWD"
    static constexpr uint32_t kVersion = 1u;

    uint32_t magic = kMagic;
    uint32_t version = kVersion;
    uint32_t word_count = 0;
    uint32_t str_bytes = 0;
    uint32_t alpha_offsets[27]{};
    uint32_t reserved = 0;
};
static_assert(sizeof(DictHeader) == 128, "DictHeader must remain 128-byte aligned");

struct DictEntry {
    uint32_t str_off   = 0;
    uint16_t freq_rank = 0;
    uint8_t  len       = 0;
    uint8_t  last_char = 0;
    uint32_t char_mask = 0;
};
static_assert(sizeof(DictEntry) == 12, "DictEntry must remain 12 bytes");

inline uint32_t compute_char_mask(std::string_view w) {
    uint32_t m = 0;
    for (char ch : w) {
        if (ch >= 'a' && ch <= 'z') m |= (1u << (ch - 'a'));
    }
    return m;
}

inline bool sanitize_dict_word(std::string& w) {
    size_t start = 0;
    while (start < w.size() && std::isspace(static_cast<unsigned char>(w[start]))) ++start;
    if (start > 0) w.erase(0, start);
    while (!w.empty() && std::isspace(static_cast<unsigned char>(w.back()))) w.pop_back();
    if (w.empty() || w[0] == '#' || w.size() < 2 || w.size() > 24) return false;
    for (char& ch : w) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
        if (ch < 'a' || ch > 'z') return false;
    }
    return true;
}

class GlideEngine {
public:
    static constexpr int kSamples = 20;

    GlideEngine() = default;
    ~GlideEngine() { unmap_dict(); }
    GlideEngine(const GlideEngine&) = delete;
    GlideEngine& operator=(const GlideEngine&) = delete;
    GlideEngine(GlideEngine&&) = delete;
    GlideEngine& operator=(GlideEngine&&) = delete;

    // Compiles a frequency-ordered word list into a DGWD binary image in memory.
    static bool compile_words_blob(const std::vector<std::string>& raw_list, std::vector<uint8_t>& out_blob) {
        struct RawWord {
            std::string word;
            uint32_t orig_idx;
        };
        std::vector<RawWord> cleaned;
        cleaned.reserve(raw_list.size());
        uint32_t rank_counter = 0;
        for (std::string w : raw_list) {
            if (!sanitize_dict_word(w)) continue;
            cleaned.push_back({std::move(w), rank_counter++});
        }

        // Sort lexicographically; keep lowest orig_idx on duplicates
        std::sort(cleaned.begin(), cleaned.end(), [](const RawWord& a, const RawWord& b) {
            if (a.word != b.word) return a.word < b.word;
            return a.orig_idx < b.orig_idx;
        });
        cleaned.erase(std::unique(cleaned.begin(), cleaned.end(), [](const RawWord& a, const RawWord& b) {
            return a.word == b.word;
        }), cleaned.end());

        // Re-compact frequency ranks [0 .. unique_count-1] so ranks remain dense
        std::vector<uint32_t> order(cleaned.size());
        for (size_t i = 0; i < cleaned.size(); ++i) order[i] = static_cast<uint32_t>(i);
        std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
            return cleaned[a].orig_idx < cleaned[b].orig_idx;
        });
        std::vector<uint16_t> dense_rank(cleaned.size(), 0);
        for (size_t r = 0; r < order.size(); ++r) {
            dense_rank[order[r]] = static_cast<uint16_t>(std::min<size_t>(r, 65534));
        }

        DictHeader hdr{};
        hdr.word_count = static_cast<uint32_t>(cleaned.size());

        std::vector<DictEntry> entries(cleaned.size());
        std::string str_arena;
        str_arena.reserve(cleaned.size() * 7);

        uint32_t cur_alpha = 0;
        hdr.alpha_offsets[0] = 0;
        for (size_t i = 0; i < cleaned.size(); ++i) {
            const std::string& w = cleaned[i].word;
            const uint32_t c0 = static_cast<uint32_t>(w.front() - 'a');
            while (cur_alpha < c0) {
                hdr.alpha_offsets[++cur_alpha] = static_cast<uint32_t>(i);
            }
            DictEntry& e = entries[i];
            e.str_off   = static_cast<uint32_t>(str_arena.size());
            e.freq_rank = dense_rank[i];
            e.len       = static_cast<uint8_t>(w.size());
            e.last_char = static_cast<uint8_t>(w.back() - 'a');
            e.char_mask = compute_char_mask(w);
            str_arena.append(w);
        }
        while (cur_alpha < 26) {
            hdr.alpha_offsets[++cur_alpha] = hdr.word_count;
        }
        hdr.str_bytes = static_cast<uint32_t>(str_arena.size());

        const size_t entries_bytes = entries.size() * sizeof(DictEntry);
        out_blob.resize(sizeof(DictHeader) + entries_bytes + str_arena.size());
        std::memcpy(out_blob.data(), &hdr, sizeof(DictHeader));
        if (entries_bytes > 0) {
            std::memcpy(out_blob.data() + sizeof(DictHeader), entries.data(), entries_bytes);
        }
        if (!str_arena.empty()) {
            std::memcpy(out_blob.data() + sizeof(DictHeader) + entries_bytes,
                        str_arena.data(), str_arena.size());
        }
        return true;
    }

    static bool compile_dictionary_file(const std::filesystem::path& txt_path,
                                        const std::filesystem::path& bin_path) {
        std::ifstream in(txt_path);
        if (!in) return false;
        std::vector<std::string> raw;
        raw.reserve(10240);
        std::string line;
        while (std::getline(in, line)) raw.push_back(std::move(line));

        std::vector<uint8_t> blob;
        if (!compile_words_blob(raw, blob)) return false;

        std::error_code ec;
        if (!bin_path.parent_path().empty()) {
            std::filesystem::create_directories(bin_path.parent_path(), ec);
        }
        const auto tmp_path = bin_path.string() + ".tmp." + std::to_string(::getpid());
        {
            std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
            if (!out) return false;
            out.write(reinterpret_cast<const char*>(blob.data()),
                      static_cast<std::streamsize>(blob.size()));
            if (!out.good()) {
                std::filesystem::remove(tmp_path, ec);
                return false;
            }
        }
        std::filesystem::rename(tmp_path, bin_path, ec);
        if (ec) {
            std::filesystem::remove(tmp_path, ec);
            return false;
        }
        return true;
    }

    void load_words(const std::vector<std::string>& list) {
        unmap_dict();
        user_words_.clear();
        compile_words_blob(list, owned_blob_);
        bind_blob(owned_blob_.data(), owned_blob_.size());
    }

    bool mmap_dictionary_file(const std::filesystem::path& bin_path) {
        int fd = ::open(bin_path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) return false;
        struct stat st{};
        if (::fstat(fd, &st) < 0 || st.st_size < static_cast<off_t>(sizeof(DictHeader))) {
            ::close(fd);
            return false;
        }
        const size_t sz = static_cast<size_t>(st.st_size);
        void* ptr = ::mmap(nullptr, sz, PROT_READ, MAP_PRIVATE, fd, 0);
        ::close(fd);
        if (ptr == MAP_FAILED) return false;

        unmap_dict();
        owned_blob_.clear();
        owned_blob_.shrink_to_fit();
        mmap_ptr_  = ptr;
        mmap_size_ = sz;
        if (!bind_blob(static_cast<const uint8_t*>(ptr), sz)) {
            unmap_dict();
            return false;
        }
        return true;
    }

    bool is_mmapped() const { return mmap_ptr_ != nullptr && hdr_ != nullptr; }
    size_t word_count() const { return (hdr_ ? hdr_->word_count : 0) + user_words_.size(); }

    // Exact dictionary membership (user words + mmap entries).
    bool contains_exact(std::string_view lower_word) const {
        if (lower_word.size() < 2 || lower_word.size() > 24) return false;
        for (const auto& uw : user_words_) {
            if (uw.word == lower_word) return true;
        }
        if (!hdr_ || hdr_->word_count == 0) return false;
        const char first = lower_word.front();
        if (first < 'a' || first > 'z') return false;
        const uint32_t c0 = static_cast<uint32_t>(first - 'a');
        uint32_t lo = hdr_->alpha_offsets[c0];
        uint32_t hi = hdr_->alpha_offsets[c0 + 1];
        while (lo < hi) {
            const uint32_t mid = lo + (hi - lo) / 2;
            const std::string_view w = entry_word(mid);
            if (w < lower_word) lo = mid + 1;
            else if (w > lower_word) hi = mid;
            else return true;
        }
        return false;
    }

    // Membership including common inflections of dictionary stems. The
    // bundled dictionary is a frequency top-list and lacks most inflected
    // forms (jumps, flowing, typed); without this, auto_correct would
    // "fix" perfectly valid typed words to their nearest stem/neighbour.
    bool contains(std::string_view w) const {
        if (contains_exact(w)) return true;
        if (w.size() < 3 || w.size() > 24) return false;
        auto ends = [&](std::string_view suf) {
            return w.size() > suf.size() && w.substr(w.size() - suf.size()) == suf;
        };
        auto try_stem = [&](const std::string& stem) {
            return stem.size() >= 2 && contains_exact(stem);
        };
        auto undoubled = [&](std::string_view stem) {
            if (stem.size() >= 2 && stem[stem.size() - 1] == stem[stem.size() - 2] &&
                stem.back() != 'e')
                return std::string(stem.substr(0, stem.size() - 1));
            return std::string(stem);
        };
        auto try_stem_variants = [&](std::string_view b, bool allow_y_i = true) {
            if (try_stem(std::string(b)) || try_stem(undoubled(b)) ||
                try_stem(std::string(b) + "e"))
                return true;
            if (allow_y_i && !b.empty() && b.back() == 'i' &&
                try_stem(std::string(b.substr(0, b.size() - 1)) + "y"))
                return true;
            return false;
        };
        if (ends("ies") && try_stem(std::string(w.substr(0, w.size() - 3)) + "y")) return true;
        if (ends("ied") && try_stem(std::string(w.substr(0, w.size() - 3)) + "y")) return true;
        if (ends("ing")) {
            const std::string_view b = w.substr(0, w.size() - 3);
            if (try_stem_variants(b, false)) return true;
            // -ie verbs: dying -> die (stem regains the i dropped before -ing)
            if (!b.empty() && b.back() == 'y' &&
                try_stem(std::string(b.substr(0, b.size() - 1)) + "ie"))
                return true;
        }
        if (ends("ed") && try_stem_variants(w.substr(0, w.size() - 2), false)) return true;
        if (ends("ly")) {
            const std::string_view b = w.substr(0, w.size() - 2);
            if (try_stem(std::string(b))) return true;
            if (!b.empty() && b.back() == 'i' &&
                try_stem(std::string(b.substr(0, b.size() - 1)) + "y"))
                return true;
        }
        if (ends("est") && try_stem_variants(w.substr(0, w.size() - 3))) return true;
        if (ends("er") && try_stem_variants(w.substr(0, w.size() - 2))) return true;
        if (ends("ness") && try_stem_variants(w.substr(0, w.size() - 4))) return true;
        if (ends("ment") && try_stem_variants(w.substr(0, w.size() - 4))) return true;
        if (ends("able") && try_stem_variants(w.substr(0, w.size() - 4))) return true;
        if (ends("ible") && try_stem_variants(w.substr(0, w.size() - 4))) return true;
        if (ends("ful") && try_stem_variants(w.substr(0, w.size() - 3))) return true;
        if (ends("less") && try_stem_variants(w.substr(0, w.size() - 4))) return true;
        if (ends("ation")) {
            const std::string_view b = w.substr(0, w.size() - 5);
            if (try_stem_variants(b) || try_stem(std::string(b) + "ate")) return true;
        }
        if (ends("tion")) {
            const std::string_view b = w.substr(0, w.size() - 4);
            if (try_stem_variants(b) || try_stem(std::string(b) + "te")) return true;
        }
        if (ends("es") && try_stem(std::string(w.substr(0, w.size() - 2)))) return true;
        if (ends("s") && !ends("ss") && try_stem(std::string(w.substr(0, w.size() - 1))))
            return true;
        return false;
    }

    // Unambiguous contraction expansions (plus standalone "i" -> "I").
    // Checked before contains() because words like "dont"/"cant"/"im" appear
    // in top-10k web-corpus wordlists without apostrophes. User-learned words
    // in user_words_ override this map so tapping "keep dont" sticks.
    static std::string_view lookup_contraction(std::string_view lower_word) {
        struct Pair { std::string_view from, to; };
        static constexpr Pair kTable[] = {
            {"i", "I"},
            {"im", "I'm"},
            {"ive", "I've"},
            {"dont", "don't"},
            {"cant", "can't"},
            {"wont", "won't"},
            {"aint", "ain't"},
            {"didnt", "didn't"},
            {"doesnt", "doesn't"},
            {"isnt", "isn't"},
            {"wasnt", "wasn't"},
            {"arent", "aren't"},
            {"werent", "weren't"},
            {"havent", "haven't"},
            {"hasnt", "hasn't"},
            {"hadnt", "hadn't"},
            {"wouldnt", "wouldn't"},
            {"couldnt", "couldn't"},
            {"shouldnt", "shouldn't"},
            {"youre", "you're"},
            {"youve", "you've"},
            {"youll", "you'll"},
            {"youd", "you'd"},
            {"theyre", "they're"},
            {"theyve", "they've"},
            {"theyll", "they'll"},
            {"theyd", "they'd"},
            {"thats", "that's"},
            {"whats", "what's"},
            {"whos", "who's"},
            {"wheres", "where's"},
            {"heres", "here's"},
            {"theres", "there's"},
        };
        for (const auto& p : kTable) {
            if (p.from == lower_word) return p.to;
        }
        return {};
    }

    // Suppress autocorrect inside shell commands, flags, file paths, or URLs.
    static bool should_suppress_autocorrect(std::string_view hist_view) {
        if (hist_view.empty()) return false;
        // Find start of current word at the tail of history.
        size_t wstart = hist_view.size();
        while (wstart > 0 && std::isalpha(static_cast<unsigned char>(hist_view[wstart - 1]))) {
            --wstart;
        }
        // Preceded directly by path/flag/URL/identifier syntax.
        if (wstart > 0) {
            const char prev = hist_view[wstart - 1];
            if (prev == '/' || prev == '-' || prev == '_' || prev == '.' ||
                prev == ':' || prev == '@' || prev == '~' || prev == '$' ||
                prev == '\\') {
                return true;
            }
        }
        // Check if current word is preceded by a shell command keyword + space.
        if (wstart >= 2 && hist_view[wstart - 1] == ' ') {
            size_t p_end = wstart - 1;
            size_t p_start = p_end;
            while (p_start > 0 && !std::isspace(static_cast<unsigned char>(hist_view[p_start - 1]))) {
                --p_start;
            }
            const std::string_view prev_tok = hist_view.substr(p_start, p_end - p_start);
            if (prev_tok.find("://") != std::string_view::npos) return true;
            static constexpr std::string_view kShellCmds[] = {
                "sudo", "git", "cd", "ls", "cp", "mv", "rm", "cat", "grep",
                "ssh", "scp", "curl", "wget", "podman", "docker", "systemctl",
                "journalctl", "chmod", "chown", "mkdir", "pacman", "pip",
                "python", "make", "distrobox", "qdbus6", "busctl"
            };
            for (const auto cmd : kShellCmds) {
                if (prev_tok == cmd) return true;
            }
        }
        return false;
    }

    static std::filesystem::path default_user_words_path() {
        if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) {
            return std::filesystem::path(xdg) / "deckglide/user_words.txt";
        }
        if (const char* home = std::getenv("HOME"); home && *home) {
            return std::filesystem::path(home) / ".config/deckglide/user_words.txt";
        }
        return {};
    }

    // Add a user-kept word to memory immediately and optionally persist it so
    // future OSK sessions stop autocorrecting it.
    bool learn_word(const std::string& raw_word, const std::filesystem::path& persist_path = {}) {
        std::string w = raw_word;
        if (!sanitize_dict_word(w)) return false;
        for (const auto& u : user_words_) {
            if (u.word == w) return false;
        }
        user_words_.push_back({w, compute_char_mask(w)});
        if (!persist_path.empty()) {
            std::error_code ec;
            if (!persist_path.parent_path().empty()) {
                std::filesystem::create_directories(persist_path.parent_path(), ec);
            }
            std::ofstream out(persist_path, std::ios::app);
            if (out) {
                out << w << "\n";
                out.flush();
            }
        }
        return true;
    }

    // Zero-RssAnon static bigram next-word predictor (sorted for binary search).
    static std::vector<std::string> next_word_suggestions(std::string_view prev_lower_word,
                                                          int top_n = 3) {
        std::vector<std::string> out;
        if (top_n <= 0 || prev_lower_word.empty()) return out;
        struct Bigram {
            std::string_view prev;
            std::string_view next[3];
        };
        // Keep sorted lexicographically by `prev`.
        static constexpr Bigram kBigrams[] = {
            {"a",        {"lot", "few", "good"}},
            {"about",    {"the", "it", "that"}},
            {"all",      {"the", "good", "right"}},
            {"am",       {"not", "going", "here"}},
            {"and",      {"the", "i", "it"}},
            {"are",      {"you", "we", "they"}},
            {"as",       {"well", "soon", "a"}},
            {"at",       {"the", "least", "all"}},
            {"be",       {"able", "there", "sure"}},
            {"but",      {"i", "it", "the"}},
            {"by",       {"the", "now", "way"}},
            {"can",      {"you", "i", "we"}},
            {"can't",    {"wait", "believe", "find"}},
            {"could",    {"you", "be", "not"}},
            {"did",      {"you", "not", "it"}},
            {"didn't",   {"mean", "know", "work"}},
            {"do",       {"you", "not", "it"}},
            {"don't",    {"know", "think", "have"}},
            {"for",      {"the", "you", "me"}},
            {"from",     {"the", "my", "here"}},
            {"get",      {"it", "back", "the"}},
            {"go",       {"to", "back", "ahead"}},
            {"going",    {"to", "out", "on"}},
            {"good",     {"morning", "idea", "luck"}},
            {"got",      {"it", "to", "a"}},
            {"great",    {"idea", "job", "work"}},
            {"had",      {"a", "to", "the"}},
            {"has",      {"a", "been", "to"}},
            {"have",     {"a", "to", "been"}},
            {"he",       {"is", "was", "will"}},
            {"here",     {"is", "are", "you"}},
            {"how",      {"are", "to", "much"}},
            {"i",        {"am", "have", "think"}},
            {"i'm",      {"not", "going", "sorry"}},
            {"i've",     {"been", "got", "had"}},
            {"if",       {"you", "it", "i"}},
            {"in",       {"the", "a", "this"}},
            {"is",       {"a", "the", "not"}},
            {"it",       {"is", "was", "will"}},
            {"it's",     {"a", "not", "just"}},
            {"just",     {"a", "want", "got"}},
            {"know",     {"what", "if", "how"}},
            {"let",      {"me", "us", "you"}},
            {"like",     {"a", "the", "to"}},
            {"looks",    {"like", "good", "great"}},
            {"make",     {"it", "sure", "a"}},
            {"me",       {"know", "a", "the"}},
            {"more",     {"than", "info", "time"}},
            {"my",       {"own", "way", "best"}},
            {"need",     {"to", "a", "help"}},
            {"nice",     {"to", "one", "work"}},
            {"no",       {"problem", "worries", "way"}},
            {"not",      {"sure", "a", "the"}},
            {"of",       {"the", "course", "all"}},
            {"on",       {"the", "my", "it"}},
            {"one",      {"of", "more", "second"}},
            {"or",       {"not", "the", "maybe"}},
            {"out",      {"of", "the", "there"}},
            {"please",   {"let", "check", "send"}},
            {"really",   {"good", "like", "need"}},
            {"right",    {"now", "back", "there"}},
            {"see",      {"you", "if", "what"}},
            {"should",   {"be", "i", "we"}},
            {"so",       {"i", "good", "we"}},
            {"sounds",   {"good", "great", "like"}},
            {"thank",    {"you", "", ""}},
            {"thanks",   {"for", "a", "so"}},
            {"that",     {"is", "was", "would"}},
            {"that's",   {"a", "good", "right"}},
            {"the",      {"same", "best", "first"}},
            {"there",    {"is", "are", "was"}},
            {"they",     {"are", "were", "will"}},
            {"they're",  {"not", "going", "here"}},
            {"think",    {"it", "so", "we"}},
            {"this",     {"is", "was", "will"}},
            {"to",       {"the", "be", "do"}},
            {"try",      {"to", "it", "again"}},
            {"up",       {"to", "with", "for"}},
            {"want",     {"to", "a", "you"}},
            {"was",      {"a", "the", "not"}},
            {"we",       {"can", "are", "should"}},
            {"well",     {"i", "that", "done"}},
            {"what",     {"is", "are", "do"}},
            {"when",     {"i", "you", "we"}},
            {"where",    {"is", "are", "did"}},
            {"why",      {"not", "is", "are"}},
            {"will",     {"be", "have", "do"}},
            {"with",     {"the", "you", "a"}},
            {"would",    {"like", "be", "you"}},
            {"you",      {"are", "can", "want"}},
            {"you're",   {"welcome", "right", "not"}},
        };
        const size_t n = sizeof(kBigrams) / sizeof(kBigrams[0]);
        size_t lo = 0, hi = n;
        while (lo < hi) {
            const size_t mid = lo + (hi - lo) / 2;
            if (kBigrams[mid].prev < prev_lower_word) lo = mid + 1;
            else if (kBigrams[mid].prev > prev_lower_word) hi = mid;
            else {
                for (int k = 0; k < 3 && static_cast<int>(out.size()) < top_n; ++k) {
                    if (!kBigrams[mid].next[k].empty()) {
                        out.emplace_back(kBigrams[mid].next[k]);
                    }
                }
                break;
            }
        }
        return out;
    }

    // QWERTY neighbour test for the fat-finger substitution model: a typed
    // substitution is only a plausible typo of the candidate letter if the
    // two keys are neighbours (same row adjacent, or row-off-by-one within
    // one column). Blocks steam<-steak style corruption of valid words.
    static bool qwerty_adjacent(char a, char b) {
        if (a == b) return true;
        static constexpr std::string_view kRows[] = {"qwertyuiop", "asdfghjkl", "zxcvbnm"};
        int ra = -1, ca = -1, rb = -1, cb = -1;
        for (int r = 0; r < 3; ++r) {
            if (auto p = kRows[r].find(a); p != std::string_view::npos) { ra = r; ca = static_cast<int>(p); }
            if (auto p = kRows[r].find(b); p != std::string_view::npos) { rb = r; cb = static_cast<int>(p); }
        }
        if (ra < 0 || rb < 0) return false;
        const int dr = ra > rb ? ra - rb : rb - ra;
        const int dc = ca > cb ? ca - cb : cb - ca;
        return dr == 0 ? dc == 1 : (dr == 1 && dc <= 1);
    }

    // Damerau-Levenshtein auto-correct with 26-bit character-mask pruning.
    // Returns empty string if lower_word is already valid or no close match exists.
    std::string auto_correct(const std::string& lower_word) const {
        if (lower_word.empty() || lower_word.size() > 24) return {};
        for (char ch : lower_word) {
            if (ch < 'a' || ch > 'z') return {};
        }
        // User-learned words always win (including overriding contractions).
        for (const auto& uw : user_words_) {
            if (uw.word == lower_word) return {};
        }
        if (auto c = lookup_contraction(lower_word); !c.empty()) {
            return std::string(c);
        }
        if (lower_word.size() < 2 || word_count() == 0) return {};
        if (contains(lower_word)) return {};

        // Distance is capped at 1: at tap-typing accuracies a distance-2
        // "correction" is as likely to corrupt a valid out-of-dictionary
        // word (jumps -> james) as to fix a typo. Transpositions (teh->the)
        // are distance 1 under Damerau-Levenshtein.
        const int max_dist = 1;
        const int max_mask_diff = 2 * max_dist;
        const int n = static_cast<int>(lower_word.size());
        const uint32_t q_mask = compute_char_mask(lower_word);

        double best_score = 1e9;
        std::string_view best_word{};
        int dp[26][26];

        auto eval_candidate = [&](std::string_view w, uint32_t c_mask, double rank_idx, double rank_bias) {
            // Conservative guards: tap-typed input is deliberate, so never
            // "correct" across a first-letter change (flowing -> blowing),
            // and never strip a plausible inflection the small dictionary
            // lacks (candidate is a prefix of the typed word: jump/jumps).
            if (w.empty() || w[0] != lower_word[0]) return;
            if (w.size() < lower_word.size() && lower_word.starts_with(w)) return;
            const int m = static_cast<int>(w.size());
            if (std::abs(m - n) > max_dist) return;
            if (__builtin_popcount(q_mask ^ c_mask) > max_mask_diff) return;

            for (int i = 0; i <= n; ++i) dp[i][0] = i;
            for (int j = 0; j <= m; ++j) dp[0][j] = j;

            for (int i = 1; i <= n; ++i) {
                int row_min = max_dist + 1;
                for (int j = 1; j <= m; ++j) {
                    int cost = (lower_word[i - 1] == w[j - 1]) ? 0 : 1;
                    int d = std::min({dp[i - 1][j] + 1, dp[i][j - 1] + 1, dp[i - 1][j - 1] + cost});
                    if (i > 1 && j > 1 &&
                        lower_word[i - 1] == w[j - 2] && lower_word[i - 2] == w[j - 1]) {
                        d = std::min(d, dp[i - 2][j - 2] + 1);
                    }
                    dp[i][j] = d;
                    if (d < row_min) row_min = d;
                }
                if (row_min > max_dist) { dp[n][m] = max_dist + 1; break; }
            }

            const int dist_val = dp[n][m];
            if (dist_val <= max_dist) {
                if (dist_val == 1 && m == n) {
                    // Single substitution: only plausible as a fat-finger
                    // typo when the keys are neighbours. Two differing
                    // positions (transposition) pass unconditionally.
                    int diffs = 0, at = -1;
                    for (int i = 0; i < n; ++i) {
                        if (lower_word[i] != w[i]) { ++diffs; at = i; }
                    }
                    if (diffs == 1 && !qwerty_adjacent(lower_word[at], w[at])) return;
                }
                const double score = dist_val * 100.0 + std::log1p(rank_idx) * 4.0 + rank_bias;
                if (score < best_score) {
                    best_score = score;
                    best_word = w;
                }
            }
        };

        for (size_t i = 0; i < user_words_.size(); ++i) {
            eval_candidate(user_words_[i].word, user_words_[i].char_mask, static_cast<double>(i), -0.5);
        }
        if (hdr_) {
            // Scan only the matching first-letter bucket via alpha_offsets:
            // eval_candidate rejects w[0] != lower_word[0], so this gives
            // identical results ~15-20x faster and scales to larger dicts.
            const uint32_t c0 = static_cast<uint32_t>(lower_word[0] - 'a');
            const uint32_t lo = hdr_->alpha_offsets[c0];
            const uint32_t hi = hdr_->alpha_offsets[c0 + 1];
            const double rank_off = static_cast<double>(user_words_.size());
            for (uint32_t i = lo; i < hi; ++i) {
                const DictEntry& e = entries_[i];
                if (std::abs(static_cast<int>(e.len) - n) > max_dist) continue;
                if (__builtin_popcount(q_mask ^ e.char_mask) > max_mask_diff) continue;
                eval_candidate(entry_word(i), e.char_mask,
                               rank_off + static_cast<double>(e.freq_rank), 0.0);
            }
        }

        return best_word.empty() ? std::string{} : std::string(best_word);
    }

    // Top-N frequency-ordered prefix completions via binary search over sorted arena.
    std::vector<std::string> prefix_complete(const std::string& lower_prefix, int top_n = 3) const {
        std::vector<std::string> out;
        if (top_n <= 0 || lower_prefix.size() < 2 || word_count() == 0) return out;
        for (char ch : lower_prefix) {
            if (ch < 'a' || ch > 'z') return out;
        }

        struct Cand {
            int32_t rank;
            std::string_view word;
        };
        std::vector<Cand> best;
        best.reserve(static_cast<size_t>(top_n) + 1);

        auto push_cand = [&](int32_t rank, std::string_view w) {
            for (const auto& existing : best) {
                if (existing.word == w) return;
            }
            if (static_cast<int>(best.size()) < top_n || rank < best.back().rank) {
                best.push_back({rank, w});
                std::sort(best.begin(), best.end(), [](const Cand& a, const Cand& b) {
                    return a.rank < b.rank;
                });
                if (static_cast<int>(best.size()) > top_n) best.pop_back();
            }
        };

        for (size_t i = 0; i < user_words_.size(); ++i) {
            const std::string& uw = user_words_[i].word;
            if (uw.size() > lower_prefix.size() &&
                uw.compare(0, lower_prefix.size(), lower_prefix) == 0) {
                push_cand(static_cast<int32_t>(i) - 100000, uw);
            }
        }

        if (hdr_ && hdr_->word_count > 0) {
            const uint32_t c0 = static_cast<uint32_t>(lower_prefix.front() - 'a');
            uint32_t lo = hdr_->alpha_offsets[c0];
            uint32_t hi = hdr_->alpha_offsets[c0 + 1];
            const std::string_view pref_sv(lower_prefix);
            while (lo < hi) {
                const uint32_t mid = lo + (hi - lo) / 2;
                if (entry_word(mid) < pref_sv) lo = mid + 1;
                else hi = mid;
            }
            const uint32_t bucket_end = hdr_->alpha_offsets[c0 + 1];
            for (uint32_t idx = lo; idx < bucket_end; ++idx) {
                const std::string_view w = entry_word(idx);
                if (w.size() < pref_sv.size() || w.substr(0, pref_sv.size()) != pref_sv) break;
                if (w.size() == pref_sv.size()) continue;
                push_cand(static_cast<int32_t>(entries_[idx].freq_rank), w);
            }
        }

        out.reserve(best.size());
        for (const auto& c : best) out.emplace_back(c.word);
        return out;
    }

    bool load_dictionary() {
        unmap_dict();
        owned_blob_.clear();
        owned_blob_.shrink_to_fit();
        user_words_.clear();

        auto load_user_file = [&](const std::filesystem::path& p) {
            std::ifstream in(p);
            if (!in) return;
            std::string w;
            while (std::getline(in, w)) {
                if (!sanitize_dict_word(w)) continue;
                bool dup = false;
                for (const auto& u : user_words_) {
                    if (u.word == w) { dup = true; break; }
                }
                if (!dup) user_words_.push_back({w, compute_char_mask(w)});
            }
        };

        if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) {
            load_user_file(std::filesystem::path(xdg) / "deckglide/user_words.txt");
        } else if (const char* home = std::getenv("HOME"); home && *home) {
            load_user_file(std::filesystem::path(home) / ".config/deckglide/user_words.txt");
        }

        // 1. Fast zero-RssAnon mmap path over precompiled words.bin
        std::vector<std::filesystem::path> bin_candidates;
        if (const char* xdg_data = std::getenv("XDG_DATA_HOME"); xdg_data && *xdg_data) {
            bin_candidates.push_back(std::filesystem::path(xdg_data) / "deckglide" / "words.bin");
        }
        if (const char* home = std::getenv("HOME"); home && *home) {
            bin_candidates.push_back(std::filesystem::path(home) / ".local/share/deckglide/words.bin");
        }
        bin_candidates.push_back("build/words.bin");
        bin_candidates.push_back("data/words.bin");
        bin_candidates.push_back("/usr/share/deckglide/words.bin");

        std::filesystem::path cache_bin;
        if (const char* xdg_cache = std::getenv("XDG_CACHE_HOME"); xdg_cache && *xdg_cache) {
            cache_bin = std::filesystem::path(xdg_cache) / "deckglide/words.bin";
        } else if (const char* home = std::getenv("HOME"); home && *home) {
            cache_bin = std::filesystem::path(home) / ".cache/deckglide/words.bin";
        }
        if (!cache_bin.empty()) bin_candidates.push_back(cache_bin);

        for (const auto& bp : bin_candidates) {
            std::error_code ec;
            if (std::filesystem::exists(bp, ec) && mmap_dictionary_file(bp)) {
                return true;
            }
        }

        // 2. Fallback: compile words.txt once into cache_bin and mmap it (or hold blob if uncached)
        std::vector<std::filesystem::path> txt_candidates;
        if (const char* xdg_data = std::getenv("XDG_DATA_HOME"); xdg_data && *xdg_data) {
            txt_candidates.push_back(std::filesystem::path(xdg_data) / "deckglide" / "words.txt");
        }
        if (const char* home = std::getenv("HOME"); home && *home) {
            txt_candidates.push_back(std::filesystem::path(home) / ".local/share/deckglide/words.txt");
        }
        txt_candidates.push_back("data/words.txt");
        txt_candidates.push_back("/usr/share/deckglide/words.txt");

        for (const auto& tp : txt_candidates) {
            std::error_code ec;
            if (!std::filesystem::exists(tp, ec)) continue;
            if (!cache_bin.empty() && compile_dictionary_file(tp, cache_bin) &&
                mmap_dictionary_file(cache_bin)) {
                return true;
            }
            std::ifstream in(tp);
            if (!in) continue;
            std::vector<std::string> raw;
            raw.reserve(10240);
            std::string line;
            while (std::getline(in, line)) raw.push_back(std::move(line));
            compile_words_blob(raw, owned_blob_);
            if (bind_blob(owned_blob_.data(), owned_blob_.size())) return true;
        }

        return !user_words_.empty();
    }

    void update_key_centers(const std::vector<KeyRect>& rects) {
        has_letter_.fill(false);
        double w_sum = 0.0;
        int w_cnt = 0;
        for (const auto& r : rects) {
            if (!r.def || !r.def->lower || r.def->lower[0] == '\0' || r.def->lower[1] != '\0') continue;
            char c = r.def->lower[0];
            if (c >= 'a' && c <= 'z' && r.def->code == ascii_letter_to_keycode(c)) {
                letter_pos_[c - 'a'] = {r.x + r.w * 0.5, r.y + r.h * 0.5};
                has_letter_[c - 'a'] = true;
                w_sum += r.w;
                ++w_cnt;
            }
        }
        avg_key_w_ = (w_cnt > 0) ? (w_sum / w_cnt) : 90.0;
    }

    std::vector<std::string> match(const std::vector<Pt>& raw_path, int top_n = 3) const {
        if (top_n <= 0 || word_count() == 0 || raw_path.size() < 2) return {};

        std::array<Pt, kSamples> user_pts{};
        resample(raw_path, user_pts);

        const Pt start = raw_path.front();
        const Pt end   = raw_path.back();
        const double endpoint_lim = avg_key_w_ * 1.65;

        // Precompute endpoint distances for all 26 letters once (prunes ~95% of buckets in O(1))
        std::array<double, 26> d_start_ch{};
        std::array<double, 26> d_end_ch{};
        std::array<bool, 26> start_ok{};
        std::array<bool, 26> end_ok{};
        for (int c = 0; c < 26; ++c) {
            if (has_letter_[c]) {
                d_start_ch[c] = dist(start, letter_pos_[c]);
                d_end_ch[c]   = dist(end,   letter_pos_[c]);
                start_ok[c]   = (d_start_ch[c] <= endpoint_lim);
                end_ok[c]     = (d_end_ch[c]   <= endpoint_lim);
            }
        }

        struct Scored {
            double score;
            std::string_view word;
        };
        std::vector<Scored> best;
        best.reserve(static_cast<size_t>(top_n) + 1);

        std::vector<Pt> word_poly;
        word_poly.reserve(24);
        std::array<Pt, kSamples> word_pts{};

        auto score_word = [&](std::string_view w, double rank_idx) {
            if (w.empty()) return;
            const int c0 = w.front() - 'a';
            const int c1 = w.back()  - 'a';
            if (c0 < 0 || c0 >= 26 || c1 < 0 || c1 >= 26) return;
            if (!start_ok[c0] || !end_ok[c1]) return;

            for (const auto& existing : best) {
                if (existing.word == w) return;
            }

            word_poly.clear();
            char prev = 0;
            for (char ch : w) {
                if (ch == prev) continue;
                prev = ch;
                if (ch < 'a' || ch > 'z' || !has_letter_[ch - 'a']) { word_poly.clear(); break; }
                word_poly.push_back(letter_pos_[ch - 'a']);
            }
            if (word_poly.empty()) return;

            resample(word_poly, word_pts);

            double shape_err = 0.0;
            for (int s = 0; s < kSamples; ++s) {
                shape_err += dist(user_pts[s], word_pts[s]);
            }
            shape_err /= static_cast<double>(kSamples);

            const double freq_penalty = std::log1p(rank_idx) * (avg_key_w_ * 0.075);
            const double total = shape_err + 0.45 * (d_start_ch[c0] + d_end_ch[c1]) + freq_penalty;

            if (static_cast<int>(best.size()) < top_n || total < best.back().score) {
                best.push_back({total, w});
                std::sort(best.begin(), best.end(),
                          [](const Scored& a, const Scored& b) { return a.score < b.score; });
                if (static_cast<int>(best.size()) > top_n) best.pop_back();
            }
        };

        for (size_t i = 0; i < user_words_.size(); ++i) {
            score_word(user_words_[i].word, static_cast<double>(i));
        }

        if (hdr_) {
            const double rank_off = static_cast<double>(user_words_.size());
            for (int c0 = 0; c0 < 26; ++c0) {
                if (!start_ok[c0]) continue;
                const uint32_t b_start = hdr_->alpha_offsets[c0];
                const uint32_t b_end   = hdr_->alpha_offsets[c0 + 1];
                for (uint32_t idx = b_start; idx < b_end; ++idx) {
                    const DictEntry& e = entries_[idx];
                    if (e.last_char >= 26 || !end_ok[e.last_char]) continue;
                    score_word(entry_word(idx), rank_off + static_cast<double>(e.freq_rank));
                }
            }
        }

        std::vector<std::string> out;
        out.reserve(best.size());
        for (const auto& s : best) out.emplace_back(s.word);
        return out;
    }

private:
    struct UserWord {
        std::string word;
        uint32_t char_mask = 0;
    };

    void unmap_dict() {
        if (mmap_ptr_ && mmap_ptr_ != MAP_FAILED) {
            ::munmap(mmap_ptr_, mmap_size_);
        }
        mmap_ptr_  = nullptr;
        mmap_size_ = 0;
        hdr_       = nullptr;
        entries_   = nullptr;
        str_base_  = nullptr;
    }

    bool bind_blob(const uint8_t* data, size_t sz) {
        if (!data || sz < sizeof(DictHeader)) return false;
        const auto* h = reinterpret_cast<const DictHeader*>(data);
        if (h->magic != DictHeader::kMagic || h->version != DictHeader::kVersion) return false;
        const size_t entries_bytes = static_cast<size_t>(h->word_count) * sizeof(DictEntry);
        if (sz < sizeof(DictHeader) + entries_bytes + static_cast<size_t>(h->str_bytes)) return false;
        if (h->alpha_offsets[0] != 0 || h->alpha_offsets[26] != h->word_count) return false;
        for (int c = 0; c < 26; ++c) {
            if (h->alpha_offsets[c] > h->alpha_offsets[c + 1]) return false;
        }
        const auto* ents = reinterpret_cast<const DictEntry*>(data + sizeof(DictHeader));
        const char* arena = reinterpret_cast<const char*>(data + sizeof(DictHeader) + entries_bytes);
        for (uint32_t i = 0; i < h->word_count; ++i) {
            if (static_cast<uint64_t>(ents[i].str_off) + ents[i].len > h->str_bytes ||
                ents[i].len < 2 || ents[i].len > 24) {
                return false;
            }
            const char fc = arena[ents[i].str_off];
            if (fc < 'a' || fc > 'z') return false; // first char indexes alpha buckets downstream
            for (uint16_t ci = 0; ci < ents[i].len; ++ci) {
                const char ch = arena[ents[i].str_off + ci];
                if (ch < 'a' || ch > 'z') return false; // mask/last_char checks assume a-z
            }
            // Bucket invariant: entry i must lie in its first letter's bucket,
            // entries must be strictly ascending, and cached fields must match
            // the arena text (contains/prefix/match rely on all three).
            const uint32_t c0 = static_cast<uint32_t>(fc - 'a');
            if (i < h->alpha_offsets[c0] || i >= h->alpha_offsets[c0 + 1]) return false;
            const std::string_view word{arena + ents[i].str_off, ents[i].len};
            if (ents[i].last_char != static_cast<uint8_t>(word.back() - 'a') ||
                ents[i].char_mask != compute_char_mask(word))
                return false;
            if (i > 0) {
                const auto& prev_e = ents[i - 1];
                const std::string_view prev_word{arena + prev_e.str_off, prev_e.len};
                if (!(prev_word < word)) return false;
            }
        }
        hdr_      = h;
        entries_  = ents;
        str_base_ = reinterpret_cast<const char*>(data + sizeof(DictHeader) + entries_bytes);
        return true;
    }

    std::string_view entry_word(uint32_t idx) const {
        const DictEntry& e = entries_[idx];
        return {str_base_ + e.str_off, e.len};
    }

    static double dist(const Pt& a, const Pt& b) {
        return std::hypot(a.x - b.x, a.y - b.y);
    }

    static void resample(const std::vector<Pt>& in, std::array<Pt, kSamples>& out) {
        if (in.size() == 1) {
            out.fill(in[0]);
            return;
        }
        double total_len = 0.0;
        for (size_t i = 1; i < in.size(); ++i) total_len += dist(in[i - 1], in[i]);
        if (total_len < 1e-6) {
            out.fill(in[0]);
            return;
        }

        const double step = total_len / static_cast<double>(kSamples - 1);
        out[0] = in[0];
        size_t seg = 1;
        double acc = 0.0;
        Pt prev = in[0];

        for (int k = 1; k < kSamples - 1; ++k) {
            const double target = step * k;
            while (seg < in.size()) {
                double d = dist(prev, in[seg]);
                if (acc + d >= target && d > 1e-9) {
                    double t = (target - acc) / d;
                    Pt p{prev.x + t * (in[seg].x - prev.x), prev.y + t * (in[seg].y - prev.y)};
                    out[k] = p;
                    prev = p;
                    acc = target;
                    break;
                }
                acc += d;
                prev = in[seg];
                ++seg;
            }
            if (seg >= in.size()) out[k] = in.back();
        }
        out[kSamples - 1] = in.back();
    }

    void*            mmap_ptr_  = nullptr;
    size_t           mmap_size_ = 0;
    const DictHeader* hdr_      = nullptr;
    const DictEntry*  entries_  = nullptr;
    const char*       str_base_ = nullptr;

    std::vector<uint8_t>  owned_blob_;
    std::vector<UserWord> user_words_;
    std::array<Pt, 26>    letter_pos_{};
    std::array<bool, 26>  has_letter_{};
    double avg_key_w_ = 90.0;
};

} // namespace deckglide::osk
