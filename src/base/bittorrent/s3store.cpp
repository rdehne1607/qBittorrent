#include "s3store.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string_view>

#include <openssl/crypto.h>
#include <miniocpp/client.h>
#include <nlohmann/json.hpp>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSaveFile>
#include <QUrl>

using namespace Qt::StringLiterals;

namespace
{
    using Json = nlohmann::json;
    namespace s3 = minio::s3;
    using Size = long long;
    constexpr Size Block = 16LL << 20;
    constexpr Size Window = 1LL << 20;
    const auto Private = QFileDevice::ReadOwner | QFileDevice::WriteOwner;
    std::recursive_mutex gate;
    Json saved = Json::object();
    QString location;
    QByteArray admin;
    std::unique_ptr<QLockFile> instance;
    std::string root;
    std::map<void *, std::function<int()>> writers;

    std::string field(const Json &config, const std::string &name)
    {
        return config.value(name, std::string());
    }

    std::string nonce()
    {
        unsigned int data[8];
        QRandomGenerator::system()->generate(std::begin(data), std::end(data));
        return QByteArray(reinterpret_cast<const char *>(data), sizeof(data)).toHex().toStdString();
    }

    bool safe(const std::string &path)
    {
        return !path.empty() && path.front() != '/' && path.find('\\') == std::string::npos
            && path.find('\0') == std::string::npos && path.find("//") == std::string::npos
            && QDir::cleanPath(QString::fromStdString(path)).toStdString() == path
            && path != "." && path != ".." && !path.starts_with("../")
            && path != ".media-pending" && !path.starts_with(".media-pending/");
    }

    std::string pathFor(const Json &config)
    {
        if (field(config, "Mode").empty()) return {};
        if (!qEnvironmentVariableIsEmpty("MEDIA_LIBRARIES")) return "/libraries";
        const auto identity = field(config, "Endpoint") + "\n" + field(config, "Bucket") + "\n" + field(config, "Prefix");
        const auto hash = QCryptographicHash::hash(QByteArray::fromStdString(identity), QCryptographicHash::Sha256);
        return location.toStdString() + "/store-" + hash.left(12).toHex().toStdString() + "/objects";
    }

