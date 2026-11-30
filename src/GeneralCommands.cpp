#include "database.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

DataBase::DataBase() {
    storage_.max_load_factor(0.7f);
    storage_.reserve(1 << 12);
    expires_.max_load_factor(0.7f);
    expires_.reserve(1 << 8);
    key_memory_.max_load_factor(0.7f);
    key_payload_.max_load_factor(0.7f);
}

void DataBase::ReserveKeys(size_t expected_keys) {
    if (expected_keys <= storage_.bucket_count() * storage_.max_load_factor()) {
        return;
    }

    storage_.reserve(expected_keys);
    expires_.reserve(expected_keys / 8 + 16);

    if (maxmemory_ != 0) {
        key_memory_.reserve(expected_keys);
        key_payload_.reserve(expected_keys);
    }
}

int DataBase::Del(const std::vector<std::string_view>& keys) {
    return Del(std::span<const std::string_view>(keys.data(), keys.size()));
}

int DataBase::Del(std::span<const std::string_view> keys) {
    int count = 0;

    if (maxmemory_ == 0) {
        for (std::string_view key : keys) {
            if (ExpireIfNeeded(key)) {
                continue;
            }

            auto it = storage_.find(key);
            if (it == storage_.end()) {
                continue;
            }

            storage_.erase(it);
            EraseExpire(key);
            ++count;
        }

        return count;
    }

    for (std::string_view key : keys) {
        if (ExpireIfNeeded(key)) {
            continue;
        }

        auto it = storage_.find(key);
        if (it == storage_.end()) {
            continue;
        }

        ++count;
        const size_t before = KeyMemoryOrZero(key);
        storage_.erase(it);
        EraseExpire(key);
        RefreshKeyMemory(key, before);
    }

    return count;
}

int DataBase::Exists(const std::vector<std::string_view>& keys) const {
    return Exists(std::span<const std::string_view>(keys.data(), keys.size()));
}

int DataBase::Exists(std::span<const std::string_view> keys) const {
    int count = 0;

    for (std::string_view key : keys) {
        auto it = storage_.find(key);
        if (it != storage_.end() && !IsExpired(key)) {
            ++count;
        }
    }

    return count;
}

int DataBase::DbSize() const {
    if (!has_expires_) {
        return static_cast<int>(storage_.size());
    }

    int count = 0;
    for (const auto& [key, value] : storage_) {
        (void)value;
        if (!IsExpired(key)) {
            ++count;
        }
    }

    return count;
}

void DataBase::FlushDb() {
    storage_.clear();
    expires_.clear();
    key_memory_.clear();
    key_payload_.clear();
    has_expires_ = false;
    used_memory_ = 0;
}

void DataBase::EraseExpire(std::string_view key) {
    if (!has_expires_) {
        return;
    }

    if (auto expire_it = expires_.find(key); expire_it != expires_.end()) {
        expires_.erase(expire_it);
        has_expires_ = !expires_.empty();
    }
}

bool DataBase::ExpireIfNeeded(std::string_view key) {
    if (!has_expires_) {
        return false;
    }

    auto expire_it = expires_.find(key);
    if (expire_it == expires_.end() || clock::now() < expire_it->second) {
        return false;
    }

    const size_t before = KeyMemoryOrZero(key);

    if (maxmemory_ != 0) {
        if (auto memory_it = key_memory_.find(key); memory_it != key_memory_.end()) {
            key_memory_.erase(memory_it);
        }
        if (auto payload_it = key_payload_.find(key); payload_it != key_payload_.end()) {
            key_payload_.erase(payload_it);
        }
        if (used_memory_ >= before) {
            used_memory_ -= before;
        } else {
            used_memory_ = 0;
        }
    }

    if (auto storage_it = storage_.find(key); storage_it != storage_.end()) {
        storage_.erase(storage_it);
    }
    expires_.erase(expire_it);
    has_expires_ = !expires_.empty();

    return true;
}

std::string DataBase::Type(std::string_view key) const {
    auto it = storage_.find(key);

    if (it == storage_.end() || IsExpired(key)) {
        return "none";
    }

    const Value& value = it->second;

    if (std::holds_alternative<std::string>(value)) {
        return "string";
    }
    if (std::holds_alternative<List>(value)) {
        return "list";
    }
    if (std::holds_alternative<SetType>(value)) {
        return "set";
    }
    if (std::holds_alternative<Geo>(value)) {
        return "zset";
    }

    return "none";
}

