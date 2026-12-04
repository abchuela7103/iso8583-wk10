#include "database.hpp"

#include <cctype>
#include <limits>
#include <utility>

namespace payment_gateway {

namespace {

std::string sqlite_error_message(sqlite3* db, const char* fallback) {
    if (db != nullptr) {
        const char* msg = sqlite3_errmsg(db);
        if (msg != nullptr) {
            return std::string(msg);
        }
    }
    return std::string(fallback);
}

bool has_trailing_sql(const char* tail) {
    if (tail == nullptr) {
        return false;
    }
    for (const char* p = tail; *p != '\0'; ++p) {
        unsigned char ch = static_cast<unsigned char>(*p);
        if (!std::isspace(ch) && *p != ';') {
            return true;
        }
    }
    return false;
}

int checked_sql_length(std::size_t len, const char* context) {
    if (len > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        throw DatabaseError(context);
    }
    return static_cast<int>(len);
}

} // namespace

Database::Database(const std::string& filename) {
    const int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
    const int rc = sqlite3_open_v2(filename.c_str(), &db_, flags, nullptr);
    if (rc != SQLITE_OK) {
        std::string err = sqlite_error_message(db_, "Failed to open SQLite database");
        if (db_ != nullptr) {
            sqlite3_close(db_);
            db_ = nullptr;
        }
        throw DatabaseError(err);
    }

    if (sqlite3_busy_timeout(db_, 5000) != SQLITE_OK) {
        std::string err = sqlite_error_message(db_, "Failed to configure SQLite busy timeout");
        sqlite3_close(db_);
        db_ = nullptr;
        throw DatabaseError(err);
    }

    try {
        execute_trusted("PRAGMA foreign_keys = ON;");
    } catch (...) {
        sqlite3_close(db_);
        db_ = nullptr;
        throw;
    }
}

Database::~Database() noexcept {
    if (db_ != nullptr) {
        sqlite3_close(db_);
        db_ = nullptr;
    }
}

Statement Database::prepare(const std::string& sql) {
    if (db_ == nullptr) {
        throw DatabaseError("Cannot prepare statement on closed database");
    }
    const int sql_len = checked_sql_length(sql.size(), "SQL statement exceeds maximum length");
    sqlite3_stmt* raw_stmt = nullptr;
    const char* tail = nullptr;
    const int rc = sqlite3_prepare_v2(db_, sql.data(), sql_len, &raw_stmt, &tail);
    if (rc != SQLITE_OK) {
        if (raw_stmt != nullptr) {
            sqlite3_finalize(raw_stmt);
        }
        throw DatabaseError(sqlite_error_message(db_, "Failed to prepare SQL statement"));
    }
    if (has_trailing_sql(tail)) {
        if (raw_stmt != nullptr) {
            sqlite3_finalize(raw_stmt);
        }
        throw DatabaseError("Multiple SQL statements are not permitted in prepare()");
    }
    if (raw_stmt == nullptr) {
        throw DatabaseError("Empty SQL statement cannot be executed");
    }
    return Statement(raw_stmt);
}

void Database::execute_trusted(const std::string& sql) {
    if (db_ == nullptr) {
        throw DatabaseError("Cannot execute SQL on closed database");
    }
    char* errmsg = nullptr;
    const int rc = sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, &errmsg);
    if (rc != SQLITE_OK) {
        std::string err = (errmsg != nullptr)
            ? std::string(errmsg)
            : sqlite_error_message(db_, "sqlite3_exec failed");
        if (errmsg != nullptr) {
            sqlite3_free(errmsg);
        }
        throw DatabaseError(err);
    }
}

Transaction Database::begin_transaction() {
    execute_trusted("BEGIN IMMEDIATE;");
    return Transaction(*this);
}

std::int64_t Database::last_insert_id() const {
    if (db_ == nullptr) {
        throw DatabaseError("Cannot get last insert id on closed database");
    }
    return static_cast<std::int64_t>(sqlite3_last_insert_rowid(db_));
}

int Database::changes() const {
    if (db_ == nullptr) {
        throw DatabaseError("Cannot get changes count on closed database");
    }
    return sqlite3_changes(db_);
}

Statement::Statement(sqlite3_stmt* statement) noexcept : statement_(statement) {}

Statement::~Statement() noexcept {
    if (statement_ != nullptr) {
        sqlite3_finalize(statement_);
        statement_ = nullptr;
    }
}

Statement::Statement(Statement&& other) noexcept : statement_(other.statement_) {
    other.statement_ = nullptr;
}

Statement& Statement::operator=(Statement&& other) noexcept {
    if (this != &other) {
        if (statement_ != nullptr) {
            sqlite3_finalize(statement_);
        }
        statement_ = other.statement_;
        other.statement_ = nullptr;
    }
    return *this;
}

void Statement::bind(int index, std::int64_t value) {
    if (statement_ == nullptr) {
        throw DatabaseError("Cannot bind on uninitialized statement");
    }
    if (index < 1) {
        throw DatabaseError("SQLite parameter index must be >= 1");
    }
    const int rc = sqlite3_bind_int64(statement_, index, static_cast<sqlite3_int64>(value));
    if (rc != SQLITE_OK) {
        throw DatabaseError(sqlite_error_message(sqlite3_db_handle(statement_), "Failed to bind int64 parameter"));
    }
}

void Statement::bind(int index, std::string_view value) {
    if (statement_ == nullptr) {
        throw DatabaseError("Cannot bind on uninitialized statement");
    }
    if (index < 1) {
        throw DatabaseError("SQLite parameter index must be >= 1");
    }
    const int len = checked_sql_length(value.size(), "Bound text parameter exceeds maximum length");
    const char* ptr = value.empty() ? "" : value.data();
    const int rc = sqlite3_bind_text(statement_, index, ptr, len, SQLITE_TRANSIENT);
    if (rc != SQLITE_OK) {
        throw DatabaseError(sqlite_error_message(sqlite3_db_handle(statement_), "Failed to bind text parameter"));
    }
}

