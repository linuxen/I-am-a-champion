#include "database.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace {

[[noreturn]] void ThrowOOM() {
    throw std::runtime_error("(error) OOM command not allowed when used memory > 'maxmemory'");
}

} // namespace

size_t DataBase::PushBack(std::string_view key, std::string_view value) {
    const std::string_view values[] = {value};
    return PushBackMany(key, std::span<const std::string_view>(values, 1));
}

size_t DataBase::PushFront(std::string_view key, std::string_view value) {
    const std::string_view values[] = {value};
    return PushFrontMany(key, std::span<const std::string_view>(values, 1));
}

size_t DataBase::PushBackMany(std::string_view key, std::span<const std::string_view> values) {
    if (values.empty()) {
        return ListLength(key);
    }

    ExpireIfNeeded(key);

    if (maxmemory_ == 0) {
        auto it = storage_.find(key);
        if (it == storage_.end()) {
            List list;
            for (std::string_view value : values) {
                list.emplace_back(value);
            }

            const size_t size = list.size();
            storage_.emplace(std::string(key), std::move(list));
            EraseExpire(key);
            return size;
        }

        auto* list = std::get_if<List>(&it->second);
        if (list == nullptr) {
            throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
        }

        for (std::string_view value : values) {
            list->emplace_back(value);
        }
        return list->size();
    }

    const size_t before = KeyMemoryOrZero(key);
    auto it = storage_.find(key);

    if (it == storage_.end()) {
        List list;
        size_t payload = 0;
        for (std::string_view value : values) {
            payload += value.size();
            list.emplace_back(value);
        }

        const size_t size = list.size();
        auto inserted = storage_.emplace(std::string(key), std::move(list));
        EraseExpire(key);
        SetTrackedPayload(key, payload);
        RefreshKeyMemory(key, before);

        if (maxmemory_ != 0 && used_memory_ > maxmemory_) {
            const size_t current = KeyMemoryOrZero(key);
            storage_.erase(inserted.first);
            EraseExpire(key);
            RefreshKeyMemory(key, current);
            ThrowOOM();
        }
        return size;
    }

    auto* list = std::get_if<List>(&it->second);
    if (list == nullptr) {
        throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
    }

    size_t added_payload = 0;
    for (std::string_view value : values) {
        added_payload += value.size();
        list->emplace_back(value);
    }
    AddTrackedPayload(key, added_payload);
    RefreshKeyMemory(key, before);

    if (maxmemory_ != 0 && used_memory_ > maxmemory_) {
        const size_t current = KeyMemoryOrZero(key);
        for (size_t i = 0; i < values.size(); ++i) {
            list->pop_back();
        }
        SubtractTrackedPayload(key, added_payload);
        RefreshKeyMemory(key, current);
        ThrowOOM();
    }

    return list->size();
}

size_t DataBase::PushFrontMany(std::string_view key, std::span<const std::string_view> values) {
    if (values.empty()) {
        return ListLength(key);
    }

    ExpireIfNeeded(key);

    if (maxmemory_ == 0) {
        auto it = storage_.find(key);
        if (it == storage_.end()) {
            List list;
            for (std::string_view value : values) {
                list.emplace_front(value);
            }

            const size_t size = list.size();
            storage_.emplace(std::string(key), std::move(list));
            EraseExpire(key);
            return size;
        }

        auto* list = std::get_if<List>(&it->second);
        if (list == nullptr) {
            throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
        }

        for (std::string_view value : values) {
            list->emplace_front(value);
        }
        return list->size();
    }

    const size_t before = KeyMemoryOrZero(key);
    auto it = storage_.find(key);

    if (it == storage_.end()) {
        List list;
        size_t payload = 0;
        for (std::string_view value : values) {
            payload += value.size();
            list.emplace_front(value);
        }

        const size_t size = list.size();
        auto inserted = storage_.emplace(std::string(key), std::move(list));
        EraseExpire(key);
        SetTrackedPayload(key, payload);
        RefreshKeyMemory(key, before);

        if (maxmemory_ != 0 && used_memory_ > maxmemory_) {
            const size_t current = KeyMemoryOrZero(key);
            storage_.erase(inserted.first);
            EraseExpire(key);
            RefreshKeyMemory(key, current);
            ThrowOOM();
        }
        return size;
    }

    auto* list = std::get_if<List>(&it->second);
    if (list == nullptr) {
        throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
    }

    size_t added_payload = 0;
    for (std::string_view value : values) {
        added_payload += value.size();
        list->emplace_front(value);
    }
    AddTrackedPayload(key, added_payload);
    RefreshKeyMemory(key, before);

    if (maxmemory_ != 0 && used_memory_ > maxmemory_) {
        const size_t current = KeyMemoryOrZero(key);
        for (size_t i = 0; i < values.size(); ++i) {
            list->pop_front();
        }
        SubtractTrackedPayload(key, added_payload);
        RefreshKeyMemory(key, current);
        ThrowOOM();
    }

    return list->size();
}

