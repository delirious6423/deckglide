// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "layout.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_set>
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

class GlideEngine {
public:
    static constexpr int kSamples = 20;

    void load_words(const std::vector<std::string>& list) {
        words_.clear();
        word_set_.clear();
        words_.reserve(list.size());
        for (std::string w : list) {
            if (w.size() < 2 || w.size() > 24) continue;
            bool ok = true;
            for (char& ch : w) {
                if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
                if (ch < 'a' || ch > 'z') { ok = false; break; }
            }
            if (ok && word_set_.insert(w).second) words_.push_back(std::move(w));
        }
    }

    bool contains(const std::string& lower_word) const {
        return word_set_.find(lower_word) != word_set_.end();
    }

    // Damerau-Levenshtein auto-correct against the loaded frequency list.
    // Returns empty string if lower_word is already valid or no close match exists.
    std::string auto_correct(const std::string& lower_word) const {
        if (lower_word.size() < 2 || lower_word.size() > 24 || words_.empty()) return {};
        for (char ch : lower_word) {
            if (ch < 'a' || ch > 'z') return {};
        }
        if (contains(lower_word)) return {};

        const int max_dist = (lower_word.size() <= 4) ? 1 : 2;
        const int n = static_cast<int>(lower_word.size());
        double best_score = 1e9;
        size_t best_idx = words_.size();

        int dp[26][26];
        for (size_t idx = 0; idx < words_.size(); ++idx) {
            const std::string& w = words_[idx];
            const int m = static_cast<int>(w.size());
            if (std::abs(m - n) > max_dist) continue;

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
                // Distance-1 always outranks distance-2; frequency breaks ties
                const double score = dist_val * 100.0 + std::log1p(static_cast<double>(idx)) * 4.0;
                if (score < best_score) {
                    best_score = score;
                    best_idx = idx;
                }
            }
        }
        return (best_idx < words_.size()) ? words_[best_idx] : std::string{};
    }


    // Top-N frequency-ordered prefix completions for tap-typing.
    std::vector<std::string> prefix_complete(const std::string& lower_prefix, int top_n = 3) const {
        std::vector<std::string> out;
        if (top_n <= 0 || lower_prefix.size() < 2 || words_.empty()) return out;
        for (char ch : lower_prefix) {
            if (ch < 'a' || ch > 'z') return out;
        }
        out.reserve(static_cast<size_t>(top_n));
        for (const auto& w : words_) {
            if (w.size() > lower_prefix.size() &&
                w.compare(0, lower_prefix.size(), lower_prefix) == 0) {
                out.push_back(w);
                if (static_cast<int>(out.size()) >= top_n) break;
            }
        }
        return out;
    }

    bool load_dictionary() {
        words_.clear();
        word_set_.clear();
        auto& seen = word_set_;
        auto load_file = [&](const std::filesystem::path& p) -> bool {
            std::ifstream in(p);
            if (!in) return false;
            std::string w;
            size_t before = words_.size();
            while (std::getline(in, w)) {
                size_t start = 0;
                while (start < w.size() && std::isspace(static_cast<unsigned char>(w[start]))) ++start;
                if (start > 0) w.erase(0, start);
                while (!w.empty() && std::isspace(static_cast<unsigned char>(w.back()))) w.pop_back();
                if (w.empty() || w[0] == '#') continue;
                if (w.size() < 2 || w.size() > 24) continue;
                bool ok = true;
                for (char& ch : w) {
                    if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
                    if (ch < 'a' || ch > 'z') { ok = false; break; }
                }
                if (ok && seen.insert(w).second) words_.push_back(std::move(w));
            }
            return words_.size() > before;
        };

        // Load personal user_words.txt first so custom words get top frequency priority
        if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) {
            load_file(std::filesystem::path(xdg) / "deckglide/user_words.txt");
        } else if (const char* home = std::getenv("HOME"); home && *home) {
            load_file(std::filesystem::path(home) / ".config/deckglide/user_words.txt");
        }

        std::vector<std::filesystem::path> candidates;
        if (const char* home = std::getenv("HOME"); home && *home) {
            candidates.push_back(std::filesystem::path(home) / ".local/share/deckglide/words.txt");
        }
        candidates.push_back("data/words.txt");
        candidates.push_back("/usr/share/deckglide/words.txt");

        for (const auto& p : candidates) {
            if (load_file(p)) return true;
        }
        return !words_.empty();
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
        if (top_n <= 0 || words_.empty() || raw_path.size() < 2) return {};

        std::array<Pt, kSamples> user_pts{};
        resample(raw_path, user_pts);

        const Pt start = raw_path.front();
        const Pt end   = raw_path.back();
        const double endpoint_lim = avg_key_w_ * 1.65;

        struct Scored {
            double score;
            size_t idx;
        };
        std::vector<Scored> best;
        best.reserve(static_cast<size_t>(top_n) + 1);

        std::vector<Pt> word_poly;
        word_poly.reserve(24);
        std::array<Pt, kSamples> word_pts{};

        for (size_t i = 0; i < words_.size(); ++i) {
            const std::string& w = words_[i];
            const int c0 = w.front() - 'a';
            const int c1 = w.back()  - 'a';
            if (!has_letter_[c0] || !has_letter_[c1]) continue;

            const double d_start = dist(start, letter_pos_[c0]);
            const double d_end   = dist(end,   letter_pos_[c1]);
            if (d_start > endpoint_lim || d_end > endpoint_lim) continue;

            // Build deduplicated letter-center polyline
            word_poly.clear();
            char prev = 0;
            for (char ch : w) {
                if (ch == prev) continue;
                prev = ch;
                if (!has_letter_[ch - 'a']) { word_poly.clear(); break; }
                word_poly.push_back(letter_pos_[ch - 'a']);
            }
            if (word_poly.empty()) continue;

            resample(word_poly, word_pts);

            double shape_err = 0.0;
            for (int s = 0; s < kSamples; ++s) {
                shape_err += dist(user_pts[s], word_pts[s]);
            }
            shape_err /= static_cast<double>(kSamples);

            // Combine geometric path distance + endpoint accuracy + balanced frequency bias
            const double freq_penalty = std::log1p(static_cast<double>(i)) * (avg_key_w_ * 0.075);
            const double total = shape_err + 0.45 * (d_start + d_end) + freq_penalty;

            if (static_cast<int>(best.size()) < top_n || total < best.back().score) {
                best.push_back({total, i});
                std::sort(best.begin(), best.end(),
                          [](const Scored& a, const Scored& b) { return a.score < b.score; });
                if (static_cast<int>(best.size()) > top_n) best.pop_back();
            }
        }

        std::vector<std::string> out;
        out.reserve(best.size());
        for (const auto& s : best) out.push_back(words_[s.idx]);
        return out;
    }

private:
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

    std::vector<std::string> words_;
    std::unordered_set<std::string> word_set_;
    std::array<Pt, 26> letter_pos_{};
    std::array<bool, 26> has_letter_{};
    double avg_key_w_ = 90.0;
};

} // namespace deckglide::osk
