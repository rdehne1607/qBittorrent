#pragma once

#include <memory>
#include <string>
#include <vector>
#include <QByteArray>

// Uses full application paths. Only the configured root is object-backed.
namespace S3Store
{
    QByteArray request(const char *action, const QByteArray &value);
    bool enabled();
    bool remote(const std::string &path);

    class File
    {
    public:
        explicit File(const std::string &path);
        ~File();
        int read(long long offset, char *data, int length);
        int write(long long offset, const char *data, int length);
        int close();
    private:
        struct State;
        std::unique_ptr<State> m_state;
    };

    enum class Conflict { Fail, Keep, Replace };
    struct Move { std::string from; std::string to; };
    int relocate(const std::vector<Move> &moves, Conflict conflict, bool &recheck);
    int remove(const std::string &path);
}
