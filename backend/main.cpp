#include <httplib.h>
#include <nlohmann/json.hpp>
#include <sqlite3.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using Json = nlohmann::json;
using SqlStatement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

class ApiError : public std::runtime_error {
public:
    ApiError(int status, const std::string& message)
        : std::runtime_error(message), status_(status) {}

    int status() const { return status_; }

private:
    int status_;
};

class Database {
public:
    explicit Database(const std::string& path) {
        const std::filesystem::path filePath(path);
        if (filePath.has_parent_path()) {
            std::filesystem::create_directories(filePath.parent_path());
        }

        if (sqlite3_open(path.c_str(), &db_) != SQLITE_OK) {
            const std::string message = db_ ? sqlite3_errmsg(db_) : "Could not open database";
            if (db_) {
                sqlite3_close(db_);
                db_ = nullptr;
            }
            throw std::runtime_error(message);
        }

        sqlite3_busy_timeout(db_, 5000);
        execute("PRAGMA foreign_keys = ON");
        execute(
            "CREATE TABLE IF NOT EXISTS consumers ("
            "consumer_id TEXT PRIMARY KEY,"
            "consumer_name TEXT NOT NULL,"
            "meter_number TEXT NOT NULL,"
            "created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%d %H:%M:%S','now','localtime'))"
            ")");
        execute(
            "CREATE TABLE IF NOT EXISTS consumption_records ("
            "record_id INTEGER PRIMARY KEY AUTOINCREMENT,"
            "consumer_id TEXT NOT NULL REFERENCES consumers(consumer_id),"
            "month TEXT NOT NULL,"
            "current_units REAL NOT NULL CHECK(current_units >= 0),"
            "previous_units REAL NOT NULL CHECK(previous_units >= 0),"
            "difference REAL NOT NULL,"
            "average REAL NOT NULL CHECK(average >= 0),"
            "percentage_change REAL,"
            "created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%d %H:%M:%S','now','localtime')),"
            "UNIQUE(consumer_id, month)"
            ")");
        execute(
            "CREATE TABLE IF NOT EXISTS bill_records ("
            "bill_id INTEGER PRIMARY KEY AUTOINCREMENT,"
            "consumer_id TEXT NOT NULL REFERENCES consumers(consumer_id),"
            "units_consumed REAL NOT NULL CHECK(units_consumed >= 0),"
            "energy_charge REAL NOT NULL,"
            "fixed_charge REAL NOT NULL,"
            "electricity_duty REAL NOT NULL,"
            "other_charges REAL NOT NULL,"
            "total_bill REAL NOT NULL,"
            "created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%d %H:%M:%S','now','localtime'))"
            ")");
    }

    ~Database() {
        if (db_) {
            sqlite3_close(db_);
        }
    }

    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;

    sqlite3* handle() const { return db_; }

    SqlStatement prepare(const std::string& sql) const {
        sqlite3_stmt* statement = nullptr;
        if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &statement, nullptr) != SQLITE_OK) {
            throw std::runtime_error(sqlite3_errmsg(db_));
        }
        return SqlStatement(statement, sqlite3_finalize);
    }

    void execute(const std::string& sql) const {
        char* error = nullptr;
        if (sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, &error) != SQLITE_OK) {
            const std::string message = error ? error : sqlite3_errmsg(db_);
            sqlite3_free(error);
            throw std::runtime_error(message);
        }
    }

private:
    sqlite3* db_ = nullptr;
};

class Transaction {
public:
    explicit Transaction(const Database& database) : database_(database) {
        database_.execute("BEGIN IMMEDIATE");
    }

    ~Transaction() {
        if (!committed_) {
            try {
                database_.execute("ROLLBACK");
            } catch (const std::exception& error) {
                std::cerr << "Database rollback failed: " << error.what() << '\n';
            }
        }
    }

    void commit() {
        database_.execute("COMMIT");
        committed_ = true;
    }

private:
    const Database& database_;
    bool committed_ = false;
};

struct Consumer {
    std::string id;
    std::string name;
    std::string meter;
};

struct Bill {
    double units;
    double energy;
    double fixed;
    double duty;
    double other;
    double total;
    Json slabs;
};

std::mutex databaseMutex;
constexpr double firstSlabRate = 2.50;
constexpr double secondSlabRate = 4.50;
constexpr double thirdSlabRate = 6.00;
constexpr double fourthSlabRate = 8.00;
constexpr double fixedCharge = 50.00;
constexpr double electricityDutyRate = 0.05;
constexpr double otherCharges = 10.00;

