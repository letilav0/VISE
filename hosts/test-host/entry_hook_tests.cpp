#include <vise/entry_hook.hpp>

#include "hook_test_page.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <initializer_list>
#include <iterator>
#include <span>
#include <string_view>
#include <vector>

namespace {

using vise::core::decode_entry_insn;
using vise::core::EntryHook;
using vise::core::EntryHookResult;
using vise::core::EntryInsn;
using vise::core::EntryPlan;
using vise::core::plan_entry_hook;
using Flow = vise::core::EntryInsn::Flow;
#if VISE_TEST_WIN64
using namespace hook_test;
#endif

struct Sample {
    std::vector<uint8_t> bytes;
    Flow flow;
    uint8_t rip_disp_offset;
};

bool decodes(std::initializer_list<uint8_t> bytes, EntryInsn& out)
{
    // A following byte that must not be counted, and an exact-size view.
    std::vector<uint8_t> padded(bytes);
    const std::size_t length = padded.size();
    padded.push_back(0xC3u);
    EntryInsn exact{};
    if (!decode_entry_insn(std::span(padded).first(length), exact) || exact.length != length)
        return false;
    if (!decode_entry_insn(padded, out) || out.length != length)
        return false;
    // One byte short of the instruction is not an instruction.
    EntryInsn cut{};
    return length == 1u || !decode_entry_insn(std::span(padded).first(length - 1u), cut);
}

bool test_decodes_function_starts()
{
    const Sample samples[] = {
        {{0x48, 0x89, 0x5C, 0x24, 0x08}, Flow::next, 0},                   // mov [rsp+8], rbx
        {{0x48, 0x83, 0xEC, 0x28}, Flow::next, 0},                         // sub rsp, 28h
        {{0x48, 0x81, 0xEC, 0x88, 0x00, 0x00, 0x00}, Flow::next, 0},       // sub rsp, 88h
        {{0x40, 0x53}, Flow::next, 0},                                     // push rbx
        {{0x41, 0x57}, Flow::next, 0},                                     // push r15
        {{0x57}, Flow::next, 0},                                           // push rdi
        {{0x48, 0x8B, 0xC4}, Flow::next, 0},                               // mov rax, rsp
        {{0x4C, 0x8D, 0x05, 0x11, 0x22, 0x33, 0x44}, Flow::next, 3},       // lea r8, [rip+x]
        {{0x48, 0x8B, 0x05, 0x11, 0x22, 0x33, 0x44}, Flow::next, 3},       // mov rax, [rip+x]
        {{0x8B, 0x05, 0x11, 0x22, 0x33, 0x44}, Flow::next, 2},             // mov eax, [rip+x]
        {{0x83, 0x3D, 0x44, 0x33, 0x22, 0x11, 0x00}, Flow::next, 2},       // cmp dword [rip+x], 0
        {{0xF7, 0x05, 1, 2, 3, 4, 5, 6, 7, 8}, Flow::next, 2},             // test dword [rip+x], imm32
        {{0xF3, 0x0F, 0x11, 0x4C, 0x24, 0x10}, Flow::next, 0},             // movss [rsp+10h], xmm1
        {{0x0F, 0x29, 0x74, 0x24, 0x20}, Flow::next, 0},                   // movaps [rsp+20h], xmm6
        {{0x0F, 0xB6, 0x41, 0x08}, Flow::next, 0},                         // movzx eax, byte [rcx+8]
        {{0xC5, 0xF8, 0x29, 0x74, 0x24, 0x20}, Flow::next, 0},             // vmovaps [rsp+20h], xmm6
        {{0xC4, 0xE3, 0x7D, 0x19, 0xC1, 0x01}, Flow::next, 0},             // vextractf128 xmm1, ymm0, 1
        {{0xC5, 0xF8, 0x77}, Flow::next, 0},                               // vzeroupper
        {{0xB8, 0x01, 0x00, 0x00, 0x00}, Flow::next, 0},                   // mov eax, 1
        {{0x48, 0xB8, 1, 2, 3, 4, 5, 6, 7, 8}, Flow::next, 0},             // mov rax, imm64
        {{0x66, 0xB8, 0x34, 0x12}, Flow::next, 0},                         // mov ax, 1234h
        {{0xC7, 0x44, 0x24, 0x20, 0x01, 0x00, 0x00, 0x00}, Flow::next, 0}, // mov dword [rsp+20h], 1
        {{0x66, 0xC7, 0x44, 0x24, 0x20, 0x01, 0x00}, Flow::next, 0},       // mov word [rsp+20h], 1
        {{0xF6, 0xC1, 0x01}, Flow::next, 0},                               // test cl, 1
        {{0xF7, 0xD8}, Flow::next, 0},                                     // neg eax
        {{0x33, 0xC0}, Flow::next, 0},                                     // xor eax, eax
        {{0x65, 0x48, 0x8B, 0x04, 0x25, 0x30, 0x00, 0x00, 0x00}, Flow::next, 0}, // mov rax, gs:[30h]
        {{0xF3, 0x0F, 0x1E, 0xFA}, Flow::next, 0},                         // endbr64
        {{0x0F, 0x1F, 0x44, 0x00, 0x00}, Flow::next, 0},                   // nop dword [rax+rax]
        {{0x66, 0x0F, 0x1F, 0x44, 0x00, 0x00}, Flow::next, 0},             // nop word [rax+rax]
        {{0xF0, 0xFF, 0x41, 0x08}, Flow::next, 0},                         // lock inc dword [rcx+8]
        {{0x48, 0x8B, 0x84, 0x24, 0x90, 0x00, 0x00, 0x00}, Flow::next, 0}, // mov rax, [rsp+90h]
        {{0x66, 0x0F, 0x3A, 0x0F, 0xC1, 0x08}, Flow::next, 0},             // palignr xmm0, xmm1, 8
        {{0x66, 0x0F, 0x38, 0x00, 0xC1}, Flow::next, 0},                   // pshufb xmm0, xmm1
        {{0xFF, 0x50, 0x10}, Flow::call_indirect, 0},                      // call [rax+10h]
        {{0xFF, 0x15, 0x11, 0x22, 0x33, 0x44}, Flow::call_indirect, 2},    // call [rip+x]
        {{0xFF, 0xD0}, Flow::call_indirect, 0},                            // call rax
        {{0xE8, 0x11, 0x22, 0x33, 0x44}, Flow::call_rel, 0},
        {{0xE9, 0x11, 0x22, 0x33, 0x44}, Flow::jmp_rel, 0},
        {{0xEB, 0x10}, Flow::jmp_rel, 0},
        {{0x74, 0x05}, Flow::jcc_rel, 0},
        {{0x0F, 0x85, 0x11, 0x22, 0x33, 0x44}, Flow::jcc_rel, 0},
        {{0xFF, 0x25, 0x11, 0x22, 0x33, 0x44}, Flow::jmp_indirect, 2},     // jmp [rip+x]
        {{0x48, 0xFF, 0xE0}, Flow::jmp_indirect, 0},                       // jmp rax
        {{0xC3}, Flow::ret, 0},
        {{0xC2, 0x08, 0x00}, Flow::ret, 0},
    };
    for (const auto& sample : samples) {
        std::vector<uint8_t> padded(sample.bytes);
        padded.push_back(0xC3u);
        EntryInsn insn{};
        const bool ok = decode_entry_insn(padded, insn);
        if (!ok || insn.length != sample.bytes.size() || insn.flow != sample.flow ||
            insn.rip_disp_offset != sample.rip_disp_offset) {
            std::fprintf(stderr, "decode of %02X %02X ...: ok=%d length=%u flow=%d rip=%u\n",
                         sample.bytes[0], sample.bytes.size() > 1u ? sample.bytes[1] : 0u, ok,
                         insn.length, static_cast<int>(insn.flow), insn.rip_disp_offset);
            return false;
        }
        EntryInsn cut{};
        if (sample.bytes.size() > 1u)
            CHECK(!decode_entry_insn(std::span(padded).first(sample.bytes.size() - 1u), cut));
    }

    EntryInsn insn{};
    CHECK(decodes({0x74, 0x05}, insn) && insn.condition == 4u && insn.relative == 5);
    CHECK(decodes({0x0F, 0x85, 0xF0, 0xFF, 0xFF, 0xFF}, insn) && insn.condition == 5u &&
          insn.relative == -16);
    CHECK(decodes({0xEB, 0xFE}, insn) && insn.relative == -2);
    CHECK(decodes({0xE8, 0x00, 0x01, 0x00, 0x00}, insn) && insn.relative == 0x100);
    return true;
}

bool test_refuses_what_it_cannot_move()
{
    const std::vector<uint8_t> refused[] = {
        {0xCC},                                     // int3
        {0xE3, 0x05},                               // jrcxz
        {0xE2, 0x05},                               // loop
        {0x67, 0x8B, 0x00},                         // address-size prefix
        {0x0F, 0x05},                               // syscall
        {0x62, 0xF1, 0x7C, 0x48, 0x28, 0xC1},       // EVEX
        {0xF4},                                     // hlt
        {0xCD, 0x03},                               // int 3
        {0xA1, 1, 2, 3, 4, 5, 6, 7, 8},             // mov eax, moffs
        {0x66, 0xE9, 0x11, 0x22, 0x33, 0x44},       // jmp with an operand-size prefix
        {0xFF, 0x38},                               // FF /7
        {0xFF, 0x28},                               // far jmp
        {0x06},                                     // not an instruction in 64-bit code
        {0x40, 0x66, 0x90},                         // a prefix after REX
    };
    for (const auto& bytes : refused) {
        std::vector<uint8_t> padded(bytes);
        padded.insert(padded.end(), 16u, 0x90u);
        EntryInsn insn{};
        if (decode_entry_insn(padded, insn)) {
            std::fprintf(stderr, "decoded %02X %02X as %u bytes\n", bytes[0],
                         bytes.size() > 1u ? bytes[1] : 0u, insn.length);
            return false;
        }
    }
    EntryInsn insn{};
    CHECK(!decode_entry_insn({}, insn));
    return true;
}

constexpr std::uintptr_t fn_at = 0x140001000u;
constexpr std::uintptr_t tramp_at = 0x140100020u;

bool ends_with_jump_to(const EntryPlan& plan, std::size_t at, std::uintptr_t address)
{
    const uint8_t jump[] = {0xFF, 0x25, 0x00, 0x00, 0x00, 0x00};
    uint64_t stored = 0;
    if (at + 14u > plan.code_len)
        return false;
    std::memcpy(&stored, plan.code.data() + at + 6u, sizeof(stored));
    return std::memcmp(plan.code.data() + at, jump, sizeof(jump)) == 0 && stored == address;
}

bool test_plans_plain_and_relative_starts()
{
    EntryPlan plan;

    // Whole instructions are moved as they are, then the function is resumed.
    const uint8_t sum[] = {0x48, 0x89, 0xC8, 0x48, 0x01, 0xD0, 0x4C, 0x01, 0xC0, 0xC3};
    CHECK(plan_entry_hook(sum, fn_at, tramp_at, plan) == nullptr);
    CHECK(plan.moved_len == 6u && plan.checked_len == 6u && plan.resumes);
    CHECK(plan.code_len == 6u + 14u && std::memcmp(plan.code.data(), sum, 6u) == 0);
    CHECK(ends_with_jump_to(plan, 6u, fn_at + 6u));

    // A RIP-relative operand still names the same address from the trampoline.
    const uint8_t load[] = {0x48, 0x8B, 0x05, 0xF9, 0x0F, 0x00, 0x00, 0xC3};
    CHECK(plan_entry_hook(load, fn_at, tramp_at, plan) == nullptr);
    CHECK(plan.moved_len == 7u && plan.resumes && plan.code_len == 7u + 14u);
    int32_t disp = 0;
    std::memcpy(&disp, plan.code.data() + 3u, sizeof(disp));
    CHECK(tramp_at + 7u + static_cast<std::uintptr_t>(static_cast<intptr_t>(disp)) ==
          fn_at + 0x1000u);
    CHECK(std::memcmp(plan.code.data(), load, 3u) == 0);

    // The same with an immediate after the displacement.
    const uint8_t compare[] = {0x83, 0x3D, 0xF9, 0x0F, 0x00, 0x00, 0x07, 0xC3};
    CHECK(plan_entry_hook(compare, fn_at, tramp_at, plan) == nullptr);
    std::memcpy(&disp, plan.code.data() + 2u, sizeof(disp));
    CHECK(plan.moved_len == 7u && plan.code[6] == 0x07u);
    CHECK(tramp_at + 7u + static_cast<std::uintptr_t>(static_cast<intptr_t>(disp)) ==
          fn_at + 0x1000u);

    // A relative call becomes a call through an absolute address.
    const uint8_t caller[] = {0x48, 0x83, 0xEC, 0x28, 0xE8, 0x37, 0x00, 0x00, 0x00,
                              0x48, 0x83, 0xC4, 0x28, 0xC3};
    CHECK(plan_entry_hook(caller, fn_at, tramp_at, plan) == nullptr);
    CHECK(plan.moved_len == 9u && plan.resumes);
    const uint8_t call_form[] = {0xFF, 0x15, 0x02, 0x00, 0x00, 0x00, 0xEB, 0x08};
    CHECK(std::memcmp(plan.code.data(), caller, 4u) == 0);
    CHECK(std::memcmp(plan.code.data() + 4u, call_form, sizeof(call_form)) == 0);
    uint64_t address = 0;
    std::memcpy(&address, plan.code.data() + 12u, sizeof(address));
    CHECK(address == fn_at + 9u + 0x37u);
    CHECK(plan.code_len == 4u + 16u + 14u && ends_with_jump_to(plan, 20u, fn_at + 9u));

    // An indirect call that returns past the jump is moved as it is.
    const uint8_t indirect[] = {0x48, 0x83, 0xEC, 0x28, 0xFF, 0x50, 0x10, 0xC3};
    CHECK(plan_entry_hook(indirect, fn_at, tramp_at, plan) == nullptr);
    CHECK(plan.moved_len == 7u && plan.resumes && std::memcmp(plan.code.data(), indirect, 7u) == 0);

    // A conditional jump out of the moved bytes: the condition is turned round
    // and steps over an absolute jump.
    const uint8_t branch[] = {0x48, 0x85, 0xC9, 0x74, 0x06, 0xB8, 1, 0, 0, 0, 0xC3,
                              0xB8, 2, 0, 0, 0, 0xC3};
    CHECK(plan_entry_hook(branch, fn_at, tramp_at, plan) == nullptr);
    CHECK(plan.moved_len == 5u && plan.resumes);
    CHECK(std::memcmp(plan.code.data(), branch, 3u) == 0);
    CHECK(plan.code[3] == 0x75u && plan.code[4] == 0x0Eu);
    CHECK(ends_with_jump_to(plan, 5u, fn_at + 11u));
    CHECK(plan.code_len == 3u + 16u + 14u && ends_with_jump_to(plan, 19u, fn_at + 5u));

    // The long form of a conditional jump, backwards.
    const uint8_t far_branch[] = {0x0F, 0x8F, 0xFA, 0xEF, 0xFF, 0xFF, 0xC3};
    CHECK(plan_entry_hook(far_branch, fn_at, tramp_at, plan) == nullptr);
    CHECK(plan.moved_len == 6u && plan.code[0] == 0x7Eu && plan.code[1] == 0x0Eu);
    CHECK(ends_with_jump_to(plan, 2u, fn_at - 0x1000u));

    // A jump that ends the moved bytes needs no way back.
    const uint8_t tail[] = {0x33, 0xC0, 0xE9, 0xF9, 0x0F, 0x00, 0x00};
    CHECK(plan_entry_hook(tail, fn_at, tramp_at, plan) == nullptr);
    CHECK(plan.moved_len == 7u && !plan.resumes && plan.code_len == 2u + 14u);
    CHECK(ends_with_jump_to(plan, 2u, fn_at + 0x1000u));

    // A jump through a RIP-relative pointer keeps its pointer.
    const uint8_t import_tail[] = {0x33, 0xC9, 0xFF, 0x25, 0xF8, 0x0F, 0x00, 0x00};
    CHECK(plan_entry_hook(import_tail, fn_at, tramp_at, plan) == nullptr);
    CHECK(plan.moved_len == 8u && !plan.resumes && plan.code_len == 8u);
    std::memcpy(&disp, plan.code.data() + 4u, sizeof(disp));
    CHECK(tramp_at + 8u + static_cast<std::uintptr_t>(static_cast<intptr_t>(disp)) ==
          fn_at + 0x1000u);
    return true;
}

bool test_plans_short_functions()
{
    EntryPlan plan;

    // Three bytes of function, then padding the jump may cover.
    const uint8_t tiny[] = {0x33, 0xC0, 0xC3, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC};
    CHECK(plan_entry_hook(tiny, fn_at, tramp_at, plan) == nullptr);
    CHECK(plan.moved_len == 3u && plan.checked_len == 5u && !plan.resumes);
    CHECK(plan.code_len == 3u && std::memcmp(plan.code.data(), tiny, 3u) == 0);

    const uint8_t nops[] = {0xC3, 0x90, 0x90, 0x90, 0x90};
    CHECK(plan_entry_hook(nops, fn_at, tramp_at, plan) == nullptr);
    CHECK(plan.moved_len == 1u && plan.checked_len == 5u && plan.code_len == 1u);

    // Something else's code follows: the jump would overwrite it.
    const uint8_t crowded[] = {0x33, 0xC0, 0xC3, 0x48, 0x89, 0xC8, 0xC3};
    const char* reason = plan_entry_hook(crowded, fn_at, tramp_at, plan);
    CHECK(reason != nullptr && std::string_view(reason).find("shorter") != std::string_view::npos);

    // The padding itself is cut short by the end of the readable bytes.
    CHECK(plan_entry_hook(std::span(tiny).first(4u), fn_at, tramp_at, plan) != nullptr);
    return true;
}

bool test_refuses_unsafe_starts()
{
    EntryPlan plan;
    const auto refused = [&plan](std::span<const uint8_t> code, std::string_view word,
                                 std::uintptr_t trampoline = tramp_at) {
        const char* reason = plan_entry_hook(code, fn_at, trampoline, plan);
        if (reason == nullptr || std::string_view(reason).find(word) == std::string_view::npos) {
            std::fprintf(stderr, "expected a refusal about '%.*s', got '%s'\n",
                         static_cast<int>(word.size()), word.data(), reason ? reason : "(ok)");
            return false;
        }
        return true;
    };

    // A function that is only a jump: a thunk, or one something already hooked.
    const uint8_t thunk[] = {0xE9, 0x00, 0x10, 0x00, 0x00, 0xCC, 0xCC, 0xCC};
    CHECK(refused(thunk, "jump"));
    const uint8_t short_thunk[] = {0xEB, 0x10, 0xCC, 0xCC, 0xCC, 0xCC};
    CHECK(refused(short_thunk, "jump"));
    const uint8_t import_thunk[] = {0xFF, 0x25, 0x00, 0x10, 0x00, 0x00, 0xCC};
    CHECK(refused(import_thunk, "jump"));

    // Branches into the bytes that move.
    const uint8_t loop_back[] = {0x74, 0x01, 0x90, 0x48, 0x89, 0xC8, 0xC3};
    CHECK(refused(loop_back, "own first bytes"));
    const uint8_t self_call[] = {0xE8, 0x00, 0x00, 0x00, 0x00, 0x58, 0xC3};
    CHECK(refused(self_call, "own first bytes"));
    const uint8_t self_jump[] = {0x90, 0x90, 0x90, 0xEB, 0xFB, 0xC3};
    CHECK(refused(self_jump, "own first bytes"));

    // A call that returns inside the jump: a thread in the callee when the
    // jump goes in would come back into the middle of it.
    const uint8_t call_first[] = {0xFF, 0xD0, 0x48, 0x89, 0xC8, 0xC3};
    CHECK(refused(call_first, "return"));
    const uint8_t push_call[] = {0x53, 0xFF, 0x50, 0x10, 0x5B, 0xC3};
    CHECK(refused(push_call, "return"));

    // A branch to padding the jump covers, past a short function's end.
    const uint8_t into_padding[] = {0x74, 0x01, 0xC3, 0x90, 0x90, 0xCC};
    CHECK(refused(into_padding, "own first bytes"));

    // An operand that reads the bytes the jump replaces.
    const uint8_t self_read[] = {0x48, 0x8B, 0x05, 0xF9, 0xFF, 0xFF, 0xFF, 0xC3};
    CHECK(refused(self_read, "replaces"));

    // An instruction the decoder does not know, and one cut short.
    const uint8_t unknown[] = {0x48, 0x89, 0xC8, 0x0F, 0x05, 0xC3};
    CHECK(refused(unknown, "cannot move"));
    const uint8_t cut[] = {0x48, 0x89, 0xC8, 0x48, 0x01};
    CHECK(refused(cut, "cannot move"));
    CHECK(refused({}, "cannot move"));

    // Data the trampoline cannot reach with a 32-bit displacement.
    const uint8_t load[] = {0x48, 0x8B, 0x05, 0xF9, 0x0F, 0x00, 0x00, 0xC3};
    CHECK(refused(load, "reach", fn_at + 0x100000000u));
    return true;
}

#if VISE_TEST_WIN64

using SumFn = int64_t (*)(int64_t, int64_t, int64_t);
using OneFn = int64_t (*)(int64_t);

constexpr uint8_t sum_args[] = {
    0x48, 0x89, 0xC8, // mov rax, rcx
    0x48, 0x01, 0xD0, // add rax, rdx
    0x4C, 0x01, 0xC0, // add rax, r8
    0xC3,
};

void* g_original = nullptr;

int64_t detour_sum(int64_t a, int64_t b, int64_t c)
{
    return void_to_fn_ptr<SumFn>(g_original)(a, b, c) + 100;
}

int64_t detour_one(int64_t a)
{
    return void_to_fn_ptr<OneFn>(g_original)(a) + 1000;
}

bool test_hooks_and_restores()
{
    CodePage page;
    CHECK(page.allocate());
    auto* entry = page.bytes;
    std::memcpy(entry, sum_args, sizeof(sum_args));
    CHECK(page.protect(0u, CodePage::size, PAGE_EXECUTE_READ));
    const auto fn = void_to_fn_ptr<SumFn>(entry);
    CHECK(fn(1, 2, 3) == 6);
    CHECK(EntryHook::supported());

    EntryHook hook;
    const char* reason = nullptr;
    int marker = 0;
    g_original = &marker;

    // Expected bytes that are not there: nothing is touched.
    std::array<uint8_t, sizeof(sum_args)> wrong{};
    std::memcpy(wrong.data(), sum_args, wrong.size());
    wrong.back() ^= 0x01u;
    CHECK(hook.install(entry, fn_ptr_to_void(&detour_sum), wrong, &g_original, &reason) ==
          EntryHookResult::bytes_differ);
    CHECK(reason != nullptr && g_original == &marker && !hook.installed());
    CHECK(std::memcmp(entry, sum_args, sizeof(sum_args)) == 0);

    CHECK(hook.install(entry, fn_ptr_to_void(&detour_sum), sum_args, &g_original, &reason) ==
          EntryHookResult::ok);
    CHECK(hook.installed() && hook.target() == entry);
    CHECK(g_original != &marker && g_original == hook.trampoline());
    CHECK(entry[0] == 0xE9u);
    CHECK(std::memcmp(entry + 5u, sum_args + 5u, sizeof(sum_args) - 5u) == 0);
    CHECK(fn(1, 2, 3) == 106);

    // A second install on the same object is refused and changes nothing.
    void* other = nullptr;
    CHECK(hook.install(entry, fn_ptr_to_void(&detour_sum), {}, &other, &reason) ==
          EntryHookResult::busy);
    CHECK(other == nullptr && fn(1, 2, 3) == 106);

    // Somebody else's jump is not this hook's to remove.
    const uint8_t saved = entry[4];
    CHECK(write_code_byte(entry + 4u, static_cast<uint8_t>(saved ^ 0x01u)));
    CHECK(!hook.uninstall() && hook.installed());
    CHECK(write_code_byte(entry + 4u, saved));
    // A removal that failed leaves the hook working.
    CHECK(fn(1, 2, 3) == 106);

    // Disarmed, the jump stays but calls go to the original; uninstall still works.
    CHECK(hook.disarm() && hook.installed() && entry[0] == 0xE9u);
    CHECK(fn(1, 2, 3) == 6);

    const auto trampoline = void_to_fn_ptr<SumFn>(g_original);
    CHECK(hook.uninstall());
    CHECK(!hook.installed() && !hook.uninstall() && !hook.disarm());
    CHECK(std::memcmp(entry, sum_args, sizeof(sum_args)) == 0);
    CHECK(fn(1, 2, 3) == 6);
    // The trampoline outlives the hook.
    CHECK(trampoline(1, 2, 3) == 6);

    // Without expected bytes or an output, and removed by the destructor.
    SumFn stub = nullptr;
    {
        EntryHook scoped;
        CHECK(scoped.install(entry, fn_ptr_to_void(&detour_sum)) == EntryHookResult::ok);
        CHECK(fn(1, 2, 3) == 106); // the detour still reads the earlier trampoline
        int32_t rel = 0;
        std::memcpy(&rel, entry + 1u, sizeof(rel));
        stub = void_to_fn_ptr<SumFn>(entry + 5 + rel);
        CHECK(stub(1, 2, 3) == 106);
    }
    CHECK(fn(1, 2, 3) == 6);
    // A thread that was at the stub when the hook came out runs the original.
    CHECK(stub(1, 2, 3) == 6);
    return true;
}

bool test_moved_instructions_still_work()
{
    CodePage page;
    CHECK(page.allocate());
    constexpr int64_t value = 39;
    std::memcpy(page.bytes + 0x800u, &value, sizeof(value));

    // mov rax, [rip + value]; add rax, rcx; ret
    auto* load = page.bytes + 0x40u;
    uint8_t load_code[] = {0x48, 0x8B, 0x05, 0, 0, 0, 0, 0x48, 0x01, 0xC8, 0xC3};
    const auto load_disp = static_cast<int32_t>((page.bytes + 0x800u) - (load + 7u));
    std::memcpy(load_code + 3u, &load_disp, sizeof(load_disp));
    std::memcpy(load, load_code, sizeof(load_code));

    // sub rsp, 28h; call helper; add rsp, 28h; ret   and   helper: lea rax, [rcx+7]; ret
    auto* caller = page.bytes + 0x80u;
    auto* helper = page.bytes + 0xC0u;
    uint8_t caller_code[] = {0x48, 0x83, 0xEC, 0x28, 0xE8, 0, 0, 0, 0,
                             0x48, 0x83, 0xC4, 0x28, 0xC3};
    const auto call_rel = static_cast<int32_t>(helper - (caller + 9u));
    std::memcpy(caller_code + 5u, &call_rel, sizeof(call_rel));
    std::memcpy(caller, caller_code, sizeof(caller_code));
    const uint8_t helper_code[] = {0x48, 0x8D, 0x41, 0x07, 0xC3};
    std::memcpy(helper, helper_code, sizeof(helper_code));

    // test rcx, rcx; jz zero; mov eax, 1; ret; zero: mov eax, 2; ret
    auto* branch = page.bytes + 0x100u;
    const uint8_t branch_code[] = {0x48, 0x85, 0xC9, 0x74, 0x06, 0xB8, 1, 0, 0, 0, 0xC3,
                                   0xB8, 2, 0, 0, 0, 0xC3};
    std::memcpy(branch, branch_code, sizeof(branch_code));

    // xor eax, eax; ret; then padding
    auto* tiny = page.bytes + 0x140u;
    const uint8_t tiny_code[] = {0x33, 0xC0, 0xC3, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC};
    std::memcpy(tiny, tiny_code, sizeof(tiny_code));

    CHECK(page.protect(0u, CodePage::size, PAGE_EXECUTE_READ));

    for (uint8_t* entry : {load, caller, branch, tiny}) {
        const auto fn = void_to_fn_ptr<OneFn>(entry);
        const int64_t before_zero = fn(0);
        const int64_t before_three = fn(3);
        std::array<uint8_t, 5> start{};
        std::memcpy(start.data(), entry, start.size());

        EntryHook hook;
        const char* reason = nullptr;
        g_original = nullptr;
        if (hook.install(entry, fn_ptr_to_void(&detour_one), {}, &g_original, &reason) !=
            EntryHookResult::ok) {
            std::fprintf(stderr, "install at +0x%zx refused: %s\n",
                         static_cast<std::size_t>(entry - page.bytes), reason ? reason : "?");
            return false;
        }
        CHECK(fn(0) == before_zero + 1000);
        CHECK(fn(3) == before_three + 1000);
        CHECK(hook.uninstall());
        CHECK(std::memcmp(entry, start.data(), start.size()) == 0);
        CHECK(fn(0) == before_zero && fn(3) == before_three);
    }
    CHECK(void_to_fn_ptr<OneFn>(load)(3) == 42);
    CHECK(void_to_fn_ptr<OneFn>(caller)(3) == 10);
    CHECK(void_to_fn_ptr<OneFn>(branch)(0) == 2 && void_to_fn_ptr<OneFn>(branch)(3) == 1);
    return true;
}

bool test_refuses_bad_places()
{
    CodePage page;
    CHECK(page.allocate());
    std::memcpy(page.bytes, sum_args, sizeof(sum_args));
    // The same function where its first five bytes cross an 8-byte boundary.
    std::memcpy(page.bytes + 0x44u, sum_args, sizeof(sum_args));
    // A thunk.
    const uint8_t thunk[] = {0xE9, 0xFB, 0xFE, 0xFF, 0xFF, 0xCC, 0xCC, 0xCC};
    std::memcpy(page.bytes + 0x100u, thunk, sizeof(thunk));
    // A function whose second instruction is cut off by the end of its memory.
    const uint8_t edge[] = {0x48, 0x89, 0xC8, 0x48, 0x8B, 0x05, 0x00, 0x00};
    auto* const at_edge = page.bytes + CodePage::size - sizeof(edge);
    std::memcpy(at_edge, edge, sizeof(edge));
    CHECK(page.protect(0u, CodePage::size, PAGE_EXECUTE_READ));
    CHECK(page.protect(CodePage::size, CodePage::size, PAGE_NOACCESS));

    EntryHook hook;
    const char* reason = nullptr;
    void* detour = fn_ptr_to_void(&detour_sum);
    int data = 0;

    CHECK(hook.install(nullptr, detour, {}, nullptr, &reason) == EntryHookResult::bad_address);
    CHECK(hook.install(page.bytes, nullptr, {}, nullptr, &reason) == EntryHookResult::bad_address);
    CHECK(hook.install(&data, detour, {}, nullptr, &reason) == EntryHookResult::bad_address);
    CHECK(hook.install(page.bytes, &data, {}, nullptr, &reason) == EntryHookResult::bad_address);
    CHECK(hook.install(page.bytes, page.bytes, {}, nullptr, &reason) ==
          EntryHookResult::bad_address);
    CHECK(hook.install(page.bytes + CodePage::size, detour, {}, nullptr, &reason) ==
          EntryHookResult::bad_address);

    reason = nullptr;
    CHECK(hook.install(page.bytes + 0x44u, detour, {}, nullptr, &reason) ==
          EntryHookResult::unsupported);
    CHECK(reason != nullptr && std::string_view(reason).find("8-byte") != std::string_view::npos);
    CHECK(hook.install(page.bytes + 0x100u, detour, {}, nullptr, &reason) ==
          EntryHookResult::unsupported);
    CHECK(std::string_view(reason).find("jump") != std::string_view::npos);
    CHECK(hook.install(at_edge, detour, {}, nullptr, &reason) == EntryHookResult::unsupported);
    CHECK(std::string_view(reason).find("cannot move") != std::string_view::npos);

    // More expected bytes than the hook takes, and more than are readable.
    std::array<uint8_t, EntryHook::max_expected + 1u> many{};
    CHECK(hook.install(page.bytes, detour, many, nullptr, &reason) ==
          EntryHookResult::bytes_differ);
    const uint8_t past_edge[] = {0x48, 0x89, 0xC8, 0x48, 0x8B, 0x05, 0x00, 0x00, 0x00};
    CHECK(hook.install(at_edge, detour, past_edge, nullptr, &reason) ==
          EntryHookResult::bytes_differ);

    CHECK(!hook.installed());
    CHECK(std::memcmp(page.bytes, sum_args, sizeof(sum_args)) == 0);
    CHECK(std::memcmp(page.bytes + 0x44u, sum_args, sizeof(sum_args)) == 0);
    CHECK(std::memcmp(page.bytes + 0x100u, thunk, sizeof(thunk)) == 0);
    return true;
}

bool test_refuses_thread_inside_jump()
{
    CodePage page;
    CHECK(page.allocate());
    std::memcpy(page.bytes, sum_args, sizeof(sum_args));
    CHECK(page.protect(0u, CodePage::size, PAGE_EXECUTE_READ));
    const auto fn = void_to_fn_ptr<SumFn>(page.bytes);

    EntryHook hook;
    const char* reason = nullptr;
    void* original = nullptr;
    {
        ParkedThread parked;
        CHECK(parked.park_at(page.bytes + 3u));
        CHECK(hook.install(page.bytes, fn_ptr_to_void(&detour_sum), {}, &original, &reason) ==
              EntryHookResult::busy);
        CHECK(reason != nullptr && original == nullptr && !hook.installed());
        CHECK(std::memcmp(page.bytes, sum_args, sizeof(sum_args)) == 0);
    }
    g_original = nullptr;
    CHECK(hook.install(page.bytes, fn_ptr_to_void(&detour_sum), {}, &g_original, &reason) ==
          EntryHookResult::ok);
    CHECK(fn(1, 2, 3) == 106);
    return true;
}

struct PatchLoop {
    static constexpr int rounds = 10;
    uint8_t* entry = nullptr;
    std::atomic<int> done{0};
};

DWORD WINAPI patch_loop(void* arg)
{
    auto& loop = *static_cast<PatchLoop*>(arg);
    for (int i = 0; i < PatchLoop::rounds; ++i) {
        EntryHook hook;
        void* original = nullptr;
        if (hook.install(loop.entry, fn_ptr_to_void(&detour_sum), sum_args, &original) !=
                EntryHookResult::ok ||
            !hook.uninstall())
            break;
        loop.done.fetch_add(1);
    }
    return 0;
}

// Every patch suspends all other threads of the process; two threads that
// patch at the same time take turns at that. Both still have to
// finish, with every patch made and undone.
bool test_two_threads_patch_at_once()
{
    CodePage first;
    CodePage second;
    CHECK(first.allocate() && second.allocate());
    for (const CodePage* page : {&first, &second}) {
        std::memcpy(page->bytes, sum_args, sizeof(sum_args));
        CHECK(page->protect(0u, CodePage::size, PAGE_EXECUTE_READ));
    }
    PatchLoop a;
    PatchLoop b;
    a.entry = first.bytes;
    b.entry = second.bytes;
    HANDLE threads[2] = {CreateThread(nullptr, 0, patch_loop, &a, 0, nullptr),
                         CreateThread(nullptr, 0, patch_loop, &b, 0, nullptr)};
    CHECK(threads[0] != nullptr && threads[1] != nullptr);
    const DWORD waited = WaitForMultipleObjects(2, threads, TRUE, 90000u);
    if (waited != WAIT_OBJECT_0)
        (void)WaitForMultipleObjects(2, threads, TRUE, INFINITE);
    (void)CloseHandle(threads[0]);
    (void)CloseHandle(threads[1]);
    CHECK(waited == WAIT_OBJECT_0);
    CHECK(a.done.load() == PatchLoop::rounds && b.done.load() == PatchLoop::rounds);
    CHECK(std::memcmp(first.bytes, sum_args, sizeof(sum_args)) == 0);
    CHECK(std::memcmp(second.bytes, sum_args, sizeof(sum_args)) == 0);
    return true;
}

// The patch lock every VISE module takes before it suspends threads (vise-vfs
// builds the same core/src/thread_suspend.cpp), held here as another module's
// patch would hold it.
struct PatchLockHeld {
    HANDLE lock = nullptr;

