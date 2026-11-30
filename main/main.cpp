#include "database.h"

#include <charconv>
#include <cstdio>
#include <iostream>
#include <iterator>
#include <exception>
#include <string>
#include <string_view>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <system_error>
#include <unordered_set>
#include <vector>

#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif

char ToUpperAscii(char value) {
    if (value >= 'a' && value <= 'z') {
        return static_cast<char>(value - 'a' + 'A');
    }

    return value;
}

bool IsAsciiSpace(char value) {
    return value == ' ' || value == '\t' || value == '\n' || value == '\r' || value == '\f' || value == '\v';
}

bool IsAsciiDigit(char value) {
    return value >= '0' && value <= '9';
}

bool IsCommand(std::string_view value, std::string_view command) {
    if (value.size() != command.size()) {
        return false;
    }

    for (size_t i = 0; i < value.size(); ++i) {
        if (ToUpperAscii(value[i]) != command[i]) {
            return false;
        }
    }

    return true;
}

enum class Command : uint8_t {
    kUnknown,
    kExit,
    kSet,
    kGet,
    kStrLen,
    kAppend,
    kExpire,
    kTtl,
    kLPush,
    kRPush,
    kLPop,
    kRPop,
    kLLen,
    kLRange,
    kLIndex,
    kLSet,
    kLInsert,
    kSAdd,
    kSRem,
    kSIsMember,
    kSMembers,
    kSCard,
    kSUnion,
    kSInter,
    kSDiff,
    kSMove,
    kGeoAdd,
    kGeoPos,
    kGeoDist,
    kGeoSearch,
    kGeoSearchStore,
    kType,
    kDel,
    kExists,
    kKeys,
    kMemory,
    kConfig,
    kDbSize,
    kFlushDb
};

