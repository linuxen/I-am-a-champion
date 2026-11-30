#include "database.h"

#include <algorithm>
#include <cstddef>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace {

[[noreturn]] void ThrowOOM() {
    throw std::runtime_error("(error) OOM command not allowed when used memory > 'maxmemory'");
}

}

int DataBase::SetAdd(std::string_view key, const std::vector<std::string_view>& members) {
    return SetAdd(key, std::span<const std::string_view>(members.data(), members.size()));
}

int DataBase::SetAdd(std::string_view key, std::span<const std::string_view> members) {
    if (members.empty()) {
        return 0;
    }

    ExpireIfNeeded(key);

    if (maxmemory_ == 0) {
        auto it = storage_.find(key);
        if (it == storage_.end()) {
            SetType new_set;
            new_set.max_load_factor(0.7f);
            new_set.reserve(members.size() * 2);

            int added = 0;
            for (std::string_view member : members) {
                if (new_set.emplace(member).second) {
                    ++added;
                }
            }

            storage_.emplace(std::string(key), std::move(new_set));
            EraseExpire(key);
            return added;
        }

        auto* set = std::get_if<SetType>(&it->second);
        if (set == nullptr) {
            throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
        }

        const size_t expected_size = set->size() + members.size();
        if (expected_size > static_cast<size_t>(set->bucket_count() * set->max_load_factor())) {
            set->reserve(expected_size * 2);
        }

        int added = 0;
        for (std::string_view member : members) {
            if (set->emplace(member).second) {
                ++added;
            }
        }
        return added;
    }

    const size_t before = KeyMemoryOrZero(key);
    auto it = storage_.find(key);

    if (it == storage_.end()) {
        SetType new_set;
        new_set.max_load_factor(0.7f);
        new_set.reserve(members.size() * 2);

        size_t payload = 0;
        int added = 0;
        for (std::string_view member : members) {
            if (new_set.emplace(member).second) {
                payload += member.size();
                ++added;
            }
        }

        auto inserted = storage_.emplace(std::string(key), std::move(new_set));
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
        return added;
    }

    auto* set = std::get_if<SetType>(&it->second);
    if (set == nullptr) {
        throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
    }

    const size_t old_bucket_count = set->bucket_count();
    const size_t expected_size = set->size() + members.size();
    if (maxmemory_ == 0 && expected_size > static_cast<size_t>(set->bucket_count() * set->max_load_factor())) {
        set->reserve(expected_size * 2);
    }

    std::vector<std::string> added_members;
    if (maxmemory_ != 0) {
        added_members.reserve(members.size());
    }

    size_t added_payload = 0;
    int added = 0;
    for (std::string_view member : members) {
        auto [member_it, inserted] = set->emplace(member);
        if (inserted) {
            added_payload += member_it->size();
            ++added;
            if (maxmemory_ != 0) {
                added_members.push_back(*member_it);
            }
        }
    }

    AddTrackedPayload(key, added_payload);
    RefreshKeyMemory(key, before);

    if (maxmemory_ != 0 && used_memory_ > maxmemory_) {
        const size_t current = KeyMemoryOrZero(key);
        for (const std::string& member : added_members) {
            set->erase(member);
        }

        if (set->bucket_count() != old_bucket_count) {
            set->rehash(old_bucket_count);
        }
        SubtractTrackedPayload(key, added_payload);
        RefreshKeyMemory(key, current);
        ThrowOOM();
    }

    return added;
}

int DataBase::SetRemove(std::string_view key, const std::vector<std::string_view>& members) {
    return SetRemove(key, std::span<const std::string_view>(members.data(), members.size()));
}

