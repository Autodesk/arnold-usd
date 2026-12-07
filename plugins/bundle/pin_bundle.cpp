//
// SPDX-License-Identifier: Apache-2.0
//

// Copyright 2026 Autodesk, Inc.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
#include "pin_bundle.h"

#include <ai_msg.h>

#include <atomic>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace {
// An address in the bundle, to find the library it belongs to. Internal linkage, so that it can't be interposed by a
// symbol with the same name in another library.
void BundleAnchor() {}
} // namespace

void ArnoldUsdPinBundleInMemory()
{
    // Arnold calls the node_loader several times while loading a library
    static std::atomic<bool> s_pinned{false};
    if (s_pinned.exchange(true))
        return;

#if defined(_WIN32)
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<LPCWSTR>(&BundleAnchor), &module)) {
        AiMsgWarning("[usd] Unable to keep the bundle library loaded (error %lu)", GetLastError());
    }
#else
    Dl_info info;
    if (!dladdr(reinterpret_cast<void *>(&BundleAnchor), &info) || !info.dli_fname) {
        AiMsgWarning("[usd] Unable to find the bundle library to keep it loaded");
        return;
    }
    // With RTLD_NOLOAD, the library already loaded isn't loaded again, it only gets the RTLD_NODELETE flag, so that
    // closing it, as Arnold does in AiEnd, doesn't unload it. The handle is never closed.
    if (!dlopen(info.dli_fname, RTLD_LAZY | RTLD_LOCAL | RTLD_NOLOAD | RTLD_NODELETE)) {
        const char *error = dlerror();
        AiMsgWarning("[usd] Unable to keep the bundle library loaded: %s", error ? error : "unknown error");
    }
#endif
}
