#include "osmtilelayer.h"

#include <QDir>
#include <QFile>
#include <QGraphicsPixmapItem>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QNetworkReply>
#include <QList>
#include <QNetworkRequest>
#include <QUrl>
#include <QPixmap>
#include <QStandardPaths>
#include <QTimer>
#include <QTransform>
#include <QtMath>
#include <QThread>
#include <QApplication>

#include <cmath>

namespace {
constexpr double earthCircumference = 2.0 * 3.14159265358979323846 * 6378137.0;
constexpr double halfWorld = earthCircumference / 2.0;
constexpr int tilePixels = 256;
constexpr int maxZoom = 19;
constexpr int maxConcurrentRequests = 2;
}

OSMTileLayer::OSMTileLayer(QGraphicsScene* scene, QGraphicsView* view, QObject* parent)
    : QObject(parent), scene_(scene), view_(view), diskCache_(new QNetworkDiskCache(this)),
      queueTimer_(new QTimer(this)), online_(true), cacheOnly_(false), activeRequests_(0) {
    tileUrlTemplate_ = QStringLiteral("https://tile.openstreetmap.org/{z}/{x}/{y}.png");
    QString cachePath = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (cachePath.isEmpty())
        cachePath = QDir::tempPath() + QStringLiteral("/gis-application-cache");
    const QString tileCachePath = cachePath + QStringLiteral("/osm-tiles");
    QDir().mkpath(tileCachePath);
    diskCache_->setCacheDirectory(tileCachePath);
    diskCache_->setMaximumCacheSize(512 * 1024 * 1024);
    network_.setCache(diskCache_);

    queueTimer_->setSingleShot(true);
    queueTimer_->setInterval(0);
    connect(queueTimer_, &QTimer::timeout, this, &OSMTileLayer::processQueue);
}

OSMTileLayer::~OSMTileLayer()
{
    if (queueTimer_)
        queueTimer_->stop();

    // Prevent callbacks from accessing members while they are being
    // destroyed, or accessing the scene after its destruction.
    const auto activeReplies = replies_.keys();

    for (QNetworkReply* reply : activeReplies) {
        if (!reply)
            continue;

        disconnect(reply, nullptr, this, nullptr);
        reply->abort();
    }

    replies_.clear();
    queue_.clear();
    queuedKeys_.clear();
    inFlightKeys_.clear();
}

void OSMTileLayer::setOnline(bool online) {
    if (online_ == online && !cacheOnly_)
        return;
    const bool wasCacheOnly = cacheOnly_;
    online_ = online;
    cacheOnly_ = false;
    if (!online_ || wasCacheOnly) {
        const auto activeReplies = replies_.keys();
        for (QNetworkReply* reply : activeReplies)
            reply->abort();
    }
    queue_.clear();
    queuedKeys_.clear();
    failedKeys_.clear();
    clearTileItems();
    refresh();
}

void OSMTileLayer::setCacheOnly(bool cacheOnly) {
    if (cacheOnly_ == cacheOnly && !online_)
        return;
    online_ = false;
    cacheOnly_ = cacheOnly;
    const auto activeReplies = replies_.keys();
    for (QNetworkReply* reply : activeReplies)
        reply->abort();
    queue_.clear();
    queuedKeys_.clear();
    failedKeys_.clear();
    clearTileItems();
    refresh();
}

bool OSMTileLayer::isOnline() const { return online_; }

void OSMTileLayer::setOfflineDirectory(const QString& directory) {
    offlineDirectory_ = directory;
    failedKeys_.clear();
    clearTileItems();
    refresh();
}

QString OSMTileLayer::offlineDirectory() const { return offlineDirectory_; }

void OSMTileLayer::setTileUrlTemplate(const QString& urlTemplate) {
    if (!urlTemplate.trimmed().isEmpty()) {
        tileUrlTemplate_ = urlTemplate.trimmed();
        failedKeys_.clear();
        clearTileItems();
        refresh();
    }
}

QString OSMTileLayer::tileKey(int z, int x, int y) const {
    return QStringLiteral("%1/%2/%3").arg(z).arg(x).arg(y);
}

