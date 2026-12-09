#include "net/qr_code.hpp"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstddef>

namespace xcm::net {

namespace {

struct VersionSpec {
    uint16_t total_cw;
    uint8_t  ec_per_block_l;
    uint8_t  num_blocks_l;
    uint8_t  ec_per_block_m;
    uint8_t  num_blocks_m;
};

// ISO/IEC 18004 Table 9 for Versions 1..10 (ECC Low and Medium)
constexpr VersionSpec kVersionSpecs[11] = {
    {0,   0, 0,  0, 0}, // unused 0
    {26,  7, 1, 10, 1}, // V1  (21x21)
    {44, 10, 1, 16, 1}, // V2  (25x25)
    {70, 15, 1, 26, 1}, // V3  (29x29)
    {100, 20, 1, 18, 2}, // V4  (33x33)
    {134, 26, 1, 24, 2}, // V5  (37x37)
    {172, 18, 2, 16, 4}, // V6  (41x41)
    {196, 20, 2, 18, 4}, // V7  (45x45)
    {242, 24, 2, 22, 4}, // V8  (49x49)
    {292, 30, 2, 22, 5}, // V9  (53x53)
    {346, 18, 4, 26, 5}, // V10 (57x57)
};

std::vector<int> alignment_positions(int version) {
    switch (version) {
        case 1:  return {};
        case 2:  return {6, 18};
        case 3:  return {6, 22};
        case 4:  return {6, 26};
        case 5:  return {6, 30};
        case 6:  return {6, 34};
        case 7:  return {6, 22, 38};
        case 8:  return {6, 24, 42};
        case 9:  return {6, 26, 46};
        case 10: return {6, 28, 50};
        default: return {};
    }
}

uint8_t gf_mul(uint8_t x, uint8_t y) noexcept {
    int z = 0;
    for (int i = 7; i >= 0; --i) {
        z = (z << 1) ^ ((z >> 7) * 0x11D);
        z ^= ((y >> i) & 1) * x;
    }
    return static_cast<uint8_t>(z);
}

std::vector<uint8_t> rs_compute_divisor(int degree) {
    std::vector<uint8_t> result(static_cast<size_t>(degree), 0);
    result[static_cast<size_t>(degree - 1)] = 1;
    uint8_t root = 1;
    for (int i = 0; i < degree; ++i) {
        for (int j = 0; j < degree; ++j) {
            result[static_cast<size_t>(j)] = gf_mul(result[static_cast<size_t>(j)], root);
            if (j + 1 < degree) {
                result[static_cast<size_t>(j)] ^= result[static_cast<size_t>(j + 1)];
            }
        }
        root = gf_mul(root, 0x02);
    }
    return result;
}

std::vector<uint8_t> rs_compute_remainder(const uint8_t* data,
                                          size_t data_len,
                                          const std::vector<uint8_t>& divisor) {
    std::vector<uint8_t> rem(divisor.size(), 0);
    for (size_t i = 0; i < data_len; ++i) {
        const uint8_t factor = static_cast<uint8_t>(data[i] ^ rem[0]);
        for (size_t j = 0; j + 1 < rem.size(); ++j) {
            rem[j] = rem[j + 1];
        }
        rem.back() = 0;
        for (size_t j = 0; j < divisor.size(); ++j) {
            rem[j] ^= gf_mul(divisor[j], factor);
        }
    }
    return rem;
}

class BitBuffer {
public:
    void append_bits(uint32_t val, int len) {
        for (int i = len - 1; i >= 0; --i) {
            bits_.push_back(static_cast<uint8_t>((val >> i) & 1u));
        }
    }

    size_t bit_size() const noexcept { return bits_.size(); }

