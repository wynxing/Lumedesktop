#include <windows.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

// Precompiles visualizer_core.hlsl at build time so LumeShell.exe needs no
// runtime D3DCompiler dependency.
int wmain(int argc, wchar_t** argv) {
    if (argc != 3) {
        std::cerr << "usage: compile-visualizer-shaders <input.hlsl> <output.h>\n";
        return 2;
    }

    std::ifstream input(argv[1], std::ios::binary);
    if (!input) {
        std::cerr << "Failed to open HLSL source\n";
        return 3;
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    const std::string source = buffer.str();
    if (source.empty()) {
        std::cerr << "HLSL source is empty\n";
        return 3;
    }

    std::ofstream output(argv[2], std::ios::binary | std::ios::trunc);
    if (!output) {
        std::cerr << "Failed to create bytecode header\n";
        return 4;
    }

    output << "#pragma once\n\nnamespace lume::platform::windows::visualizer_bytecode {\n\n";

    struct Entry {
        const char* name;
        const char* entryPoint;
        const char* target;
    };
    const Entry entries[] = {
        {"kParticlesVs", "ParticlesVs", "vs_5_0"},
        {"kParticlesPs", "ParticlesPs", "ps_5_0"},
        {"kStarRiverVs", "StarRiverVs", "vs_5_0"},
        {"kStarRiverPs", "StarRiverPs", "ps_5_0"},
        {"kLumiereVs", "LumiereVs", "vs_5_0"},
        {"kLumierePs", "LumierePs", "ps_5_0"},
        {"kMotifVs", "MotifVs", "vs_5_0"},
        {"kMotifPs", "MotifPs", "ps_5_0"},
        {"kLyricsVs", "LyricsVs", "vs_5_0"},
        {"kLyricsPs", "LyricsPs", "ps_5_0"},
    };

    for (const auto& entry : entries) {
        Microsoft::WRL::ComPtr<ID3DBlob> code;
        Microsoft::WRL::ComPtr<ID3DBlob> errors;
        const HRESULT hr = D3DCompile(source.data(), source.size(), "visualizer_core.hlsl",
            nullptr, nullptr, entry.entryPoint, entry.target,
            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, code.GetAddressOf(), errors.GetAddressOf());
        if (FAILED(hr) || !code) {
            std::cerr << "Visualizer shader compile failed: " << entry.entryPoint << '\n';
            if (errors) {
                std::cerr.write(static_cast<const char*>(errors->GetBufferPointer()),
                    static_cast<std::streamsize>(errors->GetBufferSize()));
            }
            return 5;
        }
        output << "inline constexpr unsigned char " << entry.name << "[] = {\n";
        const auto* bytes = static_cast<const unsigned char*>(code->GetBufferPointer());
        const std::size_t size = code->GetBufferSize();
        for (std::size_t i = 0; i < size; ++i) {
            output << static_cast<unsigned>(bytes[i]) << ',';
            if ((i % 24) == 23) output << '\n';
        }
        output << "\n};\n\n";
    }

    output << "}  // namespace lume::platform::windows::visualizer_bytecode\n";
    output.close();
    return output ? 0 : 6;
}
