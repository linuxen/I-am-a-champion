#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

struct StringHash {
    using is_transparent = void;

    size_t operator()(std::string_view value) const noexcept {
        uint64_t hash = 1469598103934665603ull;
        for (unsigned char ch : value) {
            hash ^= ch;
            hash *= 1099511628211ull;
        }
        if constexpr (sizeof(size_t) >= sizeof(uint64_t)) {
            return static_cast<size_t>(hash);
        } else {
            return static_cast<size_t>(hash ^ (hash >> 32));
        }
    }

    size_t operator()(const std::string& value) const noexcept {
        return (*this)(std::string_view(value));
    }

    size_t operator()(const char* value) const noexcept {
        return (*this)(std::string_view(value));
    }
};

struct StringEqual {
    using is_transparent = void;

    bool operator()(std::string_view left, std::string_view right) const noexcept {
        return left == right;
    }
};

struct GeoPoint {
    double longitude = 0.0;
    double latitude = 0.0;
};

struct GeoEntry {
    double longitude = 0.0;
    double latitude = 0.0;
    std::string member_storage;
    std::string_view member;

    GeoEntry() = default;

    GeoEntry(double longitude_value, double latitude_value, std::string_view member_value)
        : longitude(longitude_value), latitude(latitude_value), member(member_value) {}

    GeoEntry(double longitude_value, double latitude_value, const char* member_value)
        : longitude(longitude_value), latitude(latitude_value), member(member_value) {}

    GeoEntry(double longitude_value, double latitude_value, std::string&& member_value)
        : longitude(longitude_value), latitude(latitude_value), member_storage(std::move(member_value)), member(member_storage) {}

    GeoEntry(const GeoEntry& other)
        : longitude(other.longitude), latitude(other.latitude), member_storage(other.member_storage) {
        member = other.MemberUsesStorage() ? std::string_view(member_storage) : other.member;
    }

    GeoEntry(GeoEntry&& other) noexcept
        : longitude(other.longitude), latitude(other.latitude) {
        const bool owns_member = other.MemberUsesStorage();
        member_storage = std::move(other.member_storage);
        member = owns_member ? std::string_view(member_storage) : other.member;
    }

    GeoEntry& operator=(const GeoEntry& other) {
        if (this == &other) {
            return *this;
        }
        longitude = other.longitude;
        latitude = other.latitude;
        member_storage = other.member_storage;
        member = other.MemberUsesStorage() ? std::string_view(member_storage) : other.member;
        return *this;
    }

    GeoEntry& operator=(GeoEntry&& other) noexcept {
        if (this == &other) {
            return *this;
        }
        const bool owns_member = other.MemberUsesStorage();
        longitude = other.longitude;
        latitude = other.latitude;
        member_storage = std::move(other.member_storage);
        member = owns_member ? std::string_view(member_storage) : other.member;
        return *this;
    }

private:
    bool MemberUsesStorage() const noexcept {
        return member.data() == member_storage.data() && member.size() == member_storage.size();
    }
};

struct GeoSearchMatch {
    std::string_view member;
    GeoPoint point;
    double distance_km = 0.0;
};

struct GeoRecord {
    GeoPoint point;
    std::string member;
    int64_t cell = 0;
    size_t cell_pos = 0;
};

struct GeoIndex {
    std::unordered_map<std::string, size_t, StringHash, StringEqual> index;
    std::vector<GeoRecord> records;
    std::unordered_map<int64_t, std::vector<size_t>> cells;

    void Reserve(size_t expected_size) {
        index.reserve(expected_size);
        records.reserve(expected_size);
        cells.reserve(expected_size / 4 + 8);
    }

    size_t Size() const noexcept {
        return index.size();
    }

    bool Empty() const noexcept {
        return index.empty();
    }
};

using List = std::deque<std::string>;
using SetType = std::unordered_set<std::string, StringHash, StringEqual>;
using Geo = GeoIndex;
using Value = std::variant<std::string, List, SetType, Geo>;

class DataBase {
private:
    std::unordered_map<std::string, Value, StringHash, StringEqual> storage_;
    std::unordered_map<std::string, size_t, StringHash, StringEqual> key_memory_;
    std::unordered_map<std::string, size_t, StringHash, StringEqual> key_payload_;

    using clock = std::chrono::steady_clock;
    std::unordered_map<std::string, clock::time_point, StringHash, StringEqual> expires_;
    bool has_expires_ = false;

    size_t maxmemory_ = 0;
    size_t used_memory_ = 0;

    struct KeySnapshot {
        std::string key;
        bool had_value = false;
        Value value;
        bool had_expire = false;
        clock::time_point expire{};
    };

    bool IsExpired(std::string_view key) const;
    bool ExpireIfNeeded(std::string_view key);
    void EraseExpire(std::string_view key);
    bool KeyExists(std::string_view key) const;
    bool MatchPattern(std::string_view pattern, std::string_view text) const;