std::string trim(const std::string& value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return "";
    }
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

std::string environmentValue(const char* key, const std::string& fallback) {
    const char* value = std::getenv(key);
    return value && *value ? value : fallback;
}

bool environmentFlag(const char* key, bool fallback) {
    const char* rawValue = std::getenv(key);
    if (!rawValue || !*rawValue) {
        return fallback;
    }
    const std::string value = rawValue;
    if (value == "1" || value == "true" || value == "yes") {
        return true;
    }
    if (value == "0" || value == "false" || value == "no") {
        return false;
    }
    throw std::runtime_error(std::string(key) + " must be true or false.");
}

std::string base64Encode(const std::string& value) {
    static constexpr char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string encoded;
    for (std::size_t index = 0; index < value.size(); index += 3) {
        const std::uint32_t first = static_cast<unsigned char>(value[index]);
        const std::uint32_t second = index + 1 < value.size()
            ? static_cast<unsigned char>(value[index + 1])
            : 0;
        const std::uint32_t third = index + 2 < value.size()
            ? static_cast<unsigned char>(value[index + 2])
            : 0;
        const std::uint32_t block = (first << 16) | (second << 8) | third;

        encoded.push_back(alphabet[(block >> 18) & 0x3F]);
        encoded.push_back(alphabet[(block >> 12) & 0x3F]);
        encoded.push_back(index + 1 < value.size() ? alphabet[(block >> 6) & 0x3F] : '=');
        encoded.push_back(index + 2 < value.size() ? alphabet[block & 0x3F] : '=');
    }
    return encoded;
}

bool constantTimeEqual(const std::string& left, const std::string& right) {
    const std::size_t length = std::max(left.size(), right.size());
    std::size_t difference = left.size() ^ right.size();
    for (std::size_t index = 0; index < length; ++index) {
        const unsigned char leftCharacter = index < left.size()
            ? static_cast<unsigned char>(left[index])
            : 0;
        const unsigned char rightCharacter = index < right.size()
            ? static_cast<unsigned char>(right[index])
            : 0;
        difference |= leftCharacter ^ rightCharacter;
    }
    return difference == 0;
}

std::string requiredString(const Json& body, const std::string& key, std::size_t maxLength) {
    const auto it = body.find(key);
    if (it == body.end() || !it->is_string()) {
        throw ApiError(400, key + " is required.");
    }
    const std::string value = trim(it->get<std::string>());
    if (value.empty()) {
        throw ApiError(400, key + " cannot be empty.");
    }
    if (value.size() > maxLength) {
        throw ApiError(400, key + " is too long.");
    }
    return value;
}

std::optional<std::string> optionalString(
    const Json& body,
    const std::string& key,
    std::size_t maxLength) {
    const auto it = body.find(key);
    if (it == body.end() || it->is_null()) {
        return std::nullopt;
    }
    if (!it->is_string()) {
        throw ApiError(400, key + " must be text.");
    }
    const std::string value = trim(it->get<std::string>());
    if (value.size() > maxLength) {
        throw ApiError(400, key + " is too long.");
    }
    if (value.empty()) {
        return std::nullopt;
    }
    return value;
}

double requiredNumber(const Json& body, const std::string& key) {
    const auto it = body.find(key);
    if (it == body.end() || !it->is_number()) {
        throw ApiError(400, key + " must be a valid number.");
    }
    const double value = it->get<double>();
    if (!std::isfinite(value)) {
        throw ApiError(400, key + " must be a finite number.");
    }
    if (value < 0) {
        throw ApiError(400, key + " cannot be negative.");
    }
    if (value > 1000000000.0) {
        throw ApiError(400, key + " exceeds the supported limit of 1,000,000,000.");
    }
    return value;
}

std::optional<double> optionalNumber(const Json& body, const std::string& key) {
    const auto it = body.find(key);
    if (it == body.end() || it->is_null()) {
        return std::nullopt;
    }
    if (!it->is_number()) {
        throw ApiError(400, key + " must be a valid number.");
    }
    const double value = it->get<double>();
    if (!std::isfinite(value) || value < 0) {
        throw ApiError(400, key + " must be a finite number greater than or equal to zero.");
    }
    if (value > 1000000000.0) {
        throw ApiError(400, key + " exceeds the supported limit of 1,000,000,000.");
    }
    return value;
}

Consumer parseConsumer(const Json& body) {
    return Consumer{
        requiredString(body, "consumerId", 64),
        requiredString(body, "consumerName", 120),
        requiredString(body, "meterNumber", 64)};
}

