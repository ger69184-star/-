// inline_hook.cpp — inline-хуки arm64-v8a (AAPCS64) и x86_64 (System V).
//
// Схема:
//   trampoline(mmap RWX): [скопированный пролог оригинала][переход в оригинал+copied]
//   target:               [переход на replacement]        (16 байт arm64 / 13 байт x86_64)
//   remove_hook:          оригинальные байты пишутся обратно, trampoline освобождается.
//
// Ограничения (осознанные, как у компактных хук-библиотек):
//   - пролог не должен содержать PC-relative инструкций в первых patchSize байтах
//     (adr/adrp/ветвления/literal-load на arm64; rel-branch и RIP-relative на x86_64) —
//     такой хук завершается ошибкой, а не молча портит код;
//   - функция не должна заканчиваться (ret) внутри patchSize байт, иначе patch
//     залезет в соседний код — тоже ошибка;
//   - патч пишется одним memcpy под mprotect: потоки, исполняющие цель в этот
//     момент, не останавливаются (SGWorld-стоп не делается).

#include "memhook.hpp"

#include <cinttypes>
#include <array>
#include <cstring>
#include <map>
#include <mutex>

#include <sys/mman.h>
#include <unistd.h>

// Определения — внизу файла (после namespace memhook).
extern "C" int memhook_test_stub(int);
extern "C" int memhook_test_stub_replacement(int);

