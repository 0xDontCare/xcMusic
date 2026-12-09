#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace xcm::net {

enum class QrEccLevel : uint8_t {
    Low    = 0, // ~7% error recovery
    Medium = 1  // ~15% error recovery
};

struct QrCode {
    int                  version = 0; // 1..10
    int                  size    = 0; // 17 + 4 * version
    std::vector<uint8_t> modules;     // size * size (0 = light, 1 = dark)

    bool valid() const noexcept {
        return version >= 1 && size > 0 && modules.size() == static_cast<size_t>(size * size);
    }

    bool get(int x, int y) const noexcept {
        if (x < 0 || y < 0 || x >= size || y >= size) return false;
        return modules[static_cast<size_t>(y * size + x)] != 0;
    }
};

// Zero-dependency ISO/IEC 18004 QR Code encoder (Byte mode, Versions 1..10, ECC Low/Medium).
// Automatically selects the smallest QR version that holds `text` (up to 271 bytes at ECC Low).
bool encode_qr_text(const std::string& text,
                    QrCode& out_qr,
                    QrEccLevel ecc = QrEccLevel::Low);

// Compact terminal renderer using UTF-8 half-block glyphs ('▀', '▄', '█', ' '),
// halving vertical row count so even Version 7 QRs fit cleanly in standard terminals.
// Set `invert_for_dark_bg = true` for dark terminals (white quiet zone + dark modules).
std::string render_qr_unicode_halfblocks(const QrCode& qr,
                                         int quiet_zone = 2,
                                         bool invert_for_dark_bg = true);

// Pure 7-bit ASCII terminal renderer ('##' / '  ') for Windows 7 legacy CMD codepages.
std::string render_qr_ascii(const QrCode& qr,
                            int quiet_zone = 2,
                            bool invert_for_dark_bg = false);

} // namespace xcm::net