Command ParseCommand(std::string_view value) {
    switch (value.size()) {
        case 3:
            switch (ToUpperAscii(value[0])) {
                case 'D': return IsCommand(value, "DEL") ? Command::kDel : Command::kUnknown;
                case 'G': return IsCommand(value, "GET") ? Command::kGet : Command::kUnknown;
                case 'S': return IsCommand(value, "SET") ? Command::kSet : Command::kUnknown;
                case 'T': return IsCommand(value, "TTL") ? Command::kTtl : Command::kUnknown;
                default: return Command::kUnknown;
            }
        case 4:
            switch (ToUpperAscii(value[0])) {
                case 'E': return IsCommand(value, "EXIT") ? Command::kExit : Command::kUnknown;
                case 'K': return IsCommand(value, "KEYS") ? Command::kKeys : Command::kUnknown;
                case 'L':
                    if (IsCommand(value, "LPOP")) return Command::kLPop;
                    if (IsCommand(value, "LLEN")) return Command::kLLen;
                    if (IsCommand(value, "LSET")) return Command::kLSet;
                    return Command::kUnknown;
                case 'R': return IsCommand(value, "RPOP") ? Command::kRPop : Command::kUnknown;
                case 'S': return IsCommand(value, "SADD") ? Command::kSAdd : (IsCommand(value, "SREM") ? Command::kSRem : Command::kUnknown);
                case 'T': return IsCommand(value, "TYPE") ? Command::kType : Command::kUnknown;
                default: return Command::kUnknown;
            }
        case 5:
            switch (ToUpperAscii(value[0])) {
                case 'L': return IsCommand(value, "LPUSH") ? Command::kLPush : Command::kUnknown;
                case 'R': return IsCommand(value, "RPUSH") ? Command::kRPush : Command::kUnknown;
                case 'S':
                    if (IsCommand(value, "SCARD")) return Command::kSCard;
                    if (IsCommand(value, "SDIFF")) return Command::kSDiff;
                    if (IsCommand(value, "SMOVE")) return Command::kSMove;
                    return Command::kUnknown;
                default: return Command::kUnknown;
            }
        case 6:
            switch (ToUpperAscii(value[0])) {
                case 'A': return IsCommand(value, "APPEND") ? Command::kAppend : Command::kUnknown;
                case 'C': return IsCommand(value, "CONFIG") ? Command::kConfig : Command::kUnknown;
                case 'D': return IsCommand(value, "DBSIZE") ? Command::kDbSize : Command::kUnknown;
                case 'E':
                    if (IsCommand(value, "EXISTS")) return Command::kExists;
                    if (IsCommand(value, "EXPIRE")) return Command::kExpire;
                    return Command::kUnknown;
                case 'G':
                    if (IsCommand(value, "GEOADD")) return Command::kGeoAdd;
                    if (IsCommand(value, "GEOPOS")) return Command::kGeoPos;
                    return Command::kUnknown;
                case 'L':
                    if (IsCommand(value, "LRANGE")) return Command::kLRange;
                    if (IsCommand(value, "LINDEX")) return Command::kLIndex;
                    return Command::kUnknown;
                case 'M': return IsCommand(value, "MEMORY") ? Command::kMemory : Command::kUnknown;
                case 'S':
                    if (IsCommand(value, "STRLEN")) return Command::kStrLen;
                    if (IsCommand(value, "SUNION")) return Command::kSUnion;
                    if (IsCommand(value, "SINTER")) return Command::kSInter;
                    return Command::kUnknown;
                default: return Command::kUnknown;
            }
        case 7:
            if (IsCommand(value, "GEODIST")) return Command::kGeoDist;
            if (IsCommand(value, "LINSERT")) return Command::kLInsert;
            if (IsCommand(value, "FLUSHDB")) return Command::kFlushDb;
            return Command::kUnknown;
        case 8:
            return IsCommand(value, "SMEMBERS") ? Command::kSMembers : Command::kUnknown;
        case 9:
            if (IsCommand(value, "GEOSEARCH")) return Command::kGeoSearch;
            if (IsCommand(value, "SISMEMBER")) return Command::kSIsMember;
            return Command::kUnknown;
        case 14:
            return IsCommand(value, "GEOSEARCHSTORE") ? Command::kGeoSearchStore : Command::kUnknown;
        default:
            return Command::kUnknown;
    }
}

void Split(std::string_view line, std::vector<std::string_view>& args) {
    args.clear();

    size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && IsAsciiSpace(line[i])) {
            ++i;
        }

        size_t start = i;

        while (i < line.size() && !IsAsciiSpace(line[i])) {
            ++i;
        }

        if (start < i) {
            args.emplace_back(line.data() + start, i - start);
        }
    }
}

std::span<const std::string_view> TailSpan(const std::vector<std::string_view>& args, size_t begin) {
    return std::span<const std::string_view>(args.data() + begin, args.size() - begin);
}

int ParseInt(std::string_view value) {
    int result = 0;
    auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);

    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) {
        throw std::invalid_argument("invalid integer");
    }

    return result;
}

size_t ParseSize(std::string_view value) {
    uint64_t result = 0;
    auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);

    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) {
        throw std::invalid_argument("invalid size");
    }

    return static_cast<size_t>(result);
}

double ParseDouble(std::string_view value) {
    double result = 0.0;
    auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);

    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) {
        throw std::invalid_argument("invalid number");
    }

    return result;
}

size_t ParseMemorySize(std::string_view value) {
    size_t pos = 0;
    while (pos < value.size() && IsAsciiDigit(value[pos])) {
        ++pos;
    }

    if (pos == 0) {
        throw std::invalid_argument("invalid memory size");
    }

    size_t number = ParseSize(value.substr(0, pos));
    std::string_view suffix = value.substr(pos);

    if (suffix.empty() || IsCommand(suffix, "B")) {
        return number;
    }

    if (IsCommand(suffix, "KB")) {
        return number * 1024;
    }

    if (IsCommand(suffix, "MB")) {
        return number * 1024 * 1024;
    }

    if (IsCommand(suffix, "GB")) {
        return number * 1024 * 1024 * 1024;
    }

    throw std::invalid_argument("invalid memory suffix");
}

