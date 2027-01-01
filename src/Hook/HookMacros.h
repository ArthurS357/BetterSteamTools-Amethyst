#pragma once

// ─────────────────────────────────────────────────────────────────
// Hook boilerplate elimination macros.
//
// Convention: macros ending in _D use client_hModule as module.
// Standard macros (no _D suffix) take an explicit module argument.
// ─────────────────────────────────────────────────────────────────

#include "OSTPlatform/include/Detour.h"
#include "Utils/SteamMetadata/PatternLoader.h"

// ── transaction helpers ─────────────────────────────────────────
#define HOOK_BEGIN()                          \
    do {                                       \
        bool _ost_detour_transaction_ok_ = OSTPlatform::Detour::BeginTransaction()

// A failed attach or commit aborts the whole Detours transaction, so none of its hooks is
// installed: say so in the popup, naming the Install() it happened in.
#define HOOK_END()                            \
        _ost_detour_transaction_ok_ = OSTPlatform::Detour::CommitTransaction() && _ost_detour_transaction_ok_; \
        if (!_ost_detour_transaction_ok_) {   \
            PatternLoader::NoteHookFailure(std::string(__FUNCTION__) + ": Detours transaction failed"); \
        }                                     \
    } while (0)

#define UNHOOK_BEGIN()                        \
    do {                                       \
        bool _ost_detour_transaction_ok_ = OSTPlatform::Detour::BeginTransaction()

#define UNHOOK_END()                          \
        _ost_detour_transaction_ok_ = OSTPlatform::Detour::CommitTransaction() && _ost_detour_transaction_ok_; \
    } while (0)

// ── hook function definition ────────────────────────────────────
//  HOOK_FUNC(LoadModuleWithPath, void*, const char* path, bool f) {
//      return oLoadModuleWithPath(path, f);
//  }
//
// generates:
//   using LoadModuleWithPath_t = void*(__fastcall*)(const char*, bool);
//   inline LoadModuleWithPath_t oLoadModuleWithPath = nullptr;
//   void* __fastcall hkLoadModuleWithPath(const char* path, bool f)
#define HOOK_FUNC(name, ret, ...)                         \
    using name##_t = ret(__fastcall*)(__VA_ARGS__);        \
    inline name##_t o##name = nullptr;                      \
    ret __fastcall hk##name(__VA_ARGS__)

    
// ── install ─────────────────────────────────────────────────────
// Call between HOOK_BEGIN / HOOK_END.
#define INSTALL_HOOK_WITH(find, module, name)                         \
do {                                                              \
    void* _p_ = PatternLoader::find(module, #name);                \
    if (_p_) {                                                    \
        o##name = (name##_t)_p_;                                  \
        if (!OSTPlatform::Detour::Attach(reinterpret_cast<void**>(&o##name), reinterpret_cast<void*>(hk##name))) { \
            _ost_detour_transaction_ok_ = false;                  \
            PatternLoader::NoteHookFailure(#name " (Detours attach failed)"); \
        }                                                         \
    }                                                             \
} while (0)

#define INSTALL_HOOK(module, name)      INSTALL_HOOK_WITH(FindPattern, module, name)
#define INSTALL_HOOK_C(name)            INSTALL_HOOK(client_hModule, name)
#define INSTALL_HOOK_U(name)            INSTALL_HOOK(ui_hModule, name)

// Best-effort hook: a missing pattern leaves o##name null and the hook
// uninstalled, with no "Missing Signatures" popup. The detour and every
// caller of o##name must cope with the hook never firing.
#define INSTALL_HOOK_OPTIONAL(module, name) INSTALL_HOOK_WITH(FindPatternOptional, module, name)
#define INSTALL_HOOK_OPTIONAL_C(name)   INSTALL_HOOK_OPTIONAL(client_hModule, name)

// ── uninstall ───────────────────────────────────────────────────
// Call between UNHOOK_BEGIN / UNHOOK_END.
#define UNINSTALL_HOOK(name)                                          \
    do {                                                              \
        if (o##name) {                                                \
            if (OSTPlatform::Detour::Detach(reinterpret_cast<void**>(&o##name), reinterpret_cast<void*>(hk##name))) { \
                o##name = nullptr;                                    \
            } else {                                                  \
                _ost_detour_transaction_ok_ = false;                  \
            }                                                         \
        }                                                             \
    } while (0)
#define UNINSTALL_HOOK_C(name)        UNINSTALL_HOOK(name)
#define UNINSTALL_HOOK_U(name)        UNINSTALL_HOOK(name)

// ── resolve function definition ────────────────────────────────────
//   RESOLVE_FUNC(CUtlMemoryGrow, void*, CUtlVector<AppId_t>*, int);
// generates:
//   using CUtlMemoryGrow_t = void*(__fastcall*)(CUtlVector<AppId_t>*, int);
//   inline CUtlMemoryGrow_t oCUtlMemoryGrow = nullptr;
#define RESOLVE_FUNC(name, ret, ...)                       \
    using name##_t = ret(__fastcall*)(__VA_ARGS__);        \
    inline name##_t o##name = nullptr

// ── resolve ─────────────────────────────────────────────────────
// Find signature → cast to name##_t → assign to o##name.
#define RESOLVE(module, name) \
do { \
    void* _p_ = PatternLoader::FindPattern(module, #name); \
    if (_p_) { \
        o##name = reinterpret_cast<name##_t>(_p_); \
    } \
} while (0)

#define RESOLVE_C(name)       RESOLVE(client_hModule, name)
#define RESOLVE_U(name)       RESOLVE(ui_hModule, name)
