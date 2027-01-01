#include "mainwidget.h"

#include "ui_mainwidget.h"

#include "giscoordinatesconverterwebmercator.h"

#include <QDebug>
#include <QDoubleValidator>
#include <QScrollBar>
#include <QWheelEvent>
#include <QFileDialog>
#include <QStyle>
#include <QScreen>
#include <QLabel>
#include <QTimer>
#include <QDir>
#include <QGraphicsEllipseItem>

#include <algorithm>
#include <cmath>

static constexpr double mapCenterDefaultLongitude = 27;
static constexpr double mapCenterDefaultLatitude = 51;

MainWidget::MainWidget(QWidget *parent)
    : QWidget(parent),
      ui(new Ui::MainWidget),
      readerConvertDecorator_(new GisFileReaderConvertDecorator),
      diameterPrimitives_(0),
      scene_(new QGraphicsScene(this)),
      clippingRectItem_(nullptr),
      trajectoryBeginItem_(nullptr),
      trajectoryEndItem_(nullptr),
      trajectoryLineItem_(nullptr),
      mode_(ModeNone),
      osmTileLayer_(nullptr),
      attributionLabel_(nullptr),
      tileRefreshTimer_(new QTimer(this)) {
    ui->setupUi(this);
    windowToCenter();

    ui->radioNone->setChecked(true);
    ui->radioTrajectory->setChecked(false);
    ui->radioClipping->setChecked(false);

    ui->lineGeoCenterLong->setValidator(new QDoubleValidator(-180, 180, 5));
    ui->lineGeoCenterLat->setValidator(new QDoubleValidator(-85.05112878, 85.05112878, 5));

    ui->lineGeoCenterLong->setText(QString::number(mapCenterDefaultLongitude, 'f', 5));
    ui->lineGeoCenterLat->setText(QString::number(mapCenterDefaultLatitude, 'f', 5));

    updateConverter(mapCenterDefaultLongitude, mapCenterDefaultLatitude);

    ui->graphicsView->setScene(scene_);
    constexpr double halfWorld = 20037508.342789244;
    scene_->setSceneRect(-halfWorld, -halfWorld, halfWorld * 2.0, halfWorld * 2.0);
    ui->graphicsView->setSceneRect(scene_->sceneRect());

    ui->graphicsView->verticalScrollBar()->installEventFilter(this);
    ui->graphicsView->viewport()->installEventFilter(this);
    ui->graphicsView->installEventFilter(this);

    ui->graphicsView->setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform |
                                     QPainter::TextAntialiasing);

    // Scene units are metres. A 0.25 scale gives a useful city-level initial
    // view (approximately OSM zoom 15) while retaining north-up orientation.
    ui->graphicsView->setTransform(QTransform(0.25, 0, 0, 0, -0.25, 0, 0, 0, 1));
    ui->graphicsView->setTransformationAnchor(QGraphicsView::AnchorUnderMouse);

    osmTileLayer_ = new OSMTileLayer(scene_, ui->graphicsView, this);
    tileRefreshTimer_->setSingleShot(true);
    tileRefreshTimer_->setInterval(90);
    connect(tileRefreshTimer_, &QTimer::timeout, osmTileLayer_, &OSMTileLayer::refresh);
    connect(ui->graphicsView->horizontalScrollBar(), &QScrollBar::valueChanged,
            this, &MainWidget::scheduleTileRefresh);
    connect(ui->graphicsView->verticalScrollBar(), &QScrollBar::valueChanged,
            this, &MainWidget::scheduleTileRefresh);

    attributionLabel_ = new QLabel(
        QStringLiteral("<a href=\"https://www.openstreetmap.org/copyright\">&copy; OpenStreetMap contributors</a>"),
        ui->graphicsView->viewport());
    attributionLabel_->setTextFormat(Qt::RichText);
    attributionLabel_->setTextInteractionFlags(Qt::TextBrowserInteraction);
    attributionLabel_->setOpenExternalLinks(true);
    attributionLabel_->setStyleSheet(QStringLiteral("QLabel { background: rgba(255,255,255,220); padding: 3px 5px; }"));
    attributionLabel_->adjustSize();
    updateAttributionPosition();

    const GAPoint initialCenter = GisCoordinatesConverterWebMercator().transformCoordinate(
        GAPoint(mapCenterDefaultLongitude, mapCenterDefaultLatitude));
    ui->graphicsView->centerOn(initialCenter.x(), initialCenter.y());
    osmTileLayer_->refresh();
}

