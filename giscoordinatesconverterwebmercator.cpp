#include "giscoordinatesconverterwebmercator.h"

#include "gapoint.h"

#include <algorithm>
#include <cmath>

namespace {
constexpr double earthRadius = 6378137.0;
constexpr double maxLatitude = 85.0511287798066;
constexpr double degreesToRadians = 3.14159265358979323846 / 180.0;
constexpr double radiansToDegrees = 180.0 / 3.14159265358979323846;
}

GAPoint GisCoordinatesConverterWebMercator::transformCoordinate(const GAPoint& sourceCoordinate) {
    const double longitude = std::max(-180.0, std::min(180.0, sourceCoordinate.x()));
    const double latitude = std::max(-maxLatitude, std::min(maxLatitude, sourceCoordinate.y()));
    const double lonRadians = longitude * degreesToRadians;
    const double latRadians = latitude * degreesToRadians;

    return GAPoint(earthRadius * lonRadians,
                   earthRadius * std::log(std::tan(3.14159265358979323846 / 4.0 + latRadians / 2.0)));
}

GAPoint GisCoordinatesConverterWebMercator::transformCoordinateBack(const GAPoint& sourceCoordinate) {
    const double longitude = (sourceCoordinate.x() / earthRadius) * radiansToDegrees;
    const double latitude = (2.0 * std::atan(std::exp(sourceCoordinate.y() / earthRadius)) -
                              3.14159265358979323846 / 2.0) * radiansToDegrees;
    return GAPoint(longitude, latitude);
}