void AppendLine(std::string& output, std::string_view value) {
    output.append(value);
    output.push_back('\n');
}

void AppendLine(std::string& output, const char* value) {
    output.append(value);
    output.push_back('\n');
}

template <class T>
void AppendNumber(std::string& output, T value) {
    char buffer[32];
    auto [ptr, ec] = std::to_chars(buffer, buffer + sizeof(buffer), value);
    if (ec == std::errc{}) {
        output.append(buffer, ptr);
    }
}

template <class T>
void AppendIntegerLine(std::string& output, T value) {
    output.append("(integer) ");
    AppendNumber(output, value);
    output.push_back('\n');
}

void AppendSimpleLine(std::string& output, std::string_view value) {
    output.append(value);
    output.push_back('\n');
}

void AppendBulkString(std::string& output, std::string_view value) {
    output.push_back('"');
    const size_t first_special = value.find_first_of("\\\"\n\r\t");
    if (first_special == std::string_view::npos) {
        output.append(value);
        output.push_back('"');
        return;
    }

    output.append(value.substr(0, first_special));
    for (size_t i = first_special; i < value.size(); ++i) {
        char ch = value[i];
        switch (ch) {
            case '\\': output.append("\\\\"); break;
            case '"': output.append("\\\""); break;
            case '\n': output.append("\\n"); break;
            case '\r': output.append("\\r"); break;
            case '\t': output.append("\\t"); break;
            default: output.push_back(ch); break;
        }
    }
    output.push_back('"');
}

void AppendBulkLine(std::string& output, std::string_view value) {
    AppendBulkString(output, value);
    output.push_back('\n');
}

void AppendFormattedDouble(std::string& output, double value) {
    char buffer[64];
    auto [ptr, ec] = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::fixed, 2);
    if (ec == std::errc{}) {
        output.append(buffer, ptr);
        return;
    }

    int size = std::snprintf(buffer, sizeof(buffer), "%.2f", value);
    output.append(buffer, size);
}

void AppendBulkDoubleLine(std::string& output, double value) {
    output.push_back('"');
    AppendFormattedDouble(output, value);
    output.append("\"\n");
}

void PrintOptionalString(std::string& output, const std::optional<std::string>& value) {
    if (value.has_value()) {
        AppendBulkLine(output, *value);
    }
    else {
        AppendLine(output, "(nil)");
    }
}

void PrintOptionalString(std::string& output, const std::string* value) {
    if (value != nullptr) {
        AppendBulkLine(output, *value);
    }
    else {
        AppendLine(output, "(nil)");
    }
}

void PrintVector(std::string& output, const std::vector<std::string>& values) {
    if (values.empty()) {
        AppendLine(output, "(empty array)");
        return;
    }

    for (size_t i = 0; i < values.size(); ++i) {
        AppendNumber(output, i + 1);
        output.append(") ");
        AppendBulkLine(output, values[i]);
    }
}

void PrintVector(std::string& output, const std::vector<std::string_view>& values) {
    if (values.empty()) {
        AppendLine(output, "(empty array)");
        return;
    }

    for (size_t i = 0; i < values.size(); ++i) {
        AppendNumber(output, i + 1);
        output.append(") ");
        AppendBulkLine(output, values[i]);
    }
}

void PrintListRange(std::string& output, const List* list, int start, int stop) {
    if (list == nullptr || list->empty()) {
        AppendLine(output, "(empty array)");
        return;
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
        AppendLine(output, "(empty array)");
        return;
    }

    size_t output_index = 1;
    for (int index = start; index <= stop; ++index) {
        AppendNumber(output, output_index++);
        output.append(") ");
        AppendBulkLine(output, (*list)[static_cast<size_t>(index)]);
    }
}

