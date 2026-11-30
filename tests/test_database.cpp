#include "database.h"

#include <gtest/gtest.h>
#include <algorithm>
#include <optional>
#include <string>
#include <vector>
#include <stdexcept>

namespace {

void ExpectVectorEq(std::vector<std::string> actual, std::vector<std::string> expected) {
    std::sort(actual.begin(), actual.end());
    std::sort(expected.begin(), expected.end());
    EXPECT_EQ(actual, expected);
}

} // namespace

TEST(StringAndCommonCommands, BasicFlowWithTtlKeysAndMemory) {
    DataBase db;

    EXPECT_EQ(db.DbSize(), 0);
    EXPECT_EQ(db.Type("name"), "none");
    EXPECT_FALSE(db.Get("name").has_value());
    EXPECT_EQ(db.Ttl("name"), -2);

    EXPECT_EQ(db.Set("name", "Alice"), "OK");
    EXPECT_EQ(db.Type("name"), "string");
    ASSERT_TRUE(db.Get("name").has_value());
    EXPECT_EQ(*db.Get("name"), "Alice");
    EXPECT_EQ(db.StringLength("name"), 5);
    EXPECT_EQ(db.Append("name", "Bob"), 8);
    EXPECT_EQ(*db.Get("name"), "AliceBob");
    EXPECT_EQ(db.Ttl("name"), -1);

    EXPECT_EQ(db.Expire("name", 10), 1);
    EXPECT_GE(db.Ttl("name"), 1);
    EXPECT_EQ(db.Expire("missing", 10), 0);

    EXPECT_EQ(db.Set("note", "text"), "OK");
    ExpectVectorEq(db.Keys("n*"), {"name", "note"});
    EXPECT_TRUE(db.MemoryUsage("name").has_value());

    db.ConfigSetMaxMemory(0);
    EXPECT_EQ(db.ConfigGetMaxMemory(), 0u);
    EXPECT_GT(db.UsedMemory(), 0u);

    EXPECT_EQ(db.Exists({"name", "missing", "note"}), 2);
    EXPECT_EQ(db.Del({"name", "missing"}), 1);
    EXPECT_EQ(db.Type("name"), "none");
    EXPECT_EQ(db.DbSize(), 1);

    db.FlushDb();
    EXPECT_EQ(db.DbSize(), 0);
    EXPECT_FALSE(db.MemoryUsage("note").has_value());
}

TEST(ListCommands, MainOperationsAndWrongType) {
    DataBase db;

    EXPECT_EQ(db.PushBack("nums", "1"), 1u);
    EXPECT_EQ(db.PushBack("nums", "2"), 2u);
    EXPECT_EQ(db.PushFront("nums", "0"), 3u);
    EXPECT_EQ(db.Type("nums"), "list");
    EXPECT_EQ(db.ListLength("nums"), 3u);

    EXPECT_EQ(db.ListRange("nums", 0, -1), std::vector<std::string>({"0", "1", "2"}));
    ASSERT_TRUE(db.ListIndex("nums", -1).has_value());
    EXPECT_EQ(*db.ListIndex("nums", -1), "2");

    EXPECT_EQ(db.ListSet("nums", 1, "one"), "OK");
    EXPECT_EQ(db.ListInsert("nums", false, "one", "after"), 4);
    EXPECT_EQ(db.ListRange("nums", 0, -1), std::vector<std::string>({"0", "one", "after", "2"}));

    EXPECT_EQ(db.PopFrontCount("nums", 2), std::vector<std::string>({"0", "one"}));
    EXPECT_EQ(db.PopBackCount("nums", 1), std::vector<std::string>({"2"}));
    ASSERT_TRUE(db.PopFront("nums").has_value());
    EXPECT_EQ(db.Type("nums"), "none");

    db.Set("plain", "text");
    EXPECT_THROW(db.PushBack("plain", "x"), std::runtime_error);
    EXPECT_THROW(db.ListLength("plain"), std::runtime_error);
}

TEST(SetCommands, MainOperations) {
    DataBase db;

    EXPECT_EQ(db.SetAdd("a", {"1", "2", "3", "3"}), 3);
    EXPECT_EQ(db.SetAdd("b", {"3", "4"}), 2);
    EXPECT_EQ(db.Type("a"), "set");
    EXPECT_EQ(db.SetCardinality("a"), 3u);
    EXPECT_EQ(db.SetIsMember("a", "2"), 1);
    EXPECT_EQ(db.SetIsMember("a", "9"), 0);

    ExpectVectorEq(db.SetMembers("a"), {"1", "2", "3"});
    ExpectVectorEq(db.SetUnion({"a", "b"}), {"1", "2", "3", "4"});
    ExpectVectorEq(db.SetIntersection({"a", "b"}), {"3"});
    ExpectVectorEq(db.SetDifference({"a", "b"}), {"1", "2"});

    EXPECT_EQ(db.SetMove("a", "b", "2"), 1);
    EXPECT_EQ(db.SetRemove("a", {"1", "missing"}), 1);
    ExpectVectorEq(db.SetMembers("a"), {"3"});

    db.Set("plain", "text");
    EXPECT_THROW(db.SetAdd("plain", {"x"}), std::runtime_error);
}

TEST(GeoCommands, AddPositionDistanceSearchAndStore) {
    DataBase db;

    std::vector<GeoEntry> places = {
        GeoEntry{13.361389, 38.115556, std::string_view("Palermo")},
        GeoEntry{15.087269, 37.502669, std::string_view("Catania")}
    };

    EXPECT_EQ(db.GeoAdd("places", places), 2);
    EXPECT_EQ(db.Type("places"), "zset");

    auto pos = db.GeoPos("places", {"Palermo", "missing"});
    ASSERT_EQ(pos.size(), 2u);
    ASSERT_TRUE(pos[0].has_value());
    EXPECT_NEAR(pos[0]->longitude, 13.361389, 1e-6);
    EXPECT_FALSE(pos[1].has_value());

    auto dist = db.GeoDist("places", "Palermo", "Catania", "km");
    ASSERT_TRUE(dist.has_value());
    EXPECT_NEAR(*dist, 166.0, 3.0);

    EXPECT_EQ(
        db.GeoSearch("places", 15.0, 37.5, 200.0, "km", true, false, std::nullopt),
        std::vector<std::string>({"Catania", "Palermo"})
    );

    EXPECT_EQ(db.GeoSearchStore("near", "places", 15.0, 37.5, 200.0, "km", true, false, 1), 1);
    EXPECT_EQ(db.Type("near"), "zset");

    std::vector<GeoEntry> bad = {
        GeoEntry{200.0, 10.0, std::string_view("wrong")}
    };

    EXPECT_THROW(db.GeoAdd("bad", bad), std::invalid_argument);

    db.Set("plain", "text");
    EXPECT_THROW(db.GeoPos("plain", {"x"}), std::runtime_error);
}

TEST(MemoryLimit, ThrowsWhenLimitIsTooSmall) {
    DataBase db;

    db.ConfigSetMaxMemory(1);
    EXPECT_THROW(db.Set("a", "large-value"), std::runtime_error);

    db.ConfigSetMaxMemory(0);
    EXPECT_EQ(db.Set("a", "ok"), "OK");
    ASSERT_TRUE(db.Get("a").has_value());
}