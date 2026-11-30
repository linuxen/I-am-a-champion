#include "database.h"

#include <chrono>
#include <cstdint>
#include <cstddef>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace {

[[noreturn]] void ThrowOOM() {
    throw std::runtime_error("(error) OOM command not allowed when used memory > 'maxmemory'");
}

} // namespace

std::string DataBase::Set(std::string_view key, std::string_view value) {
    ExpireIfNeeded(key);

    if (maxmemory_ == 0) {
        auto it = storage_.find(key);
        if (it != storage_.end()) {
            it->second = std::string(value);
        } else {
            storage_.emplace(std::string(key), std::string(value));
        }
        EraseExpire(key);
        return "OK";
    }

    const size_t before = KeyMemoryOrZero(key);
    auto it = storage_.find(key);

    bool had_value = false;
    Value old_value;
    bool had_expire = false;
    clock::time_point old_expire{};

    if (it != storage_.end()) {
        if (maxmemory_ != 0) {
            had_value = true;
            old_value = std::move(it->second);
            if (auto expire_it = expires_.find(key); expire_it != expires_.end()) {
                had_expire = true;
                old_expire = expire_it->second;
            }
        }
        it->second = std::string(value);
    } 
    
    else {
        it = storage_.emplace(std::string(key), std::string(value)).first;
    }

    EraseExpire(key);
    SetTrackedPayload(key, value.size());
    RefreshKeyMemory(key, before);

    if (maxmemory_ != 0 && used_memory_ > maxmemory_) {
        const size_t current = KeyMemoryOrZero(key);
        if (had_value) {
            storage_.find(key)->second = std::move(old_value);
            if (had_expire) {
                expires_[std::string(key)] = old_expire;
                has_expires_ = true;
            }
            
            if (auto payload_it = key_payload_.find(key); payload_it != key_payload_.end()) {
                key_payload_.erase(payload_it);
            }
            SetTrackedPayload(key, EstimateValuePayload(storage_.find(key)->second));
            RefreshKeyMemory(key, current);
        } 
        
        else {
            storage_.erase(it);
            EraseExpire(key);
            RefreshKeyMemory(key, current);
        }
        ThrowOOM();
    }

    return "OK";
}

const std::string* DataBase::GetPtr(std::string_view key) const {
    auto it = storage_.find(key);

    if (it == storage_.end() || IsExpired(key)) {
        return nullptr;
    }

    const auto* value = std::get_if<std::string>(&it->second);
    if (value == nullptr) {
        throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
    }

    return value;
}

std::optional<std::string> DataBase::Get(std::string_view key) const {
    const std::string* value = GetPtr(key);
    if (value == nullptr) {
        return std::nullopt;
    }
    return *value;
}

size_t DataBase::Append(std::string_view key, std::string_view value) {
    ExpireIfNeeded(key);

    if (maxmemory_ == 0) {
        auto it = storage_.find(key);
        if (it == storage_.end()) {
            storage_.emplace(std::string(key), std::string(value));
            EraseExpire(key);
            return value.size();
        }

        auto* current_value = std::get_if<std::string>(&it->second);
        if (current_value == nullptr) {
            throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
        }

        current_value->append(value);
        return current_value->size();
    }

    const size_t before = KeyMemoryOrZero(key);
    auto it = storage_.find(key);

    if (it == storage_.end()) {
        auto inserted = storage_.emplace(std::string(key), std::string(value));
        EraseExpire(key);
        SetTrackedPayload(key, value.size());
        RefreshKeyMemory(key, before);

        if (maxmemory_ != 0 && used_memory_ > maxmemory_) {
            const size_t current = KeyMemoryOrZero(key);
            storage_.erase(inserted.first);
            EraseExpire(key);
            RefreshKeyMemory(key, current);
            ThrowOOM();
        }
        return value.size();
    }

    auto* current_value = std::get_if<std::string>(&it->second);
    if (current_value == nullptr) {
        throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
    }

    const size_t old_size = current_value->size();
    current_value->append(value);
    AddTrackedPayload(key, value.size());
    RefreshKeyMemory(key, before);

    if (maxmemory_ != 0 && used_memory_ > maxmemory_) {
        const size_t current = KeyMemoryOrZero(key);
        current_value->resize(old_size);
        SubtractTrackedPayload(key, value.size());
        RefreshKeyMemory(key, current);
        ThrowOOM();
    }

    return current_value->size();
}

size_t DataBase::StringLength(std::string_view key) const {
    auto it = storage_.find(key);

    if (it == storage_.end() || IsExpired(key)) {
        return 0;
    }

    const auto* value = std::get_if<std::string>(&it->second);
    if (value == nullptr) {
        throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
    }

    return value->size();
}

bool DataBase::IsExpired(std::string_view key) const {
    if (!has_expires_) {
        return false;
    }

    auto it = expires_.find(key);
    if (it == expires_.end()) {
        return false;
    }

    return clock::now() >= it->second;
}

bool DataBase::KeyExists(std::string_view key) const {
    auto it = storage_.find(key);
    return it != storage_.end() && !IsExpired(key);
}

int DataBase::Expire(std::string_view key, int seconds) {
    ExpireIfNeeded(key);
    auto it = storage_.find(key);
    if (it == storage_.end()) {
        return 0;
    }

    if (seconds <= 0) {
        if (maxmemory_ == 0) {
            storage_.erase(it);
            EraseExpire(key);
            return 1;
        }

        const size_t before = KeyMemoryOrZero(key);
        storage_.erase(it);
        EraseExpire(key);
        RefreshKeyMemory(key, before);
        return 1;
    }

    expires_[std::string(key)] = clock::now() + std::chrono::seconds(seconds);
    has_expires_ = true;
    return 1;
}

int64_t DataBase::Ttl(std::string_view key) const {
    if (!KeyExists(key)) {
        return -2;
    }

    auto it = expires_.find(key);
    if (it == expires_.end()) {
        return -1;
    }

    auto remaining = it->second - clock::now();
    if (remaining <= clock::duration::zero()) {
        return -2;
    }

    const auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(remaining).count();
    return (milliseconds + 999) / 1000;
}