MainWidget::~MainWidget()
{
    delete osmTileLayer_;
    osmTileLayer_ = nullptr;

    delete ui;
}

bool MainWidget::eventFilter(QObject *target, QEvent *event) {
    if (target == ui->graphicsView->verticalScrollBar() && event->type() == QEvent::Wheel) {
        return processEventScrollBarWheel(event);
    }
    if (target == ui->graphicsView->viewport()) {
        if (event->type() == QEvent::Resize)
            updateAttributionPosition();
        const bool handled = processEventViewportMouse(event);
        if (event->type() == QEvent::Resize)
            scheduleTileRefresh();
        return handled;
    }

    return QWidget::eventFilter(target, event);
}

bool MainWidget::processEventScrollBarWheel(QEvent *event) {
    auto *wheelEvent = static_cast<QWheelEvent *>(event);
    double scale = wheelEvent->angleDelta().y() > 0 ? 1.2 : 1.0 / 1.2;
    ui->graphicsView->scale(scale, scale);
    scheduleTileRefresh();

    return true;
}

bool MainWidget::processEventViewportMouse(QEvent *event) {
    if (event->type() == QEvent::Wheel) {
        auto *wheelEvent = static_cast<QWheelEvent *>(event);
        const double factor = wheelEvent->angleDelta().y() > 0 ? 1.2 : 1.0 / 1.2;
        ui->graphicsView->scale(factor, factor);
        scheduleTileRefresh();
        return true;
    }

    static int lastMousePressPosX;
    static int lastMousePressPosY;
    static ulong mousePressTimestamp;
    static const ulong thresholdTime = 3000;
    static bool isMousePressed = false;

    int deltaX = 0;
    int deltaY = 0;

    if (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonRelease ||
        event->type() == QEvent::MouseMove) {
        auto *mouseEvent = static_cast<QMouseEvent *>(event);
        const bool leftButtonEvent = mouseEvent->type() == QEvent::MouseMove
                                         ? (mouseEvent->buttons() & Qt::LeftButton)
                                         : mouseEvent->button() == Qt::LeftButton;
        if (leftButtonEvent || mouseEvent->type() == QEvent::MouseMove) {
            switch (mouseEvent->type()) {
                case QEvent::MouseButtonPress:
                    isMousePressed = true;

                    lastMousePressPosX = mouseEvent->x();
                    lastMousePressPosY = mouseEvent->y();
                    mousePressTimestamp = mouseEvent->timestamp();
                    break;
                case QEvent::MouseButtonRelease:
                    isMousePressed = false;
                    scheduleTileRefresh();

                    if (mouseEvent->timestamp() - mousePressTimestamp < thresholdTime) {
                        switch (mode_) {
                            case ModeTrajectorySelecting:
                                addTrajectoryPoint(mouseEvent->pos());
                                break;
                            case ModeMapClipping:
                                if (clippingRectItem_) {
                                    clipMap();
                                } else {
                                    addClippingBeginPoint(mouseEvent->pos());
                                }
                                break;
                        }
                    }
                    break;
                case QEvent::MouseMove:
                    showCursorCoordinates(mouseEvent->pos());
                    if (isMousePressed) {
                        deltaX = static_cast<int>(mouseEvent->x() - lastMousePressPosX);
                        deltaY = static_cast<int>(mouseEvent->y() - lastMousePressPosY);

                        ui->graphicsView->horizontalScrollBar()->setValue(
                            ui->graphicsView->horizontalScrollBar()->value() - deltaX);
                        ui->graphicsView->verticalScrollBar()->setValue(
                            ui->graphicsView->verticalScrollBar()->value() - deltaY);
                        scheduleTileRefresh();

                        lastMousePressPosX = mouseEvent->x();
                        lastMousePressPosY = mouseEvent->y();
                    } else if (mode_ == ModeMapClipping && clippingRectItem_) {
                        addClippingEndPoint(mouseEvent->pos());
                    }

                    break;
                default:
                    break;
            }
        }
    }

    return false;
}

