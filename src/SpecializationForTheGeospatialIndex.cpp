#include "database.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace {

constexpr double kEarthRadiusKm = 6372.8;
constexpr double kPi = 3.14159265358979323846;
constexpr double kGeoCellDegrees = 0.1;
constexpr int kLonCells = static_cast<int>(360.0 / kGeoCellDegrees);
constexpr int kLatCells = static_cast<int>(180.0 / kGeoCellDegrees);

char ToLowerAscii(char value) {
    if (value >= 'A' && value <= 'Z') {
        return static_cast<char>(value - 'A' + 'a');
    }
    return value;
}

bool IsUnit(std::string_view value, std::string_view unit) {
    if (value.size() != unit.size()) {
        return false;
    }

    for (size_t i = 0; i < value.size(); ++i) {
        if (ToLowerAscii(value[i]) != unit[i]) {
            return false;
        }
    }
    return true;
}

double ToRadians(double degrees) {
    return degrees * kPi / 180.0;
}

bool IsValidCoordinate(double longitude, double latitude) {
    return longitude >= -180.0 && longitude <= 180.0 && latitude >= -90.0 && latitude <= 90.0;
}

double UnitToKmMultiplier(std::string_view unit) {
    if (IsUnit(unit, "km")) {
        return 1.0;
    }

    if (IsUnit(unit, "m")) {
        return 0.001;
    }

    if (IsUnit(unit, "mi")) {
        return 1.609344;
    }

    if (IsUnit(unit, "ft")) {
        return 0.0003048;
    }
    throw std::invalid_argument("unsupported distance unit");
}

double HaversineDistanceKm(const GeoPoint& first, const GeoPoint& second) {
    const double lat1 = ToRadians(first.latitude);
    const double lat2 = ToRadians(second.latitude);
    const double delta_lat = ToRadians(second.latitude - first.latitude);
    const double delta_lon = ToRadians(second.longitude - first.longitude);

    const double sin_lat = std::sin(delta_lat * 0.5);
    const double sin_lon = std::sin(delta_lon * 0.5);
    const double a = sin_lat * sin_lat + std::cos(lat1) * std::cos(lat2) * sin_lon * sin_lon;
    const double c = 2.0 * std::asin(std::min(1.0, std::sqrt(a)));
    return kEarthRadiusKm * c;
}

double KmToUnit(double distance_km, std::string_view unit) {
    return distance_km / UnitToKmMultiplier(unit);
}

bool LongitudeInRange(double value, double left, double right) {
    if (left < -180.0) {
        return value >= left + 360.0 || value <= right;
    }

    if (right > 180.0) {
        return value >= left || value <= right - 360.0;
    }

    return value >= left && value <= right;
}

int ClampInt(int value, int low, int high) {
    return std::min(std::max(value, low), high);
}

int LonCell(double longitude) {
    int cell = static_cast<int>(std::floor((longitude + 180.0) / kGeoCellDegrees));
    return ClampInt(cell, 0, kLonCells - 1);
}

int LatCell(double latitude) {
    int cell = static_cast<int>(std::floor((latitude + 90.0) / kGeoCellDegrees));
    return ClampInt(cell, 0, kLatCells - 1);
}

int64_t CellKey(int lat_cell, int lon_cell) {
    return (static_cast<int64_t>(lat_cell) << 32) | static_cast<uint32_t>(lon_cell);
}

int64_t CellKeyForPoint(const GeoPoint& point) {
    return CellKey(LatCell(point.latitude), LonCell(point.longitude));
}

void PrepareGeo(Geo& geo, size_t expected_size) {
    geo.index.max_load_factor(0.7f);
    geo.cells.max_load_factor(0.7f);
    geo.Reserve(expected_size);
}

void AddRecordToCell(Geo& geo, size_t record_index, int64_t cell_key) {
    auto& bucket = geo.cells[cell_key];
    GeoRecord& record = geo.records[record_index];
    record.cell = cell_key;
    record.cell_pos = bucket.size();
    bucket.push_back(record_index);
}