    std::vector<uint8_t> to_bytes() const {
        std::vector<uint8_t> out((bits_.size() + 7u) / 8u, 0);
        for (size_t i = 0; i < bits_.size(); ++i) {
            if (bits_[i]) {
                out[i >> 3] |= static_cast<uint8_t>(1u << (7u - (i & 7u)));
            }
        }
        return out;
    }

private:
    std::vector<uint8_t> bits_;
};

void set_func_module(std::vector<uint8_t>& mods,
                     std::vector<uint8_t>& is_func,
                     int size, int x, int y, bool dark) {
    if (x < 0 || y < 0 || x >= size || y >= size) return;
    const size_t idx = static_cast<size_t>(y * size + x);
    mods[idx]    = dark ? 1u : 0u;
    is_func[idx] = 1u;
}

void draw_finder_pattern(std::vector<uint8_t>& mods,
                         std::vector<uint8_t>& is_func,
                         int size, int cx, int cy) {
    for (int dy = -4; dy <= 4; ++dy) {
        for (int dx = -4; dx <= 4; ++dx) {
            const int dist = std::max(std::abs(dx), std::abs(dy));
            const int xx = cx + dx;
            const int yy = cy + dy;
            if (xx >= 0 && xx < size && yy >= 0 && yy < size) {
                const bool dark = (dist != 2 && dist != 4);
                set_func_module(mods, is_func, size, xx, yy, dark);
            }
        }
    }
}

void draw_alignment_pattern(std::vector<uint8_t>& mods,
                            std::vector<uint8_t>& is_func,
                            int size, int cx, int cy) {
    for (int dy = -2; dy <= 2; ++dy) {
        for (int dx = -2; dx <= 2; ++dx) {
            const int dist = std::max(std::abs(dx), std::abs(dy));
            set_func_module(mods, is_func, size, cx + dx, cy + dy, dist != 1);
        }
    }
}

void draw_format_bits(std::vector<uint8_t>& mods,
                      std::vector<uint8_t>& is_func,
                      int size, QrEccLevel ecc, int mask) {
    const int ecl_bits = (ecc == QrEccLevel::Low) ? 1 : 0; // Low=01, Medium=00
    const int data = (ecl_bits << 3) | (mask & 7);
    int rem = data;
    for (int i = 0; i < 10; ++i) {
        rem = (rem << 1) ^ ((rem >> 9) * 0x537);
    }
    const int bits = ((data << 10) | rem) ^ 0x5412;

    for (int i = 0; i <= 5; ++i) set_func_module(mods, is_func, size, 8, i, ((bits >> i) & 1) != 0);
    set_func_module(mods, is_func, size, 8, 7, ((bits >> 6) & 1) != 0);
    set_func_module(mods, is_func, size, 8, 8, ((bits >> 7) & 1) != 0);
    set_func_module(mods, is_func, size, 7, 8, ((bits >> 8) & 1) != 0);
    for (int i = 9; i < 15; ++i) set_func_module(mods, is_func, size, 14 - i, 8, ((bits >> i) & 1) != 0);

    for (int i = 0; i < 8; ++i) set_func_module(mods, is_func, size, size - 1 - i, 8, ((bits >> i) & 1) != 0);
    for (int i = 8; i < 15; ++i) set_func_module(mods, is_func, size, 8, size - 15 + i, ((bits >> i) & 1) != 0);
    set_func_module(mods, is_func, size, 8, size - 8, true); // Fixed dark module
}

void draw_version_bits(std::vector<uint8_t>& mods,
                       std::vector<uint8_t>& is_func,
                       int size, int version) {
    if (version < 7) return;
    int rem = version;
    for (int i = 0; i < 12; ++i) {
        rem = (rem << 1) ^ ((rem >> 11) * 0x1F25);
    }
    const int bits = (version << 12) | rem;
    for (int i = 0; i < 18; ++i) {
        const bool bit = ((bits >> i) & 1) != 0;
        const int a = size - 11 + (i % 3);
        const int b = i / 3;
        set_func_module(mods, is_func, size, a, b, bit);
        set_func_module(mods, is_func, size, b, a, bit);
    }
}

void apply_mask(std::vector<uint8_t>& mods,
                const std::vector<uint8_t>& is_func,
                int size, int mask) {
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const size_t idx = static_cast<size_t>(y * size + x);
            if (is_func[idx]) continue;
            bool invert = false;
            switch (mask) {
                case 0: invert = ((x + y) % 2) == 0; break;
                case 1: invert = (y % 2) == 0; break;
                case 2: invert = (x % 3) == 0; break;
                case 3: invert = ((x + y) % 3) == 0; break;
                case 4: invert = ((x / 3 + y / 2) % 2) == 0; break;
                case 5: invert = ((x * y) % 2 + (x * y) % 3) == 0; break;
                case 6: invert = (((x * y) % 2 + (x * y) % 3) % 2) == 0; break;
                case 7: invert = (((x + y) % 2 + (x * y) % 3) % 2) == 0; break;
                default: break;
            }
            if (invert) {
                mods[idx] ^= 1u;
            }
        }
    }
}