void MainWidget::on_pushOpenMap_clicked() {
    QString filename =
        QFileDialog::getOpenFileName(this, "Open map", QString(), "Map files *.shp *.tab");

    if (filename.isEmpty()) {
        qDebug() << "Filename is empty";
        return;
    }

    clearClippingRectangleLines();
    clearMap();
    readMap(filename);
    calculateDiameterPrimitives();
    drawMap();
    fitViewUnderCurrentMap();
}

void MainWidget::windowToCenter() {
    QList<QScreen *> screens = qApp->screens();
    if (screens.count() > 0) {
        setGeometry(QStyle::alignedRect(Qt::LeftToRight, Qt::AlignCenter, size(),
                                        screens.first()->availableGeometry()));
    }
}

void MainWidget::drawMap() {
    QPen pen(QColor(0x635c44), 2);
    pen.setCosmetic(true);
    QColor polygonFill(0xb5, 0xa8, 0x7c, 85);

    for (const GisEntity &entity : readerConvertDecorator_->entities()) {
        QPolygonF poly;
        for (const GAPoint &point : entity.points()) {
            poly.push_back(QPointF(point.x(), point.y()));
        }
        mapItems_.push_back(scene_->addPolygon(poly, pen, QBrush(polygonFill)));
    }
}

void MainWidget::clearMap() {
    for (QGraphicsPolygonItem *mapItem : mapItems_) {
        delete mapItem;
    }
    mapItems_.clear();

    clearClippingItems();
    clearTrajectoryItems();
}

void MainWidget::clearClippingItems() {
    delete clippingRectItem_;
    clippingRectItem_ = nullptr;
}

void MainWidget::clearTrajectoryItems() {
    delete trajectoryBeginItem_;
    trajectoryBeginItem_ = nullptr;

    delete trajectoryEndItem_;
    trajectoryEndItem_ = nullptr;

    delete trajectoryLineItem_;
    trajectoryLineItem_ = nullptr;
}

void MainWidget::fitViewUnderCurrentMap() {
    QRectF mapRect(QPointF(readerConvertDecorator_->minX(), readerConvertDecorator_->minY()),
                   QPointF(readerConvertDecorator_->maxX(), readerConvertDecorator_->maxY()));
    if (mapRect.isNull() || mapRect.isEmpty()) {
        scheduleTileRefresh();
        return;
    }

    ui->graphicsView->fitInView(mapRect, Qt::KeepAspectRatio);
    scheduleTileRefresh();

    // drawCurrentMapBoundingRect();

    qDebug() << "Map min X:" << QString::number(readerConvertDecorator_->minX(), 'f', 2)
             << "Map max X:" << QString::number(readerConvertDecorator_->maxX(), 'f', 2)
             << "Map min Y:" << QString::number(readerConvertDecorator_->minY(), 'f', 2)
             << "Map max Y:" << QString::number(readerConvertDecorator_->maxY(), 'f', 2);
}

void MainWidget::drawCurrentMapBoundingRect() {
    QPen pen(Qt::red);
    pen.setWidth(1);
    pen.setCosmetic(true);
    QBrush brush(Qt::red);
    QRectF rect(QPointF(readerConvertDecorator_->minX(), readerConvertDecorator_->minY()),
                QPointF(readerConvertDecorator_->maxX(), readerConvertDecorator_->maxY()));
    scene_->addRect(rect, pen);
}

