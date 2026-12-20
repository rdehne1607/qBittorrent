#pragma once

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <memory>
#include <vector>

#include <boost/asio/post.hpp>
#include <boost/asio/thread_pool.hpp>
#include <libtorrent/disk_buffer_holder.hpp>
#include <libtorrent/disk_observer.hpp>
#include <libtorrent/hasher.hpp>
#include <libtorrent/peer_request.hpp>

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include "s3store.h"

// The network thread submits ordered jobs. Only the worker accesses file
// handles and mutable object names. libtorrent callbacks run on its io_context.
class ObjectStorage final
{
    struct Buffers final : lt::buffer_allocator_interface
    {
        void free_disk_buffer(char *data) override { delete[] data; }
    };

public:
    explicit ObjectStorage(const lt::storage_params &params)
        : files(params.files)
    {
        prefix = QDir::cleanPath(QString::fromStdString(params.path)).toStdString();
#if LIBTORRENT_VERSION_NUM >= 20100
        const lt::filenames names {files, params.renamed_files};
#else
        const auto &names = params.mapped_files ? *params.mapped_files : files;
#endif
        for (const auto index : files.file_range())
            keys[index] = names.file_path(index);
    }

    ~ObjectStorage() { close(); }

    static lt::storage_error error(int result, lt::file_index_t index = lt::file_index_t{-1}, bool writing = false)
    {
        if (result >= 0)
            return {};
        return lt::storage_error(lt::error_code(-result, boost::system::generic_category()), index,
            writing ? lt::operation_t::file_write : lt::operation_t::file_read);
    }

    static lt::disk_buffer_holder buffer(char *data, int length)
    {
        static Buffers pool;
        return {pool, data, length};
    }

    int transfer(const lt::peer_request &request, char *data, bool write, lt::file_index_t *fileIndex = nullptr)
    {
        for (const auto &slice : files.map_block(request.piece, request.start, request.length))
        {
            const auto index = slice.file_index;
            const int count = static_cast<int>(slice.size);
            if (files.pad_file_at(index))
            {
                if (!write)
                    std::memset(data, 0, count);
            }
            else
            {
                // libtorrent uses the failed file index to skip missing files
                // during its initial piece check, including on brand new jobs.
                if (fileIndex) *fileIndex = index;
                auto &file = handles[index];
                if (!file)
                {
                    const auto path = resolve(prefix, keys.at(index));
                    if (path.empty()) return -EINVAL;
                    file = std::make_unique<S3Store::File>(path);
                }
                const auto bytes = write ? file->write(slice.offset, data, count) : file->read(slice.offset, data, count);
                if (bytes != count)
                    return (bytes < 0) ? static_cast<int>(bytes) : -ENOENT;
            }
            data += count;
        }
        return 0;
    }

    int close()
    {
        int result = 0;
        for (const auto &[index, file] : handles)
        {
            if (file) result = std::min(result, file->close());
        }
        if (!result) handles.clear();
        return result;
    }

    int renameFile(lt::file_index_t index, const std::string &name)
    {
        if (const int result = close(); result < 0)
            return result;
        auto &key = keys.at(index);
        const auto from = resolve(prefix, key);
        const auto to = resolve(prefix, name);
        if (from.empty() || to.empty()) return -EINVAL;
        bool check = false;
        const auto err = S3Store::relocate({{from, to}}, S3Store::Conflict::Fail, check);
        if (!err) key = name;
        return err;
    }

    int move(const std::string &path, lt::move_flags_t flags, bool &recheck)
    {
        if (const int err = close()) return err;
        const auto next = QDir::cleanPath(QString::fromStdString(path)).toStdString();
        if (flags == lt::move_flags_t::reset_save_path || flags == lt::move_flags_t::reset_save_path_unchecked)
        {
            recheck = flags == lt::move_flags_t::reset_save_path;
            prefix = next;
            return 0;
        }
        std::vector<S3Store::Move> moves;
        for (const auto &[index, key] : keys)
        {
            if (files.pad_file_at(index)) continue;
            const auto from = resolve(prefix, key);
            const auto to = resolve(next, key);
            if (from.empty() || to.empty()) return -EINVAL;
            moves.push_back({from, to});
        }
        auto policy = S3Store::Conflict::Replace;
        if (flags == lt::move_flags_t::dont_replace) policy = S3Store::Conflict::Keep;
        if (flags == lt::move_flags_t::fail_if_exist) policy = S3Store::Conflict::Fail;
        const int err = S3Store::relocate(moves, policy, recheck);
        if (!err) prefix = next;
        return err;
    }

    int removeFiles()
    {
        if (const int result = close(); result < 0)
            return result;
        for (const auto &[index, key] : keys)
        {
            if (!files.pad_file_at(index))
            {
                const auto path = resolve(prefix, key);
                if (path.empty()) return -EINVAL;
                const int result = S3Store::remove(path);
                if ((result < 0) && (result != -ENOENT))
                    return result;
            }
        }
        return 0;
    }

    const lt::file_storage files;
    std::atomic_int queued {0};

private:
    static std::string resolve(const std::string &base, const std::string &key)
    {
        const auto relative = QString::fromStdString(key);
        if (relative.isEmpty() || !QDir::isRelativePath(relative) || relative.contains(QChar(0))
            || relative.contains(QLatin1Char('\\')) || QDir::cleanPath(relative) != relative
            || relative == QStringLiteral(".") || relative == QStringLiteral("..")
            || relative.startsWith(QStringLiteral("../"))) return {};
        auto path = QString::fromStdString(base);
        for (const auto &part : relative.split(QLatin1Char('/')))
        {
            path = QDir(path).filePath(part);
            if (QFileInfo(path).isSymLink()) return {};
        }
        return path.toStdString();
    }

    std::string prefix;
    std::map<lt::file_index_t, std::string> keys;
    std::map<lt::file_index_t, std::unique_ptr<S3Store::File>> handles;
};