    bool valid(const Json &config)
    {
        const auto get = [&](const char *name) { return field(config, name); };
        const auto mode = get("Mode");
        if (!mode.empty())
        {
            if ((mode != "primary") && (mode != "primary-ro")) return false;
            if (!safe(get("Prefix")) || get("Prefix").front() == '.' || get("Access").empty() || get("Secret").empty()) return false;
            if (!QRegularExpression(u"^[a-z0-9][a-z0-9.-]{1,61}[a-z0-9]$"_s).match(QString::fromStdString(get("Bucket"))).hasMatch()
                || !QRegularExpression(u"^[a-z0-9-]+$"_s).match(QString::fromStdString(get("Region"))).hasMatch()) return false;
        }
        for (const auto name : {"Endpoint", "ISSUER", "RESOURCE", "TOKEN_URL", "INTROSPECTION_URL", "AUTHORIZE_URL", "USERINFO_URL"})
        {
            if (get(name).empty()) continue;
            const QUrl url(QString::fromStdString(get(name)), QUrl::StrictMode);
            const bool endpoint = std::string_view(name) == "Endpoint";
            const bool local = (url.host() == u"127.0.0.1") || (url.host() == u"localhost") || (url.host() == u"::1");
            if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment()
                || (endpoint && !url.path().isEmpty() && url.path() != u"/")
                || (url.scheme() != u"https" && !(endpoint && local && url.scheme() == u"http"))) return false;
        }
        if (!get("LOGIN_ID").empty())
            for (const auto name : {"RESOURCE","ISSUER","LOGIN_SECRET","SUBJECT","TOKEN_URL","AUTHORIZE_URL","USERINFO_URL"})
                if (get(name).empty()) return false;
        if (!get("ALLOWED_CLIENTS").empty())
            for (const auto name : {"RESOURCE","ISSUER","CLIENT_SECRET","CLIENT_ID","TOKEN_URL","SCOPE","INTROSPECTION_URL"})
                if (get(name).empty()) return false;
        return true;
    }

    struct Bucket
    {
        explicit Bucket(const Json &f)
            : name(field(f, "Bucket"))
            , prefix(field(f, "Prefix") + "/")
            , readOnly(field(f, "Mode") == "primary-ro")
            , credentials(field(f, "Access"), field(f, "Secret"), field(f, "Session"))
        {
            const auto region = field(f, "Region");
            const QUrl url(QString::fromStdString(field(f, "Endpoint")));
            const auto host = url.isEmpty() ? "s3." + region + ".amazonaws.com" : url.authority().toStdString();
            s3::BaseUrl base(host, url.scheme() != u"http", region);
            if (!base) throw std::runtime_error("Invalid endpoint");
            if (field(f, "PathStyle") == "yes") base.virtual_style = false;
            client = std::make_unique<s3::Client>(base, &credentials);

            // The SDK copies its per-client setting over the HTTP request's environment default.
            QByteArray caBundle = qgetenv("AWS_CA_BUNDLE");
            if (caBundle.isEmpty())
                caBundle = qgetenv("SSL_CERT_FILE");
            if (caBundle.isEmpty())
                caBundle = qgetenv("CURL_CA_BUNDLE");
            if (!caBundle.isEmpty())
                client->SetSslCertFile(caBundle.toStdString());
        }

        bool test()
        {
            s3::ListObjectsV2Args args;
            args.bucket = name;
            args.prefix = prefix;
            args.max_keys = 1;
            return static_cast<bool>(client->ListObjectsV2(args));
        }

        std::string key(const std::string &path) const
        {
            const auto relative = path.substr(root.size() + 1);
            if (!safe(relative)) throw std::runtime_error("Unsafe S3 key");
            return prefix + relative;
        }

        std::string name;
        std::string prefix;
        bool readOnly;
        minio::creds::StaticProvider credentials;
        std::unique_ptr<s3::Client> client;
    };
    std::unique_ptr<Bucket> bucket;

    // Route refs, pending parts and immutable payloads by the same library ID.
    std::map<std::string, std::unique_ptr<Bucket>> libraries;

    std::string library(const std::string &key)
    {
        const auto first = key.find('/');
        const auto last = key.find('/', first + 1);
        if (first == std::string::npos || last == std::string::npos || !safe(key))
            throw std::runtime_error("Missing library category");
        return key.substr(first + 1, last - first - 1);
    }

    Bucket *store(const std::string &key)
    {
        return libraries.empty() ? bucket.get() : libraries.at(library(key)).get();
    }

    void save(const QString &path, const QByteArray &data)
    {
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || !file.setPermissions(Private) || file.write(data) != data.size() || !file.commit())
            throw std::runtime_error("Cannot write settings");
    }

    QByteArray load(const QString &path)
    {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) throw std::runtime_error("Cannot read settings");
        return file.readAll();
    }

    const std::vector<std::string> fields = {"Mode","Bucket","Prefix","Region","Endpoint","Access","Secret","Session","PathStyle",
        "ISSUER","RESOURCE","TOKEN_URL","INTROSPECTION_URL","CLIENT_ID","CLIENT_SECRET","SCOPE","ALLOWED_CLIENTS","LOGIN_ID",
        "LOGIN_SECRET","SUBJECT","AUTHORIZE_URL","USERINFO_URL"};
    const std::map<std::string, std::vector<std::string>> secrets = {
        {"Secret", {"Endpoint","Region","Access"}}, {"Session", {"Endpoint","Region","Access"}},
        {"CLIENT_SECRET", {"TOKEN_URL","ISSUER","CLIENT_ID"}}, {"LOGIN_SECRET", {"TOKEN_URL","ISSUER","LOGIN_ID"}}};

    Json start()
    {
        const auto home = qEnvironmentVariable("XDG_CONFIG_HOME", QDir::homePath() + u"/.config"_s);
        location = qEnvironmentVariable("MEDIA_SETTINGS_DIR", home + u"/media-native"_s) + u"/qBittorrent"_s;
        if (!QDir::isAbsolutePath(location) || QFileInfo(location).isSymLink() || !QDir().mkpath(location)
            || !QFile::setPermissions(location, Private | QFileDevice::ExeOwner)) throw std::runtime_error("Settings directory");
        instance = std::make_unique<QLockFile>(location + u"/instance.qt.lock"_s);
        if (!instance->tryLock()) throw std::runtime_error("Settings busy");
        const auto key = location + u"/admin.key"_s;
        if (!QFile::exists(key)) save(key, QByteArray::fromStdString(nonce() + "\n"));
        admin = load(key).trimmed();
        if (admin.size() != 64) throw std::runtime_error("Invalid key");
        const auto path = location + u"/settings.json"_s;
        if (QFile::exists(path)) saved = Json::parse(load(path).toStdString());
        if (!valid(saved)) throw std::runtime_error("Invalid settings");
        Json result = Json::object();
        for (const auto &name : fields)
            if (name.front() >= 'A' && name.front() <= 'Z' && name.find_first_of("abcdefghijklmnopqrstuvwxyz") == std::string::npos
                && !field(saved, name).empty()) result["MEDIA_OAUTH_" + name] = field(saved, name);
        root = pathFor(saved);
        if (!root.empty())
        {
            if (QFile::exists(QString::fromStdString(root))) throw std::runtime_error("Path exists on disk");
            bucket = std::make_unique<Bucket>(saved);
            const auto configPath = qEnvironmentVariable("MEDIA_LIBRARIES");
            if (!configPath.isEmpty())
            {
                const auto config = Json::parse(load(configPath).toStdString());
                for (const auto &[id, settings] : config.items())
                {
                    if (!valid(settings) || field(settings, "Prefix") != "refs" || field(settings, "Mode") != "primary")
                        throw std::runtime_error("Invalid library");
                    auto target = std::make_unique<Bucket>(settings);
                    if (!target->test()) throw std::runtime_error("Library unavailable");
                    libraries.emplace(id, std::move(target));
                }
                if (libraries.empty() || bucket->prefix != "refs/") throw std::runtime_error("No libraries configured");
            }
            if (qEnvironmentVariable("MEDIA_PRIMARY_REQUIRED") == u"1" && bucket->test()) result["primaryReady"] = "yes";
        }
        return result;
    }

    Json api(const QByteArray &payload)
    {
        if (payload.size() > 65536) return {{"error","Request too large."}};
        const auto request = Json::parse(payload.toStdString());
        const auto key = QByteArray::fromStdString(field(request, "key"));
        if (admin.size() != 64 || key.size() != admin.size() || CRYPTO_memcmp(admin.data(), key.data(), 64))
            return {{"error","Invalid administrator key."}};
        const auto action = field(request, "action");
        std::string status = "Ready";
        if (action == "test" || action == "save")
        {
            if (field(request, "revision") != field(saved, "revision")) return {{"error","Reload settings first."}};
            auto raw = request.at("config");
            Json next = Json::object();
            for (const auto &name : fields) next[name] = field(raw, name);
            for (const auto &[name, targets] : secrets)
            {
                if (!field(next, name).empty() || field(raw, "clear" + name) == "yes") continue;
                for (const auto &target : targets)
                    if (!field(saved, name).empty() && field(next, target) != field(saved, target))
                        return {{"error","Re-enter or clear " + name + " before changing its destination."}};
                next[name] = field(saved, name);
            }
            if (!valid(next)) return {{"error","Check S3 and OAuth settings."}};
            if (action == "save")
            {
                next["revision"] = nonce();
                save(location + u"/settings.json"_s, QByteArray::fromStdString(next.dump()));
                saved = next;
                status = "Saved. Restart to apply settings.";
            }
            else
            {
                if (field(next,"Mode").empty() || !Bucket(next).test()) return {{"error","Bucket listing failed."}};
                status = "Bucket listing succeeded.";
            }
        }
        if (action == "flush")
        {
            for (const auto &[file, commit] : writers)
                if (commit() != 0) return {{"error","S3 flush failed."}};
            status = "Pending writes flushed.";
        }
        Json response = {{"app","qBittorrent"},{"status",status},{"path",pathFor(saved)},{"revision",field(saved,"revision")},
            {"direct",!root.empty()},{"restart",pathFor(saved) != root || action == "save"}};
        if (action == "save" || action == "load")
            for (const auto &name : fields)
                response["config"][name] = secrets.contains(name) && !field(saved,name).empty() ? "saved" : field(saved,name);
        return response;
    }
}