void RemoveRecordFromCell(Geo& geo, size_t record_index) {
    GeoRecord& record = geo.records[record_index];
    auto cell_it = geo.cells.find(record.cell);
    if (cell_it == geo.cells.end()) {
        return;
    }

    auto& bucket = cell_it->second;
    size_t pos = record.cell_pos;

    if (pos >= bucket.size() || bucket[pos] != record_index) {
        auto fallback = std::find(bucket.begin(), bucket.end(), record_index);
        if (fallback == bucket.end()) {
            return;
        }
        pos = static_cast<size_t>(fallback - bucket.begin());
    }

    const size_t last_index = bucket.back();
    bucket[pos] = last_index;
    geo.records[last_index].cell_pos = pos;
    bucket.pop_back();

    if (bucket.empty()) {
        geo.cells.erase(cell_it);
    }
}

bool AddOrUpdateGeoRecord(Geo& geo, double longitude, double latitude, std::string_view member) {
    const GeoPoint point{longitude, latitude};
    const int64_t new_cell = CellKeyForPoint(point);

    auto member_it = geo.index.find(member);
    if (member_it == geo.index.end()) {
        const size_t record_index = geo.records.size();
        geo.records.push_back(GeoRecord{point, std::string(member), new_cell, 0});
        geo.index.emplace(geo.records.back().member, record_index);
        AddRecordToCell(geo, record_index, new_cell);
        return true;
    }

    GeoRecord& record = geo.records[member_it->second];
    if (record.cell != new_cell) {
        RemoveRecordFromCell(geo, member_it->second);
        record.point = point;
        AddRecordToCell(geo, member_it->second, new_cell);
    } 
    
    else {
        record.point = point;
    }
    return false;
}


bool RemoveGeoRecord(Geo& geo, std::string_view member) {
    auto member_it = geo.index.find(member);
    if (member_it == geo.index.end()) {
        return false;
    }

    const size_t record_index = member_it->second;
    const size_t last_index = geo.records.size() - 1;

    RemoveRecordFromCell(geo, record_index);
    geo.index.erase(member_it);

    if (record_index != last_index) {
        geo.records[record_index] = std::move(geo.records[last_index]);
        geo.index[geo.records[record_index].member] = record_index;

        auto cell_it = geo.cells.find(geo.records[record_index].cell);
        if (cell_it != geo.cells.end()) {
            auto& bucket = cell_it->second;
            if (geo.records[record_index].cell_pos < bucket.size()) {
                bucket[geo.records[record_index].cell_pos] = record_index;
            }
        }
    }

    geo.records.pop_back();
    return true;
}

void RebuildGeoInPlace(Geo& geo) {
    std::vector<GeoRecord> records = std::move(geo.records);
    Geo rebuilt;
    PrepareGeo(rebuilt, records.size() * 2 + 1);
    for (const auto& record : records) {
        AddOrUpdateGeoRecord(rebuilt, record.point.longitude, record.point.latitude, record.member);
    }
    geo = std::move(rebuilt);
}

[[noreturn]] void ThrowOOM() {
    throw std::runtime_error("(error) OOM command not allowed when used memory > 'maxmemory'");
}

struct GeoRollbackEntry {
    std::string member;
    bool existed = false;
    GeoPoint old_point;
};

std::vector<std::pair<int, int>> LongitudeCellRanges(double min_longitude, double max_longitude, double lon_delta) {
    std::vector<std::pair<int, int>> ranges;

    if (lon_delta >= 180.0 || min_longitude <= -180.0 && max_longitude >= 180.0) {
        ranges.emplace_back(0, kLonCells - 1);
        return ranges;
    }

    if (min_longitude < -180.0) {
        ranges.emplace_back(LonCell(min_longitude + 360.0), kLonCells - 1);
        ranges.emplace_back(0, LonCell(max_longitude));
    } 
    
    else if (max_longitude > 180.0) {
        ranges.emplace_back(LonCell(min_longitude), kLonCells - 1);
        ranges.emplace_back(0, LonCell(max_longitude - 360.0));
    } 
    
    else {
        ranges.emplace_back(LonCell(min_longitude), LonCell(max_longitude));
    }

    return ranges;
}