bool DataBase::MatchPattern(std::string_view pattern, std::string_view text) const {
    const auto class_matches = [](std::string_view pattern, size_t& position, char value) -> std::optional<bool> {
        size_t cursor = position + 1;
        bool negated = false;
        if (cursor < pattern.size() && (pattern[cursor] == '^' || pattern[cursor] == '!')) {
            negated = true;
            ++cursor;
        }

        bool matched = false;
        bool valid = false;

        while (cursor < pattern.size() && pattern[cursor] != ']') {
            char left = pattern[cursor];
            if (left == '\\' && cursor + 1 < pattern.size() && pattern[cursor + 1] != ']') {
                left = pattern[++cursor];
            }

            if (cursor + 2 < pattern.size() && pattern[cursor + 1] == '-' && pattern[cursor + 2] != ']') {
                char right = pattern[cursor + 2];
                cursor += 2;
                if (right == '\\' && cursor + 1 < pattern.size() && pattern[cursor + 1] != ']') {
                    right = pattern[++cursor];
                }

                if (left <= right) {
                    matched = matched || (value >= left && value <= right);
                } else {
                    matched = matched || (value >= right && value <= left);
                }
                valid = true;
            } else {
                matched = matched || (value == left);
                valid = true;
            }

            ++cursor;
        }

        if (cursor >= pattern.size() || pattern[cursor] != ']' || !valid) {
            return std::nullopt;
        }

        position = cursor;
        return negated ? !matched : matched;
    };

    const auto match_from = [&](auto&& self, size_t pattern_pos, size_t text_pos) -> bool {
        while (pattern_pos < pattern.size()) {
            const char token = pattern[pattern_pos];

            if (token == '*') {
                while (pattern_pos + 1 < pattern.size() && pattern[pattern_pos + 1] == '*') {
                    ++pattern_pos;
                }

                if (pattern_pos + 1 == pattern.size()) {
                    return true;
                }

                for (size_t candidate = text_pos; candidate <= text.size(); ++candidate) {
                    if (self(self, pattern_pos + 1, candidate)) {
                        return true;
                    }
                }
                return false;
            }

            if (text_pos >= text.size()) {
                return false;
            }

            if (token == '?') {
                ++pattern_pos;
                ++text_pos;
                continue;
            }

            if (token == '\\') {
                ++pattern_pos;
                const char literal = pattern_pos < pattern.size() ? pattern[pattern_pos] : '\\';
                if (text[text_pos] != literal) {
                    return false;
                }
                ++pattern_pos;
                ++text_pos;
                continue;
            }

            if (token == '[') {
                size_t class_position = pattern_pos;
                std::optional<bool> matched = class_matches(pattern, class_position, text[text_pos]);
                if (matched.has_value()) {
                    if (!*matched) {
                        return false;
                    }
                    pattern_pos = class_position + 1;
                    ++text_pos;
                    continue;
                }
            }

            if (token != text[text_pos]) {
                return false;
            }

            ++pattern_pos;
            ++text_pos;
        }

        return text_pos == text.size();
    };

    return match_from(match_from, 0, 0);
}

std::vector<std::string> DataBase::Keys(std::string_view pattern) const {
    std::vector<std::string> result;
    result.reserve(storage_.size());
    const bool match_all = pattern == "*";

    for (const auto& [key, value] : storage_) {
        (void)value;
        if (!IsExpired(key) && (match_all || MatchPattern(pattern, key))) {
            result.push_back(key);
        }
    }

    std::sort(result.begin(), result.end());
    return result;
}

std::vector<std::string_view> DataBase::KeyViews(std::string_view pattern) const {
    std::vector<std::string_view> result;
    result.reserve(storage_.size());
    const bool match_all = pattern == "*";

    for (const auto& [key, value] : storage_) {
        (void)value;
        if (!IsExpired(key) && (match_all || MatchPattern(pattern, key))) {
            result.push_back(key);
        }
    }

    std::sort(result.begin(), result.end());
    return result;
}

size_t DataBase::EstimateKeyMemory(const std::string& key, const Value& value) const {
    return sizeof(std::string) + key.capacity() + sizeof(Value) + EstimateValueMemory(value) + 64;
}

size_t DataBase::EstimateValueMemory(const Value& value) const {
    return std::visit([](const auto& data) -> size_t {
        using T = std::decay_t<decltype(data)>;

        if constexpr (std::is_same_v<T, std::string>) {
            return sizeof(std::string) + data.capacity();
        } 

        else if constexpr (std::is_same_v<T, List>) {
            size_t total = sizeof(List);
            for (const auto& item : data) {
                total += sizeof(std::string) + item.capacity() + 32;
            }
            return total;
        } 

        else if constexpr (std::is_same_v<T, SetType>) {
            size_t total = sizeof(SetType) + data.bucket_count() * sizeof(void*);
            for (const auto& item : data) {
                total += sizeof(std::string) + item.capacity() + 32;
            }
            return total;
        } 
        
        else if constexpr (std::is_same_v<T, Geo>) {
            size_t total = sizeof(Geo);
            total += data.index.bucket_count() * sizeof(void*);
            total += data.cells.bucket_count() * sizeof(void*);
            total += data.records.capacity() * sizeof(GeoRecord);
            for (const auto& record : data.records) {
                total += record.member.capacity();
            }
            for (const auto& [cell, bucket] : data.cells) {
                (void)cell;
                total += sizeof(std::vector<size_t>) + bucket.capacity() * sizeof(size_t) + 32;
            }
            total += data.index.size() * (sizeof(std::string) + sizeof(size_t) + 40);
            return total;
        } 
        
        else {return 0;}
    }, value);
}

