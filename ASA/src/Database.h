#pragma once
// Thin MariaDB Connector/C wrapper plus a single background worker thread.
// Every query in the plugin runs on the worker; hooks only queue jobs.

#include <mysql/mysql.h> // vcpkg libmariadb installs headers under include/mysql

#include "MysqlGuards.h"

#include <atomic>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace ServerComms
{
	struct DbConfig
	{
		std::string host = "127.0.0.1";
		unsigned int port = 3306;
		std::string user;
		std::string password;
		std::string database;
		bool ssl = false; // false: plain connection (local / LAN MariaDB without TLS)
	};

	using DbRow = std::vector<std::optional<std::string>>;

	class Db
	{
	public:
		explicit Db(DbConfig cfg) : cfg_(std::move(cfg)) {}
		~Db() { Close(); }

		Db(const Db&) = delete;
		Db& operator=(const Db&) = delete;

		const std::string& LastError() const { return last_error_; }

		// True when the server is reachable but refused the last statement's values (too long, not valid
		// text, out of range, NULL). Sending the same row again would fail again.
		bool RowRefused() const
		{
			switch (last_errno_)
			{
			case 1048: case 1153: case 1264: case 1265: case 1292: case 1366: case 1406:
				return true;
			default:
				return false;
			}
		}

		bool Connect()
		{
			Close();
			last_errno_ = 0;
			if (closing_ && unreachable_)
			{
				last_error_ = "stopping, and the database does not answer";
				return false;
			}
			unreachable_ = true; // until connected
			PluginGuards::UniqueMysql connection(mysql_init(nullptr));
			if (!connection)
			{
				last_error_ = "mysql_init failed";
				return false;
			}

			unsigned int timeout = 5;
			mysql_options(connection.get(), MYSQL_OPT_CONNECT_TIMEOUT, &timeout);
			mysql_options(connection.get(), MYSQL_OPT_READ_TIMEOUT, &timeout);
			mysql_options(connection.get(), MYSQL_OPT_WRITE_TIMEOUT, &timeout);
			mysql_options(connection.get(), MYSQL_SET_CHARSET_NAME, "utf8mb4");

			// Connector/C 3.4+ requires TLS and verifies the server certificate by default, which fails
			// against a MariaDB server without TLS ("SSL is required, but the server does not support it").
			// Ssl=false: never use TLS. Ssl=true: require TLS but accept a self-signed server certificate.
			my_bool enforce = cfg_.ssl ? 1 : 0;
			my_bool verify = 0;
			mysql_optionsv(connection.get(), MYSQL_OPT_SSL_ENFORCE, &enforce);
			mysql_optionsv(connection.get(), MYSQL_OPT_SSL_VERIFY_SERVER_CERT, &verify);

			if (!mysql_real_connect(connection.get(), cfg_.host.c_str(), cfg_.user.c_str(), cfg_.password.c_str(),
				cfg_.database.c_str(), cfg_.port, nullptr, 0))
			{
				last_error_ = mysql_error(connection.get());
				return false; // the owner closes the half-made connection
			}
			// All formatted timestamps are UTC, on every (re)connect.
			const char* tz = "SET time_zone='+00:00'";
			mysql_real_query(connection.get(), tz, static_cast<unsigned long>(strlen(tz)));
			conn_ = std::move(connection);
			unreachable_ = false;
			return true;
		}

		void Close() noexcept
		{
			conn_.reset();
		}

		std::string Esc(const std::string& in)
		{
			// An escape failure must poison this job: a reconnect during SQL construction
			// must never turn a failed field (e.g. server_key) into a real empty value.
			if (escape_failed_)
				return {};
			if (!conn_ && !Connect())
			{
				escape_failed_ = true;
				return {};
			}
			std::string out(in.size() * 2 + 1, '\0');
			const unsigned long n = mysql_real_escape_string(conn_.get(), out.data(), in.c_str(),
				static_cast<unsigned long>(in.size()));
			if (n >= out.size())
			{
				last_error_ = "mysql_real_escape_string failed";
				escape_failed_ = true;
				Close(); // do not reuse a connection with a failed escape or open transaction
				return {};
			}
			out.resize(n);
			return out;
		}

		// Statement without a result set. Returns affected rows, or -1 on error.
		long long Exec(const std::string& sql)
		{
			if (!Run(sql))
				return -1;
			// Drain any unexpected result set.
			const PluginGuards::UniqueMysqlResult result(mysql_store_result(conn_.get()));
			return static_cast<long long>(mysql_affected_rows(conn_.get()));
		}

		// Statement with a result set. Returns nullopt on error.
		std::optional<std::vector<DbRow>> Query(const std::string& sql)
		{
			if (!Run(sql))
				return std::nullopt;

			// Owned, so the result set is freed even if building the rows throws.
			const PluginGuards::UniqueMysqlResult res(mysql_store_result(conn_.get()));
			std::vector<DbRow> rows;
			if (!res)
			{
				if (mysql_field_count(conn_.get()) == 0)
					return rows;
				last_error_ = mysql_error(conn_.get());
				return std::nullopt;
			}

			const unsigned int cols = mysql_num_fields(res.get());
			while (MYSQL_ROW r = mysql_fetch_row(res.get()))
			{
				unsigned long* lens = mysql_fetch_lengths(res.get());
				DbRow row;
				row.reserve(cols);
				for (unsigned int i = 0; i < cols; ++i)
				{
					if (r[i])
						row.emplace_back(std::string(r[i], lens[i]));
					else
						row.emplace_back(std::nullopt);
				}
				rows.push_back(std::move(row));
			}
			return rows;
		}

		// Runs the statements as one transaction. A connection lost on the way ends it: the rest is never sent over a new
		// connection, where it would run on its own. False when it was not confirmed; if the reply to the last step got
		// lost it can still have been saved.
		bool Transaction(const std::vector<std::string>& statements)
		{
			if (!Run("START TRANSACTION"))
				return false;
			in_transaction_ = true;
			bool ok = true;
			for (const std::string& sql : statements)
				ok = ok && Exec(sql) >= 0;
			ok = ok && Run("COMMIT");
			in_transaction_ = false;
			if (!ok && conn_ && mysql_real_query(conn_.get(), "ROLLBACK", 8) != 0)
				Close(); // the server undoes it when the connection ends
			return ok;
		}

	private:
		friend class DbWorker;
		bool in_transaction_ = false;
		bool escape_failed_ = false;
		void BeginJob() noexcept { escape_failed_ = false; }

		// Runs a statement, reconnecting once if the server went away.
		bool Run(const std::string& sql)
		{
			last_errno_ = 0;
			if (escape_failed_)
				return false; // return the normal Exec/Query failure result; caller can retry
			for (int attempt = 0; attempt < 2; ++attempt)
			{
				if (!conn_ && !Connect())
					return false;

				if (mysql_real_query(conn_.get(), sql.c_str(), static_cast<unsigned long>(sql.size())) == 0)
					return true;

				const unsigned int err = mysql_errno(conn_.get());
				last_error_ = mysql_error(conn_.get());
				last_errno_ = err;
				// 2006 = server gone away, 2013 = lost connection, 4031 = idle timeout disconnect
				if (err == 2006 || err == 2013 || err == 4031)
				{
					Close();
					if (closing_)
					{
						unreachable_ = true; // stopping: don't wait for it again
						return false;
					}
					if (in_transaction_)
						return false;
					continue;
				}
				return false;
			}
			return false;
		}

		DbConfig cfg_;
		PluginGuards::UniqueMysql conn_;
		std::string last_error_;
		unsigned int last_errno_ = 0;          // server error of the last statement, 0 = none or no connection
		bool unreachable_ = false;             // the last connection attempt failed (worker thread)
		std::atomic<bool> closing_{ false };   // set by DbWorker::Stop
	};

	// Single background thread that owns the connection and runs jobs in order.
	// Ordering matters: a logout write queued after a login write must land after it.
	class DbWorker
	{
	public:
		using Job = std::function<void(Db&)>;

		explicit DbWorker(DbConfig cfg) : db_(std::move(cfg)) {}
		~DbWorker() { Stop(); }

		void Start()
		{
			stop_ = false;
			db_.closing_ = false;
			thread_ = std::jthread([this] { Loop(); });
		}

		// Runs the jobs still queued, then stops. If the database doesn't answer, the rest are given up
		// after one attempt: the game thread waits here, and each attempt can take 5 seconds.
		void Stop()
		{
			{
				std::lock_guard lock(mutex_);
				if (stop_)
					return;
				stop_ = true;
			}
			db_.closing_ = true;
			cv_.notify_all();
			if (thread_.joinable())
				thread_.join();
			db_.Close();
		}

		void Post(Job job)
		{
			{
				std::lock_guard lock(mutex_);
				if (stop_)
					return;
				jobs_.push_back(std::move(job));
			}
			cv_.notify_one();
		}

	private:
		void Loop()
		{
			// mysql_thread_init/end are required for Connector/C use on a non-main thread.
			mysql_thread_init();
			for (;;)
			{
				Job job;
				{
					std::unique_lock lock(mutex_);
					cv_.wait(lock, [this] { return stop_ || !jobs_.empty(); });
					if (jobs_.empty())
						break; // stop requested and queue drained
					job = std::move(jobs_.front());
					jobs_.pop_front();
				}
				try
				{
					db_.BeginJob();
					job(db_);
				}
				catch (...)
				{
					// A failing job must never take the worker down.
				}
			}
			db_.Close();
			mysql_thread_end();
		}

		Db db_;
		std::jthread thread_; // Stop() joins it; destruction joins it too, as a backstop
		std::mutex mutex_;
		std::condition_variable cv_;
		std::deque<Job> jobs_;
		bool stop_ = true;
	};

	// Results going back to the game thread. Drained by a game-thread timer.
	class GameQueue
	{
	public:
		void Post(std::function<void()> fn)
		{
			std::lock_guard lock(mutex_);
			items_.push_back(std::move(fn));
		}

		void Drain()
		{
			std::vector<std::function<void()>> local;
			{
				std::lock_guard lock(mutex_);
				local.swap(items_);
			}
			for (auto& fn : local)
			{
				try { fn(); }
				catch (...) {}
			}
		}

		void Clear()
		{
			std::lock_guard lock(mutex_);
			items_.clear();
		}

	private:
		std::mutex mutex_;
		std::vector<std::function<void()>> items_;
	};
}