QByteArray S3Store::request(const char *action, const QByteArray &value)
{
    const std::lock_guard lock(gate);
    try
    {
        if (std::string_view(action) == "start") return QByteArray::fromStdString(start().dump());
        if (std::string_view(action) == "shutdown")
        {
            for (const auto &[file, commit] : writers)
                if (commit() != 0) qWarning("S3 flush failed");
            return {};
        }
        if (std::string_view(action) == "page") return load(u":/media/settings.html"_s);
        if (std::string_view(action) == "script") return load(u":/media/settings.js"_s);
        return QByteArray::fromStdString(api(value).dump());
    }
    catch (const std::exception &)
    {
        return QByteArrayLiteral("{\"error\":\"Check settings and storage permissions.\"}");
    }
}

bool S3Store::enabled() { return bucket != nullptr; }
bool S3Store::remote(const std::string &path) { return enabled() && (path == root || path.starts_with(root + "/")); }

namespace
{
    struct Info
    {
        Size size = 0;
        std::string tag;
        std::string object;
        std::string referenceTag;
        qint64 modified = 0;
        bool operator==(const Info &) const = default;
    };

    int get(const std::string &, const std::string &, size_t, size_t, char *);

    int statPath(const std::string &path, Info &out)
    {
        if (!S3Store::remote(path))
        {
            const QFileInfo info(QString::fromStdString(path));
            if (info.isSymLink()) return -ELOOP;
            if (!info.exists()) return -ENOENT;
            if (!info.isFile()) return -EINVAL;
            out.size = info.size();
            out.modified = info.lastModified().toMSecsSinceEpoch();
            return 0;
        }
        s3::StatObjectArgs args;
        args.object = bucket->key(path);
        auto *target = store(args.object);
        args.bucket = target->name;
        if (!libraries.empty())
        {
            const auto ref = target->client->StatObject(args);
            if (!ref) return ref.status_code == 404 ? -ENOENT : -EIO;
            out.referenceTag = "\"" + ref.etag + "\"";
            std::string id(64, '0');
            if (ref.size != 64 || get(args.object, out.referenceTag, 0, 64, id.data())
                || id.find_first_not_of("0123456789abcdef") != std::string::npos) return -EIO;
            out.object = "objects/" + library(args.object) + "/" + id;
            args.object = out.object;
        }
        const auto response = target->client->StatObject(args);
        if (!response) return response.status_code == 404 ? -ENOENT : -EIO;
        out.size = response.size;
        out.tag = "\"" + response.etag + "\"";
        return 0;
    }

