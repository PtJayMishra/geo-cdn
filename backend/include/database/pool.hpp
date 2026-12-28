#pragma once

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <type_traits>
#include <vector>

#include <pqxx/pqxx>

#include "api/error.hpp"

namespace cdn::database {

/// Connections to PostgreSQL that are opened when needed and reused. All calls block,
/// so none may come from a network thread. Thread-safe.
class Pool {
public:
    explicit Pool(std::string url) : url_(std::move(url)) {}

    /// Runs `work(transaction)` and commits. An exception rolls everything back. If the
    /// database cannot be reached, throws a 503.
    template <class Work>
    auto transact(Work work) {
        using Result = std::invoke_result_t<Work, pqxx::work&>;
        try {
            Lease lease(*this);
            auto transaction = lease.begin();
            if constexpr (std::is_void_v<Result>) {
                work(*transaction);
                transaction->commit();
                lease.keep(transaction);
            } else {
                Result result = work(*transaction);
                transaction->commit();
                lease.keep(transaction);
                return result;
            }
        } catch (const pqxx::broken_connection&) {
            throw api::unavailable("the database cannot be reached");
        }
    }

private:
    /// Has a connection to itself for one transaction.
    class Lease {
    public:
        explicit Lease(Pool& pool) : pool_(pool) {}
        [[nodiscard]] std::unique_ptr<pqxx::work> begin();
        /// Ends the transaction and gives the connection back. Without this it is
        /// closed: after an error its state is not certain.
        void keep(std::unique_ptr<pqxx::work>& transaction);

    private:
        Pool& pool_;
        std::unique_ptr<pqxx::connection> connection_;
    };

    [[nodiscard]] std::unique_ptr<pqxx::connection> open() const;
    [[nodiscard]] std::unique_ptr<pqxx::connection> takeIdle();

    const std::string url_;
    std::mutex mutex_;
    std::vector<std::unique_ptr<pqxx::connection>> idle_;
};

}  // namespace cdn::database
