#pragma once

#include <QObject>
#include <QHash>
#include <QQueue>
#include <QSet>
#include <QNetworkAccessManager>
#include <QNetworkDiskCache>

class QGraphicsPixmapItem;
class QGraphicsScene;
class QGraphicsView;
class QNetworkReply;
class QPixmap;
class QTimer;

// Displays standard XYZ/Web-Mercator raster tiles behind the GIS features.
// Online requests are limited to two concurrent downloads and use Qt's HTTP
// disk cache. Offline folders must use the conventional z/x/y.png layout.
class OSMTileLayer : public QObject {
    Q_OBJECT
public:
    explicit OSMTileLayer(QGraphicsScene* scene, QGraphicsView* view, QObject* parent = nullptr);
    ~OSMTileLayer() override;

    void setOnline(bool online);
    void setCacheOnly(bool cacheOnly);
    bool isOnline() const;
    void setOfflineDirectory(const QString& directory);
    QString offlineDirectory() const;
    void setTileUrlTemplate(const QString& urlTemplate);
    void refresh();

private slots:
    void processQueue();
    void onReplyFinished();

private:
    struct Tile {
        int z;
        int x;
        int y;
        QString key;
    };

    QString tileKey(int z, int x, int y) const;
    bool loadOfflineTile(const Tile& tile, QPixmap* pixmap) const;
    void displayTile(const Tile& tile, const QPixmap& pixmap);
    void enqueueTile(const Tile& tile);
    void removeUnusedTiles(const QSet<QString>& visibleKeys);

    void scheduleTileItemDeletion(QGraphicsPixmapItem* item);
    void clearTileItems();

    QGraphicsScene* scene_;
    QGraphicsView* view_;
    QNetworkAccessManager network_;
    QNetworkDiskCache* diskCache_;
    QTimer* queueTimer_;
    QHash<QString, QGraphicsPixmapItem*> items_;
    QHash<QNetworkReply*, Tile> replies_;
    QQueue<Tile> queue_;
    QSet<QString> queuedKeys_;
    QSet<QString> inFlightKeys_;
    QSet<QString> failedKeys_;
    QSet<QString> visibleKeys_;
    QString offlineDirectory_;
    QString tileUrlTemplate_;
    bool online_;
    bool cacheOnly_;
    int activeRequests_;
    QSet<QGraphicsPixmapItem*> pendingDeletion_;
};
