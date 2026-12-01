#include "updategithub.h"

#include <QtTest>

class UpdateGitHubTest : public QObject {
    Q_OBJECT

private slots:
    void ownerMigration()
    {
        const QString tag = "v2.4.0";
        const QString name = "Sange-2.4.0-amd64.deb";
        for (const QString repository : {QString("sykia/sange"), QString("sosanii/sange"),
                                         QString("new-owner/renamed-repository")}) {
            const auto apiUrl = QUrl("https://api.github.com/repos/" + repository + "/releases/123");
            QCOMPARE(UpdateGitHub::releaseRepository(apiUrl), repository);
            QVERIFY(UpdateGitHub::assetUrl(QUrl("https://github.com/" + repository + "/releases/download/" + tag + "/" + name),
                                          repository, tag, name));
        }
    }

    void rejectsUnexpectedUrls()
    {
        QVERIFY(UpdateGitHub::releaseRepository(QUrl("https://api.github.com.evil.test/repos/owner/repo/releases/123")).isEmpty());
        QVERIFY(UpdateGitHub::releaseRepository(QUrl("https://api.github.com/repos/owner/repo/releases/123?unexpected=1")).isEmpty());
        for (const char *url : {
            "https://github.com/other/sange/releases/download/v2.4.0/update.exe",
            "https://github.com/owner/sange/releases/download/v2.4.0/other.exe",
            "https://github.com/owner/sange/releases/download/v2.4.0/update.exe?x=1",
            "https://someone@github.com/owner/sange/releases/download/v2.4.0/update.exe",
            "http://github.com/owner/sange/releases/download/v2.4.0/update.exe"
        }) {
            QVERIFY(!UpdateGitHub::assetUrl(QUrl(QString::fromLatin1(url)), "owner/sange", "v2.4.0", "update.exe"));
        }
        QVERIFY(UpdateGitHub::downloadRedirect(QUrl("https://release-assets.githubusercontent.com/path?token=test")));
        QVERIFY(!UpdateGitHub::downloadRedirect(QUrl("https://user-controlled.githubusercontent.com/path")));
        QVERIFY(!UpdateGitHub::downloadRedirect(QUrl("http://release-assets.githubusercontent.com/path")));
    }

    void stableVersions()
    {
        QVERIFY(UpdateGitHub::stableVersion("2.10.0") > UpdateGitHub::stableVersion("2.9.9"));
        for (const char *version : {"2.3", "2.3.00", "2.3.0-rc.1", "2.3.0+dev", "2.3.0x", "2.3.9999999999999"}) {
            QVERIFY(UpdateGitHub::stableVersion(QString::fromLatin1(version)).isNull());
        }
    }
};

QTEST_APPLESS_MAIN(UpdateGitHubTest)
#include "tst_updategithub.moc"
