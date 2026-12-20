// SPDX-License-Identifier: GPL-2.0-or-later
#include "mediaoauth.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QRandomGenerator>
#include <QUrl>

using namespace Qt::Literals::StringLiterals;

namespace
{
    using Callback = std::function<void(const QJsonObject &)>;

    QString setting(const char *name)
    {
        return qEnvironmentVariable(QByteArray("MEDIA_OAUTH_"_ba + name).constData());
    }

    bool secure(const QString &value)
    {
        const QUrl url(value, QUrl::StrictMode);
        return url.isValid() && (url.scheme() == u"https") && !url.host().isEmpty()
            && url.userInfo().isEmpty() && !url.hasFragment() && !url.hasQuery();
    }

    QByteArray encode(const QString &value)
    {
        return QUrl::toPercentEncoding(value);
    }

    QByteArray randomValue()
    {
        quint32 words[8];
        QRandomGenerator::system()->fillRange(words);
        return QByteArray(reinterpret_cast<const char *>(words), sizeof(words)).toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
    }

    void fetch(QObject *owner, const QString &url, const QByteArray &authorization, const QByteArray &form, Callback done)
    {
        if (!secure(url) || authorization.contains('\r') || authorization.contains('\n'))
            return done({});

        auto *manager = new QNetworkAccessManager(owner);
        QNetworkRequest request {QUrl(url)};
        request.setTransferTimeout(10000);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        request.setRawHeader("Authorization", authorization);
        request.setRawHeader("Content-Type", "application/x-www-form-urlencoded");
        QNetworkReply *reply = form.isEmpty() ? manager->get(request) : manager->post(request, form);
        QObject::connect(reply, &QNetworkReply::finished, manager, [manager, reply, done]
        {
            manager->deleteLater();
            if ((reply->error() != QNetworkReply::NoError) || (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200))
                return done({});

            done(QJsonDocument::fromJson(reply->readAll()).object());
        });
    }

    void exchange(QObject *owner, const bool browser, const QByteArray &form, std::function<void(QByteArray)> done)
    {
        const QString id = setting(browser ? "LOGIN_ID" : "CLIENT_ID");
        const QString secret = setting(browser ? "LOGIN_SECRET" : "CLIENT_SECRET");
        if (id.isEmpty() || secret.isEmpty())
            return done({});

        const QByteArray basic = "Basic " + QByteArray(encode(id) + ':' + encode(secret)).toBase64();
        fetch(owner, setting("TOKEN_URL"), basic, form, [done](const QJsonObject &data)
        {
            if (data.value(u"token_type").toString().compare(u"Bearer", Qt::CaseInsensitive) != 0)
                return done({});

            done(data.value(u"access_token").toString().toUtf8());
        });
    }
}

QString MediaOAuth::loginUrl(QString &cookie)
{
    const QString resource = setting("RESOURCE");
    const QString url = setting("AUTHORIZE_URL");
    if (!secure(resource) || !secure(url) || setting("LOGIN_ID").isEmpty() || setting("SUBJECT").isEmpty())
        return {};

    const QByteArray state = randomValue();
    const QByteArray verifier = randomValue();
    const QByteArray challenge = QCryptographicHash::hash(verifier, QCryptographicHash::Sha256)
        .toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
    cookie = QString::fromLatin1("__Host-qbt-oauth=" + state + '.' + verifier + "; Secure; HttpOnly; SameSite=Lax; Path=/; Max-Age=300");
    return url + QString::fromLatin1("?response_type=code&scope=openid&client_id=" + encode(setting("LOGIN_ID"))
        + "&redirect_uri=" + encode(resource + u"/oauth/callback") + "&state=" + state
        + "&code_challenge_method=S256&code_challenge=" + challenge);
}

void MediaOAuth::login(QObject *owner, const QString &cookie, const QByteArray &state, const QByteArray &code, std::function<void(bool)> done)
{
    const QList<QByteArray> parts = cookie.toLatin1().split('.');
    if ((parts.size() != 2) || (parts[0] != state) || (state.size() != 43) || (parts[1].size() != 43)
        || code.isEmpty() || !secure(setting("RESOURCE")) || setting("SUBJECT").isEmpty())
        return done(false);

    const QByteArray form = "grant_type=authorization_code&code=" + QUrl::toPercentEncoding(QString::fromUtf8(code))
        + "&code_verifier=" + QUrl::toPercentEncoding(QString::fromLatin1(parts[1]))
        + "&redirect_uri=" + encode(setting("RESOURCE") + u"/oauth/callback");
    exchange(owner, true, form, [owner, done](const QByteArray &token)
    {
        if (token.isEmpty())
            return done(false);

        fetch(owner, setting("USERINFO_URL"), "Bearer " + token, {}, [done](const QJsonObject &user)
        {
            done(user.value(u"sub").toString() == setting("SUBJECT"));
        });
    });
}

void MediaOAuth::authorize(QObject *owner, const QString &token, std::function<void(bool)> done)
{
    exchange(owner, false, "grant_type=client_credentials&scope=introspection", [owner, token, done](const QByteArray &access)
    {
        if (access.isEmpty())
            return done(false);

        fetch(owner, setting("INTROSPECTION_URL"), "Bearer " + access, "token_type_hint=access_token&token=" + encode(token), [done](const QJsonObject &data)
        {
            const QString client = data.value(u"client_id").toString();
            const QString resource = setting("RESOURCE");
            const QString issuer = setting("ISSUER");
            const QString scope = setting("SCOPE");
            const QJsonValue aud = data.value(u"aud");
            const qint64 now = QDateTime::currentSecsSinceEpoch();
            done(data.value(u"active").toBool() && !client.isEmpty() && setting("ALLOWED_CLIENTS").split(u',').contains(client)
                && !issuer.isEmpty() && (data.value(u"iss").toString() == issuer)
                && !resource.isEmpty() && ((aud.toString() == resource) || aud.toArray().contains(resource))
                && !scope.isEmpty() && data.value(u"scope").toString().split(u' ').contains(scope)
                && (data.value(u"exp").toInteger() > now)
                && (!data.contains(u"nbf") || (data.value(u"nbf").toInteger(now + 1) <= now))
                && (!data.contains(u"grant_type") || (data.value(u"grant_type").toString() == u"client_credentials"))
                && (!data.contains(u"token_type") || (data.value(u"token_type").toString().compare(u"Bearer", Qt::CaseInsensitive) == 0)));
        });
    });
}