int count_finder_like_patterns(const std::array<int, 7>& hist) {
    const int n = hist[1];
    if (n <= 0) return 0;
    const bool core = (hist[2] == n && hist[3] == 3 * n && hist[4] == n && hist[5] == n);
    int found = 0;
    if (core && hist[0] >= 4 * n && hist[6] >= n) ++found;
    if (core && hist[6] >= 4 * n && hist[0] >= n) ++found;
    return found;
}

int compute_penalty_score(const std::vector<uint8_t>& mods, int size) {
    int penalty = 0;

    auto eval_line = [&](bool horizontal) {
        for (int a = 0; a < size; ++a) {
            bool run_color = false;
            int  run_len   = 0;
            std::array<int, 7> hist{};
            auto push_hist = [&](int len) {
                for (int k = 6; k > 0; --k) hist[static_cast<size_t>(k)] = hist[static_cast<size_t>(k - 1)];
                hist[0] = len;
            };
            for (int b = 0; b < size; ++b) {
                const int x = horizontal ? b : a;
                const int y = horizontal ? a : b;
                const bool c = mods[static_cast<size_t>(y * size + x)] != 0;
                if (c == run_color) {
                    ++run_len;
                    if (run_len == 5) penalty += 3;
                    else if (run_len > 5) penalty += 1;
                } else {
                    push_hist(run_len);
                    if (!run_color) {
                        penalty += count_finder_like_patterns(hist) * 40;
                    }
                    run_color = c;
                    run_len   = 1;
                }
            }
            push_hist(run_len);
            if (!run_color) {
                penalty += count_finder_like_patterns(hist) * 40;
            }
        }
    };

    // Rules 1 & 3 (horizontal & vertical runs + finder-like patterns)
    eval_line(true);
    eval_line(false);

    // Rule 2: 2x2 blocks of same color
    for (int y = 0; y + 1 < size; ++y) {
        for (int x = 0; x + 1 < size; ++x) {
            const uint8_t c = mods[static_cast<size_t>(y * size + x)];
            if (c == mods[static_cast<size_t>(y * size + (x + 1))] &&
                c == mods[static_cast<size_t>((y + 1) * size + x)] &&
                c == mods[static_cast<size_t>((y + 1) * size + (x + 1))]) {
                penalty += 3;
            }
        }
    }

    // Rule 4: balance of dark and light modules
    int dark = 0;
    for (uint8_t m : mods) dark += (m != 0) ? 1 : 0;
    const int total = size * size;
    const int k = std::abs(dark * 20 - total * 10 + total - 1) / total - 1;
    penalty += std::max(0, k) * 10;
    return penalty;
}

} // namespace

