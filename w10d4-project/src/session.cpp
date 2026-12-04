#include "session.hpp"
#include "logger.hpp"
#include "iso8583_parser.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unistd.h>

namespace payment_gateway {

namespace {

std::string utc_iso8601_now() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm utc_tm{};
    gmtime_r(&tt, &utc_tm);
    std::ostringstream oss;
    oss << std::put_time(&utc_tm, "%Y-%m-%dT%H:%M:%SZ");
    return oss.str();
}

int current_utc_year() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm utc_tm{};
    gmtime_r(&tt, &utc_tm);
    return utc_tm.tm_year + 1900;
}

int current_utc_month() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm utc_tm{};
    gmtime_r(&tt, &utc_tm);
    return utc_tm.tm_mon + 1;
}

bool resolve_transaction_date(std::string_view de13, std::string& out_date) {
    if (de13.size() != 4) {
        return false;
    }
    for (char ch : de13) {
        if (ch < '0' || ch > '9') {
            return false;
        }
    }
    const int msg_month = (de13[0] - '0') * 10 + (de13[1] - '0');
    const int msg_day = (de13[2] - '0') * 10 + (de13[3] - '0');
    if (msg_month < 1 || msg_month > 12 || msg_day < 1 || msg_day > 31) {
        return false;
    }

    int year = current_utc_year();
    const int now_month = current_utc_month();
    if (now_month == 12 && msg_month == 1) {
        year += 1;
    } else if (now_month == 1 && msg_month == 12) {
        year -= 1;
    }

    std::ostringstream oss;
    oss << std::setfill('0') << std::setw(4) << year << '-'
        << std::setw(2) << msg_month << '-'
        << std::setw(2) << msg_day;
    out_date = oss.str();
    return true;
}

std::string trim_right_spaces(std::string_view sv) {
    while (!sv.empty() && sv.back() == ' ') {
        sv.remove_suffix(1);
    }
    return std::string(sv);
}

bool parse_amount_minor(std::string_view de4, std::int64_t& out_amount) {
    if (de4.empty()) {
        return false;
    }
    std::int64_t value = 0;
    for (char ch : de4) {
        if (ch < '0' || ch > '9') {
            return false;
        }
        value = value * 10 + (ch - '0');
    }
    out_amount = value;
    return true;
}

struct MessageMapping {
    bool is_financial = false;
    bool is_request = false;
    std::string_view operation;
};

MessageMapping classify_mti(std::string_view mti) {
    if (mti == "0100") return {true, true, "AUTHORIZATION"};
    if (mti == "0110") return {true, false, "AUTHORIZATION"};
    if (mti == "0200") return {true, true, "FINANCIAL"};
    if (mti == "0210") return {true, false, "FINANCIAL"};
    if (mti == "0220") return {true, true, "ADVICE"};
    if (mti == "0230") return {true, false, "ADVICE"};
    if (mti == "0420") return {true, true, "REVERSAL"};
    if (mti == "0430") return {true, false, "REVERSAL"};
    return {};
}

void persist_message(Database* db, const ParsedMessage& msg) {
    if (db == nullptr) {
        return;
    }
    const MessageMapping map = classify_mti(msg.mti);
    if (!map.is_financial) {
        return;
    }
    if (!msg.present[11] || !msg.present[37] || !msg.present[13]) {
        return;
    }

    const std::string_view stan = msg.fields[11];
    const std::string_view rrn = msg.fields[37];
    std::string tx_date;
    if (!resolve_transaction_date(msg.fields[13], tx_date)) {
        return;
    }

    auto tx = db->begin_transaction();

    if (map.is_request) {
        auto exists_st = db->prepare(
            "SELECT id FROM transactions "
            "WHERE stan = :stan AND rrn = :rrn "
            "AND transaction_date = :day AND operation = :op "
            "LIMIT 1;");
        exists_st.bind(":stan", stan);
        exists_st.bind(":rrn", rrn);
        exists_st.bind(":day", tx_date);
        exists_st.bind(":op", map.operation);

        if (!exists_st.step()) {
            const bool has_amount = msg.present[4];
            std::int64_t amount = 0;
            const bool valid_amount = has_amount && parse_amount_minor(msg.fields[4], amount);

            const std::string merchant = msg.present[42]
                ? trim_right_spaces(msg.fields[42])
                : std::string{};
            const std::string created = utc_iso8601_now();

            auto ins_st = db->prepare(
                "INSERT INTO transactions ("
                "stan, rrn, transaction_date, cardholder_ref, merchant_ref, "
                "operation, amount_minor, currency, status, outcome_code, "
                "created_at, completed_at"
                ") VALUES ("
                ":stan, :rrn, :day, :cardholder, :merchant, "
                ":op, :amount, :currency, 'PENDING', NULL, "
                ":created, NULL"
                ");");
            ins_st.bind(":stan", stan);
            ins_st.bind(":rrn", rrn);
            ins_st.bind(":day", tx_date);
            ins_st.bind_null(4);
            if (msg.present[42]) {
                ins_st.bind(":merchant", merchant);
            } else {
                ins_st.bind_null(5);
            }
            ins_st.bind(":op", map.operation);
            if (valid_amount) {
                ins_st.bind(":amount", amount);
            } else {
                ins_st.bind_null(7);
            }
            if (msg.present[49] && !msg.fields[49].empty()) {
                ins_st.bind(":currency", msg.fields[49]);
            } else {
                ins_st.bind_null(8);
            }
            ins_st.bind(":created", created);
            ins_st.step();
        }
    } else {
        const std::string outcome = msg.present[39] ? msg.fields[39] : std::string{};
        const std::string_view status = (outcome == "00") ? "APPROVED" : "DECLINED";
        const std::string completed = utc_iso8601_now();

        auto upd_st = db->prepare(
            "UPDATE transactions "
            "SET status = :status, outcome_code = :outcome, completed_at = :completed "
            "WHERE id = ("
            "  SELECT id FROM transactions "
            "  WHERE stan = :stan AND rrn = :rrn "
            "  AND transaction_date = :day AND operation = :op "
            "  AND status = 'PENDING' "
            "  ORDER BY id ASC LIMIT 1"
            ");");
        upd_st.bind(":status", status);
        if (msg.present[39] && !outcome.empty()) {
            upd_st.bind(":outcome", outcome);
        } else {
            upd_st.bind_null(2);
        }
        upd_st.bind(":completed", completed);
        upd_st.bind(":stan", stan);
        upd_st.bind(":rrn", rrn);
        upd_st.bind(":day", tx_date);
        upd_st.bind(":op", map.operation);
        upd_st.step();
    }

    tx.commit();
}

} // namespace