int DataBase::SetRemove(std::string_view key, std::span<const std::string_view> members) {
    ExpireIfNeeded(key);

    if (maxmemory_ == 0) {
        auto it = storage_.find(key);
        if (it == storage_.end()) {
            return 0;
        }

        auto* set = std::get_if<SetType>(&it->second);
        if (set == nullptr) {
            throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
        }

        int removed = 0;
        for (std::string_view member : members) {
            if (auto member_it = set->find(member); member_it != set->end()) {
                set->erase(member_it);
                ++removed;
            }
        }

        if (set->empty()) {
            storage_.erase(it);
            EraseExpire(key);
        }

        return removed;
    }

    const size_t before = KeyMemoryOrZero(key);
    auto it = storage_.find(key);

    if (it == storage_.end()) {
        return 0;
    }

    auto* set = std::get_if<SetType>(&it->second);
    if (set == nullptr) {
        throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
    }

    int removed = 0;
    size_t removed_payload = 0;
    for (std::string_view member : members) {
        if (auto member_it = set->find(member); member_it != set->end()) {
            removed_payload += member_it->size();
            set->erase(member_it);
            ++removed;
        }
    }
    SubtractTrackedPayload(key, removed_payload);

    if (set->empty()) {
        storage_.erase(it);
        EraseExpire(key);
    }

    RefreshKeyMemory(key, before);
    return removed;
}

int DataBase::SetIsMember(std::string_view key, std::string_view member) const {
    auto it = storage_.find(key);

    if (it == storage_.end() || IsExpired(key)) {
        return 0;
    }

    const auto* set = std::get_if<SetType>(&it->second);
    if (set == nullptr) {
        throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
    }

    return set->contains(member) ? 1 : 0;
}

std::vector<std::string> DataBase::SetMembers(std::string_view key) const {
    auto it = storage_.find(key);

    if (it == storage_.end() || IsExpired(key)) {
        return {};
    }

    const auto* set = std::get_if<SetType>(&it->second);
    if (set == nullptr) {
        throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
    }

    std::vector<std::string> result;
    result.reserve(set->size());
    result.insert(result.end(), set->begin(), set->end());
    std::sort(result.begin(), result.end());
    return result;
}

std::vector<std::string_view> DataBase::SetMemberViews(std::string_view key) const {
    auto it = storage_.find(key);

    if (it == storage_.end() || IsExpired(key)) {
        return {};
    }

    const auto* set = std::get_if<SetType>(&it->second);
    if (set == nullptr) {
        throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
    }

    std::vector<std::string_view> result;
    result.reserve(set->size());
    for (const auto& member : *set) {
        result.push_back(member);
    }
    std::sort(result.begin(), result.end());
    return result;
}

size_t DataBase::SetCardinality(std::string_view key) const {
    auto it = storage_.find(key);

    if (it == storage_.end() || IsExpired(key)) {
        return 0;
    }

    const auto* set = std::get_if<SetType>(&it->second);
    if (set == nullptr) {
        throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
    }

    return set->size();
}

std::vector<std::string> DataBase::SetUnion(const std::vector<std::string_view>& keys) const {
    return SetUnion(std::span<const std::string_view>(keys.data(), keys.size()));
}

std::vector<std::string> DataBase::SetUnion(std::span<const std::string_view> keys) const {
    auto views = SetUnionViews(keys);
    std::vector<std::string> values;
    values.reserve(views.size());
    for (std::string_view value : views) {
        values.emplace_back(value);
    }
    return values;
}

std::vector<std::string_view> DataBase::SetUnionViews(std::span<const std::string_view> keys) const {
    if (keys.size() == 1) {
        return SetMemberViews(keys[0]);
    }

    std::vector<const SetType*> sets;
    sets.reserve(keys.size());
    size_t total_size = 0;

    for (std::string_view key : keys) {
        auto it = storage_.find(key);
        if (it == storage_.end() || IsExpired(key)) {
            continue;
        }

        const auto* set = std::get_if<SetType>(&it->second);
        if (set == nullptr) {
            throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
        }
        sets.push_back(set);
        total_size += set->size();
    }

    std::unordered_set<std::string_view, StringHash, StringEqual> result;
    result.max_load_factor(0.7f);
    result.reserve(total_size);
    std::vector<std::string_view> values;
    values.reserve(total_size);

    for (const SetType* set : sets) {
        for (const auto& member : *set) {
            if (result.emplace(member).second) {
                values.push_back(member);
            }
        }
    }

    std::sort(values.begin(), values.end());
    return values;
}

std::vector<std::string> DataBase::SetIntersection(const std::vector<std::string_view>& keys) const {
    return SetIntersection(std::span<const std::string_view>(keys.data(), keys.size()));
}

std::vector<std::string> DataBase::SetIntersection(std::span<const std::string_view> keys) const {
    auto views = SetIntersectionViews(keys);
    std::vector<std::string> values;
    values.reserve(views.size());
    for (std::string_view value : views) {
        values.emplace_back(value);
    }
    return values;
}