    int get(const std::string &key, const std::string &tag, size_t offset, size_t length, char *dest)
    {
        s3::GetObjectArgs args;
        args.bucket = store(key)->name;
        args.object = key;
        args.match_etag = tag;
        args.offset = &offset;
        args.length = &length;
        size_t received = 0;
        args.datafunc = [&](const minio::http::DataFunctionArgs &data)
        {
            if (data.datachunk.size() > length - received) return false;
            std::memcpy(dest + received, data.datachunk.data(), data.datachunk.size());
            received += data.datachunk.size();
            return true;
        };
        return store(key)->client->GetObject(args) && received == length ? 0 : -EIO;
    }

    // Consecutive libtorrent blocks usually belong to the same range. Bound
    // the read cache across the whole worker, even with thousands of files.
    int readOriginal(const std::string &key, const Info &info, Size pos, char *out, Size n)
    {
        if (n >= Window) return get(key, info.tag, pos, n, out);
        static std::string cachedKey, cachedTag;
        static Size start = -1;
        static QByteArray buffer;
        if (start < 0 || cachedKey != key || cachedTag != info.tag || pos < start || pos + n > start + buffer.size())
        {
            start = -1;
            buffer.resize(std::min(Window, info.size - pos));
            if (get(key, info.tag, pos, buffer.size(), buffer.data())) return -EIO;
            cachedKey = key;
            cachedTag = info.tag;
            start = pos;
        }
        std::memcpy(out, buffer.constData() + (pos - start), n);
        return 0;
    }

    int erase(const std::string &key, const std::string &tag = {})
    {
        s3::RemoveObjectArgs args;
        args.bucket = store(key)->name;
        args.object = key;
        if (!tag.empty()) args.extra_headers.Add("If-Match", tag);
        return store(key)->client->RemoveObject(args) ? 0 : -EIO;
    }

