//
// SPDX-License-Identifier: Apache-2.0
//

// Copyright 2022 Autodesk, Inc.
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
/// @file common_utils.h
///
/// Common utils.
#pragma once
#include <charconv>
#include <string>
#include <system_error>

#include <pxr/pxr.h>

#include <pxr/base/arch/export.h>

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/vt/value.h>
#include <pxr/usd/sdf/path.h>

#include <ai.h>

PXR_NAMESPACE_OPEN_SCOPE

// This new const API was introduced in 7.3.7.0
#if ARNOLD_VERSION_NUM < 70307 
constexpr auto AiArrayMapConst = AiArrayMap;
constexpr auto AiArrayUnmapConst = AiArrayUnmap;
#endif

// Older versions of Arnold had imagers defined as drivers
#if ARNOLD_VERSION_NUM < 70301
static const int AI_NODE_IMAGER = AI_NODE_DRIVER;
#endif

/// Highest element index accepted in an array connection, such as "inputs:color:i3" or "nodes[3]". Connecting an
/// element allocates the array up to that index.
constexpr unsigned int ARNOLD_USD_MAX_ARRAY_INDEX = 1u << 20;

/// Parses a string made only of decimal digits.
///
/// @param str String to parse.
/// @param maxValue Highest value accepted.
/// @param value Parsed value, only set when the function succeeds.
/// @return False if the string is empty, has other characters than digits, or its value is above maxValue.
inline bool ArnoldUsdParseUnsigned(const std::string& str, unsigned int maxValue, unsigned int& value)
{
    if (str.empty() || str.find_first_not_of("0123456789") != std::string::npos)
        return false;
    unsigned long long parsed = 0;
    const char* end = str.data() + str.size();
    const auto result = std::from_chars(str.data(), end, parsed);
    if (result.ec != std::errc() || result.ptr != end || parsed > maxValue)
        return false;
    value = static_cast<unsigned int>(parsed);
    return true;
}

// convert from "snake_case" to "camelCase"
// ignores the capitalization of input strings: letters are only capitalized
// if they follow an underscore
//
ARCH_HIDDEN
std::string ArnoldUsdMakeCamelCase(const std::string &in);

// convert from "CamelCase" or "camelCase" to "snake_case"
// an underscore is inserted before each uppercase letter (except at the very
// start of the string) and the letter is lowercased.
//
ARCH_HIDDEN
std::string ArnoldUsdMakeSnakeCase(const std::string &in);

template <typename F>
ARCH_HIDDEN
void ArnoldUsdCheckForSdfPathValue(const VtValue& value, F&& f)
{
    if (value.IsHolding<SdfPath>()) {
        f(value.UncheckedGet<SdfPath>());
    } else if (value.IsHolding<std::string>()) {
        const auto s = value.UncheckedGet<std::string>();
        if (!s.empty() && *s.begin() == '/') {
            f(SdfPath{value.UncheckedGet<std::string>()});
        }
    }
}

template <typename F>
ARCH_HIDDEN
void ArnoldUsdCheckForSdfPathVectorValue(const VtValue& value, F&& f)
{
    if (value.IsHolding<SdfPathVector>()) {
       f(value.UncheckedGet<SdfPathVector>());
    } else if (value.IsHolding<std::string>()) {
        // Split with space
        const auto s = value.UncheckedGet<std::string>();
        SdfPathVector paths;
        for (const auto &path: TfStringTokenize(s)) {
            paths.emplace_back(path);
        }
        f(paths);
    }
}

ARCH_HIDDEN
int ArnoldUsdGetLogFlagsFromVerbosity(int verbosity);

ARCH_HIDDEN
int ArnoldUsdGetLogVerbosityFromFlags(int flags);

/// Returns whether a log, report, stats or profile file path read from the scene (a RenderSettings prim)
/// can be used. These paths are ignored with a warning unless ARNOLD_USD_ALLOW_STAGE_LOG_FILES is set,
/// the host sets them instead (kick command line, HDARNOLD_* environment variables, render delegate settings).
///
/// @param settingName Name of the setting, for the warning (e.g. "log:file").
/// @param path The file path read from the scene.
/// @return True if the path can be used.
ARCH_HIDDEN
bool ArnoldUsdAllowSceneLogFile(const char *settingName, const std::string &path);

void ArnoldUsdApplyParentMatrix(AtNode *child, const AtNode *parent);

PXR_NAMESPACE_CLOSE_SCOPE