void Session::observe_frames(std::string& pending, const char* data, std::size_t size, const char* direction) {
    constexpr std::size_t header_size = 2;
    constexpr std::size_t max_frame_size = 65535;
    pending.append(data, size);
    static const Iso8583Parser parser{};
    while (pending.size() >= header_size) {
        const auto b0 = static_cast<unsigned char>(pending[0]);
        const auto b1 = static_cast<unsigned char>(pending[1]);
        const std::size_t length = (static_cast<std::size_t>(b0) << 8U) | b1;
        if (length == 0 || length > max_frame_size) {
            log(std::string(direction) + " invalid frame length");
            pending.clear();
            return;
        }
        if (pending.size() - header_size < length) {
            return;
        }
        const std::string payload = pending.substr(header_size, length);
        try {
            const auto message = parser.parse(payload);
            try {
                persist_message(db_, message);
            } catch (const std::exception& db_err) {
                log(std::string(direction) + " persistence error: " + db_err.what());
            }
            const auto count = std::count(message.present.begin(), message.present.end(), true);
            log(std::string(direction) + " ISO8583 MTI=" + message.mti + " fields=" + std::to_string(count));
        } catch (const ParseError& error) {
            log(std::string(direction) + " unparsed ISO8583 frame: " + error.what());
        }
        pending.erase(0, header_size + length);
    }
}

Session::Session(asio::io_context& io, tcp::endpoint destination, Database* db)
    : client_(io), authorizer_(io), destination_(destination), db_(db) {}

tcp::socket& Session::client() { return client_; }

void Session::start() {
    boost::system::error_code error;
    authorizer_.connect(destination_, error);
    if (error) {
        log("Authorizer connection failed: " + error.message());
        stop();
        return;
    }
    read_client();
    read_authorizer();
}

void Session::read_client() {
    auto self = shared_from_this();
    client_.async_read_some(asio::buffer(to_authorizer_), [self](const boost::system::error_code& error, std::size_t bytes) {
        if (self->stopped_) return;
        if (error == asio::error::eof) {
            self->client_eof_ = true;
            self->half_close(self->authorizer_);
            self->finish_if_done();
        } else if (error) {
            self->stop();
        } else {
            self->observe_frames(self->pending_requests_, self->to_authorizer_.data(), bytes, "request");
            asio::async_write(self->authorizer_, asio::buffer(self->to_authorizer_.data(), bytes), [self](const boost::system::error_code& write_error, std::size_t) {
                if (write_error) self->stop();
                else if (!self->stopped_) self->read_client();
            });
        }
    });
}

void Session::read_authorizer() {
    auto self = shared_from_this();
    authorizer_.async_read_some(asio::buffer(to_client_), [self](const boost::system::error_code& error, std::size_t bytes) {
        if (self->stopped_) return;
        if (error == asio::error::eof) {
            self->authorizer_eof_ = true;
            self->half_close(self->client_);
            self->finish_if_done();
        } else if (error) {
            self->stop();
        } else {
            self->observe_frames(self->pending_responses_, self->to_client_.data(), bytes, "response");
            asio::async_write(self->client_, asio::buffer(self->to_client_.data(), bytes), [self](const boost::system::error_code& write_error, std::size_t) {
                if (write_error) self->stop();
                else if (!self->stopped_) self->read_authorizer();
            });
        }
    });
}

void Session::half_close(tcp::socket& socket) {
    boost::system::error_code ignored;
    socket.shutdown(tcp::socket::shutdown_send, ignored);
}

void Session::finish_if_done() { if (client_eof_ && authorizer_eof_) stop(); }

void Session::stop() {
    if (stopped_) return;
    stopped_ = true;
    boost::system::error_code ignored;
    client_.close(ignored);
    authorizer_.close(ignored);
}

void serve_client(tcp::socket::native_handle_type fd, tcp::endpoint destination) {
    try {
        std::unique_ptr<Database> db;
        if (const char* db_path = std::getenv("ISO8583_DB_PATH"); db_path != nullptr && *db_path != '\0') {
            try {
                db = std::make_unique<Database>(std::string(db_path));
            } catch (const std::exception& error) {
                log(std::string("Database open failed: ") + error.what());
            }
        }
        asio::io_context io;
        auto session = std::make_shared<Session>(io, destination, db.get());
        boost::system::error_code error;
        session->client().assign(tcp::v4(), fd, error);
        if (error) {
            ::close(fd);
            throw std::runtime_error("Socket assignment: " + error.message());
        }
        session->start();
        io.run();
    } catch (const std::exception& error) {
        log(std::string("Session failure: ") + error.what());
    }
}

} // namespace payment_gateway