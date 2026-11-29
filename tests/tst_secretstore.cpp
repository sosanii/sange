#include "secretstore.h"
#include <QtTest>
#include <QUuid>
#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
#undef signals
#include <libsecret/secret.h>
#include <thread>
#endif

class SecretStoreTest : public QObject {
    Q_OBJECT
private slots:
#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
    void saveSessionForRestart() {
        if (!qEnvironmentVariableIsSet("SCRIP_TEST_PRIVATE_KEYRING"))
            QSKIP("Requires the disposable Secret Service test runner");
        AuthStorage storage(systemSecretStore());
        QVERIFY(storage.save("session", {{"access_token", "fixture-access"},
            {"refresh_token", "fixture-refresh"}, {"user_session", true}}));
    }
    void restoreSessionAfterRestart() {
        if (!qEnvironmentVariableIsSet("SCRIP_TEST_PRIVATE_KEYRING"))
            QSKIP("Requires the disposable Secret Service test runner");
        AuthStorage storage(systemSecretStore());
        QJsonObject session;
        bool loaded = false;
        // Linux startup loads on a worker thread, then saves on the UI thread.
        std::thread reader([&] { loaded = storage.load("session", {}, session); });
        reader.join();
        QVERIFY(loaded);
        QCOMPARE(session.value("refresh_token").toString(), QString("fixture-refresh"));
        QVERIFY(session.value("user_session").toBool());
        QVERIFY(storage.remove("session", {}));
    }
    void lockedRecordIsNotMissing() {
        if (!qEnvironmentVariableIsSet("SCRIP_TEST_PRIVATE_KEYRING"))
            QSKIP("Requires the disposable Secret Service test runner");
        auto store = systemSecretStore();
        const auto key = "scrip-test-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
        QVERIFY(store->write(key, "fixture-secret"));
        auto *service = secret_service_get_sync(SECRET_SERVICE_NONE, nullptr, nullptr);
        QVERIFY(service);
        auto *collection = secret_collection_for_alias_sync(service, SECRET_COLLECTION_DEFAULT,
            SECRET_COLLECTION_NONE, nullptr, nullptr);
        QVERIFY(collection);
        GList *objects = g_list_append(nullptr, collection);
        const int locked = secret_service_lock_sync(service, objects, nullptr, nullptr, nullptr);
        g_list_free(objects);
        QVERIFY(locked > 0);
        QByteArray value;
        const bool read = store->read(key, value);
        g_object_unref(collection);
        g_object_unref(service);
        QVERIFY(!read);
        QVERIFY(value.isEmpty());
    }
#endif
    void roundTrip() {
        // Отдельная запись с уникальным именем, без пользовательских секретов.
        auto store = systemSecretStore();
        const auto key = "scrip-test-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
        QByteArray value;
        QVERIFY(store->read(key, value)); QVERIFY(value.isEmpty());
        const bool written = store->write(key, "fixture-secret");
        if (!written) { store->remove(key); QFAIL("Системное хранилище недоступно для записи"); }
        const bool read = store->read(key, value);
        const bool updated = store->write(key, "updated-fixture");
        QByteArray replacement;
        const bool reread = store->read(key, replacement);
        const bool removed = store->remove(key);
        QVERIFY(read); QCOMPARE(value, QByteArray("fixture-secret"));
        QVERIFY(updated); QVERIFY(reread); QCOMPARE(replacement, QByteArray("updated-fixture")); QVERIFY(removed);
        QVERIFY(store->read(key, value)); QVERIFY(value.isEmpty());
        QVERIFY(store->remove(key));
    }
    void unavailable() {
        auto store = systemSecretStore();
        QByteArray value;
        QVERIFY(!store->read("scrip-test-unavailable", value));
        QVERIFY(value.isEmpty());
        QVERIFY(!store->write("scrip-test-unavailable", "fixture-secret"));
        QVERIFY(!store->remove("scrip-test-unavailable"));
    }
};
QTEST_GUILESS_MAIN(SecretStoreTest)
#include "tst_secretstore.moc"