size_t DataBase::EstimateValuePayload(const Value& value) const {
    return std::visit([](const auto& data) -> size_t {
        using T = std::decay_t<decltype(data)>;

        if constexpr (std::is_same_v<T, std::string>) {
            return data.size();
        } 
        
        else if constexpr (std::is_same_v<T, List>) {
            size_t total = 0;
            for (const auto& item : data) {
                total += item.size();
            }
            return total;
        } 
        
        else if constexpr (std::is_same_v<T, SetType>) {
            size_t total = 0;
            for (const auto& item : data) {
                total += item.size();
            }
            return total;
        } 
        
        else if constexpr (std::is_same_v<T, Geo>) {
            size_t total = 0;
            for (const auto& record : data.records) {
                total += record.member.size();
            }
            return total;
        } 
        
        else {
            return 0;
        }
    }, value);
}

size_t DataBase::FastEstimateKeyMemory(const std::string& key, const Value& value) {
    auto payload_for_key = [&]() -> size_t {
        auto it = key_payload_.find(key);
        if (it != key_payload_.end()) {
            return it->second;
        }

        const size_t payload = EstimateValuePayload(value);
        key_payload_[key] = payload;
        return payload;
    };

    const size_t base = sizeof(std::string) + key.size() + sizeof(Value) + 64;

    return base + std::visit([&](const auto& data) -> size_t {
        using T = std::decay_t<decltype(data)>;

        if constexpr (std::is_same_v<T, std::string>) {
            return sizeof(std::string) + data.size();
        } 
        
        else if constexpr (std::is_same_v<T, List>) {
            return sizeof(List) + data.size() * (sizeof(std::string) + 32) + payload_for_key();
        } 
        
        else if constexpr (std::is_same_v<T, SetType>) {
            return sizeof(SetType) + data.bucket_count() * sizeof(void*) + data.size() * (sizeof(std::string) + 32) + payload_for_key();
        } 
        
        else if constexpr (std::is_same_v<T, Geo>) {
            size_t cells_vectors = 0;
            size_t cell_items = 0;
            for (const auto& [cell, bucket] : data.cells) {
                (void)cell;
                cells_vectors += sizeof(std::vector<size_t>) + 32;
                cell_items += bucket.capacity() * sizeof(size_t);
            }
            return sizeof(Geo) + data.index.bucket_count() * sizeof(void*) + data.cells.bucket_count() * sizeof(void*) +
                   data.index.size() * (sizeof(std::string) + sizeof(size_t) + 40) +
                   data.records.capacity() * sizeof(GeoRecord) + cells_vectors + cell_items + payload_for_key();
        } 
        
        else {
            return 0;
        }
    }, value);
}

void DataBase::CheckMemoryLimit() const {
    if (maxmemory_ != 0 && used_memory_ > maxmemory_) {
        throw std::runtime_error("(error) OOM command not allowed when used memory > 'maxmemory'");
    }
}

std::optional<DataBase::KeySnapshot> DataBase::SnapshotIfLimited(std::string_view key) const {
    if (maxmemory_ == 0) {
        return std::nullopt;
    }

    KeySnapshot snapshot;
    snapshot.key = std::string(key);

    if (auto it = storage_.find(key); it != storage_.end()) {
        snapshot.had_value = true;
        snapshot.value = it->second;
    }

    if (auto expire_it = expires_.find(key); expire_it != expires_.end()) {
        snapshot.had_expire = true;
        snapshot.expire = expire_it->second;
    }

    return snapshot;
}

void DataBase::RestoreSnapshot(const KeySnapshot& snapshot) {
    if (maxmemory_ == 0) {
        return;
    }

    const size_t current = KeyMemoryOrZero(snapshot.key);
    if (used_memory_ >= current) {
        used_memory_ -= current;
    } 
    
    else {
        used_memory_ = 0;
    }

    key_memory_.erase(snapshot.key);
    key_payload_.erase(snapshot.key);

    if (snapshot.had_value) {
        storage_[snapshot.key] = snapshot.value;
    } 
    
    else {
        storage_.erase(snapshot.key);
    }

    if (snapshot.had_expire) {
        expires_[snapshot.key] = snapshot.expire;
        has_expires_ = true;
    } 
    
    else {
        EraseExpire(snapshot.key);
    }

    auto it = storage_.find(snapshot.key);
    if (it != storage_.end() && !IsExpired(snapshot.key)) {
        key_payload_[it->first] = EstimateValuePayload(it->second);
        const size_t restored = FastEstimateKeyMemory(it->first, it->second);
        key_memory_[it->first] = restored;
        used_memory_ += restored;
    }
}

