#pragma once

#include "giscoordinatesconverterinterface.h"

// Converts longitude/latitude in degrees to the spherical Web Mercator
// coordinates (EPSG:3857) used by standard OpenStreetMap raster tiles.
class GisCoordinatesConverterWebMercator : public GisCoordinatesConverterInterface {
public:
    GAPoint transformCoordinate(const GAPoint& sourceCoordinate) override;
    GAPoint transformCoordinateBack(const GAPoint& sourceCoordinate) override;
};