bool OSMTileLayer::loadOfflineTile(const Tile& tile, QPixmap* pixmap) const {
    if (offlineDirectory_.isEmpty())
        return false;
    const QString base = QDir(offlineDirectory_).filePath(QString::number(tile.z) + QLatin1Char('/') +
                                                           QString::number(tile.x) + QLatin1Char('/'));
    const QString png = base + QString::number(tile.y) + QStringLiteral(".png");
    const QString jpg = base + QString::number(tile.y) + QStringLiteral(".jpg");
    const QString jpeg = base + QString::number(tile.y) + QStringLiteral(".jpeg");
    if (QFile::exists(png))
        return pixmap->load(png);
    if (QFile::exists(jpg))
        return pixmap->load(jpg);
    return pixmap->load(jpeg);
}

void OSMTileLayer::displayTile(const Tile& tile, const QPixmap& pixmap)
{
    if (pixmap.isNull() || !scene_)
        return;

    // Ignore results from requests that are no longer relevant.
    if (!visibleKeys_.contains(tile.key))
        return;

    QGraphicsPixmapItem* item = items_.value(tile.key, nullptr);

    if (item) {
        // Do not reuse an item that is no longer attached to our scene.
        if (item->scene() != scene_) {
            items_.remove(tile.key);
            item = nullptr;
        }
    }

    if (!item) {
        item = scene_->addPixmap(pixmap);
        item->setZValue(-100000.0);
        items_.insert(tile.key, item);
    }
    else {
        item->setPixmap(pixmap);
    }

    const double tileSize =
        earthCircumference / std::pow(2.0, tile.z);

    const double left = -halfWorld + tile.x * tileSize;
    const double top = halfWorld - tile.y * tileSize;

    Q_ASSERT(QThread::currentThread() == qApp->thread());

    Q_ASSERT(std::isfinite(left));
    Q_ASSERT(std::isfinite(top));
    Q_ASSERT(std::isfinite(tileSize));
    Q_ASSERT(tileSize > 0.0);

    QTransform transform;
    transform.scale(tileSize / tilePixels, -tileSize / tilePixels);

    item->setTransform(transform);
    item->setPos(left, top);
}

void OSMTileLayer::enqueueTile(const Tile& tile) {
    if (items_.contains(tile.key) || queuedKeys_.contains(tile.key) ||
        inFlightKeys_.contains(tile.key) || failedKeys_.contains(tile.key))
        return;

    if (!online_ && !cacheOnly_) {
        QPixmap pixmap;
        if (loadOfflineTile(tile, &pixmap))
            displayTile(tile, pixmap);
        else
            failedKeys_.insert(tile.key);
        return;
    }

    queue_.enqueue(tile);
    queuedKeys_.insert(tile.key);
}

void OSMTileLayer::removeUnusedTiles(const QSet<QString>& visibleKeys)
{
    /*
    for (auto it = items_.begin(); it != items_.end();) {
        if (visibleKeys.contains(it.key())) {
            ++it;
            continue;
        }

        QGraphicsPixmapItem* item = it.value();
        it = items_.erase(it);

        scheduleTileItemDeletion(item);
    }
    //*/
}

void OSMTileLayer::refresh() {
    if (!scene_ || !view_ || view_->viewport()->width() <= 0 || view_->viewport()->height() <= 0)
        return;

    const double scale = std::abs(view_->transform().m11());
    if (scale <= 0.0)
        return;

    const double sceneUnitsPerPixel = 1.0 / scale;
    int zoom = qBound(0, qRound(std::log2(earthCircumference / (tilePixels * sceneUnitsPerPixel))), maxZoom);

    const QRectF visible = view_->mapToScene(view_->viewport()->rect()).boundingRect();
    const double count = std::pow(2.0, zoom);

    const int minX = qBound(0, static_cast<int>(
        std::floor((visible.left() + halfWorld) / earthCircumference * count)),
                            static_cast<int>(count) - 1);
    const int maxX = qBound(0, static_cast<int>(
        std::floor((visible.right() + halfWorld) / earthCircumference * count)),
                            static_cast<int>(count) - 1);

    const int minY = qBound(0, static_cast<int>(
        std::floor((halfWorld - visible.bottom()) /
            earthCircumference * count)),
        static_cast<int>(count) - 1);
    const int maxY = qBound(0, static_cast<int>(
        std::floor((halfWorld - visible.top()) /
            earthCircumference * count)),
        static_cast<int>(count) - 1);

    QSet<QString> visibleKeys;
    QList<Tile> visibleTiles;
    for (int x = minX; x <= maxX; ++x) {
        for (int y = minY; y <= maxY; ++y) {
            Tile tile{zoom, x, y, tileKey(zoom, x, y)};
            visibleKeys.insert(tile.key);
            visibleTiles.push_back(tile);
        }
    }
    visibleKeys_ = visibleKeys;

    // Discard queued work for tiles that are no longer in the viewport.
    QQueue<Tile> retainedQueue;
    while (!queue_.isEmpty()) {
        const Tile queued = queue_.dequeue();
        if (visibleKeys.contains(queued.key))
            retainedQueue.enqueue(queued);
        else
            queuedKeys_.remove(queued.key);
    }
    queue_.swap(retainedQueue);

    // Abort stale in-flight requests so rapid panning does not keep downloading
    // tiles that the user is no longer viewing.
    QList<QNetworkReply*> staleReplies;
    for (auto it = replies_.cbegin(); it != replies_.cend(); ++it) {
        if (!visibleKeys.contains(it.value().key))
            staleReplies.push_back(it.key());
    }
    for (QNetworkReply* reply : staleReplies)
        reply->abort();

    for (const Tile& tile : visibleTiles)
        enqueueTile(tile);

    removeUnusedTiles(visibleKeys);
    if ((online_ || cacheOnly_) && !queue_.isEmpty() && !queueTimer_->isActive())
        queueTimer_->start();

    qDebug() << "OSM tiles:"
        << "items =" << items_.size()
        << "visible =" << visibleKeys_.size()
        << "queued =" << queue_.size()
        << "active =" << activeRequests_;
}

