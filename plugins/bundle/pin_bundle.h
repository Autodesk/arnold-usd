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
#pragma once

// Keeps the bundle library loaded until the process exits (#2857).
//
// The bundle is linked against a shared USD. When that USD is already loaded by the host, the static initializers of
// the bundle register its TfTypes, among other things, in the USD library, keeping pointers into the bundle's memory.
// Arnold unloads its plugins in AiEnd, and a library without a node_loader setting a valid version right after
// AiBegin scanned it, while the USD library stays loaded with registrations pointing into the unloaded bundle. The
// next TfType lookup by typeid, for example when a USD python module is imported, then reads unloaded memory and
// crashes. Pinning the bundle in memory avoids it.
//
// To be called from the node_loader of the bundle. Only the first call has an effect.
void ArnoldUsdPinBundleInMemory();