void Statement::bind_null(int index) {
    if (statement_ == nullptr) {
        throw DatabaseError("Cannot bind NULL on uninitialized statement");
    }
    if (index < 1) {
        throw DatabaseError("SQLite parameter index must be >= 1");
    }
    const int rc = sqlite3_bind_null(statement_, index);
    if (rc != SQLITE_OK) {
        throw DatabaseError(sqlite_error_message(sqlite3_db_handle(statement_), "Failed to bind NULL parameter"));
    }
}

void Statement::bind(std::string_view name, std::int64_t value) {
    if (statement_ == nullptr) {
        throw DatabaseError("Cannot bind named parameter on uninitialized statement");
    }
    std::string param_name(name);
    const int idx = sqlite3_bind_parameter_index(statement_, param_name.c_str());
    if (idx <= 0) {
        throw DatabaseError("Unknown named SQL parameter: " + param_name);
    }
    bind(idx, value);
}

void Statement::bind(std::string_view name, std::string_view value) {
    if (statement_ == nullptr) {
        throw DatabaseError("Cannot bind named parameter on uninitialized statement");
    }
    std::string param_name(name);
    const int idx = sqlite3_bind_parameter_index(statement_, param_name.c_str());
    if (idx <= 0) {
        throw DatabaseError("Unknown named SQL parameter: " + param_name);
    }
    bind(idx, value);
}

bool Statement::step() {
    if (statement_ == nullptr) {
        throw DatabaseError("Cannot step uninitialized statement");
    }
    const int rc = sqlite3_step(statement_);
    if (rc == SQLITE_ROW) {
        return true;
    }
    if (rc == SQLITE_DONE) {
        return false;
    }
    throw DatabaseError(sqlite_error_message(sqlite3_db_handle(statement_), "sqlite3_step failed"));
}

std::int64_t Statement::column_int64(int column) const {
    if (statement_ == nullptr) {
        throw DatabaseError("Cannot read column from uninitialized statement");
    }
    if (column < 0 || column >= sqlite3_column_count(statement_)) {
        throw DatabaseError("Column index out of range");
    }
    return static_cast<std::int64_t>(sqlite3_column_int64(statement_, column));
}

std::string Statement::column_text(int column) const {
    if (statement_ == nullptr) {
        throw DatabaseError("Cannot read column from uninitialized statement");
    }
    if (column < 0 || column >= sqlite3_column_count(statement_)) {
        throw DatabaseError("Column index out of range");
    }
    if (column_is_null(column)) {
        return {};
    }
    const unsigned char* text = sqlite3_column_text(statement_, column);
    const int bytes = sqlite3_column_bytes(statement_, column);
    if (text == nullptr || bytes <= 0) {
        return {};
    }
    return std::string(reinterpret_cast<const char*>(text), static_cast<std::size_t>(bytes));
}

bool Statement::column_is_null(int column) const {
    if (statement_ == nullptr) {
        throw DatabaseError("Cannot inspect column on uninitialized statement");
    }
    if (column < 0 || column >= sqlite3_column_count(statement_)) {
        throw DatabaseError("Column index out of range");
    }
    return sqlite3_column_type(statement_, column) == SQLITE_NULL;
}

void Statement::reset() {
    if (statement_ == nullptr) {
        throw DatabaseError("Cannot reset uninitialized statement");
    }
    const int rc_reset = sqlite3_reset(statement_);
    if (rc_reset != SQLITE_OK) {
        throw DatabaseError(sqlite_error_message(sqlite3_db_handle(statement_), "sqlite3_reset failed"));
    }
    const int rc_clear = sqlite3_clear_bindings(statement_);
    if (rc_clear != SQLITE_OK) {
        throw DatabaseError(sqlite_error_message(sqlite3_db_handle(statement_), "sqlite3_clear_bindings failed"));
    }
}

Transaction::Transaction(Database& database) : database_(&database), active_(true) {}

Transaction::~Transaction() noexcept {
    if (active_ && database_ != nullptr && database_->db_ != nullptr) {
        char* errmsg = nullptr;
        if (sqlite3_exec(database_->db_, "ROLLBACK;", nullptr, nullptr, &errmsg) == SQLITE_OK) {
            active_ = false;
        }
        if (errmsg != nullptr) {
            sqlite3_free(errmsg);
        }
    }
}

Transaction::Transaction(Transaction&& other) noexcept
    : database_(other.database_), active_(other.active_) {
    other.database_ = nullptr;
    other.active_ = false;
}

Transaction& Transaction::operator=(Transaction&& other) noexcept {
    if (this != &other) {
        if (active_ && database_ != nullptr && database_->db_ != nullptr) {
            char* errmsg = nullptr;
            sqlite3_exec(database_->db_, "ROLLBACK;", nullptr, nullptr, &errmsg);
            if (errmsg != nullptr) {
                sqlite3_free(errmsg);
            }
        }
        database_ = other.database_;
        active_ = other.active_;
        other.database_ = nullptr;
        other.active_ = false;
    }
    return *this;
}

void Transaction::commit() {
    if (!active_ || database_ == nullptr) {
        throw DatabaseError("Transaction is not active");
    }
    database_->execute_trusted("COMMIT;");
    active_ = false;
}

void Transaction::rollback() {
    if (!active_ || database_ == nullptr) {
        throw DatabaseError("Transaction is not active");
    }
    database_->execute_trusted("ROLLBACK;");
    active_ = false;
}

} // namespace payment_gateway