namespace memhook {
namespace {

struct HookRecord {
    uintptr_t target = 0;
    uintptr_t replacement = 0;
    uintptr_t trampoline = 0;
    size_t trampolineAllocSize = 0;
    std::vector<uint8_t> originalPatch;  // первые patchSize байт цели
    size_t patchSize = 0;
    size_t copiedLen = 0;  // реально скопировано инструкций (>= patchSize)
    bool installed = false;
};

std::mutex g_hookMutex;
std::map<uintptr_t, HookRecord> g_hooks;

bool fail(const std::string& message) {
    setError(message);
    return false;
}

// ------------------------------------------------------------------ arm64

#if defined(__aarch64__)
constexpr size_t kArm64PatchSize = 16;  // ldr x16,#8 ; br x16 ; .quad target

std::array<uint32_t, 4> makeArm64Jump(uintptr_t target) {
    return {0x58000050u,                              // ldr x16, +8
            0xD61F0200u,                              // br x16
            static_cast<uint32_t>(target),            // literal: target (low)
            static_cast<uint32_t>(target >> 32)};     // literal: target (high)
}

bool arm64IsPcRelative(uint32_t insn) {
    if ((insn & 0x1F000000u) == 0x10000000u) return true;   // ADR / ADRP
    if ((insn & 0x7C000000u) == 0x14000000u) return true;   // B / BL
    if ((insn & 0xFF000010u) == 0x54000000u) return true;   // B.cond
    if ((insn & 0x7E000000u) == 0x34000000u) return true;   // CBZ / CBNZ
    if ((insn & 0x7E000000u) == 0x36000000u) return true;   // TBZ / TBNZ
    uint32_t opc = (insn >> 24) & 0x3Fu;
    if (opc == 0x18u || opc == 0x1Cu) return true;          // LDR literal (GP/SIMD/PRFM)
    return false;
}

bool arm64IsRet(uint32_t insn) {
    return (insn & 0xFFFFFC00u) == 0xD65F0000u;  // RET Rn (обычно x30)
}
#endif  // __aarch64__

// ------------------------------------------------------------------ x86_64

#if defined(__x86_64__)
constexpr size_t kX86PatchSize = 13;  // movabs r11, imm64 ; jmp r11

std::vector<uint8_t> makeX86Jump(uintptr_t target) {
    std::vector<uint8_t> b;
    b.push_back(0x49);  // REX.W+B
    b.push_back(0xBB);  // mov r11, imm64
    for (int i = 0; i < 8; ++i) b.push_back(static_cast<uint8_t>((target >> (8 * i)) & 0xFF));
    b.push_back(0x41);  // REX.B
    b.push_back(0xFF);  // jmp r/m64
    b.push_back(0xE3);  // /4 -> jmp r11
    return b;
}

struct InsnInfoX86 {
    size_t len = 0;
    bool valid = false;
    bool branch = false;   // относительное ветвление (E8/E9/EB/70-7F/0F8x/E0-E3)
    bool ripRel = false;   // ModRM с RIP-relative операндом памяти
    bool ret = false;
};

// Консервативный декодер длин инструкций x86_64 для пролога: покрывает
// типовые prologue-кодировки (push/pop, mov, sub/add, lea без RIP, endbr64...).
// Неизвестный опкод -> valid=false -> установка хука отклоняется с ошибкой.
InsnInfoX86 decodeX86_64(const uint8_t* p, size_t avail) {
    InsnInfoX86 out;
    size_t i = 0;
    bool operand16 = false;
    bool rexW = false;

    while (i < avail) {
        uint8_t b = p[i];
        if (b == 0x66) {
            operand16 = true;
            ++i;
        } else if (b == 0x67 || b == 0xF0 || b == 0xF2 || b == 0xF3 || b == 0x2E || b == 0x36 ||
                   b == 0x3E || b == 0x26 || b == 0x64 || b == 0x65) {
            ++i;
        } else {
            break;
        }
    }
    if (i < avail && p[i] >= 0x40 && p[i] <= 0x4F) {
        rexW = (p[i] & 0x08) != 0;
        ++i;
    }
    if (i >= avail) return out;
    uint8_t op = p[i++];

    size_t immBytes = 0;
    bool needModrm = false;
    bool modrmRegTest = false;  // для F6/F7: нужен reg==0/1 -> immediate

    auto finish = [&](bool ok) -> InsnInfoX86 {
        if (!ok || i > avail) return InsnInfoX86{};
        out.len = i + immBytes;
        if (out.len > avail || out.len == 0) return InsnInfoX86{};
        out.valid = true;
        return out;
    };
    auto consumeModrm = [&]() -> bool {
        if (i >= avail) return false;
        uint8_t modrm = p[i];
        uint8_t mod = static_cast<uint8_t>(modrm >> 6);
        uint8_t rm = static_cast<uint8_t>(modrm & 0x07);
        if (modrmRegTest) out.branch = ((modrm >> 3) & 0x07) <= 1;  // временно: флаг "есть imm"
        size_t len = 1;
        if (mod != 3) {
            if (rm == 4) {  // SIB
                if (i + 1 >= avail) return false;
                uint8_t sib = p[i + 1];
                len += 1;
                if (mod == 0 && (sib & 0x07) == 5) len += 4;  // disp32 без базы (абсолютный)
            } else if (mod == 0 && rm == 5) {
                out.ripRel = true;  // [RIP+disp32]
                len += 4;
            }
            if (mod == 1) {
                len += 1;
            } else if (mod == 2) {
                len += 4;
            }
        }
        i += len;
        return i <= avail;
    };
    const size_t immOs = operand16 ? 2 : 4;

    if (op == 0x0F) {
        if (i >= avail) return out;
        uint8_t op2 = p[i++];
        if (op2 >= 0x80 && op2 <= 0x8F) {
            out.branch = true;  // Jcc rel32
            immBytes = 4;
            return finish(true);
        }
        const bool supported = (op2 <= 0x01) || (op2 >= 0x18 && op2 <= 0x1F) ||
                               (op2 >= 0x40 && op2 <= 0x4F) || (op2 >= 0x90 && op2 <= 0x9F) ||
                               op2 == 0xAF || op2 == 0xB6 || op2 == 0xB7 || op2 == 0xBE ||
                               op2 == 0xBF;
        if (!supported || !consumeModrm()) return InsnInfoX86{};
        return finish(true);
    }

    if (op == 0xC3) {
        out.ret = true;
        return finish(true);
    }
    if ((op >= 0x50 && op <= 0x5F) || (op >= 0x90 && op <= 0x97) || op == 0x98 || op == 0x99 ||
        op == 0xC9 || op == 0xCC) {
        return finish(true);
    }
    if (op <= 0x3F) {
        uint8_t low = static_cast<uint8_t>(op & 0x07);
        if (low <= 3) {
            needModrm = true;
        } else if (low == 4) {
            immBytes = 1;
        } else if (low == 5) {
            immBytes = immOs;
        } else {
            return out;  // сегментные push/pop в 64-бит невалидны/не нужны
        }
    } else if (op == 0x63 || op == 0x69 || op == 0x6B || op == 0x84 || op == 0x85 || op == 0x86 ||
               op == 0x87 || op == 0x88 || op == 0x89 || op == 0x8A || op == 0x8B || op == 0x8C ||
               op == 0x8D || op == 0x8E || op == 0x8F || op == 0xFE || op == 0xFF ||
               (op >= 0xD0 && op <= 0xD3) || op == 0xC0 || op == 0xC1 || op == 0xC6 || op == 0xC7 ||
               op == 0x80 || op == 0x81 || op == 0x83) {
        needModrm = true;
        if (op == 0x69) immBytes = immOs;
        if (op == 0x6B || op == 0xC0 || op == 0xC1 || op == 0xC6 || op == 0x80 || op == 0x83) {
            immBytes = 1;
        }
        if (op == 0x81 || op == 0xC7) immBytes = immOs;
    } else if (op == 0x68) {
        immBytes = immOs;
    } else if (op == 0x6A || op == 0xA8) {
        immBytes = 1;
    } else if (op == 0xA9) {
        immBytes = immOs;
    } else if (op >= 0x70 && op <= 0x7F) {
        out.branch = true;
        immBytes = 1;
    } else if (op >= 0xB0 && op <= 0xB7) {
        immBytes = 1;
    } else if (op >= 0xB8 && op <= 0xBF) {
        immBytes = rexW ? 8 : immOs;
    } else if (op == 0xE8) {
        out.branch = true;
        immBytes = 4;
    } else if (op == 0xE9) {
        out.branch = true;
        immBytes = immOs;
    } else if (op == 0xEB || (op >= 0xE0 && op <= 0xE3)) {
        out.branch = true;
        immBytes = 1;
    } else if (op == 0xF6 || op == 0xF7) {
        needModrm = true;
        modrmRegTest = true;
        // imm выставим после разбора ModRM ниже через branch-флаг consumeModrm:
        // здесь временно кладём 0, точный размер добавит специальная ветка.
        immBytes = 0;
        if (!consumeModrm()) return InsnInfoX86{};
        bool hasImm = out.branch;
        out.branch = false;
        immBytes = hasImm ? (op == 0xF6 ? 1 : immOs) : 0;
        return finish(true);
    } else {
        return out;  // неизвестный/неподдерживаемый опкод
    }

    if (needModrm && !consumeModrm()) return InsnInfoX86{};
    return finish(true);
}
#endif  // __x86_64__

}  // namespace

// ------------------------------------------------------------------ install/remove

bool installHook(uintptr_t target, uintptr_t replacement) {
    clearError();
    std::lock_guard<std::mutex> lock(g_hookMutex);

    if (target == 0 || replacement == 0) {
        return fail("install_hook: null target or replacement");
    }
    if (g_hooks.find(target) != g_hooks.end()) {
        return fail("install_hook: target 0x" + [&] {
            char b[32];
            std::snprintf(b, sizeof(b), "%" PRIxPTR, target);
            return std::string(b);
        }() + " is already hooked");
    }
    RangeInfo info = findRange(target, 1);
    if (!info.ok || !info.x) {
        return fail("install_hook: target is not in an executable mapping");
    }

    std::vector<uint8_t> original;   // байты пролога целиком (copiedLen штук)
    std::vector<uint8_t> patch;      // байты перехода на replacement (patchSize штук)
    size_t patchSize = 0;
    size_t copiedLen = 0;

#if defined(__aarch64__)
    patchSize = kArm64PatchSize;
    copiedLen = kArm64PatchSize;
    original.resize(copiedLen);
    if (!readMem(target, original.data(), copiedLen)) return false;
    for (size_t off = 0; off < copiedLen; off += 4) {
        uint32_t insn;
        std::memcpy(&insn, original.data() + off, 4);
        if (arm64IsPcRelative(insn)) {
            return fail("install_hook: PC-relative instruction at target+0x" +
                        std::to_string(off) + " cannot be relocated to trampoline");
        }
        if (arm64IsRet(insn) && off + 4 < copiedLen) {
            return fail("install_hook: function ends (ret) inside the 16-byte patch "
                        "window; hook would overwrite adjacent code");
        }
    }
    {
        auto jump = makeArm64Jump(replacement);
        patch.resize(patchSize);
        std::memcpy(patch.data(), jump.data(), patchSize);
    }
#elif defined(__x86_64__)
    patchSize = kX86PatchSize;
    {
        size_t availInMap = static_cast<size_t>(info.end - target);
        size_t readAvail = std::min<size_t>(availInMap, 48);
        if (readAvail < patchSize) {
            return fail("install_hook: not enough mapped bytes at target");
        }
        std::vector<uint8_t> window(readAvail);
        if (!readMem(target, window.data(), readAvail)) return false;
        size_t copied = 0;
        while (copied < patchSize) {
            InsnInfoX86 dec = decodeX86_64(window.data() + copied, readAvail - copied);
            if (!dec.valid || dec.len == 0) {
                return fail("install_hook: unsupported x86-64 instruction at target+0x" +
                            std::to_string(copied) + " (cannot determine length safely)");
            }
            if (dec.branch) {
                return fail("install_hook: relative branch at target+0x" +
                            std::to_string(copied) + " cannot be relocated to trampoline");
            }
            if (dec.ripRel) {
                return fail("install_hook: RIP-relative instruction at target+0x" +
                            std::to_string(copied) + " cannot be relocated to trampoline");
            }
            if (dec.ret && copied + dec.len < patchSize) {
                return fail("install_hook: function ends (ret) inside the 13-byte patch "
                            "window; hook would overwrite adjacent code");
            }
            copied += dec.len;
        }
        copiedLen = copied;
        original.assign(window.begin(), window.begin() + copiedLen);
        patch = makeX86Jump(replacement);
    }
#else
    (void)target;
    (void)replacement;
    return fail("install_hook: inline hooks are supported only on arm64-v8a and x86_64");
#endif

    // Trampoline: [оригинал пролога][переход обратно в target+copiedLen]
    long pageSize = ::sysconf(_SC_PAGESIZE);
    if (pageSize <= 0) pageSize = 4096;
    void* trampRaw = ::mmap(nullptr, static_cast<size_t>(pageSize), PROT_READ | PROT_WRITE | PROT_EXEC,
                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (trampRaw == MAP_FAILED) {
        return fail(std::string("install_hook: mmap trampoline failed: ") + std::strerror(errno));
    }
    auto* tramp = static_cast<uint8_t*>(trampRaw);
    std::memcpy(tramp, original.data(), copiedLen);
#if defined(__aarch64__)
    {
        auto back = makeArm64Jump(target + copiedLen);
        std::memcpy(tramp + copiedLen, back.data(), patchSize);
    }
#elif defined(__x86_64__)
    {
        auto back = makeX86Jump(target + copiedLen);
        std::memcpy(tramp + copiedLen, back.data(), back.size());
    }
#endif
    __builtin___clear_cache(reinterpret_cast<char*>(tramp),
                            reinterpret_cast<char*>(tramp + copiedLen + patchSize));

    // Патч цели: mprotect + memcpy + сброс кэша внутри writeRawBytes.
    if (!writeRawBytes(target, patch.data(), patchSize)) {
        ::munmap(trampRaw, static_cast<size_t>(pageSize));
        return false;
    }

    HookRecord rec;
    rec.target = target;
    rec.replacement = replacement;
    rec.trampoline = reinterpret_cast<uintptr_t>(tramp);
    rec.trampolineAllocSize = static_cast<size_t>(pageSize);
    rec.originalPatch.assign(original.begin(), original.begin() + patchSize);
    rec.patchSize = patchSize;
    rec.copiedLen = copiedLen;
    rec.installed = true;
    g_hooks[target] = rec;

    logInfo("install_hook target=0x%" PRIxPTR " replacement=0x%" PRIxPTR
            " trampoline=0x%" PRIxPTR " patch=%zu copied=%zu",
            target, replacement, rec.trampoline, patchSize, copiedLen);
    return true;
}

bool removeHook(uintptr_t target) {
    std::lock_guard<std::mutex> lock(g_hookMutex);
    auto it = g_hooks.find(target);
    if (it == g_hooks.end()) {
        return fail("remove_hook: target is not hooked");
    }
    HookRecord rec = it->second;  // копия: запись сотрём только после успеха
    if (!writeRawBytes(target, rec.originalPatch.data(), rec.originalPatch.size())) {
        return false;
    }
    if (rec.trampoline != 0) {
        ::munmap(reinterpret_cast<void*>(rec.trampoline), rec.trampolineAllocSize);
    }
    g_hooks.erase(it);
    logInfo("remove_hook target=0x%" PRIxPTR " restored %zu bytes", target, rec.patchSize);
    return true;
}

bool isHooked(uintptr_t target) {
    std::lock_guard<std::mutex> lock(g_hookMutex);
    return g_hooks.find(target) != g_hooks.end();
}

uintptr_t hookTrampoline(uintptr_t target) {
    std::lock_guard<std::mutex> lock(g_hookMutex);
    auto it = g_hooks.find(target);
    return it == g_hooks.end() ? 0 : it->second.trampoline;
}

uintptr_t testStubAddress() {
    return reinterpret_cast<uintptr_t>(&memhook_test_stub);
}

uintptr_t testStubReplacementAddress() {
    return reinterpret_cast<uintptr_t>(&memhook_test_stub_replacement);
}

const char* testStubPattern() {
#if defined(__aarch64__)
    return "1F 20 03 D5 1F 20 03 D5 1F 20 03 D5 1F 20 03 D5";  // nop x4
#elif defined(__x86_64__)
    return "90 90 90 90 90 90 90 90 90 90 90 90 90 90 90 90";  // nop x16
#else
    return "";
#endif
}

}  // namespace memhook

// ------------------------------------------------------------------ тестовая заглушка
//
// Намеренно naked: первые >=16 байт кода — NOP'ы (не PC-relative, копируются
// в trampoline как есть), дальше сама логика. Обычная компиляторная функция
// могла бы оказаться короче patchSize.

#if defined(__aarch64__)
extern "C" __attribute__((visibility("default"), noinline, aligned(16), naked)) int
memhook_test_stub(int) {
    __asm__ volatile(
        "nop\n"
        "nop\n"
        "nop\n"
        "nop\n"
        "add w0, w0, #41\n"
        "ret\n"
        ::: "memory");
}
#elif defined(__x86_64__)
extern "C" __attribute__((visibility("default"), noinline, aligned(16), naked)) int
memhook_test_stub(int) {
    __asm__ volatile(
        "nop\n" "nop\n" "nop\n" "nop\n" "nop\n" "nop\n" "nop\n" "nop\n"
        "nop\n" "nop\n" "nop\n" "nop\n" "nop\n" "nop\n" "nop\n" "nop\n"
        "add $41, %%edi\n"
        "mov %%edi, %%eax\n"  // результат — в eax, не в edi (аргументном)
        "ret\n"
        ::: "memory");
}
#else
extern "C" __attribute__((visibility("default"), noinline)) int memhook_test_stub(int x) {
    return x + 41;
}
#endif

extern "C" __attribute__((visibility("default"))) int memhook_test_stub_replacement(int x) {
    memhook::logInfo("memhook_test_stub_replacement(%d) -> %d (hooked)", x, x + 1000);
    return x + 1000;
}

// ------------------------------------------------------------------ C API

extern "C" {

bool install_hook(uintptr_t target, uintptr_t replacement) {
    return memhook::installHook(target, replacement);
}

bool remove_hook(uintptr_t target) {
    return memhook::removeHook(target);
}

uintptr_t get_hook_trampoline(uintptr_t target) {
    return memhook::hookTrampoline(target);
}

}  // extern "C"
