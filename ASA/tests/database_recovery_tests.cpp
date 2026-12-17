// Shared database recovery regression test. Build against either plugin's src/Database.h.
// Use the installed MariaDB headers but do not link libmariadb: the functions below are test doubles.
#include "Database.h"
#include <iostream>
#include <stdexcept>

namespace
{
    int checks = 0, failures = 0, connects = 0;
    int fail_connects = 0;
    bool fail_escape = false, lose_query = false;
    unsigned int error_code = 0;
    std::vector<std::string> queries;
    void Check(bool ok, const char* what)
    {
        ++checks;
        if (!ok) { ++failures; std::cerr << "FAILED: " << what << '\n'; }
    }
}

extern "C" {
MYSQL* STDCALL mysql_init(MYSQL*) { return new MYSQL{}; }
void STDCALL mysql_close(MYSQL* p) { delete p; }
int STDCALL mysql_options(MYSQL*, enum mysql_option, const void*) { return 0; }
int mysql_optionsv(MYSQL*, enum mysql_option, ...) { return 0; }
MYSQL* STDCALL mysql_real_connect(MYSQL* p, const char*, const char*, const char*, const char*, unsigned int, const char*, unsigned long)
{
    ++connects;
    if (fail_connects > 0) { --fail_connects; return nullptr; }
    return p;
}
const char* STDCALL mysql_error(MYSQL*) { return "simulated database failure"; }
unsigned int STDCALL mysql_errno(MYSQL*) { return error_code; }
unsigned long STDCALL mysql_real_escape_string(MYSQL*, char* to, const char* from, unsigned long len)
{
    if (fail_escape) { fail_escape = false; return static_cast<unsigned long>(-1); }
    unsigned long n = 0;
    for (unsigned long i = 0; i < len; ++i)
    {
        if (from[i] == '\'' || from[i] == '\\') to[n++] = '\\';
        to[n++] = from[i];
    }
    to[n] = 0;
    return n;
}
int STDCALL mysql_real_query(MYSQL*, const char* query, unsigned long len)
{
    if (lose_query) { lose_query = false; error_code = 2006; return 1; }
    error_code = 0;
    std::string q(query, len);
    if (q != "SET time_zone='+00:00'") queries.push_back(std::move(q));
    return 0;
}
MYSQL_RES* STDCALL mysql_store_result(MYSQL*) { return nullptr; }
void STDCALL mysql_free_result(MYSQL_RES*) {}
my_ulonglong STDCALL mysql_affected_rows(MYSQL*) { return 1; }
unsigned int STDCALL mysql_field_count(MYSQL*) { return 0; }
unsigned int STDCALL mysql_num_fields(MYSQL_RES*) { return 0; }
MYSQL_ROW STDCALL mysql_fetch_row(MYSQL_RES*) { return nullptr; }
unsigned long* STDCALL mysql_fetch_lengths(MYSQL_RES*) { return nullptr; }
my_bool STDCALL mysql_thread_init() { return 0; }
void STDCALL mysql_thread_end() {}
}

int main()
{
    using namespace ServerComms;
    DbWorker worker(DbConfig{});
    worker.Start();
    worker.Post([](Db& db) {
        fail_connects = 1; // first escape fails; DB would accept the very next connection
        const auto key = db.Esc("Island");
        const auto label = db.Esc("The Island");
        Check(connects == 1, "no reconnect during failed SQL assembly");
        Check(db.Exec("INSERT INTO servers VALUES ('" + key + "','" + label + "')") == -1, "reject malformed registration");
        Check(db.Exec("DELETE FROM players_online WHERE server_key='" + key + "'") == -1, "reject follow-up write with stale escaped key");
        Check(!db.Query("SELECT * FROM servers WHERE server_key='" + key + "'"), "reject follow-up read with stale escaped key");
        Check(queries.empty(), "no SQL sent during failed job");
    });
    worker.Post([](Db& db) {
        const auto key = db.Esc("Island");
        Check(key == "Island", "next job recovers original key");
        Check(db.Esc("").empty(), "legitimate empty string allowed");
        Check(db.Exec("INSERT INTO servers VALUES ('" + key + "','')") == 1, "valid registration succeeds");
        Check(queries.size() == 1 && queries.front() == "INSERT INTO servers VALUES ('Island','')", "correct recovered SQL");
    });
    worker.Post([](Db& db) {
        fail_escape = true;
        const auto key = db.Esc("Island");
        Check(db.Exec("INSERT INTO servers VALUES ('" + key + "','')") == -1, "connector escape error rejected");
        Check(queries.size() == 1, "no SQL sent after connector escape error");
    });
    worker.Post([](Db& db) {
        const auto key = db.Esc("Island");
        Check(db.Esc("O'Brien") == "O\\'Brien", "normal SQL escaping preserved");
        lose_query = true;
        Check(db.Exec("UPDATE servers SET display_name='Island' WHERE server_key='" + key + "'") == 1, "query reconnect still works");
        Check(queries.size() == 2 && queries.back().find("server_key='Island'") != std::string::npos, "reconnected query retains identity");
    });
    worker.Stop();
    std::cout << checks << " checks, " << failures << " failures\n";
    return failures ? 1 : 0;
}