void validateMonth(const std::string& month) {
    if (month.size() != 7 || month[4] != '-') {
        throw ApiError(400, "Month must use the YYYY-MM format.");
    }
    for (std::size_t index = 0; index < month.size(); ++index) {
        if (index != 4 && (month[index] < '0' || month[index] > '9')) {
            throw ApiError(400, "Month must use the YYYY-MM format.");
        }
    }
    const int monthNumber = std::stoi(month.substr(5, 2));
    if (monthNumber < 1 || monthNumber > 12) {
        throw ApiError(400, "Month must be between 01 and 12.");
    }
}

Json requestJson(const httplib::Request& request) {
    try {
        const Json body = Json::parse(request.body);
        if (!body.is_object()) {
            throw ApiError(400, "The request body must be a JSON object.");
        }
        return body;
    } catch (const nlohmann::json::parse_error&) {
        throw ApiError(400, "The request body contains invalid JSON.");
    }
}

void bindText(sqlite3_stmt* statement, int index, const std::string& value) {
    if (sqlite3_bind_text(statement, index, value.c_str(), -1, SQLITE_TRANSIENT) != SQLITE_OK) {
        throw std::runtime_error("Could not bind database text value.");
    }
}

void bindNumber(sqlite3_stmt* statement, int index, double value) {
    if (sqlite3_bind_double(statement, index, value) != SQLITE_OK) {
        throw std::runtime_error("Could not bind database numeric value.");
    }
}

void bindInteger(sqlite3_stmt* statement, int index, sqlite3_int64 value) {
    if (sqlite3_bind_int64(statement, index, value) != SQLITE_OK) {
        throw std::runtime_error("Could not bind database integer value.");
    }
}

void bindNull(sqlite3_stmt* statement, int index) {
    if (sqlite3_bind_null(statement, index) != SQLITE_OK) {
        throw std::runtime_error("Could not bind database null value.");
    }
}

void bindOptionalNumber(sqlite3_stmt* statement, int index, const std::optional<double>& value) {
    if (!value) {
        bindNull(statement, index);
        return;
    }
    if (sqlite3_bind_double(statement, index, *value) != SQLITE_OK) {
        throw std::runtime_error("Could not bind database numeric value.");
    }
}

void finishStatement(sqlite3_stmt* statement, sqlite3* database) {
    if (sqlite3_step(statement) != SQLITE_DONE) {
        throw std::runtime_error(sqlite3_errmsg(database));
    }
}

double roundMoney(double value) {
    return std::round(value * 100.0) / 100.0;
}

Json tariffJson() {
    return Json{
        {"slabs", Json::array({
            {{"range", "0-50"}, {"rate", firstSlabRate}},
            {{"range", "51-150"}, {"rate", secondSlabRate}},
            {{"range", "151-300"}, {"rate", thirdSlabRate}},
            {{"range", "Above 300"}, {"rate", fourthSlabRate}}})},
        {"fixedCharge", fixedCharge},
        {"electricityDutyPercent", electricityDutyRate * 100.0},
        {"otherCharges", otherCharges}};
}

Bill calculateBill(double units) {
    const double first = std::min(units, 50.0);
    const double second = std::min(std::max(units - 50.0, 0.0), 100.0);
    const double third = std::min(std::max(units - 150.0, 0.0), 150.0);
    const double fourth = std::max(units - 300.0, 0.0);

    Json slabs = Json::array({
        {{"range", "0-50"}, {"units", first}, {"rate", firstSlabRate}, {"amount", roundMoney(first * firstSlabRate)}},
        {{"range", "51-150"}, {"units", second}, {"rate", secondSlabRate}, {"amount", roundMoney(second * secondSlabRate)}},
        {{"range", "151-300"}, {"units", third}, {"rate", thirdSlabRate}, {"amount", roundMoney(third * thirdSlabRate)}},
        {{"range", "Above 300"}, {"units", fourth}, {"rate", fourthSlabRate}, {"amount", roundMoney(fourth * fourthSlabRate)}}});

    double energy = 0;
    for (const auto& slab : slabs) {
        energy += slab.at("amount").get<double>();
    }
    energy = roundMoney(energy);
    const double fixed = fixedCharge;
    const double duty = roundMoney(energy * electricityDutyRate);
    const double other = otherCharges;
    const double total = roundMoney(energy + fixed + duty + other);
    return Bill{units, energy, fixed, duty, other, total, std::move(slabs)};
}

