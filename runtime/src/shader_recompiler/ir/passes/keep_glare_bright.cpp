// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>

#include "shader_recompiler/info.h"
#include "shader_recompiler/ir/basic_block.h"
#include "shader_recompiler/ir/ir_emitter.h"
#include "shader_recompiler/ir/program.h"

namespace Shader::Optimization {

namespace {

/// The passes that blur the glare, each twice as wide as the one before.
constexpr std::array<u64, 7> BlurPasses{
    0x305febc3, 0xbc6e81a2, 0x3c387c4d, 0x674d9a75, 0xbd802561, 0x8a73e3e7, 0xb32f27a4,
};
constexpr u64 MergePass = 0x2bf4118c; ///< Adds the levels up.
/// The passes that lay the glare over the picture, with a vignette or without.
constexpr std::array<u64, 2> CompositePasses{0xb89deebf, 0x170a6557};

/// The constants of the blurs begin with the size of the picture and how much of it to keep.
constexpr u32 KeptBegin = 4;
constexpr u32 KeptEnd = 7;
/// The merge has the weight of each level against the narrower one.
constexpr u32 WeightsBegin = 8;
constexpr u32 WeightsEnd = 43;

constexpr float LevelScale = 4.0f;

template <std::size_t N>
bool IsIn(const std::array<u64, N>& passes, u64 hash) {
    return std::ranges::find(passes, hash) != passes.end();
}

} // Anonymous namespace

/// The game makes every level of its glare four times darker than the one before, and the merge
/// brightens them again. The widest has a millionth of the light then, which is next to nothing for
/// numbers of 16 bits: a disk with a hard edge in large pictures, and black in smaller ones. Here
/// all levels keep their light, and the factor is taken out of the weights instead.
void KeepGlareBright(IR::Program& program) {
    const Info& info = program.info;
    if (info.hw_stage != HwStage::Fragment) {
        return;
    }
    const bool is_blur = IsIn(BlurPasses, info.pgm_hash);
    const bool is_merge = info.pgm_hash == MergePass;
    const bool is_composite = IsIn(CompositePasses, info.pgm_hash);
    if (!is_blur && !is_merge && !is_composite) {
        return;
    }
    for (IR::Block* const block : program.blocks) {
        for (auto inst = block->begin(); inst != block->end(); ++inst) {
            if (is_composite) {
                // The first level has been brightened as well, so all of it has to be darkened
                // here.
                if (inst->GetOpcode() != IR::Opcode::CompositeExtractF32x4 ||
                    inst->Arg(0).IsImmediate() ||
                    inst->Arg(0).Inst()->GetOpcode() != IR::Opcode::ImageSampleRaw) {
                    continue;
                }
                IR::IREmitter ir{*block, inst};
                const IR::F32 sample{ir.CompositeExtract(inst->Arg(0), inst->Arg(1).U32())};
                inst->ReplaceUsesWith(ir.FPMul(sample, ir.Imm32(1.0f / LevelScale)));
                continue;
            }
            if (inst->GetOpcode() != IR::Opcode::ReadConstBuffer || !inst->Arg(1).IsImmediate()) {
                continue;
            }
            const u32 index = inst->Arg(1).U32();
            if (is_blur ? index < KeptBegin || index >= KeptEnd
                        : index < WeightsBegin || index >= WeightsEnd) {
                continue;
            }
            IR::IREmitter ir{*block, inst};
            const IR::F32 value{ir.BitCast<IR::F32>(ir.ReadConstBuffer(
                inst->Arg(0), IR::U32{inst->Arg(1)}, inst->Flags<IR::BufferInstInfo>()))};
            // The first direction of a blur keeps all of the light and the second one a quarter.
            const IR::F32 changed{
                is_blur ? ir.FPMin(ir.FPMul(value, ir.Imm32(LevelScale)), ir.Imm32(1.0f))
                        : ir.FPMul(value, ir.Imm32(1.0f / LevelScale))};
            inst->ReplaceUsesWith(ir.BitCast<IR::U32>(changed));
        }
    }
}

} // namespace Shader::Optimization