std::vector<std::string_view> DataBase::SetIntersectionViews(std::span<const std::string_view> keys) const {
    if (keys.empty()) {
        return {};
    }

    if (keys.size() == 1) {
        return SetMemberViews(keys[0]);
    }

    std::vector<const SetType*> sets;
    sets.reserve(keys.size());

    for (std::string_view key : keys) {
        auto it = storage_.find(key);
        if (it == storage_.end() || IsExpired(key)) {
            return {};
        }

        const auto* set = std::get_if<SetType>(&it->second);
        if (set == nullptr) {
            throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
        }
        sets.push_back(set);
    }

    std::sort(sets.begin(), sets.end(), [](const SetType* left, const SetType* right) {
        return left->size() < right->size();
    });

    const SetType* smallest = sets.front();
    std::vector<std::string_view> values;
    values.reserve(smallest->size());

    for (const auto& member : *smallest) {
        bool exists = true;
        for (size_t i = 1; i < sets.size(); ++i) {
            if (!sets[i]->contains(member)) {
                exists = false;
                break;
            }
        }
        if (exists) {
            values.push_back(member);
        }
    }

    std::sort(values.begin(), values.end());
    return values;
}

std::vector<std::string> DataBase::SetDifference(const std::vector<std::string_view>& keys) const {
    return SetDifference(std::span<const std::string_view>(keys.data(), keys.size()));
}

std::vector<std::string> DataBase::SetDifference(std::span<const std::string_view> keys) const {
    auto views = SetDifferenceViews(keys);
    std::vector<std::string> values;
    values.reserve(views.size());
    for (std::string_view value : views) {
        values.emplace_back(value);
    }
    return values;
}

std::vector<std::string_view> DataBase::SetDifferenceViews(std::span<const std::string_view> keys) const {
    if (keys.empty()) {
        return {};
    }

    if (keys.size() == 1) {
        return SetMemberViews(keys[0]);
    }

    auto first_it = storage_.find(keys[0]);
    if (first_it == storage_.end() || IsExpired(keys[0])) {
        return {};
    }

    const auto* first_set = std::get_if<SetType>(&first_it->second);
    if (first_set == nullptr) {
        throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
    }

    std::vector<const SetType*> other_sets;
    other_sets.reserve(keys.size() - 1);
    for (size_t i = 1; i < keys.size(); ++i) {
        auto it = storage_.find(keys[i]);
        if (it == storage_.end() || IsExpired(keys[i])) {
            continue;
        }

        const auto* set = std::get_if<SetType>(&it->second);
        if (set == nullptr) {
            throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
        }
        other_sets.push_back(set);
    }

    std::sort(other_sets.begin(), other_sets.end(), [](const SetType* left, const SetType* right) {
        return left->size() > right->size();
    });

    std::vector<std::string_view> values;
    values.reserve(first_set->size());
    for (const auto& member : *first_set) {
        bool found = false;
        for (const SetType* set : other_sets) {
            if (set->contains(member)) {
                found = true;
                break;
            }
        }
        if (!found) {
            values.push_back(member);
        }
    }

    std::sort(values.begin(), values.end());
    return values;
}

