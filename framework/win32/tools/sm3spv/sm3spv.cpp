#include <cstdio>
#include <cstring>
#include <algorithm>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "ir/ir.h"
#include "ir/ir_builder.h"
#include "ir/ir_legalize.h"
#include "ir/passes/ir_pass_lower_io.h"
#include "sm3/sm3_converter.h"
#include "spirv/spirv_builder.h"
#include "spirv/spirv_mapping.h"
#include "util/util_byte_stream.h"

#include "spirv_cross.hpp"
#include "sm3msl.h"

using namespace dxbc_spv;

namespace {

// Vulkan descriptor layout:
//   set 0, binding 0..8  : constant buffers (SM3_CBV_*)
//   set 1, binding 0..15 : sampled images (SRV)
//   set 2, binding 0..15 : samplers
struct VkMapping : spirv::ResourceMapping {
    uint32_t stage;
    explicit VkMapping(uint32_t s) : stage(s) {}
    spirv::DescriptorBinding mapDescriptor(ir::ScalarType type, uint32_t space, uint32_t index) override {
        (void)space;
        spirv::DescriptorBinding b;
        b.set = stage; // 0 = VS, 1 = PS
        if (type == ir::ScalarType::eCbv)          b.binding = index;
        else if (type == ir::ScalarType::eSrv)     b.binding = 16u + index;
        else if (type == ir::ScalarType::eSampler) b.binding = 32u + index;
        else                                       b.binding = index;
        return b;
    }
    uint32_t mapPushData(ir::ShaderStageMask) override { return 0; }
};

struct Decl { uint32_t reg, usage, index; };
struct Info {
    std::string name;
    uint32_t hash = 0, stage = 0, major = 0, minor = 0;
    std::vector<Decl> inputs, outputs;
    uint32_t sampler_types[16] = {0};
    uint32_t cbv_mask = 0;
};

void scan_tokens(const std::vector<uint32_t> &t, Info &info) {
    info.stage = (t[0] >> 16) == 0xFFFE ? SM3_STAGE_VERTEX : SM3_STAGE_PIXEL;
    info.major = (t[0] >> 8) & 0xFF; info.minor = t[0] & 0xFF;
    for (size_t i = 1; i < t.size() && t[i] != 0x0000FFFFu;) {
        uint32_t op = t[i] & 0xFFFF;
        size_t len = op == 0xFFFE ? (t[i] >> 16) : ((t[i] >> 24) & 0xF);
        if (op == 0x1F && i + 2 < t.size()) {
            uint32_t d = t[i + 1], r = t[i + 2];
            uint32_t type = ((r >> 28) & 7) | ((r >> 8) & 0x18), num = r & 0x7FF;
            if (type == 10) { if (num < 16) info.sampler_types[num] = (d >> 27) & 0xF; }
            else if (type == 1) info.inputs.push_back({num, d & 0x1F, (d >> 16) & 0xF});
            else if (type == 6) info.outputs.push_back({num, d & 0x1F, (d >> 16) & 0xF});
        }
        i += 1 + len;
    }
}

bool convert(const std::vector<uint32_t> &tokens, Info &info, std::vector<uint32_t> &spv, std::string &err) {
    ir::Builder builder;
    util::ByteReader reader(tokens.data(), tokens.size() * 4);
    sm3::Converter::Options o = {};
    o.name = info.name.c_str();
    o.includeDebugNames = false;
    sm3::Converter converter(reader, o);
    if (!converter.convertShader(builder)) { err = "sm3 conversion failed"; return false; }

    ir::CompileOptions co = {};
    co.cseOptions.relocateDescriptorLoad = true;
    co.descriptorIndexing.optimizeDescriptorIndexing = true;
    ir::legalizeIr(builder, co);

    {
        ir::LowerIoPass pass(builder);
        pass.lowerSampleCountToSpecConstant(0u);
        static const ir::BuiltIn order[SM3_CBV_COUNT] = {
            ir::BuiltIn::eLegacyConstFloat, ir::BuiltIn::eLegacyConstInt, ir::BuiltIn::eLegacyConstBool,
            ir::BuiltIn::eLegacyAlphaTest, ir::BuiltIn::eLegacyFog, ir::BuiltIn::eLegacyClipPlanes,
            ir::BuiltIn::eLegacyPointArgs, ir::BuiltIn::eLegacySamplerState, ir::BuiltIn::eLegacyTextureStage,
        };
        for (uint32_t k = 0; k < SM3_CBV_COUNT; k++) pass.lowerLegacyBuiltInToCbv(order[k], 0u, k);
    }

    VkMapping mapping(info.stage);
    spirv::SpirvBuilder::Options so = {};
    so.includeDebugNames = false;
    so.floatControls2 = false;
    so.supportedRoundModesF16 = so.supportedRoundModesF32 = so.supportedRoundModesF64 = ir::RoundMode::eNearestEven | ir::RoundMode::eZero;
    so.supportedDenormModesF16 = so.supportedDenormModesF32 = so.supportedDenormModesF64 = ir::DenormMode::eFlush | ir::DenormMode::ePreserve;
    spirv::SpirvBuilder sb(builder, mapping, so);
    sb.buildSpirvBinary();
    size_t size = 0;
    sb.getSpirvBinary(size, nullptr);
    spv.resize(size / 4);
    sb.getSpirvBinary(size, spv.data());

    try {
        spirv_cross::Compiler comp(spv);
        auto res = comp.get_shader_resources();
        for (auto &ub : res.uniform_buffers) {
            uint32_t set = comp.get_decoration(ub.id, spv::DecorationDescriptorSet);
            uint32_t b   = comp.get_decoration(ub.id, spv::DecorationBinding);
            if (set == info.stage && b < SM3_CBV_COUNT) info.cbv_mask |= 1u << b;
        }
    } catch (const std::exception &e) { err = std::string("spirv-cross: ") + e.what(); return false; }
    return true;
}

}  // namespace

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: sm3spv OUT_DIR SHADER.bin...\n"); return 2; }
    std::string out = argv[1];
    std::ostringstream table;
    int ok = 0, bad = 0;
    for (int a = 2; a < argc; a++) {
        std::ifstream f(argv[a], std::ios::binary);
        std::vector<char> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (bytes.size() < 8 || bytes.size() % 4) { bad++; continue; }
        std::vector<uint32_t> tokens(bytes.size() / 4);
        memcpy(tokens.data(), bytes.data(), bytes.size());
        Info info;
        uint32_t h = 2166136261u;
        for (char c : bytes) h = (h ^ (uint8_t)c) * 16777619u;
        info.hash = h;
        scan_tokens(tokens, info);
        char nm[32]; snprintf(nm, sizeof nm, "%s_%08x", info.stage == SM3_STAGE_VERTEX ? "vs" : "ps", h);
        info.name = nm;
        std::vector<uint32_t> spv; std::string err;
        if (!convert(tokens, info, spv, err)) { fprintf(stderr, "%s: %s\n", argv[a], err.c_str()); bad++; continue; }
        std::ofstream(out + "/" + info.name + ".spv", std::ios::binary).write((const char *)spv.data(), spv.size() * 4);
        table << "{0x" << std::hex << info.hash << std::dec << "u, " << info.stage << ", " << info.major << ", \"" << info.name
              << "\", 0x" << std::hex << info.cbv_mask << std::dec << "u, {";
        for (int s = 0; s < 16; s++) table << (s ? "," : "") << info.sampler_types[s];
        table << "}, " << info.inputs.size() << ", {";
        for (size_t i = 0; i < info.inputs.size() && i < SM3_MAX_IO; i++)
            table << (i ? "," : "") << "{" << info.inputs[i].reg << "," << info.inputs[i].usage << "," << info.inputs[i].index << "}";
        table << "}, " << info.outputs.size() << ", {";
        for (size_t i = 0; i < info.outputs.size() && i < SM3_MAX_IO; i++)
            table << (i ? "," : "") << "{" << info.outputs[i].reg << "," << info.outputs[i].usage << "," << info.outputs[i].index << "}";
        table << "}},\n";
        ok++;
    }
    std::ofstream(out + "/sm3_shaders.inc") << table.str();
    fprintf(stderr, "sm3spv: %d converted, %d failed\n", ok, bad);
    return bad ? 1 : 0;
}