void MainWidget::readMap(const QString &filename) {
    GisFileReader *fileReader = gisCreateGisFileReader(filename.toStdString());

    if (!fileReader) {
        qDebug() << "Error create GisFileReader object";
        return;
    }

    readerConvertDecorator_->setGisFileReader(fileReader);
    if (!readerConvertDecorator_->readFile())
        qDebug() << "Error reading GIS file:" << filename;

    for (auto &entity : readerConvertDecorator_->entities()) {
        qDebug() << QString::fromStdString(entity.fieldsToString()) << entity.points().size();
    }
}

void MainWidget::calculateDiameterPrimitives(double sizeFactor) {
    double mapWidth = std::abs(readerConvertDecorator_->maxX() - readerConvertDecorator_->minX());
    double mapHeight = std::abs(readerConvertDecorator_->maxY() - readerConvertDecorator_->minY());
    diameterPrimitives_ = (mapWidth + mapHeight) * sizeFactor;
}

void MainWidget::addClippingBeginPoint(const QPoint &point) {
    clippingRect_.setTopLeft(ui->graphicsView->mapToScene(point));
    addClippingEndPoint(point);
}

void MainWidget::addClippingEndPoint(const QPoint &point) {
    clippingRect_.setBottomRight(ui->graphicsView->mapToScene(point));
    clearClippingItems();

    QBrush brushPen(QColor(0x0182b8));
    QPen pen(brushPen, 2);
    pen.setCosmetic(true);

    QColor colorBrush(0x0182b8);
    colorBrush.setAlpha(50);
    QBrush brush(colorBrush);

    clippingRectItem_ = scene_->addRect(clippingRect_, pen, brush);
}

void MainWidget::clipMap() {
    ui->lineClipTopLeftX->setText(QString::number(clippingRect_.topLeft().x(), 'f', 5));
    ui->lineClipTopLeftY->setText(QString::number(clippingRect_.topLeft().y(), 'f', 5));
    ui->lineClipBottomRightX->setText(QString::number(clippingRect_.bottomRight().x(), 'f', 5));
    ui->lineClipBottomRightY->setText(QString::number(clippingRect_.bottomRight().y(), 'f', 5));

    readerConvertDecorator_->clipPolygons(clippingRect_.x(), clippingRect_.y(),
                                          clippingRect_.right(), clippingRect_.bottom());
    clearMap();
    drawMap();
}

void MainWidget::addTrajectoryPoint(const QPoint &point) {
    QPointF pointMapped = ui->graphicsView->mapToScene(point);

    if (!trajectoryBeginItem_ || trajectoryLineItem_) {
        clearTrajectoryItems();
        addTrajectoryPointBegin(pointMapped);
    } else {
        addTrajectoryPointEnd(pointMapped);
    }

    updateTrajectoryDataGui();
}

void MainWidget::addTrajectoryPointBegin(const QPointF& point)
{
    trajectoryPointBegin_ = GAPoint(point.x(), point.y());

    // Keep the marker approximately 12 screen pixels in diameter.
    const double scale = std::abs(ui->graphicsView->transform().m11());
    const double diameter = scale > 0.0 ? 12.0 / scale : 12.0;

    trajectoryBeginItem_ = scene_->addEllipse(
        point.x() - diameter / 2.0,
        point.y() - diameter / 2.0,
        diameter,
        diameter,
        QPen(Qt::NoPen),
        QBrush(QColor(0x80, 0xb3, 0xf2)));

    trajectoryBeginItem_->setZValue(100000.0);
}