int DataBase::SetMove(std::string_view source, std::string_view destination, std::string_view member) {
    ExpireIfNeeded(source);
    if (source != destination) {
        ExpireIfNeeded(destination);
    }

    auto source_it = storage_.find(source);
    if (source_it == storage_.end()) {
        return 0;
    }

    auto* source_set = std::get_if<SetType>(&source_it->second);
    if (source_set == nullptr) {
        throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
    }

    auto member_it = source_set->find(member);
    if (member_it == source_set->end()) {
        return 0;
    }

    if (source == destination) {
        return 1;
    }

    auto destination_it = storage_.find(destination);
    SetType* destination_set = nullptr;
    bool destination_exists = destination_it != storage_.end();
    if (destination_exists) {
        destination_set = std::get_if<SetType>(&destination_it->second);
        if (destination_set == nullptr) {
            throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
        }
    }

    if (maxmemory_ == 0) {
        std::string moved_member(*member_it);
        source_set->erase(member_it);

        if (source_set->empty()) {
            storage_.erase(source_it);
            EraseExpire(source);
        }

        if (destination_set == nullptr) {
            SetType new_set;
            new_set.max_load_factor(0.7f);
            new_set.reserve(1);
            new_set.emplace(std::move(moved_member));
            storage_.emplace(std::string(destination), std::move(new_set));
            EraseExpire(destination);
        } else {
            const size_t expected_size = destination_set->size() + 1;
            if (expected_size > static_cast<size_t>(destination_set->bucket_count() * destination_set->max_load_factor())) {
                destination_set->reserve(expected_size * 2);
            }
            destination_set->emplace(std::move(moved_member));
        }

        return 1;
    }

    const size_t source_before = KeyMemoryOrZero(source);
    const size_t destination_before = KeyMemoryOrZero(destination);
    const size_t moved_payload = member_it->size();
    std::string moved_member(*member_it);

    bool source_had_expire = false;
    clock::time_point source_expire{};
    if (auto expire_it = expires_.find(source); expire_it != expires_.end()) {
        source_had_expire = true;
        source_expire = expire_it->second;
    }

    const size_t destination_old_bucket_count = destination_set == nullptr ? 0 : destination_set->bucket_count();
    const bool destination_already_had_member = destination_set != nullptr && destination_set->contains(moved_member);

    source_set->erase(member_it);
    SubtractTrackedPayload(source, moved_payload);

    bool source_erased = false;
    if (source_set->empty()) {
        storage_.erase(source_it);
        EraseExpire(source);
        source_erased = true;
    }

    bool destination_created = false;
    bool destination_added = false;
    if (destination_set == nullptr) {
        SetType new_set;
        new_set.max_load_factor(0.7f);
        new_set.reserve(1);
        new_set.emplace(moved_member);
        storage_.emplace(std::string(destination), std::move(new_set));
        EraseExpire(destination);
        SetTrackedPayload(destination, moved_payload);
        destination_created = true;
        destination_added = true;
    } 
    
    else if (!destination_already_had_member) {
        const size_t expected_size = destination_set->size() + 1;
        if (maxmemory_ == 0 && expected_size > static_cast<size_t>(destination_set->bucket_count() * destination_set->max_load_factor())) {
            destination_set->reserve(expected_size * 2);
        }
        destination_set->emplace(moved_member);
        AddTrackedPayload(destination, moved_payload);
        destination_added = true;
    }

    RefreshKeyMemory(source, source_before);
    RefreshKeyMemory(destination, destination_before);

    if (maxmemory_ != 0 && used_memory_ > maxmemory_) {
        const size_t source_current = KeyMemoryOrZero(source);
        const size_t destination_current = KeyMemoryOrZero(destination);

        if (destination_created) {
            storage_.erase(std::string(destination));
            EraseExpire(destination);
        } 
        
        else if (destination_added) {
            auto rollback_destination = storage_.find(destination);
            if (rollback_destination != storage_.end()) {
                auto* rollback_set = std::get_if<SetType>(&rollback_destination->second);
                if (rollback_set != nullptr) {
                    rollback_set->erase(moved_member);
                    if (rollback_set->bucket_count() != destination_old_bucket_count) {
                        rollback_set->rehash(destination_old_bucket_count);
                    }
                }
            }
            SubtractTrackedPayload(destination, moved_payload);
        }

        if (source_erased) {
            SetType restored_source;
            restored_source.max_load_factor(0.7f);
            restored_source.reserve(1);
            restored_source.emplace(moved_member);
            storage_.emplace(std::string(source), std::move(restored_source));
            SetTrackedPayload(source, moved_payload);
        } 
        
        else {
            auto rollback_source = storage_.find(source);
            if (rollback_source != storage_.end()) {
                auto* rollback_set = std::get_if<SetType>(&rollback_source->second);
                if (rollback_set != nullptr && rollback_set->emplace(moved_member).second) {
                    AddTrackedPayload(source, moved_payload);
                }
            }
        }
        
        if (source_had_expire) {
            expires_[std::string(source)] = source_expire;
            has_expires_ = true;
        }

        RefreshKeyMemory(destination, destination_current);
        RefreshKeyMemory(source, source_current);
        ThrowOOM();
    }

    return 1;
}
