#pragma once

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace lume::platform::windows::native_ui {

struct QrMatrix {
    int size = 0;
    std::vector<std::uint8_t> modules;  // 1 = dark, 0 = light (row-major, size * size)

    bool At(int row, int col) const noexcept {
        if (row < 0 || col < 0 || row >= size || col >= size) return false;
        return modules[static_cast<std::size_t>(row) * static_cast<std::size_t>(size) +
            static_cast<std::size_t>(col)] != 0;
    }
};

// Pure ISO/IEC 18004 Byte-mode QR encoder (Versions 1..12, EC-Level M, <= 287 bytes).
std::optional<QrMatrix> EncodeQrMatrix(std::string_view utf8Text) noexcept;

}  // namespace lume::platform::windows::native_ui
