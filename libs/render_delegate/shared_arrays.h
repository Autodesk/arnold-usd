
#pragma once

#include <ai.h>
#include <mutex>
#include <pxr/pxr.h>
#include "utils.h"

// We have two methods for storing the arrays we share with Arnold
// 1. Keep the shared arrays in each hydra objets
// 2. Keep all the shared arrays in a static global map
// The first one can lead to issues if the arrays are copied somewhere else, for example in another plugin
// or in the core, since the copy will add a reference to it. The deletion of the hydra object will delete the array
// while other entities are still using it.
// The second is safer since the arrays are deleted when there are not reference to them anymore and they are not
// dependent on an hydra object. It also allows to share arrays between hydra objects. However it needs more testing to
// make sure there is no degradation of performance due to contention or high load in the hash map.
// The following define allows to switch between the two methods for testing
#define SHARED_ARRAYS_USE_GLOBAL_MAP 1

PXR_NAMESPACE_OPEN_SCOPE

// Compile time mapping of USD type to Arnold types
template<typename T> inline uint32_t GetArnoldTypeFor(const T &) {return AI_TYPE_UNDEFINED;}
template<> inline uint32_t GetArnoldTypeFor(const GfVec3f &) {return AI_TYPE_VECTOR;}
template<> inline uint32_t GetArnoldTypeFor(const GfVec2f &) {return AI_TYPE_VECTOR2;}
template<> inline uint32_t GetArnoldTypeFor(const VtArray<GfVec3f> &) {return AI_TYPE_VECTOR;}
template<> inline uint32_t GetArnoldTypeFor(const std::vector<GfVec3f> &) {return AI_TYPE_VECTOR;}
template<> inline uint32_t GetArnoldTypeFor(const VtArray<int> &) {return AI_TYPE_INT;}
template<> inline uint32_t GetArnoldTypeFor(const VtArray<unsigned int> &) {return AI_TYPE_UINT;}
template<> inline uint32_t GetArnoldTypeFor(const VtArray<GfVec2f> &) {return AI_TYPE_VECTOR2;}
// GfMatrix4f has the same memory layout as AtMatrix (row-major float[4][4])
template<> inline uint32_t GetArnoldTypeFor(const VtArray<GfMatrix4f> &) {return AI_TYPE_MATRIX;}

// 
template <typename DerivedT>
struct ArrayOperations {
    template <typename T>
    inline AtArray* CreateAtArrayFromVtValue(const VtValue &value, int32_t forcedType = -1) {
        // Make sure the array contained has the correct type
        if (!value.IsHolding<T>()) {
            return nullptr;
        }

        // Unpack VtArray an call AtArray creation from VtArray in the derived class
        const T& vtArray = value.UncheckedGet<T>();
        auto *child = static_cast<DerivedT*>(this);
        return child->template CreateAtArrayFromVtArray<T>(vtArray, forcedType);
    }
};


/// Returns the number of keys of an Arnold array built from time samples, at most HD_ARNOLD_MAX_MOTION_KEYS.
template <typename SampledType>
inline uint8_t HdArnoldGetNumArrayKeys(const SampledType& samples)
{
    return static_cast<uint8_t>(std::min<size_t>(samples.count, HD_ARNOLD_MAX_MOTION_KEYS));
}

/// Returns the index of the sample to use for each key of an Arnold array: every key of an Arnold array has the same
/// number of elements, so when the samples have different sizes, the sample USD holds at the frame (whose size matches
/// the other static arrays, like the vertex indices) is used for all the keys.
template <typename SampledType>
inline std::vector<size_t> HdArnoldGetArrayKeySamples(const SampledType& samples, uint8_t nkeys)
{
    std::vector<size_t> keySamples(nkeys, 0);
    const size_t nelements = nkeys > 0 ? samples.values[0].size() : 0;
    for (size_t i = 1; i < nkeys; ++i) {
        if (samples.values[i].size() != nelements) {
            const size_t referenceSample = std::min<size_t>(GetHeldFrameTimeIndex(samples), nkeys - 1);
            return std::vector<size_t>(nkeys, referenceSample);
        }
        keySamples[i] = i;
    }
    return keySamples;
}