size_t DataBase::ListLength(std::string_view key) const {
    auto it = storage_.find(key);

    if (it == storage_.end() || IsExpired(key)) {
        return 0;
    }

    const auto* list = std::get_if<List>(&it->second);
    if (list == nullptr) {
        throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
    }

    return list->size();
}

const List* DataBase::ListPtr(std::string_view key) const {
    auto it = storage_.find(key);

    if (it == storage_.end() || IsExpired(key)) {
        return nullptr;
    }

    const auto* list = std::get_if<List>(&it->second);
    if (list == nullptr) {
        throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
    }

    return list;
}

std::optional<std::string> DataBase::PopFront(std::string_view key) {
    ExpireIfNeeded(key);

    if (maxmemory_ == 0) {
        auto it = storage_.find(key);
        if (it == storage_.end()) {
            return std::nullopt;
        }

        auto* list = std::get_if<List>(&it->second);
        if (list == nullptr) {
            throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
        }

        if (list->empty()) {
            return std::nullopt;
        }

        std::string value = std::move(list->front());
        list->pop_front();

        if (list->empty()) {
            storage_.erase(it);
            EraseExpire(key);
        }

        return value;
    }

    const size_t before = KeyMemoryOrZero(key);
    auto it = storage_.find(key);

    if (it == storage_.end()) {
        return std::nullopt;
    }

    auto* list = std::get_if<List>(&it->second);
    if (list == nullptr) {
        throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
    }

    if (list->empty()) {
        return std::nullopt;
    }

    const size_t removed_payload = list->front().size();
    std::string value = std::move(list->front());
    list->pop_front();
    SubtractTrackedPayload(key, removed_payload);

    if (list->empty()) {
        storage_.erase(it);
        EraseExpire(key);
    }

    RefreshKeyMemory(key, before);
    return value;
}

std::optional<std::string> DataBase::PopBack(std::string_view key) {
    ExpireIfNeeded(key);

    if (maxmemory_ == 0) {
        auto it = storage_.find(key);
        if (it == storage_.end()) {
            return std::nullopt;
        }

        auto* list = std::get_if<List>(&it->second);
        if (list == nullptr) {
            throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
        }

        if (list->empty()) {
            return std::nullopt;
        }

        std::string value = std::move(list->back());
        list->pop_back();

        if (list->empty()) {
            storage_.erase(it);
            EraseExpire(key);
        }

        return value;
    }

    const size_t before = KeyMemoryOrZero(key);
    auto it = storage_.find(key);

    if (it == storage_.end()) {
        return std::nullopt;
    }

    auto* list = std::get_if<List>(&it->second);
    if (list == nullptr) {
        throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
    }

    if (list->empty()) {
        return std::nullopt;
    }

    const size_t removed_payload = list->back().size();
    std::string value = std::move(list->back());
    list->pop_back();
    SubtractTrackedPayload(key, removed_payload);

    if (list->empty()) {
        storage_.erase(it);
        EraseExpire(key);
    }

    RefreshKeyMemory(key, before);
    return value;
}