    size_t EstimateValueMemory(const Value& value) const;
    size_t EstimateKeyMemory(const std::string& key, const Value& value) const;
    size_t EstimateValuePayload(const Value& value) const;
    size_t FastEstimateKeyMemory(const std::string& key, const Value& value);
    size_t KeyMemoryOrZero(std::string_view key) const;
    void SetTrackedPayload(std::string_view key, size_t payload);
    void AddTrackedPayload(std::string_view key, size_t delta);
    void SubtractTrackedPayload(std::string_view key, size_t delta);
    void EraseTrackedKey(std::string_view key);
    void RefreshKeyMemory(std::string_view key, size_t before);
    void CheckMemoryLimit() const;
    std::optional<KeySnapshot> SnapshotIfLimited(std::string_view key) const;
    void RestoreSnapshot(const KeySnapshot& snapshot);
    void CheckMemoryLimitOrRollback(const std::optional<KeySnapshot>& snapshot);
    void CheckMemoryLimitOrRollback(const std::optional<KeySnapshot>& first, const std::optional<KeySnapshot>& second);

    std::vector<GeoSearchMatch> GeoSearchMatches(std::string_view key, double longitude, double latitude, double radius, std::string_view unit, bool sort_results,  bool descending, std::optional<size_t> count) const;
public:
    DataBase();
    void ReserveKeys(size_t expected_keys);

    std::string Set(std::string_view key, std::string_view value);
    std::optional<std::string> Get(std::string_view key) const;
    const std::string* GetPtr(std::string_view key) const;
    size_t StringLength(std::string_view key) const;
    size_t Append(std::string_view key, std::string_view value);
    int Expire(std::string_view key, int seconds);
    int64_t Ttl(std::string_view key) const;

    size_t PushFront(std::string_view key, std::string_view value);
    size_t PushBack(std::string_view key, std::string_view value);
    size_t PushFrontMany(std::string_view key, std::span<const std::string_view> values);
    size_t PushBackMany(std::string_view key, std::span<const std::string_view> values);
    size_t ListLength(std::string_view key) const;
    const List* ListPtr(std::string_view key) const;
    std::optional<std::string> PopFront(std::string_view key);
    std::optional<std::string> PopBack(std::string_view key);
    std::vector<std::string> ListRange(std::string_view key, int start, int stop) const;
    std::optional<std::string> ListIndex(std::string_view key, int index) const;
    const std::string* ListIndexPtr(std::string_view key, int index) const;
    std::string ListSet(std::string_view key, int index, std::string_view value);
    int ListInsert(std::string_view key, bool before, std::string_view pivot, std::string_view value);
    std::vector<std::string> PopFrontCount(std::string_view key, size_t count);
    std::vector<std::string> PopBackCount(std::string_view key, size_t count);

    int SetAdd(std::string_view key, const std::vector<std::string_view>& members);
    int SetAdd(std::string_view key, std::span<const std::string_view> members);
    int SetRemove(std::string_view key, const std::vector<std::string_view>& members);
    int SetRemove(std::string_view key, std::span<const std::string_view> members);
    int SetIsMember(std::string_view key, std::string_view member) const;
    std::vector<std::string> SetMembers(std::string_view key) const;
    std::vector<std::string_view> SetMemberViews(std::string_view key) const;
    size_t SetCardinality(std::string_view key) const;
    std::vector<std::string> SetUnion(const std::vector<std::string_view>& keys) const;
    std::vector<std::string> SetUnion(std::span<const std::string_view> keys) const;
    std::vector<std::string_view> SetUnionViews(std::span<const std::string_view> keys) const;
    std::vector<std::string> SetIntersection(const std::vector<std::string_view>& keys) const;
    std::vector<std::string> SetIntersection(std::span<const std::string_view> keys) const;
    std::vector<std::string_view> SetIntersectionViews(std::span<const std::string_view> keys) const;
    std::vector<std::string> SetDifference(const std::vector<std::string_view>& keys) const;
    std::vector<std::string> SetDifference(std::span<const std::string_view> keys) const;
    std::vector<std::string_view> SetDifferenceViews(std::span<const std::string_view> keys) const;
    int SetMove(std::string_view source, std::string_view destination, std::string_view member);

    int GeoAdd(std::string_view key, const std::vector<GeoEntry>& entries);
    std::vector<std::optional<GeoPoint>> GeoPos(std::string_view key, const std::vector<std::string_view>& members) const;
    std::vector<std::optional<GeoPoint>> GeoPos(std::string_view key, std::span<const std::string_view> members) const;
    std::optional<double> GeoDist(std::string_view key, std::string_view member1, std::string_view member2, std::string_view unit) const;
    std::vector<std::string> GeoSearch(std::string_view key, double longitude, double latitude, double radius, std::string_view unit, bool sort_results, bool descending, std::optional<size_t> count) const;
    std::vector<std::string_view> GeoSearchViews(std::string_view key, double longitude, double latitude, double radius, std::string_view unit, bool sort_results, bool descending, std::optional<size_t> count) const;
    int GeoSearchStore(std::string_view destination, std::string_view source, double longitude, double latitude, double radius, std::string_view unit, bool sort_results, bool descending, std::optional<size_t> count);

    std::string Type(std::string_view key) const;
    int Del(const std::vector<std::string_view>& keys);
    int Del(std::span<const std::string_view> keys);
    int Exists(const std::vector<std::string_view>& keys) const;
    int Exists(std::span<const std::string_view> keys) const;
    std::vector<std::string> Keys(std::string_view pattern) const;
    std::vector<std::string_view> KeyViews(std::string_view pattern) const;
    void ConfigSetMaxMemory(size_t bytes);
    size_t ConfigGetMaxMemory() const;
    std::optional<size_t> MemoryUsage(std::string_view key) const;
    size_t UsedMemory() const;
    int DbSize() const;
    void FlushDb();
};
