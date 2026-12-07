#include "platform/windows/native_ui/qr_encode.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace lume::platform::windows::native_ui {
namespace {

struct VersionSpec {
    int version;
    int size;
    int totalCodewords;
    int ecPerBlock;
    int g1Blocks;
    int g1Data;
    int g2Blocks;
    int g2Data;
};

constexpr VersionSpec kSpecs[] = {
    {1, 21, 26, 10, 1, 16, 0, 0},
    {2, 25, 44, 16, 1, 28, 0, 0},
    {3, 29, 70, 26, 1, 44, 0, 0},
    {4, 33, 100, 18, 2, 32, 0, 0},
    {5, 37, 134, 24, 2, 43, 0, 0},
    {6, 41, 172, 16, 4, 27, 0, 0},
    {7, 45, 196, 18, 4, 31, 0, 0},
    {8, 49, 242, 22, 2, 38, 2, 39},
    {9, 53, 292, 22, 3, 36, 2, 37},
    {10, 57, 346, 26, 4, 43, 1, 44},
    {11, 61, 404, 30, 1, 50, 4, 51},
    {12, 65, 466, 22, 6, 36, 2, 37},
};

std::uint8_t GfMul(std::uint8_t x, std::uint8_t y) noexcept {
    int z = 0;
    for (int i = 7; i >= 0; --i) {
        z = (z << 1) ^ ((z >> 7) * 0x11D);
        z ^= ((y >> i) & 1) * x;
    }
    return static_cast<std::uint8_t>(z);
}

std::vector<std::uint8_t> RsDivisor(int degree) {
    std::vector<std::uint8_t> res(static_cast<std::size_t>(degree), 0);
    res.back() = 1;
    std::uint8_t root = 1;
    for (int i = 0; i < degree; ++i) {
        for (int j = 0; j < degree; ++j) {
            res[j] = GfMul(res[j], root);
            if (j + 1 < degree) res[j] ^= res[j + 1];
        }
        root = GfMul(root, 0x02);
    }
    return res;
}

std::vector<std::uint8_t> RsRemainder(const std::vector<std::uint8_t>& data,
    const std::vector<std::uint8_t>& divisor) {
    std::vector<std::uint8_t> rem(divisor.size(), 0);
    for (std::uint8_t b : data) {
        const std::uint8_t factor = b ^ rem[0];
        std::rotate(rem.begin(), rem.begin() + 1, rem.end());
        rem.back() = 0;
        for (std::size_t i = 0; i < divisor.size(); ++i) {
            rem[i] ^= GfMul(divisor[i], factor);
        }
    }
    return rem;
}

void AppendBits(std::vector<std::uint8_t>& bb, int& bitCount, std::uint32_t val, int len) {
    for (int i = len - 1; i >= 0; --i) {
        if ((bitCount & 7) == 0) bb.push_back(0);
        if ((val >> i) & 1u) {
            bb.back() |= static_cast<std::uint8_t>(1u << (7 - (bitCount & 7)));
        }
        ++bitCount;
    }
}

void SetFunctionModule(std::vector<std::uint8_t>& mods, std::vector<bool>& isFunc,
    int size, int r, int c, bool dark) {
    if (r < 0 || c < 0 || r >= size || c >= size) return;
    const std::size_t idx = static_cast<std::size_t>(r) * static_cast<std::size_t>(size) +
        static_cast<std::size_t>(c);
    mods[idx] = dark ? 1 : 0;
    isFunc[idx] = true;
}

void DrawFinderPattern(std::vector<std::uint8_t>& mods, std::vector<bool>& isFunc,
    int size, int cr, int cc) {
    for (int dy = -4; dy <= 4; ++dy) {
        for (int dx = -4; dx <= 4; ++dx) {
            const int dist = std::max(std::abs(dx), std::abs(dy));
            const int r = cr + dy;
            const int c = cc + dx;
            if (r >= 0 && r < size && c >= 0 && c < size) {
                SetFunctionModule(mods, isFunc, size, r, c, dist != 2 && dist != 4);
            }
        }
    }
}

void DrawAlignmentPattern(std::vector<std::uint8_t>& mods, std::vector<bool>& isFunc,
    int size, int cr, int cc) {
    for (int dy = -2; dy <= 2; ++dy) {
        for (int dx = -2; dx <= 2; ++dx) {
            SetFunctionModule(mods, isFunc, size, cr + dy, cc + dx,
                std::max(std::abs(dx), std::abs(dy)) != 1);
        }
    }
}

void DrawVersionBits(std::vector<std::uint8_t>& mods, std::vector<bool>& isFunc,
    int size, int version) {
    if (version < 7) return;
    int rem = version;
    for (int i = 0; i < 12; ++i) rem = (rem << 1) ^ ((rem >> 11) * 0x1F25);
    const std::uint32_t bits = static_cast<std::uint32_t>(version << 12) | static_cast<std::uint32_t>(rem);
    for (int i = 0; i < 18; ++i) {
        const bool bit = ((bits >> i) & 1u) != 0;
        const int a = size - 11 + i % 3;
        const int b = i / 3;
        SetFunctionModule(mods, isFunc, size, a, b, bit);
        SetFunctionModule(mods, isFunc, size, b, a, bit);
    }
}

void DrawFormatBits(std::vector<std::uint8_t>& mods, std::vector<bool>& isFunc,
    int size, int mask) {
    // EC-Level M = 0 (binary 00)
    const int data = mask & 7;
    int rem = data;
    for (int i = 0; i < 10; ++i) rem = (rem << 1) ^ ((rem >> 9) * 0x537);
    const std::uint32_t bits = (static_cast<std::uint32_t>(data << 10) | static_cast<std::uint32_t>(rem)) ^ 0x5412u;

    for (int i = 0; i <= 5; ++i) SetFunctionModule(mods, isFunc, size, 8, i, ((bits >> (14 - i)) & 1u) != 0);
    SetFunctionModule(mods, isFunc, size, 8, 7, ((bits >> 8) & 1u) != 0);
    SetFunctionModule(mods, isFunc, size, 8, 8, ((bits >> 7) & 1u) != 0);
    SetFunctionModule(mods, isFunc, size, 7, 8, ((bits >> 6) & 1u) != 0);
    for (int i = 9; i < 15; ++i) SetFunctionModule(mods, isFunc, size, 14 - i, 8, ((bits >> (14 - i)) & 1u) != 0);

    for (int i = 0; i < 7; ++i) SetFunctionModule(mods, isFunc, size, size - 1 - i, 8, ((bits >> (14 - i)) & 1u) != 0);
    for (int i = 7; i < 15; ++i) SetFunctionModule(mods, isFunc, size, 8, size - 15 + i, ((bits >> (14 - i)) & 1u) != 0);
    SetFunctionModule(mods, isFunc, size, size - 8, 8, true);
}

bool MaskBit(int mask, int r, int c) noexcept {
    switch (mask) {
    case 0: return ((r + c) % 2) == 0;
    case 1: return (r % 2) == 0;
    case 2: return (c % 3) == 0;
    case 3: return ((r + c) % 3) == 0;
    case 4: return ((r / 2 + c / 3) % 2) == 0;
    case 5: return ((r * c) % 2 + (r * c) % 3) == 0;
    case 6: return (((r * c) % 2 + (r * c) % 3) % 2) == 0;
    case 7: return (((r + c) % 2 + (r * c) % 3) % 2) == 0;
    default: return false;
    }
}

int FinderPenalty(const std::array<int, 7>& runs, int size) noexcept {
    const int n = runs[1];
    if (n <= 0 || runs[2] != n || runs[3] != n * 3 || runs[4] != n || runs[5] != n) return 0;
    int score = 0;
    if (runs[0] >= n * 4 && runs[6] >= n) score += 40;
    if (runs[6] >= n * 4 && runs[0] >= n) score += 40;
    (void)size;
    return score;
}

int EvaluatePenalty(const std::vector<std::uint8_t>& mods, int size) noexcept {
    int penalty = 0;
    const auto at = [&](int r, int c) {
        return mods[static_cast<std::size_t>(r) * static_cast<std::size_t>(size) + static_cast<std::size_t>(c)] != 0;
    };

    for (int r = 0; r < size; ++r) {
        bool runColor = false;
        int runX = 0;
        std::array<int, 7> runs{};
        for (int c = 0; c < size; ++c) {
            if (at(r, c) == runColor) {
                ++runX;
                if (runX == 5) penalty += 3;
                else if (runX > 5) ++penalty;
            } else {
                std::rotate(runs.rbegin(), runs.rbegin() + 1, runs.rend());
                runs[0] = runX;
                if (!runColor) penalty += FinderPenalty(runs, size);
                runColor = at(r, c);
                runX = 1;
            }
        }
        std::rotate(runs.rbegin(), runs.rbegin() + 1, runs.rend());
        runs[0] = runX;
        std::rotate(runs.rbegin(), runs.rbegin() + 1, runs.rend());
        runs[0] = size;
        if (!runColor) penalty += FinderPenalty(runs, size);
    }

    for (int c = 0; c < size; ++c) {
        bool runColor = false;
        int runY = 0;
        std::array<int, 7> runs{};
        for (int r = 0; r < size; ++r) {
            if (at(r, c) == runColor) {
                ++runY;
                if (runY == 5) penalty += 3;
                else if (runY > 5) ++penalty;
            } else {
                std::rotate(runs.rbegin(), runs.rbegin() + 1, runs.rend());
                runs[0] = runY;
                if (!runColor) penalty += FinderPenalty(runs, size);
                runColor = at(r, c);
                runY = 1;
            }
        }
        std::rotate(runs.rbegin(), runs.rbegin() + 1, runs.rend());
        runs[0] = runY;
        std::rotate(runs.rbegin(), runs.rbegin() + 1, runs.rend());
        runs[0] = size;
        if (!runColor) penalty += FinderPenalty(runs, size);
    }

    int darkCount = 0;
    for (int r = 0; r < size; ++r) {
        for (int c = 0; c < size; ++c) {
            if (at(r, c)) ++darkCount;
            if (r + 1 < size && c + 1 < size) {
                const bool b = at(r, c);
                if (b == at(r, c + 1) && b == at(r + 1, c) && b == at(r + 1, c + 1)) penalty += 3;
            }
        }
    }
    const int total = size * size;
    const int k = std::abs(darkCount * 20 - total * 10) / total;
    penalty += (k / 2) * 10;
    return penalty;
}

}  // namespace

