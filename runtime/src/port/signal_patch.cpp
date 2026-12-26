// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <cstring>
#include <mutex>
#include <xbyak/xbyak.h>

#include "port/signal_patch.h"

namespace Port {

namespace {

// Several threads record the commands of a frame at the same time. Compute work that graphics
// commands depend on, such as choosing the plants in view, ends with a signal: 0x23b9430 gives it a
// number below 64, counting up from the start of the frame, and its caller keeps the number in the
// object the work belongs to. Whoever needs the result reads the number from there and records a
// wait for it.
//
// Nothing makes the reader come after the writer. When it comes first it gets the number from the
// frame before, which is still right as long as the threads ask for their numbers in the same order
// in every frame. When they don't, the graphics commands wait for another signal or for none, and
// draw plants from a list that isn't filled yet: a single frame with plants in the wrong places. The
// more frames a second, the more often. So each place that keeps a number gets the same one in every
// frame.
//
//   23b9457  mov r15d, [counter]; cmp r15d, 63; ja [return -1]
constexpr u32 GiveNumber = 0x23b9457;
constexpr std::array<u8, 17> GiveNumberOriginal{0x44, 0x8b, 0x3d, 0x42, 0x95, 0x6f, 0x01, 0x41, 0x83,
                                                0xff, 0x3f, 0x0f, 0x87, 0x77, 0x01, 0x00, 0x00};

// What the function finds on the stack: its caller's registers, from its own rbp down and up.
enum Saved : s32 { Rbx = -5, R15 = -1, Rbp = 0, ReturnAddress = 1, CallerStack = 2 };

struct Sender {
    u32 return_address;
    std::array<u8, 6> stores; ///< The start of the code that is returned to.
    s32 base;                 ///< Which of the saved registers leads to the object.
    s32 stack_offset;         ///< Where the stack holds the object, or 0 if the register does.
    u32 offset;               ///< Where the object keeps the number.
};
constexpr std::array Senders{
    Sender{0x393a6d, {0x31, 0xff, 0x89, 0xc3, 0xe8, 0xea}, Rbp, -0x78, 0x1c84},
    Sender{0x200492b, {0x89, 0x83, 0xfc, 0x05, 0x00, 0x00}, Rbx, 0, 0x5fc},
    Sender{0x22a43b7, {0x31, 0xff, 0x41, 0x89, 0x87, 0x00}, R15, 0, 0x1c00},
    Sender{0x239c2fa, {0x48, 0x8b, 0x5c, 0x24, 0x48, 0x4c}, CallerStack, 0x48, 0x29140},
    Sender{0x239c32b, {0x48, 0x8b, 0x94, 0x24, 0x80, 0x00}, Rbx, 0, 0x29144},
    Sender{0x239c3da, {0x48, 0x8b, 0xb4, 0x24, 0x80, 0x00}, R15, 0, 0x29148},
    Sender{0x239c3ff, {0x31, 0xff, 0x89, 0x83, 0x4c, 0x91}, Rbx, 0, 0x2914c},
};

// The draws that need such a result share a flag, and only the one that finds it set records the
// wait and clears it. The draws of one pass are recorded by several threads as well, so that may be
// one from the middle of the pass, and those before it don't wait. Without clearing the flag every
// draw records the wait. That costs nothing: when the commands are written for the GPU, in their
// final order, the first wait for a signal takes the signal away and the others are left out.
//
//   xor edx, edx; mov ecx, 5               the new value of the flag, for a compare and exchange
constexpr std::array ClearFlag{0x2007686u, 0x22a7c34u, 0x22a8863u};
constexpr std::array<u8, 7> ClearFlagOriginal{0x31, 0xd2, 0xb9, 0x05, 0x00, 0x00, 0x00};
constexpr std::array<u8, 2> KeepFlag{0xb2, 0x01}; // mov dl, 1

// When the commands are written for the GPU, two tables hold the signals sent so far, each with a half
// for every other frame. The thread that starts the next frame empties the half in use, thinking of
// the frame before, but the thread that writes the commands may be past that already and in the
// middle of the new frame: the signals it has sent are forgotten, and the graphics commands after them
// don't wait. So the writer empties the half itself, at the moment it changes over to it, and the
// other thread leaves the tables alone.
//
//   23c5a23  mov [rax + 0x23628], ecx; cmp qword ptr [rdx], 0; je 23c5a52
constexpr u32 ChangeHalf = 0x23c5a23;
constexpr std::array<u8, 12> ChangeHalfOriginal{0x89, 0x88, 0x28, 0x36, 0x02, 0x00,
                                                0x48, 0x83, 0x3a, 0x00, 0x74, 0x23};
constexpr u32 ChangeHalfNext = 0x23c5a2f;
constexpr u32 ChangeHalfElse = 0x23c5a52;
constexpr u32 ChangeHalfCompared = 0x313db68;
constexpr std::array SignalTables{0x3ab21a0u, 0x3ab25a0u};
constexpr u32 SignalsInHalf = 64;

//   vmovups [the end of the table], ymm0, fifteen more times down to its start
constexpr std::array EmptyTable{0x23dda45u, 0x23ddadfu};
constexpr std::array<u8, 3> EmptyTableOriginal{0xc5, 0xfc, 0x11};
constexpr std::array<u8, 5> SkipEmptyTable{0xe9, 0x7e, 0x00, 0x00, 0x00}; // jmp to after the last

VAddr image;

struct ChangeHalfCode : Xbyak::CodeGenerator {
    explicit ChangeHalfCode(const Patcher& patcher) : CodeGenerator{4096} {
        Xbyak::Label otherwise;
        mov(dword[rax + 0x23628], ecx);
        push(rax);
        shl(rcx, 9);
        mov(rdx, rcx);
        xor_(eax, eax);
        for (const u32 table : SignalTables) {
            mov(rdi, patcher.Address(table));
            add(rdi, rdx);
            mov(ecx, SignalsInHalf);
            rep();
            stosq();
        }
        pop(rax);
        mov(rdx, patcher.Address(ChangeHalfCompared));
        cmp(qword[rdx], 0);
        je(otherwise);
        mov(rcx, patcher.Address(ChangeHalfNext));
        jmp(rcx);
        L(otherwise);
        mov(rcx, patcher.Address(ChangeHalfElse));
        jmp(rcx);
    }
};

/// Where the caller of the function will keep the number.
VAddr KeptAt(const u64* frame) {
    const VAddr from = frame[ReturnAddress] - image;
    const auto sender = std::ranges::find(Senders, from, &Sender::return_address);
    if (sender == Senders.end()) {
        return from;
    }
    VAddr object = sender->base == CallerStack ? reinterpret_cast<VAddr>(frame + CallerStack)
                                               : frame[sender->base];
    if (sender->stack_offset != 0) {
        object = *reinterpret_cast<const VAddr*>(object + sender->stack_offset);
    }
    return object + sender->offset;
}

u32 PS4_SYSV_ABI NumberOfSignal(const u64* frame) {
    struct Number {
        VAddr kept_at;
        u64 last_use;
    };
    static std::mutex mutex;
    static std::array<Number, 64> numbers{};
    static u64 uses{};

    const VAddr kept_at = KeptAt(frame);
    std::scoped_lock lock{mutex};
    auto number = std::ranges::find(numbers, kept_at, &Number::kept_at);
    if (number == numbers.end()) {
        // Objects come and go with the places of the game: the number unused for longest is free.
        number = std::ranges::min_element(numbers, {}, &Number::last_use);
        number->kept_at = kept_at;
    }
    number->last_use = ++uses;
    return static_cast<u32>(number - numbers.begin());
}

} // namespace

bool IsKnownSignals(const Patcher& patcher) {
    return patcher.Holds(GiveNumber, GiveNumberOriginal) &&
           patcher.Holds(ChangeHalf, ChangeHalfOriginal) &&
           std::ranges::all_of(
               EmptyTable, [&](u32 place) { return patcher.Holds(place, EmptyTableOriginal); }) &&
           std::ranges::all_of(
               ClearFlag, [&](u32 place) { return patcher.Holds(place, ClearFlagOriginal); }) &&
           std::ranges::all_of(Senders, [&](const Sender& sender) {
               return patcher.Holds(sender.return_address, sender.stores);
           });
}

void KeepSignalNumbers(const Patcher& patcher) {
    image = patcher.Address(0);
    // mov rdi, rbp; mov rax, NumberOfSignal; call rax; xchg eax, r15d
    std::array<u8, 17> code{0x48, 0x89, 0xef, 0x48, 0xb8, 0, 0,    0,   0,
                            0,    0,    0,    0,    0xff, 0xd0, 0x41, 0x97};
    const auto function = &NumberOfSignal;
    std::memcpy(&code[5], &function, sizeof(function));
    patcher.Write(GiveNumber, code);

    static const ChangeHalfCode change_half{patcher};
    std::array<u8, 12> jump{0x48, 0xba, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xe2}; // mov rdx, ...; jmp rdx
    const auto* stub = change_half.getCode();
    std::memcpy(&jump[2], &stub, sizeof(stub));
    patcher.Write(ChangeHalf, jump);
    for (const u32 place : EmptyTable) {
        patcher.Write(place, SkipEmptyTable);
    }

    for (const u32 place : ClearFlag) {
        patcher.Write(place, KeepFlag);
    }
}

} // namespace Port