Json billJson(const Bill& bill) {
    return Json{
        {"units", bill.units},
        {"slabs", bill.slabs},
        {"energyCharge", bill.energy},
        {"fixedCharge", bill.fixed},
        {"electricityDuty", bill.duty},
        {"otherCharges", bill.other},
        {"totalBill", bill.total}};
}

void upsertConsumer(const Database& database, const Consumer& consumer) {
    auto statement = database.prepare(
        "INSERT INTO consumers (consumer_id, consumer_name, meter_number) VALUES (?, ?, ?) "
        "ON CONFLICT(consumer_id) DO UPDATE SET "
        "consumer_name = excluded.consumer_name, meter_number = excluded.meter_number");
    bindText(statement.get(), 1, consumer.id);
    bindText(statement.get(), 2, consumer.name);
    bindText(statement.get(), 3, consumer.meter);
    finishStatement(statement.get(), database.handle());
}

std::string columnText(sqlite3_stmt* statement, int column) {
    const unsigned char* text = sqlite3_column_text(statement, column);
    return text ? reinterpret_cast<const char*>(text) : "";
}

Json recordJson(sqlite3_stmt* statement) {
    Json percentage = nullptr;
    if (sqlite3_column_type(statement, 7) != SQLITE_NULL) {
        percentage = sqlite3_column_double(statement, 7);
    }
    return Json{
        {"recordId", sqlite3_column_int64(statement, 0)},
        {"consumerId", columnText(statement, 1)},
        {"month", columnText(statement, 2)},
        {"currentUnits", sqlite3_column_double(statement, 3)},
        {"previousUnits", sqlite3_column_double(statement, 4)},
        {"difference", sqlite3_column_double(statement, 5)},
        {"average", sqlite3_column_double(statement, 6)},
        {"percentageChange", percentage},
        {"createdAt", columnText(statement, 8)}};
}

Json findRecord(const Database& database, sqlite3_int64 recordId) {
    auto statement = database.prepare(
        "SELECT record_id, consumer_id, month, current_units, previous_units, difference, "
        "average, percentage_change, created_at FROM consumption_records WHERE record_id = ?");
    bindInteger(statement.get(), 1, recordId);
    const int result = sqlite3_step(statement.get());
    if (result == SQLITE_DONE) {
        throw ApiError(404, "Consumption record was not found.");
    }
    if (result != SQLITE_ROW) {
        throw std::runtime_error(sqlite3_errmsg(database.handle()));
    }
    return recordJson(statement.get());
}

Json listConsumption(const Database& database, const std::optional<std::string>& consumerId) {
    const std::string sql =
        "SELECT record_id, consumer_id, month, current_units, previous_units, difference, "
        "average, percentage_change, created_at FROM consumption_records "
        + std::string(consumerId ? "WHERE consumer_id = ? " : "")
        + "ORDER BY month DESC, record_id DESC";
    auto statement = database.prepare(sql);
    if (consumerId) {
        bindText(statement.get(), 1, *consumerId);
    }

    Json records = Json::array();
    int result = SQLITE_OK;
    while ((result = sqlite3_step(statement.get())) == SQLITE_ROW) {
        records.push_back(recordJson(statement.get()));
    }
    if (result != SQLITE_DONE) {
        throw std::runtime_error(sqlite3_errmsg(database.handle()));
    }
    return records;
}

std::optional<std::string> queryConsumerId(const httplib::Request& request) {
    if (!request.has_param("consumerId")) {
        return std::nullopt;
    }
    const std::string id = trim(request.get_param_value("consumerId"));
    if (id.empty()) {
        return std::nullopt;
    }
    if (id.size() > 64) {
        throw ApiError(400, "Consumer ID is too long.");
    }
    return id;
}

std::optional<Json> latestConsumption(const Database& database, const std::string& consumerId) {
    auto statement = database.prepare(
        "SELECT record_id, consumer_id, month, current_units, previous_units, difference, "
        "average, percentage_change, created_at FROM consumption_records "
        "WHERE consumer_id = ? ORDER BY month DESC LIMIT 1");
    bindText(statement.get(), 1, consumerId);
    const int result = sqlite3_step(statement.get());
    if (result == SQLITE_DONE) {
        return std::nullopt;
    }
    if (result != SQLITE_ROW) {
        throw std::runtime_error(sqlite3_errmsg(database.handle()));
    }
    return recordJson(statement.get());
}