void DataBase::CheckMemoryLimitOrRollback(const std::optional<KeySnapshot>& snapshot) {
    if (maxmemory_ == 0 || used_memory_ <= maxmemory_) {
        return;
    }

    if (snapshot.has_value()) {
        RestoreSnapshot(*snapshot);
    }

    throw std::runtime_error("(error) OOM command not allowed when used memory > 'maxmemory'");
}

void DataBase::CheckMemoryLimitOrRollback(const std::optional<KeySnapshot>& first, const std::optional<KeySnapshot>& second) {
    if (maxmemory_ == 0 || used_memory_ <= maxmemory_) {
        return;
    }

    if (second.has_value()) {
        RestoreSnapshot(*second);
    }

    if (first.has_value()) {
        RestoreSnapshot(*first);
    }

    throw std::runtime_error("(error) OOM command not allowed when used memory > 'maxmemory'");
}

void DataBase::ConfigSetMaxMemory(size_t bytes) {
    maxmemory_ = bytes;

    if (maxmemory_ == 0) {
        used_memory_ = 0;
        key_memory_.clear();
        key_payload_.clear();
        return;
    }

    used_memory_ = 0;
    key_memory_.clear();
    key_payload_.clear();
    key_memory_.reserve(storage_.size());
    key_payload_.reserve(storage_.size());

    for (const auto& [key, value] : storage_) {
        if (!IsExpired(key)) {
            key_payload_[key] = EstimateValuePayload(value);
            const size_t memory = FastEstimateKeyMemory(key, value);
            key_memory_[key] = memory;
            used_memory_ += memory;
        }
    }
}

size_t DataBase::ConfigGetMaxMemory() const {
    return maxmemory_;
}

std::optional<size_t> DataBase::MemoryUsage(std::string_view key) const {
    auto it = storage_.find(key);

    if (it == storage_.end() || IsExpired(key)) {
        return std::nullopt;
    }

    return EstimateKeyMemory(it->first, it->second);
}

size_t DataBase::KeyMemoryOrZero(std::string_view key) const {
    if (maxmemory_ == 0) {
        return 0;
    }

    auto it = key_memory_.find(key);
    return it == key_memory_.end() ? 0 : it->second;
}

void DataBase::SetTrackedPayload(std::string_view key, size_t payload) {
    if (maxmemory_ != 0) {
        key_payload_[std::string(key)] = payload;
    }
}

void DataBase::AddTrackedPayload(std::string_view key, size_t delta) {
    if (maxmemory_ != 0 && delta != 0) {
        key_payload_[std::string(key)] += delta;
    }
}

void DataBase::SubtractTrackedPayload(std::string_view key, size_t delta) {
    if (maxmemory_ == 0 || delta == 0) {
        return;
    }

    auto it = key_payload_.find(key);
    if (it == key_payload_.end()) {
        return;
    }

    if (it->second > delta) {
        it->second -= delta;
    } 
    
    else {
        it->second = 0;
    }
}

void DataBase::EraseTrackedKey(std::string_view key) {
    if (maxmemory_ != 0) {
        if (auto memory_it = key_memory_.find(key); memory_it != key_memory_.end()) {
            key_memory_.erase(memory_it);
        }

        if (auto payload_it = key_payload_.find(key); payload_it != key_payload_.end()) {
            key_payload_.erase(payload_it);
        }
    }
}

void DataBase::RefreshKeyMemory(std::string_view key, size_t before) {
    if (maxmemory_ == 0) {
        return;
    }

    auto it = storage_.find(key);
    size_t after = 0;

    if (it == storage_.end() || IsExpired(key)) {
        if (auto memory_it = key_memory_.find(key); memory_it != key_memory_.end()) {
            key_memory_.erase(memory_it);
        }

        if (auto payload_it = key_payload_.find(key); payload_it != key_payload_.end()) {
            key_payload_.erase(payload_it);
        }
    } 
    
    else {
        after = FastEstimateKeyMemory(it->first, it->second);
        key_memory_[it->first] = after;
    }

    if (after >= before) {
        used_memory_ += after - before;
    } 
    
    else {
        used_memory_ -= before - after;
    }
}

size_t DataBase::UsedMemory() const {
    if (maxmemory_ != 0) {
        return used_memory_;
    }

    size_t total = 0;
    for (const auto& [key, value] : storage_) {
        if (!IsExpired(key)) {
            total += EstimateKeyMemory(key, value);
        }
    }
    return total;
}