void PrintOptionalSize(std::string& output, const std::optional<size_t>& value) {
    if (value.has_value()) {
        AppendIntegerLine(output, *value);
    }
    else {
        AppendLine(output, "(nil)");
    }
}

void PrintOptionalDouble(std::string& output, const std::optional<double>& value) {
    if (value.has_value()) {
        AppendBulkDoubleLine(output, *value);
    }
    else {
        AppendLine(output, "(nil)");
    }
}

void PrintGeoPositions(std::string& output, const std::vector<std::optional<GeoPoint>>& positions) {
    if (positions.empty()) {
        AppendLine(output, "(empty array)");
        return;
    }

    for (size_t i = 0; i < positions.size(); ++i) {
        char index_buffer[32];
        auto [ptr, ec] = std::to_chars(index_buffer, index_buffer + sizeof(index_buffer), i + 1);
        size_t index_length = ec == std::errc{} ? static_cast<size_t>(ptr - index_buffer) : 1;
        output.append(index_buffer, index_length);
        output.append(") ");

        if (!positions[i].has_value()) {
            AppendLine(output, "(nil)");
            continue;
        }

        output.append("1) \"");
        AppendFormattedDouble(output, positions[i]->longitude);
        output.append("\"\n");
        output.append(index_length + 2, ' ');
        output.append("2) \"");
        AppendFormattedDouble(output, positions[i]->latitude);
        output.append("\"\n");
    }
}



bool IsInteractiveInput() {
#if defined(_WIN32)
    return _isatty(_fileno(stdin)) != 0;
#else
    return isatty(STDIN_FILENO) != 0;
#endif
}

void ReadStartupArguments(int argc, char* argv[], DataBase& db) {
    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];

        if (arg == "--maxmemory") {
            if (i + 1 >= argc) {
                throw std::invalid_argument("--maxmemory requires value");
            }

            db.ConfigSetMaxMemory(ParseMemorySize(argv[++i]));
        }
        else {
            throw std::invalid_argument("unknown argument");
        }
    }
}

std::string ReadInput() {
    std::string input;
    char buffer[1 << 16];

    while (true) {
        const size_t read = std::fread(buffer, 1, sizeof(buffer), stdin);
        if (read != 0) {
            input.append(buffer, read);
        }

        if (read != sizeof(buffer)) {
            break;
        }
    }

    return input;
}

void FlushOutput(std::string& output, bool flush_stream) {
    if (output.empty()) {
        return;
    }

    std::fwrite(output.data(), 1, output.size(), stdout);
    if (flush_stream) {
        std::fflush(stdout);
    }
    output.clear();
}

std::string_view NextToken(std::string_view line, size_t& pos) {
    while (pos < line.size() && IsAsciiSpace(line[pos])) {
        ++pos;
    }

    const size_t begin = pos;
    while (pos < line.size() && !IsAsciiSpace(line[pos])) {
        ++pos;
    }

    return line.substr(begin, pos - begin);
}