void OSMTileLayer::processQueue() {
    while ((online_ || cacheOnly_) && activeRequests_ < maxConcurrentRequests && !queue_.isEmpty()) {
        const Tile tile = queue_.dequeue();
        queuedKeys_.remove(tile.key);

        QString url = tileUrlTemplate_;
        url.replace(QStringLiteral("{z}"), QString::number(tile.z));
        url.replace(QStringLiteral("{x}"), QString::number(tile.x));
        url.replace(QStringLiteral("{y}"), QString::number(tile.y));

        QNetworkRequest request{QUrl(url)};
        request.setRawHeader("User-Agent", "GIS-Application/1.0 (Qt desktop GIS viewer)");
        request.setAttribute(QNetworkRequest::CacheLoadControlAttribute,
                             cacheOnly_ ? QNetworkRequest::AlwaysCache : QNetworkRequest::PreferNetwork);
        QNetworkReply* reply = network_.get(request);
        replies_.insert(reply, tile);
        inFlightKeys_.insert(tile.key);
        ++activeRequests_;
        connect(reply, &QNetworkReply::finished, this, &OSMTileLayer::onReplyFinished);
    }
}

void OSMTileLayer::onReplyFinished()
{
    QNetworkReply* reply = qobject_cast<QNetworkReply*>(sender());
    if (!reply)
        return;

    auto it = replies_.find(reply);
    if (it == replies_.end()) {
        reply->deleteLater();
        return;
    }

    const Tile tile = it.value();
    replies_.erase(it);

    inFlightKeys_.remove(tile.key);
    if (activeRequests_ > 0)
        --activeRequests_;

    if (reply->error() == QNetworkReply::OperationCanceledError && visibleKeys_.contains(tile.key)) {
        enqueueTile(tile);
    } else if ((online_ || cacheOnly_) && visibleKeys_.contains(tile.key)) {
        if (reply->error() == QNetworkReply::NoError) {
            QPixmap pixmap;
            if (pixmap.loadFromData(reply->readAll()))
                displayTile(tile, pixmap);
            else
                failedKeys_.insert(tile.key);
        } else if (reply->error() != QNetworkReply::OperationCanceledError) {
            failedKeys_.insert(tile.key);
        }
    }
    reply->deleteLater();

    if ((online_ || cacheOnly_) && !queue_.isEmpty() && !queueTimer_->isActive())
        queueTimer_->start();
}

void OSMTileLayer::scheduleTileItemDeletion(QGraphicsPixmapItem* item)
{
    if (!item || pendingDeletion_.contains(item))
        return;

    pendingDeletion_.insert(item);

    // Do not modify the scene here. Defer both detachment and
    // destruction until the current event handler has returned.
    QTimer::singleShot(0, this, [this, item]() {
        if (!pendingDeletion_.contains(item))
            return;

        pendingDeletion_.remove(item);

        if (item->scene())
            item->scene()->removeItem(item);

        delete item;
        });
}

void OSMTileLayer::clearTileItems()
{
    //*
    const auto items = items_.values();
    items_.clear();

    for (QGraphicsPixmapItem* item : items)
        scheduleTileItemDeletion(item);
    //*/
}