void MainWidget::addTrajectoryPointEnd(const QPointF& point)
{
    trajectoryPointEnd_ = GAPoint(point.x(), point.y());

    const double scale = std::abs(ui->graphicsView->transform().m11());
    const double diameter = scale > 0.0 ? 8.0 / scale : 8.0;

    trajectoryEndItem_ = scene_->addEllipse(
        point.x() - diameter / 2.0,
        point.y() - diameter / 2.0,
        diameter,
        diameter,
        QPen(Qt::NoPen),
        QBrush(QColor(0x80, 0xb3, 0xf2)));

    QPen pen(QColor(0x80, 0xb3, 0xf2), 2);
    pen.setStyle(Qt::DotLine);
    pen.setCosmetic(true);

    trajectoryLineItem_ = scene_->addLine(
        QLineF(trajectoryPointBegin_.x(),
            trajectoryPointBegin_.y(),
            trajectoryPointEnd_.x(),
            trajectoryPointEnd_.y()),
        pen);

    trajectoryEndItem_->setZValue(100000.0);
    trajectoryLineItem_->setZValue(100000.0);
}

void MainWidget::updateTrajectoryDataGui() {
    ui->lineProjX->setText(QString::number(trajectoryPointBegin_.x(), 'f', 5));
    ui->lineProjY->setText(QString::number(trajectoryPointBegin_.y(), 'f', 5));

    GAPoint trajectoryPointBeginGeo =
        readerConvertDecorator_->coordinatesConverter()->transformCoordinateBack(
            trajectoryPointBegin_);

    ui->lineGeoLong->setText(QString::number(trajectoryPointBeginGeo.x(), 'f', 5));
    ui->lineGeoLat->setText(QString::number(trajectoryPointBeginGeo.y(), 'f', 5));

    if (!trajectoryEndItem_) {
        ui->lineDistance->clear();
        ui->lineHeadingAngle->clear();
        return;
    }

    const GAPoint trajectoryPointEndGeo =
        readerConvertDecorator_->coordinatesConverter()->transformCoordinateBack(trajectoryPointEnd_);

    constexpr double earthRadiusMeters = 6371008.8;
    constexpr double degreesToRadians = 3.14159265358979323846 / 180.0;
    const double latitude1 = trajectoryPointBeginGeo.y() * degreesToRadians;
    const double latitude2 = trajectoryPointEndGeo.y() * degreesToRadians;
    const double deltaLatitude = latitude2 - latitude1;
    const double deltaLongitude =
        (trajectoryPointEndGeo.x() - trajectoryPointBeginGeo.x()) * degreesToRadians;
    const double haversine = std::sin(deltaLatitude / 2.0) * std::sin(deltaLatitude / 2.0) +
        std::cos(latitude1) * std::cos(latitude2) *
        std::sin(deltaLongitude / 2.0) * std::sin(deltaLongitude / 2.0);
    const double haversineClamped = std::max(0.0, std::min(1.0, haversine));
    const double distance = 2.0 * earthRadiusMeters *
        std::atan2(std::sqrt(haversineClamped), std::sqrt(1.0 - haversineClamped));

    const double bearingY = std::sin(deltaLongitude) * std::cos(latitude2);
    const double bearingX = std::cos(latitude1) * std::sin(latitude2) -
        std::sin(latitude1) * std::cos(latitude2) * std::cos(deltaLongitude);
    double heading = std::atan2(bearingY, bearingX) / degreesToRadians;
    heading = std::fmod(heading + 360.0, 360.0);

    ui->lineDistance->setText(QString::number(distance, 'f', 2));
    ui->lineHeadingAngle->setText(QString::number(heading, 'f', 2));
}

void MainWidget::updateConverter(double mapCenterLongitude, double mapCenterLatitude) {
    Q_UNUSED(mapCenterLongitude);
    Q_UNUSED(mapCenterLatitude);
    readerConvertDecorator_->setCoordinatesConverter(new GisCoordinatesConverterWebMercator);
    if (readerConvertDecorator_->gisFileReader())
        readerConvertDecorator_->readFile();
}