size_t EstimateKeysForInput(std::string_view input) {
    if (input.size() < (1 << 16)) {
        return 1 << 12;
    }

    const size_t sample_limit = std::min(input.size(), static_cast<size_t>(1 << 20));
    std::unordered_set<std::string_view, StringHash, StringEqual> keys;
    keys.max_load_factor(0.7f);
    keys.reserve(1 << 13);

    size_t sampled_lines = 0;
    size_t line_begin = 0;
    size_t consumed = 0;

    while (line_begin < input.size() && line_begin < sample_limit) {
        size_t line_end = input.find('\n', line_begin);
        if (line_end == std::string_view::npos) {
            line_end = input.size();
        }

        std::string_view line(input.data() + line_begin, line_end - line_begin);
        size_t pos = 0;
        std::string_view command_token = NextToken(line, pos);
        if (!command_token.empty()) {
            const Command command = ParseCommand(command_token);
            std::string_view first_key = NextToken(line, pos);

            if (!first_key.empty()) {
                switch (command) {
                    case Command::kExit:
                    case Command::kConfig:
                    case Command::kDbSize:
                    case Command::kFlushDb:
                        break;
                    case Command::kMemory:
                        keys.insert(NextToken(line, pos));
                        break;
                    case Command::kSMove:
                    case Command::kGeoSearchStore:
                        keys.insert(first_key);
                        keys.insert(NextToken(line, pos));
                        break;
                    default:
                        keys.insert(first_key);
                        break;
                }
            }

            ++sampled_lines;
        }

        line_begin = line_end + 1;
        consumed = line_begin;
    }

    if (sampled_lines == 0 || consumed == 0) {
        return 1 << 12;
    }

    size_t estimated_lines = input.size() / std::max<size_t>(1, consumed / sampled_lines);
    size_t estimate = keys.size() * estimated_lines / sampled_lines + 1024;
    if (estimate < (1 << 12)) {
        estimate = 1 << 12;
    }
    if (estimate > input.size() / 8 + 4096) {
        estimate = input.size() / 8 + 4096;
    }
    return estimate;
}


