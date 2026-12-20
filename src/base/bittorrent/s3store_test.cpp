#include <QFileInfo>
#include <algorithm>
#include <QTemporaryDir>
#include <libtorrent/session.hpp>
#include <libtorrent/storage_defs.hpp>
#include <libtorrent/download_priority.hpp>
#include <QJsonDocument>
#include <QJsonObject>
#include "objectstorage.h"
#include <iostream>
int main(int argc, char **argv)
{
    QCoreApplication application(argc, argv);
    const auto config = QJsonDocument::fromJson(S3Store::request("start", {})).object();
    const std::string path = argv[1];
    if (!config.contains("primaryReady") || !S3Store::remote(path)) return 1;
    lt::file_storage files;
    files.add_file("data/a", 3);
    files.add_file("data/b", 7);
    files.set_piece_length(16384);
    files.set_num_pieces(1);
    lt::aux::vector<lt::download_priority_t, lt::file_index_t> priorities;
    lt::storage_params params(files, nullptr, path, lt::storage_mode_sparse,
                              priorities, {});
    ObjectStorage objects(params);
    lt::peer_request req{lt::piece_index_t{0}, 0, 10};
    char payload[] = "0123456789";
    lt::file_index_t missing {-1};
    char scratch[10];
    const int absent = objects.transfer({lt::piece_index_t{0}, 3, 7}, scratch, false, &missing);
    if (absent != -ENOENT || ObjectStorage::error(absent, missing).file() != lt::file_index_t{1}) return 33;
    int ret = objects.transfer(req, payload, true);
    if (std::string(argv[2]) == "primary-ro")
        return ret == -EROFS ? 0 : 7;
    if (ret || objects.close())
        return 2;
    char result[10];
    if (objects.transfer(req, result, false) || memcmp(result, payload, 10))
        return 3;
    if (objects.renameFile(lt::file_index_t{1}, "data/c"))
        return 4;
    if (objects.transfer(req, result, false) || memcmp(result, payload, 10))
        return 5;
    QTemporaryDir local;
    if (!local.isValid()) return 12;
    bool check = false;
    const auto destination = local.path().toStdString();
    const auto policy = lt::move_flags_t::fail_if_exist;
    // A file in place of a parent directory forces the second copy to fail.
    // Both source objects must survive, even after the first copy committed.
    const auto blocked = destination + "/blocked";
    QFile obstacle(QString::fromStdString(blocked));
    if (!obstacle.open(QIODevice::WriteOnly)) return 24;
    obstacle.close();
    const std::vector<S3Store::Move> broken {
        {path + "/data/a", destination + "/first"},
        {path + "/data/c", blocked + "/second"}
    };
    if (!S3Store::relocate(broken, S3Store::Conflict::Fail, check)) return 25;
    if (!QFile::exists(local.filePath("first")) || objects.close()) return 26;
    if (objects.transfer(req, result, false) || memcmp(result, payload, 10)) return 27;
    if (objects.move(destination, policy, check)) return 13;
    if (objects.transfer(req, result, false) || memcmp(result, payload, 10)) return 14;
    {
        S3Store::File collision(path + "/data/c");
        if (collision.write(0, "x", 1) != 1 || collision.close()) return 15;
    }
    if (objects.move(path, policy, check) != -EEXIST) return 16;
    if (!QFile::exists(local.filePath("data/a")) || !QFile::exists(local.filePath("data/c"))) return 17;
    if (objects.move(path, lt::move_flags_t::always_replace_files, check)) return 18;
    if (QFile::exists(local.filePath("data/a")) || QFile::exists(local.filePath("data/c"))) return 19;
    if (objects.transfer(req, result, false) || memcmp(result, payload, 10)) return 20;
    QFile keep(local.filePath("data/a"));
    if (!keep.open(QIODevice::WriteOnly) || keep.write("old") != 3) return 28;
    keep.close();
    if (objects.move(destination, lt::move_flags_t::dont_replace, check) || !check) return 29;
    if (objects.transfer(req, result, false) || memcmp(result, "old3456789", 10)) return 30;
    S3Store::File retained(path + "/data/a");
    if (retained.read(0, result, 3) != 3 || memcmp(result, payload, 3)) return 31;
    if (S3Store::remove(path + "/data/a")) return 32;
    S3Store::File large(path + "/large");
    if (large.write(16777215, payload, 10) != 10 || large.close()) return 21;
    if (large.read(16777215, result, 10) != 10 || memcmp(result, payload, 10)) return 22;
    if (S3Store::remove(path + "/large")) return 23;
    if (qEnvironmentVariableIntValue("MEDIA_LARGE_TEST") == 1)
    {
        const auto object = path + "/transfer.bin";
        QByteArray block(1 << 20, Qt::Uninitialized);
        S3Store::File upload(object);
        for (int i = 0; i <= 1024; ++i)
        {
            const int count = i == 1024 ? 123 : block.size();
            block.fill(static_cast<char>(i % 251));
            if (upload.write(i * 1048576LL, block.constData(), count) != count) return 34;
        }
        if (upload.close()) return 35;
        S3Store::File download(object);
        for (int i = 0; i <= 1024; ++i)
        {
            const int count = i == 1024 ? 123 : block.size();
            if (download.read(i * 1048576LL, block.data(), count) != count
                || !std::all_of(block.cbegin(), block.cbegin() + count, [i](char c) { return c == static_cast<char>(i % 251); })) return 36;
        }
        if (download.close()) return 37;
        const auto staging = destination + "/transfer.bin";
        if (S3Store::relocate({{object, staging}}, S3Store::Conflict::Fail, check)) return 38;
        if (QFileInfo(QString::fromStdString(staging)).size() != 1073741947LL) return 39;
        if (S3Store::relocate({{staging, object}}, S3Store::Conflict::Fail, check)) return 40;
        if (QFile::exists(QString::fromStdString(staging))) return 41;
        std::cout << "qBittorrent large S3 to local to S3 relocation passed\n";
        std::cout << "qBittorrent streamed 1 GiB + 123 bytes each way\n";
    }
    if (objects.removeFiles())
        return 6;
    std::cout << "qBittorrent libtorrent multi-file piece test passed\n";
}