Json analysisJson(const Json& records) {
    double total = 0;
    double average = 0;
    Json highest = nullptr;
    Json lowest = nullptr;
    Json monthly = Json::array();

    struct MonthTotal {
        double units = 0;
        double difference = 0;
    };
    std::map<std::string, MonthTotal> totalsByMonth;
    for (const auto& record : records) {
        const std::string month = record.at("month").get<std::string>();
        auto& monthTotal = totalsByMonth[month];
        monthTotal.units += record.at("currentUnits").get<double>();
        monthTotal.difference += record.at("difference").get<double>();
    }

    for (const auto& [month, values] : totalsByMonth) {
        total += values.units;
        monthly.push_back({
            {"month", month},
            {"units", roundMoney(values.units)},
            {"difference", roundMoney(values.difference)}});
        if (highest.is_null() || values.units > highest.at("units").get<double>()) {
            highest = Json{{"month", month}, {"units", roundMoney(values.units)}};
        }
        if (lowest.is_null() || values.units < lowest.at("units").get<double>()) {
            lowest = Json{{"month", month}, {"units", roundMoney(values.units)}};
        }
    }

    if (!monthly.empty()) {
        average = total / static_cast<double>(monthly.size());
    }

    return Json{
        {"recordCount", records.size()},
        {"monthCount", monthly.size()},
        {"totalConsumption", roundMoney(total)},
        {"averageMonthlyConsumption", roundMoney(average)},
        {"highestMonth", highest},
        {"lowestMonth", lowest},
        {"monthly", monthly},
        {"records", records}};
}

void respondJson(httplib::Response& response, int status, const Json& body) {
    response.status = status;
    response.set_header("Access-Control-Allow-Origin", "*");
    response.set_header("Access-Control-Allow-Methods", "GET, POST, DELETE, OPTIONS");
    response.set_header("Access-Control-Allow-Headers", "Content-Type");
    response.set_content(body.dump(), "application/json; charset=utf-8");
}

template <typename Handler>
auto apiHandler(Handler handler) {
    return [handler = std::move(handler)](
               const httplib::Request& request,
               httplib::Response& response) {
        try {
            handler(request, response);
        } catch (const ApiError& error) {
            respondJson(response, error.status(), Json{{"error", error.what()}});
        } catch (const std::exception& error) {
            std::cerr << "API request failed: " << error.what() << '\n';
            respondJson(response, 500, Json{{"error", "The server could not complete the request."}});
        }
    };
}

Json calculateBillResponse(const Database& database, const Consumer& consumer, double units) {
    const Bill bill = calculateBill(units);
    const auto previousRecord = latestConsumption(database, consumer.id);
    Json response{
        {"consumer", {
            {"consumerId", consumer.id},
            {"consumerName", consumer.name},
            {"meterNumber", consumer.meter}}},
        {"bill", billJson(bill)},
        {"previousMonthUnits", nullptr},
        {"consumptionDifference", nullptr},
        {"averageMonthlyUsage", nullptr}};

    if (previousRecord) {
        response["previousMonthUnits"] = previousRecord->at("currentUnits");
        response["consumptionDifference"] = previousRecord->at("difference");
        response["averageMonthlyUsage"] = previousRecord->at("average");
    }
    return response;
}

Json saveBill(const Database& database, const Consumer& consumer, double units) {
    const Bill bill = calculateBill(units);
    upsertConsumer(database, consumer);

    auto statement = database.prepare(
        "INSERT INTO bill_records (consumer_id, units_consumed, energy_charge, fixed_charge, "
        "electricity_duty, other_charges, total_bill) VALUES (?, ?, ?, ?, ?, ?, ?)");
    bindText(statement.get(), 1, consumer.id);
    bindNumber(statement.get(), 2, bill.units);
    bindNumber(statement.get(), 3, bill.energy);
    bindNumber(statement.get(), 4, bill.fixed);
    bindNumber(statement.get(), 5, bill.duty);
    bindNumber(statement.get(), 6, bill.other);
    bindNumber(statement.get(), 7, bill.total);
    finishStatement(statement.get(), database.handle());

    const sqlite3_int64 billId = sqlite3_last_insert_rowid(database.handle());
    auto select = database.prepare(
        "SELECT bill_id, units_consumed, energy_charge, fixed_charge, electricity_duty, "
        "other_charges, total_bill, created_at FROM bill_records WHERE bill_id = ?");
    bindInteger(select.get(), 1, billId);
    if (sqlite3_step(select.get()) != SQLITE_ROW) {
        throw std::runtime_error("Saved bill could not be retrieved.");
    }

    return Json{
        {"billId", sqlite3_column_int64(select.get(), 0)},
        {"consumerId", consumer.id},
        {"consumerName", consumer.name},
        {"meterNumber", consumer.meter},
        {"units", sqlite3_column_double(select.get(), 1)},
        {"energyCharge", sqlite3_column_double(select.get(), 2)},
        {"fixedCharge", sqlite3_column_double(select.get(), 3)},
        {"electricityDuty", sqlite3_column_double(select.get(), 4)},
        {"otherCharges", sqlite3_column_double(select.get(), 5)},
        {"totalBill", sqlite3_column_double(select.get(), 6)},
        {"createdAt", columnText(select.get(), 7)}};
}