bool ExecuteArgs(const std::vector<std::string_view>& args, DataBase& db, std::string& output) {
    try {
        const Command command = ParseCommand(args[0]);
        if (command == Command::kUnknown) {
            throw std::invalid_argument(std::string("unknown command: ") + std::string(args[0]));
        }

        if (command == Command::kExit) {
            return false;
        }

        if (command == Command::kSet) {
            if (args.size() != 3) {
                throw std::invalid_argument("wrong number of arguments for SET");
            }

            AppendSimpleLine(output, db.Set(args[1], args[2]));
        }

        else if (command == Command::kGet) {
            if (args.size() != 2) {
                throw std::invalid_argument("wrong number of arguments for GET");
            }

            PrintOptionalString(output, db.GetPtr(args[1]));
        }

        else if (command == Command::kStrLen) {
            if (args.size() != 2) {
                throw std::invalid_argument("wrong number of arguments for STRLEN");
            }

            AppendIntegerLine(output, db.StringLength(args[1]));
        }

        else if (command == Command::kAppend) {
            if (args.size() != 3) {
                throw std::invalid_argument("wrong number of arguments for APPEND");
            }

            AppendIntegerLine(output, db.Append(args[1], args[2]));
        }

        else if (command == Command::kExpire) {
            if (args.size() != 3) {
                throw std::invalid_argument("wrong number of arguments for EXPIRE");
            }

            AppendIntegerLine(output, db.Expire(args[1], ParseInt(args[2])));
        }

        else if (command == Command::kTtl) {
            if (args.size() != 2) {
                throw std::invalid_argument("wrong number of arguments for TTL");
            }

            AppendIntegerLine(output, db.Ttl(args[1]));
        }

        else if (command == Command::kLPush) {
            if (args.size() < 3) {
                throw std::invalid_argument("wrong number of arguments for LPUSH");
            }

            AppendIntegerLine(output, db.PushFrontMany(args[1], TailSpan(args, 2)));
        }

        else if (command == Command::kRPush) {
            if (args.size() < 3) {
                throw std::invalid_argument("wrong number of arguments for RPUSH");
            }

            AppendIntegerLine(output, db.PushBackMany(args[1], TailSpan(args, 2)));
        }

        else if (command == Command::kLPop) {
            if (args.size() != 2 && args.size() != 3) {
                throw std::invalid_argument("wrong number of arguments for LPOP");
            }

            if (args.size() == 2) {
                PrintOptionalString(output, db.PopFront(args[1]));
            }
            else {
                int count = ParseInt(args[2]);

                if (count < 0) {throw std::invalid_argument("count must be non-negative");}

                auto values = db.PopFrontCount(args[1], count);
                PrintVector(output, values);
            }
        }

        else if (command == Command::kRPop) {
            if (args.size() != 2 && args.size() != 3) {
                throw std::invalid_argument("wrong number of arguments for RPOP");
            }

            if (args.size() == 2) {
                PrintOptionalString(output, db.PopBack(args[1]));
            }
            else {
                int count = ParseInt(args[2]);

                if (count < 0) {throw std::invalid_argument("count must be non-negative");}

                auto values = db.PopBackCount(args[1], count);
                PrintVector(output, values);
            }
        }

        else if (command == Command::kLLen) {
            if (args.size() != 2) {
                throw std::invalid_argument("wrong number of arguments for LLEN");
            }

            AppendIntegerLine(output, db.ListLength(args[1]));
        }

        else if (command == Command::kLRange) {
            if (args.size() != 4) {
                throw std::invalid_argument("wrong number of arguments for LRANGE");
            }

            PrintListRange(output, db.ListPtr(args[1]), ParseInt(args[2]), ParseInt(args[3]));
        }

        else if (command == Command::kLIndex) {
            if (args.size() != 3) {
                throw std::invalid_argument("wrong number of arguments for LINDEX");
            }

            PrintOptionalString(output, db.ListIndexPtr(args[1], ParseInt(args[2])));
        }

        else if (command == Command::kLSet) {
            if (args.size() != 4) {
                throw std::invalid_argument("wrong number of arguments for LSET");
            }

            AppendSimpleLine(output, db.ListSet(args[1], ParseInt(args[2]), args[3]));
        }

        else if (command == Command::kLInsert) {
            if (args.size() != 5) {
                throw std::invalid_argument("wrong number of arguments for LINSERT");
            }

            const bool before = IsCommand(args[2], "BEFORE");
            const bool after = IsCommand(args[2], "AFTER");
            if (!before && !after) {
                throw std::invalid_argument("syntax error");
            }

            AppendIntegerLine(output, db.ListInsert(args[1], before, args[3], args[4]));
        }

        else if (command == Command::kSAdd) {
            if (args.size() < 3) {
                throw std::invalid_argument("wrong number of arguments for SADD");
            }

            AppendIntegerLine(output, db.SetAdd(args[1], TailSpan(args, 2)));
        }

        else if (command == Command::kSRem) {
            if (args.size() < 3) {
                throw std::invalid_argument("wrong number of arguments for SREM");
            }

            AppendIntegerLine(output, db.SetRemove(args[1], TailSpan(args, 2)));
        }

        else if (command == Command::kSIsMember) {
            if (args.size() != 3) {
                throw std::invalid_argument("wrong number of arguments for SISMEMBER");
            }

            AppendIntegerLine(output, db.SetIsMember(args[1], args[2]));
        }

        else if (command == Command::kSMembers) {
            if (args.size() != 2) {
                throw std::invalid_argument("wrong number of arguments for SMEMBERS");
            }

            PrintVector(output, db.SetMemberViews(args[1]));
        }

        else if (command == Command::kSCard) {
            if (args.size() != 2) {
                throw std::invalid_argument("wrong number of arguments for SCARD");
            }

            AppendIntegerLine(output, db.SetCardinality(args[1]));
        }

        else if (command == Command::kSUnion) {
            if (args.size() < 2) {
                throw std::invalid_argument("wrong number of arguments for SUNION");
            }

            PrintVector(output, db.SetUnionViews(TailSpan(args, 1)));
        }

        else if (command == Command::kSInter) {
            if (args.size() < 2) {
                throw std::invalid_argument("wrong number of arguments for SINTER");
            }

            PrintVector(output, db.SetIntersectionViews(TailSpan(args, 1)));
        }

        else if (command == Command::kSDiff) {
            if (args.size() < 2) {
                throw std::invalid_argument("wrong number of arguments for SDIFF");
            }

            PrintVector(output, db.SetDifferenceViews(TailSpan(args, 1)));
        }

        else if (command == Command::kSMove) {
            if (args.size() != 4) {
                throw std::invalid_argument("wrong number of arguments for SMOVE");
            }

            AppendIntegerLine(output, db.SetMove(args[1], args[2], args[3]));
        }

        else if (command == Command::kGeoAdd) {
            if (args.size() < 5 || (args.size() - 2) % 3 != 0) {
                throw std::invalid_argument("wrong number of arguments for GEOADD");
            }

            std::vector<GeoEntry> entries;
            entries.reserve((args.size() - 2) / 3);
            for (size_t i = 2; i < args.size(); i += 3) {
                entries.push_back(GeoEntry{ParseDouble(args[i]), ParseDouble(args[i + 1]), args[i + 2]});
            }

            AppendIntegerLine(output, db.GeoAdd(args[1], entries));
        }

        else if (command == Command::kGeoPos) {
            if (args.size() < 3) {
                throw std::invalid_argument("wrong number of arguments for GEOPOS");
            }

            PrintGeoPositions(output, db.GeoPos(args[1], TailSpan(args, 2)));
        }

        else if (command == Command::kGeoDist) {
            if (args.size() != 4 && args.size() != 5) {
                throw std::invalid_argument("wrong number of arguments for GEODIST");
            }

            std::string_view unit = args.size() == 5 ? args[4] : std::string_view("m");
            PrintOptionalDouble(output, db.GeoDist(args[1], args[2], args[3], unit));
        }

        else if (command == Command::kGeoSearch) {
            if (args.size() < 8 || !IsCommand(args[2], "FROMLONLAT") || !IsCommand(args[5], "BYRADIUS")) {
                throw std::invalid_argument("syntax error");
            }

            bool sort_results = false;
            bool descending = false;
            std::optional<size_t> count;

            for (size_t i = 8; i < args.size(); ++i) {
                std::string_view option = args[i];

                if (IsCommand(option, "ASC")) {
                    sort_results = true;
                    descending = false;
                }

                else if (IsCommand(option, "DESC")) {
                    sort_results = true;
                    descending = true;
                }

                else if (IsCommand(option, "COUNT")) {
                    if (i + 1 >= args.size()) {
                        throw std::invalid_argument("COUNT requires argument");
                    }

                    count = ParseSize(args[++i]);
                }

                else {
                    throw std::invalid_argument("syntax error");
                }
            }

            PrintVector(output, db.GeoSearchViews(args[1], ParseDouble(args[3]), ParseDouble(args[4]), ParseDouble(args[6]), args[7], sort_results, descending, count));
        }

        else if (command == Command::kGeoSearchStore) {
            if (args.size() < 9 || !IsCommand(args[3], "FROMLONLAT") || !IsCommand(args[6], "BYRADIUS")) {
                throw std::invalid_argument("syntax error");
            }

            bool sort_results = false;
            bool descending = false;
            std::optional<size_t> count;

            for (size_t i = 9; i < args.size(); ++i) {
                std::string_view option = args[i];

                if (IsCommand(option, "ASC")) {
                    sort_results = true;
                    descending = false;
                }

                else if (IsCommand(option, "DESC")) {
                    sort_results = true;
                    descending = true;
                }

                else if (IsCommand(option, "COUNT")) {
                    if (i + 1 >= args.size()) {
                        throw std::invalid_argument("COUNT requires argument");
                    }

                    count = ParseSize(args[++i]);
                }

                else {
                    throw std::invalid_argument("syntax error");
                }
            }

            AppendIntegerLine(output, db.GeoSearchStore(args[1], args[2], ParseDouble(args[4]), ParseDouble(args[5]), ParseDouble(args[7]), args[8], sort_results, descending, count));
        }
        else if (command == Command::kType) {
            if (args.size() != 2) {
                throw std::invalid_argument("wrong number of arguments for TYPE");
            }

            AppendSimpleLine(output, db.Type(args[1]));
        }
        else if (command == Command::kDel) {
            if (args.size() < 2) {
                throw std::invalid_argument("wrong number of arguments for DEL");
            }

            AppendIntegerLine(output, db.Del(TailSpan(args, 1)));
        }

        else if (command == Command::kExists) {
            if (args.size() < 2) {
                throw std::invalid_argument("wrong number of arguments for EXISTS");
            }

            AppendIntegerLine(output, db.Exists(TailSpan(args, 1)));
        }

        else if (command == Command::kKeys) {
            if (args.size() != 2) {
                throw std::invalid_argument("wrong number of arguments for KEYS");
            }

            PrintVector(output, db.KeyViews(args[1]));
        }

        else if (command == Command::kMemory) {
            if (args.size() != 3 || !IsCommand(args[1], "USAGE")) {
                throw std::invalid_argument("syntax error");
            }

            PrintOptionalSize(output, db.MemoryUsage(args[2]));
        }

        else if (command == Command::kConfig) {
            if (args.size() < 3) {
                throw std::invalid_argument("wrong number of arguments for CONFIG");
            }

            std::string_view subcommand = args[1];
            std::string_view parameter = args[2];

            if (!IsCommand(parameter, "MAXMEMORY")) {
                throw std::invalid_argument("unsupported CONFIG parameter");
            }

            if (IsCommand(subcommand, "GET")) {
                if (args.size() != 3) {
                    throw std::invalid_argument("wrong number of arguments for CONFIG GET");
                }

                AppendIntegerLine(output, db.ConfigGetMaxMemory());
            }

            else if (IsCommand(subcommand, "SET")) {
                if (args.size() != 4) {
                    throw std::invalid_argument("wrong number of arguments for CONFIG SET");
                }

                db.ConfigSetMaxMemory(ParseMemorySize(args[3]));
                AppendSimpleLine(output, "OK");
            }

            else {
                throw std::invalid_argument("unknown CONFIG subcommand");
            }
        }

        else if (command == Command::kDbSize) {
            if (args.size() != 1) {
                throw std::invalid_argument("wrong number of arguments for DBSIZE");
            }

            AppendIntegerLine(output, db.DbSize());
        }

        else if (command == Command::kFlushDb) {
            if (args.size() != 1) {
                throw std::invalid_argument("wrong number of arguments for FLUSHDB");
            }

            db.FlushDb();
            AppendSimpleLine(output, "OK");
        }

        else {
            throw std::invalid_argument(std::string("unknown command: ") + std::string(args[0]));
        }

        return true;
    }
    catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return true;
    }
}