std::optional<QrMatrix> EncodeQrMatrix(std::string_view utf8Text) noexcept {
    if (utf8Text.empty() || utf8Text.size() > 287) return {};
    try {
        const VersionSpec* chosen = nullptr;
        for (const auto& spec : kSpecs) {
            const int totalDataBytes = spec.g1Blocks * spec.g1Data + spec.g2Blocks * spec.g2Data;
            const int headerBits = spec.version >= 10 ? 20 : 12;
            const int neededBits = headerBits + static_cast<int>(utf8Text.size()) * 8;
            if (neededBits <= totalDataBytes * 8) {
                chosen = &spec;
                break;
            }
        }
        if (!chosen) return {};

        const int dataCodewords = chosen->g1Blocks * chosen->g1Data + chosen->g2Blocks * chosen->g2Data;
        const int dataCapBits = dataCodewords * 8;

        std::vector<std::uint8_t> bb;
        int bitCount = 0;
        AppendBits(bb, bitCount, 0x4u, 4);
        AppendBits(bb, bitCount, static_cast<std::uint32_t>(utf8Text.size()), chosen->version >= 10 ? 16 : 8);
        for (unsigned char ch : utf8Text) AppendBits(bb, bitCount, ch, 8);

        const int termLen = std::min(4, dataCapBits - bitCount);
        AppendBits(bb, bitCount, 0u, termLen);
        AppendBits(bb, bitCount, 0u, (8 - (bitCount & 7)) & 7);
        for (std::uint8_t padByte = 0xEC; static_cast<int>(bb.size()) < dataCodewords;
             padByte ^= 0xEC ^ 0x11) {
            bb.push_back(padByte);
        }

        const auto divisor = RsDivisor(chosen->ecPerBlock);
        const int numBlocks = chosen->g1Blocks + chosen->g2Blocks;
        std::vector<std::vector<std::uint8_t>> blocksData(static_cast<std::size_t>(numBlocks));
        std::vector<std::vector<std::uint8_t>> blocksEc(static_cast<std::size_t>(numBlocks));

        std::size_t offset = 0;
        for (int i = 0; i < numBlocks; ++i) {
            const int dLen = (i < chosen->g1Blocks) ? chosen->g1Data : chosen->g2Data;
            blocksData[i].assign(bb.begin() + static_cast<std::ptrdiff_t>(offset),
                bb.begin() + static_cast<std::ptrdiff_t>(offset + dLen));
            offset += static_cast<std::size_t>(dLen);
            blocksEc[i] = RsRemainder(blocksData[i], divisor);
        }

        std::vector<std::uint8_t> codewords;
        codewords.reserve(static_cast<std::size_t>(chosen->totalCodewords));
        const int maxDataLen = std::max(chosen->g1Data, chosen->g2Data);
        for (int i = 0; i < maxDataLen; ++i) {
            for (int b = 0; b < numBlocks; ++b) {
                if (i < static_cast<int>(blocksData[b].size())) codewords.push_back(blocksData[b][i]);
            }
        }
        for (int i = 0; i < chosen->ecPerBlock; ++i) {
            for (int b = 0; b < numBlocks; ++b) codewords.push_back(blocksEc[b][i]);
        }

        const int size = chosen->size;
        std::vector<std::uint8_t> baseMods(static_cast<std::size_t>(size) * static_cast<std::size_t>(size), 0);
        std::vector<bool> isFunc(baseMods.size(), false);

        for (int i = 0; i < size; ++i) {
            SetFunctionModule(baseMods, isFunc, size, 6, i, i % 2 == 0);
            SetFunctionModule(baseMods, isFunc, size, i, 6, i % 2 == 0);
        }
        DrawFinderPattern(baseMods, isFunc, size, 3, 3);
        DrawFinderPattern(baseMods, isFunc, size, 3, size - 4);
        DrawFinderPattern(baseMods, isFunc, size, size - 4, 3);

        if (chosen->version >= 2) {
            const int numAlign = chosen->version / 7 + 2;
            const int step = (chosen->version == 32) ? 26
                : ((size - 13) / (numAlign - 1) + 1) & ~1;
            std::vector<int> pos;
            pos.push_back(6);
            for (int p = size - 7; static_cast<int>(pos.size()) < numAlign; p -= step) pos.push_back(p);
            std::reverse(pos.begin() + 1, pos.end());
            for (std::size_t i = 0; i < pos.size(); ++i) {
                for (std::size_t j = 0; j < pos.size(); ++j) {
                    if ((i == 0 && j == 0) || (i == 0 && j == pos.size() - 1) ||
                        (i == pos.size() - 1 && j == 0)) continue;
                    DrawAlignmentPattern(baseMods, isFunc, size, pos[i], pos[j]);
                }
            }
        }
        DrawFormatBits(baseMods, isFunc, size, 0);
        DrawVersionBits(baseMods, isFunc, size, chosen->version);

        // Zigzag codeword bit placement
        std::size_t bitIdx = 0;
        const std::size_t totalBits = codewords.size() * 8;
        for (int right = size - 1; right >= 1; right -= 2) {
            if (right == 6) right = 5;
            for (int vert = 0; vert < size; ++vert) {
                for (int j = 0; j < 2; ++j) {
                    const int col = right - j;
                    const bool upward = ((right + 1) & 2) == 0;
                    const int row = upward ? (size - 1 - vert) : vert;
                    const std::size_t idx = static_cast<std::size_t>(row) * static_cast<std::size_t>(size) +
                        static_cast<std::size_t>(col);
                    if (!isFunc[idx] && bitIdx < totalBits) {
                        const bool dark = ((codewords[bitIdx >> 3] >> (7 - (bitIdx & 7))) & 1u) != 0;
                        baseMods[idx] = dark ? 1 : 0;
                        ++bitIdx;
                    }
                }
            }
        }

        int bestMask = 0;
        int minPenalty = 1000000000;
        std::vector<std::uint8_t> bestMods;
        for (int m = 0; m < 8; ++m) {
            auto masked = baseMods;
            DrawFormatBits(masked, isFunc, size, m);
            for (int r = 0; r < size; ++r) {
                for (int c = 0; c < size; ++c) {
                    const std::size_t idx = static_cast<std::size_t>(r) * static_cast<std::size_t>(size) +
                        static_cast<std::size_t>(c);
                    if (!isFunc[idx] && MaskBit(m, r, c)) masked[idx] ^= 1u;
                }
            }
            const int pen = EvaluatePenalty(masked, size);
            if (pen < minPenalty) {
                minPenalty = pen;
                bestMask = m;
                bestMods = std::move(masked);
            }
        }
        (void)bestMask;

        QrMatrix out;
        out.size = size;
        out.modules = std::move(bestMods);
        return out;
    } catch (...) {
        return {};
    }
}

}  // namespace lume::platform::windows::native_ui