struct ArrayCopier : public ArrayOperations<ArrayCopier> {

    template <typename T>
    inline AtArray* CreateAtArrayFromVtArray(
        const T& vtArray, int32_t forcedType = -1)
    {
        const void* vtArr = static_cast<const void*>(vtArray.cdata());
        if (!vtArr) {
            return nullptr;
        }
        const uint32_t nelements = vtArray.size();
        const uint32_t type = forcedType == -1 ? GetArnoldTypeFor(vtArray) : forcedType;
        return AiArrayConvert(nelements, 1, type, vtArray.data());
    }

    template <typename T>
    inline AtArray* CreateAtArrayFromTimeSamples(const HdArnoldSampledPrimvarType& timeSamples) {
        if (timeSamples.count == 0)
            return nullptr;

        // Unbox
        HdArnoldSampledType<T> xf;
        xf.UnboxFrom(timeSamples);
        const auto nkeys = HdArnoldGetNumArrayKeys(xf);
        const auto keySamples = HdArnoldGetArrayKeySamples(xf, nkeys);
        const auto &v0 = xf.values[keySamples[0]];
        const uint32_t nelements = v0.size();
        const uint32_t type = GetArnoldTypeFor(v0);
        AtArray* arr = AiArrayAllocate(nelements, nkeys, type);
        for (size_t index = 0; index < nkeys; index++) {
            const auto &data = xf.values[keySamples[index]];
            AiArraySetKey(arr, index, data.data());
        }
        return arr;
    }

    inline bool empty() const {
        return true;
    }
};

#if ARNOLD_VERSION_NUM > 70307
// Shared array buffer holder
struct ArrayHolder : public ArrayOperations<ArrayHolder> {
    // We need to keep a count here because we also hold the timesamples which could all point to the same buffer
    struct HeldArray {
        HeldArray(uint32_t nref_, const VtValue& val_) : nref(nref_), val(val_) {}
        uint32_t nref;
        VtValue val;
    };

#if SHARED_ARRAYS_USE_GLOBAL_MAP
    using BufferMapT = std::unordered_map<const void*, HeldArray>;
    // The buffer map is static here
    static BufferMapT _bufferMap;
    // bufferMapMutex is used to make sure the bufferMap is not accessed concurrently in the Sync function.
    static std::mutex _bufferMapMutex;
#else
    // This structure holds a Key Value map in a vector, which should have a smaller footprint in memory and be fast for small numbers of elements (<10)
    // It is interchangeable with a unordered_map in ArrayHolder. However for scenes with many timesamples the map can quickly fill and using a linear search
    // might become to slow compared to unordered_map.
    template <typename Key, typename Value>
    struct linear_map : std::vector<std::pair<Key, Value>> {
        auto find(const Key &key) {
            return std::find_if(this->begin(), this->end(), [&key](const std::pair<Key, Value> &val){return val.first == key;});
        }

        auto emplace(const Key &key, const Value &val) {
            return this->emplace_back(key, val);
        }
        // We might want to erase by resetting the value without resizing the vector.
        // At the moment there are only a few elements stored, so it's probably not worth doing it now
        // and we should benchmark it, avd we would have to implement the function "empty" to return the number of non null key
        // auto erase(std::vector<std::pair<Key, Value>>::iterator it) {
        //     it->first = nullptr;
        //     it->second = HeldArray();
        // }
    };

    // Previously we were using an unordered_map:
    //using BufferMapT = std::unordered_map<const void*, HeldArray>;
    using BufferMapT = linear_map<const void*, HeldArray>;
    BufferMapT _bufferMap;
    // bufferMapMutex is used to make sure the bufferMap is not accessed concurrently in the Sync function.
    std::mutex _bufferMapMutex;
#endif