std::vector<std::string> DataBase::PopFrontCount(std::string_view key, size_t count) {
    ExpireIfNeeded(key);

    if (maxmemory_ == 0) {
        auto it = storage_.find(key);
        if (it == storage_.end()) {
            return {};
        }

        auto* list = std::get_if<List>(&it->second);
        if (list == nullptr) {
            throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
        }

        std::vector<std::string> values;
        values.reserve(std::min(count, list->size()));

        while (count > 0 && !list->empty()) {
            values.push_back(std::move(list->front()));
            list->pop_front();
            --count;
        }

        if (list->empty()) {
            storage_.erase(it);
            EraseExpire(key);
        }

        return values;
    }

    const size_t before = KeyMemoryOrZero(key);
    auto it = storage_.find(key);

    if (it == storage_.end()) {
        return {};
    }

    auto* list = std::get_if<List>(&it->second);
    if (list == nullptr) {
        throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
    }

    std::vector<std::string> values;
    values.reserve(std::min(count, list->size()));

    size_t removed_payload = 0;
    while (count > 0 && !list->empty()) {
        removed_payload += list->front().size();
        values.push_back(std::move(list->front()));
        list->pop_front();
        --count;
    }
    SubtractTrackedPayload(key, removed_payload);

    if (list->empty()) {
        storage_.erase(it);
        EraseExpire(key);
    }

    RefreshKeyMemory(key, before);
    return values;
}

std::vector<std::string> DataBase::PopBackCount(std::string_view key, size_t count) {
    ExpireIfNeeded(key);

    if (maxmemory_ == 0) {
        auto it = storage_.find(key);
        if (it == storage_.end()) {
            return {};
        }

        auto* list = std::get_if<List>(&it->second);
        if (list == nullptr) {
            throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
        }

        std::vector<std::string> values;
        values.reserve(std::min(count, list->size()));

        while (count > 0 && !list->empty()) {
            values.push_back(std::move(list->back()));
            list->pop_back();
            --count;
        }

        if (list->empty()) {
            storage_.erase(it);
            EraseExpire(key);
        }

        return values;
    }

    const size_t before = KeyMemoryOrZero(key);
    auto it = storage_.find(key);

    if (it == storage_.end()) {
        return {};
    }

    auto* list = std::get_if<List>(&it->second);
    if (list == nullptr) {
        throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
    }

    std::vector<std::string> values;
    values.reserve(std::min(count, list->size()));

    size_t removed_payload = 0;
    while (count > 0 && !list->empty()) {
        removed_payload += list->back().size();
        values.push_back(std::move(list->back()));
        list->pop_back();
        --count;
    }
    SubtractTrackedPayload(key, removed_payload);

    if (list->empty()) {
        storage_.erase(it);
        EraseExpire(key);
    }

    RefreshKeyMemory(key, before);
    return values;
}

std::vector<std::string> DataBase::ListRange(std::string_view key, int start, int stop) const {
    auto it = storage_.find(key);

    if (it == storage_.end() || IsExpired(key)) {
        return {};
    }

    const auto* list = std::get_if<List>(&it->second);
    if (list == nullptr) {
        throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
    }

    if (list->empty()) {
        return {};
    }

    const int size = static_cast<int>(list->size());
    if (start < 0) {
        start += size;
    }

    if (stop < 0) {
        stop += size;
    }

    if (start < 0) {
        start = 0;
    }

    if (stop >= size) {
        stop = size - 1;
    }

    if (start > stop || start >= size) {
        return {};
    }

    const size_t range_length = static_cast<size_t>(stop) - static_cast<size_t>(start) + 1;
    std::vector<std::string> range;
    range.reserve(range_length);
    for (int index = start; index <= stop; ++index) {
        range.push_back((*list)[static_cast<size_t>(index)]);
    }
    return range;
}

const std::string* DataBase::ListIndexPtr(std::string_view key, int index) const {
    auto it = storage_.find(key);

    if (it == storage_.end() || IsExpired(key)) {
        return nullptr;
    }

    const auto* list = std::get_if<List>(&it->second);
    if (list == nullptr) {
        throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
    }

    const int size = static_cast<int>(list->size());
    if (index < 0) {
        index += size;
    }

    if (index < 0 || index >= size) {
        return nullptr;
    }

    return &(*list)[static_cast<size_t>(index)];
}