Json listBills(const Database& database, const std::optional<std::string>& consumerId) {
    const std::string sql =
        "SELECT b.bill_id, b.consumer_id, c.consumer_name, c.meter_number, b.units_consumed, "
        "b.energy_charge, b.fixed_charge, b.electricity_duty, b.other_charges, b.total_bill, "
        "b.created_at FROM bill_records b JOIN consumers c ON c.consumer_id = b.consumer_id "
        + std::string(consumerId ? "WHERE b.consumer_id = ? " : "")
        + "ORDER BY b.bill_id DESC";
    auto statement = database.prepare(sql);
    if (consumerId) {
        bindText(statement.get(), 1, *consumerId);
    }

    Json bills = Json::array();
    int result = SQLITE_OK;
    while ((result = sqlite3_step(statement.get())) == SQLITE_ROW) {
        bills.push_back({
            {"billId", sqlite3_column_int64(statement.get(), 0)},
            {"consumerId", columnText(statement.get(), 1)},
            {"consumerName", columnText(statement.get(), 2)},
            {"meterNumber", columnText(statement.get(), 3)},
            {"units", sqlite3_column_double(statement.get(), 4)},
            {"energyCharge", sqlite3_column_double(statement.get(), 5)},
            {"fixedCharge", sqlite3_column_double(statement.get(), 6)},
            {"electricityDuty", sqlite3_column_double(statement.get(), 7)},
            {"otherCharges", sqlite3_column_double(statement.get(), 8)},
            {"totalBill", sqlite3_column_double(statement.get(), 9)},
            {"createdAt", columnText(statement.get(), 10)}});
    }
    if (result != SQLITE_DONE) {
        throw std::runtime_error(sqlite3_errmsg(database.handle()));
    }
    return bills;
}

std::vector<double> historicalUnits(const Database& database, const std::string& consumerId) {
    auto statement = database.prepare(
        "SELECT current_units FROM consumption_records WHERE consumer_id = ? "
        "ORDER BY month DESC LIMIT 6");
    bindText(statement.get(), 1, consumerId);

    std::vector<double> values;
    int result = SQLITE_OK;
    while ((result = sqlite3_step(statement.get())) == SQLITE_ROW) {
        values.push_back(sqlite3_column_double(statement.get(), 0));
    }
    if (result != SQLITE_DONE) {
        throw std::runtime_error(sqlite3_errmsg(database.handle()));
    }
    std::reverse(values.begin(), values.end());
    return values;
}

double predictUnits(const std::vector<double>& values) {
    if (values.empty()) {
        throw ApiError(422, "Add at least one consumption record to use historical prediction.");
    }
    if (values.size() == 1) {
        return roundMoney(values.front());
    }

    const double count = static_cast<double>(values.size());
    double sumX = 0;
    double sumY = 0;
    double sumXY = 0;
    double sumXX = 0;
    for (std::size_t index = 0; index < values.size(); ++index) {
        const double x = static_cast<double>(index);
        sumX += x;
        sumY += values[index];
        sumXY += x * values[index];
        sumXX += x * x;
    }

    const double denominator = count * sumXX - sumX * sumX;
    const double slope = denominator == 0 ? 0 : (count * sumXY - sumX * sumY) / denominator;
    const double intercept = (sumY - slope * sumX) / count;
    return roundMoney(std::max(0.0, intercept + slope * count));
}