    // One part in memory, with larger parts only when needed for S3's part count.
    using Reader = std::function<int(Size, char *, Size)>;
    int put(const std::string &key, Size size, const std::string &tag, const Reader &read)
    {
        const Size step = Block * (1 + (std::max<Size>(1, size) - 1) / (10000 * Block));
        if (step > (5LL << 30)) return -EFBIG;
        QByteArray buffer(std::min(size, step), Qt::Uninitialized);
        const auto guard = [&](auto &headers)
        {
            if (tag.empty()) headers.Add("If-None-Match", "*");
            else headers.Add("If-Match", tag);
        };
        if (size <= step)
        {
            if (read(0, buffer.data(), size)) return -EIO;
            s3::PutObjectApiArgs put {};
            put.bucket = store(key)->name;
            put.object = key;
            put.buf = buffer.data();
            put.size = size;
            put.data = std::string_view(put.buf, size);
            guard(put.extra_headers);
            return store(key)->client->BaseClient::PutObject(put) ? 0 : -EIO;
        }
        s3::CreateMultipartUploadArgs init;
        init.bucket = store(key)->name;
        init.object = key;
        const auto upload = store(key)->client->CreateMultipartUpload(init);
        if (!upload) return -EIO;
        s3::CompleteMultipartUploadArgs finish;
        finish.bucket = init.bucket;
        finish.object = key;
        finish.upload_id = upload.upload_id;
        guard(finish.extra_headers);
        try
        {
            for (Size pos = 0; pos < size; pos += step)
            {
                const Size count = std::min(step, size - pos);
                if (read(pos, buffer.data(), count)) throw std::runtime_error("Read failed");
                s3::UploadPartArgs part {};
                part.bucket = init.bucket;
                part.object = key;
                part.upload_id = upload.upload_id;
                part.part_number = finish.parts.size() + 1;
                part.buf = buffer.data();
                part.data = std::string_view(part.buf, count);
                part.part_size = count;
                const auto result = store(key)->client->UploadPart(part);
                if (!result) throw std::runtime_error("Part failed");
                finish.parts.emplace_back(part.part_number, result.etag);
            }
            if (store(key)->client->CompleteMultipartUpload(finish)) return 0;
        }
        catch (const std::exception &) {}
        s3::AbortMultipartUploadArgs abort;
        abort.bucket = init.bucket;
        abort.object = key;
        abort.upload_id = upload.upload_id;
        store(key)->client->AbortMultipartUpload(abort);
        return -EIO;
    }
    int linkObject(const std::string &key, const std::string &id, const std::string &expected)
    {
        if (id.size() != 64) return -EINVAL;
        return put(key, 64, expected, [&](Size, char *out, Size n)
        {
            std::memcpy(out, id.data(), n);
            return 0;
        });
    }

    int publish(const std::string &key, Size size, const Info &previous, const Reader &read)
    {
        if (libraries.empty()) return put(key, size, previous.tag, read);
        const auto id = nonce();
        const auto object = "objects/" + library(key) + "/" + id;
        if (put(object, size, {}, read)) return -EIO;
        return linkObject(key, id, previous.referenceTag);
    }

}

struct S3Store::File::State
{
    std::string path;
    std::string key;
    QFile local;
    Info original;
    Size length = 0;
    Size hot = -1;
    QByteArray data;
    bool dirty = false;
    bool changed = false;
    std::map<Size, std::string> staged;
    int status = 0;

    int stage()
    {
        if (!dirty) return 0;
        const auto temp = (libraries.empty() ? bucket->prefix + ".media-pending/" : "pending/" + library(key) + "/") + nonce();
        const int err = put(temp, Block, {}, [&](Size, char *out, Size n)
        {
            std::memcpy(out, data.constData(), n);
            return 0;
        });
        if (err) return err;
        if (staged.contains(hot)) erase(staged.at(hot));
        staged[hot] = temp;
        dirty = false;
        return 0;
    }