bool encode_qr_text(const std::string& text, QrCode& out_qr, QrEccLevel ecc) {
    out_qr = QrCode{};
    const size_t byte_len = text.size();

    int chosen_ver = 0;
    int data_capacity_cw = 0;
    int ec_per_block = 0;
    int num_blocks = 0;
    int total_cw = 0;

    for (int v = 1; v <= 10; ++v) {
        const auto& sp = kVersionSpecs[v];
        const int ecpb = (ecc == QrEccLevel::Low) ? sp.ec_per_block_l : sp.ec_per_block_m;
        const int nblk = (ecc == QrEccLevel::Low) ? sp.num_blocks_l   : sp.num_blocks_m;
        const int dcw  = static_cast<int>(sp.total_cw) - ecpb * nblk;
        const int cc_bits = (v <= 9) ? 8 : 16;
        const size_t needed_bits = 4u + static_cast<size_t>(cc_bits) + byte_len * 8u;
        if (needed_bits <= static_cast<size_t>(dcw) * 8u) {
            chosen_ver       = v;
            data_capacity_cw = dcw;
            ec_per_block     = ecpb;
            num_blocks       = nblk;
            total_cw         = static_cast<int>(sp.total_cw);
            break;
        }
    }
    if (chosen_ver == 0) {
        return false; // Payload exceeds Version 10 capacity at chosen ECC level
    }

    // 1. Encode Byte-mode bitstream + terminator + padding
    BitBuffer bb;
    bb.append_bits(0x4u, 4); // Byte mode indicator
    bb.append_bits(static_cast<uint32_t>(byte_len), (chosen_ver <= 9) ? 8 : 16);
    for (unsigned char ch : text) {
        bb.append_bits(static_cast<uint32_t>(ch), 8);
    }

    const size_t data_cap_bits = static_cast<size_t>(data_capacity_cw) * 8u;
    const size_t term_bits = std::min<size_t>(4u, data_cap_bits - bb.bit_size());
    bb.append_bits(0u, static_cast<int>(term_bits));
    while ((bb.bit_size() & 7u) != 0u) {
        bb.append_bits(0u, 1);
    }
    uint8_t pad_byte = 0xECu;
    while (bb.bit_size() < data_cap_bits) {
        bb.append_bits(pad_byte, 8);
        pad_byte = (pad_byte == 0xECu) ? 0x11u : 0xECu;
    }

    const std::vector<uint8_t> data_bytes = bb.to_bytes();

    // 2. Split into Reed-Solomon blocks & interleave data + ECC codewords
    const int num_long_blocks  = total_cw % num_blocks;
    const int num_short_blocks = num_blocks - num_long_blocks;
    const int short_block_len  = total_cw / num_blocks;
    const int short_data_len   = short_block_len - ec_per_block;

    const std::vector<uint8_t> rs_div = rs_compute_divisor(ec_per_block);
    std::vector<std::vector<uint8_t>> data_blocks;
    std::vector<std::vector<uint8_t>> ec_blocks;
    data_blocks.reserve(static_cast<size_t>(num_blocks));
    ec_blocks.reserve(static_cast<size_t>(num_blocks));

    size_t offset = 0;
    for (int b = 0; b < num_blocks; ++b) {
        const size_t dlen = static_cast<size_t>(short_data_len + (b < num_short_blocks ? 0 : 1));
        std::vector<uint8_t> db(data_bytes.begin() + static_cast<std::ptrdiff_t>(offset),
                                data_bytes.begin() + static_cast<std::ptrdiff_t>(offset + dlen));
        offset += dlen;
        std::vector<uint8_t> eb = rs_compute_remainder(db.data(), db.size(), rs_div);
        data_blocks.push_back(std::move(db));
        ec_blocks.push_back(std::move(eb));
    }

    std::vector<uint8_t> final_codewords;
    final_codewords.reserve(static_cast<size_t>(total_cw));
    const size_t max_data_len = static_cast<size_t>(short_data_len + (num_long_blocks > 0 ? 1 : 0));
    for (size_t i = 0; i < max_data_len; ++i) {
        for (int b = 0; b < num_blocks; ++b) {
            if (i < data_blocks[static_cast<size_t>(b)].size()) {
                final_codewords.push_back(data_blocks[static_cast<size_t>(b)][i]);
            }
        }
    }
    for (int i = 0; i < ec_per_block; ++i) {
        for (int b = 0; b < num_blocks; ++b) {
            final_codewords.push_back(ec_blocks[static_cast<size_t>(b)][static_cast<size_t>(i)]);
        }
    }

    // 3. Build function patterns
    const int size = 17 + 4 * chosen_ver;
    std::vector<uint8_t> mods(static_cast<size_t>(size * size), 0);
    std::vector<uint8_t> is_func(static_cast<size_t>(size * size), 0);

    for (int i = 0; i < size; ++i) {
        set_func_module(mods, is_func, size, 6, i, (i % 2) == 0);
        set_func_module(mods, is_func, size, i, 6, (i % 2) == 0);
    }

    draw_finder_pattern(mods, is_func, size, 3, 3);
    draw_finder_pattern(mods, is_func, size, size - 4, 3);
    draw_finder_pattern(mods, is_func, size, 3, size - 4);

    const std::vector<int> align_pos = alignment_positions(chosen_ver);
    const size_t na = align_pos.size();
    for (size_t i = 0; i < na; ++i) {
        for (size_t j = 0; j < na; ++j) {
            if ((i == 0 && j == 0) || (i == 0 && j + 1 == na) || (i + 1 == na && j == 0)) {
                continue;
            }
            draw_alignment_pattern(mods, is_func, size, align_pos[i], align_pos[j]);
        }
    }

    draw_format_bits(mods, is_func, size, ecc, 0);
    draw_version_bits(mods, is_func, size, chosen_ver);

    // 4. Zigzag data placement
    size_t bit_idx = 0;
    const size_t total_bits = final_codewords.size() * 8u;
    for (int right = size - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (int vert = 0; vert < size; ++vert) {
            for (int j = 0; j < 2; ++j) {
                const int x = right - j;
                const bool upward = (((right + 1) & 2) == 0);
                const int y = upward ? (size - 1 - vert) : vert;
                const size_t idx = static_cast<size_t>(y * size + x);
                if (!is_func[idx] && bit_idx < total_bits) {
                    const bool bit = ((final_codewords[bit_idx >> 3] >> (7u - (bit_idx & 7u))) & 1u) != 0;
                    mods[idx] = bit ? 1u : 0u;
                    ++bit_idx;
                }
            }
        }
    }

    // 5. Evaluate all 8 masks and pick the lowest penalty score
    int best_mask    = 0;
    int best_penalty = INT_MAX;
    for (int m = 0; m < 8; ++m) {
        apply_mask(mods, is_func, size, m);
        draw_format_bits(mods, is_func, size, ecc, m);
        const int pen = compute_penalty_score(mods, size);
        if (pen < best_penalty) {
            best_penalty = pen;
            best_mask    = m;
        }
        apply_mask(mods, is_func, size, m); // Revert
    }
    apply_mask(mods, is_func, size, best_mask);
    draw_format_bits(mods, is_func, size, ecc, best_mask);

    out_qr.version = chosen_ver;
    out_qr.size    = size;
    out_qr.modules = std::move(mods);
    return true;
}