Geo BuildGeoFromMatches(const std::vector<GeoSearchMatch>& matches) {
    Geo geo;
    PrepareGeo(geo, matches.size() * 2 + 1);
    for (const auto& match : matches) {
        AddOrUpdateGeoRecord(geo, match.point.longitude, match.point.latitude, match.member);
    }
    return geo;
}

}

int DataBase::GeoAdd(std::string_view key, const std::vector<GeoEntry>& entries) {
    if (entries.empty()) {
        return 0;
    }

    for (const auto& entry : entries) {
        if (!IsValidCoordinate(entry.longitude, entry.latitude)) {
            throw std::invalid_argument("invalid longitude or latitude");
        }
    }

    ExpireIfNeeded(key);

    if (maxmemory_ == 0) {
        auto it = storage_.find(key);
        if (it == storage_.end()) {
            Geo geo;
            PrepareGeo(geo, entries.size() * 2 + 1);

            int added = 0;
            for (const auto& entry : entries) {
                if (AddOrUpdateGeoRecord(geo, entry.longitude, entry.latitude, entry.member)) {
                    ++added;
                }
            }

            storage_.emplace(std::string(key), std::move(geo));
            EraseExpire(key);
            return added;
        }

        auto* geo = std::get_if<Geo>(&it->second);
        if (geo == nullptr) {
            throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
        }

        const size_t expected_size = geo->index.size() + entries.size();
        if (expected_size > geo->index.bucket_count() * geo->index.max_load_factor()) {
            geo->index.reserve(expected_size * 2);
        }

        if (expected_size > geo->records.capacity()) {
            geo->records.reserve(expected_size * 2);
        }

        int added = 0;
        for (const auto& entry : entries) {
            if (AddOrUpdateGeoRecord(*geo, entry.longitude, entry.latitude, entry.member)) {
                ++added;
            }
        }
        return added;
    }

    const size_t before = KeyMemoryOrZero(key);
    auto it = storage_.find(key);

    if (it == storage_.end()) {
        Geo geo;
        PrepareGeo(geo, entries.size() * 2 + 1);

        size_t payload = 0;
        int added = 0;
        for (const auto& entry : entries) {
            if (AddOrUpdateGeoRecord(geo, entry.longitude, entry.latitude, entry.member)) {
                payload += entry.member.size();
                ++added;
            }
        }

        auto inserted = storage_.emplace(std::string(key), std::move(geo));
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

    auto* geo = std::get_if<Geo>(&it->second);
    if (geo == nullptr) {
        throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
    }

    const size_t expected_size = geo->index.size() + entries.size();
    if (expected_size > geo->index.bucket_count() * geo->index.max_load_factor()) {
        geo->index.reserve(expected_size * 2);
    }

    if (expected_size > geo->records.capacity()) {
        geo->records.reserve(expected_size * 2);
    }

    std::vector<GeoRollbackEntry> rollback;
    std::unordered_set<std::string, StringHash, StringEqual> touched;
    if (maxmemory_ != 0) {
        rollback.reserve(entries.size());
        touched.reserve(entries.size() * 2 + 1);
    }

    size_t added_payload = 0;
    int added = 0;
    for (const auto& entry : entries) {
        if (maxmemory_ != 0 && touched.emplace(entry.member).second) {
            GeoRollbackEntry rollback_entry;
            rollback_entry.member = entry.member;
            if (auto member_it = geo->index.find(entry.member); member_it != geo->index.end()) {
                rollback_entry.existed = true;
                rollback_entry.old_point = geo->records[member_it->second].point;
            }
            rollback.push_back(std::move(rollback_entry));
        }

        if (AddOrUpdateGeoRecord(*geo, entry.longitude, entry.latitude, entry.member)) {
            added_payload += entry.member.size();
            ++added;
        }
    }

    AddTrackedPayload(key, added_payload);
    RefreshKeyMemory(key, before);

    if (maxmemory_ != 0 && used_memory_ > maxmemory_) {
        const size_t current = KeyMemoryOrZero(key);
        for (auto rollback_it = rollback.rbegin(); rollback_it != rollback.rend(); ++rollback_it) {
            if (rollback_it->existed) {
                AddOrUpdateGeoRecord(*geo, rollback_it->old_point.longitude, rollback_it->old_point.latitude, rollback_it->member);
            } 
            
            else {
                RemoveGeoRecord(*geo, rollback_it->member);
            }
        }
        RebuildGeoInPlace(*geo);
        
        if (auto payload_it = key_payload_.find(key); payload_it != key_payload_.end()) {
            key_payload_.erase(payload_it);
        }

        SetTrackedPayload(key, EstimateValuePayload(*geo));
        RefreshKeyMemory(key, current);
        ThrowOOM();
    }

    return added;
}

std::vector<std::optional<GeoPoint>> DataBase::GeoPos(std::string_view key, const std::vector<std::string_view>& members) const {
    return GeoPos(key, std::span<const std::string_view>(members.data(), members.size()));
}

std::vector<std::optional<GeoPoint>> DataBase::GeoPos(std::string_view key, std::span<const std::string_view> members) const {
    std::vector<std::optional<GeoPoint>> result;
    result.reserve(members.size());

    auto it = storage_.find(key);
    if (it == storage_.end() || IsExpired(key)) {
        result.resize(members.size());
        return result;
    }

    const auto* geo = std::get_if<Geo>(&it->second);
    if (geo == nullptr) {
        throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
    }

    for (std::string_view member : members) {
        auto member_it = geo->index.find(member);
        if (member_it == geo->index.end()) {
            result.push_back(std::nullopt);
        } 
        
        else {
            result.push_back(geo->records[member_it->second].point);
        }
    }

    return result;
}

std::optional<double> DataBase::GeoDist(std::string_view key, std::string_view member1, std::string_view member2, std::string_view unit) const {
    auto it = storage_.find(key);
    if (it == storage_.end() || IsExpired(key)) {
        return std::nullopt;
    }

    const auto* geo = std::get_if<Geo>(&it->second);
    if (geo == nullptr) {
        throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
    }

    auto first_it = geo->index.find(member1);
    auto second_it = geo->index.find(member2);
    if (first_it == geo->index.end() || second_it == geo->index.end()) {
        return std::nullopt;
    }

    const double distance_km = HaversineDistanceKm(geo->records[first_it->second].point, geo->records[second_it->second].point);
    return KmToUnit(distance_km, unit);
}

std::vector<GeoSearchMatch> DataBase::GeoSearchMatches(std::string_view key, double longitude, double latitude, double radius, std::string_view unit, bool sort_results,  bool descending, std::optional<size_t> count) const {
    if (!IsValidCoordinate(longitude, latitude)) {
        throw std::invalid_argument("invalid longitude or latitude");
    }

    if (radius < 0.0) {
        throw std::invalid_argument("radius must be non-negative");
    }

    auto it = storage_.find(key);
    if (it == storage_.end() || IsExpired(key)) {
        return {};
    }

    const auto* geo = std::get_if<Geo>(&it->second);
    if (geo == nullptr) {
        throw std::runtime_error("WRONGTYPE Operation against a key holding the wrong kind of value");
    }

    if (geo->Empty()) {
        return {};
    }

    if (count.has_value() && *count == 0) {
        return {};
    }

    const double radius_km = radius * UnitToKmMultiplier(unit);
    const GeoPoint center{longitude, latitude};
    const double lat_delta = radius_km / 111.0;
    const double min_latitude = std::max(-90.0, latitude - lat_delta);
    const double max_latitude = std::min(90.0, latitude + lat_delta);

    const double max_abs_latitude_in_box = std::max(std::abs(min_latitude), std::abs(max_latitude));
    const double min_cos_latitude = std::cos(ToRadians(max_abs_latitude_in_box));
    double lon_delta = 180.0;
    if (std::abs(min_cos_latitude) > 1e-9) {
        lon_delta = radius_km / (111.0 * std::abs(min_cos_latitude));
    }

    if (lon_delta > 180.0) {
        lon_delta = 180.0;
    }

    const double min_longitude = longitude - lon_delta;
    const double max_longitude = longitude + lon_delta;
    const int min_lat_cell = LatCell(min_latitude);
    const int max_lat_cell = LatCell(max_latitude);
    const auto lon_ranges = LongitudeCellRanges(min_longitude, max_longitude, lon_delta);

    size_t lon_cell_count = 0;
    for (const auto& [left, right] : lon_ranges) {
        lon_cell_count += static_cast<size_t>(right) - static_cast<size_t>(left) + 1;
    }

    const size_t lat_cell_count = static_cast<size_t>(max_lat_cell) - static_cast<size_t>(min_lat_cell) + 1;
    const size_t query_cell_count = lat_cell_count * lon_cell_count;

    std::vector<GeoSearchMatch> matches;
    if (count.has_value()) {
        matches.reserve(std::min(*count, geo->Size()));
    } 
    
    else {
        matches.reserve(std::min<size_t>(geo->Size(), 1024));
    }

    const auto distance_compare = [descending](const GeoSearchMatch& left, const GeoSearchMatch& right) {
        if (left.distance_km == right.distance_km) {
            return descending ? left.member > right.member : left.member < right.member;
        }
        return descending ? left.distance_km > right.distance_km : left.distance_km < right.distance_km;
    };

    const auto record_better_than_match = [descending](const GeoRecord& record, double distance_km, const GeoSearchMatch& match) {
        std::string_view member(record.member);
        if (distance_km == match.distance_km) {
            return descending ? member > match.member : member < match.member;
        }
        return descending ? distance_km > match.distance_km : distance_km < match.distance_km;
    };

    const bool limit_without_sort = count.has_value() && !sort_results;
    const bool limit_with_sort = count.has_value() && sort_results;
    bool heap_ready = false;

    auto consider_record = [&](const GeoRecord& record) -> bool {
        const GeoPoint& point = record.point;
        if (point.latitude < min_latitude || point.latitude > max_latitude) {
            return false;
        }

        if (lon_delta < 180.0 && !LongitudeInRange(point.longitude, min_longitude, max_longitude)) {
            return false;
        }

        const double distance_km = HaversineDistanceKm(center, point);
        if (distance_km > radius_km) {
            return false;
        }

        if (limit_without_sort) {
            matches.push_back(GeoSearchMatch{record.member, point, distance_km});
            return matches.size() >= *count;
        }

        if (limit_with_sort) {
            if (matches.size() < *count) {
                matches.push_back(GeoSearchMatch{record.member, point, distance_km});
                if (matches.size() == *count) {
                    std::make_heap(matches.begin(), matches.end(), distance_compare);
                    heap_ready = true;
                }
            } 
            
            else if (record_better_than_match(record, distance_km, matches.front())) {
                std::pop_heap(matches.begin(), matches.end(), distance_compare);
                matches.back() = GeoSearchMatch{record.member, point, distance_km};
                std::push_heap(matches.begin(), matches.end(), distance_compare);
            }
            return false;
        }

        matches.push_back(GeoSearchMatch{record.member, point, distance_km});
        return false;
    };

    const bool scan_all = query_cell_count > geo->cells.size() * 2 + 128 || query_cell_count > 250000;
    bool stop = false;
    if (scan_all) {
        for (const auto& record : geo->records) {
            if (consider_record(record)) {
                break;
            }
        }
    } else {
        for (int lat_cell = min_lat_cell; lat_cell <= max_lat_cell && !stop; ++lat_cell) {
            for (const auto& [left_lon_cell, right_lon_cell] : lon_ranges) {
                for (int lon_cell = left_lon_cell; lon_cell <= right_lon_cell; ++lon_cell) {
                    const int64_t cell_key = CellKey(lat_cell, lon_cell);
                    auto bucket_it = geo->cells.find(cell_key);
                    if (bucket_it == geo->cells.end()) {
                        continue;
                    }
                    for (size_t record_index : bucket_it->second) {
                        const GeoRecord& record = geo->records[record_index];
                        if (record.cell == cell_key && consider_record(record)) {
                            stop = true;
                            break;
                        }
                    }
                    if (stop) {
                        break;
                    }
                }
                if (stop) {
                    break;
                }
            }
        }
    }

    if (sort_results && matches.size() > 1) {
        if (heap_ready) {
            std::sort_heap(matches.begin(), matches.end(), distance_compare);
        } else {
            std::sort(matches.begin(), matches.end(), distance_compare);
        }
    }

    return matches;
}

std::vector<std::string> DataBase::GeoSearch(std::string_view key, double longitude, double latitude, double radius, std::string_view unit, bool sort_results, bool descending, std::optional<size_t> count) const {
    auto matches = GeoSearchMatches(key, longitude, latitude, radius, unit, sort_results, descending, count);

    std::vector<std::string> result;
    result.reserve(matches.size());
    for (const auto& match : matches) {
        result.emplace_back(match.member);
    }
    return result;
}

std::vector<std::string_view> DataBase::GeoSearchViews(std::string_view key, double longitude, double latitude, double radius, std::string_view unit, bool sort_results, bool descending, std::optional<size_t> count) const {
    auto matches = GeoSearchMatches(key, longitude, latitude, radius, unit, sort_results, descending, count);

    std::vector<std::string_view> result;
    result.reserve(matches.size());
    for (const auto& match : matches) {
        result.push_back(match.member);
    }
    return result;
}

int DataBase::GeoSearchStore(std::string_view destination, std::string_view source, double longitude, double latitude, double radius, std::string_view unit, bool sort_results, bool descending, std::optional<size_t> count) {
    auto matches = GeoSearchMatches(source, longitude, latitude, radius, unit, sort_results, descending, count);
    ExpireIfNeeded(destination);

    if (maxmemory_ == 0) {
        auto destination_it = storage_.find(destination);
        if (matches.empty()) {
            if (destination_it != storage_.end()) {
                storage_.erase(destination_it);
            }
            EraseExpire(destination);
            return 0;
        }

        Geo result = BuildGeoFromMatches(matches);
        if (destination_it != storage_.end()) {
            destination_it->second = std::move(result);
        } else {
            storage_.emplace(std::string(destination), std::move(result));
        }

        EraseExpire(destination);
        return static_cast<int>(matches.size());
    }

    const size_t before = KeyMemoryOrZero(destination);

    auto destination_it = storage_.find(destination);
    if (matches.empty()) {
        if (destination_it != storage_.end()) {
            storage_.erase(destination_it);
        }
        EraseExpire(destination);
        RefreshKeyMemory(destination, before);
        return 0;
    }

    Geo result = BuildGeoFromMatches(matches);
    size_t payload = 0;
    for (const auto& match : matches) {
        payload += match.member.size();
    }

    bool had_value = false;
    Value old_value;
    bool had_expire = false;
    clock::time_point old_expire{};

    if (destination_it != storage_.end()) {
        if (maxmemory_ != 0) {
            had_value = true;
            old_value = std::move(destination_it->second);
            if (auto expire_it = expires_.find(destination); expire_it != expires_.end()) {
                had_expire = true;
                old_expire = expire_it->second;
            }
        }
        destination_it->second = std::move(result);
    } 
    
    else {
        destination_it = storage_.emplace(std::string(destination), std::move(result)).first;
    }

    EraseExpire(destination);
    SetTrackedPayload(destination, payload);
    RefreshKeyMemory(destination, before);

    if (maxmemory_ != 0 && used_memory_ > maxmemory_) {
        const size_t current = KeyMemoryOrZero(destination);
        if (had_value) {
            destination_it->second = std::move(old_value);
            if (had_expire) {
                expires_[std::string(destination)] = old_expire;
                has_expires_ = true;
            }
            
            if (auto payload_it = key_payload_.find(destination); payload_it != key_payload_.end()) {
                key_payload_.erase(payload_it);
            }
            SetTrackedPayload(destination, EstimateValuePayload(destination_it->second));
            RefreshKeyMemory(destination, current);
        } 
        
        else {
            storage_.erase(destination_it);
            EraseExpire(destination);
            RefreshKeyMemory(destination, current);
        }
        ThrowOOM();
    }

    return static_cast<int>(matches.size());
}