    ~PatchLockHeld() { release(); }

    bool take()
    {
        wchar_t name[40] = {};
        CHECK(std::swprintf(name, std::size(name), L"Local\\VISE.HookPatch.%08lX",
                            GetCurrentProcessId()) > 0);
        lock = CreateMutexW(nullptr, FALSE, name);
        CHECK(lock != nullptr);
        CHECK(WaitForSingleObject(lock, 0) == WAIT_OBJECT_0);
        return true;
    }

    void release()
    {
        if (lock != nullptr) {
            (void)ReleaseMutex(lock);
            (void)CloseHandle(lock);
            lock = nullptr;
        }
    }
};

struct InstallOnce {
    uint8_t* entry = nullptr;
    EntryHookResult result = EntryHookResult::ok;
    const char* reason = nullptr;
    bool removed = false;
};

DWORD WINAPI install_once(void* arg)
{
    auto& job = *static_cast<InstallOnce*>(arg);
    EntryHook hook;
    void* original = nullptr;
    job.result =
        hook.install(job.entry, fn_ptr_to_void(&detour_sum), sum_args, &original, &job.reason);
    job.removed = job.result == EntryHookResult::ok && hook.uninstall();
    return 0;
}

// Another module's pass holds the lock for as long as suspending every thread
// takes: longer on a busy machine or with a game's hundreds of threads, and
// the waiting thread is itself suspended meanwhile. A patch that starts then
// waits its turn instead of failing.
bool test_waits_for_another_patch()
{
    CodePage page;
    CHECK(page.allocate());
    std::memcpy(page.bytes, sum_args, sizeof(sum_args));
    CHECK(page.protect(0u, CodePage::size, PAGE_EXECUTE_READ));

    PatchLockHeld held;
    CHECK(held.take());
    InstallOnce job;
    job.entry = page.bytes;
    HANDLE thread = CreateThread(nullptr, 0, install_once, &job, 0, nullptr);
    CHECK(thread != nullptr);
    const DWORD early = WaitForSingleObject(thread, 500u);
    held.release();
    const DWORD finished = WaitForSingleObject(thread, 10000u);
    (void)CloseHandle(thread);
    CHECK(early == WAIT_TIMEOUT && finished == WAIT_OBJECT_0);
    CHECK(job.result == EntryHookResult::ok && job.reason == nullptr && job.removed);
    CHECK(std::memcmp(page.bytes, sum_args, sizeof(sum_args)) == 0);
    return true;
}

// A lock that is never released fails the patch after a bounded wait, with
// the code left as it was.
bool test_gives_up_on_a_stuck_patch()
{
    CodePage page;
    CHECK(page.allocate());
    std::memcpy(page.bytes, sum_args, sizeof(sum_args));
    CHECK(page.protect(0u, CodePage::size, PAGE_EXECUTE_READ));

    PatchLockHeld held;
    CHECK(held.take());
    InstallOnce job;
    job.entry = page.bytes;
    HANDLE thread = CreateThread(nullptr, 0, install_once, &job, 0, nullptr);
    CHECK(thread != nullptr);
    const DWORD finished = WaitForSingleObject(thread, 20000u);
    held.release();
    if (finished != WAIT_OBJECT_0)
        (void)WaitForSingleObject(thread, INFINITE);
    (void)CloseHandle(thread);
    CHECK(finished == WAIT_OBJECT_0);
    CHECK(job.result == EntryHookResult::busy && job.reason != nullptr && !job.removed);
    CHECK(std::memcmp(page.bytes, sum_args, sizeof(sum_args)) == 0);
    return true;
}

#else

bool test_reports_unsupported_platform()
{
    CHECK(!EntryHook::supported());
    uint8_t code[16] = {0x48, 0x89, 0xC8, 0x48, 0x01, 0xD0, 0xC3};
    uint8_t detour = 0;
    void* original = &detour;
    const char* reason = nullptr;
    EntryHook hook;
    CHECK(hook.install(code, &detour, {}, &original, &reason) == EntryHookResult::unsupported);
    CHECK(reason != nullptr && original == &detour && !hook.installed());
    CHECK(!hook.uninstall());
    CHECK(code[0] == 0x48u);
    return true;
}

#endif

} // namespace

int main()
{
    if (!test_decodes_function_starts() || !test_refuses_what_it_cannot_move() ||
        !test_plans_plain_and_relative_starts() || !test_plans_short_functions() ||
        !test_refuses_unsafe_starts())
        return 1;
#if VISE_TEST_WIN64
    if (!test_hooks_and_restores() || !test_moved_instructions_still_work() ||
        !test_refuses_bad_places() || !test_refuses_thread_inside_jump() ||
        !test_two_threads_patch_at_once() || !test_waits_for_another_patch() ||
        !test_gives_up_on_a_stuck_patch())
        return 1;
#else
    if (!test_reports_unsupported_platform())
        return 1;
#endif
    std::puts("VISE entry hook tests passed");
    return 0;
}
