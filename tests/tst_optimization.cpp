#include <QtTest>
#include <QAudioDevice>
#include <QMediaDevices>
#include <QBuffer>
#include <QFile>
#include <QImage>
#include <QJsonDocument>
#include <QSemaphore>
#include <QTemporaryDir>
#include "collectionmodel.h"
#include "progressstore.h"
#include "artworkprocessor.h"
#include "audioeffects.h"

class OptimizationTests : public QObject {
    Q_OBJECT
private slots:
    void largeCollectionDropsSupersededResults() {
        CollectionModel model;
        QVariantList tracks;
        for (int i = 0; i < 10000; ++i) tracks.append(QVariantMap{{"urn", QString::number(i)}, {"title", QString("Track %1").arg(i, 5, 10, QLatin1Char('0'))}, {"duration", i}, {"user", QVariantMap{{"username", "Uploader"}}}});
        model.setSourceRows(tracks);
        QCOMPARE(model.rowCount(), 10000);
        QSignalSpy resets(&model, &QAbstractItemModel::modelReset);
        QSignalSpy changes(&model, &QAbstractItemModel::dataChanged);
        model.setSortKey("duration"); model.setDescending(true);
        QTRY_VERIFY(!model.busy());
        QCOMPARE(model.rows().first().toMap().value("duration").toInt(), 9999);
        // A large reverse sort must publish one range, not 10,000 GUI signals.
        QCOMPARE(changes.count(), 1);
        model.setQuery("Track 099");
        QTRY_VERIFY(!model.busy());
        QCOMPARE(model.rowCount(), 100);
        QCOMPARE(model.rows().first().toMap().value("duration").toInt(), 9999);
        model.setQuery("Track 000");
        QTest::qWait(130); // Let the old job start before replacing the source.
        model.setSourceRows({QVariantMap{{"title", "Replacement"}, {"duration", 7}}});
        model.setQuery("Replacement");
        QTRY_VERIFY(!model.busy());
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(model.rows().first().toMap().value("title").toString(), "Replacement");
        QCOMPARE(resets.count(), 0);
    }
    void stableSortKeepsDuplicatesAndMissingValues() {
        CollectionModel model;
        model.setSourceRows({QVariantMap{{"title", "Missing"}}, QVariantMap{{"title", "A"}, {"duration", 5}}, QVariantMap{{"title", "B"}, {"duration", 5}}, QVariantMap{{"title", "C"}, {"duration", 3}}});
        model.setSortKey("duration"); model.setDescending(true);
        QTRY_VERIFY(!model.busy());
        const auto rows = model.rows();
        QCOMPARE(rows[0].toMap().value("title").toString(), "A");
        QCOMPARE(rows[1].toMap().value("title").toString(), "B");
        QCOMPARE(rows.last().toMap().value("title").toString(), "Missing");
    }
    void progressPreservesWaveCheckpointsAndFlushesOnDestruction() {
        QTemporaryDir dir; const auto path = dir.filePath("progress.json");
        {
            ProgressStore store;
            store.submit(path, {{"account", "a"}, {"position", 100}}, "discovery");
            store.submit(path, {{"account", "a"}, {"position", 200}}, "library");
            store.submit(path, {{"account", "a"}, {"position", 300}}, "");
        }
        QFile file(path); QVERIFY(file.open(QIODevice::ReadOnly));
        const auto data = QJsonDocument::fromJson(file.readAll()).object(); file.close();
        QCOMPARE(data["current"].toObject()["position"].toInt(), 300);
        QCOMPARE(data["discovery"].toObject()["position"].toInt(), 100);
        QCOMPARE(data["library"].toObject()["position"].toInt(), 200);
        {
            ProgressStore store;
            store.submit(path, {{"account", "a"}, {"position", 400}}, "discovery"); store.flush();
            QVERIFY(QFile::remove(path)); store.reset();
            store.submit(path, {{"account", "b"}, {"position", 0}}, "");
        }
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto cleared = QJsonDocument::fromJson(file.readAll()).object();
        QVERIFY(!cleared.contains("discovery"));
        QCOMPARE(cleared["current"].toObject()["account"].toString(), "b");
    }
    void artworkCancelsObsoleteWorkAndBoundsDecode() {
        QTemporaryDir dir; const auto path = dir.filePath("widget/cover.png");
        ArtworkProcessor processor; QSignalSpy ready(&processor, &ArtworkProcessor::ready);
        auto png = [](QColor color) { QImage image(800,400,QImage::Format_RGB32); image.fill(color); QByteArray bytes; QBuffer buffer(&bytes); buffer.open(QIODevice::WriteOnly); image.save(&buffer,"PNG"); return bytes; };
        processor.process(png(Qt::red), path); processor.cancel();
        processor.process(png(Qt::blue), path);
        QTRY_VERIFY(!ready.isEmpty());
        QImage image(path); QCOMPARE(image.size(), QSize(256,128)); QCOMPARE(image.pixelColor(50,50), QColor(Qt::blue));
        ready.clear(); processor.process(QByteArray(2*1024*1024+1, 'x'), path);
        QTest::qWait(100); QCOMPARE(ready.count(), 0);
        QCOMPARE(QImage(path).pixelColor(50,50), QColor(Qt::blue));
    }
    void audioWorkerProcessesWhileGuiDoesNotDispatch() {
        const auto device = QMediaDevices::defaultAudioOutput();
        if (device.isNull()) QSKIP("No audio output device available");
        QAudioFormat format; format.setSampleRate(48000); format.setChannelCount(2); format.setSampleFormat(QAudioFormat::Float);
        if (!device.isFormatSupported(format)) QSKIP("Float audio output unavailable");
        QByteArray samples(format.bytesForFrames(2048), '\0');
        AudioEffects effects;
        effects.setRouting(true, false, device, 0);
        effects.enqueue(QAudioBuffer(samples, format));
        // No processEvents: DSP, sink and pump must run independently of the GUI.
        QElapsedTimer clock; clock.start();
        while (effects.processed().isEmpty() && clock.elapsed() < 2000) QThread::msleep(5);
        QVERIFY2(!effects.processed().isEmpty(), qPrintable(effects.error()));
        effects.clear(); QVERIFY(effects.processed().isEmpty());
        effects.setRouting(false, false, device, 0);
        effects.enqueue(QAudioBuffer(samples, format));
        QTest::qWait(50); QVERIFY(effects.processed().isEmpty());
    }
};
QTEST_MAIN(OptimizationTests)
#include "tst_optimization.moc"