void MainWidget::updateConverter() {
    double mapCenterLongitude = ui->lineGeoCenterLong->text().toDouble();
    double mapCenterLatitude = ui->lineGeoCenterLat->text().toDouble();

    updateConverter(mapCenterLongitude, mapCenterLatitude);
}

void MainWidget::clearClippingRectangleLines() {
    ui->lineClipTopLeftX->clear();
    ui->lineClipTopLeftY->clear();
    ui->lineClipBottomRightX->clear();
    ui->lineClipBottomRightY->clear();
}

void MainWidget::showCursorCoordinates(const QPoint &point) {
    QPointF pointMapped = ui->graphicsView->mapToScene(point);
    ui->lineX->setText(QString::number(pointMapped.x(), 'f', 5));
    ui->lineY->setText(QString::number(pointMapped.y(), 'f', 5));
}

void MainWidget::redrawMapAfterChangeCenter() {
    const double longitude = ui->lineGeoCenterLong->text().toDouble();
    const double latitude = ui->lineGeoCenterLat->text().toDouble();
    if (longitude < -180.0 || longitude > 180.0 || latitude < -85.05112878 || latitude > 85.05112878)
        return;
    const GAPoint center = GisCoordinatesConverterWebMercator().transformCoordinate(GAPoint(longitude, latitude));
    ui->graphicsView->centerOn(center.x(), center.y());
    scheduleTileRefresh();
}
void MainWidget::on_lineGeoCenterLong_editingFinished() { redrawMapAfterChangeCenter(); }

void MainWidget::on_lineGeoCenterLat_editingFinished() { redrawMapAfterChangeCenter(); }

void MainWidget::on_radioNone_clicked() {
    mode_ = ModeNone;
    clearTrajectoryItems();
    clearClippingItems();
}


void MainWidget::on_radioTrajectory_clicked() {
    mode_ = ModeTrajectorySelecting;
    clearClippingItems();
}

void MainWidget::on_radioClipping_clicked() {
    mode_ = ModeMapClipping;
    clearTrajectoryItems();
}

void MainWidget::on_comboMapSource_currentIndexChanged(int index) {
    if (!osmTileLayer_)
        return;
    if (index == 0) {
        osmTileLayer_->setOnline(true);
    } else if (index == 1) {
        osmTileLayer_->setCacheOnly(true);
    } else {
        if (offlineTileDirectory_.isEmpty()) {
            on_pushOfflineTiles_clicked();
            if (offlineTileDirectory_.isEmpty()) {
                ui->comboMapSource->setCurrentIndex(0);
                return;
            }
        }
        osmTileLayer_->setOnline(false);
        osmTileLayer_->setOfflineDirectory(offlineTileDirectory_);
    }
    scheduleTileRefresh();
}

void MainWidget::on_pushOfflineTiles_clicked() {
    const QString directory = QFileDialog::getExistingDirectory(
        this, QStringLiteral("Select offline XYZ tile directory"), offlineTileDirectory_);
    if (directory.isEmpty())
        return;
    if (!QDir(directory).exists())
        return;
    offlineTileDirectory_ = directory;
    osmTileLayer_->setOnline(false);
    osmTileLayer_->setOfflineDirectory(directory);
    ui->comboMapSource->setCurrentIndex(2);
}

void MainWidget::scheduleTileRefresh() {
    if (tileRefreshTimer_)
        tileRefreshTimer_->start();
}

void MainWidget::updateAttributionPosition() {
    if (!attributionLabel_ || !ui->graphicsView)
        return;
    const int margin = 6;
    attributionLabel_->move(ui->graphicsView->viewport()->width() - attributionLabel_->width() - margin,
                            ui->graphicsView->viewport()->height() - attributionLabel_->height() - margin);
    attributionLabel_->raise();
}

void MainWidget::on_pushRestoreMap_clicked() {
    readerConvertDecorator_->restorePolygons();
    clearClippingRectangleLines();
    clearMap();
    drawMap();
}
