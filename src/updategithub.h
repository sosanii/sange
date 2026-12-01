#pragma once

#include <QRegularExpression>
#include <QUrl>
#include <QVersionNumber>

namespace UpdateGitHub {

inline const QUrl latest(QStringLiteral("https://api.github.com/repositories/1401217473/releases/latest"));

inline bool httpsHost(const QUrl &url, const QString &host)
{
    return url.isValid() && url.scheme() == QStringLiteral("https") && url.host() == host
        && url.port() == -1 && url.authority() == host && !url.hasFragment();
}

inline QString releaseRepository(const QUrl &url)
{
    static const QRegularExpression path(QStringLiteral(
        "\\A/repos/([A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+)/releases/[1-9][0-9]*\\z"));
    if (!httpsHost(url, QStringLiteral("api.github.com")) || url.hasQuery())
        return {};
    return path.match(url.path(QUrl::FullyEncoded)).captured(1);
}

inline QVersionNumber stableVersion(const QString &version)
{
    static const QRegularExpression pattern(QStringLiteral(
        "\\A(?:0|[1-9][0-9]*)\\.(?:0|[1-9][0-9]*)\\.(?:0|[1-9][0-9]*)\\z"));
    if (!pattern.match(version).hasMatch())
        return {};
    const auto parsed = QVersionNumber::fromString(version);
    return parsed.segmentCount() == 3 ? parsed : QVersionNumber{};
}

inline bool assetUrl(const QUrl &url, const QString &repository, const QString &tag, const QString &name)
{
    static const QRegularExpression assetName(QStringLiteral("\\A[A-Za-z0-9][A-Za-z0-9._-]*\\z"));
    return !repository.isEmpty() && assetName.match(name).hasMatch()
        && httpsHost(url, QStringLiteral("github.com")) && !url.hasQuery()
        && url.path(QUrl::FullyEncoded) == "/" + repository + "/releases/download/" + tag + "/" + name;
}

inline bool downloadRedirect(const QUrl &url)
{
    return httpsHost(url, QStringLiteral("release-assets.githubusercontent.com"))
        || httpsHost(url, QStringLiteral("objects.githubusercontent.com"));
}

}