    // TODO we could store the created AtArray and reuse it to benefit from usd deduplication
    template <typename T>
    AtArray* CreateAtArrayFromTimeSamples(const HdArnoldSampledPrimvarType& timeSamples)
    {
        if (timeSamples.count == 0)
            return nullptr;

        // Unbox
        HdArnoldSampledType<T> unboxed;
        unboxed.UnboxFrom(timeSamples);

        if (unboxed.count == 0)
            return nullptr;
        const uint8_t nkeys = HdArnoldGetNumArrayKeys(unboxed);
        const auto keySamples = HdArnoldGetArrayKeySamples(unboxed, nkeys);
        const auto& v0 = unboxed.values[keySamples[0]];
        if (v0.empty())
            return nullptr;
        std::vector<const void*> ptrsToSamples; // use SmallVector ??
        for (uint8_t i = 0; i < nkeys; ++i) {
            const auto& val = unboxed.values[keySamples[i]];
            ptrsToSamples.push_back(val.data());
        }
        const uint32_t nelements = v0.size();
        const uint32_t type = GetArnoldTypeFor(v0);
        const void** samples = ptrsToSamples.data();

        const std::lock_guard<std::mutex> lock(_bufferMapMutex);

        AtArray* atArray = AiArrayMakeShared(nelements, nkeys, type, samples, ReleaseArrayCallback, this);
        if (atArray) {
            // Only the buffers of the keys given to Arnold are released by ReleaseArrayCallback.
            for (size_t i = 0; i < nkeys; ++i) {
                const VtValue& val = timeSamples.values[keySamples[i]];
                if (val.template IsHolding<T>()) {
                    const T& arr = val.template UncheckedGet<T>();
                    const void* ptr = static_cast<const void*>(arr.cdata());
                    auto bufferIt = _bufferMap.find(ptr);
                    if (bufferIt == _bufferMap.end()) {
                        _bufferMap.emplace(ptr, HeldArray{1, val});
                    } else {
                        HeldArray& held = bufferIt->second;
                        held.nref++;
                    }
                }
            }
        }
        return atArray;
    }

    template <typename T>
    AtArray* CreateAtArrayFromVtArray(
        const T& vtArray, int32_t forcedType = -1)
    {
        const void* arr = static_cast<const void*>(vtArray.cdata());
        // Look for at AtArray stored with the same buffer
        if (!arr) {
            return nullptr;
        }
        const uint32_t nelements = vtArray.size();
        const uint32_t type = forcedType == -1 ? GetArnoldTypeFor(vtArray) : forcedType;
        
        const std::lock_guard<std::mutex> lock(_bufferMapMutex);
        AtArray*  atArray = AiArrayMakeShared(nelements, type, arr, ReleaseArrayCallback, this);
        if (atArray) {
            auto it = _bufferMap.find(arr);
            if (it == _bufferMap.end()) {
                _bufferMap.emplace(arr, HeldArray{1, VtValue(vtArray)});
            } else {
                // This should rarely happen, only when a single buffer is shared inside keys
                HeldArray& held = it->second;
                held.nref++;
            }
        }
        return atArray;
    }

    inline
    static void ReleaseArrayCallback(uint8_t nkeys, const void** buffers, const void* userData)
    {
        void *bufferHolderPtr = const_cast<void*>(userData);
        if (bufferHolderPtr) {
            ArrayHolder *ArrayHolder = static_cast<struct ArrayHolder*>(bufferHolderPtr);
            ArrayHolder->ReleaseArray(nkeys, buffers);
        }
    }

    inline
    void ReleaseArray(uint8_t nkeys, const void** buffers)
    {
        const std::lock_guard<std::mutex> lock(_bufferMapMutex);
        for (int i = 0; i < nkeys; ++i) {
            const void* arr = buffers[i];
            if (arr) {
                auto it = _bufferMap.find(arr);
                if (it != _bufferMap.end()) {
                    HeldArray& arr = it->second;
                    arr.nref--;
                    if (arr.nref == 0) {
                        _bufferMap.erase(it);
                    }
                } else {
                    assert(false); // this should never happen, catch it in debug mode
                }
            }
        }
    }

    inline bool empty() const {
        return _bufferMap.empty();
    }
};

#ifdef ENABLE_SHARED_ARRAYS
using ArrayHandler = ArrayHolder;
#else
using ArrayHandler = ArrayCopier;
#endif

#else // ARNOLD_VERSION <= 70307
using ArrayHandler = ArrayCopier;
#endif

PXR_NAMESPACE_CLOSE_SCOPE
