#include "database/pool.hpp"

namespace cdn::database {

std::unique_ptr<pqxx::connection> Pool::open() const {
    auto connection = std::make_unique<pqxx::connection>(url_);
    // No query may block a worker for ever. Times in JSON come out in UTC.
    connection->set_session_var("statement_timeout", "15000");
    connection->set_session_var("timezone", "UTC");
    return connection;
}

std::unique_ptr<pqxx::connection> Pool::takeIdle() {
    const std::scoped_lock lock(mutex_);
    if (idle_.empty()) {
        return nullptr;
    }
    auto connection = std::move(idle_.back());
    idle_.pop_back();
    return connection;
}

std::unique_ptr<pqxx::work> Pool::Lease::begin() {
    // After a restart of the database all idle connections are dead. Nothing has been
    // done yet, so it is safe to try the next.
    while ((connection_ = pool_.takeIdle())) {
        try {
            return std::make_unique<pqxx::work>(*connection_);
        } catch (const pqxx::broken_connection&) {
            connection_.reset();
        }
    }
    connection_ = pool_.open();
    return std::make_unique<pqxx::work>(*connection_);
}

void Pool::Lease::keep(std::unique_ptr<pqxx::work>& transaction) {
    transaction.reset();
    const std::scoped_lock lock(pool_.mutex_);
    pool_.idle_.push_back(std::move(connection_));
}

}  // namespace cdn::database