    int fetch(Size pos, char *out, Size count)
    {
        while (count)
        {
            const Size base = pos - pos % Block;
            const Size n = std::min(count, Block - pos % Block);
            if (base == hot) std::memcpy(out, data.constData() + pos % Block, n);
            else if (staged.contains(base))
            {
                if (get(staged.at(base), {}, pos % Block, n, out)) return -EIO;
            }
            else
            {
                const Size available = std::clamp<Size>(original.size - pos, 0, n);
                if (available && readOriginal(original.object.empty() ? key : original.object, original, pos, out, available)) return -EIO;
                std::memset(out + available, 0, n - available);
            }
            count -= n;
            pos += n;
            out += n;
        }
        return 0;
    }

    int commit()
    {
        if (key.empty()) return !local.isWritable() || local.flush() ? 0 : -EIO;
        if (!changed) return 0;
        const int err = publish(key, length, original, [this](Size pos, char *out, Size n) { return fetch(pos, out, n); });
        if (err) return err;
        for (const auto &[offset, temp] : staged) erase(temp);
        staged.clear();
        dirty = changed = false;
        hot = -1;
        data.clear();
        status = statPath(path, original);
        return status;
    }
};

S3Store::File::File(const std::string &path) : m_state(std::make_unique<State>())
{
    const std::lock_guard lock(gate);
    auto &s = *m_state;
    s.path = path;
    try
    {
        if (remote(path))
        {
            s.key = bucket->key(path);
            s.status = statPath(path, s.original);
            s.length = s.original.size;
        }
        else s.local.setFileName(QString::fromStdString(path));
        writers[&s] = [&s] { return s.commit(); };
    }
    catch (const std::exception &) { s.status = -EIO; }
}

S3Store::File::~File()
{
    const std::lock_guard lock(gate);
    if (close()) qWarning("Failed to flush torrent file");
    writers.erase(m_state.get());
}

int S3Store::File::read(Size offset, char *out, int count) try
{
    const std::lock_guard lock(gate);
    auto &s = *m_state;
    if (s.status) return s.status;
    if (s.key.empty())
    {
        if (!s.local.isOpen() && !s.local.open(QIODevice::ReadOnly)) return -ENOENT;
        return s.local.seek(offset) ? static_cast<int>(s.local.read(out, count)) : -EIO;
    }
    if (offset < 0 || count < 0 || offset > s.length - count) return -ENOENT;
    return s.fetch(offset, out, count) ? -EIO : count;
}
catch (const std::exception &) { return -EIO; }

int S3Store::File::write(Size offset, const char *in, int count) try
{
    const std::lock_guard lock(gate);
    auto &s = *m_state;
    if (s.status && s.status != -ENOENT) return s.status;
    if (s.key.empty())
    {
        if (!s.local.isWritable())
        {
            s.local.close();
            if (!QDir().mkpath(QFileInfo(s.local).absolutePath()) || !s.local.open(QIODevice::ReadWrite)) return -EIO;
        }
        return s.local.seek(offset) ? static_cast<int>(s.local.write(in, count)) : -EIO;
    }
    if (bucket->readOnly) return -EROFS;
    if (offset < 0 || count < 0) return -EINVAL;
    int done = 0;
    while (done < count)
    {
        const Size base = offset - offset % Block;
        if (s.hot != base)
        {
            if (s.stage()) return -EIO;
            s.hot = -1;
            s.data.resize(Block);
            if (s.fetch(base, s.data.data(), Block)) return -EIO;
            s.hot = base;
        }
        const Size n = std::min<Size>(count - done, Block - offset % Block);
        std::memcpy(s.data.data() + offset % Block, in + done, n);
        s.changed = s.dirty = true;
        done += n;
        offset += n;
        s.length = std::max(s.length, offset);
        s.status = 0;
    }
    return done;
}
catch (const std::exception &) { return -EIO; }

int S3Store::File::close() try
{
    const std::lock_guard lock(gate);
    const int result = m_state->commit();
    m_state->local.close();
    return result;
}
catch (const std::exception &) { return -EIO; }

int S3Store::remove(const std::string &path) try
{
    const std::lock_guard lock(gate);
    if (remote(path)) return bucket->readOnly ? -EROFS : erase(bucket->key(path));
    QFile file(QString::fromStdString(path));
    return !file.exists() || file.remove() ? 0 : -EIO;
}
catch (const std::exception &) { return -EIO; }