int main(int argc, char* argv[]) {
    std::ios::sync_with_stdio(false);
    std::cin.tie(nullptr);

    DataBase db;
    const bool interactive_mode = IsInteractiveInput();

    try {
        ReadStartupArguments(argc, argv, db);
    }
    catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }

    std::string output;
    output.reserve(1 << 20);

    std::vector<std::string_view> args;
    args.reserve(64);

    if (interactive_mode) {
        std::string line;
        while (std::getline(std::cin, line)) {
            Split(line, args);
            if (args.empty()) {
                continue;
            }

            const bool keep_running = ExecuteArgs(args, db, output);
            FlushOutput(output, true);
            if (!keep_running) {
                break;
            }
        }

        FlushOutput(output, false);
        return 0;
    }

    std::string input = ReadInput();
    db.ReserveKeys(EstimateKeysForInput(input));

    for (size_t line_begin = 0; line_begin <= input.size();) {
        size_t line_end = input.find('\n', line_begin);
        if (line_end == std::string::npos) {
            line_end = input.size();
        }

        Split(std::string_view(input.data() + line_begin, line_end - line_begin), args);
        line_begin = line_end + 1;

        if (args.empty()) {
            continue;
        }

        if (!ExecuteArgs(args, db, output)) {
            break;
        }

        if (output.size() > (1 << 20)) {
            FlushOutput(output, false);
        }
    }

    FlushOutput(output, false);
}