int main() {
    try {
        const std::string databasePath = environmentValue("ELECTRICITY_DB", "data/electricity.db");
        const std::string frontendDirectory = environmentValue("FRONTEND_DIR", "frontend");
        const int port = std::stoi(environmentValue("PORT", "8080"));
        const bool requireAuth = environmentFlag("REQUIRE_AUTH", false);
        const std::string username = environmentValue("APP_USERNAME", "");
        const std::string password = environmentValue("APP_PASSWORD", "");
        if (requireAuth && (username.empty() || password.empty())) {
            throw std::runtime_error("REQUIRE_AUTH is enabled but APP_USERNAME or APP_PASSWORD is missing.");
        }
        if (requireAuth && username.find(':') != std::string::npos) {
            throw std::runtime_error("APP_USERNAME cannot contain a colon when Basic Auth is enabled.");
        }
        const std::string expectedAuthorization = requireAuth
            ? "Basic " + base64Encode(username + ":" + password)
            : "";
        Database database(databasePath);
        httplib::Server server;

        server.set_payload_max_length(1024 * 1024);
        server.set_pre_routing_handler([requireAuth, expectedAuthorization](
                                           const httplib::Request& request,
                                           httplib::Response& response) {
            if (!requireAuth || request.path == "/api/health" || constantTimeEqual(
                    request.get_header_value("Authorization"),
                    expectedAuthorization)) {
                return httplib::Server::HandlerResponse::Unhandled;
            }
            response.status = 401;
            response.set_header("WWW-Authenticate", "Basic realm=\"Voltwise\", charset=\"UTF-8\"");
            response.set_content(
                R"({"error":"Authentication required."})",
                "application/json; charset=utf-8");
            return httplib::Server::HandlerResponse::Handled;
        });
        server.Options(R"(/api/.*)", [](const httplib::Request&, httplib::Response& response) {
            response.set_header("Access-Control-Allow-Origin", "*");
            response.set_header("Access-Control-Allow-Methods", "GET, POST, DELETE, OPTIONS");
            response.set_header("Access-Control-Allow-Headers", "Content-Type");
            response.status = 204;
        });

        server.Get("/api/health", apiHandler([](const httplib::Request&, httplib::Response& response) {
            respondJson(response, 200, Json{{"status", "ok"}});
        }));

        server.Get("/api/tariff", apiHandler([](const httplib::Request&, httplib::Response& response) {
            respondJson(response, 200, tariffJson());
        }));

        server.Get("/api/consumption", apiHandler([&](const httplib::Request& request, httplib::Response& response) {
            std::lock_guard<std::mutex> lock(databaseMutex);
            respondJson(response, 200, Json{{"records", listConsumption(database, queryConsumerId(request))}});
        }));

        server.Post("/api/consumption", apiHandler([&](const httplib::Request& request, httplib::Response& response) {
            const Json body = requestJson(request);
            const Consumer consumer = parseConsumer(body);
            const std::string month = requiredString(body, "month", 7);
            validateMonth(month);
            const double currentUnits = requiredNumber(body, "currentUnits");
            const double previousUnits = requiredNumber(body, "previousUnits");
            const double difference = currentUnits - previousUnits;
            const double average = (currentUnits + previousUnits) / 2.0;
            if (previousUnits > 0 && !std::isfinite(difference / previousUnits * 100.0)) {
                throw ApiError(400, "Percentage change is too large to calculate. Check the entered units.");
            }
            const std::optional<double> percentage = previousUnits == 0
                ? std::nullopt
                : std::optional<double>(difference / previousUnits * 100.0);

            std::lock_guard<std::mutex> lock(databaseMutex);
            Transaction transaction(database);
            upsertConsumer(database, consumer);
            auto statement = database.prepare(
                "INSERT INTO consumption_records "
                "(consumer_id, month, current_units, previous_units, difference, average, percentage_change) "
                "VALUES (?, ?, ?, ?, ?, ?, ?)");
            bindText(statement.get(), 1, consumer.id);
            bindText(statement.get(), 2, month);
            bindNumber(statement.get(), 3, currentUnits);
            bindNumber(statement.get(), 4, previousUnits);
            bindNumber(statement.get(), 5, difference);
            bindNumber(statement.get(), 6, average);
            bindOptionalNumber(statement.get(), 7, percentage);
            const int insertResult = sqlite3_step(statement.get());
            if (insertResult != SQLITE_DONE) {
                const int extendedCode = sqlite3_extended_errcode(database.handle());
                if (extendedCode == SQLITE_CONSTRAINT_UNIQUE || extendedCode == SQLITE_CONSTRAINT_PRIMARYKEY) {
                    throw ApiError(409, "A reading for this consumer and month already exists.");
                }
                throw std::runtime_error(sqlite3_errmsg(database.handle()));
            }
            const sqlite3_int64 recordId = sqlite3_last_insert_rowid(database.handle());
            const Json record = findRecord(database, recordId);
            transaction.commit();
            respondJson(response, 201, Json{{"message", "Data saved successfully."}, {"record", record}});
        }));

        server.Delete(R"(/api/consumption/([0-9]+))", apiHandler([&](const httplib::Request& request, httplib::Response& response) {
            const sqlite3_int64 recordId = std::stoll(request.matches[1].str());
            const auto consumerId = queryConsumerId(request);
            std::lock_guard<std::mutex> lock(databaseMutex);
            auto statement = database.prepare(
                "DELETE FROM consumption_records WHERE record_id = ? "
                "AND (? IS NULL OR consumer_id = ?)");
            bindInteger(statement.get(), 1, recordId);
            if (consumerId) {
                bindText(statement.get(), 2, *consumerId);
                bindText(statement.get(), 3, *consumerId);
            } else {
                bindNull(statement.get(), 2);
                bindNull(statement.get(), 3);
            }
            finishStatement(statement.get(), database.handle());
            if (sqlite3_changes(database.handle()) == 0) {
                throw ApiError(404, "Consumption record was not found.");
            }
            respondJson(response, 200, Json{{"message", "Consumption record deleted."}});
        }));

        server.Get("/api/analysis", apiHandler([&](const httplib::Request& request, httplib::Response& response) {
            std::lock_guard<std::mutex> lock(databaseMutex);
            const Json records = listConsumption(database, queryConsumerId(request));
            respondJson(response, 200, analysisJson(records));
        }));

        server.Post("/api/bills/calculate", apiHandler([&](const httplib::Request& request, httplib::Response& response) {
            const Json body = requestJson(request);
            const Consumer consumer = parseConsumer(body);
            const double units = requiredNumber(body, "units");
            std::lock_guard<std::mutex> lock(databaseMutex);
            respondJson(response, 200, calculateBillResponse(database, consumer, units));
        }));

        server.Post("/api/bills", apiHandler([&](const httplib::Request& request, httplib::Response& response) {
            const Json body = requestJson(request);
            const Consumer consumer = parseConsumer(body);
            const double units = requiredNumber(body, "units");
            std::lock_guard<std::mutex> lock(databaseMutex);
            Transaction transaction(database);
            const Json bill = saveBill(database, consumer, units);
            transaction.commit();
            respondJson(response, 201, Json{{"message", "Bill saved to history."}, {"bill", bill}});
        }));

        server.Get("/api/bills", apiHandler([&](const httplib::Request& request, httplib::Response& response) {
            std::lock_guard<std::mutex> lock(databaseMutex);
            respondJson(response, 200, Json{{"bills", listBills(database, queryConsumerId(request))}});
        }));

        server.Post("/api/prediction", apiHandler([&](const httplib::Request& request, httplib::Response& response) {
            const Json body = requestJson(request);
            const auto consumerId = optionalString(body, "consumerId", 64);
            const auto manualUnits = optionalNumber(body, "units");
            double predictedUnits = 0;
            std::string method;

            if (manualUnits) {
                predictedUnits = *manualUnits;
                method = "Manual user-entered estimate";
            } else {
                if (!consumerId) {
                    throw ApiError(400, "Enter predicted units or a consumer ID with saved history.");
                }
                std::lock_guard<std::mutex> lock(databaseMutex);
                const std::vector<double> values = historicalUnits(database, *consumerId);
                predictedUnits = predictUnits(values);
                method = values.size() == 1
                    ? "Most recent month baseline (one historical record)"
                    : "Linear trend over the latest " + std::to_string(values.size()) + " months";
                const Bill bill = calculateBill(predictedUnits);
                respondJson(response, 200, Json{
                    {"isEstimate", true},
                    {"predictionMethod", method},
                    {"historicalMonthsUsed", values.size()},
                    {"predictedUnits", predictedUnits},
                    {"bill", billJson(bill)}});
                return;
            }

            const Bill bill = calculateBill(predictedUnits);
            respondJson(response, 200, Json{
                {"isEstimate", true},
                {"predictionMethod", method},
                {"historicalMonthsUsed", 0},
                {"predictedUnits", predictedUnits},
                {"bill", billJson(bill)}});
        }));

        if (!server.set_mount_point("/", frontendDirectory.c_str())) {
            throw std::runtime_error("Could not mount frontend directory: " + frontendDirectory);
        }

        std::cout << "Electricity system running at http://localhost:" << port << '\n';
        if (!server.listen("0.0.0.0", port)) {
            throw std::runtime_error("Could not start HTTP server on port " + std::to_string(port));
        }
    } catch (const std::exception& error) {
        std::cerr << "Startup failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