// Copy and verify the entire torrent before unlinking any source. A retry can
// reuse completed targets or replace them according to libtorrent's move flag.
int S3Store::relocate(const std::vector<Move> &moves, Conflict conflict, bool &recheck) try
{
    const std::lock_guard lock(gate);
    struct Job { Move move; Info source; Info target; };
    std::vector<Job> jobs;
    std::set<std::string> sources, destinations;
    for (const auto &move : moves) sources.insert(move.from);
    for (const auto &move : moves)
    {
        if (move.from == move.to) continue;
        if (sources.contains(move.to) || !destinations.insert(move.to).second) return -EINVAL;
        if ((remote(move.from) || remote(move.to)) && bucket->readOnly) return -EROFS;
        Job job {move, {}, {}};
        const int dest = statPath(move.to, job.target);
        if (!dest)
        {
            if (conflict == Conflict::Fail) return -EEXIST;
            if (conflict == Conflict::Keep)
            {
                recheck = true;
                continue;
            }
        }
        else if (dest != -ENOENT) return dest;
        const int src = statPath(move.from, job.source);
        if (src == -ENOENT) continue;
        if (src) return src;
        jobs.push_back(job);
    }

    QByteArray buffer(Window, Qt::Uninitialized);
    for (auto &[move, source, target] : jobs)
    {
        if (!libraries.empty() && remote(move.from) && remote(move.to))
        {
            const auto destination = bucket->key(move.to);
            if (library(destination) != library(source.object)) return -EXDEV;
            if (linkObject(destination, source.object.substr(source.object.rfind('/') + 1), target.referenceTag))
                return -EIO;
            Info linked;
            if (statPath(move.to, linked) || linked.object != source.object || linked.tag != source.tag) return -EIO;
            target = linked;
            continue;
        }
        File input(move.from);
        QCryptographicHash digest(QCryptographicHash::Sha256);
        const auto copy = [&](Size offset, char *out, Size n)
        {
            while (n)
            {
                const int chunk = static_cast<int>(std::min(Window, n));
                if (input.read(offset, out, chunk) != chunk) return -EIO;
                digest.addData(QByteArrayView(out, chunk));
                offset += chunk;
                out += chunk;
                n -= chunk;
            }
            return 0;
        };
        if (remote(move.to))
        {
            if (publish(bucket->key(move.to), source.size, target, copy)) return -EIO;
        }
        else
        {
            const auto name = QString::fromStdString(move.to);
            QSaveFile output(name);
            if (!QDir().mkpath(QFileInfo(name).absolutePath()) || !output.open(QIODevice::WriteOnly)) return -EIO;
            for (Size pos = 0; pos < source.size; pos += Window)
            {
                const Size n = std::min(Window, source.size - pos);
                if (copy(pos, buffer.data(), n) || output.write(buffer.constData(), n) != n) return -EIO;
            }
            if (conflict != Conflict::Replace && QFile::exists(name)) return -EEXIST;
            if (!output.commit()) return -EIO;
        }
        Info check;
        if (statPath(move.to, check) || check.size != source.size) return -EIO;
        QCryptographicHash actual(QCryptographicHash::Sha256);
        File verify(move.to);
        for (Size pos = 0; pos < source.size; pos += Window)
        {
            const int n = static_cast<int>(std::min(Window, source.size - pos));
            if (verify.read(pos, buffer.data(), n) != n) return -EIO;
            actual.addData(QByteArrayView(buffer.constData(), n));
        }
        if (digest.result() != actual.result()) return -EIO;
        target = check;
    }
    // Recheck the whole set after the last copy. For long moves a source
    // or destination may have been changed by another application.
    for (const auto &[move, source, target] : jobs)
    {
        Info from, to;
        if (statPath(move.from, from) || statPath(move.to, to) || from != source || to != target) return -EIO;
    }
    for (const auto &job : jobs)
    {
        const auto &path = job.move.from;
        Info current;
        const int result = remote(path) ? erase(bucket->key(path), libraries.empty() ? job.source.tag : job.source.referenceTag)
            : (statPath(path, current) || current != job.source) ? -EIO : remove(path);
        if (result) qWarning("Verified torrent move left a source file behind");
    }
    return 0;
}
catch (const std::exception &) { return -EIO; }