std::string render_qr_unicode_halfblocks(const QrCode& qr,
                                         int quiet_zone,
                                         bool invert_for_dark_bg) {
    if (!qr.valid()) return {};
    const int qz = std::max(0, quiet_zone);
    const int full = qr.size + qz * 2;

    auto sample = [&](int x, int y) -> bool {
        const bool dark_mod = qr.get(x - qz, y - qz);
        // On a dark terminal, foreground ink is bright white while background is dark;
        // inverting emits bright foreground for light modules and dark background for dark modules,
        // creating an authentic black-on-white QR code!
        return invert_for_dark_bg ? !dark_mod : dark_mod;
    };

    std::string out;
    out.reserve(static_cast<size_t>((full / 2 + 1) * (full * 3 + 2)));
    for (int y = 0; y < full; y += 2) {
        for (int x = 0; x < full; ++x) {
            const bool top = sample(x, y);
            const bool bot = (y + 1 < full) ? sample(x, y + 1) : invert_for_dark_bg;
            if (top && bot) {
                out += "\xE2\x96\x88"; // '█'
            } else if (top && !bot) {
                out += "\xE2\x96\x80"; // '▀'
            } else if (!top && bot) {
                out += "\xE2\x96\x84"; // '▄'
            } else {
                out += ' ';
            }
        }
        out += '\n';
    }
    return out;
}

std::string render_qr_ascii(const QrCode& qr,
                            int quiet_zone,
                            bool invert_for_dark_bg) {
    if (!qr.valid()) return {};
    const int qz = std::max(0, quiet_zone);
    const int full = qr.size + qz * 2;
    std::string out;
    out.reserve(static_cast<size_t>(full * (full * 2 + 1)));
    for (int y = 0; y < full; ++y) {
        for (int x = 0; x < full; ++x) {
            const bool dark_mod = qr.get(x - qz, y - qz);
            const bool fg = invert_for_dark_bg ? !dark_mod : dark_mod;
            out += fg ? "##" : "  ";
        }
        out += '\n';
    }
    return out;
}

} // namespace xcm::net
