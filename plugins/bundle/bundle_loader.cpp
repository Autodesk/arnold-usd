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

// The node_loader of a bundle built without the procedural (ENABLE_PROCEDURAL_IN_BUNDLE=OFF), which installs no node.
//
// When the bundle folder is in ARNOLD_PLUGIN_PATH, AiBegin loads the bundle, and would unload it right away if it had
// no node_loader setting a valid version, which crashes a host that already loaded USD (#2857, see pin_bundle.h).
// With this loader, Arnold records the bundle as a loaded plugin, even if it installs no node, like
// testsuite/common/usd_proc_guard.cpp. As Arnold still unloads its plugins in AiEnd, the bundle is also pinned in
// memory.
#include <ai.h>

#include <cstring>

#include "pin_bundle.h"

node_loader
{
    ArnoldUsdPinBundleInMemory();
    // Arnold only records a plugin whose loader sets a valid version, even if it installs no node
    strcpy(node->version, AI_VERSION);
    return false;
}