std::optional<std::string> DataBase::ListIndex(std::string_view key, int index) const {
    const std::string* value = ListIndexPtr(key, index);
    if (value == nullptr) {
        return std::nullopt;
    }
    return *value;
}

std::string DataBase::ListSet(std::string_view key, int index, std::string_view value) {
    ExpireIfNeeded(key);

    if (maxmemory_ == 0) {
        auto it = storage_.find(key);
        if (it == storage_.end()) {
            throw std::runtime_error("no such key");
        }

        auto* list = std::get_if<List>(&it->second);
        if (list == nullptr) {
            throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
        }

        const int size = static_cast<int>(list->size());
        if (index < 0) {
            index += size;
        }
        if (index < 0 || index >= size) {
            throw std::out_of_range("index out of range");
        }

        (*list)[static_cast<size_t>(index)].assign(value);
        return "OK";
    }

    const size_t before = KeyMemoryOrZero(key);
    auto it = storage_.find(key);

    if (it == storage_.end()) {
        throw std::runtime_error("no such key");
    }

    auto* list = std::get_if<List>(&it->second);
    if (list == nullptr) {
        throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
    }

    const int size = static_cast<int>(list->size());
    if (index < 0) {
        index += size;
    }
    if (index < 0 || index >= size) {
        throw std::out_of_range("index out of range");
    }

    std::string& current = (*list)[static_cast<size_t>(index)];
    std::string old_value;
    if (maxmemory_ != 0) {
        old_value = current;
    }
    const size_t old_size = current.size();

    if (value.size() >= current.size()) {
        AddTrackedPayload(key, value.size() - current.size());
    } 
    
    else {
        SubtractTrackedPayload(key, current.size() - value.size());
    }
    current.assign(value);

    RefreshKeyMemory(key, before);

    if (maxmemory_ != 0 && used_memory_ > maxmemory_) {
        const size_t current_memory = KeyMemoryOrZero(key);
        if (old_size >= value.size()) {
            AddTrackedPayload(key, old_size - value.size());
        } 
        
        else {
            SubtractTrackedPayload(key, value.size() - old_size);
        }
        current.assign(old_value);
        RefreshKeyMemory(key, current_memory);
        ThrowOOM();
    }

    return "OK";
}

int DataBase::ListInsert(std::string_view key, bool before, std::string_view pivot, std::string_view value) {
    ExpireIfNeeded(key);

    if (maxmemory_ == 0) {
        auto it = storage_.find(key);
        if (it == storage_.end()) {
            return 0;
        }

        auto* list = std::get_if<List>(&it->second);
        if (list == nullptr) {
            throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
        }

        for (auto iter = list->begin(); iter != list->end(); ++iter) {
            if (*iter == pivot) {
                if (!before) {
                    ++iter;
                }

                list->insert(iter, std::string(value));
                return static_cast<int>(list->size());
            }
        }

        return -1;
    }

    const size_t old_memory = KeyMemoryOrZero(key);
    auto it = storage_.find(key);

    if (it == storage_.end()) {
        return 0;
    }

    auto* list = std::get_if<List>(&it->second);
    if (list == nullptr) {
        throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
    }

    size_t insert_index = 0;
    for (auto iter = list->begin(); iter != list->end(); ++iter, ++insert_index) {
        if (*iter == pivot) {
            if (!before) {
                ++iter;
                ++insert_index;
            }
            
            list->insert(iter, std::string(value));
            AddTrackedPayload(key, value.size());
            RefreshKeyMemory(key, old_memory);

            if (maxmemory_ != 0 && used_memory_ > maxmemory_) {
                const size_t current = KeyMemoryOrZero(key);
                list->erase(list->begin() + static_cast<std::ptrdiff_t>(insert_index));
                SubtractTrackedPayload(key, value.size());
                RefreshKeyMemory(key, current);
                ThrowOOM();
            }
            return static_cast<int>(list->size());
        }
    }

    return -1;
}
